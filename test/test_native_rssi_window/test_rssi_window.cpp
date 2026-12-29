// The RSSI window is a fixed inline array (AdaptivePercentileRSSI::CAPACITY samples) instead of a
// heap buffer resized between 10 and 200 readings. These check that it never allocates, that fast
// advertisers are thinned evenly across the whole window, that it expires by time and survives
// millis() wrapping, and how far its output is from the old window on the same input.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <string>
#include <new>
#include <random>
#include <vector>

#include "unity.h"
#include "../../components/filtering/AdaptivePercentileRSSI.cpp"
#include "legacy_rssi_window.h"

// The statistical comparisons replay ~1M adverts; test/run.sh builds without optimisation.
#pragma GCC optimize("O2")
// Count every heap allocation in the process at malloc, which operator new (plain and nothrow) also
// goes through, and optionally make it fail, so a test can show the filter never asks. This
// interposes on glibc's internal entry points; elsewhere (macOS) the two allocator tests are skipped.
#if defined(__GLIBC__)
#define ALLOCATOR_HOOKS 1
extern "C" void *__libc_malloc(size_t);
extern "C" void *__libc_calloc(size_t, size_t);
extern "C" void *__libc_realloc(void *, size_t);
extern "C" void __libc_free(void *);
static size_t allocations = 0;
static bool heapFull = false;
extern "C" void *malloc(size_t n) noexcept {
    allocations++;
    return heapFull ? nullptr : __libc_malloc(n);
}
extern "C" void *calloc(size_t n, size_t m) noexcept {
    allocations++;
    return heapFull ? nullptr : __libc_calloc(n, m);
}
extern "C" void *realloc(void *p, size_t n) noexcept {
    allocations++;
    return heapFull ? nullptr : __libc_realloc(p, n);
}
extern "C" void free(void *p) noexcept { __libc_free(p); }
#else
#define ALLOCATOR_HOOKS 0
static size_t allocations = 0;
static bool heapFull = false;
#endif

struct AdaptivePercentileRSSITest {
    static uint8_t count(const AdaptivePercentileRSSI &w) { return w.count; }
    static uint32_t ageOfOldest(const AdaptivePercentileRSSI &w, uint32_t nowMs) { return (nowMs - w.baseMs) - w.samples[0].t; }
    static uint32_t ageOfNewest(const AdaptivePercentileRSSI &w, uint32_t nowMs) { return (nowMs - w.baseMs) - w.samples[w.count - 1].t; }
    static uint32_t maxGap(const AdaptivePercentileRSSI &w) {
        uint32_t g = 0;
        for (int i = 1; i < w.count; i++) g = std::max<uint32_t>(g, w.samples[i].t - w.samples[i - 1].t);
        return g;
    }
    static float motion(const AdaptivePercentileRSSI &w) { return w.motion / 65535.0f; }
    static uint32_t oldestCount(const AdaptivePercentileRSSI &w) { return w.samples[0].n; }
    static uint32_t countAt(const AdaptivePercentileRSSI &w, uint8_t i) { return w.samples[i].n; }
    static uint32_t adverts(const AdaptivePercentileRSSI &w) {
        uint32_t n = 0;
        for (int i = 0; i < w.count; i++) n += w.samples[i].n;
        return n;
    }
};
using T = AdaptivePercentileRSSITest;
static const uint8_t CAP = AdaptivePercentileRSSI::CAPACITY;

static void at(uint64_t ms) { fake_now_us = (int64_t)(ms * 1000); }

// Test output without fixed-size char buffers.
struct Line {
    std::ostringstream o;
    Line() { o << std::fixed; }
    template <typename V> Line &operator<<(const V &v) { o << v; return *this; }
    Line &p(int digits) { o << std::setprecision(digits); return *this; }
    void print() { TEST_MESSAGE(o.str().c_str()); }
};

// Deterministic across compilers: std::mt19937 is specified exactly, the distributions are not.
struct Noise {
    std::mt19937 g;
    explicit Noise(unsigned seed) : g(seed) {}
    float uniform() { return (g() >> 8) * (1.0f / 16777216.0f); }
    // Sum of four uniforms, scaled to unit variance: close enough to Gaussian for RSSI noise.
    float gauss() { return (uniform() + uniform() + uniform() + uniform() - 2.0f) * 1.7320508f; }
};

