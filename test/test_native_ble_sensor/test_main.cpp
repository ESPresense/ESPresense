#include <unity.h>
#include "BleSensorParser.h"

static void assertEmpty(const BleSensorReading& reading) {
    TEST_ASSERT_TRUE(isnan(reading.temp));
    TEST_ASSERT_TRUE(isnan(reading.humidity));
    TEST_ASSERT_EQUAL_UINT16(0, reading.mv);
    TEST_ASSERT_EQUAL_UINT8(0xff, reading.battery);
    TEST_ASSERT_EQUAL_INT8(-1, reading.lowBattery);
}

void test_dispatch_and_missing_fields() {
    BleSensorReading reading;
    const uint8_t govee[] = {1, 0, 1, 1, 3, 0x32, 0x5e, 100};
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(govee, sizeof govee, reading));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 20.9f, reading.temp);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 50.2f, reading.humidity);
    TEST_ASSERT_EQUAL_UINT8(100, reading.battery);
    TEST_ASSERT_EQUAL_INT8(-1, reading.lowBattery);

    const uint8_t eye[] = {0x9a, 0x08, 1, 0x80, 0x6d};
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(eye, sizeof eye, reading));
    TEST_ASSERT_EQUAL_UINT16(3090, reading.mv);
    TEST_ASSERT_TRUE(isnan(reading.temp));
    TEST_ASSERT_TRUE(isnan(reading.humidity));
    TEST_ASSERT_EQUAL_UINT8(0xff, reading.battery);

    const uint8_t unknown[] = {0xff, 0xff, 1, 1};
    TEST_ASSERT_FALSE(parseBleSensorManufacturerData(unknown, sizeof unknown, reading));
    assertEmpty(reading);
    TEST_ASSERT_FALSE(parseBleSensorManufacturerData(nullptr, 0, reading));
    assertEmpty(reading);
}

void test_truncated_frames_never_return_partial_readings() {
    const uint8_t eye[] = {0x9a, 0x08, 1, 0xb7, 0x08, 0xb4, 0x12, 0x0c, 0xcb, 0x0b, 0xff, 0xc7, 0x67};
    BleSensorReading reading;
    for (size_t len = 0; len < sizeof eye; ++len) {
        TEST_ASSERT_TRUE(parseBleSensorManufacturerData(eye, sizeof eye, reading));
        TEST_ASSERT_FALSE(parseBleSensorManufacturerData(eye, len, reading));
        assertEmpty(reading);
    }
    const uint8_t govee[] = {1, 0, 1, 1, 3, 0x32, 0x5e, 100};
    for (size_t len = 0; len < sizeof govee; ++len) {
        TEST_ASSERT_TRUE(parseBleSensorManufacturerData(govee, sizeof govee, reading));
        TEST_ASSERT_FALSE(parseBleSensorManufacturerData(govee, len, reading));
        assertEmpty(reading);
    }
}

void test_invalid_fields_reject_entire_frame() {
    BleSensorReading reading;
    const uint8_t badHumidity[] = {0x9a, 0x08, 1, 3, 0x08, 0xb4, 101};
    TEST_ASSERT_FALSE(parseBleSensorManufacturerData(badHumidity, sizeof badHumidity, reading));
    assertEmpty(reading);
    const uint8_t badFrames[][8] = {
        {1, 0, 1, 2, 3, 0x32, 0x5e, 100}, // unknown frame type
        {1, 0, 1, 1, 3, 0x32, 0x5e, 101}, // battery > 100%
        {1, 0, 1, 1, 3, 0x32, 0x5e, 0x80 | 50}, // sensor error
        {1, 0, 1, 1, 0x0f, 0x46, 0x28, 50}, // temperature 100.1 C
        {1, 0, 1, 1, 0x86, 0x1e, 0x68, 50}, // temperature -40.1 C
    };
    for (size_t i = 0; i < sizeof badFrames / sizeof *badFrames; ++i) {
        TEST_ASSERT_FALSE(parseBleSensorManufacturerData(badFrames[i], 8, reading));
        assertEmpty(reading);
    }
}

void test_valid_zero_readings() {
    BleSensorReading reading;
    const uint8_t govee[] = {1, 0, 1, 1, 0, 0, 0, 0};
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(govee, sizeof govee, reading));
    TEST_ASSERT_EQUAL_FLOAT(0, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(0, reading.humidity);
    TEST_ASSERT_EQUAL_UINT8(0, reading.battery);
    const uint8_t eye[] = {0x9a, 0x08, 1, 3, 0, 0, 0};
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(eye, sizeof eye, reading));
    TEST_ASSERT_EQUAL_FLOAT(0, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(0, reading.humidity);
}

void test_new_advertisements_do_not_reuse_previous_readings() {
    BleSensorReading reading;
    const uint8_t valid[] = {1, 0, 1, 1, 3, 0x32, 0x5e, 100};
    const uint8_t error[] = {1, 0, 1, 1, 3, 0x32, 0x5e, 0x80 | 50};
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(valid, sizeof valid, reading));
    TEST_ASSERT_TRUE(isfinite(reading.temp));
    TEST_ASSERT_FALSE(parseBleSensorManufacturerData(error, sizeof error, reading));
    assertEmpty(reading);
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(valid, sizeof valid, reading));
    const uint8_t batteryOnly[] = {0x9a, 0x08, 1, 0x80, 0x6d};
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(batteryOnly, sizeof batteryOnly, reading));
    TEST_ASSERT_TRUE(isnan(reading.temp));
    TEST_ASSERT_TRUE(isnan(reading.humidity));
    TEST_ASSERT_EQUAL_UINT16(3090, reading.mv);
    TEST_ASSERT_EQUAL_UINT8(0xff, reading.battery);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_dispatch_and_missing_fields);
    RUN_TEST(test_truncated_frames_never_return_partial_readings);
    RUN_TEST(test_invalid_fields_reject_entire_frame);
    RUN_TEST(test_valid_zero_readings);
    RUN_TEST(test_new_advertisements_do_not_reuse_previous_readings);
    return UNITY_END();
}
