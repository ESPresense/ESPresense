// BL0942 frame decoding (Shelly Gen4 plugs).
#include <unity.h>

#include "BL0942.h"

namespace {
constexpr float VREF = 25169.8283f, IREF = 248840.3204f;  // Shelly Plug US Gen4

void put24(uint8_t* f, size_t i, uint32_t v) {
    f[i] = v;
    f[i + 1] = v >> 8;
    f[i + 2] = v >> 16;
}

// 120 V, 0.833 A, 100 W (or the given raw power).
void frame(uint8_t* f, int32_t watt = 97853) {
    for (size_t i = 0; i < BL0942_FRAME; i++) f[i] = 0;
    f[0] = 0x55;
    put24(f, 1, 207284);
    put24(f, 4, 3020379);
    put24(f, 10, (uint32_t)watt);
    put24(f, 13, 0x0104D2);  // low 16 bits: 1234
    uint8_t sum = 0x58;
    for (size_t i = 0; i < BL0942_FRAME - 1; i++) sum += f[i];
    f[BL0942_FRAME - 1] = sum ^ 0xFF;
}
}  // namespace

void test_decodes_a_frame() {
    uint8_t f[BL0942_FRAME];
    frame(f);
    CseReading r;
    TEST_ASSERT_TRUE(blDecode(f, VREF, IREF, r));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 120.0f, r.voltage);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.833f, r.current);
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 100.0f, r.power);
    TEST_ASSERT_EQUAL_UINT16(1234, r.cfPulses);
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 428.6f, r.joulesPerPulse);
}

void test_negative_power() {
    uint8_t f[BL0942_FRAME];
    frame(f, -978);
    CseReading r;
    TEST_ASSERT_TRUE(blDecode(f, VREF, IREF, r));
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -1.0f, r.power);
}

void test_bad_checksum_or_header_rejected() {
    uint8_t f[BL0942_FRAME];
    CseReading r;
    frame(f);
    f[5] ^= 1;
    TEST_ASSERT_FALSE(blDecode(f, VREF, IREF, r));
    frame(f);
    f[0] = 0x54;
    f[BL0942_FRAME - 1]++;  // checksum still right
    TEST_ASSERT_FALSE(blDecode(f, VREF, IREF, r));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_decodes_a_frame);
    RUN_TEST(test_negative_power);
    RUN_TEST(test_bad_checksum_or_header_rejected);
    return UNITY_END();
}
