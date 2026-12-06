#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

struct GoveeH5105 {
    float temp = 0, humidity = 0;
    uint8_t battery = 0;
    bool valid = false;
};

// Passive manufacturer data including LE company ID; captures and format:
// https://github.com/Bluetooth-Devices/govee-ble/blob/main/tests/test_parser.py
inline bool parseGoveeH5105(const std::string& name, const uint8_t* d, size_t len, GoveeH5105& out) {
    out = GoveeH5105{};
    if (name.compare(0, 8, "GVH5105_") != 0 && name.compare(0, 12, "Govee_H5105_") != 0) return false;
    // Some captures append an Apple INTELLI_ROCKS iBeacon manufacturer field.
    const uint8_t apple[] = {0x4c, 0x00, 0x02, 0x15};
    if (len == 33 && std::memcmp(d + 8, apple, 4) == 0 &&
        std::memcmp(d + 12, "INTELLI_ROCKS_HWP", 17) == 0) len = 8;
    if (len != 8 || d[0] != 0x01 || d[1] != 0x00 || d[2] != 0x01 || d[3] != 0x01) return false;
    // Bit 23 is the sign; magnitude packs temperature tenths * 1000 + humidity tenths.
    const uint32_t packed = (uint32_t(d[4]) << 16) | (uint32_t(d[5]) << 8) | d[6];
    const uint32_t magnitude = packed & 0x7fffff;
    out.temp = (magnitude / 1000) / 10.0f;
    if (packed & 0x800000) out.temp = -out.temp;
    out.humidity = (magnitude % 1000) / 10.0f;
    // Battery bit 7 indicates a sensor error; the low seven bits remain a percentage.
    out.battery = d[7] & 0x7f;
    out.valid = !(d[7] & 0x80) && out.temp >= -40 && out.temp <= 100 && out.humidity <= 100;
    return out.battery <= 100;
}
