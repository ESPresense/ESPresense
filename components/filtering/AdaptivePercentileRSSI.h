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

class AdaptivePercentileRSSI {
public:
    // Default matches DEFAULT_RSSI_WINDOW_MS (15000). Prefer passing
    // BleFingerprintCollection::rssiWindowMs so Settings/UI can override.
    AdaptivePercentileRSSI(uint32_t timeWindowMs = 15000, uint16_t initialMaxReadings = 20);
    ~AdaptivePercentileRSSI();

    AdaptivePercentileRSSI(const AdaptivePercentileRSSI& other);
    AdaptivePercentileRSSI& operator=(const AdaptivePercentileRSSI& other);

    void addMeasurement(int8_t rssi);
    float getFilteredRSSI() const { return estimate.rssi; }
    float getMotionWeight() const { return estimate.motion; }
    float getDistanceVariance(float refRSSI, float pathLossExponent);
    float getRSSIVariance();
    float getMedianIQR(float k = 1.5f);
    uint16_t getReadingCount();
    float getAverageInterval();
    void setTimeWindow(uint32_t newTimeWindowMs);

private:
    // A retained window spans at most 60 seconds. Reconstruct timestamps
    // relative to the newest reading before advancing that full-width anchor.
    struct __attribute__((packed)) Reading {
        uint16_t timestamp;
        int8_t rssi;
    };

    static_assert(sizeof(Reading) == 3);
    static constexpr uint32_t MAX_WINDOW_MS = 60000;
    uint32_t newestTimestamp = 0;
    uint32_t timestampAt(uint16_t index) const {
        return newestTimestamp - static_cast<uint16_t>(newestTimestamp - readings[index].timestamp);
    }

    static constexpr uint16_t MIN_READINGS = 10;
    static constexpr uint16_t MAX_READINGS = 200;
    static constexpr uint32_t RATE_CHECK_INTERVAL_MS = 10000; // Check rate every 10 seconds

    Reading* readings;      // Dynamic array for readings
    uint32_t timeWindowMs;  // Time window in milliseconds
    uint16_t maxReadings;   // Current maximum readings
    uint16_t head;          // Next insertion slot
    uint16_t tail;          // Index for oldest reading
    uint16_t count;         // Current number of readings
    uint32_t lastRateCheck; // Timestamp of last rate check

    struct {
        float rssi = 0;
        float motion = 1;     // weight of the short window, from 0 to 1
        float spread = 0;     // smoothed interquartile range in dB
        float baseline = 0;   // slow estimate of the stationary signal
        uint32_t ageMs = 0;   // elapsed warmup, capped at the stationary time constant
    } estimate;
    struct WindowStats {
        float centre;
        float iqr;
    };

    void updateEstimate(uint32_t now, uint32_t elapsed);
    WindowStats windowStats(uint16_t newestCount, float k) const;

    void removeExpiredReadings(uint32_t currentTime);
    void adjustBufferSize(uint32_t currentTime);
    void resizeBuffer(uint16_t newSize);
};

#endif
