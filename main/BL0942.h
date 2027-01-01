#pragma once
#include <cstddef>
#include <cstdint>

#include "CSE7766.h"

// BL0942 (Shelly Gen4 plugs), 9600 8N1: answers the request 58 AA with a 23-byte frame, all
// values little-endian. Decoding and the references follow ESPHome's bl0942 component.
//   [0] 0x55  [1..3] I rms  [4..6] V rms  [7..9] I fast rms  [10..12] power (signed)
//   [13..15] CF pulse count  [16..17] period  [18..21] status  [22] ~(0x58 + sum of 0..21)
// The chip isn't calibrated: readings are counts, divided by the board's references.
// No hardware here, so it runs in the host tests.

constexpr uint8_t BL0942_REQUEST[] = {0x58, 0xAA};
// Unlock the registers, then reset, so settings left by other firmware don't carry over.
constexpr uint8_t BL0942_RESET[] = {0xA8, 0x1D, 0x55, 0x00, 0x00, 0xE5, 0xA8, 0x1C, 0x5A, 0x5A, 0x5A, 0x2D};
constexpr size_t BL0942_FRAME = 23;

inline uint32_t bl24(const uint8_t* f, size_t i) { return f[i] | (uint32_t)f[i + 1] << 8 | (uint32_t)f[i + 2] << 16; }

// True when f[0..22] is a valid frame; fills out. cfPulses is the low 16 bits of the counter.
inline bool blDecode(const uint8_t* f, float voltageRef, float currentRef, CseReading& out) {
    if (f[0] != 0x55) return false;
    uint8_t sum = BL0942_REQUEST[0];
    for (size_t i = 0; i < BL0942_FRAME - 1; i++) sum += f[i];
    if ((uint8_t)~sum != f[BL0942_FRAME - 1]) return false;

    float powerRef = voltageRef * currentRef * 3537.0f / 305978.0f / 73989.0f;
    int32_t watt = (int32_t)(bl24(f, 10) << 8) >> 8;
    out = {};
    out.current = bl24(f, 1) / currentRef;
    out.voltage = bl24(f, 4) / voltageRef;
    out.power = watt / powerRef;
    out.cfPulses = (uint16_t)bl24(f, 13);
    out.joulesPerPulse = 419430.4f / powerRef;
    return true;
}
