// Exercise the estimator at advertisement timestamps and convert its result using the same
// distance model as BleFingerprint::seen(). A known signal lets us test both jitter and lag.
#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

#include "unity.h"
#include "../../components/filtering/AdaptivePercentileRSSI.cpp"

static void observe(AdaptivePercentileRSSI& filter, uint64_t ms, float rssi) {
    fake_now_us = ms * 1000;
    filter.addMeasurement(rssi);
}

static float central90Width(std::vector<float> values) {
    std::sort(values.begin(), values.end());
    return values[95 * values.size() / 100] - values[5 * values.size() / 100];
}

static void repeated_stationary_observations_reduce_distance_jitter() {
    const float signal = -76;
    std::mt19937 noise(149);
    AdaptivePercentileRSSI filter;
    std::vector<float> legacyDistance, distance;
    float sumRssi = 0;
    for (int i = 0; i < 720; ++i) {
        // Quantized radio noise with a rare deep fade. Use separate draws so this sequence
        // is identical across host compilers and standard libraries.
        int first = noise() % 7;
        int second = noise() % 7;
        float rssi = signal + first - second - (i % 53 == 0 ? 15 : 0);
        observe(filter, i * 1000, rssi);
        if (i < 120) continue;
        sumRssi += filter.getFilteredRSSI();
        distance.push_back(rssiToDistance(-65, filter.getFilteredRSSI(), 2.7f));
        legacyDistance.push_back(rssiToDistance(-65, filter.getMedianIQR(), 2.7f));
    }
    TEST_ASSERT_TRUE(central90Width(distance) < 0.6f * central90Width(legacyDistance));
    TEST_ASSERT_FLOAT_WITHIN(1, signal, sumRssi / distance.size());
}

static void sustained_steps_are_followed_in_both_directions() {
    AdaptivePercentileRSSI filter;
    uint32_t ms = 0;
    for (int i = 0; i < 120; ++i) {
        observe(filter, ms, -75 + (i % 3 - 1));
        ms += 1000;
    }
    for (float target : {-67.f, -75.f}) {
        for (int i = 0; i < 16; ++i) {
            observe(filter, ms, target + (i % 3 - 1));
            ms += 1000;
            if (i >= 8) TEST_ASSERT_FLOAT_WITHIN(2, target, filter.getFilteredRSSI());
        }
    }
}

// Excessive noise gating can suppress a real move on a noisy link for a full minute.
// Repeat across seeds and directions so one favorable RSSI spike cannot satisfy the bound.
static void noisy_links_follow_a_persistent_step() {
    std::vector<int> delays;
    for (unsigned seed = 0; seed < 24; ++seed) {
        AdaptivePercentileRSSI filter;
        std::mt19937 noise(seed);
        float residual = 0;
        int consecutive = 0;
        const int sign = seed % 2 ? 1 : -1;
        for (int sample = 0; sample < 360; ++sample) {
            const bool moved = sample >= 240;
            // Half-second adverts with correlated noise of roughly 5 dB standard deviation.
            int first = noise() % 17;
            int second = noise() % 17;
            residual = 0.5f * residual + 0.63f * (first - second);
            const float signal = -76 + (moved ? 8 * sign : 0);
            observe(filter, sample * 500, std::round(signal + residual));
            if (!moved) continue;
            consecutive = sign * (filter.getFilteredRSSI() + 76) >= 6.4f ? consecutive + 1 : 0;
            if (consecutive == 6) {
                delays.push_back((sample - 240 - 5) * 500);
                break;
            }
        }
        if (consecutive < 6) delays.push_back(60000);
    }
    std::sort(delays.begin(), delays.end());
    TEST_ASSERT_TRUE(delays[delays.size() / 2] <= 20000);
}

static void follows_a_gradual_change() {
    AdaptivePercentileRSSI filter;
    for (int sec = 0; sec < 120; ++sec) observe(filter, sec * 1000, -80);
    for (int sec = 0; sec < 24; ++sec) {
        float signal = -80 + sec * 0.5f;
        observe(filter, (120 + sec) * 1000, std::round(signal) + (sec % 3 - 1));
        if (sec >= 12) TEST_ASSERT_FLOAT_WITHIN(3, signal, filter.getFilteredRSSI());
    }
}

