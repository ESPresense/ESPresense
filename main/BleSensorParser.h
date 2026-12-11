#pragma once
#include "BTHome.h"
#include "GoveeH5105.h"
#include "KSensor.h"
#include "TeltonikaEye.h"

// Manufacturer data includes the little-endian Bluetooth company ID.
// False means unrecognized or invalid; out then contains no readings.
inline bool parseBleSensorManufacturerData(const uint8_t* data, size_t len, BleSensorReading& out) {
    out = BleSensorReading{};
    if (len < 2) return false;
    const uint16_t manufacturer = uint16_t(data[0]) | (uint16_t(data[1]) << 8);
    switch (manufacturer) {
        case 0x0001: return parseGoveeH5105(data, len, out);
        case 0x089a: return parseTeltonikaEye(data, len, out);
        case 0x0a53: return parseKSensorV2(data, len, out);
        default: return false;
    }
}

inline bool parseBleSensorServiceData(uint16_t uuid, const uint8_t* data, size_t len, BleSensorReading& out) {
    out = BleSensorReading{};
    switch (uuid) {
        case 0xfcd2: return BTHome::parseV2(data, len, out);
        case 0x181c: return BTHome::parseV1(data, len, out);
        case 0xfeaa: return parseKkmServiceData(data, len, out);
        // Encrypted v1 (0x181e) and encrypted v2 require a configured key; never read as plaintext.
        default: return false;
    }
}
