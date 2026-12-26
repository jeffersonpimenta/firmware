// Latching valve pulses used to run as delay(pulseMs) on the main loop: closing 8 valves froze radio, web
// and buttons for up to 8 s. ValvePulseQueue hands the timing to a hardware timer. The cases pin what a
// latching solenoid needs: one coil at a time, every pulse ends, and the last command for a valve wins.
#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/ValvePulseQueue.h"
#include <unity.h>

struct MockCoils : IValveCoils {
    int active = 0, maxActive = 0;
    int opens[8] = {}, closes[8] = {};
    int lastValve = -1;
    bool lastOpen = false;
    void drive(uint8_t valve, bool open, bool on) override
    {
        active += on ? 1 : -1;
        if (active > maxActive)
            maxActive = active;
        if (on) {
            (open ? opens : closes)[valve]++;
            lastValve = valve;
            lastOpen = open;
        }
    }
};

static int drain(ValvePulseQueue &q)
{
    int steps = 0;
    while (q.step() != 0 && steps < 100)
        steps++;
    return steps;
}

void setUp(void) {}
void tearDown(void) {}

static void test_pulse_starts_at_once_and_ends_on_timer()
{
    MockCoils c;
    ValvePulseQueue q(c);
    q.setPulseMs(60);
    TEST_ASSERT_TRUE(q.request(2, true)); // idle: caller must start the timer
    TEST_ASSERT_EQUAL_UINT32(60, q.step());
    TEST_ASSERT_EQUAL_INT(1, c.active);
    TEST_ASSERT_EQUAL_UINT32(ValvePulseQueue::GAP_MS, q.step());
    TEST_ASSERT_EQUAL_INT(0, c.active);
    TEST_ASSERT_EQUAL_UINT32(0, q.step());
    TEST_ASSERT_FALSE(q.busy());
    TEST_ASSERT_EQUAL_INT(1, c.opens[2]);
}

static void test_only_one_coil_energised_at_a_time()
{
    MockCoils c;
    ValvePulseQueue q(c);
    for (uint8_t i = 0; i < 8; i++)
        q.request(i, false);
    drain(q);
    TEST_ASSERT_EQUAL_INT(1, c.maxActive);
    for (uint8_t i = 0; i < 8; i++)
        TEST_ASSERT_EQUAL_INT(1, c.closes[i]);
}

static void test_request_while_busy_does_not_restart_timer()
{
    MockCoils c;
    ValvePulseQueue q(c);
    TEST_ASSERT_TRUE(q.request(0, true));
    q.step();
    TEST_ASSERT_FALSE(q.request(1, true));
    drain(q);
    TEST_ASSERT_EQUAL_INT(1, c.opens[1]);
}

static void test_last_command_for_a_valve_wins()
{
    MockCoils c;
    ValvePulseQueue q(c);
    q.request(0, true);
    q.step(); // valve 0 pulsing
    q.request(1, true);
    q.request(1, false); // operator changed their mind before the open pulse started
    drain(q);
    TEST_ASSERT_EQUAL_INT(0, c.opens[1]);
    TEST_ASSERT_EQUAL_INT(1, c.closes[1]);
}

static void test_close_during_own_open_pulse_runs_after_it()
{
    MockCoils c;
    ValvePulseQueue q(c);
    q.request(0, true);
    q.step();
    q.request(0, false);
    drain(q);
    TEST_ASSERT_EQUAL_INT(1, c.opens[0]);
    TEST_ASSERT_EQUAL_INT(1, c.closes[0]);
    TEST_ASSERT_FALSE(c.lastOpen);
}

static void test_closes_run_before_queued_opens()
{
    MockCoils c;
    ValvePulseQueue q(c);
    q.request(0, true);
    q.step();
    q.request(1, true);
    q.request(5, false);
    q.step(); // ends valve 0
    q.step(); // starts next
    TEST_ASSERT_EQUAL_INT(5, c.lastValve);
}

static void test_out_of_range_valve_ignored()
{
    MockCoils c;
    ValvePulseQueue q(c);
    TEST_ASSERT_FALSE(q.request(8, true));
    TEST_ASSERT_FALSE(q.busy());
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_pulse_starts_at_once_and_ends_on_timer);
    RUN_TEST(test_only_one_coil_energised_at_a_time);
    RUN_TEST(test_request_while_busy_does_not_restart_timer);
    RUN_TEST(test_last_command_for_a_valve_wins);
    RUN_TEST(test_close_during_own_open_pulse_runs_after_it);
    RUN_TEST(test_closes_run_before_queued_opens);
    RUN_TEST(test_out_of_range_valve_ignored);
    exit(UNITY_END());
}
void loop() {}