static void shortening_the_window_applies_on_the_next_advertisement() {
    AdaptivePercentileRSSI filter;
    for (int sample = 0; sample < 50; ++sample) observe(filter, sample * 500, -82);
    filter.setTimeWindow(100);
    observe(filter, 25000, -70);
    TEST_ASSERT_EQUAL_FLOAT(-70, filter.getFilteredRSSI());
    TEST_ASSERT_EQUAL_UINT16(1, filter.getReadingCount());
}

static void short_burst_cannot_shrink_a_full_ring_below_its_live_count() {
    AdaptivePercentileRSSI filter(15000, 128);
    for (int i = 0; i < 128; ++i) observe(filter, i == 127 ? 3 : 0, -74);
    // 128 samples in 3 ms × a 1024 ms window × 1.5 headroom needs ~65536 slots.
    // Narrowing before capping used to shrink the full ring and leave its next write
    // one past the allocation. Add again before checking to exercise that write.
    filter.setTimeWindow(1024);
    observe(filter, 4, -74);
    TEST_ASSERT_EQUAL_UINT16(129, filter.getReadingCount());
    TEST_ASSERT_EQUAL_FLOAT(-74, filter.getFilteredRSSI());
}

static void compact_window_preserves_ages_across_timestamp_wraps() {
    AdaptivePercentileRSSI filter(60000);
    observe(filter, 65530, -128);
    observe(filter, 65540, 0);
    observe(filter, 125530, -64);
    TEST_ASSERT_EQUAL_UINT16(3, filter.getReadingCount());
    TEST_ASSERT_EQUAL_FLOAT(30000, filter.getAverageInterval());

    observe(filter, 125531, -64);
    TEST_ASSERT_EQUAL_UINT16(3, filter.getReadingCount());
    // Same low timestamp as the last sample after a complete 16-bit cycle.
    observe(filter, 125531 + 65536, -45);
    TEST_ASSERT_EQUAL_UINT16(1, filter.getReadingCount());
    TEST_ASSERT_EQUAL_FLOAT(-45, filter.getFilteredRSSI());
}

static void gap_discards_old_estimate_across_millis_rollover() {
    AdaptivePercentileRSSI filter;
    uint64_t ms = UINT32_MAX - 12000ULL;
    for (int i = 0; i < 10; ++i) {
        observe(filter, ms, -82);
        ms += 1000;
    }
    observe(filter, ms + 16000, -59);
    TEST_ASSERT_EQUAL_FLOAT(-59, filter.getFilteredRSSI());
    TEST_ASSERT_EQUAL_UINT16(1, filter.getReadingCount());
}

static void promoted_fingerprint_keeps_estimate_and_continues_independently() {
    AdaptivePercentileRSSI original;
    for (int sec = 0; sec < 60; ++sec) observe(original, sec * 1000, -80 + sec % 7);
    AdaptivePercentileRSSI copy(original), assigned;
    assigned = original;
    for (int sec = 60; sec < 72; ++sec) {
        float rssi = -68 + sec % 3;
        observe(original, sec * 1000, rssi);
        observe(copy, sec * 1000, rssi);
        observe(assigned, sec * 1000, rssi);
        TEST_ASSERT_EQUAL_FLOAT(original.getFilteredRSSI(), copy.getFilteredRSSI());
        TEST_ASSERT_EQUAL_FLOAT(original.getFilteredRSSI(), assigned.getFilteredRSSI());
    }
    for (int sec = 72; sec < 92; ++sec) {
        observe(original, sec * 1000, -60);
        observe(copy, sec * 1000, -90);
    }
    TEST_ASSERT_TRUE(original.getFilteredRSSI() - copy.getFilteredRSSI() > 20);
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(repeated_stationary_observations_reduce_distance_jitter);
    RUN_TEST(sustained_steps_are_followed_in_both_directions);
    RUN_TEST(noisy_links_follow_a_persistent_step);
    RUN_TEST(follows_a_gradual_change);
    RUN_TEST(shortening_the_window_applies_on_the_next_advertisement);
    RUN_TEST(short_burst_cannot_shrink_a_full_ring_below_its_live_count);
    RUN_TEST(compact_window_preserves_ages_across_timestamp_wraps);
    RUN_TEST(gap_discards_old_estimate_across_millis_rollover);
    RUN_TEST(promoted_fingerprint_keeps_estimate_and_continues_independently);
    return UNITY_END();
}
