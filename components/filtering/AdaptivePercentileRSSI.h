#ifndef ADAPTIVE_PERCENTILE_RSSI_H
#define ADAPTIVE_PERCENTILE_RSSI_H

#include <cstdint>
#include <cmath>

// d = 10^((refRSSI - rssi) / (10 * pathLoss)), as expf so it stays in single precision.
// pow(10, ...) promoted to double and pulled in newlib's 4.5KB __ieee754_pow on every
// advertisement; the C3/C6 have no FPU, so that ran soft-float on the NimBLE host task.
inline float rssiToDistance(float refRSSI, float rssi, float pathLoss) {
    return expf((refRSSI - rssi) * (2.302585093f / (10.0f * pathLoss)));
}

// The last timeWindowMs of RSSI readings for one fingerprint, in a fixed inline array, plus a
// slow stationary estimate that a shorter window overrides when the device moves (#2704). The
// filter's size is a compile-time constant (152 bytes) and nothing in it allocates.
//
// A device that advertises faster than CAPACITY readings per window is thinned: the two
// neighbouring readings standing for the fewest adverts become one slot holding one of them at
// random (weighted by how many adverts each stood for), so the window still spans timeWindowMs,
// and every statistic weights a slot by its advert count, so the window stays an unbiased sample
// of the adverts (its fenced mean an approximation of the one over every advert). Slower devices
// keep every reading.
class AdaptivePercentileRSSI {
public:
    // 32 holds every advert of a 2 Hz device over the default 15 s window, so those keep the same
    // readings, and read the same, as a resizing window that kept them all (the old one started at
    // 20 readings, so briefly dropped some at start-up); on #2704's replay of 2 Hz traces, 24 (120 bytes) adds 13% stationary distance
    // jitter and 48 gains nothing.
#ifdef RSSI_WINDOW_CAPACITY
    static constexpr uint8_t CAPACITY = RSSI_WINDOW_CAPACITY;
#else
    static constexpr uint8_t CAPACITY = 32;
#endif
    // Sample times are 16-bit ms offsets, so the window can't exceed what they can hold.
    // rssi_window_ms is capped at 60000 in BleFingerprintCollection.
    static constexpr uint32_t MAX_WINDOW_MS = 65535;

    // Default matches DEFAULT_RSSI_WINDOW_MS (15000). Prefer passing
    // BleFingerprintCollection::rssiWindowMs so Settings/UI can override.
    explicit AdaptivePercentileRSSI(uint32_t timeWindowMs = 15000);

    // RSSI is stored as integer dBm (what the radio reports), rounded and clamped to int8.
    void addMeasurement(float rssi);
    float getFilteredRSSI() const { return estRssi * (1.0f / 256); }
    float getDistanceVariance(float refRSSI, float pathLossExponent);
    float getRSSIVariance();
    float getMedianIQR(float k = 1.5f);
    uint16_t getReadingCount();
    // Mean gap between the advertisements after the oldest retained slot's newest one, thinned
    // ones included. Adverts merged into that oldest slot are not part of it.
    float getAverageInterval();
    void setTimeWindow(uint32_t newTimeWindowMs);

private:
    friend struct AdaptivePercentileRSSITest;  // host tests inspect the samples

    struct Sample {
        uint16_t t;    // ms after baseMs, of the newest advertisement in the slot
        int8_t rssi;   // dBm, of one of those advertisements
        uint8_t n;     // advertisements this slot stands for, all after the slot before (<= 255)
    };
    struct WindowStats {
        float centre;
        float iqr;
    };

    Sample samples[CAPACITY];  // oldest first
    uint32_t baseMs = 0;       // millis() that Sample::t counts from

    // The estimate. baseline and spread accumulate small increments, so they stay float; the
    // output and the motion weight are only ever overwritten, so they are packed.
    float baseline = 0;        // slow estimate of the stationary signal, dBm
    float spread = 0;          // smoothed interquartile range, dB
    uint32_t ageMs = 0;        // elapsed warm-up, capped at the stationary time constant (4 windows)
    int16_t estRssi = 0;       // what getFilteredRSSI() returns, in 1/256 dBm
    uint16_t motion = 65535;   // weight of the short window, 0..1 as /65535

    uint16_t timeWindowMs;
    uint8_t count = 0;

    void updateEstimate(uint32_t now, uint32_t elapsed, int8_t newest);
    void resetEstimate();
    WindowStats windowStats(uint8_t newestCount, float k) const;
    void removeExpiredReadings(uint32_t currentTime);
    void insertFull(uint16_t newT, int8_t rssi);
    bool live(const Sample& s, uint32_t currentTime) const;
};

#endif
