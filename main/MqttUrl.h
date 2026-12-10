#pragma once
// The MQTT broker is one setting (mqtt_host, "Server"): a URL such as mqtts://broker:9883, or a
// bare hostname, which means mqtt://<host> on port 1883. esp-mqtt parses the URL, so the scheme
// picks the transport (mqtt, mqtts; WebSocket is compiled out) and the port defaults to
// that scheme's.
// Pure, so host tests can run it.
#include <cctype>
#include <cstdlib>
#include <string>

namespace MqttUrl {

// A bare IPv6 address needs brackets in a URL. One colon is host:port, so it's left alone.
inline std::string bracketed(const std::string& host) {
    auto first = host.find(':');
    bool ipv6 = first != std::string::npos && host.find(':', first + 1) != std::string::npos;
    return !host.empty() && host.front() != '[' && ipv6 ? "[" + host + "]" : host;
}

inline bool isUrl(const std::string& server) { return server.find("://") != std::string::npos; }

// Lower-cased, as esp-mqtt matches it.
inline std::string scheme(const std::string& uri) {
    auto p = uri.find("://");
    std::string s = p == std::string::npos ? std::string() : uri.substr(0, p);
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// What esp-mqtt gets: the URL as entered, or mqtt://<host> for a bare hostname.
inline std::string uri(const std::string& server) {
    return isUrl(server) ? server : "mqtt://" + bracketed(server);
}

inline bool tls(const std::string& uri) { return scheme(uri) == "mqtts"; }

// ws:// and wss:// would need CONFIG_MQTT_TRANSPORT_WEBSOCKET, which is off to save flash.
inline bool supported(const std::string& uri) {
    auto s = scheme(uri);
    return s == "mqtt" || s == "mqtts";
}

// The URL for the pre-URL settings: host, port ("" = default 1883) and the TLS checkbox. The port
// is left out when it's the scheme's default.
inline std::string fromParts(const std::string& host, const std::string& port, bool useTls) {
    std::string url = std::string(useTls ? "mqtts" : "mqtt") + "://" + bracketed(host);
    long p = port.empty() ? 1883 : strtol(port.c_str(), nullptr, 10);
    if (p > 0 && p != (useTls ? 8883 : 1883)) url += ":" + std::to_string(p);
    return url;
}

// A URL can carry credentials: mqtts://user:pass@broker. They're split out (percent-decoded, so a
// password can hold %40 for @) and stored as the Username and Password, so the Server setting, the
// logs and the UI never show them.
struct Credentials {
    std::string url;   // without user:pass@
    bool given = false;
    std::string user, pass;
};

inline std::string percentDecoded(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            out += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

// The userinfo ends at the last @ before the path, query or fragment, so a raw @ in the password
// still works; a / ? or # in it must be %-encoded.
inline Credentials credentials(const std::string& url) {
    Credentials c;
    c.url = url;
    auto p = url.find("://");
    if (p == std::string::npos) return c;
    auto start = p + 3;
    auto end = url.find_first_of("/?#", start);
    auto at = url.rfind('@', end == std::string::npos ? std::string::npos : end);
    if (at == std::string::npos || at < start) return c;
    std::string info = url.substr(start, at - start);
    auto colon = info.find(':');
    c.given = true;
    c.user = percentDecoded(info.substr(0, colon));
    c.pass = colon == std::string::npos ? std::string() : percentDecoded(info.substr(colon + 1));
    c.url = url.substr(0, start) + url.substr(at + 1);
    return c;
}

// For logs: any user:pass@ is dropped.
inline std::string redacted(const std::string& url) { return credentials(url).url; }

// Why an mqtt-url/set value is refused, or "" to use it. Takes the URL without credentials.
inline std::string refuseSet(const std::string& url) {
    if (!isUrl(url)) return "needs a URL, like mqtts://broker";
    if (!supported(url)) return "only mqtt:// and mqtts:// are supported";
    if (url.size() <= scheme(url).size() + 3) return "no host";
    return "";
}

}  // namespace MqttUrl
