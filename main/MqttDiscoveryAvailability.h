#pragma once

#include <ArduinoJson.h>
#include <string>

// Room names and board metadata are copied into the shared discovery document.
constexpr size_t DISCOVERY_JSON_CAPACITY = 1536;

inline bool discoveryComplete(const JsonDocument& doc)
{
    return !doc.overflowed();
}

// Configure either the node status alone or both node and sensor status.
inline void setSensorAvailability(JsonDocument& doc, const std::string& sensorAvailability)
{
    if (sensorAvailability.empty()) {
        doc["avty_t"] = "~/status";
        return;
    }

    auto availability = doc["avty"].to<JsonArray>();
    availability.createNestedObject()["t"] = "~/status";
    availability.createNestedObject()["t"] = sensorAvailability;
    doc["avty_mode"] = "all";
}
