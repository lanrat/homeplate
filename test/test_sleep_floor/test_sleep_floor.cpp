#include <unity.h>
#include "sleep_floor.h"

#define REGULAR 15
#define TIMER 3
#define PERIOD 1200

void setUp(void) {}
void tearDown(void) {}

void test_plan_cold_boot_keeps_regular_floor(void)
{
    SleepFloorPlan p = sleepFloorPlan(false, PERIOD, false, true, REGULAR, TIMER);
    TEST_ASSERT_EQUAL_UINT32(REGULAR, p.initialSec);
    TEST_ASSERT_FALSE(p.waitForMqtt);
}

void test_plan_timer_wake_with_mqtt_waits_for_subscriptions(void)
{
    SleepFloorPlan p = sleepFloorPlan(false, PERIOD, true, true, REGULAR, TIMER);
    TEST_ASSERT_EQUAL_UINT32(REGULAR, p.initialSec);
    TEST_ASSERT_TRUE(p.waitForMqtt);
}

void test_plan_timer_wake_without_mqtt_uses_short_floor(void)
{
    SleepFloorPlan p = sleepFloorPlan(false, PERIOD, true, false, REGULAR, TIMER);
    TEST_ASSERT_EQUAL_UINT32(TIMER, p.initialSec);
    TEST_ASSERT_FALSE(p.waitForMqtt);
}

void test_plan_always_on_uses_period(void)
{
    SleepFloorPlan p = sleepFloorPlan(true, PERIOD, true, true, REGULAR, TIMER);
    TEST_ASSERT_EQUAL_UINT32(PERIOD, p.initialSec);
    TEST_ASSERT_FALSE(p.waitForMqtt);
}

void test_shorten_to_grace_after_anchor(void)
{
    uint32_t out = 0;
    TEST_ASSERT_TRUE(sleepFloorShortenedDeadline(17000, 2500, TIMER, false, 0, &out));
    TEST_ASSERT_EQUAL_UINT32(5500, out);
}

void test_shorten_never_extends(void)
{
    uint32_t out = 0;
    // anchor late (slow broker): grace would end after the regular deadline
    TEST_ASSERT_FALSE(sleepFloorShortenedDeadline(17000, 15000, TIMER, false, 0, &out));
}

void test_shorten_keeps_delay_sleep_request(void)
{
    uint32_t out = 0;
    // a tap at 2 s asked to stay up until 12 s: the floor must not cut it
    TEST_ASSERT_TRUE(sleepFloorShortenedDeadline(17000, 2500, TIMER, true, 12000, &out));
    TEST_ASSERT_EQUAL_UINT32(12000, out);
}

void test_shorten_ignores_expired_request(void)
{
    uint32_t out = 0;
    // setup()'s own startActivity() bump has long expired
    TEST_ASSERT_TRUE(sleepFloorShortenedDeadline(17000, 2500, TIMER, true, 1000, &out));
    TEST_ASSERT_EQUAL_UINT32(5500, out);
}

void test_shorten_across_millis_wraparound(void)
{
    uint32_t out = 0;
    uint32_t anchor = 0xFFFFF000UL;           // 4096 ms before wraparound
    uint32_t current = anchor + 15000;          // wrapped
    TEST_ASSERT_TRUE(sleepFloorShortenedDeadline(current, anchor, TIMER, false, 0, &out));
    TEST_ASSERT_EQUAL_UINT32(anchor + 3000, out);
}

int main(int argc, char **argv)
{
    UNITY_BEGIN();
    RUN_TEST(test_plan_cold_boot_keeps_regular_floor);
    RUN_TEST(test_plan_timer_wake_with_mqtt_waits_for_subscriptions);
    RUN_TEST(test_plan_timer_wake_without_mqtt_uses_short_floor);
    RUN_TEST(test_plan_always_on_uses_period);
    RUN_TEST(test_shorten_to_grace_after_anchor);
    RUN_TEST(test_shorten_never_extends);
    RUN_TEST(test_shorten_keeps_delay_sleep_request);
    RUN_TEST(test_shorten_ignores_expired_request);
    RUN_TEST(test_shorten_across_millis_wraparound);
    UNITY_END();
    return 0;
}