static void filter_is_a_compile_time_constant_size() {
    // 4 bytes per sample + 24 of header and estimate on the 32-bit targets. The host has the same
    // layout (no pointer or 8-byte member), so this is the size on the ESP32 too: 152 bytes at 32.
    // The old filter was 40 B plus 80 B to 1.6 KB of readings, in two heap blocks.
    TEST_ASSERT_EQUAL_UINT32(4 * CAP + 24, sizeof(AdaptivePercentileRSSI));
    (Line() << "sizeof(AdaptivePercentileRSSI) = " << sizeof(AdaptivePercentileRSSI) << " bytes, "
            << (unsigned)CAP << " samples").print();
}

static void per_advert_path_never_allocates() {
    if (!ALLOCATOR_HOOKS) TEST_IGNORE_MESSAGE("allocation counting needs glibc");
    size_t start = allocations;
    AdaptivePercentileRSSI *w = new AdaptivePercentileRSSI(15000);  // the one allocation, as in seen()
    TEST_ASSERT_EQUAL_UINT32(1, allocations - start);                // (and the counter sees new)
    Noise noise(7);
    size_t before = allocations;
    for (uint64_t ms = 0; ms < 300000; ms += 37) {  // ~27 Hz for 5 min: thinning, rebasing, expiry
        at(ms);
        w->setTimeWindow(ms < 200000 ? 15000 : 4000);
        w->addMeasurement(-70 + 4 * noise.gauss());
        w->getMedianIQR();
        w->getRSSIVariance();
        w->getDistanceVariance(-59, 3);
        w->getAverageInterval();
    }
    TEST_ASSERT_EQUAL_UINT32(before, allocations);
    delete w;
    at(0);
}

static void filter_never_touches_the_allocator() {
    if (!ALLOCATOR_HOOKS) TEST_IGNORE_MESSAGE("failing malloc needs glibc");
    // On the device new(std::nothrow) aborts rather than returning null (exceptions are off), so the
    // caller allocates the filter with malloc and must be the only allocation. With every allocation
    // failing, a filter can still be created, copied as setInitial() does, assigned and fed.
    heapFull = true;
    void *probe = std::malloc(sizeof(AdaptivePercentileRSSI));  // the switch really fails malloc
    TEST_ASSERT_NULL(probe);
    size_t before = allocations;
    AdaptivePercentileRSSI w(15000);
    for (uint64_t ms = 0; ms < 120000; ms += 23) {  // full and thinning
        at(ms);
        w.addMeasurement(-60 - (float)(ms / 23 % 17));
    }
    AdaptivePercentileRSSI copy(w), assigned(1000);
    assigned = w;
    w.setTimeWindow(3000);
    float a = copy.getMedianIQR(), b = assigned.getMedianIQR();
    copy.getRSSIVariance();
    copy.getDistanceVariance(-59, 3);
    copy.getAverageInterval();
    size_t during = allocations - before;
    heapFull = false;
    TEST_ASSERT_EQUAL_UINT32(0, during);
    TEST_ASSERT_EQUAL_FLOAT(a, b);
    TEST_ASSERT_TRUE(a <= -60 && a >= -76);
    TEST_ASSERT_TRUE(std::is_trivially_copyable<AdaptivePercentileRSSI>::value);
    at(0);
}

static void slow_advertisers_match_the_old_window_exactly() {
    // At up to CAPACITY readings per window nothing is thinned, so every output is the old one;
    // the estimate differs only by its packing (1/256 dB output, 1/65535 motion weight).
    for (uint32_t periodMs : {500u, 1000u, 2000u, 4700u}) {
        AdaptivePercentileRSSI w;
        LegacyRSSIWindow old(15000, 200);  // its default 20 would drop readings until the first resize
        Noise noise(periodMs);
        for (uint64_t ms = 10; ms < 120000; ms += periodMs) {
            at(ms);
            float r = std::round(-75 + 5 * noise.gauss());
            w.addMeasurement(r);
            old.addMeasurement(r);
            TEST_ASSERT_EQUAL_UINT16(old.getReadingCount(), w.getReadingCount());
            TEST_ASSERT_EQUAL_FLOAT(old.getMedianIQR(), w.getMedianIQR());
            TEST_ASSERT_EQUAL_FLOAT(old.getRSSIVariance(), w.getRSSIVariance());
            TEST_ASSERT_EQUAL_FLOAT(old.getDistanceVariance(-59, 3), w.getDistanceVariance(-59, 3));
            TEST_ASSERT_EQUAL_FLOAT(old.getAverageInterval(), w.getAverageInterval());
            TEST_ASSERT_FLOAT_WITHIN(0.01f, old.getFilteredRSSI(), w.getFilteredRSSI());
        }
    }
    at(0);
}

