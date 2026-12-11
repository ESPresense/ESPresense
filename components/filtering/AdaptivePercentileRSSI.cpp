#include "AdaptivePercentileRSSI.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <type_traits>
#include "esp_timer.h"
static inline uint32_t millis() { return (uint32_t)(esp_timer_get_time() / 1000); }

// Per-fingerprint filter memory is this, always: 4 bytes per sample plus 24 of header and estimate
// (152 bytes at the default 32), one heap block. The window it replaced was a 40 B object plus a
// second heap block of 8-byte readings, resized every 10 s between 10 and 200 readings (80 B to
// 1.6 KB) with new before delete: 120 B to 1,640 B in two blocks, 200 B for a 1 Hz device.
static_assert(sizeof(AdaptivePercentileRSSI) <= 4 * AdaptivePercentileRSSI::CAPACITY + 24,
              "RSSI filter grew: fingerprint memory is a fixed budget (AGENTS.md)");
// The samples are inline and copying is memberwise, so creating, copying (setInitial) and
// destroying a filter never touch the heap: the caller's one malloc is the only allocation and the
// only thing that can fail. Keep it that way. With exceptions off, any new inside the filter
// (nothrow included: libstdc++ builds it on the throwing new, whose throw is an abort() stub)
// would abort on a full heap.
static_assert(std::is_trivially_copyable<AdaptivePercentileRSSI>::value &&
                  std::is_trivially_destructible<AdaptivePercentileRSSI>::value,
              "AdaptivePercentileRSSI must not own heap memory");
static_assert(AdaptivePercentileRSSI::CAPACITY >= 4, "window needs a few samples for quartiles");

static inline uint32_t clampWindow(uint32_t ms) {
    return ms > AdaptivePercentileRSSI::MAX_WINDOW_MS ? AdaptivePercentileRSSI::MAX_WINDOW_MS : ms;
}

AdaptivePercentileRSSI::AdaptivePercentileRSSI(uint32_t timeWindowMs)
    : timeWindowMs((uint16_t)clampWindow(timeWindowMs)) {}

// A sample's age is (now - baseMs) - t in uint32, so millis() wrapping is harmless. A sample that
// would be in the future (clock went backwards) wraps to a huge age and counts as expired.
bool AdaptivePercentileRSSI::live(const Sample& s, uint32_t currentTime) const {
    return (currentTime - baseMs) - s.t <= timeWindowMs;
}

void AdaptivePercentileRSSI::removeExpiredReadings(uint32_t currentTime) {
    uint8_t drop = 0;
    while (drop < count && !live(samples[drop], currentTime)) drop++;
    if (!drop) return;
    count -= drop;
    memmove(samples, samples + drop, count * sizeof(Sample));
}

