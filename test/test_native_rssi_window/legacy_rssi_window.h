// The filter as it was before the fixed-size window (origin/main b3e164b, with #2704's estimator),
// renamed, kept so the tests can compare the two on the same input. Unchanged otherwise.
#pragma once
#include <cstdlib>
template <typename T> static inline T constrain(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }

class LegacyRSSIWindow {
public:
    // Default matches DEFAULT_RSSI_WINDOW_MS (15000). Prefer passing
    // BleFingerprintCollection::rssiWindowMs so Settings/UI can override.
    LegacyRSSIWindow(uint32_t timeWindowMs = 15000, uint16_t initialMaxReadings = 20);
    ~LegacyRSSIWindow();

    LegacyRSSIWindow(const LegacyRSSIWindow& other);
    LegacyRSSIWindow& operator=(const LegacyRSSIWindow& other);

    void addMeasurement(float rssi);
    float getFilteredRSSI() const { return estimate.rssi; }
    float getDistanceVariance(float refRSSI, float pathLossExponent);
    float getRSSIVariance();
    float getMedianIQR(float k = 1.5f);
    uint16_t getReadingCount();
    float getAverageInterval();
    void setTimeWindow(uint32_t newTimeWindowMs);

private:
    struct Reading {
        float rssi;
        uint32_t timestamp;
    };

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
LegacyRSSIWindow::LegacyRSSIWindow(uint32_t timeWindowMs, uint16_t initialMaxReadings)
    : timeWindowMs(timeWindowMs),
      maxReadings(constrain(initialMaxReadings, MIN_READINGS, MAX_READINGS)),
      head(0),
      tail(0),
      count(0),
      lastRateCheck(0) {
    readings = new Reading[maxReadings];
}

LegacyRSSIWindow::~LegacyRSSIWindow() {
    delete[] readings;
}

LegacyRSSIWindow::LegacyRSSIWindow(const LegacyRSSIWindow& other)
    : timeWindowMs(other.timeWindowMs),
      maxReadings(other.maxReadings),
      head(other.head),
      tail(other.tail),
      count(other.count),
      lastRateCheck(other.lastRateCheck),
      estimate(other.estimate) {

    // Allocate new memory and copy the readings
    readings = new Reading[maxReadings];

    // Deep copy the readings array
    for (uint16_t i = 0; i < maxReadings; i++) {
        readings[i] = other.readings[i];
    }
}

LegacyRSSIWindow& LegacyRSSIWindow::operator=(const LegacyRSSIWindow& other) {
    if (this != &other) {
        // Handle self-assignment

        // Clean up existing resources
        delete[] readings;

        // Copy all member variables
        timeWindowMs = other.timeWindowMs;
        maxReadings = other.maxReadings;
        head = other.head;
        tail = other.tail;
        count = other.count;
        estimate = other.estimate;
        lastRateCheck = other.lastRateCheck;

        // Allocate new memory and copy the readings
        readings = new Reading[maxReadings];

        // Deep copy the readings array
        for (uint16_t i = 0; i < maxReadings; i++) {
            readings[i] = other.readings[i];
        }
    }
    return *this;
}

void LegacyRSSIWindow::addMeasurement(float rssi) {
    uint32_t currentTime = millis();
    const uint32_t elapsed = count ? currentTime - readings[(head + maxReadings - 1) % maxReadings].timestamp : 0;

    // Add new reading to the circular buffer
    if (count < maxReadings) {
        readings[head] = {rssi, currentTime};
        head = (head + 1) % maxReadings;
        count++;
    } else {
        readings[head] = {rssi, currentTime};
        head = (head + 1) % maxReadings;
        tail = (tail + 1) % maxReadings;
    }

    // Remove expired readings
    removeExpiredReadings(currentTime);

    updateEstimate(currentTime, elapsed);

    // Periodically check and adjust buffer size based on incoming rate
    if (currentTime - lastRateCheck > RATE_CHECK_INTERVAL_MS) {
        adjustBufferSize(currentTime);
        lastRateCheck = currentTime;
    }
}

void LegacyRSSIWindow::removeExpiredReadings(uint32_t currentTime) {
    while (count > 0) {
        uint32_t age = currentTime - readings[tail].timestamp;

        if (age > timeWindowMs) {
            tail = (tail + 1) % maxReadings;
            count--;
        } else {
            break;
        }
    }
}

void LegacyRSSIWindow::adjustBufferSize(uint32_t currentTime) {
    // No readings means no rate to estimate, and readings[tail] may be uninitialised.
    if (count == 0) return;

    // Calculate the rate of incoming readings (readings per second)
    float elapsedSeconds = (currentTime - readings[tail].timestamp) / 1000.0f;
    if (elapsedSeconds <= 0) return;

    float readingsPerSecond = count / elapsedSeconds;

    // Calculate ideal buffer size based on rate and time window
    float desired = ceilf(readingsPerSecond * (timeWindowMs / 1000.0f)) * 1.5f;
    uint16_t idealSize = static_cast<uint16_t>(constrain(desired, float(MIN_READINGS), float(MAX_READINGS)));

    // Only resize if there's a significant difference
    if (abs(idealSize - maxReadings) > maxReadings / 4) {
        resizeBuffer(idealSize);
    }
}

void LegacyRSSIWindow::resizeBuffer(uint16_t newSize) {
    // Create new buffer
    Reading* newReadings = new Reading[newSize];

    // Copy existing readings to new buffer
    uint16_t newCount = std::min(count, newSize);
    uint16_t oldIdx = (tail + count - newCount) % maxReadings; // Start from most recent if we need to drop old readings

    for (uint16_t i = 0; i < newCount; i++) {
        newReadings[i] = readings[oldIdx];
        oldIdx = (oldIdx + 1) % maxReadings;
    }

    // Update pointers
    delete[] readings;
    readings = newReadings;
    maxReadings = newSize;
    head = newCount % newSize;
    tail = 0;
    count = newCount;
}

void LegacyRSSIWindow::updateEstimate(uint32_t now, uint32_t elapsed) {
    if (count == 1 || elapsed >= timeWindowMs) {
        estimate = {};
        estimate.rssi = estimate.baseline = readings[(head + maxReadings - 1) % maxReadings].rssi;
        return;
    }

    const WindowStats full = windowStats(count, 1.5f);
    const uint32_t recentMs = std::min<uint32_t>(7500, timeWindowMs / 2);
    if (elapsed) {
        const uint32_t noiseMs = std::min(timeWindowMs, estimate.ageMs);
        estimate.spread += (full.iqr - estimate.spread) * (float(elapsed) / (noiseMs + elapsed));
    }
    // Warm up from the observed centre. Once settled, use a four-window time
    // constant (60 s by default) independent of the advertiser's packet rate.
    if (estimate.ageMs < recentMs)
        estimate.baseline = full.centre;
    else if (elapsed)
        estimate.baseline += (full.centre - estimate.baseline) * (float(elapsed) / (estimate.ageMs + elapsed));
    estimate.ageMs = std::min(4 * timeWindowMs, estimate.ageMs + elapsed);

    // Keep at least five packets in the short window when the raw window allows.
    uint16_t recent = 0, idx = head;
    while (recent < count) {
        idx = idx == 0 ? maxReadings - 1 : idx - 1;
        if (recent >= 5 && now - readings[idx].timestamp > recentMs) break;
        ++recent;
    }
    const WindowStats fast = recent == count ? full : windowStats(recent, 1.5f);

    // The full window detects a sustained shift even on a noisy link. The shorter
    // one can catch a large step sooner, so demand a larger displacement from it.
    // A fourth-power weight suppresses small residuals and approaches one smoothly.
    auto movementWeight = [&](float centre, float scale) {
        const float ratio = (centre - estimate.baseline) / scale;
        const float square = ratio * ratio;
        const float fourth = square * square;
        return fourth / (1.0f + fourth);
    };
    const float fullWeight = movementWeight(full.centre, std::max(1.5f, 0.5f * estimate.spread));
    const float fastWeight = movementWeight(fast.centre, std::max(3.0f, 0.75f * std::max(estimate.spread, fast.iqr)));
    // Keep following a moving target through brief reversals. Release back toward
    // the stationary estimate over two windows as evidence of movement subsides.
    const float releaseMs = 2.0f * timeWindowMs;
    const float previousWeight = estimate.motion * (releaseMs / (releaseMs + elapsed));
    estimate.motion = std::max(previousWeight, std::max(fullWeight, fastWeight));
    estimate.rssi = estimate.baseline + estimate.motion * (fast.centre - estimate.baseline);
}

float LegacyRSSIWindow::getMedianIQR(float k) {
    return windowStats(count, k).centre;
}

LegacyRSSIWindow::WindowStats LegacyRSSIWindow::windowStats(uint16_t count, float k) const {
    if (count == 0) return {};

    // 1) Copy the requested number of newest readings into a scratch array. This runs on every advertisement, so a
    // new[]/delete[] here was up to 800 bytes of heap churn per advert (#2309). The constructor
    // caps maxReadings at MAX_READINGS, so the buffer always fits.
    // ponytail: one shared buffer, only safe while BleFingerprint::seen() on the NimBLE host task
    // is the sole caller; give each caller its own buffer if that ever changes.
    static float vals[MAX_READINGS];
    uint16_t idx = (head + maxReadings - count) % maxReadings;

    for (uint16_t i = 0; i < count; ++i) {
        vals[i] = readings[idx].rssi;
        idx = (idx + 1) % maxReadings;
    }

    // 2) Sort
    std::sort(vals, vals + count);

    auto interp = [&](float p) -> float {
        float pos   = p * (count - 1);            // rank (0-based)
        uint16_t lo = static_cast<uint16_t>(pos);
        float frac  = pos - lo;
        return (lo + 1 < count)
               ? vals[lo] * (1 - frac) + vals[lo + 1] * frac
               : vals[lo];
    };

    float q1  = interp(0.25f);
    float med = interp(0.50f);
    float q3  = interp(0.75f);
    float iqr = q3 - q1;

    float lower = q1 - k * iqr;
    float upper = q3 + k * iqr;

    // 3) Mean of values inside Tukey fence
    float sum = 0.0f;
    uint16_t survivors = 0;
    for (uint16_t i = 0; i < count; ++i) {
        if (vals[i] >= lower && vals[i] <= upper) {
            sum += vals[i];
            ++survivors;
        }
    }

    return {survivors ? sum / survivors : med, iqr};
}

uint16_t LegacyRSSIWindow::getReadingCount() {
    return count;
}

float LegacyRSSIWindow::getAverageInterval() {
    if (count < 2) return 0;

    uint32_t firstTimestamp = readings[tail].timestamp;
    uint32_t lastTimestamp = readings[(head + maxReadings - 1) % maxReadings].timestamp;

    return (lastTimestamp - firstTimestamp) / (float)(count - 1);
}

void LegacyRSSIWindow::setTimeWindow(uint32_t newTimeWindowMs) {
    // Called on every advertisement, so the common case (unchanged window) must be free.
    if (newTimeWindowMs == timeWindowMs) return;
    timeWindowMs = newTimeWindowMs;

    // A new window changes both what counts as expired and the ideal buffer size, so re-evaluate
    // now instead of waiting for the next addMeasurement() rate check. One timestamp for both, and
    // reset lastRateCheck so that next advert does not immediately resize again.
    uint32_t now = millis();
    removeExpiredReadings(now);
    estimate = {};
    if (count > 0) updateEstimate(now, 0);
    adjustBufferSize(now);
    lastRateCheck = now;
}

float LegacyRSSIWindow::getRSSIVariance() {
    if (count < 2) return 0;

    uint32_t currentTime = millis();
    uint16_t validCount = 0;
    float sum = 0;
    float sumSquared = 0;

    uint16_t idx = tail;

    // Calculate sum and sum of squares in one pass
    for (uint16_t i = 0; i < count; i++) {
        uint32_t age = currentTime - readings[idx].timestamp;

        // Include only readings within the time window
        if (age <= timeWindowMs) {
            sum += readings[idx].rssi;
            sumSquared += readings[idx].rssi * readings[idx].rssi;
            validCount++;
        }

        idx = (idx + 1) % maxReadings;
    }

    if (validCount < 2) return 0;

    // Calculate variance using the computational formula: Var(X) = E(X²) - (E(X))²
    float mean = sum / validCount;
    float variance = (sumSquared / validCount) - (mean * mean);

    // Handle potential floating-point errors that might result in tiny negative values
    return variance < 0 ? 0 : variance;
}

float LegacyRSSIWindow::getDistanceVariance(float refRSSI, float pathLossExponent) {
    if (count < 2) return 0;

    uint32_t currentTime = millis();
    uint16_t validCount = 0;
    float sumDistance = 0;
    float sumDistanceSquared = 0;

    uint16_t idx = tail;

    // Calculate sum and sum of squares of distances in one pass
    for (uint16_t i = 0; i < count; i++) {
        uint32_t age = currentTime - readings[idx].timestamp;

        // Include only readings within the time window
        if (age <= timeWindowMs) {
            // Convert RSSI to distance
            float distance = rssiToDistance(refRSSI, readings[idx].rssi, pathLossExponent);

            sumDistance += distance;
            sumDistanceSquared += distance * distance;
            validCount++;
        }

        idx = (idx + 1) % maxReadings;
    }

    if (validCount < 2) return 0;

    // Calculate variance using the computational formula: Var(d) = E(d²) - (E(d))²
    float meanDistance = sumDistance / validCount;
    float varianceDistance = (sumDistanceSquared / validCount) - (meanDistance * meanDistance);

    // Handle potential floating-point errors
    return varianceDistance < 0 ? 0 : varianceDistance;
}
