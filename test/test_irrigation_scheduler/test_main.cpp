#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/ProgramScheduler.h"
#include <unity.h>

using T = SchedAction::Type;

void setUp(void) {}
void tearDown(void) {}

// Segunda-feira 1970-01-05 00:00 UTC = epoch 345600. bit segunda = 1<<1.
static constexpr uint32_t MONDAY = 345600;

static Program mkProg(uint8_t id, uint16_t startMin, uint8_t nSteps)
{
    Program p;
    p.id = id;
    p.daysMask = 1 << 1; // segunda
    p.startMinute = startMin;
    p.stepCount = nSteps;
    for (uint8_t i = 0; i < nSteps; i++) {
        p.steps[i].zoneId = 10 + i;
        p.steps[i].durationMin = 2;
    }
    return p;
}

static SchedAction drain(ProgramScheduler &s, uint32_t t, SchedAction *extra = nullptr)
{
    SchedAction a = s.tick(t);
    if (extra)
        *extra = s.tick(t);
    else
        s.tick(t);
    return a;
}

static void test_firesOnDayAndMinute_runsSequence()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 2)); // segunda 08:00, 2 zonas de 2 min

    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 479 * 60).type); // 07:59
    SchedAction a = s.tick(MONDAY + 480 * 60);             // 08:00
    TEST_ASSERT_EQUAL(T::OPEN, a.type);
    TEST_ASSERT_EQUAL_UINT8(10, a.zoneId);
    TEST_ASSERT_EQUAL_UINT16(120, a.durationS);
    TEST_ASSERT_TRUE(s.running());

    // 2 min depois: fecha z10, abre z11 (dois ticks)
    SchedAction c = s.tick(MONDAY + 482 * 60);
    TEST_ASSERT_EQUAL(T::CLOSE, c.type);
    TEST_ASSERT_EQUAL_UINT8(10, c.zoneId);
    SchedAction o = s.tick(MONDAY + 482 * 60);
    TEST_ASSERT_EQUAL(T::OPEN, o.type);
    TEST_ASSERT_EQUAL_UINT8(11, o.zoneId);

    // +2 min: fecha z11 e termina
    SchedAction f = s.tick(MONDAY + 484 * 60);
    TEST_ASSERT_EQUAL(T::CLOSE, f.type);
    TEST_ASSERT_EQUAL_UINT8(11, f.zoneId);
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 484 * 60).type);
    TEST_ASSERT_FALSE(s.running());
}

static void test_firesOncePerMinute_notOnWrongDay()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 1));
    TEST_ASSERT_EQUAL(T::OPEN, s.tick(MONDAY + 480 * 60).type);
    s.abort();
    // mesmo minuto de novo: não redispara
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 480 * 60 + 30).type);
    // terça, mesmo horário: fora da máscara
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 86400 + 480 * 60).type);
}

// A program due while another runs used to be dropped without notice: the crop was simply not watered.
static void test_overlapping_program_waits_its_turn()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 1));
    Program p2 = mkProg(2, 481, 1);
    p2.steps[0].zoneId = 99;
    s.upsert(p2);
    TEST_ASSERT_EQUAL(T::OPEN, s.tick(MONDAY + 480 * 60).type);
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 481 * 60).type);
    TEST_ASSERT_EQUAL(T::CLOSE, s.tick(MONDAY + 482 * 60).type);
    SchedAction o = s.tick(MONDAY + 482 * 60);
    TEST_ASSERT_EQUAL(T::OPEN, o.type);
    TEST_ASSERT_EQUAL_UINT8(99, o.zoneId);
}

static void test_programs_with_same_start_both_run()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 1));
    s.upsert(mkProg(2, 480, 1));
    s.tick(MONDAY + 480 * 60);
    TEST_ASSERT_EQUAL_UINT8(1, s.runningProgramId());
    s.tick(MONDAY + 482 * 60);
    s.tick(MONDAY + 482 * 60);
    TEST_ASSERT_EQUAL_UINT8(2, s.runningProgramId());
}

static void test_start_minute_missed_by_a_stalled_loop_still_runs()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 1));
    s.tick(MONDAY + 479 * 60);
    TEST_ASSERT_EQUAL(T::OPEN, s.tick(MONDAY + 482 * 60).type);
}

static void test_reboot_across_start_minute_still_runs()
{
    ProgramScheduler s; // fresh object = after reboot
    s.upsert(mkProg(1, 480, 1));
    TEST_ASSERT_EQUAL(T::OPEN, s.tick(MONDAY + 481 * 60).type);
}

