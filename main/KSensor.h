#pragma once
#include <cstddef>
#include <cstdint>
#include "BleSensorReading.h"

namespace KSensorDetail {
inline int16_t signed16(const uint8_t* d) {
    const uint16_t raw = (uint16_t(d[0]) << 8) | d[1];
    return raw & 0x8000 ? int(raw) - 0x10000 : int(raw);
}

#if BLE_AXIS
inline void acceleration(const uint8_t* d, BleSensorReading& reading) {
    // The vendor reports signed milligravity (mg), not m/s^2.
    reading.accelX = signed16(d);
    reading.accelY = signed16(d + 2);
    reading.accelZ = signed16(d + 4);
    reading.hasAcceleration = true;
}
#endif
}  // namespace KSensorDetail

// Plaintext legacy KKM/BlueCharm KSensor service data (0xFEAA), excluding the UUID.
// Format and field order follow the vendor's KBAdvPacketSensor.parseSensorData:
// https://github.com/kkmhogen/android_kbeaconlib2/blob/main/kbeaconlib2/src/main/java/com/kkmcn/kbeaconlib2/KBAdvPackage/KBAdvPacketSensor.java
// [0] 0x21, [1..2] big-endian sensor mask, then fields in ascending mask-bit order.
// Older firmware uses bit8 as a version tag, so both 21 01 0b and 21 00 0b are valid.
inline bool parseKSensor(const uint8_t* d, size_t len, BleSensorReading& out) {
    out = BleSensorReading{};
    if (!d || len < 3 || d[0] != 0x21) return false;
    const uint16_t mask = (uint16_t(d[1]) << 8) | d[2];
    if (mask & ~uint16_t(0x07ff)) return false;

    // Voltage, temperature, humidity, XYZ, alarm, PIR, lux, VOC/NOX, version,
    // CO2, and history-record count. Validate skipped fields too, before returning any data.
    constexpr uint8_t widths[] = {2, 2, 2, 6, 1, 1, 2, 5, 0, 3, 3};
    size_t expected = 3;
    for (size_t bit = 0; bit < sizeof widths; ++bit)
        if (mask & (uint16_t(1) << bit)) expected += widths[bit];
    if (expected != len) return false;

    BleSensorReading reading;
    size_t i = 3;
    if (mask & 0x01) {
        reading.mv = (uint16_t(d[i]) << 8) | d[i + 1];
        i += 2;
    }
    if (mask & 0x02) {
        reading.temp = KSensorDetail::signed16(d + i) / 256.0f;
        i += 2;
    }
    if (mask & 0x04) {
        // Negative humidity high bytes have vendor-specific CPU/high-temperature meanings.
        // Leave those layouts unsupported instead of publishing them as humidity.
        const uint16_t raw = (uint16_t(d[i]) << 8) | d[i + 1];
        if (raw > 100 * 256) return false;
        reading.humidity = raw / 256.0f;
        i += 2;
    }
#if BLE_AXIS
    if (mask & 0x08) KSensorDetail::acceleration(d + i, reading);
#endif
    out = reading;
    return true;
}

// Plaintext KSensor v2 manufacturer data, including little-endian KKM company ID.
// Vendor KBAdvPacketSensor.parseSensorV2Data: model, voltage BE16, CPU temperature,
// then length/type/value records. The length includes the type byte, not itself.
inline bool parseKSensorV2(const uint8_t* d, size_t len, BleSensorReading& out) {
    out = BleSensorReading{};
    if (!d || len < 7 || d[0] != 0x53 || d[1] != 0x0a || d[2] != 0x24) return false;
    BleSensorReading reading;
    reading.mv = (uint16_t(d[4]) << 8) | d[5];
    // d[6] is CPU temperature, separate from the external sensor temperature below.
    size_t i = 7;
    while (i < len) {
        if (len - i < 2) return false;
        const uint8_t length = d[i++];
        if (!length || length > len - i) return false;
        const uint8_t type = d[i++];
        const size_t size = length - 1;
        size_t expected = 0;
        switch (type) {
            case 0x02: expected = 2; break; // temperature
            case 0x03: expected = 3; break; // temperature and humidity
            case 0x04: expected = 6; break; // XYZ
            case 0x05: case 0x06: expected = 1; break; // alarm, PIR
            case 0x07: expected = 2; break; // lux
            case 0x08: expected = 5; break; // VOC elapsed, VOC, NOX
            case 0x09: case 0x0a: expected = 3; break; // CO2, record count
            default: break; // Unknown values can be skipped using their explicit length.
        }
        if (expected && size != expected) return false;
        if (type == 0x02 || type == 0x03) {
            if (isnan(reading.temp)) reading.temp = KSensorDetail::signed16(d + i) / 10.0f;
            if (type == 0x03) {
                if (d[i + 2] > 100) return false;
                if (isnan(reading.humidity)) reading.humidity = d[i + 2];
            }
#if BLE_AXIS
        } else if (type == 0x04 && !reading.hasAcceleration) {
            KSensorDetail::acceleration(d + i, reading);
#endif
        }
        i += size;
    }
    out = reading;
    return true;
}

// KKM System service data (0xFEAA), excluding the service UUID.
// Known layout: 0x22, model, battery percent, MAC[6], firmware major/minor.
// No optional tail is documented; accept only the complete known layout.
// https://github.com/kkmhogen/android_kbeaconlib2/blob/main/kbeaconlib2/src/main/java/com/kkmcn/kbeaconlib2/KBAdvPackage/KBAdvPacketSystem.java
inline bool parseKSystem(const uint8_t* d, size_t len, BleSensorReading& out) {
    out = BleSensorReading{};
    if (!d || len != 11 || d[0] != 0x22 || d[2] > 100) return false;
    out.battery = d[2];
    return true;
}

// KKM frames under the Eddystone service UUID (0xFEAA), excluding the UUID. KKM reuses
// that UUID with its own frame types; byte zero selects the layout.
inline bool parseKkmServiceData(const uint8_t* d, size_t len, BleSensorReading& out) {
    out = BleSensorReading{};
    if (!d || !len) return false;
    switch (d[0]) {
        case 0x21: return parseKSensor(d, len, out);
        case 0x22: return parseKSystem(d, len, out);
        default: return false;
    }
}
