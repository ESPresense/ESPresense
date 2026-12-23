#include "HttpWebServer.h"

#include <algorithm>
#include <cstring>
#include <memory>

#include "ArduinoJson.h"
#include "BleFingerprintCollection.h"
#include "DeviceConfigStore.h"
#include "Enrollment.h"
#include "HttpStatic.h"
#include "Network.h"
#include "Settings.h"
#include "TeleJson.h"
#include "defaults.h"
#include "globals.h"
#include "mqtt.h"
#include "sdkconfig.h"
#include "ui_routes.h"

namespace HttpWebServer {

namespace {
httpd_handle_t server = nullptr;
bool captivePortal = false;
bool wsEnabled = true;

esp_err_t sendJsonStr(httpd_req_t* req, const char* status, const std::string& body) {
    commonHeaders(req);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, body.c_str(), body.size());
}

// Buffers 512 bytes at a time into chunked responses.
struct ChunkWriter {
    httpd_req_t* req;
    char buf[512];
    size_t n = 0;
    bool ok = true;
    size_t write(uint8_t c) { return write(&c, 1); }
    size_t write(const uint8_t* d, size_t len) {
        size_t done = 0;
        while (done < len) {
            size_t take = std::min(len - done, sizeof(buf) - n);
            memcpy(buf + n, d + done, take);
            n += take;
            done += take;
            if (n == sizeof(buf)) flush();
        }
        return len;
    }
    void flush() {
        if (n && ok) ok = httpd_resp_send_chunk(req, buf, n) == ESP_OK;
        n = 0;
    }
};

esp_err_t sendJsonDoc(httpd_req_t* req, JsonVariantConst v) {
    commonHeaders(req);
    httpd_resp_set_type(req, "application/json");
    ChunkWriter w{req};
    serializeJson(v, w);
    w.flush();
    if (!w.ok) return ESP_FAIL;
    return httpd_resp_send_chunk(req, nullptr, 0);
}

void serializeInfo(JsonObject& root) {
    root["room"] = room;
    if (!board.empty()) root["board"] = board;
#ifdef VERSION
    root["ver"] = VERSION;
#endif
#ifdef FIRMWARE
    root["firm"] = FIRMWARE;
#endif
}

void serializeState(JsonObject& root) {
    JsonObject node = root.createNestedObject("state");
    node["enrolling"] = enrolling;
    if (!enrolledId.empty()) node["enrolledId"] = enrolledId;
    if (enrolling) node["remain"] = (enrollingEndMillis - millis()) / 1000;
}

std::string uriPath(httpd_req_t* req) {
    std::string u = req->uri;
    auto q = u.find('?');
    return q == std::string::npos ? u : u.substr(0, q);
}

// /json/tele: allocation-free so it answers at any heap level (see TeleJson.h).
esp_err_t serveTele(httpd_req_t* req) {
    char buf[256];
    size_t const len = buildTeleJson(buf, sizeof(buf), room.c_str(), freeHeap(), maxAllocHeap(),
                                     BleFingerprintCollection::Size(false));
    if (len == 0) return sendJsonStr(req, "500 Internal Server Error", "{\"error\":\"telemetry did not fit\"}");
    commonHeaders(req);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, len);
}

// --- board templates (#2529) --------------------------------------------------------------------
// GET exports this node's board settings as a template; POST imports one (see SettingsTemplate.h)
// and restarts if anything changed. POST ?dry validates and returns the changes without saving.
// A template may set any configuration setting, not just /wifi/hardware (e.g. Ethernet type).
constexpr const char* TEMPLATE_SECTION = "settings";
constexpr size_t TEMPLATE_MAX_BODY = 6144;

esp_err_t serveTemplate(httpd_req_t* req) {
    DynamicJsonDocument doc(4096);
    JsonObject root = doc.to<JsonObject>();
    if (root.isNull()) return sendJsonStr(req, "429 Too Many Requests", "{\"error\":\"low memory\"}");
    if (!board.empty()) root["name"] = board;
    root["chip"] = CONFIG_IDF_TARGET;
#ifdef FIRMWARE
    root["firmware"] = FIRMWARE;
#endif
#ifdef VERSION
    root["version"] = VERSION;
#endif
    Settings::serializeBoard(root.createNestedObject(TEMPLATE_SECTION));
    if (doc.overflowed()) return sendJsonStr(req, "500 Internal Server Error", "{\"error\":\"template did not fit\"}");
    return sendJsonDoc(req, doc);
}