// Setting the clock is not the passage of time.
static void test_clock_jump_does_not_replay_programs()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 1));
    s.tick(MONDAY + 300 * 60);
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 490 * 60).type);
}

static void test_small_backward_clock_correction_does_not_refire()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 1));
    TEST_ASSERT_EQUAL(T::OPEN, s.tick(MONDAY + 480 * 60 + 5).type);
    s.abort();
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 479 * 60 + 58).type);
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 480 * 60 + 1).type);
}

static void test_program_that_waited_too_long_is_reported_as_skipped()
{
    ProgramScheduler s;
    Program longP = mkProg(1, 480, 1);
    longP.steps[0].durationMin = ProgramScheduler::MAX_WAIT_MIN + 10;
    s.upsert(longP);
    s.upsert(mkProg(2, 481, 1));
    s.tick(MONDAY + 480 * 60);
    s.tick(MONDAY + 481 * 60);
    uint32_t end = MONDAY + (480 + ProgramScheduler::MAX_WAIT_MIN + 10) * 60;
    TEST_ASSERT_EQUAL_UINT8(0, s.takeSkipped());
    TEST_ASSERT_EQUAL(T::CLOSE, s.tick(end).type);
    TEST_ASSERT_EQUAL(T::NONE, s.tick(end).type);
    TEST_ASSERT_EQUAL_UINT8(2, s.takeSkipped());
    TEST_ASSERT_EQUAL_UINT8(0, s.takeSkipped());
}

static void test_removed_program_leaves_the_queue()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 1));
    s.upsert(mkProg(2, 481, 1));
    s.tick(MONDAY + 480 * 60);
    s.tick(MONDAY + 481 * 60);
    s.removeById(2);
    s.tick(MONDAY + 482 * 60);
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 482 * 60).type);
}

static void test_disabledAndZeroTimeIgnored()
{
    ProgramScheduler s;
    Program p = mkProg(1, 480, 1);
    p.enabled = false;
    s.upsert(p);
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 480 * 60).type);
    TEST_ASSERT_EQUAL(T::NONE, s.tick(0).type); // sem RTC válido: nada dispara
}

static void test_abortStopsRun()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 2));
    s.tick(MONDAY + 480 * 60);
    TEST_ASSERT_EQUAL_UINT8(10, s.currentZone());
    s.abort();
    TEST_ASSERT_FALSE(s.running());
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 482 * 60).type);
}

static void test_serializeRoundTrip()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 2));
    s.upsert(mkProg(3, 1200, 1));
    uint8_t buf[512];
    size_t n = s.serialize(buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    ProgramScheduler c;
    TEST_ASSERT_TRUE(c.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT(2, c.count());
    TEST_ASSERT_EQUAL(T::OPEN, c.tick(MONDAY + 480 * 60).type);
}

// The file on flash is written with SERIALIZED_MAX: a full table must fit, and files of the 8-program firmware still load.
static void test_full_table_fits_its_file()
{
    ProgramScheduler s;
    for (uint8_t i = 1; i <= ProgramScheduler::MAX_PROGRAMS; i++)
        TEST_ASSERT_TRUE(s.upsert(mkProg(i, 480, 2)));
    TEST_ASSERT_FALSE(s.upsert(mkProg(ProgramScheduler::MAX_PROGRAMS + 1, 480, 2)));
    uint8_t buf[ProgramScheduler::SERIALIZED_MAX];
    const size_t n = s.serialize(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT(sizeof(buf), n);
    ProgramScheduler c;
    TEST_ASSERT_TRUE(c.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT(ProgramScheduler::MAX_PROGRAMS, c.count());

    const size_t eight = 6 + 8 * 30;
    buf[5] = 8;
    TEST_ASSERT_TRUE(c.deserialize(buf, eight));
    TEST_ASSERT_EQUAL_UINT(8, c.count());
}

static void test_remaining_time_of_the_current_step()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 2)); // two steps of 2 min
    const uint32_t t0 = MONDAY + 480 * 60;
    TEST_ASSERT_EQUAL_UINT32(0, s.remainingS(t0)); // idle
    s.tick(t0);
    TEST_ASSERT_EQUAL_UINT32(120, s.remainingS(t0));
    TEST_ASSERT_EQUAL_UINT32(1, s.remainingS(t0 + 119));
    TEST_ASSERT_EQUAL_UINT32(0, s.remainingS(t0 + 500));    // loop stalled past the end
    TEST_ASSERT_EQUAL_UINT32(0, s.remainingS(0));           // clock lost
    TEST_ASSERT_EQUAL_UINT32(120, s.remainingS(t0 - 3600)); // clock set back: never more than the step
    drain(s, t0 + 120);                                     // close step 1, open step 2
    TEST_ASSERT_EQUAL_UINT32(120, s.remainingS(t0 + 120));
    s.abort();
    TEST_ASSERT_EQUAL_UINT32(0, s.remainingS(t0 + 121));
}