static void fast_advertisers_are_thinned_across_the_whole_window() {
    const uint32_t window = 15000, even = window / (CAP - 1);
    for (uint32_t periodMs : {300u, 100u, 20u, 3u}) {
        AdaptivePercentileRSSI w(window);
        Noise noise(periodMs);
        uint32_t worstGap = 0, worstOldest = window, shortestCover = window;
        for (uint64_t ms = 0; ms < 90000; ms += periodMs) {
            at(ms);
            int8_t r = (int8_t)std::round(-70 + 4 * noise.gauss());
            w.addMeasurement(r);
            TEST_ASSERT_TRUE(T::count(w) <= CAP);
            (void)r;
            TEST_ASSERT_EQUAL_UINT32(0, T::ageOfNewest(w, ms));  // the newest slot covers the latest advert
            if (ms < 2 * window) continue;            // past the first fill
            TEST_ASSERT_EQUAL_UINT8(CAP, T::count(w));
            worstGap = std::max(worstGap, T::maxGap(w));
            uint32_t oldest = T::ageOfOldest(w, ms);
            TEST_ASSERT_TRUE(oldest <= window);
            shortestCover = std::min(shortestCover, oldest);
            worstOldest = std::min(worstOldest, oldest);
        }
        (Line() << periodMs << " ms period: widest gap " << worstGap << " ms (even spacing " << even
                << "), oldest sample at least " << shortestCover << " ms old").print();
        // Spacing stays close to even, and the samples keep spanning nearly the whole window.
        TEST_ASSERT_TRUE(worstGap <= 2 * even + periodMs);
        TEST_ASSERT_TRUE(worstOldest >= window - 2 * even - periodMs);
    }
    at(0);
}

static void bursts_are_thinned_before_spacing() {
    // Three adverts 20 ms apart every 1.5 s, like several advertising sets: 33 per window, so the
    // window is full; the bursts lose a sample, the 1.5 s spacing is kept.
    AdaptivePercentileRSSI w(15000);
    for (uint64_t ms = 0; ms < 60000; ms += 1500)
        for (int b = 0; b < 3; b++) {
            at(ms + 20 * b);
            w.addMeasurement(-70);
        }
    TEST_ASSERT_TRUE(T::maxGap(w) <= 1500);
    TEST_ASSERT_TRUE(T::ageOfOldest(w, 58540) >= 15000 - 1500);
    at(0);
}

static void average_interval_counts_thinned_adverts() {
    // The mean advert gap (the "int" report field in #2705) must not grow when readings are thinned.
    for (uint32_t periodMs : {100u, 37u, 7u}) {
        AdaptivePercentileRSSI w(15000);
        for (uint64_t ms = 1000; ms < 61000; ms += periodMs) {
            at(ms);
            w.addMeasurement(-70);
        }
        TEST_ASSERT_FLOAT_WITHIN(0.01f, (float)periodMs, w.getAverageInterval());
    }
    // Jittered gaps: the mean of the gaps after the oldest kept sample, compared to the old window.
    AdaptivePercentileRSSI w(15000);
    LegacyRSSIWindow old(15000, 200);
    Noise noise(3);
    uint64_t ms = 0;
    for (int i = 0; i < 2000; i++) {
        ms += 40 + (uint32_t)(noise.uniform() * 120);  // 40..160 ms, ~10 Hz, ~125 per window
        at(ms);
        w.addMeasurement(-70);
        old.addMeasurement(-70);
    }
    TEST_ASSERT_FLOAT_WITHIN(old.getAverageInterval() * 0.03f, old.getAverageInterval(), w.getAverageInterval());
    at(0);
}