esp_err_t sendTemplateError(httpd_req_t* req, const char* status, const std::string& msg) {
    DynamicJsonDocument doc(JSON_OBJECT_SIZE(1) + msg.size() + 1);
    doc["error"] = msg;
    std::string out;
    serializeJson(doc, out);
    return sendJsonStr(req, status, out);
}

esp_err_t postTemplate(httpd_req_t* req) {
    std::string dummy;
    bool dryRun = queryParam(req, "dry", dummy);
    std::string body;
    if (!readBody(req, body, TEMPLATE_MAX_BODY)) return sendTemplateError(req, "413 Payload Too Large", "Template too large");
    std::vector<SettingChange> changes;
    std::string name;
    {
        // Keys and strings are copied out of body, so body.size() bounds them; 160 slots covers
        // every registered setting. Scoped so it is freed before the reply is built.
        DynamicJsonDocument doc(JSON_OBJECT_SIZE(160) + body.size());
        if (doc.capacity() == 0) return sendTemplateError(req, "429 Too Many Requests", "low memory");
        DeserializationError e = deserializeJson(doc, body);
        if (e) return sendTemplateError(req, "400 Bad Request", std::string("Invalid JSON: ") + e.c_str());
        std::string err;
        upgradeTemplateKeys(doc[TEMPLATE_SECTION].as<JsonObject>());
        auto lookup = [](const char* key) { return Settings::spec(key); };
        if (!parseTemplate(doc.as<JsonObjectConst>(), CONFIG_IDF_TARGET, TEMPLATE_SECTION, lookup, Settings::pins(), changes, err))
            return sendTemplateError(req, "400 Bad Request", err);
        name = doc["name"] | "";
    }
    // The template's name says what the board is; keep it unless the template sets board itself.
    if (!name.empty() && std::none_of(changes.begin(), changes.end(), [](const SettingChange& c) { return c.key == "board"; }))
        changes.push_back({"board", name});
    std::string().swap(body);

    // "to" values are copies of the template's strings; "from" values are bounded the same way in
    // practice. If a diff still overflows, the count and restart below stay right.
    size_t strings = 0;
    for (auto& c : changes) strings += c.value.size() + 1;
    DynamicJsonDocument out(JSON_OBJECT_SIZE(4) + JSON_ARRAY_SIZE(changes.size()) + changes.size() * (JSON_OBJECT_SIZE(4) + 32) + 2 * strings + 256);
    JsonObject root = out.to<JsonObject>();
    root["restart"] = false;  // claimed before the diff can use up the document
    JsonArray diff = root.createNestedArray("changes");
    size_t changed = 0;
    if (!Settings::apply(changes, dryRun, diff, changed)) {
        Log.println("Template: error writing to flash filesystem");
        return sendTemplateError(req, "500 Internal Server Error", "Error writing to flash filesystem");
    }
    bool restart = !dryRun && changed > 0;
    root["restart"] = restart;
    Log.printf("Template %s\"%s\": %u change(s)%s\r\n", dryRun ? "preview " : "", name.c_str(), (unsigned)changed, restart ? ", restarting" : "");
    esp_err_t rc = sendJsonDoc(req, out);
    if (restart) {
        delay(100);
        esp_restart();
    }
    return rc;
}

bool servingJson = false;
constexpr size_t ITEM_JSON_SIZE = 1024;  // one device or config entry, or the info header