// "Close all" must not be followed by the next program in line opening a zone.
static void test_dropped_queue_does_not_start_another_program()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 1));
    s.upsert(mkProg(2, 480, 1));
    const uint32_t t0 = MONDAY + 480 * 60;
    TEST_ASSERT_EQUAL(T::OPEN, s.tick(t0).type);
    s.abort();
    s.dropQueued();
    TEST_ASSERT_EQUAL(T::NONE, s.tick(t0 + 1).type);
    TEST_ASSERT_FALSE(s.running());
    TEST_ASSERT_EQUAL_UINT8(2, s.takeSkipped()); // reported, not silently lost
    TEST_ASSERT_EQUAL_UINT8(0, s.takeSkipped());
    TEST_ASSERT_EQUAL(T::OPEN, s.tick(t0 + 7 * 86400).type); // next week runs as usual
}

// Editing, disabling or deleting a running program aborts it without a CLOSE action, so the caller must know which
// zone to close. Between two steps the current zone is already closed.
static void test_openZoneOf_running_program()
{
    ProgramScheduler s;
    s.upsert(mkProg(1, 480, 2));
    s.upsert(mkProg(2, 700, 1));
    TEST_ASSERT_EQUAL_UINT8(0, s.openZoneOf(1));
    TEST_ASSERT_EQUAL_UINT8(0, s.openZoneOf(0));
    TEST_ASSERT_EQUAL(T::OPEN, s.tick(MONDAY + 480 * 60).type);
    TEST_ASSERT_EQUAL_UINT8(10, s.openZoneOf(1));
    TEST_ASSERT_EQUAL_UINT8(0, s.openZoneOf(2)); // idle program: nothing to close
    TEST_ASSERT_EQUAL(T::CLOSE, s.tick(MONDAY + 482 * 60).type);
    TEST_ASSERT_EQUAL_UINT8(0, s.openZoneOf(1)); // closed, next step not open yet
    TEST_ASSERT_EQUAL(T::OPEN, s.tick(MONDAY + 482 * 60).type);
    TEST_ASSERT_EQUAL_UINT8(11, s.openZoneOf(1));

    Program off = mkProg(1, 480, 2);
    off.enabled = false;
    TEST_ASSERT_TRUE(s.upsert(off));
    TEST_ASSERT_FALSE(s.running());
    TEST_ASSERT_EQUAL_UINT8(0, s.openZoneOf(1));
    TEST_ASSERT_EQUAL(T::NONE, s.tick(MONDAY + 484 * 60).type); // no CLOSE will come from the scheduler
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_firesOnDayAndMinute_runsSequence);
    RUN_TEST(test_firesOncePerMinute_notOnWrongDay);
    RUN_TEST(test_overlapping_program_waits_its_turn);
    RUN_TEST(test_programs_with_same_start_both_run);
    RUN_TEST(test_start_minute_missed_by_a_stalled_loop_still_runs);
    RUN_TEST(test_reboot_across_start_minute_still_runs);
    RUN_TEST(test_clock_jump_does_not_replay_programs);
    RUN_TEST(test_small_backward_clock_correction_does_not_refire);
    RUN_TEST(test_program_that_waited_too_long_is_reported_as_skipped);
    RUN_TEST(test_removed_program_leaves_the_queue);
    RUN_TEST(test_disabledAndZeroTimeIgnored);
    RUN_TEST(test_abortStopsRun);
    RUN_TEST(test_serializeRoundTrip);
    RUN_TEST(test_full_table_fits_its_file);
    RUN_TEST(test_remaining_time_of_the_current_step);
    RUN_TEST(test_dropped_queue_does_not_start_another_program);
    RUN_TEST(test_openZoneOf_running_program);
    exit(UNITY_END());
}

void loop() {}