// ponytail: one shared generator, only safe while seen() on the NimBLE host task is the sole
// caller, like the scratch buffer in getMedianIQR().
static uint32_t nextRandom() {
    static uint32_t x = 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

// Add a reading at newT to a full window by merging two neighbouring slots: the pair standing for
// the fewest adverts between them, and of those the closest in time (then the newest). Slots then
// stand for about equally many adverts, which for a steady advertiser is also about even spacing
// across the window, and the statistics' effective sample size stays near CAPACITY. Merging the
// newest slot merges it with the new reading.
//
// The merged slot keeps the newer slot's time and the sum of the advert counts, so
// getAverageInterval() still counts every advertisement. Its RSSI is one of the two, picked at
// random weighted by those counts, so every slot holds a uniformly random one of the adverts it
// stands for. Keeping a fixed one would bias the window whenever the level follows the timing:
// the last member of every burst would win (several advertising sets at different TX power), and
// evenly spaced survivors line up with the scanner's 240 ms 37/38/39 channel cycle and stick to
// one channel.
//
// A slot counts at most 255 adverts, so a pair that would exceed it is never merged. Once every
// pair would (more than ~CAPACITY x 128 adverts in the window: ~200/s at 15 s, ~50/s at 60 s),
// the oldest slot is dropped instead, as it is the next to expire anyway. Counts stay exact and
// getAverageInterval() never includes the oldest slot's count, so only the time the window covers
// shrinks, and only for as long as the device advertises that fast.
void AdaptivePercentileRSSI::insertFull(uint16_t newT, int8_t rssi) {
    uint8_t victim = 0;  // merge samples[victim] into the next newer slot (or the new reading)
    uint32_t best = UINT32_MAX;
    for (uint8_t i = 0; i < count; i++) {
        bool last = i + 1 == count;
        uint32_t adverts = (uint32_t)samples[i].n + (last ? 1 : samples[i + 1].n);
        if (adverts > 255) continue;
        uint32_t gap = (uint16_t)((last ? newT : samples[i + 1].t) - samples[i].t);
        uint32_t cost = adverts << 16 | gap;
        if (cost <= best) {  // ties go to the newer pair
            best = cost;
            victim = i;
        }
    }
    if (best == UINT32_MAX) {  // every pair is full: drop the oldest
        count--;
        memmove(samples, samples + 1, count * sizeof(Sample));
        samples[count++] = {newT, rssi, 1};
        return;
    }
    Sample gone = samples[victim];
    memmove(samples + victim, samples + victim + 1, (count - 1 - victim) * sizeof(Sample));
    samples[count - 1] = {newT, rssi, 1};
    Sample& merged = samples[victim];  // the next newer slot, or the new reading if the newest went
    uint32_t total = (uint32_t)gone.n + merged.n;
    if (nextRandom() % total < gone.n) merged.rssi = gone.rssi;
    merged.n = (uint8_t)total;
}

void AdaptivePercentileRSSI::addMeasurement(float rssi) {
    uint32_t currentTime = millis();
    // Since the previous advert, even if it is about to expire.
    const uint32_t elapsed = count ? currentTime - (baseMs + samples[count - 1].t) : 0;
    removeExpiredReadings(currentTime);

    if (count == 0) baseMs = currentTime;
    uint32_t offset = currentTime - baseMs;
    if (offset > 0xFFFF) {
        // Rebase on the oldest live sample. It is at most timeWindowMs <= MAX_WINDOW_MS old, so
        // every offset fits again. Runs about once a minute for a device that stays in range.
        uint16_t shift = samples[0].t;
        for (uint8_t i = 0; i < count; i++) samples[i].t -= shift;
        baseMs += shift;
        offset -= shift;
    }

    long r = lroundf(rssi);
    int8_t value = (int8_t)std::min(127L, std::max(-128L, r));
    if (count == CAPACITY) insertFull((uint16_t)offset, value);
    else samples[count++] = {(uint16_t)offset, value, 1};

    updateEstimate(currentTime, elapsed, value);
}

void AdaptivePercentileRSSI::resetEstimate() {
    baseline = spread = 0;
    ageMs = 0;
    estRssi = 0;
    motion = 65535;
}

// #2704's estimator: a stationary link settles toward a slow average of the fenced mean; when the
// full window or a shorter recent one moves away from that baseline by enough relative to the
// link's noise, the estimate follows the shorter window.
void AdaptivePercentileRSSI::updateEstimate(uint32_t now, uint32_t elapsed, int8_t newest) {
    if (count == 1 || elapsed >= timeWindowMs) {
        resetEstimate();
        baseline = newest;
        estRssi = (int16_t)(newest * 256);
        return;
    }

    const WindowStats full = windowStats(count, 1.5f);
    const uint32_t recentMs = std::min<uint32_t>(7500, timeWindowMs / 2);
    if (elapsed) {
        const uint32_t noiseMs = std::min<uint32_t>(timeWindowMs, ageMs);
        spread += (full.iqr - spread) * (float(elapsed) / (noiseMs + elapsed));
    }
    // Warm up from the observed centre. Once settled, use a four-window time
    // constant (60 s by default) independent of the advertiser's packet rate.
    if (ageMs < recentMs)
        baseline = full.centre;
    else if (elapsed)
        baseline += (full.centre - baseline) * (float(elapsed) / (ageMs + elapsed));
    ageMs = std::min<uint32_t>(4u * timeWindowMs, ageMs + elapsed);

    // Keep at least five slots in the short window when the raw window allows.
    const uint32_t nowOffset = now - baseMs;
    uint8_t recent = 0;
    while (recent < count) {
        if (recent >= 5 && nowOffset - samples[count - 1 - recent].t > recentMs) break;
        ++recent;
    }
    const WindowStats fast = recent == count ? full : windowStats(recent, 1.5f);

    // The full window detects a sustained shift even on a noisy link. The shorter
    // one can catch a large step sooner, so demand a larger displacement from it.
    // A fourth-power weight suppresses small residuals and approaches one smoothly.
    auto movementWeight = [&](float centre, float scale) {
        const float ratio = (centre - baseline) / scale;
        const float square = ratio * ratio;
        const float fourth = square * square;
        return fourth / (1.0f + fourth);
    };
    const float fullWeight = movementWeight(full.centre, std::max(1.5f, 0.5f * spread));
    const float fastWeight = movementWeight(fast.centre, std::max(3.0f, 0.75f * std::max(spread, fast.iqr)));
    // Keep following a moving target through brief reversals. Release back toward
    // the stationary estimate over two windows as evidence of movement subsides.
    const float releaseMs = 2.0f * timeWindowMs;
    const float held = motion * (releaseMs / (releaseMs + elapsed));  // in 1/65535 steps
    const float evidence = std::min(1.0f, std::max(fullWeight, fastWeight));
    const float weight = std::max(held * (1.0f / 65535), evidence);
    // Round the held weight down: rounded to nearest, a decay smaller than half a step would
    // round back up every update, and a fast advertiser's weight would never release.
    motion = (uint16_t)std::max(floorf(held), (float)lroundf(evidence * 65535));
    const float estimate = baseline + weight * (fast.centre - baseline);
    estRssi = (int16_t)std::min(32767L, std::max(-32768L, lroundf(estimate * 256)));
}

// Every statistic below weights a slot by the adverts it stands for (n): each slot holds a random
// one of its adverts, so the window is read as that value repeated n times. Unweighted, a burst
// member that tends to stay alone (n = 1) would count as much as a merged pair. With nothing
// thinned every n is 1 and these are the plain statistics over the readings. Unbiased slots do
// not make the Tukey-fenced mean exact: a merge can move a quartile across a level boundary, so
// for a thinned device the fenced mean is an approximation of the one over every advert.
float AdaptivePercentileRSSI::getMedianIQR(float k) {
    return windowStats(count, k).centre;
}

// The Tukey-fenced mean and the IQR of the newest newestCount slots.
AdaptivePercentileRSSI::WindowStats AdaptivePercentileRSSI::windowStats(uint8_t newestCount, float k) const {
    if (newestCount == 0) return {0, 0};

    // 1) Copy the slots into a scratch array. This runs on every advertisement, so it must not
    // allocate (#2309). The window is at most CAPACITY slots, so the buffer always fits.
    // ponytail: one shared buffer, only safe while BleFingerprint::seen() on the NimBLE host task
    // is the sole caller; give each caller its own buffer if that ever changes.
    static Sample vals[CAPACITY];
    uint32_t total = 0;
    for (uint8_t i = 0; i < newestCount; ++i) {
        vals[i] = samples[count - newestCount + i];
        total += vals[i].n;
    }

    // 2) Sort
    std::sort(vals, vals + newestCount, [](const Sample& a, const Sample& b) { return a.rssi < b.rssi; });

    // The value at a 0-based rank among the total adverts, each slot repeated n times.
    auto at = [&](uint32_t rank) -> float {
        uint8_t i = 0;
        while (rank >= vals[i].n) rank -= vals[i++].n;
        return vals[i].rssi;
    };
    auto interp = [&](float p) -> float {
        float pos   = p * (total - 1);            // rank (0-based)
        uint32_t lo = static_cast<uint32_t>(pos);
        float frac  = pos - lo;
        return (lo + 1 < total)
               ? at(lo) * (1 - frac) + at(lo + 1) * frac
               : at(lo);
    };

    float q1  = interp(0.25f);
    float med = interp(0.50f);
    float q3  = interp(0.75f);
    float iqr = q3 - q1;

    float lower = q1 - k * iqr;
    float upper = q3 + k * iqr;

    // 3) Mean of values inside Tukey fence
    float sum = 0.0f;
    uint32_t survivors = 0;
    for (uint8_t i = 0; i < newestCount; ++i) {
        if (vals[i].rssi >= lower && vals[i].rssi <= upper) {
            sum += (float)vals[i].rssi * vals[i].n;
            survivors += vals[i].n;
        }
    }

    return {survivors ? (sum / survivors) : med, iqr};   // fallback to median if all clipped
}

uint16_t AdaptivePercentileRSSI::getReadingCount() {
    return count;
}

float AdaptivePercentileRSSI::getAverageInterval() {
    if (count < 2) return 0;
    // Slot i stands for the adverts after slot i-1 up to and including its own, so the adverts
    // after the oldest sample are the counts of every slot but the oldest: that many gaps.
    uint32_t adverts = 0;
    for (uint8_t i = 1; i < count; i++) adverts += samples[i].n;
    return (samples[count - 1].t - samples[0].t) / (float)adverts;
}

void AdaptivePercentileRSSI::setTimeWindow(uint32_t newTimeWindowMs) {
    // Called on every advertisement, so the common case (unchanged window) must be free.
    newTimeWindowMs = clampWindow(newTimeWindowMs);
    if (newTimeWindowMs == timeWindowMs) return;
    timeWindowMs = (uint16_t)newTimeWindowMs;
    // A shorter window applies now rather than on the next addMeasurement(), and the estimate
    // restarts from what the new window holds. Nothing to resize.
    uint32_t now = millis();
    removeExpiredReadings(now);
    resetEstimate();
    if (count > 0) updateEstimate(now, 0, samples[count - 1].rssi);
}

float AdaptivePercentileRSSI::getRSSIVariance() {
    if (count < 2) return 0;

    uint32_t currentTime = millis();
    uint32_t validCount = 0;
    float sum = 0;
    float sumSquared = 0;

    // Calculate sum and sum of squares in one pass
    for (uint8_t i = 0; i < count; i++) {
        // Include only readings within the time window
        if (live(samples[i], currentTime)) {
            float r = samples[i].rssi, n = samples[i].n;
            sum += r * n;
            sumSquared += r * r * n;
            validCount += samples[i].n;
        }
    }

    if (validCount < 2) return 0;

    // Calculate variance using the computational formula: Var(X) = E(X²) - (E(X))²
    float mean = sum / validCount;
    float variance = (sumSquared / validCount) - (mean * mean);

    // Handle potential floating-point errors that might result in tiny negative values
    return variance < 0 ? 0 : variance;
}

float AdaptivePercentileRSSI::getDistanceVariance(float refRSSI, float pathLossExponent) {
    if (count < 2) return 0;

    uint32_t currentTime = millis();
    uint32_t validCount = 0;
    float sumDistance = 0;
    float sumDistanceSquared = 0;

    // Calculate sum and sum of squares of distances in one pass
    for (uint8_t i = 0; i < count; i++) {
        // Include only readings within the time window
        if (live(samples[i], currentTime)) {
            // Convert RSSI to distance
            float distance = rssiToDistance(refRSSI, samples[i].rssi, pathLossExponent);

            float n = samples[i].n;
            sumDistance += distance * n;
            sumDistanceSquared += distance * distance * n;
            validCount += samples[i].n;
        }
    }

    if (validCount < 2) return 0;

    // Calculate variance using the computational formula: Var(d) = E(d²) - (E(d))²
    float meanDistance = sumDistance / validCount;
    float varianceDistance = (sumDistanceSquared / validCount) - (meanDistance * meanDistance);

    // Handle potential floating-point errors
    return varianceDistance < 0 ? 0 : varianceDistance;
}
