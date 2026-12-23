// Host-side tests for QMP6988 calibration and compensation.

#include <unity.h>
#include <cmath>
#include <random>
#include <string>
#include <vector>

#include "QMP6988Math.h"
#include "QMP6988MqttState.h"

using namespace QMP6988Math;

void test_signed_coefficients()
{
    TEST_ASSERT_EQUAL_INT32(32767, signExtend(0x7FFF, 16));
    TEST_ASSERT_EQUAL_INT32(-32768, signExtend(0x8000, 16));
    TEST_ASSERT_EQUAL_INT32(-1, signExtend(0xFFFF, 16));

    TEST_ASSERT_EQUAL_INT32(524287, signExtend(0x7FFFF, 20));
    TEST_ASSERT_EQUAL_INT32(-524288, signExtend(0x80000, 20));
    TEST_ASSERT_EQUAL_INT32(-1, signExtend(0xFFFFF, 20));
}

void test_invalid_calibration()
{
    Calibration c{};
    uint8_t data[25]{};

    TEST_ASSERT_FALSE(decodeCalibration(data, c));

    for (auto& b : data) b = 0xFF;

    TEST_ASSERT_FALSE(decodeCalibration(data, c));
}

void test_pressure_unit_conversion()
{
    Calibration c{};
    Reading r{};

    uint8_t calibration[25]{};
    calibration[0] = 0x27;
    calibration[1] = 0x10;

    uint8_t measurement[6] = {
        0x80, 0x00, 0x00,
        0x80, 0x00, 0x00
    };

    TEST_ASSERT_TRUE(decodeCalibration(calibration, c));
    TEST_ASSERT_TRUE(decodeMeasurement(measurement, c, r));

    TEST_ASSERT_FLOAT_WITHIN(0.001F, 0.0F, r.temperature);
    TEST_ASSERT_FLOAT_WITHIN(0.001F, 100.0F, r.pressure);
}

void test_temperature_compensation()
{
    Calibration c{};
    Reading r{};

    uint8_t calibration[25]{};
    calibration[0] = 0x27;
    calibration[1] = 0x10;
    calibration[18] = 0x19;

    uint8_t measurement[6] = {
        0x80, 0x00, 0x00,
        0x80, 0x00, 0x00
    };

    TEST_ASSERT_TRUE(decodeCalibration(calibration, c));
    TEST_ASSERT_TRUE(decodeMeasurement(measurement, c, r));

    TEST_ASSERT_FLOAT_WITHIN(0.001F, 25.0F, r.temperature);
    TEST_ASSERT_FLOAT_WITHIN(0.001F, 106.404375F, r.pressure);
}

void test_nonzero_raw_offsets()
{
    Calibration c{};
    Reading r{};

    uint8_t calibration[25]{};
    calibration[0] = 0x27;
    calibration[1] = 0x10;
    calibration[18] = 0x19;

    // Synthetic vector: dp = 2500000, dt = -100000.
    uint8_t measurement[6] = {
        0xA6, 0x25, 0xA0,
        0x7E, 0x79, 0x60
    };

    TEST_ASSERT_TRUE(decodeCalibration(calibration, c));
    TEST_ASSERT_TRUE(decodeMeasurement(measurement, c, r));

    TEST_ASSERT_FLOAT_WITHIN(0.001F, 27.45703125F, r.temperature);
    TEST_ASSERT_FLOAT_WITHIN(0.001F, 951.155F, r.pressure);
}

void test_plausibility()
{
    TEST_ASSERT_TRUE(isPlausible({23.5F, 980.0F}));
    TEST_ASSERT_TRUE(isPlausible({-40.0F, 300.0F}));
    TEST_ASSERT_TRUE(isPlausible({85.0F, 1100.0F}));

    TEST_ASSERT_FALSE(isPlausible({-40.1F, 980.0F}));
    TEST_ASSERT_FALSE(isPlausible({85.1F, 980.0F}));
    TEST_ASSERT_FALSE(isPlausible({20.0F, 299.9F}));
    TEST_ASSERT_FALSE(isPlausible({20.0F, 1100.1F}));
    TEST_ASSERT_FALSE(isPlausible({20.0F, 0.0F}));
    TEST_ASSERT_FALSE(isPlausible({NAN, 980.0F}));
    TEST_ASSERT_FALSE(isPlausible({20.0F, NAN}));
    TEST_ASSERT_FALSE(isPlausible({20.0F, INFINITY}));
}