esp_err_t serveJson(httpd_req_t* req) {
    std::string path = uriPath(req);
    if (path == "/json/tele") return serveTele(req);
    if (path == "/json/template") return serveTemplate(req);
    if (servingJson) return sendJsonStr(req, "429 Too Many Requests", "Too Many Requests");
    // Streamed one device at a time through a small reused document, so it needs ~1 KB of
    // contiguous heap rather than one 12 KB document (which a C3 with WiFi + BLE rarely has).
    if (maxAllocHeap() < ITEM_JSON_SIZE + 1024)
        return sendJsonStr(req, "429 Too Many Requests", "{\"error\":\"low memory\"}");
    DynamicJsonDocument item(ITEM_JSON_SIZE);
    if (item.capacity() == 0) return sendJsonStr(req, "429 Too Many Requests", "{\"error\":\"low memory\"}");
    bool devices = path.find("devices") != std::string::npos;
    bool configs = path.find("configs") != std::string::npos;
    // The config list is one snapshot of the store, so a config deleted mid-response can't make
    // the listing skip another. Taken here, before the response starts, so a failure is a 429.
    MallocPtr<uint8_t> snapshot;
    if (configs && !(snapshot = mallocArray<uint8_t>(DEVICE_CONFIG_BYTES)))
        return sendJsonStr(req, "429 Too Many Requests", "{\"error\":\"low memory\"}");
    servingJson = true;
    std::string dummy;
    bool showAll = queryParam(req, "showAll", dummy);

    commonHeaders(req);
    httpd_resp_set_type(req, "application/json");
    ChunkWriter w{req};
    auto raw = [&](const std::string& s) { w.write((const uint8_t*)s.data(), s.size()); };

    // {"room":..,"ver":..,"firm":..  (the info object without its closing brace)
    {
        JsonObject info = item.to<JsonObject>();
        serializeInfo(info);
        std::string head;
        serializeJson(item, head);
        head.pop_back();
        raw(head);
    }
    if (devices) {
        raw(",\"devices\":[");
        bool first = true;
        size_t cursor = 0;
        while (auto lease = BleFingerprintCollection::AcquireNext(cursor)) {
            auto* fingerprint = lease.fingerprint;
            bool visible = fingerprint->getVisible();
            bool filled = false;
            if (showAll || visible) {
                JsonObject node = item.to<JsonObject>();
                filled = fingerprint->fill(&node) && !item.overflowed();
                if (filled && showAll && visible) node["vis"] = true;
            }
            BleFingerprintCollection::Release(lease);  // before any network write
            if (!filled) continue;
            if (!first) raw(",");
            first = false;
            serializeJson(item, w);
        }
        raw("]");
    }
    if (configs) {
        raw(",\"configs\":[");
        bool first = true;
        // Copied in one step under the store's lock, read back after it's released.
        uint16_t count = 0;
        size_t const used = BleFingerprintCollection::CopyDeviceConfigs(snapshot.get(), DEVICE_CONFIG_BYTES, count);
        DeviceConfigStore const list(snapshot.get(), used, count);
        DeviceConfig c;
        for (size_t i = 0; list.at(i, c); ++i) {
            JsonObject node = item.to<JsonObject>();
            node["id"] = c.id;
            node["alias"] = c.alias;
            node["name"] = c.name;
            if (c.calRssi != NO_RSSI) node["rssi@1m"] = c.calRssi;
            if (!first) raw(",");
            first = false;
            serializeJson(item, w);
        }
        raw("]");
    }
    raw("}");
    w.flush();
    servingJson = false;
    if (!w.ok) return ESP_FAIL;
    return httpd_resp_send_chunk(req, nullptr, 0);
}

esp_err_t postJson(httpd_req_t* req) {
    std::string path = uriPath(req);
    if (path == "/json/template") return postTemplate(req);
    if (path.find("configs") == std::string::npos) return sendJsonStr(req, "404 Not Found", "{\"error\":\"Unknown endpoint\"}");
    std::string body;
    if (!readBody(req, body, 2048)) return sendJsonStr(req, "413 Payload Too Large", "{\"error\":\"Body too large\"}");
    DynamicJsonDocument doc(1024);
    if (deserializeJson(doc, body) || !doc.is<JsonObject>()) return sendJsonStr(req, "400 Bad Request", "{\"error\":\"Invalid JSON\"}");
    JsonObject root = doc.as<JsonObject>();
    if (!root.containsKey("id")) return sendJsonStr(req, "400 Bad Request", "{\"error\":\"Missing required field: id\"}");
    std::string id = root["id"].as<std::string>();
    std::string alias = root.containsKey("alias") && !root["alias"].as<std::string>().empty() ? root["alias"].as<std::string>() : id;
    std::string name = root.containsKey("name") ? root["name"].as<std::string>() : "";
    int calRssi = root.containsKey("rssi@1m") ? root["rssi@1m"].as<int>() : NO_RSSI;
    if (sendConfig(id, alias, name, calRssi)) return sendJsonStr(req, "200 OK", "{\"success\":true}");
    return sendJsonStr(req, "500 Internal Server Error", "{\"error\":\"Failed to save config\"}");
}

