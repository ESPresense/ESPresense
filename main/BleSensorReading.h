#pragma once
#include <cstdint>
#include <math.h>

#ifndef BLE_AXIS
#define BLE_AXIS 0
#endif

// Missing fields stay unset; zero is a valid temperature, humidity, or battery percentage.
struct BleSensorReading {
    float temp = NAN, humidity = NAN;
    uint16_t mv = 0;
    uint8_t battery = 0xff;
    int8_t lowBattery = -1;
#if BLE_AXIS
    // Signed milligravity (mg); a stationary axis aligned with gravity is about 1000 mg.
    int16_t accelX = 0, accelY = 0, accelZ = 0;
    bool hasAcceleration = false;
#endif
};
