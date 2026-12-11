#include <unity.h>
#include <type_traits>
#include "BleSensorParser.h"

static_assert(BLE_AXIS == 0);
static_assert(sizeof(BleSensorReading) == 12, "Disabled axes must consume no reading storage");
template<class T, class = void> struct HasAxes : std::false_type {};
template<class T> struct HasAxes<T, std::void_t<decltype(T::accelX)>> : std::true_type {};
static_assert(!HasAxes<BleSensorReading>::value, "Axis members must be compiled out");

void test_legacy_axes_do_not_prevent_voltage_temperature() {
    const uint8_t data[] = {0x21, 1, 0x0b, 0x0b, 0xb8, 0x19, 0x80, 0xff, 0x9c, 0, 0, 3, 0xe8};
    BleSensorReading reading;
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfeaa, data, sizeof data, reading));
    TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
    TEST_ASSERT_EQUAL_FLOAT(25.5f, reading.temp);
    TEST_ASSERT_FALSE(parseBleSensorServiceData(0xfeaa, data, sizeof data - 1, reading));
    TEST_ASSERT_EQUAL_UINT16(0, reading.mv);
}
void test_v2_axes_and_battery_metadata() {
    const uint8_t data[] = {0x53, 0x0a, 0x24, 47, 0x0b, 0xb8, 25,
        7, 4, 0xff, 0x9c, 0, 0, 3, 0xe8, 4, 3, 0xff, 0x9c, 60};
    BleSensorReading reading;
    TEST_ASSERT_TRUE(parseBleSensorManufacturerData(data, sizeof data, reading));
    TEST_ASSERT_EQUAL_UINT16(3000, reading.mv);
    TEST_ASSERT_EQUAL_FLOAT(-10, reading.temp);
    TEST_ASSERT_EQUAL_FLOAT(60, reading.humidity);
    TEST_ASSERT_FALSE(parseBleSensorManufacturerData(data, 14, reading));
    TEST_ASSERT_FALSE(parseBleSensorManufacturerData(data, sizeof data - 1, reading));
    const uint8_t systemFrame[] = {0x22, 47, 83, 1, 2, 3, 4, 5, 6, 6, 66};
    TEST_ASSERT_TRUE(parseBleSensorServiceData(0xfeaa, systemFrame, sizeof systemFrame, reading));
    TEST_ASSERT_EQUAL_UINT8(83, reading.battery);
}
int main() {
    UNITY_BEGIN();
    RUN_TEST(test_legacy_axes_do_not_prevent_voltage_temperature);
    RUN_TEST(test_v2_axes_and_battery_metadata);
    return UNITY_END();
}
