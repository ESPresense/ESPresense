#include <unity.h>
#include "GoveeH5105.h"

void test_captured_packets() {
    // govee-ble GVH5105_SERVICE_INFO_2: company 1, payload 010103325e64.
    const uint8_t d[] = {1, 0, 1, 1, 3, 0x32, 0x5e, 100};
    GoveeH5105 g;
    TEST_ASSERT_TRUE(parseGoveeH5105("GVH5105_7336", d, sizeof d, g));
    TEST_ASSERT_TRUE(g.valid);
    TEST_ASSERT_FLOAT_WITHIN(0.001, 20.9, g.temp);
    TEST_ASSERT_FLOAT_WITHIN(0.001, 50.2, g.humidity);
    TEST_ASSERT_EQUAL_UINT8(100, g.battery);
    const uint8_t combined[] = {1,0,1,1,3,0x3a,0xed,100,
        0x4c,0,2,0x15,'I','N','T','E','L','L','I','_','R','O','C','K','S','_','H','W','P',0x75,0xf2,0xff,0x0c};
    TEST_ASSERT_TRUE(parseGoveeH5105("GVH5105_7336", combined, sizeof combined, g));
    TEST_ASSERT_FLOAT_WITHIN(0.001, 21.1, g.temp);
    TEST_ASSERT_FLOAT_WITHIN(0.001, 69.3, g.humidity);
}

void test_sign_zero_and_error() {
    uint8_t d[] = {1,0,1,1,0x80,0x27,0x10,50}; // -1 C, 0 %
    GoveeH5105 g;
    TEST_ASSERT_TRUE(parseGoveeH5105("GVH5105_7336", d, sizeof d, g));
    TEST_ASSERT_TRUE(g.valid);
    TEST_ASSERT_FLOAT_WITHIN(0.001, -1, g.temp);
    TEST_ASSERT_EQUAL_FLOAT(0, g.humidity);
    d[4] = d[5] = d[6] = 0;
    TEST_ASSERT_TRUE(parseGoveeH5105("Govee_H5105_7336", d, sizeof d, g));
    TEST_ASSERT_TRUE(g.valid);
    TEST_ASSERT_EQUAL_FLOAT(0, g.temp);
    d[7] |= 0x80;
    TEST_ASSERT_TRUE(parseGoveeH5105("GVH5105_7336", d, sizeof d, g));
    TEST_ASSERT_FALSE(g.valid);
    TEST_ASSERT_EQUAL_UINT8(50, g.battery);
}

void test_rejects_malformed_and_other_devices() {
    uint8_t d[] = {1,0,1,1,3,0x32,0x5e,100};
    GoveeH5105 g;
    for (size_t n = 0; n < sizeof d; ++n)
        TEST_ASSERT_FALSE(parseGoveeH5105("GVH5105_7336", d, n, g));
    TEST_ASSERT_FALSE(parseGoveeH5105("GVH5106_7336", d, sizeof d, g));
    TEST_ASSERT_FALSE(parseGoveeH5105("", d, sizeof d, g));
    d[0] = 0x4c;
    TEST_ASSERT_FALSE(parseGoveeH5105("GVH5105_7336", d, sizeof d, g));
    d[0] = 1; d[7] = 101;
    TEST_ASSERT_FALSE(parseGoveeH5105("GVH5105_7336", d, sizeof d, g));
}
int main() {
    UNITY_BEGIN();
    RUN_TEST(test_captured_packets);
    RUN_TEST(test_sign_zero_and_error);
    RUN_TEST(test_rejects_malformed_and_other_devices);
    return UNITY_END();
}