void test_invalid_measurements()
{
    Calibration c{};
    Reading r{};

    uint8_t calibration[25]{};
    calibration[0] = 0x27;
    calibration[1] = 0x10;

    TEST_ASSERT_TRUE(decodeCalibration(calibration, c));

    uint8_t measurement[6]{};

    TEST_ASSERT_FALSE(decodeMeasurement(measurement, c, r));

    for (auto& b : measurement) b = 0xFF;

    TEST_ASSERT_FALSE(decodeMeasurement(measurement, c, r));
}

void test_randomized_measurements()
{
    Calibration c{};
    Reading r{};

    uint8_t calibration[25]{};
    uint8_t measurement[6]{};

    std::mt19937 rng(6988);

    unsigned accepted = 0;
    unsigned rejected = 0;

    for (unsigned i = 0; i < 100000; ++i) {
        for (auto& b : calibration)
            b = static_cast<uint8_t>(rng());

        for (auto& b : measurement)
            b = static_cast<uint8_t>(rng());

        if (!decodeCalibration(calibration, c))
            continue;

        if (decodeMeasurement(measurement, c, r)) {
            TEST_ASSERT_TRUE(std::isfinite(r.temperature));
            TEST_ASSERT_TRUE(std::isfinite(r.pressure));
            TEST_ASSERT_TRUE(r.pressure > 0);
            ++accepted;
        } else {
            ++rejected;
        }
    }

    TEST_ASSERT_TRUE(accepted > 0);
    TEST_ASSERT_TRUE(rejected > 0);
}

void test_mqtt_requires_fresh_readings_after_reconnect()
{
    QMP6988::MqttState state;
    std::vector<std::string> messages;
    auto publish = [&](const char* topic, const char* value) {
        messages.emplace_back(std::string(topic) + "=" + value);
        return true;
    };

    TEST_ASSERT_FALSE(state.clearRetained(publish));
    TEST_ASSERT_FALSE(state.publishReading(publish, "22", "998"));
    state.connection(true, 1);
    TEST_ASSERT_TRUE(state.clearRetained(publish));
    TEST_ASSERT_EQUAL_UINT32(3, messages.size());
    TEST_ASSERT_EQUAL_STRING("qmp6988_status=offline", messages[0].c_str());
    TEST_ASSERT_EQUAL_STRING("qmp6988_temperature=", messages[1].c_str());
    TEST_ASSERT_EQUAL_STRING("qmp6988_pressure=", messages[2].c_str());
    TEST_ASSERT_TRUE(state.publishReading(publish, "22", "998"));
    TEST_ASSERT_EQUAL_STRING("qmp6988_status=online", messages.back().c_str());

    state.connection(false, 1);
    state.connection(true, 2);
    TEST_ASSERT_FALSE(state.publishReading(publish, "23", "999"));
    TEST_ASSERT_TRUE(state.clearRetained(publish));
    TEST_ASSERT_EQUAL_STRING("qmp6988_pressure=", messages.back().c_str());
}

void test_mqtt_reconnect_between_polls()
{
    QMP6988::MqttState state;
    auto publish = [](const char*, const char*) { return true; };

    TEST_ASSERT_TRUE(state.connection(true, 1));
    TEST_ASSERT_TRUE(state.clearRetained(publish));
    TEST_ASSERT_TRUE(state.publishReading(publish, "22", "998"));
    TEST_ASSERT_FALSE(state.connection(true, 1));
    // Disconnect and reconnect occurred between polls.
    TEST_ASSERT_TRUE(state.connection(true, 2));
    TEST_ASSERT_FALSE(state.publishReading(publish, "23", "999"));
    TEST_ASSERT_TRUE(state.clearRetained(publish));
    TEST_ASSERT_TRUE(state.publishReading(publish, "23", "999"));
}

