#include "mqtt.h"

#include <memory>
#include <string_view>

#include "BleFingerprintCollection.h"
#include "GUI.h"
#include "MqttInbound.h"
#include "MqttUrl.h"
#include "Network.h"
#include "defaults.h"
#include "esp_chip_info.h"
#include "esp_crt_bundle.h"
#include "mbedtls/x509.h"
#include "globals.h"
#include "mqtt_client.h"
#include "string_utils.h"
#include "TopicHashSet.h"
#include "util.h"

// Defined in main.cpp: full-message dispatch and the online and discovery flags. Neither
// topic nor payload is NUL-terminated.
void onMqttMessage(std::string_view topic, std::string_view payload);
extern bool online, sentDiscovery;
extern int reconnectTries;
extern std::string setTopic, configTopic;

// Discovery topics announced since connecting; PruneStaleDiscovery deletes retained configs not in it.
TopicHashSet<MAX_DISCOVERY_TOPICS> announcedTopics;

namespace Mqtt {
namespace {
esp_mqtt_client_handle_t client = nullptr;
bool isConnected = false;
MqttInbound inbound(MQTT_MAX_INBOUND_PAYLOAD, MQTT_MAX_INBOUND_TOPIC);
// onMqttMessage is reading views into inbound. A publish from inside it (deleteConfig) can fail,
// abort the connection and run MQTT_EVENT_DISCONNECTED nested on this task: that must not free
// the buffer under it.
bool dispatching = false;

std::string ownDiscoveryFilter;  // <prefix>/+/espresense_<chip>/+/config while subscribed
esp_timer_handle_t pruneTimer = nullptr;
int pruneSubscribeId = -1;   // msg id of that subscribe; its SUBACK starts the window
bool pruneArmed = false;     // discovery done: announcedTopics is complete
bool skippingMessage = false;  // later chunks of an own-discovery message

// Our own discovery configs never reach onMqttMessage, which would read any .../config topic as
// a BLE device config.
// Runs for every inbound message, so it doesn't allocate.
bool isOwnDiscovery(std::string_view t) {
    char chip[24];
    int const n = snprintf(chip, sizeof(chip), "/espresense_%06x/", (unsigned)CHIPID);
    std::string_view const prefix = homeAssistantDiscoveryPrefix;
    constexpr std::string_view config = "/config";
    return t.size() > prefix.size() && t.substr(0, prefix.size()) == prefix && t[prefix.size()] == '/' &&
           t.find(std::string_view(chip, n)) != std::string_view::npos && t.size() >= config.size() && t.substr(t.size() - config.size()) == config;
}

// A retained config we didn't just announce: clear it (empty retained payload). Empty
// payloads are our own deletes coming back, or already gone.
void pruneIfStale(std::string_view topic, int payloadLen) {
    if (!pruneArmed || payloadLen == 0 || announcedTopics.contains(topic)) return;
    char t[MQTT_MAX_INBOUND_TOPIC + 1];  // esp_mqtt_client_enqueue wants a C string
    if (topic.size() >= sizeof(t)) return;
    memcpy(t, topic.data(), topic.size());
    t[topic.size()] = 0;
    Log.printf("Removing stale discovery %s\n", t);
    esp_mqtt_client_enqueue(client, t, "", 0, 0, true, true);
}

int pruneUnsubscribeId = -1;

// Runs on the esp_timer task: only unsubscribe. The cleanup waits for the UNSUBACK on the MQTT
// task, the same task that reads announcedTopics in pruneIfStale, so the two never race.
void stopPruning(void*) {
    if (!ownDiscoveryFilter.empty() && client) pruneUnsubscribeId = esp_mqtt_client_unsubscribe(client, ownDiscoveryFilter.c_str());
}

// The client's task, for its stack high-water mark. The client is never destroyed, so the
// handle stays valid once the first event has run on it.
TaskHandle_t mqttTask = nullptr;

void onEvent(void*, esp_event_base_t, int32_t id, void* data) {
    if (!mqttTask) mqttTask = xTaskGetCurrentTaskHandle();
    auto* ev = (esp_mqtt_event_handle_t)data;
    switch ((esp_mqtt_event_id_t)id) {
        case MQTT_EVENT_CONNECTED:
            isConnected = true;
            esp_mqtt_client_subscribe(client, "espresense/rooms/*/+/set", 1);
            esp_mqtt_client_subscribe(client, setTopic.c_str(), 1);
            esp_mqtt_client_subscribe(client, configTopic.c_str(), 1);
            GUI::Connected(true, true);
            break;
        case MQTT_EVENT_DISCONNECTED:
            isConnected = false;
            online = false;
            // The broker may have come back without its retained messages (no persistence), and
            // Home Assistant then has no configs left to rediscover this node from.
            sentDiscovery = false;
            if (!dispatching) inbound.release();  // a message cut off mid-chunk
            GUI::Connected(true, false);
            Log.println("Disconnected from MQTT");
            break;
        case MQTT_EVENT_SUBSCRIBED:
            // Retained messages follow the SUBACK, so the window starts here, not at the subscribe
            // call (which waits behind the discovery publishes). Late arrivals are still pruned.
            if (ev->msg_id == pruneSubscribeId && pruneTimer) esp_timer_start_once(pruneTimer, 2ULL * 1000 * 1000);
            break;
        case MQTT_EVENT_UNSUBSCRIBED:
            // Nothing reads the set after the window (the next discovery rebuilds it), so release
            // it rather than hold a topic per entity for the life of the process.
            if (ev->msg_id == pruneUnsubscribeId) {
                announcedTopics.clear();
                pruneArmed = false;
                ownDiscoveryFilter.clear();
            }
            break;
        case MQTT_EVENT_DATA: {
            if (ev->current_data_offset == 0) {
                skippingMessage = isOwnDiscovery(std::string_view(ev->topic, ev->topic_len));
                if (skippingMessage) pruneIfStale(std::string_view(ev->topic, ev->topic_len), ev->total_data_len);
            }
            if (skippingMessage) break;
            // Large messages arrive in chunks; the topic only comes with the first one.
            if (dispatching) break;  // nested inside onMqttMessage: a new feed() would free its views
            auto r = inbound.feed(ev->topic, ev->current_data_offset == 0 ? ev->topic_len : 0, ev->data, ev->data_len, ev->current_data_offset, ev->total_data_len);
            if (r == MqttInbound::Result::Dropped)
                Log.printf("MQTT: dropped %d byte message on %.*s (%s)\n", ev->total_data_len,
                           ev->current_data_offset == 0 ? (int)std::min(ev->topic_len, 96) : 0, ev->current_data_offset == 0 ? ev->topic : "", inbound.reason());
            if (r != MqttInbound::Result::Ready) break;
            dispatching = true;
            onMqttMessage(std::string_view(inbound.topic(), inbound.topicLen()), std::string_view(inbound.payload(), inbound.payloadLen()));
            dispatching = false;
            inbound.release();
            break;
        }
        case MQTT_EVENT_ERROR:
            // esp-tls only logs the mbedTLS code (stored negated); say what the usual cause is.
            if (ev->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT && ev->error_handle->esp_tls_stack_err == -MBEDTLS_ERR_X509_CERT_VERIFY_FAILED)
                Log.println("MQTT TLS: broker certificate not trusted (wrong CA, or it doesn't name the server as configured)");
            break;
        default:
            break;
    }
}
}  // namespace

void PruneStaleDiscovery() {
    if (!client || !ownDiscoveryFilter.empty()) return;
    if (!announcedTopics.complete()) {  // can't tell stale from announced
        Log.printf("Over %u discovery topics: skipping the stale discovery cleanup\n", (unsigned)announcedTopics.capacity());
        announcedTopics.clear();
        return;
    }
    ownDiscoveryFilter = Sprintf("%s/+/espresense_%06x/+/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID);
    pruneArmed = true;
    if (!pruneTimer) {
        esp_timer_create_args_t args = {};
        args.callback = stopPruning;
        args.name = "discPrune";
        esp_timer_create(&args, &pruneTimer);
    }
    esp_timer_stop(pruneTimer);
    pruneSubscribeId = esp_mqtt_client_subscribe(client, ownDiscoveryFilter.c_str(), 0);
}

void Setup(const std::string& uri, const std::string& user, const std::string& pass,
           const std::string& clientId, const std::string& willTopic, std::string caPem) {
    static std::string sUri = uri, sUser = user, sPass = pass, sClient = clientId, sWill = willTopic, sCa = std::move(caPem);
    bool tls = MqttUrl::tls(sUri);
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = sUri.c_str();  // esp-mqtt takes the transport and default port from the scheme
    if (tls && !sCa.empty())
        cfg.broker.verification.certificate = sCa.c_str();  // Kept, not copied: esp-tls parses it on every connect
    else if (tls)
        cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.credentials.client_id = sClient.c_str();
    if (!sUser.empty()) cfg.credentials.username = sUser.c_str();
    if (!sPass.empty()) cfg.credentials.authentication.password = sPass.c_str();
    cfg.session.last_will.topic = sWill.c_str();
    cfg.session.last_will.msg = "offline";
    cfg.session.last_will.retain = true;
    cfg.session.keepalive = 60;
    cfg.network.reconnect_timeout_ms = 3000;
    cfg.network.timeout_ms = 10000;
    cfg.buffer.size = 1024;
    // The TLS handshake runs on this task. Measured (#2595, ESP32): ~1,124 bytes used plain,
    // ~3,080 with TLS (P-256). Telemetry reports what's left as mqttStack.
    cfg.task.stack_size = tls ? 5632 : 4608;
    client = esp_mqtt_client_init(&cfg);
    if (!client) {  // e.g. a URL esp-mqtt can't parse; the node stays up so it can be fixed
        Log.printf("MQTT: can't use server %s\n", sUri.c_str());
        return;
    }
    esp_mqtt_client_register_event(client, (esp_mqtt_event_id_t)ESP_EVENT_ANY_ID, onEvent, nullptr);
    esp_mqtt_client_start(client);
}

bool connected() { return isConnected; }
bool configured() { return client != nullptr; }

void reconnect() {
    if (client && !isConnected) esp_mqtt_client_reconnect(client);
}

UBaseType_t stackLeft() { return mqttTask ? uxTaskGetStackHighWaterMark(mqttTask) : 0; }
}  // namespace Mqtt

bool pub(const char* topic, uint8_t qos, bool retain, const char* payload, size_t length) {
    if (!Mqtt::client) return false;
    if (freeHeap() < MQTT_MIN_FREE_MEMORY) return false;
    for (int i = 0; i < 10; i++) {
        if (!Mqtt::isConnected) return false;
        if (esp_mqtt_client_publish(Mqtt::client, topic, payload, length, qos, retain) >= 0) return true;
        delay(25);
    }
    return false;
}

bool pub(const char* topic, uint8_t qos, bool retain, JsonVariantConst jsonDoc) {
    // Heap, not a VLA on the caller's task stack; refuse on a size mismatch rather than
    // publish a truncated document.
    size_t const jsonSize = measureJson(jsonDoc);
    auto buffer = mallocArray<char>(jsonSize + 1);
    if (!buffer) return false;
    size_t const buffSize = serializeJson(jsonDoc, buffer.get(), jsonSize + 1);
    if (buffSize == 0 || buffSize != jsonSize) return false;
    return pub(topic, qos, retain, buffer.get(), buffSize);
}

static const char* chipModel() {
    esp_chip_info_t info;
    esp_chip_info(&info);
    switch (info.model) {
        case CHIP_ESP32: return "ESP32";
        case CHIP_ESP32S2: return "ESP32-S2";
        case CHIP_ESP32S3: return "ESP32-S3";
        case CHIP_ESP32C3: return "ESP32-C3";
        case CHIP_ESP32C6: return "ESP32-C6";
        case CHIP_ESP32H2: return "ESP32-H2";
        default: return "ESP32";
    }
}

static bool announce(const std::string& topic) {
    if (!pub(topic.c_str(), 0, true, doc)) return false;
    announcedTopics.insert(topic);
    return true;
}

void commonDiscovery() {
    doc.clear();
    auto identifiers = doc["dev"].createNestedArray("ids");
    identifiers.add(Sprintf("espresense_%06x", (unsigned)CHIPID));
    auto connections = doc["dev"].createNestedArray("cns");
    auto mac = connections.createNestedArray();
    mac.add("mac");
    mac.add(Network::macAddress());
    doc["dev"]["name"] = "ESPresense " + room;
    doc["dev"]["sa"] = room;
#ifdef VERSION
    doc["dev"]["sw"] = VERSION;
#endif
#ifdef FIRMWARE
    doc["dev"]["mf"] = "ESPresense (" FIRMWARE ")";
#endif
    doc["dev"]["cu"] = "http://" + localIp;
    // Model shows what the node is when a template named it; the chip moves to hardware version.
    if (board.empty()) {
        doc["dev"]["mdl"] = chipModel();
    } else {
        doc["dev"]["mdl"] = board;
        doc["dev"]["hw"] = chipModel();
    }
}

bool sendConnectivityDiscovery() {
    commonDiscovery();
    doc["~"] = roomsTopic;
    doc["name"] = "Connectivity";
    doc["uniq_id"] = Sprintf("espresense_%06x_connectivity", (unsigned)CHIPID);
    doc["json_attr_t"] = "~/telemetry";
    doc["stat_t"] = "~/status";
    doc["dev_cla"] = "connectivity";
    doc["pl_on"] = "online";
    doc["pl_off"] = "offline";
    const std::string discoveryTopic = Sprintf("%s/binary_sensor/espresense_%06x/connectivity/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID);
    return announce(discoveryTopic);
}

bool sendTeleBinarySensorDiscovery(const std::string& name, const std::string& entityCategory, const std::string& temp, const std::string& devClass) {
    auto slug = slugify(name);
    commonDiscovery();
    doc["~"] = roomsTopic;
    doc["name"] = name;
    doc["uniq_id"] = Sprintf("espresense_%06x_%s", (unsigned)CHIPID, slug.c_str());
    doc["avty_t"] = "~/status";
    doc["stat_t"] = "~/telemetry";
    doc["value_template"] = temp;
    if (!entityCategory.empty()) doc["entity_category"] = entityCategory;
    if (!devClass.empty()) doc["dev_cla"] = devClass;
    const std::string discoveryTopic = Sprintf("%s/binary_sensor/espresense_%06x/%s/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID, slug.c_str());
    return announce(discoveryTopic);
}

bool sendTeleSensorDiscovery(const std::string& name, const std::string& entityCategory, const std::string& temp, const std::string& devClass, const std::string& units) {
    auto slug = slugify(name);
    commonDiscovery();
    doc["~"] = roomsTopic;
    doc["name"] = name;
    doc["uniq_id"] = Sprintf("espresense_%06x_%s", (unsigned)CHIPID, slug.c_str());
    doc["avty_t"] = "~/status";
    doc["stat_t"] = "~/telemetry";
    doc["value_template"] = temp;
    if (!entityCategory.empty()) doc["entity_category"] = entityCategory;
    if (!units.empty()) doc["unit_of_meas"] = units;
    if (!devClass.empty()) doc["dev_cla"] = devClass;
    const std::string discoveryTopic = Sprintf("%s/sensor/espresense_%06x/%s/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID, slug.c_str());
    return announce(discoveryTopic);
}

bool sendSensorDiscovery(const std::string& name, const std::string& entityCategory, const std::string& devClass, const std::string& units, bool frcUpdate) {
    auto slug = slugify(name);
    commonDiscovery();
    doc["~"] = roomsTopic;
    doc["name"] = name;
    doc["uniq_id"] = Sprintf("espresense_%06x_%s", (unsigned)CHIPID, slug.c_str());
    doc["avty_t"] = "~/status";
    doc["stat_t"] = "~/" + slug;
    if (!entityCategory.empty()) doc["entity_category"] = entityCategory;
    if (!units.empty()) doc["unit_of_meas"] = units;
    if (!devClass.empty()) doc["dev_cla"] = devClass;
    // Energy dashboard and long-term statistics need a state class.
    if (devClass == "energy") doc["stat_cla"] = "total_increasing";
    else if (devClass == "power" || devClass == "voltage" || devClass == "current") doc["stat_cla"] = "measurement";
    doc["frc_upd"] = frcUpdate;
    const std::string discoveryTopic = Sprintf("%s/sensor/espresense_%06x/%s/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID, slug.c_str());
    return announce(discoveryTopic);
}

bool sendBinarySensorDiscovery(const std::string& name, const std::string& entityCategory, const std::string& devClass) {
    return sendBinarySensorDiscovery(slugify(name), name, entityCategory, devClass);
}

bool sendBinarySensorDiscovery(const std::string& slug, const std::string& name, const std::string& entityCategory, const std::string& devClass) {
    commonDiscovery();
    doc["~"] = roomsTopic;
    doc["name"] = name;
    doc["uniq_id"] = Sprintf("espresense_%06x_%s", (unsigned)CHIPID, slug.c_str());
    doc["avty_t"] = "~/status";
    doc["stat_t"] = "~/" + slug;
    if (!entityCategory.empty()) doc["entity_category"] = entityCategory;
    if (!devClass.empty()) doc["dev_cla"] = devClass;
    const std::string discoveryTopic = Sprintf("%s/binary_sensor/espresense_%06x/%s/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID, slug.c_str());
    return announce(discoveryTopic);
}

bool sendButtonDiscovery(const std::string& name, const std::string& entityCategory) {
    auto slug = slugify(name);
    commonDiscovery();
    doc["~"] = roomsTopic;
    doc["name"] = name;
    doc["uniq_id"] = Sprintf("espresense_%06x_%s", (unsigned)CHIPID, slug.c_str());
    doc["avty_t"] = "~/status";
    doc["stat_t"] = "~/" + slug;
    doc["cmd_t"] = "~/" + slug + "/set";
    if (!entityCategory.empty()) doc["entity_category"] = entityCategory;
    const std::string discoveryTopic = Sprintf("%s/button/espresense_%06x/%s/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID, slug.c_str());
    return announce(discoveryTopic);
}

bool sendSwitchDiscovery(const std::string& name, const std::string& entityCategory) {
    return sendSwitchDiscovery(slugify(name), name, entityCategory);
}

bool sendSwitchDiscovery(const std::string& slug, const std::string& name, const std::string& entityCategory) {
    commonDiscovery();
    doc["~"] = roomsTopic;
    doc["name"] = name;
    doc["uniq_id"] = Sprintf("espresense_%06x_%s", (unsigned)CHIPID, slug.c_str());
    doc["avty_t"] = "~/status";
    doc["stat_t"] = "~/" + slug;
    doc["cmd_t"] = "~/" + slug + "/set";
    if (!entityCategory.empty()) doc["entity_category"] = entityCategory;
    const std::string discoveryTopic = Sprintf("%s/switch/espresense_%06x/%s/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID, slug.c_str());
    return announce(discoveryTopic);
}

bool sendNumberDiscovery(const std::string& name, const std::string& entityCategory) {
    return sendNumberDiscovery(slugify(name), name, entityCategory);
}

bool sendNumberDiscovery(const std::string& slug, const std::string& name, const std::string& entityCategory) {
    commonDiscovery();
    doc["~"] = roomsTopic;
    doc["name"] = name;
    doc["uniq_id"] = Sprintf("espresense_%06x_%s", (unsigned)CHIPID, slug.c_str());
    doc["avty_t"] = "~/status";
    doc["stat_t"] = "~/" + slug;
    doc["cmd_t"] = "~/" + slug + "/set";
    doc["step"] = "0.1";
    if (!entityCategory.empty()) doc["entity_category"] = entityCategory;
    const std::string discoveryTopic = Sprintf("%s/number/espresense_%06x/%s/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID, slug.c_str());
    return announce(discoveryTopic);
}

bool sendLightDiscovery(const std::string& name, const std::string& entityCategory, bool rgb, bool rgbw) {
    auto slug = slugify(name);
    commonDiscovery();
    doc["~"] = roomsTopic;
    doc["name"] = name;
    doc["uniq_id"] = Sprintf("espresense_%06x_%s", (unsigned)CHIPID, slug.c_str());
    doc["schema"] = "json";
    doc["stat_t"] = "~/" + slug;
    doc["cmd_t"] = "~/" + slug + "/set";
    doc["brightness"] = true;
    doc["supported_color_modes"][0] = rgbw ? "rgbw" : rgb ? "rgb" : "brightness";
    if (!entityCategory.empty()) doc["entity_category"] = entityCategory;
    const std::string discoveryTopic = Sprintf("%s/light/espresense_%06x/%s/config", homeAssistantDiscoveryPrefix.c_str(), (unsigned)CHIPID, slug.c_str());
    return announce(discoveryTopic);
}

bool sendDeleteDiscovery(const std::string& domain, const std::string& name) {
    auto slug = slugify(name);
    const std::string discoveryTopic = Sprintf("%s/%s/espresense_%06x/%s/config", homeAssistantDiscoveryPrefix.c_str(), domain.c_str(), (unsigned)CHIPID, slug.c_str());
    // Retained, so the broker drops the retained config too; otherwise the entity comes back
    // when Home Assistant reconnects.
    announcedTopics.erase(discoveryTopic);
    return pub(discoveryTopic.c_str(), 0, true, "");
}

bool sendConfig(const std::string& id, const std::string& alias, const std::string& name, int calRssi) {
    DeviceConfig existing;
    if (BleFingerprintCollection::FindDeviceConfigByAlias(alias, existing) && existing.id != id)
        deleteConfig(existing.id);
    Log.printf("%u Alias  | %s to %s\n", (unsigned)xPortGetCoreID(), id.c_str(), alias.c_str());
    DynamicJsonDocument json(256);
    json["id"] = alias;
    json["name"] = name;
    if (calRssi > NO_RSSI) json["rssi@1m"] = calRssi;
    const std::string settingsTopic = CHANNEL + std::string("/settings/") + id + "/config";
    return pub(settingsTopic.c_str(), 0, true, json);
}

bool deleteConfig(const std::string& id) {
    Log.printf("%u Delete | %s\n", (unsigned)xPortGetCoreID(), id.c_str());
    const std::string settingsTopic = CHANNEL + std::string("/settings/") + id + "/config";
    return pub(settingsTopic.c_str(), 0, true, "");
}
