#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "BleSensorReading.h"

// Passive manufacturer data including LE company ID; captures and format:
// https://github.com/Bluetooth-Devices/govee-ble/blob/main/tests/test_parser.py
inline bool parseGoveeH5105(const uint8_t* d, size_t len, BleSensorReading& out) {
    out = BleSensorReading{};
    // Some captures append an Apple INTELLI_ROCKS iBeacon manufacturer field.
    const uint8_t apple[] = {0x4c, 0x00, 0x02, 0x15};
    if (len == 33 && std::memcmp(d + 8, apple, 4) == 0 &&
        std::memcmp(d + 12, "INTELLI_ROCKS_HWP", 17) == 0) len = 8;
    if (len != 8 || d[0] != 0x01 || d[1] != 0x00 || d[2] != 0x01 || d[3] != 0x01 || (d[7] & 0x80)) return false;
    BleSensorReading reading;
    // Bit 23 is the sign; magnitude packs temperature tenths * 1000 + humidity tenths.
    const uint32_t packed = (uint32_t(d[4]) << 16) | (uint32_t(d[5]) << 8) | d[6];
    const uint32_t magnitude = packed & 0x7fffff;
    reading.temp = (magnitude / 1000) / 10.0f;
    if (packed & 0x800000) reading.temp = -reading.temp;
    reading.humidity = (magnitude % 1000) / 10.0f;
    reading.battery = d[7];
    if (reading.temp < -40 || reading.temp > 100 || reading.humidity > 100 || reading.battery > 100) return false;
    out = reading;
    return true;
}