esp_err_t deleteJson(httpd_req_t* req) {
    std::string path = uriPath(req);
    if (path.find("configs") == std::string::npos) return sendJsonStr(req, "404 Not Found", "{\"error\":\"Unknown endpoint\"}");
    std::string id;
    if (!queryParam(req, "id", id)) return sendJsonStr(req, "400 Bad Request", "{\"error\":\"Missing required parameter: id\"}");
    if (deleteConfig(id)) return sendJsonStr(req, "200 OK", "{\"success\":true}");
    return sendJsonStr(req, "500 Internal Server Error", "{\"error\":\"Failed to delete config\"}");
}

esp_err_t onRestart(httpd_req_t* req) {
    commonHeaders(req);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_send(req, "Restarting...", HTTPD_RESP_USE_STRLEN);
    delay(100);
    esp_restart();
    return ESP_OK;
}

esp_err_t onOptions(httpd_req_t* req) {
    commonHeaders(req);
    httpd_resp_set_hdr(req, "Access-Control-Max-Age", "7200");
    return httpd_resp_send(req, nullptr, 0);
}

// Captive portal: iOS/Android probes any host; redirect them to our IP.
esp_err_t notFound(httpd_req_t* req, httpd_err_code_t);
// Registered last for GET /*: with the OPTIONS /* handler present, an unknown GET matches the
// URI and gets a 405 instead of reaching the 404 handler, which is where the redirect lives.
esp_err_t catchAllGet(httpd_req_t* req) { return notFound(req, HTTPD_404_NOT_FOUND); }

esp_err_t notFound(httpd_req_t* req, httpd_err_code_t) {
    if (captivePortal) {
        char host[64] = {0};
        httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
        std::string ip = Network::localIP();
        if (ip != host) {
            // httpd keeps the header pointer until the response goes out: it must outlive this scope.
            static std::string location;
            location = "http://" + ip + "/";
            httpd_resp_set_status(req, "302 Found");
            httpd_resp_set_hdr(req, "Location", location.c_str());
            return httpd_resp_send(req, nullptr, 0);
        }
    }
    commonHeaders(req);
    httpd_resp_set_status(req, "404 Not Found");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "404", HTTPD_RESP_USE_STRLEN);
}

// --- websocket ---------------------------------------------------------------------------------

// Null when the heap can't hold it: every caller drops the frame rather than abort.
MallocPtr<char> stateJson(size_t& len) {
    DynamicJsonDocument doc(256);
    JsonObject root = doc.to<JsonObject>();
    serializeState(root);
    serializeInfo(root);
    len = measureJson(doc);
    auto out = mallocArray<char>(len + 1);
    if (out) serializeJson(doc, out.get(), len + 1);
    return out;
}

// Runs on the httpd task (queued from wherever SendState was called).
void wsBroadcast(void* arg) {
    MallocPtr<char> msg((char*)arg);
    if (!server || !wsEnabled) return;
    size_t n = CONFIG_LWIP_MAX_SOCKETS;
    int fds[CONFIG_LWIP_MAX_SOCKETS];
    if (httpd_get_client_list(server, &n, fds) != ESP_OK) return;
    for (size_t i = 0; i < n; i++) {
        if (httpd_ws_get_fd_info(server, fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) continue;
        httpd_ws_frame_t frame = {};
        frame.type = HTTPD_WS_TYPE_TEXT;
        frame.payload = (uint8_t*)msg.get();
        frame.len = strlen(msg.get());
        httpd_ws_send_frame_async(server, fds[i], &frame);
    }
}

esp_err_t wsHandler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {  // handshake done; push current state
        if (!wsEnabled) return ESP_FAIL;
        httpd_ws_frame_t frame = {};
        size_t len = 0;
        auto msg = stateJson(len);
        if (!msg) return ESP_FAIL;
        frame.type = HTTPD_WS_TYPE_TEXT;
        frame.payload = (uint8_t*)msg.get();
        frame.len = len;
        return httpd_ws_send_frame(req, &frame);
    }
    httpd_ws_frame_t frame = {};
    frame.type = HTTPD_WS_TYPE_TEXT;
    if (httpd_ws_recv_frame(req, &frame, 0) != ESP_OK) return ESP_FAIL;
    if (frame.len == 0 || frame.len > 512) return ESP_OK;
    auto buf = mallocArray<uint8_t>(frame.len + 1);
    if (!buf) return ESP_FAIL;
    frame.payload = buf.get();
    if (httpd_ws_recv_frame(req, &frame, frame.len) != ESP_OK) return ESP_FAIL;
    if (frame.type != HTTPD_WS_TYPE_TEXT) return ESP_OK;
    DynamicJsonDocument doc(256);
    if (deserializeJson(doc, buf.get(), frame.len)) return ESP_OK;
    JsonObject root = doc.as<JsonObject>();
    if (root.isNull() || !root.containsKey("command")) return ESP_OK;
    std::string command = root["command"].as<std::string>();
    std::string payload = root.containsKey("payload") ? root["payload"].as<std::string>() : "";
    Enrollment::Command(command, payload);
    return ESP_OK;
}