static void readings_expire_by_time() {
    AdaptivePercentileRSSI w(15000);
    for (uint64_t ms = 0; ms <= 10000; ms += 1000) {  // alternating, so two live samples have variance
        at(ms);
        w.addMeasurement(ms / 1000 % 2 ? -50 : -60);
    }
    at(9000 + 15000);  // the 9 s sample is exactly window old: still live, with the 10 s one
    TEST_ASSERT_EQUAL_FLOAT(25, w.getRSSIVariance());
    at(9000 + 15001);  // now only the 10 s sample is
    TEST_ASSERT_EQUAL_FLOAT(0, w.getRSSIVariance());
    at(10000 + 15001);
    w.addMeasurement(-60);  // expiry on the next advert drops everything older
    TEST_ASSERT_EQUAL_UINT16(1, w.getReadingCount());
    TEST_ASSERT_EQUAL_FLOAT(-60, w.getMedianIQR());
    // Shrinking the window drops the readings it no longer covers right away.
    for (uint64_t ms = 25001; ms <= 35001; ms += 500) {
        at(ms);
        w.addMeasurement(ms < 33000 ? -80 : -40);
    }
    w.setTimeWindow(2000);
    TEST_ASSERT_EQUAL_FLOAT(-40, w.getMedianIQR());
    TEST_ASSERT_EQUAL_UINT16(5, w.getReadingCount());  // 33001..35001 every 500 ms
    at(0);
}

static void survives_millis_wrap_and_long_runs() {
    // millis() is esp_timer/1000 cut to 32 bits: it wraps every 49.7 days. Start just before.
    const uint64_t wrap = 1ull << 32;
    for (uint32_t periodMs : {1000u, 100u}) {
        AdaptivePercentileRSSI w(15000);
        LegacyRSSIWindow old(15000, 200);
        for (uint64_t ms = wrap - 40000; ms < wrap + 200000; ms += periodMs) {  // also > 65 s offsets
            at(ms);
            float r = ms < wrap + 30000 ? -80 : -60;
            w.addMeasurement(r);
            old.addMeasurement(r);
            TEST_ASSERT_TRUE(T::ageOfOldest(w, (uint32_t)ms) <= 15000);
            if (periodMs == 1000) TEST_ASSERT_EQUAL_FLOAT(old.getMedianIQR(), w.getMedianIQR());
            if (ms > wrap - 40000 + 15000) TEST_ASSERT_FLOAT_WITHIN(0.01f, (float)periodMs, w.getAverageInterval());
        }
        TEST_ASSERT_EQUAL_FLOAT(-60, w.getMedianIQR());
    }
    // Away longer than a 16-bit offset can hold, then back.
    AdaptivePercentileRSSI w(60000);
    for (uint64_t ms = 0; ms < 60000; ms += 1000) { at(ms); w.addMeasurement(-90); }
    at(59000 + 70000);
    w.addMeasurement(-50);
    TEST_ASSERT_EQUAL_UINT16(1, w.getReadingCount());
    TEST_ASSERT_EQUAL_FLOAT(-50, w.getMedianIQR());
    at(0);
}

static void window_is_capped_at_what_16_bit_offsets_hold() {
    AdaptivePercentileRSSI w(1000000);
    for (uint64_t ms = 0; ms <= 200000; ms += 2500) { at(ms); w.addMeasurement(-70); }
    TEST_ASSERT_TRUE(T::ageOfOldest(w, 200000) <= AdaptivePercentileRSSI::MAX_WINDOW_MS);
    // Clamped to exactly 65535 ms: a sample that old survives, one 1 ms older is gone.
    AdaptivePercentileRSSI c(1000000);
    at(1000); c.addMeasurement(-90);
    at(30000); c.addMeasurement(-70);
    at(1000 + 65535); c.addMeasurement(-70);
    TEST_ASSERT_EQUAL_UINT16(3, c.getReadingCount());
    at(1000 + 65536); c.addMeasurement(-70);
    TEST_ASSERT_EQUAL_UINT16(3, c.getReadingCount());
    TEST_ASSERT_EQUAL_UINT32(65536 - 29000, T::ageOfOldest(c, 1000 + 65536));
    at(0);
}

