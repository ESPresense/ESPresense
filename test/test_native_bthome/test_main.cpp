#include <unity.h>
#include "BleSensorParser.h"

static void assertEmpty(const BleSensorReading& r) {
    TEST_ASSERT_TRUE(isnan(r.temp));
    TEST_ASSERT_TRUE(isnan(r.humidity));
    TEST_ASSERT_EQUAL_UINT8(0xff, r.battery);
    TEST_ASSERT_EQUAL_UINT16(0, r.mv);
    TEST_ASSERT_EQUAL_INT8(-1, r.lowBattery);
}

void test_documented_v2_example() {
    // https://bthome.io/format/: 25.00 C, 50.55%.
    const uint8_t d[] = {0x40, 2, 0xc4, 9, 3, 0xbf, 0x13};
    BleSensorReading r;
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfcd2, d, sizeof d, r));
    TEST_ASSERT_FLOAT_WITHIN(0.001, 25, r.temp);
    TEST_ASSERT_FLOAT_WITHIN(0.001, 50.55, r.humidity);
    TEST_ASSERT_EQUAL_UINT8(0xff, r.battery);
}

void test_documented_v1_example() {
    // https://bthome.io/v1/: same measurements, with per-object length/type headers.
    const uint8_t d[] = {0x23, 2, 0xc4, 9, 3, 3, 0xbf, 0x13};
    BleSensorReading r;
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0x181c, d, sizeof d, r));
    TEST_ASSERT_FLOAT_WITHIN(0.001, 25, r.temp);
    TEST_ASSERT_FLOAT_WITHIN(0.001, 50.55, r.humidity);
}

void test_mixed_v2_objects() {
    const uint8_t d[] = {0x44, 0, 9, 1, 97, 2, 0x18, 0xfc, 3, 0, 0,
        4, 0x13, 0x8a, 1, 0x0c, 2, 0x0c, 0x15, 1, 0x21, 0,
        0x3b, 1, 3, 5, 0x53, 3, 'a', 'b', 'c', 0xf0, 1, 0};
    BleSensorReading r;
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfcd2, d, sizeof d, r));
    TEST_ASSERT_FLOAT_WITHIN(0.001, -10, r.temp);
    TEST_ASSERT_EQUAL_FLOAT(0, r.humidity);
    TEST_ASSERT_EQUAL_UINT8(97, r.battery);
    TEST_ASSERT_EQUAL_UINT16(3074, r.mv);
    TEST_ASSERT_EQUAL_INT8(1, r.lowBattery);
}

void test_alternate_encodings_and_first_channel() {
    BleSensorReading r;
    const uint8_t d[] = {0x40, 0x2e, 35, 0x45, 0x11, 1, 0x45, 0, 0, 0x4a, 30, 0};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfcd2, d, sizeof d, r));
    TEST_ASSERT_FLOAT_WITHIN(0.001, 27.3, r.temp);
    TEST_ASSERT_EQUAL_FLOAT(35, r.humidity);
    TEST_ASSERT_EQUAL_UINT16(3000, r.mv);
    const uint8_t signedByte[] = {0x40, 0x57, 0xea};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfcd2, signedByte, sizeof signedByte, r));
    TEST_ASSERT_EQUAL_FLOAT(-22, r.temp);
    const uint8_t scaledByte[] = {0x40, 0x58, 0xea};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfcd2, scaledByte, sizeof scaledByte, r));
    TEST_ASSERT_FLOAT_WITHIN(0.001, -7.7, r.temp);
}

void test_v1_mixed_and_zero_values() {
    const uint8_t d[] = {2, 1, 0, 0x23, 2, 0, 0, 2, 0x2e, 0, 3, 0x0c, 0xb8, 0x0b,
        2, 0x15, 0, 4, 4, 0x13, 0x8a, 1};
    BleSensorReading r;
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0x181c, d, sizeof d, r));
    TEST_ASSERT_EQUAL_UINT8(0, r.battery);
    TEST_ASSERT_EQUAL_FLOAT(0, r.temp);
    TEST_ASSERT_EQUAL_FLOAT(0, r.humidity);
    TEST_ASSERT_EQUAL_UINT16(3000, r.mv);
    TEST_ASSERT_EQUAL_INT8(0, r.lowBattery);
}

void test_rejects_bad_v2_without_partial_readings() {
    const uint8_t bad[][8] = {
        {0x41, 1, 50}, // encrypted
        {0x20, 1, 50}, // wrong version
        {0x42, 1, 50}, // reserved bit
        {0x40, 1, 101}, // invalid battery
        {0x40, 3, 0x11, 0x27}, // humidity 100.01%
        {0x40, 1, 50, 0x15, 2}, // invalid boolean after valid battery
        {0x40, 1, 50, 0x7f}, // unknown object, no safe length
        {0x40, 2, 0, 0, 1, 50}, // descending object IDs
        {0x40, 1, 50, 0x53, 3, 'x'}, // truncated text
        {0x40, 1, 50, 0x3b, 0x21, 3, 5}, // reserved command bits
        {0x40, 1, 50, 0x4a, 0xff, 0xff}, // voltage cannot fit mV output
    };
    const size_t sizes[] = {3, 3, 3, 3, 4, 5, 4, 6, 6, 7, 6};
    BleSensorReading r;
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        r.temp = 25;
        r.battery = 80;
        TEST_ASSERT_FALSE(parseBleSensorServiceData(0xfcd2, bad[i], sizes[i], r));
        assertEmpty(r);
    }
    const uint8_t d[] = {0x40, 2, 0xc4, 9};
    for (size_t len = 0; len < sizeof d; ++len) {
        TEST_ASSERT_FALSE(parseBleSensorServiceData(0xfcd2, d, len, r));
        assertEmpty(r);
    }
}

