#include <unity.h>
#include "BleSensorParser.h"

static void assertEmpty(const BleSensorReading& reading) {
    TEST_ASSERT_TRUE(isnan(reading.temp));
    TEST_ASSERT_TRUE(isnan(reading.humidity));
    TEST_ASSERT_EQUAL_UINT16(0, reading.mv);
    TEST_ASSERT_EQUAL_UINT8(0xff, reading.battery);
    TEST_ASSERT_EQUAL_INT8(-1, reading.lowBattery);
    TEST_ASSERT_FALSE(reading.hasAcceleration);
    TEST_ASSERT_EQUAL_INT16(0, reading.accelX);
    TEST_ASSERT_EQUAL_INT16(0, reading.accelY);
    TEST_ASSERT_EQUAL_INT16(0, reading.accelZ);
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

void test_ksensor_dispatch_preserves_eddystone_frames() {
    BleSensorReading reading;
    // Synthetic KSensor frame with legacy version tag: 3000 mV and 25.5 C.
    const uint8_t sensor[] = {0x21, 0x01, 0x03, 0x0b, 0xb8, 0x19, 0x80};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfeaa, sensor, sizeof sensor, reading));
    TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
    TEST_ASSERT_EQUAL_FLOAT(25.5f, reading.temp);
    TEST_ASSERT_TRUE(isnan(reading.humidity));
    TEST_ASSERT_EQUAL_UINT8(0xff, reading.battery);  // Voltage is not percentage.
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0x1234, sensor, sizeof sensor, reading));
    assertEmpty(reading);

    // Plaintext v2 uses manufacturer data, with external temperature/humidity TLVs.
    const uint8_t v2[] = {0x53, 0x0a, 0x24, 0x42, 0x0b, 0xb8, 25, 4, 3, 0, 0xfd, 60};
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(v2, sizeof v2, reading));
    TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 25.3f, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(60, reading.humidity);
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0xfeaa, v2, sizeof v2, reading));
    assertEmpty(reading);

    // Eddystone identity/TLM stays with its existing decoder; KKM System shares FEAA.
    const uint8_t uid[18] = {0x00};
    const uint8_t tlm[14] = {0x20};
    const uint8_t systemFrame[11] = {0x22};
    const uint8_t encrypted[] = {0x06, 0x01, 0x03, 0x0b, 0xb8, 0x19, 0x80};
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0xfeaa, uid, sizeof uid, reading));
    assertEmpty(reading);
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0xfeaa, tlm, sizeof tlm, reading));
    assertEmpty(reading);
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfeaa, systemFrame, sizeof systemFrame, reading));
    TEST_ASSERT_EQUAL_UINT8(0, reading.battery);
    TEST_ASSERT_EQUAL_UINT16(0, reading.mv);
    TEST_ASSERT_FALSE(reading.hasAcceleration);
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0xfeaa, encrypted, sizeof encrypted, reading));
    assertEmpty(reading);
}

void test_ksensor_axes_and_system_percentage_dispatch() {
    BleSensorReading reading;
    const uint8_t axes[] = {0x21, 1, 0x0b, 0x0b, 0xb8, 0x19, 0x80, 0xff, 0x9c, 0, 0, 3, 0xe8};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfeaa, axes, sizeof axes, reading));
    TEST_ASSERT_TRUE(reading.hasAcceleration);
    TEST_ASSERT_EQUAL_INT16(-100, reading.accelX);
    TEST_ASSERT_EQUAL_INT16(0, reading.accelY);
    TEST_ASSERT_EQUAL_INT16(1000, reading.accelZ);

    const uint8_t systemFrame[] = {0x22, 47, 83, 1, 2, 3, 4, 5, 6, 6, 66};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfeaa, systemFrame, sizeof systemFrame, reading));
    TEST_ASSERT_EQUAL_UINT8(83, reading.battery);
    TEST_ASSERT_EQUAL_UINT16(0, reading.mv);
    TEST_ASSERT_TRUE(isnan(reading.temp));
    TEST_ASSERT_FALSE(reading.hasAcceleration);
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0x1234, systemFrame, sizeof systemFrame, reading));
    assertEmpty(reading);

    const uint8_t v2Axes[] = {0x53, 0x0a, 0x24, 47, 0x0b, 0xb8, 25, 7, 4, 0xff, 0x9c, 0, 0, 3, 0xe8};
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(v2Axes, sizeof v2Axes, reading));
    TEST_ASSERT_TRUE(reading.hasAcceleration);
    TEST_ASSERT_EQUAL_INT16(-100, reading.accelX);
    TEST_ASSERT_EQUAL_INT16(0, reading.accelY);
    TEST_ASSERT_EQUAL_INT16(1000, reading.accelZ);
    const uint8_t voltageOnly[] = {0x21, 0, 1, 0x0b, 0xb8};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfeaa, voltageOnly, sizeof voltageOnly, reading));
    TEST_ASSERT_FALSE(reading.hasAcceleration);
    TEST_ASSERT_EQUAL_UINT8(0xff, reading.battery);
}

void test_unsupported_battery_frames_dispatch() {
    BleSensorReading reading;
    // KKM's 0x2080 battery extension is not decoded.
    const uint8_t batteryExtension[] = {83, 0, 0};
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0x2080, batteryExtension, sizeof batteryExtension, reading));
    assertEmpty(reading);
    const uint8_t oldSystem[] = {0x22, 47, 6, 66, 1, 2, 3, 4, 5, 6};
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0xfeaa, oldSystem, sizeof oldSystem, reading));
    assertEmpty(reading);  // Firmware major 6 must never become a fabricated 6% battery.
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_dispatch_and_missing_fields);
    RUN_TEST(test_ksensor_dispatch_preserves_eddystone_frames);
    RUN_TEST(test_ksensor_axes_and_system_percentage_dispatch);
    RUN_TEST(test_unsupported_battery_frames_dispatch);
    RUN_TEST(test_truncated_frames_never_return_partial_readings);
    RUN_TEST(test_invalid_fields_reject_entire_frame);
    RUN_TEST(test_valid_zero_readings);
    RUN_TEST(test_new_advertisements_do_not_reuse_previous_readings);
    return UNITY_END();
}