void on(const char* uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t*)) {
    httpd_uri_t u = {};
    u.uri = uri;
    u.method = method;
    u.handler = handler;
    httpd_register_uri_handler(server, &u);
}
}  // namespace

void commonHeaders(httpd_req_t* req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "Permissions-Policy", "accelerometer=(), camera=(), geolocation=(), gyroscope=(), microphone=(), usb=()");
}

esp_err_t serveStatic(httpd_req_t* req, const char* contentType, const uint8_t* data, size_t len, bool gzip, bool immutable) {
    commonHeaders(req);
    httpd_resp_set_type(req, contentType);
    if (gzip) httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    if (immutable) httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=31536000, immutable");
    return httpd_resp_send(req, (const char*)data, len);
}

void registerGet(httpd_handle_t s, const char* uri, esp_err_t (*handler)(httpd_req_t*)) {
    httpd_uri_t u = {};
    u.uri = uri;
    u.method = HTTP_GET;
    u.handler = handler;
    httpd_register_uri_handler(s, &u);
}

bool readBody(httpd_req_t* req, std::string& body, size_t cap) {
    if (req->content_len > cap) return false;
    body.resize(req->content_len);
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, &body[got], req->content_len - got);
        if (r <= 0) return false;
        got += r;
    }
    return true;
}

std::string urlDecode(const char* s, size_t len) {
    std::string out;
    out.reserve(len);
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '+') out += ' ';
        else if (s[i] == '%' && i + 2 < len + 1 && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            char hex[3] = {s[i + 1], s[i + 2], 0};
            out += (char)strtol(hex, nullptr, 16);
            i += 2;
        } else out += s[i];
    }
    return out;
}

