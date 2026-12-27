// Status LED feedback for a button wired to the gateway. The gateway used to show "command OK" as soon as the
// packet was queued, so a dead radio link looked like a success. ZoneFeedback only resolves on the ACK (or
// failure) of the zone the button acts on; other traffic must not light it.
#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/StationTelemetryCache.h"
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

// ZoneTimers: how long a remote zone stays open, from the open command the station acknowledged.

static void test_timer_counts_down_across_millis_wrap()
{
    ZoneTimers t;
    const uint32_t t0 = 0xFFFFF000u;
    t.start(5, t0, 600);
    ZoneLive l = t.live(5, true, t0 + 10000);
    TEST_ASSERT_TRUE(l.open);
    TEST_ASSERT_EQUAL_UINT32(590, l.remainS);
    TEST_ASSERT_FALSE(t.live(5, false, t0 + 10000).open); // the station says closed
}

static void test_open_without_known_deadline()
{
    ZoneTimers t;
    ZoneLive l = t.live(5, true, 1000);
    TEST_ASSERT_TRUE(l.open);
    TEST_ASSERT_EQUAL_UINT32(0, l.remainS);
}

static void test_renewal_replaces_the_deadline()
{
    ZoneTimers t;
    t.start(5, 0, 60);
    t.start(5, 50000, 60);
    TEST_ASSERT_EQUAL_UINT32(50, t.live(5, true, 60000).remainS);
}

// Stations close on their own timer without telling; the last report would keep the zone open for a whole heartbeat.
static void test_zone_reads_closed_after_its_deadline()
{
    ZoneTimers t;
    t.start(5, 0, 60);
    TEST_ASSERT_TRUE(t.live(5, true, 59999).open);
    TEST_ASSERT_FALSE(t.live(5, true, 60000).open);
    t.observe(5, true, 61000); // report sent just before the station closed
    TEST_ASSERT_FALSE(t.live(5, true, 61000).open);
    t.observe(5, true, 60000 + ZoneTimers::GRACE_MS); // reopened by some other means
    TEST_ASSERT_TRUE(t.live(5, true, 80000).open);
    TEST_ASSERT_EQUAL_UINT32(0, t.live(5, true, 80000).remainS);
}

// 24.9 days after the deadline, signed math alone would read it as being in the future again.
static void test_expired_deadline_does_not_come_back()
{
    ZoneTimers t;
    t.start(5, 0, 60);
    t.tick(61000);
    TEST_ASSERT_FALSE(t.live(5, true, 60000 + 0x80000010u).open);
}

static void test_reported_closed_forgets_the_deadline()
{
    ZoneTimers t;
    t.start(5, 0, 600);
    t.observe(5, false, 1000);
    TEST_ASSERT_EQUAL_UINT32(0, t.live(5, true, 2000).remainS);
}

static void test_timer_slots_are_reused()
{
    ZoneTimers t;
    for (uint8_t z = 1; z <= ZoneTable::MAX; z++)
        t.start(z, 0, 600);
    t.start(100, 0, 600); // no room: unknown, not wrong
    TEST_ASSERT_EQUAL_UINT32(0, t.live(100, true, 0).remainS);
    t.clear(3);
    t.start(100, 0, 600);
    TEST_ASSERT_EQUAL_UINT32(600, t.live(100, true, 0).remainS);
    TEST_ASSERT_EQUAL_UINT32(600, t.live(24, true, 0).remainS);
}

// An ACK jumps ahead of a heartbeat already queued at the station: the heartbeat arrives last but is older.
static void test_overtaken_heartbeat_does_not_revert_output_state()
{
    StationTelemetry ack, hb;
    applyOutputStates(ack, nullptr, 0b1, 0b10, 101, 5000);
    applyOutputStates(hb, &ack, 0, 0, 100, 6000);
    TEST_ASSERT_EQUAL_UINT8(0b1, hb.valveStates);
    TEST_ASSERT_EQUAL_UINT8(0b10, hb.gpoStates);
    TEST_ASSERT_EQUAL_UINT32(101, hb.stateSeq);

    StationTelemetry next;
    applyOutputStates(next, &hb, 0, 0, 102, 7000);
    TEST_ASSERT_EQUAL_UINT8(0, next.valveStates);
}

static void test_restarted_station_counter_is_believed()
{
    StationTelemetry old, fresh, late;
    applyOutputStates(old, nullptr, 0b1, 0, 5000, 1000);
    applyOutputStates(fresh, &old, 0, 0, 3, 2000); // factory reset
    TEST_ASSERT_EQUAL_UINT8(0, fresh.valveStates);
    applyOutputStates(late, &old, 0, 0, 4999, 1000 + 60000);
    TEST_ASSERT_EQUAL_UINT8(0, late.valveStates);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_resolves_once_for_the_armed_zone);
    RUN_TEST(test_other_zone_does_not_resolve);
    RUN_TEST(test_late_answer_is_ignored);
    RUN_TEST(test_timer_counts_down_across_millis_wrap);
    RUN_TEST(test_open_without_known_deadline);
    RUN_TEST(test_renewal_replaces_the_deadline);
    RUN_TEST(test_zone_reads_closed_after_its_deadline);
    RUN_TEST(test_expired_deadline_does_not_come_back);
    RUN_TEST(test_reported_closed_forgets_the_deadline);
    RUN_TEST(test_timer_slots_are_reused);
    RUN_TEST(test_overtaken_heartbeat_does_not_revert_output_state);
    RUN_TEST(test_restarted_station_counter_is_believed);
    exit(UNITY_END());
}
void loop() {}
