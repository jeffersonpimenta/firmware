// Status LED feedback for a button wired to the gateway. The gateway used to show "command OK" as soon as the
// packet was queued, so a dead radio link looked like a success. ZoneFeedback only resolves on the ACK (or
// failure) of the zone the button acts on; other traffic must not light it.
#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/ZoneFeedback.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_resolves_once_for_the_armed_zone()
{
    ZoneFeedback f;
    f.arm(7, 1000);
    TEST_ASSERT_TRUE(f.resolve(7, 3000));
    TEST_ASSERT_FALSE(f.resolve(7, 3001));
}

static void test_other_zone_does_not_resolve()
{
    ZoneFeedback f;
    TEST_ASSERT_FALSE(f.resolve(7, 0)); // never armed
    f.arm(7, 1000);
    TEST_ASSERT_FALSE(f.resolve(8, 2000));
    TEST_ASSERT_TRUE(f.resolve(7, 2000));
}

static void test_late_answer_is_ignored()
{
    ZoneFeedback f;
    f.arm(7, 0xFFFFFF00u); // crosses the millis() wrap
    TEST_ASSERT_FALSE(f.resolve(7, 0xFFFFFF00u + ZoneFeedback::WINDOW_MS));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_resolves_once_for_the_armed_zone);
    RUN_TEST(test_other_zone_does_not_resolve);
    RUN_TEST(test_late_answer_is_ignored);
    exit(UNITY_END());
}
void loop() {}
