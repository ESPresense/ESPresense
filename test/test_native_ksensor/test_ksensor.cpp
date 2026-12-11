#include <unity.h>
#include "KSensor.h"

// Synthetic fixtures from KKM's plaintext legacy field layout, not hardware captures:
// https://github.com/kkmhogen/android_kbeaconlib2/blob/main/kbeaconlib2/src/main/java/com/kkmcn/kbeaconlib2/KBAdvPackage/KBAdvPacketSensor.java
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

static void assertAcceleration(const BleSensorReading& reading, int16_t x, int16_t y, int16_t z) {
    TEST_ASSERT_TRUE(reading.hasAcceleration);
    TEST_ASSERT_EQUAL_INT16(x, reading.accelX);
    TEST_ASSERT_EQUAL_INT16(y, reading.accelY);
    TEST_ASSERT_EQUAL_INT16(z, reading.accelZ);
}

void test_bc04p_legacy_version_variants() {
    // 3000 mV, 25.5 C, XYZ -100/0/1000 mg.
    uint8_t d[] = {0x21, 1, 0x0b, 0x0b, 0xb8, 0x19, 0x80, 0xff, 0x9c, 0, 0, 3, 0xe8};
    BleSensorReading reading;
    for (uint8_t version = 0; version < 2; ++version) {
        d[1] = version;
        TEST_ASSERT_TRUE(parseKSensor(d, sizeof d, reading));
        TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
        TEST_ASSERT_EQUAL_FLOAT(25.5f, reading.temp);
        TEST_ASSERT_TRUE(isnan(reading.humidity));
        TEST_ASSERT_EQUAL_UINT8(0xff, reading.battery);
        assertAcceleration(reading, -100, 0, 1000);
    }
}

