#pragma once
// Parses a retained device config payload ({"id":alias,"name":..,"rssi@1m":..,"connect":..})
// into DeviceConfigStore::Fields without allocating: the document lives on the caller's stack
// and a filter keeps only the four keys read here (configs from the companion also carry x, y,
// z and others).
#include <ArduinoJson.h>

#include <string_view>

#include "DeviceConfigStore.h"
#include "rssi.h"

// Four members, an alias and a name of DeviceConfigStore::kMaxField each, and the four keys
// (copied, since the input is read-only).
using DeviceConfigDoc = StaticJsonDocument<JSON_OBJECT_SIZE(4) + 2 * (DeviceConfigStore::kMaxField + 1) + 32>;

// Fills out (views into doc and id). False if the payload has a field too long to hold;
// a malformed payload is otherwise read as far as it parses, as before.
inline bool parseDeviceConfig(std::string_view id, std::string_view json, DeviceConfigDoc& doc, DeviceConfigStore::Fields& out) {
    StaticJsonDocument<JSON_OBJECT_SIZE(4)> filter;
    filter["id"] = true;
    filter["name"] = true;
    filter["rssi@1m"] = true;
    filter["connect"] = true;
    if (deserializeJson(doc, json.data(), json.size(), DeserializationOption::Filter(filter)) == DeserializationError::NoMemory)
        return false;

    out = {id, {}, {}, NO_RSSI, false};
    // Views from JsonString keep their length, so an escaped NUL (\u0000) doesn't cut them short.
    if (doc.containsKey("id")) {
        JsonString alias = doc["id"].as<JsonString>();
        std::string_view a(alias.c_str() ? alias.c_str() : "", alias.c_str() ? alias.size() : 0);
        if (alias.c_str() && id != a) out.alias = a;
    }
    if (doc.containsKey("rssi@1m"))
        out.calRssi = doc["rssi@1m"].as<rssi1m_t>();
    if (doc.containsKey("name")) {
        JsonString name = doc["name"].as<JsonString>();
        if (name.c_str()) out.name = std::string_view(name.c_str(), name.size());
    }
    if (doc.containsKey("connect") && doc["connect"].is<bool>())
        out.allowConnect = doc["connect"].as<bool>();
    return true;
}