static void motion_weight_releases_at_fast_rates() {
    // A step, then a long quiet spell: the weight must keep decaying even when one update's decay
    // is far below the 1/65535 step it is stored in (60 s window, 20 and 40 ms adverts).
    for (uint32_t periodMs : {20u, 40u}) {
        AdaptivePercentileRSSI w(60000);
        uint64_t ms = 0;
        for (; ms < 120000; ms += periodMs) { at(ms); w.addMeasurement(-70); }
        for (; ms < 150000; ms += periodMs) { at(ms); w.addMeasurement(-80); }
        float peak = T::motion(w);
        for (; ms < 150000 + 900000; ms += periodMs) { at(ms); w.addMeasurement(-80); }
        (Line() << periodMs << " ms period: motion weight " << std::setprecision(3) << peak
                << " after the step, " << T::motion(w) << " after 15 quiet minutes").print();
        TEST_ASSERT_TRUE(peak > 0.5f);
        TEST_ASSERT_TRUE(T::motion(w) < 0.005f);
    }
    at(0);
}

// Same seeded advert stream through the old and the new filter; prints the comparison that goes in
// the PR and bounds it. Stationary -75 dBm with ~4 dB noise and a 15 dB fade on 2% of adverts,
// then a 10 dB step at 5 min. "est" is getFilteredRSSI(), what BleFingerprint publishes; "mean"
// is the window's fenced mean underneath it.
struct Series {
    double absDiff = 0, maxDiff = 0, sdOld = 0, sdNew = 0;
};
struct Stats {
    Series est, mean;
    double varRatio = 0, dvarRatio = 0, rise80Old = 0, rise80New = 0;
    bool reachedOld = false, reachedNew = false;
};

static double sd(const std::vector<double> &v) {
    double m = 0, q = 0;
    for (double x : v) m += x;
    m /= v.size();
    for (double x : v) q += (x - m) * (x - m);
    return std::sqrt(q / v.size());
}

static void summarise(Series &s, const std::vector<double> &o, const std::vector<double> &n) {
    for (size_t i = 0; i < o.size(); i++) {
        s.absDiff += std::fabs(o[i] - n[i]) / o.size();
        s.maxDiff = std::max(s.maxDiff, std::fabs(o[i] - n[i]));
    }
    s.sdOld = sd(o);
    s.sdNew = sd(n);
}

static Stats compare(uint32_t periodMs, unsigned seed) {
    AdaptivePercentileRSSI w(15000);
    LegacyRSSIWindow old(15000);
    Noise noise(seed);
    Stats s;
    std::vector<double> eo, en, mo, mn;
    double oldVar = 0, newVar = 0, oldDVar = 0, newDVar = 0;
    uint64_t ms = 0;
    const uint64_t stepAt = 300000, end = 420000;
    while (ms < end) {
        // +-20% jitter on the advert period, as BLE adds 0-10 ms advDelay and stacks drift
        ms += (uint64_t)(periodMs * (0.8f + 0.4f * noise.uniform())) + 1;
        at(ms);
        float level = ms < stepAt ? -75 : -65;
        float r = std::round(level + 4 * noise.gauss() - (noise.uniform() < 0.02f ? 15 : 0));
        w.addMeasurement(r);
        old.addMeasurement(r);
        float a = old.getFilteredRSSI(), b = w.getFilteredRSSI();
        if (ms > 30000 && ms < stepAt) {
            eo.push_back(a);
            en.push_back(b);
            mo.push_back(old.getMedianIQR());
            mn.push_back(w.getMedianIQR());
            // Summed, not a median of per-advert ratios: a small window usually holds none of the
            // rare fades a 150-reading one always has a few of, so its typical variance is lower and
            // its mean is the same.
            oldVar += old.getRSSIVariance();
            newVar += w.getRSSIVariance();
            oldDVar += old.getDistanceVariance(-59, 3);
            newDVar += w.getDistanceVariance(-59, 3);
        }
        // Time for the published estimate to reach 80% of the step. Zero is valid (first advert).
        if (ms >= stepAt) {
            if (!s.reachedOld && a >= -67) { s.reachedOld = true; s.rise80Old = ms - stepAt; }
            if (!s.reachedNew && b >= -67) { s.reachedNew = true; s.rise80New = ms - stepAt; }
        }
    }
    summarise(s.est, eo, en);
    summarise(s.mean, mo, mn);
    s.varRatio = newVar / oldVar;
    s.dvarRatio = newDVar / oldDVar;
    return s;
}

