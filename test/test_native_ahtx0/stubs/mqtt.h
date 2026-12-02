#pragma once
#include <cstdint>
#include <string>

const char* const EC_NONE = "";
bool pub(const char* topic, uint8_t qos, bool retain, const char* payload, size_t length = 0);
bool sendSensorDiscovery(const std::string& name, const std::string& entityCategory, const std::string& devClass, const std::string& units, bool frcUpdate = false);
