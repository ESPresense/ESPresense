#pragma once
#include <cstddef>
#include <cstdint>
#include "BleSensorReading.h"

// Unencrypted BTHome service data, excluding the service UUID.
// https://bthome.io/format/ and https://bthome.io/v1/
namespace BTHome {

inline size_t objectSize(uint8_t id) {
    switch (id) {
        case 0x00: case 0x01: case 0x09: case 0x0f: case 0x10: case 0x11:
        case 0x15: case 0x16: case 0x17: case 0x18: case 0x19: case 0x1a:
        case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f: case 0x20:
        case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26:
        case 0x27: case 0x28: case 0x29: case 0x2a: case 0x2b: case 0x2c:
        case 0x2d: case 0x2e: case 0x2f: case 0x3a: case 0x46: case 0x57:
        case 0x58: case 0x59: case 0x60: case 0x64: case 0x65: case 0x67:
            return 1;
        case 0x02: case 0x03: case 0x06: case 0x07: case 0x08: case 0x0c:
        case 0x0d: case 0x0e: case 0x12: case 0x13: case 0x14: case 0x3c:
        case 0x3d: case 0x3f: case 0x40: case 0x41: case 0x43: case 0x44:
        case 0x45: case 0x47: case 0x48: case 0x49: case 0x4a: case 0x51:
        case 0x52: case 0x56: case 0x5a: case 0x5d: case 0x5e: case 0x5f:
        case 0x61: case 0x66: case 0xf0:
            return 2;
        case 0x04: case 0x05: case 0x0a: case 0x0b: case 0x42: case 0x4b:
        case 0xf2:
            return 3;
        case 0x3e: case 0x4c: case 0x4d: case 0x4e: case 0x4f: case 0x50:
        case 0x55: case 0x5b: case 0x5c: case 0x62: case 0x63: case 0xf1:
            return 4;
        default: return 0;
    }
}

// One output per quantity: when a packet carries multiple channels, keep the first.
inline bool measurement(uint8_t id, float value, BleSensorReading& out) {
    switch (id) {
        case 0x01:
            if (value < 0 || value > 100) return false;
            if (out.battery == 0xff) out.battery = value;
            break;
        case 0x02: case 0x45: case 0x57: case 0x58:
            value *= id == 0x02 ? 0.01f : id == 0x45 ? 0.1f : id == 0x57 ? 1 : 0.35f;
            if (isnan(out.temp)) out.temp = value;
            break;
        case 0x03: case 0x2e:
            value *= id == 0x03 ? 0.01f : 1;
            if (value < 0 || value > 100) return false;
            if (isnan(out.humidity)) out.humidity = value;
            break;
        case 0x0c: case 0x4a: {
            value *= id == 0x0c ? 1 : 100;
            if (value < 0 || value > UINT16_MAX) return false;
            if (!out.mv) out.mv = value;
            break;
        }
        case 0x15:
            if (value < 0 || value > 1) return false;
            if (out.lowBattery < 0) out.lowBattery = value;
            break;
        default:
            // Binary measurements have a defined 0/1 encoding, even when not published.
            if ((id >= 0x0f && id <= 0x11) || (id >= 0x16 && id <= 0x2d))
                if (value < 0 || value > 1) return false;
    }
    return true;
}

// Decode 1..8 little-endian bytes without signed shifts or a shift by 64.
inline bool integer(const uint8_t* d, size_t size, bool isSigned, float& value) {
    if (!size || size > sizeof(uint64_t)) return false;
    uint64_t raw = 0;
    for (size_t i = 0; i < size; ++i) raw |= uint64_t(d[i]) << (8 * i);
    if (isSigned && (d[size - 1] & 0x80)) {
        if (size < sizeof raw) raw |= UINT64_MAX << (8 * size);
        value = -1.0f - float(~raw);
    } else {
        value = float(raw);
    }
    return true;
}

inline bool measurement(uint8_t id, const uint8_t* d, BleSensorReading& out) {
    // V2 fixes integer widths and signedness per object ID.
    float value = 0;
    const bool isSigned = id == 0x02 || id == 0x45 || id == 0x57 || id == 0x58;
    const size_t size = objectSize(id);
    if (size && !integer(d, size, isSigned, value)) return false;
    return measurement(id, value, out);
}

inline bool parseV2(const uint8_t* d, size_t len, BleSensorReading& out) {
    out = BleSensorReading{};
    // Version 2, no encryption or reserved bits. Trigger-based advertisements are allowed.
    if (len < 2 || (d[0] & ~0x04) != 0x40) return false;
    BleSensorReading reading;
    size_t i = 1;
    uint8_t previous = 0;
    while (i < len) {
        const uint8_t id = d[i++];
        if (id < previous) return false;
        previous = id;
        size_t size = objectSize(id);
        if (id == 0x53 || id == 0x54 || id == 0x3b) {
            if (i == len) return false;
            const uint8_t length = d[i++];
            if (id == 0x3b && (length & 0xe0)) return false;
            size = length + (id == 0x3b ? 1 : 0);
        } else if (!size) {
            // Unknown object lengths cannot be validated; reject the whole packet.
            return false;
        }
        if (size > len - i) return false;
        if (!measurement(id, d + i, reading)) return false;
        i += size;
    }
    out = reading;
    return true;
}

inline bool parseV1(const uint8_t* d, size_t len, BleSensorReading& out) {
    out = BleSensorReading{};
    if (!len) return false;
    BleSensorReading reading;
    size_t i = 0;
    while (i < len) {
        const uint8_t header = d[i++];
        const size_t size = header & 0x1f;
        const uint8_t type = header >> 5;
        if (!size || size > len - i || type > 4) return false;
        const uint8_t id = d[i++];
        // V1 integer widths and signedness come from the record header, not the v2 table.
        if (id == 0x01 || id == 0x02 || id == 0x03 || id == 0x0c || id == 0x15 || id == 0x2e) {
            float value;
            if (type > 1 || !integer(d + i, size - 1, type == 1, value)) return false;
            if (!measurement(id, value, reading)) return false;
        }
        i += size - 1;
    }
    out = reading;
    return true;
}
}  // namespace BTHome