void test_rejects_bad_v1_and_encrypted_service() {
    const uint8_t bad[][8] = {
        {0}, // zero object length
        {0xa2, 1, 50}, // reserved data type
        {0x43, 2, 0xc4, 9}, // unsupported float encoding
        {0x21, 2}, // temperature record without a value
        {2, 1, 101}, // invalid battery
        {3, 3, 0x11, 0x27}, // humidity > 100%
        {2, 1, 50, 0x23, 2, 0xc4}, // truncated temperature after valid battery
    };
    const size_t sizes[] = {1, 3, 4, 2, 3, 4, 6};
    BleSensorReading r;
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        TEST_ASSERT_FALSE(parseBleSensorServiceData(0x181c, bad[i], sizes[i], r));
        assertEmpty(r);
    }
    const uint8_t d[] = {2, 1, 50};
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0x181e, d, sizeof d, r));
    assertEmpty(r);
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0x1234, d, sizeof d, r));
    assertEmpty(r);
}

void test_v1_width_and_signedness_come_from_header() {
    const uint8_t d[] = {3, 1, 50, 0, // uint16 battery = 50
        0x22, 2, 10, // sint8 temperature = 0.10 C
        5, 3, 0xbf, 0x13, 0, 0, // uint32 humidity = 50.55%
        2, 0x0c, 100}; // uint8 voltage = 100 mV
    BleSensorReading r;
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0x181c, d, sizeof d, r));
    TEST_ASSERT_EQUAL_UINT8(50, r.battery);
    TEST_ASSERT_FLOAT_WITHIN(0.001, 0.1, r.temp);
    TEST_ASSERT_FLOAT_WITHIN(0.001, 50.55, r.humidity);
    TEST_ASSERT_EQUAL_UINT16(100, r.mv);

    const uint8_t unsignedTemperature[] = {3, 2, 0xc4, 9};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0x181c, unsignedTemperature, sizeof unsignedTemperature, r));
    TEST_ASSERT_FLOAT_WITHIN(0.001, 25, r.temp);
}

void test_v1_integer_widths_and_sign_extension() {
    BleSensorReading r;
    uint8_t d[10] = {};
    for (size_t width = 1; width <= 8; ++width) {
        d[0] = width + 1;
        d[1] = 1;
        d[2] = 97;
        for (size_t i = 1; i < width; ++i) d[i + 2] = 0;
        TEST_ASSERT_TRUE(parseBleSensorServiceData(0x181c, d, width + 2, r));
        TEST_ASSERT_EQUAL_UINT8(97, r.battery);

        d[0] |= 0x20;
        d[1] = 2;
        d[2] = 0xf6;
        for (size_t i = 1; i < width; ++i) d[i + 2] = 0xff;
        TEST_ASSERT_TRUE(parseBleSensorServiceData(0x181c, d, width + 2, r));
        TEST_ASSERT_FLOAT_WITHIN(0.001, -0.1, r.temp);
    }
    const uint8_t minimum[] = {0x29, 2, 0, 0, 0, 0, 0, 0, 0, 0x80};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0x181c, minimum, sizeof minimum, r));
    TEST_ASSERT_TRUE(isfinite(r.temp));
    TEST_ASSERT_TRUE(r.temp < 0);
}

void test_v1_invalid_integer_ranges_and_widths() {
    const uint8_t bad[][12] = {
        {0x22, 1, 0xff}, // negative battery
        {0x23, 3, 0xff, 0xff}, // negative humidity
        {0x22, 0x15, 0xff}, // negative low-battery flag
        {0x23, 0x0c, 0xff, 0xff}, // negative voltage
        {9, 1, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, // uint64 overflow of battery range
        {10, 1, 50, 0, 0, 0, 0, 0, 0, 0, 0}, // unsupported 9-byte integer
    };
    const size_t sizes[] = {3, 4, 3, 4, 10, 11};
    BleSensorReading r;
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        TEST_ASSERT_FALSE(parseBleSensorServiceData(0x181c, bad[i], sizes[i], r));
        assertEmpty(r);
    }
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_documented_v2_example);
    RUN_TEST(test_documented_v1_example);
    RUN_TEST(test_mixed_v2_objects);
    RUN_TEST(test_alternate_encodings_and_first_channel);
    RUN_TEST(test_v1_mixed_and_zero_values);
    RUN_TEST(test_rejects_bad_v2_without_partial_readings);
    RUN_TEST(test_rejects_bad_v1_and_encrypted_service);
    RUN_TEST(test_v1_width_and_signedness_come_from_header);
    RUN_TEST(test_v1_integer_widths_and_sign_extension);
    RUN_TEST(test_v1_invalid_integer_ranges_and_widths);
    return UNITY_END();
}