static void output_stays_close_to_the_old_window() {
    TEST_MESSAGE("period | est mean|diff| | est SD old/new | fenced mean SD old/new | var new/old | distVar new/old | est 80% step old/new");
    for (uint32_t periodMs : {2000u, 1000u, 500u, 300u, 200u, 100u, 50u, 20u}) {
        Stats avg;
        const unsigned seeds = 12;
        for (unsigned seed = 1; seed <= seeds; seed++) {
            Stats s = compare(periodMs, seed * 7919 + periodMs);
            // A replay that never reaches the target is a failure, not a fast response.
            TEST_ASSERT_TRUE_MESSAGE(s.reachedOld && s.reachedNew, "step target never reached");
            avg.est.absDiff += s.est.absDiff / seeds;
            avg.est.maxDiff = std::max(avg.est.maxDiff, s.est.maxDiff);
            avg.est.sdOld += s.est.sdOld / seeds;
            avg.est.sdNew += s.est.sdNew / seeds;
            avg.mean.maxDiff = std::max(avg.mean.maxDiff, s.mean.maxDiff);
            avg.mean.sdOld += s.mean.sdOld / seeds;
            avg.mean.sdNew += s.mean.sdNew / seeds;
            avg.varRatio += s.varRatio / seeds;
            avg.dvarRatio += s.dvarRatio / seeds;
            avg.rise80Old += s.rise80Old / seeds;
            avg.rise80New += s.rise80New / seeds;
        }
        (Line() << std::setw(5) << periodMs << " ms | " << std::setprecision(3) << avg.est.absDiff << " dB | "
                << avg.est.sdOld << " / " << avg.est.sdNew << " dB | " << avg.mean.sdOld << " / " << avg.mean.sdNew
                << " dB | " << avg.varRatio << " | " << avg.dvarRatio << " | " << std::setprecision(1)
                << avg.rise80Old / 1000 << " s / " << avg.rise80New / 1000 << " s").print();
        if (periodMs >= 1000) {  // at most CAPACITY per window: the same up to the estimate's packing
                                 // (500 ms +-20% sometimes has more)
            TEST_ASSERT_EQUAL_FLOAT(0, avg.mean.maxDiff);
            TEST_ASSERT_TRUE(avg.est.maxDiff < 0.01);
            continue;
        }
        // Thinned: the same centre; the window jitters more than a 150-reading one, and the slow
        // baseline takes most of that out of the published estimate. Variances are unbiased up to
        // n/(n-1) (a 32-sample population variance reads ~3% low against a 150-sample one).
        TEST_ASSERT_TRUE(avg.est.absDiff < 0.4);
        TEST_ASSERT_TRUE(avg.est.sdNew < 0.45);   // the old filter gave a 1 Hz device 0.65 dB here
        TEST_ASSERT_TRUE(avg.mean.sdNew < 0.95);
        TEST_ASSERT_TRUE(avg.varRatio > 0.85 && avg.varRatio < 1.15);
        TEST_ASSERT_TRUE(avg.dvarRatio > 0.8 && avg.dvarRatio < 1.2);
        // The old window held at most 200 readings, 10 s at 20 Hz, so it answered faster there by
        // ignoring part of rssi_window_ms; the new one always spans it. Either way the estimate's
        // short window follows a step well inside the 15 s window.
        TEST_ASSERT_TRUE(avg.rise80New <= 12000);
    }
    at(0);
}

