#include "unity.h"
#include "ReportSlots.h"
using ReportSlots::crossed;

static void regular_phase_and_subdivision() {
    TEST_ASSERT_EQUAL_UINT(20, ReportSlots::slot("watch:alice"));
    TEST_ASSERT_EQUAL_INT(4060, crossed(1560, 4100, 5000, 2, 1560).end);
    TEST_ASSERT_EQUAL_INT(3226, crossed(1560, 3226, 5000, 3, 1560).end);
    TEST_ASSERT_EQUAL_INT(4893, crossed(3226, 4893, 5000, 3, 1560).end);
    TEST_ASSERT_TRUE(crossed(4100, 6560, 5000, 2, 1560).regular);
    TEST_ASSERT_EQUAL_INT(0, crossed(6560, 6560, 5000, 2, 1560).end);
}

static void catch_up_and_clock_changes() {
    auto late = crossed(1560, 12000, 5000, 2, 1560);
    TEST_ASSERT_TRUE(late.regular);
    TEST_ASSERT_EQUAL_INT(6560, late.start);
    TEST_ASSERT_EQUAL_INT(11560, late.end);
    TEST_ASSERT_EQUAL_INT(0, crossed(12000, 11500, 5000, 2, 1560).end);
    TEST_ASSERT_EQUAL_INT(0, crossed(1560, 4060, 0, 2, 0).end);
    TEST_ASSERT_EQUAL_INT(4, crossed(3, 4, 3, 10, 0).end);
}

static void freezes_the_last_sample_before_a_boundary() {
    using namespace ReportSlots;
    const auto regular = crossed(6510, 6610, 5000, 2, 1560);
    TEST_ASSERT_TRUE(select(regular, 6510, false, false, false) == Selection::Capture);
    // Later advertisements before the loop publishes must leave this snapshot alone.
    TEST_ASSERT_TRUE(select(crossed(6610, 6810, 5000, 2, 1560), 6710, false, true, false) == Selection::Keep);
    TEST_ASSERT_TRUE(select(regular, 6560, false, false, true) == Selection::Discard);
    TEST_ASSERT_TRUE(select(crossed(1560, 12000, 5000, 2, 1560), 2000, false, false, false) == Selection::Discard);
    auto early = crossed(1560, 4060, 5000, 2, 1560);
    TEST_ASSERT_TRUE(select(early, 4050, false, false, false) == Selection::Discard);
    TEST_ASSERT_TRUE(select(early, 4050, false, false, true) == Selection::Capture);
    TEST_ASSERT_TRUE(select(early, 4050, true, false, true) == Selection::Discard);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(regular_phase_and_subdivision);
    RUN_TEST(catch_up_and_clock_changes);
    RUN_TEST(freezes_the_last_sample_before_a_boundary);
    return UNITY_END();
}
