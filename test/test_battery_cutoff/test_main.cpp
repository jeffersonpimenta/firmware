// A latching valve stays open when the supply dies. The station therefore closes everything while it still has
// energy for the pulse, but a short sag (valve pulse, radio TX) or a missing reading must not trigger it.
#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/BatteryCutoff.h"
#include <unity.h>

static const uint16_t CRIT = 1180;

void setUp(void) {}
void tearDown(void) {}

static void test_sustained_critical_voltage_trips()
{
    BatteryCutoff b;
    TEST_ASSERT_FALSE(b.update(1170, CRIT, 1000));
    TEST_ASSERT_FALSE(b.update(1170, CRIT, 1000 + BatteryCutoff::HOLD_MS - 1));
    TEST_ASSERT_TRUE(b.update(1170, CRIT, 1000 + BatteryCutoff::HOLD_MS));
}

static void test_short_sag_does_not_trip()
{
    BatteryCutoff b;
    for (uint32_t t = 0; t < 10 * BatteryCutoff::HOLD_MS; t += 1000)
        TEST_ASSERT_FALSE(b.update((t / 1000) % 30 < 5 ? 1100 : 1250, CRIT, t));
}

static void test_missing_reading_never_trips_and_restarts_the_count()
{
    BatteryCutoff b;
    TEST_ASSERT_FALSE(b.update(0, CRIT, 0));
    TEST_ASSERT_FALSE(b.update(0, CRIT, 10 * BatteryCutoff::HOLD_MS));
    b.update(1170, CRIT, 0);
    b.update(0, CRIT, 1000);
    TEST_ASSERT_FALSE(b.update(1170, CRIT, BatteryCutoff::HOLD_MS));
}

static void test_releases_only_above_hysteresis()
{
    BatteryCutoff b;
    b.update(1170, CRIT, 0);
    TEST_ASSERT_TRUE(b.update(1170, CRIT, BatteryCutoff::HOLD_MS));
    TEST_ASSERT_TRUE(b.update(CRIT + BatteryCutoff::HYST_CV - 1, CRIT, BatteryCutoff::HOLD_MS + 1000));
    TEST_ASSERT_TRUE(b.update(0, CRIT, BatteryCutoff::HOLD_MS + 2000)); // lost reading is not a recovery
    TEST_ASSERT_FALSE(b.update(CRIT + BatteryCutoff::HYST_CV, CRIT, BatteryCutoff::HOLD_MS + 3000));
}

static void test_survives_millis_rollover()
{
    BatteryCutoff b;
    uint32_t t = 0xFFFFFF00u;
    TEST_ASSERT_FALSE(b.update(1170, CRIT, t));
    TEST_ASSERT_FALSE(b.update(1170, CRIT, t + 1000));
    TEST_ASSERT_TRUE(b.update(1170, CRIT, t + BatteryCutoff::HOLD_MS));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_sustained_critical_voltage_trips);
    RUN_TEST(test_short_sag_does_not_trip);
    RUN_TEST(test_missing_reading_never_trips_and_restarts_the_count);
    RUN_TEST(test_releases_only_above_hysteresis);
    RUN_TEST(test_survives_millis_rollover);
    exit(UNITY_END());
}
void loop() {}
