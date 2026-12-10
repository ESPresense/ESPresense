#pragma once
#include <cstdint>
// CRC-16/KERMIT-style bitwise CRC; the tests only need it to be deterministic.
inline uint16_t esp_crc16_le(uint16_t crc, const uint8_t *buf, uint32_t len) {
    crc = ~crc;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1;
    }
    return ~crc;
}