void test_mqtt_partial_failure_requires_cleanup()
{
    QMP6988::MqttState state;
    int calls = 0;
    auto failSecond = [&](const char*, const char*) { return ++calls != 2; };
    auto succeed = [](const char*, const char*) { return true; };

    state.connection(true, 1);
    TEST_ASSERT_FALSE(state.clearRetained(failSecond));
    TEST_ASSERT_FALSE(state.publishReading(succeed, "22", "998"));
    TEST_ASSERT_TRUE(state.clearRetained(succeed));
    calls = 0;
    TEST_ASSERT_FALSE(state.publishReading(failSecond, "22", "998"));
    TEST_ASSERT_FALSE(state.publishReading(succeed, "22", "998"));
    TEST_ASSERT_TRUE(state.clearRetained(succeed));
    TEST_ASSERT_TRUE(state.publishReading(succeed, "22", "998"));

    state.invalidate();
    TEST_ASSERT_FALSE(state.publishReading(succeed, "22", "998"));
    TEST_ASSERT_TRUE(state.clearRetained(succeed));
    TEST_ASSERT_TRUE(state.publishReading(succeed, "22", "998"));
}

void test_mqtt_reconnect_during_publish()
{
    for (int reconnectAt = 1; reconnectAt <= 3; ++reconnectAt) {
        QMP6988::MqttState state;
        unsigned generation = 1;
        int calls = 0;
        auto current = [&]() { return generation == 1; };
        auto publish = [&](const char*, const char*) {
            if (++calls == reconnectAt) ++generation;
            return true;
        };
        auto guarded = [&](const char* topic, const char* value) {
            return QMP6988::publishIfCurrent(current, publish, topic, value);
        };
        state.connection(true, 1);
        TEST_ASSERT_FALSE(state.clearRetained(guarded));
        TEST_ASSERT_EQUAL_INT(reconnectAt, calls);
        TEST_ASSERT_FALSE(state.publishReading(guarded, "22", "998"));
        state.connection(true, generation);
        auto succeed = [](const char*, const char*) { return true; };
        TEST_ASSERT_TRUE(state.clearRetained(succeed));
        TEST_ASSERT_TRUE(state.publishReading(succeed, "22", "998"));
    }

    QMP6988::MqttState state;
    auto succeed = [](const char*, const char*) { return true; };
    state.connection(true, 1);
    TEST_ASSERT_TRUE(state.clearRetained(succeed));
    unsigned generation = 1;
    int calls = 0;
    auto current = [&]() { return generation == 1; };
    auto publish = [&](const char*, const char*) { ++calls; ++generation; return true; };
    auto guarded = [&](const char* topic, const char* value) {
        return QMP6988::publishIfCurrent(current, publish, topic, value);
    };
    TEST_ASSERT_FALSE(state.publishReading(guarded, "22", "998"));
    TEST_ASSERT_EQUAL_INT(1, calls);
    TEST_ASSERT_FALSE(state.publishReading(guarded, "22", "998"));
    state.connection(true, generation);
    TEST_ASSERT_TRUE(state.clearRetained(succeed));
    TEST_ASSERT_TRUE(state.publishReading(succeed, "22", "998"));
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_signed_coefficients);
    RUN_TEST(test_invalid_calibration);
    RUN_TEST(test_pressure_unit_conversion);
    RUN_TEST(test_temperature_compensation);
    RUN_TEST(test_nonzero_raw_offsets);
    RUN_TEST(test_plausibility);
    RUN_TEST(test_invalid_measurements);
    RUN_TEST(test_randomized_measurements);
    RUN_TEST(test_mqtt_requires_fresh_readings_after_reconnect);
    RUN_TEST(test_mqtt_reconnect_between_polls);
    RUN_TEST(test_mqtt_partial_failure_requires_cleanup);
    RUN_TEST(test_mqtt_reconnect_during_publish);

    return UNITY_END();
}
