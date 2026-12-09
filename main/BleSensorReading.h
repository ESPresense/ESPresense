#pragma once
#include <cstdint>
#include <math.h>

// Missing fields stay unset; zero is a valid temperature, humidity, or battery percentage.
struct BleSensorReading {
    float temp = NAN, humidity = NAN;
    uint16_t mv = 0;
    uint8_t battery = 0xff;
    int8_t lowBattery = -1;
};