// Thinning that depends only on timing would keep the same member of every burst, and its even
// spacing (~484 ms) would line up with the scanner's 240 ms channel cycle (80 ms per channel,
// BLE_SCAN_INTERVAL) and stick to one channel. Signals whose level follows the timing must come
// out like the old window's.
static void level_tied_to_timing_is_not_biased(const std::string &name, float (*level)(uint64_t ms, int k),
                                               uint32_t periodMs, int perBurst, uint32_t burstGapMs,
                                               float maxBias, float maxSd) {
    // bias: new minus old, averaged over time and seeds (what a systematic preference for one burst
    // member or channel shows up as), for the fenced mean and for the published estimate;
    // worst: the largest single-seed |shift| of the fenced mean.
    double bias = 0, estBias = 0, worst = 0, sdNew = 0, sdOld = 0;
    const int seeds = 8;
    for (int seed = 1; seed <= seeds; seed++) {
        AdaptivePercentileRSSI w(15000);
        LegacyRSSIWindow old(15000);
        Noise noise(seed * 31 + periodMs);
        std::vector<double> o, n;
        double eo = 0, en = 0;
        for (uint64_t ms = 0; ms < 300000; ms += periodMs) {
            uint64_t t = ms + (uint64_t)(noise.uniform() * 10);  // advDelay 0-10 ms
            for (int k = 0; k < perBurst; k++) {
                at(t + k * burstGapMs);
                float r = std::round(level(t + k * burstGapMs, k) + 2 * noise.gauss());
                w.addMeasurement(r);
                old.addMeasurement(r);
            }
            if (ms < 30000) continue;
            o.push_back(old.getMedianIQR());
            n.push_back(w.getMedianIQR());
            eo += old.getFilteredRSSI();
            en += w.getFilteredRSSI();
        }
        double mo = 0, mn = 0;
        for (size_t i = 0; i < o.size(); i++) { mo += o[i]; mn += n[i]; }
        mo /= o.size(); mn /= n.size();
        bias += (mn - mo) / seeds;
        estBias += (en - eo) / o.size() / seeds;
        worst = std::max(worst, std::fabs(mn - mo));
        sdOld += sd(o) / seeds;
        sdNew += sd(n) / seeds;
    }
    (Line() << name << ": bias " << std::setprecision(2) << std::showpos << bias << " dB, estimate "
            << estBias << std::noshowpos << " dB (worst seed " << worst << "), fenced mean SD old " << sdOld
            << " / new " << sdNew << " dB").print();
    TEST_ASSERT_TRUE(std::fabs(bias) < maxBias);
    TEST_ASSERT_TRUE(std::fabs(estBias) < maxBias);
    TEST_ASSERT_TRUE(worst < 1.5f);  // the timing-only drop gave 5 dB for pairs
    TEST_ASSERT_TRUE(sdNew < maxSd);
}

static float pairLevel(uint64_t, int k) { return k ? -80 : -70; }
static float tripleLevel(uint64_t, int k) { return k == 2 ? -80 : -70; }
static float channelLevel(uint64_t ms, int) {
    static const float offset[3] = {0, -6, 3};  // stationary device, per-channel fading
    return -75 + offset[ms / 80 % 3];
}

static void bursts_with_different_levels_are_not_biased() {
    // Two advertising sets at different TX power, 1 ms and 20 ms apart, every 100 ms; and three
    // sets every 1 s with the third weaker (45 per window, so thinned).
    level_tied_to_timing_is_not_biased("pairs 1 ms apart", pairLevel, 100, 2, 1, 0.4f, 1.2f);
    level_tied_to_timing_is_not_biased("pairs 20 ms apart", pairLevel, 100, 2, 20, 0.4f, 1.2f);
    level_tied_to_timing_is_not_biased("triples every 1 s", tripleLevel, 1000, 3, 5, 0.5f, 1.3f);
    at(0);
}

static void scan_channel_cycle_does_not_alias() {
    for (uint32_t periodMs : {20u, 50u, 100u, 152u})
        level_tied_to_timing_is_not_biased("channels, " + std::to_string(periodMs) + " ms period", channelLevel,
                                           periodMs, 1, 0, 0.4f, 1.0f);
    at(0);
}

// getAverageInterval() is the mean gap between the adverts after the oldest retained slot's newest
// advert (the interval from that advert to the latest one, over the adverts since). Checked against
// a log of every advert, with jittered and bursty timing so merges land everywhere.
static void average_interval_matches_the_advert_log() {
    AdaptivePercentileRSSI w(20000);
    Noise noise(11);
    std::vector<uint64_t> log;
    uint64_t ms = 1000;
    for (int i = 0; i < 6000; i++) {
        ms += noise.uniform() < 0.3f ? 1 : 20 + (uint64_t)(noise.uniform() * 400);
        at(ms);
        w.addMeasurement(-70);
        log.push_back(ms);
        if (T::count(w) < 2) continue;
        uint64_t from = ms - T::ageOfOldest(w, (uint32_t)ms);  // the oldest slot's newest advert
        uint32_t after = 0;
        for (auto it = log.rbegin(); it != log.rend() && *it > from; ++it) after++;
        TEST_ASSERT_FLOAT_WITHIN(0.01f, (float)(ms - from) / after, w.getAverageInterval());
        TEST_ASSERT_EQUAL_UINT32(after, T::adverts(w) - T::oldestCount(w));
    }
    at(0);
}