// Also accepts a bare key ("?showAll"), which httpd_query_key_value does not.
bool queryParam(httpd_req_t* req, const char* key, std::string& value) {
    size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen == 0) return false;
    std::string q(qlen + 1, '\0');
    if (httpd_req_get_url_query_str(req, &q[0], q.size()) != ESP_OK) return false;
    q.resize(strlen(q.c_str()));
    size_t pos = 0;
    while (pos <= q.size()) {
        size_t amp = q.find('&', pos);
        std::string pair = q.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        size_t eq = pair.find('=');
        if (urlDecode(pair.c_str(), eq == std::string::npos ? pair.size() : eq) == key) {
            value = eq == std::string::npos ? "" : urlDecode(pair.c_str() + eq + 1, pair.size() - eq - 1);
            return true;
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return false;
}

// Start the HTTP server once, registering API, settings, UI and fallback routes.
// When captive is true, unknown GET requests for another host redirect to this node.
void Init(bool captive) {
    if (server) return;
    captivePortal = captive;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 5120;
    config.max_uri_handlers = 48;
    config.max_open_sockets = 7;
    config.lru_purge_enable = true;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.core_id = 0;
    if (httpd_start(&server, &config) != ESP_OK) {
        Log.println("Failed to start web server");
        server = nullptr;
        return;
    }
    httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, notFound);

    // GET /ws: WebSocket upgrade; no query parameters or HTTP body. After the handshake,
    // text frames contain {room, board?, ver?, firm?, state:{enrolling, enrolledId?, remain?}};
    // board/version fields and state fields marked ? are conditional. State is sent on
    // connection and changes. Client text frames accept {command, payload?}: enroll or
    // cancelEnroll (see Enrollment::Command); payload defaults to an empty string.
    // Empty, oversized (>512 bytes), non-text and invalid frames are ignored. During an
    // update, new connections fail in the handshake handler and broadcasts are suppressed;
    // existing clients can still send commands. No application error status is explicitly
    // set. The upgrade itself uses the HTTP server's WebSocket handshake.
    on("/ws", HTTP_GET, wsHandler);
    {
        httpd_uri_t u = {};
        u.uri = "/ws";
        u.method = HTTP_GET;
        u.handler = wsHandler;
        u.is_websocket = true;
        httpd_unregister_uri_handler(server, "/ws", HTTP_GET);
        httpd_register_uri_handler(server, &u);
    }
    // GET /json*: no body. /json returns {room, board?, ver?, firm?}; /json/devices
    // adds devices[], and /json/configs adds configs[]. Paths containing both words add
    // both arrays. Device entries come from BleFingerprint::fill; configs have id, alias,
    // name and optional rssi@1m. ?showAll (value ignored) includes invisible devices and
    // marks visible entries with vis:true. Other paths without either word return the info
    // object, except for the two exact paths below.
    // /json/tele returns {room, freeHeap, maxHeap, fingerprints} (500 if it won't fit).
    // /json/template returns {chip, settings, name?, firmware?, version?}; 429 on low
    // memory, 500 if the template won't fit. Other JSON GETs return 429 on low memory or
    // while a streamed JSON response is in progress; the latter body is the non-JSON text
    // "Too Many Requests" despite its application/json content type.
    on("/json*", HTTP_GET, serveJson);
    // POST /json*: /json/configs accepts JSON {id, alias?, name?, rssi@1m?} (2048-byte
    // limit); alias defaults to id, name to empty. Success: {success:true}; 400 for invalid
    // JSON or missing id, 413 if the body cannot be read, 500 if MQTT publication fails.
    // The parser has a 1024-byte document; even a valid body below 2048 bytes can return
    // 400 "Invalid JSON" if it exceeds that capacity.
    // /json/template accepts {settings, chip?, name?} (6144-byte limit); chip is required
    // when setting pins. ?dry (value ignored) validates and previews without writing.
    // Success: {restart, changes:[{key, from, to}]}; a changed non-dry import restarts.
    // Template errors: 400 invalid JSON/template, 413 body read failure, 429 low memory,
    // 500 flash write failure. Errors have {error}. Other paths without "configs": 404.
    on("/json*", HTTP_POST, postJson);
    // DELETE /json*: paths containing "configs" accept the required ?id query parameter;
    // no body. Success: {success:true}; {error} with 400 if id is missing, 500 if MQTT
    // publication fails, or 404 for paths without "configs".
    on("/json*", HTTP_DELETE, deleteJson);
    // POST /restart: no parameters or body; 200 text/plain "Restarting...", then restart.
    on("/restart", HTTP_POST, onRestart);
    // POST /reboot: alias for /restart; no parameters or body, same response and restart.
    on("/reboot", HTTP_POST, onRestart);
    // OPTIONS /*: CORS preflight for any path; no parameters or body, 200 with empty body
    // and Access-Control-Allow-* and Access-Control-Max-Age headers.
    on("/*", HTTP_OPTIONS, onOptions);
    Settings::registerHttp(server);
    setupRoutes(server);  // from ui_routes.h
    // GET /*: fallback after the settings and static UI routes; no parameters or body.
    // 404 text/plain "404", or 302 with an empty body and Location pointing to this node
    // when the captive portal is active and Host differs from its IP.
    on("/*", HTTP_GET, catchAllGet);
}

void Loop() {}

void UpdateStart() {
    wsEnabled = false;
    SendState();
}

void UpdateEnd() { wsEnabled = true; }

void SendState() {
    if (!server) return;
    size_t len = 0;
    auto msg = stateJson(len);
    if (!msg) return;
    if (httpd_queue_work(server, wsBroadcast, msg.get()) == ESP_OK) msg.release();  // wsBroadcast frees it
}

}  // namespace HttpWebServer