void test_negative_temperature_and_humidity() {
    const uint8_t d[] = {0x21, 0, 7, 0x0c, 0xc6, 0xf5, 0xc0, 0x39, 0x80};
    BleSensorReading reading;
    TEST_ASSERT_TRUE(parseKSensor(d, sizeof d, reading));
    TEST_ASSERT_EQUAL_UINT16(3270, reading.mv);
    TEST_ASSERT_EQUAL_FLOAT(-10.25f, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(57.5f, reading.humidity);
}

void test_optional_fields_validate_without_becoming_measurements() {
    const uint8_t d[] = {0x21, 7, 0xff,
        0x0b, 0xb8, 0x19, 0x80, 0x39, 0x80, // voltage, temperature, humidity
        0xff, 0x9c, 0, 0, 3, 0xe8,           // XYZ
        1, 0, 0x01, 0xf4,                    // alarm, PIR, lux
        2, 0, 20, 0, 30,                     // VOC elapsed, VOC, NOX
        3, 0x01, 0x90,                       // CO2 elapsed, CO2
        1, 0, 10};                           // history type, record count
    BleSensorReading reading;
    TEST_ASSERT_TRUE(parseKSensor(d, sizeof d, reading));
    TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
    TEST_ASSERT_EQUAL_FLOAT(25.5f, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(57.5f, reading.humidity);
    for (size_t len = 0; len < sizeof d; ++len) {
        TEST_ASSERT_TRUE(parseKSensor(d, sizeof d, reading));
        TEST_ASSERT_FALSE(parseKSensor(d, len, reading));
        assertEmpty(reading);
    }
    const uint8_t axesOnly[] = {0x21, 0, 8, 0xff, 0x9c, 0, 0, 3, 0xe8};
    TEST_ASSERT_TRUE(parseKSensor(axesOnly, sizeof axesOnly, reading));
    assertAcceleration(reading, -100, 0, 1000);
    TEST_ASSERT_TRUE(isnan(reading.temp));
    TEST_ASSERT_TRUE(isnan(reading.humidity));
    TEST_ASSERT_EQUAL_UINT16(0, reading.mv);
}

void test_zero_values_and_absent_fields_do_not_reuse_readings() {
    const uint8_t all[] = {0x21, 0, 7, 0x0b, 0xb8, 0x19, 0x80, 0x39, 0x80};
    const uint8_t zero[] = {0x21, 0, 6, 0, 0, 0, 0};
    const uint8_t batteryOnly[] = {0x21, 0, 1, 0x0b, 0xb8};
    const uint8_t humidityOnly[] = {0x21, 0, 4, 0x64, 0};
    BleSensorReading reading;
    TEST_ASSERT_TRUE(parseKSensor(all, sizeof all, reading));
    TEST_ASSERT_TRUE(parseKSensor(zero, sizeof zero, reading));
    TEST_ASSERT_EQUAL_FLOAT(0, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(0, reading.humidity);
    TEST_ASSERT_EQUAL_UINT16(0, reading.mv);
    TEST_ASSERT_TRUE(parseKSensor(batteryOnly, sizeof batteryOnly, reading));
    TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
    TEST_ASSERT_TRUE(isnan(reading.temp));
    TEST_ASSERT_TRUE(isnan(reading.humidity));
    TEST_ASSERT_TRUE(parseKSensor(humidityOnly, sizeof humidityOnly, reading));
    TEST_ASSERT_EQUAL_FLOAT(100, reading.humidity);
    TEST_ASSERT_TRUE(isnan(reading.temp));
}

void test_invalid_or_unsupported_layouts_return_no_partial_reading() {
    BleSensorReading reading;
    const uint8_t valid[] = {0x21, 0, 7, 0x0b, 0xb8, 0x19, 0x80, 0x39, 0x80};
    const uint8_t bad[][9] = {
        {0x20, 0, 7, 0x0b, 0xb8, 0x19, 0x80, 0x39, 0x80}, // TLM
        {0x06, 0, 7, 0x0b, 0xb8, 0x19, 0x80, 0x39, 0x80}, // encrypted v1
        {0x07, 0, 7, 0x0b, 0xb8, 0x19, 0x80, 0x39, 0x80}, // encrypted v2
        {0x24, 0, 7, 0x0b, 0xb8, 0x19, 0x80, 0x39, 0x80}, // v2
        {0x21, 8, 7, 0x0b, 0xb8, 0x19, 0x80, 0x39, 0x80}, // unknown flag
        {0x21, 0x80, 7, 0x0b, 0xb8, 0x19, 0x80, 0x39, 0x80},
        {0x21, 0, 7, 0x0b, 0xb8, 0x19, 0x80, 0x64, 1},    // humidity >100
        {0x21, 0, 7, 0x0b, 0xb8, 0x19, 0x80, 0xff, 20},  // CPU-temp extension
    };
    for (const auto& d : bad) {
        TEST_ASSERT_TRUE(parseKSensor(valid, sizeof valid, reading));
        TEST_ASSERT_FALSE(parseKSensor(d, sizeof d, reading));
        assertEmpty(reading);
    }
    TEST_ASSERT_FALSE(parseKSensor(nullptr, 0, reading));
    assertEmpty(reading);
    TEST_ASSERT_FALSE(parseKSensor(nullptr, sizeof valid, reading));
    assertEmpty(reading);
    const uint8_t extra[] = {0x21, 0, 1, 0x0b, 0xb8, 0};
    TEST_ASSERT_FALSE(parseKSensor(extra, sizeof extra, reading));
    assertEmpty(reading);
}

void test_v2_temperature_humidity_and_optional_records() {
    const uint8_t d[] = {0x53, 0x0a, 0x24, 0x42, 0x0b, 0xb8, 25,
        4, 3, 0xff, 0x9c, 60,                  // -10 C, 60 % humidity
        7, 4, 0xff, 0x9c, 0, 0, 3, 0xe8,      // XYZ
        2, 5, 1, 2, 6, 0,                     // alarm, PIR
        3, 7, 0x01, 0xf4,                     // lux
        6, 8, 2, 0, 20, 0, 30,                // VOC elapsed, VOC, NOX
        4, 9, 3, 0x01, 0x90,                  // CO2 elapsed, CO2
        4, 0x0a, 1, 0, 10};                   // history type, record count
    BleSensorReading reading;
    TEST_ASSERT_TRUE(parseKSensorV2(d, sizeof d, reading));
    TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
    TEST_ASSERT_EQUAL_FLOAT(-10, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(60, reading.humidity);
    TEST_ASSERT_EQUAL_UINT8(0xff, reading.battery);
    TEST_ASSERT_EQUAL_INT8(-1, reading.lowBattery);
    assertAcceleration(reading, -100, 0, 1000);
}

void test_v2_battery_only_zero_and_unknown_records() {
    const uint8_t batteryOnly[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25};
    const uint8_t zero[] = {0x53, 0x0a, 0x24, 1, 0, 0, 0, 4, 3, 0, 0, 0};
    const uint8_t unknown[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25,
        1, 0xfe, 4, 0xfd, 1, 2, 3, 3, 2, 0, 0xfd};
    BleSensorReading reading;
    TEST_ASSERT_TRUE(parseKSensorV2(zero, sizeof zero, reading));
    TEST_ASSERT_EQUAL_FLOAT(0, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(0, reading.humidity);
    TEST_ASSERT_TRUE(parseKSensorV2(batteryOnly, sizeof batteryOnly, reading));
    TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
    TEST_ASSERT_TRUE(isnan(reading.temp)); // CPU temperature is not an external reading.
    TEST_ASSERT_TRUE(isnan(reading.humidity));
    TEST_ASSERT_TRUE(parseKSensorV2(unknown, sizeof unknown, reading));
    TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 25.3f, reading.temp);
    TEST_ASSERT_TRUE(isnan(reading.humidity));
}

void test_v2_duplicate_quantities_keep_first_but_validate_all() {
    uint8_t d[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25,
        3, 2, 0, 0xfd, 4, 3, 0, 0xfa, 100};
    BleSensorReading reading;
    TEST_ASSERT_TRUE(parseKSensorV2(d, sizeof d, reading));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 25.3f, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(100, reading.humidity);
    d[sizeof d - 1] = 101;
    TEST_ASSERT_FALSE(parseKSensorV2(d, sizeof d, reading));
    assertEmpty(reading);
}

void test_v2_truncation_and_invalid_records_are_atomic() {
    // A truncation exactly between records is valid; each truncated record is not.
    const uint8_t header[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25};
    BleSensorReading reading;
    for (size_t len = 0; len < sizeof header; ++len) {
        TEST_ASSERT_FALSE(parseKSensorV2(header, len, reading));
        assertEmpty(reading);
    }
    const uint8_t record[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25, 4, 3, 0, 0xfd, 60};
    for (size_t len = sizeof header + 1; len < sizeof record; ++len) {
        TEST_ASSERT_TRUE(parseKSensorV2(record, sizeof record, reading));
        TEST_ASSERT_FALSE(parseKSensorV2(record, len, reading));
        assertEmpty(reading);
    }
    const uint8_t bad[][12] = {
        {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25, 0, 0xfe, 0, 0, 0}, // zero length
        {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25, 4, 2, 0, 0xfd, 0}, // extra temp byte
        {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25, 4, 3, 0, 0xfd, 101}, // humidity range
        {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25, 5, 4, 0, 0, 0}, // short XYZ
        {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25, 9, 0xfe, 0, 0, 0}, // unknown overrun
    };
    for (const auto& d : bad) {
        TEST_ASSERT_TRUE(parseKSensorV2(record, sizeof record, reading));
        TEST_ASSERT_FALSE(parseKSensorV2(d, sizeof d, reading));
        assertEmpty(reading);
    }
    // Every known optional type has a fixed value size, including unpublished values.
    for (uint8_t type = 2; type <= 0x0a; ++type) {
        const uint8_t emptyValue[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25, 1, type};
        TEST_ASSERT_FALSE(parseKSensorV2(emptyValue, sizeof emptyValue, reading));
        assertEmpty(reading);
    }
    const uint8_t tail[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25, 3, 2, 0, 0xfd, 1};
    TEST_ASSERT_FALSE(parseKSensorV2(tail, sizeof tail, reading));
    assertEmpty(reading);
}

void test_v2_rejects_other_manufacturers_and_frame_types() {
    uint8_t d[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25};
    BleSensorReading reading;
    const uint8_t frameTypes[] = {0x03, 0x06, 0x07, 0x21, 0x22};
    for (uint8_t type : frameTypes) {
        d[2] = type;
        TEST_ASSERT_FALSE(parseKSensorV2(d, sizeof d, reading));
        assertEmpty(reading);
    }
    d[2] = 0x24;
    d[0] = 0x54;
    TEST_ASSERT_FALSE(parseKSensorV2(d, sizeof d, reading));
    d[0] = 0x53; d[1] = 0x0b;
    TEST_ASSERT_FALSE(parseKSensorV2(d, sizeof d, reading));
    TEST_ASSERT_FALSE(parseKSensorV2(nullptr, sizeof d, reading));
    assertEmpty(reading);
}

void test_axis_signed_limits_zero_and_missing_values() {
    const uint8_t legacy[] = {0x21, 0, 8, 0x80, 0, 0xff, 0xff, 0x7f, 0xff};
    const uint8_t v2[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25,
        7, 4, 0x80, 0, 0xff, 0xff, 0x7f, 0xff};
    const uint8_t zero[] = {0x21, 0, 8, 0, 0, 0, 0, 0, 0};
    const uint8_t v2Zero[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25,
        7, 4, 0, 0, 0, 0, 0, 0};
    const uint8_t batteryOnly[] = {0x21, 0, 1, 0x0b, 0xb8};
    const uint8_t v2BatteryOnly[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25};
    BleSensorReading reading;
    TEST_ASSERT_TRUE(parseKSensor(legacy, sizeof legacy, reading));
    assertAcceleration(reading, -32768, -1, 32767);
    TEST_ASSERT_TRUE(parseKSensorV2(v2, sizeof v2, reading));
    assertAcceleration(reading, -32768, -1, 32767);
    TEST_ASSERT_TRUE(parseKSensor(zero, sizeof zero, reading));
    assertAcceleration(reading, 0, 0, 0);
    TEST_ASSERT_TRUE(parseKSensor(batteryOnly, sizeof batteryOnly, reading));
    TEST_ASSERT_FALSE(reading.hasAcceleration);
    TEST_ASSERT_EQUAL_INT16(0, reading.accelX);
    TEST_ASSERT_TRUE(parseKSensorV2(v2Zero, sizeof v2Zero, reading));
    assertAcceleration(reading, 0, 0, 0);
    TEST_ASSERT_TRUE(parseKSensorV2(v2BatteryOnly, sizeof v2BatteryOnly, reading));
    TEST_ASSERT_FALSE(reading.hasAcceleration);
    TEST_ASSERT_EQUAL_INT16(0, reading.accelZ);
    const uint8_t humidityAndAxes[] = {0x21, 0, 0x0c, 0x32, 0, 0xff, 0xff, 0, 0, 0, 1};
    TEST_ASSERT_TRUE(parseKSensor(humidityAndAxes, sizeof humidityAndAxes, reading));
    TEST_ASSERT_EQUAL_FLOAT(50, reading.humidity);
    assertAcceleration(reading, -1, 0, 1);
}

void test_partial_axes_and_late_errors_clear_the_entire_reading() {
    const uint8_t legacy[] = {0x21, 0, 8, 0xff, 0xff, 0xff, 0xfe, 0xff, 0xfd};
    const uint8_t v2[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25,
        7, 4, 0xff, 0xff, 0xff, 0xfe, 0xff, 0xfd};
    BleSensorReading reading;
    for (size_t len = 3; len < sizeof legacy; ++len) {
        TEST_ASSERT_TRUE(parseKSensor(legacy, sizeof legacy, reading));
        assertAcceleration(reading, -1, -2, -3);
        TEST_ASSERT_FALSE(parseKSensor(legacy, len, reading));
        assertEmpty(reading);
    }
    for (size_t len = 8; len < sizeof v2; ++len) {
        TEST_ASSERT_TRUE(parseKSensorV2(v2, sizeof v2, reading));
        assertAcceleration(reading, -1, -2, -3);
        TEST_ASSERT_FALSE(parseKSensorV2(v2, len, reading));
        assertEmpty(reading);
    }
    // A valid XYZ record followed by an invalid humidity record cannot leak XYZ or voltage.
    const uint8_t lateError[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25,
        7, 4, 0, 1, 0, 2, 0, 3, 4, 3, 0, 0xfd, 101};
    TEST_ASSERT_FALSE(parseKSensorV2(lateError, sizeof lateError, reading));
    assertEmpty(reading);
    const uint8_t duplicate[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25,
        7, 4, 0xff, 0xff, 0xff, 0xfe, 0xff, 0xfd,
        7, 4, 0, 1, 0, 2, 0, 3};
    TEST_ASSERT_TRUE(parseKSensorV2(duplicate, sizeof duplicate, reading));
    assertAcceleration(reading, -1, -2, -3);
    const uint8_t badDuplicate[] = {0x53, 0x0a, 0x24, 1, 0x0b, 0xb8, 25,
        7, 4, 0, 1, 0, 2, 0, 3, 3, 4, 0, 4};
    TEST_ASSERT_FALSE(parseKSensorV2(badDuplicate, sizeof badDuplicate, reading));
    assertEmpty(reading);
}

void test_system_battery_percentage_boundaries_and_reset() {
    // Synthetic System fixture: type, model, percent, MAC[6], firmware major/minor.
    // https://github.com/kkmhogen/android_kbeaconlib2/blob/main/kbeaconlib2/src/main/java/com/kkmcn/kbeaconlib2/KBAdvPackage/KBAdvPacketSystem.java
    uint8_t systemFrame[] = {0x22, 0x42, 0, 0xdd, 0x33, 0x11, 0, 5, 0x88, 6, 1};
    const uint8_t sensor[] = {0x21, 0, 0x0b, 0x0b, 0xb8, 0x19, 0x80, 0, 1, 0, 2, 0, 3};
    BleSensorReading reading;
    const uint8_t percentages[] = {0, 50, 100};
    for (uint8_t percentage : percentages) {
        TEST_ASSERT_TRUE(parseKSensor(sensor, sizeof sensor, reading));
        systemFrame[2] = percentage;
        TEST_ASSERT_TRUE(parseKSystem(systemFrame, sizeof systemFrame, reading));
        TEST_ASSERT_EQUAL_UINT8(percentage, reading.battery);
        TEST_ASSERT_TRUE(isnan(reading.temp));
        TEST_ASSERT_TRUE(isnan(reading.humidity));
        TEST_ASSERT_EQUAL_UINT16(0, reading.mv);
        TEST_ASSERT_FALSE(reading.hasAcceleration);
    }
    systemFrame[2] = 101;
    TEST_ASSERT_FALSE(parseKSystem(systemFrame, sizeof systemFrame, reading));
    assertEmpty(reading);
    systemFrame[2] = 0xff;
    TEST_ASSERT_FALSE(parseKSystem(systemFrame, sizeof systemFrame, reading));
    assertEmpty(reading);
}

void test_system_rejects_other_frames_and_wrong_lengths() {
    uint8_t systemFrame[] = {0x22, 0x42, 50, 0xdd, 0x33, 0x11, 0, 5, 0x88, 6, 1};
    BleSensorReading reading;
    for (size_t len = 0; len < sizeof systemFrame; ++len) {
        TEST_ASSERT_TRUE(parseKSystem(systemFrame, sizeof systemFrame, reading));
        TEST_ASSERT_FALSE(parseKSystem(systemFrame, len, reading));
        assertEmpty(reading);
    }
    const uint8_t extra[] = {0x22, 0x42, 50, 0xdd, 0x33, 0x11, 0, 5, 0x88, 6, 1, 0};
    TEST_ASSERT_FALSE(parseKSystem(extra, sizeof extra, reading));
    assertEmpty(reading);
    const uint8_t otherFrames[] = {0x00, 0x06, 0x07, 0x20, 0x21, 0x24};
    for (uint8_t frame : otherFrames) {
        systemFrame[0] = frame;
        TEST_ASSERT_FALSE(parseKSystem(systemFrame, sizeof systemFrame, reading));
        assertEmpty(reading);
    }
    TEST_ASSERT_FALSE(parseKSystem(nullptr, sizeof systemFrame, reading));
    assertEmpty(reading);
}

void test_older_system_firmware_version_is_not_battery_percent() {
    // Synthetic older 10-byte System layout from KKM's 2021 manual, page 18:
    // type, model, firmware major/minor, MAC[6]. There is no battery field.
    // https://manuals.plus/m/ae59556ea033cfbb393a4272add20e9dfa7aee93f7bc2a3e8a7f747e140ef8fa.pdf#page=18
    const uint8_t older[] = {0x22, 47, 6, 66, 0xdd, 0x33, 0x11, 0, 5, 0x88};
    BleSensorReading reading;
    reading.battery = 80;
    TEST_ASSERT_FALSE(parseKSystem(older, sizeof older, reading));
    assertEmpty(reading); // Firmware major 6 must never become a 6% battery reading.
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_bc04p_legacy_version_variants);
    RUN_TEST(test_negative_temperature_and_humidity);
    RUN_TEST(test_optional_fields_validate_without_becoming_measurements);
    RUN_TEST(test_zero_values_and_absent_fields_do_not_reuse_readings);
    RUN_TEST(test_invalid_or_unsupported_layouts_return_no_partial_reading);
    RUN_TEST(test_v2_temperature_humidity_and_optional_records);
    RUN_TEST(test_v2_battery_only_zero_and_unknown_records);
    RUN_TEST(test_v2_duplicate_quantities_keep_first_but_validate_all);
    RUN_TEST(test_v2_truncation_and_invalid_records_are_atomic);
    RUN_TEST(test_v2_rejects_other_manufacturers_and_frame_types);
    RUN_TEST(test_axis_signed_limits_zero_and_missing_values);
    RUN_TEST(test_partial_axes_and_late_errors_clear_the_entire_reading);
    RUN_TEST(test_system_battery_percentage_boundaries_and_reset);
    RUN_TEST(test_system_rejects_other_frames_and_wrong_lengths);
    RUN_TEST(test_older_system_firmware_version_is_not_battery_percent);
    return UNITY_END();
}