// A slot counts at most 255 adverts and a merge that would pass it is refused, so counts stay exact.
// Merges pick the pairs standing for the fewest adverts, so every pair is full only past about
// CAPACITY x 128 adverts per window (~51/s at the 60 s maximum window, ~205/s at the 15 s
// default). Past it the oldest slot is dropped: the window covers less time, the interval stays
// exact, and the statistics stay unweighted-even.
static void advert_counts_never_saturate() {
    for (uint32_t periodMs : {40u, 20u, 5u}) {  // 1500, 3000, then 12000 adverts per 60 s window
        AdaptivePercentileRSSI w(60000);
        Noise noise(periodMs);
        uint32_t shortestCover = 60000;
        double mean = 0, est = 0;
        int n = 0;
        for (uint64_t ms = 0; ms < 180000; ms += periodMs) {
            at(ms);
            w.addMeasurement(std::round(-70 + 2 * noise.gauss()));
            for (uint8_t i = 0; i < T::count(w); i++) TEST_ASSERT_TRUE(T::countAt(w, i) >= 1);
            if (ms < 120000) continue;  // the last minute, two windows in
            shortestCover = std::min(shortestCover, T::ageOfOldest(w, (uint32_t)ms));
            mean += w.getMedianIQR();
            est += w.getFilteredRSSI();
            n++;
        }
        mean /= n;
        est /= n;
        float interval = w.getAverageInterval();
        uint32_t limit = CAP * 128 * periodMs;  // ms of adverts the window can count
        (Line() << periodMs << " ms period, 60 s window: interval " << std::setprecision(2) << interval
                << " ms, oldest sample at least " << shortestCover << " ms old, last-minute fenced mean "
                << mean << " dB, estimate " << est << " dB").print();
        TEST_ASSERT_FLOAT_WITHIN(0.01f, (float)periodMs, interval);  // exact at any rate
        // Thinning keeps one advert per merged pair, so the level wanders up to ~0.8 dB at any rate
        // (10 RNG streams); saturation itself shows up in the coverage check below.
        TEST_ASSERT_FLOAT_WITHIN(1.0f, -70, mean);
        TEST_ASSERT_FLOAT_WITHIN(1.0f, -70, est);
        if (limit >= 60000) TEST_ASSERT_TRUE(shortestCover >= 60000 - 4 * 60000 / CAP);
        else TEST_ASSERT_TRUE(shortestCover >= limit / 2);  // shrinks, but no further than this
    }
    at(0);
}

int main(int, char **) {
#ifdef RNG_BURN  // check the statistical bounds across random streams: -DRNG_BURN=<n>
    for (int i = 0; i < RNG_BURN; i++) nextRandom();
#endif
    UNITY_BEGIN();
    RUN_TEST(filter_is_a_compile_time_constant_size);
    RUN_TEST(per_advert_path_never_allocates);
    RUN_TEST(filter_never_touches_the_allocator);
    RUN_TEST(slow_advertisers_match_the_old_window_exactly);
    RUN_TEST(fast_advertisers_are_thinned_across_the_whole_window);
    RUN_TEST(bursts_are_thinned_before_spacing);
    RUN_TEST(average_interval_counts_thinned_adverts);
    RUN_TEST(readings_expire_by_time);
    RUN_TEST(survives_millis_wrap_and_long_runs);
    RUN_TEST(window_is_capped_at_what_16_bit_offsets_hold);
    RUN_TEST(motion_weight_releases_at_fast_rates);
    RUN_TEST(output_stays_close_to_the_old_window);
    RUN_TEST(bursts_with_different_levels_are_not_biased);
    RUN_TEST(scan_channel_cycle_does_not_alias);
    RUN_TEST(average_interval_matches_the_advert_log);
    RUN_TEST(advert_counts_never_saturate);
    return UNITY_END();
}
