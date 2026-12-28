#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/OpenGate.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_admite_ate_cap_depois_enfileira()
{
    OpenGate g; g.setCap(2);
    TEST_ASSERT_EQUAL(OpenGate::Decision::ADMIT, g.request(1, 60));
    TEST_ASSERT_EQUAL(OpenGate::Decision::ADMIT, g.request(2, 60));
    TEST_ASSERT_EQUAL(OpenGate::Decision::HOLD, g.request(3, 90)); // cheio -> fila
    TEST_ASSERT_TRUE(g.isQueued(3));
    TEST_ASSERT_EQUAL_UINT32(2, g.openCount());
}

static void test_release_libera_fila_em_ordem()
{
    OpenGate g; g.setCap(1);
    g.request(1, 60);
    g.request(2, 70); // fila
    g.request(3, 80); // fila
    TEST_ASSERT_EQUAL_UINT8(0, g.nextAdmittable().zoneId); // sem capacidade ainda
    g.release(1);
    OpenGate::Pending p = g.nextAdmittable();
    TEST_ASSERT_EQUAL_UINT8(2, p.zoneId); // FIFO: 2 antes de 3
    TEST_ASSERT_EQUAL_UINT16(70, p.durationS); // carrega a duração enfileirada
    TEST_ASSERT_EQUAL(OpenGate::Decision::ADMIT, g.request(2, 70)); // glue readmite
    g.release(2);
    TEST_ASSERT_EQUAL_UINT8(3, g.nextAdmittable().zoneId);
}

static void test_cap_zero_sem_limite()
{
    OpenGate g; g.setCap(0);
    for (uint8_t i = 1; i <= 10; i++)
        TEST_ASSERT_EQUAL(OpenGate::Decision::ADMIT, g.request(i, 60));
    TEST_ASSERT_EQUAL_UINT32(10, g.openCount());
}

static void test_request_zona_ja_aberta_idempotente()
{
    OpenGate g; g.setCap(2);
    g.request(1, 60);
    TEST_ASSERT_EQUAL(OpenGate::Decision::ADMIT, g.request(1, 60)); // renovação, não conta 2x
    TEST_ASSERT_EQUAL_UINT32(1, g.openCount());
}

static void test_dropQueued_forgets_waiting_opens()
{
    OpenGate g;
    g.setCap(1);
    g.request(1, 60);
    g.request(2, 60);
    g.dropQueued();
    g.release(1);
    TEST_ASSERT_EQUAL_UINT8(0, g.nextAdmittable().zoneId);
    TEST_ASSERT_EQUAL(OpenGate::Decision::ADMIT, g.request(3, 60));
}

// CloseQueue: "close all" from the panel. The radio has a 16-packet queue and slow airtime, so closes leave one by
// one; local outputs do not wait; valves of a pump that is still on wait for it to stop and the line to drain.
static CloseQueue::Pump pumpOff(uint8_t)
{
    return CloseQueue::Pump::OFF;
}
static CloseQueue::Pump pumpWait(uint8_t)
{
    return CloseQueue::Pump::WAIT;
}
static CloseQueue::Pump pumpFailed(uint8_t)
{
    return CloseQueue::Pump::FAILED;
}

static void test_closes_by_radio_are_spaced_across_millis_wrap()
{
    CloseQueue q;
    const uint32_t t0 = 0xFFFFFF00u;
    for (uint8_t z = 1; z <= CloseQueue::MAX; z++)
        TEST_ASSERT_TRUE(q.push(z, true));
    TEST_ASSERT_FALSE(q.push(200, true));
    TEST_ASSERT_EQUAL_UINT8(1, q.next(t0, 0, pumpOff));
    TEST_ASSERT_EQUAL_UINT8(0, q.next(t0 + CloseQueue::SPACING_MS - 1, 0, pumpOff));
    TEST_ASSERT_EQUAL_UINT8(2, q.next(t0 + CloseQueue::SPACING_MS, 0, pumpOff));
    TEST_ASSERT_EQUAL_UINT(CloseQueue::MAX - 2, q.size());
}

static void test_closes_wait_for_unanswered_commands()
{
    CloseQueue q;
    q.push(1, true);
    TEST_ASSERT_EQUAL_UINT8(0, q.next(5000, CloseQueue::MAX_IN_FLIGHT, pumpOff));
    TEST_ASSERT_EQUAL_UINT8(1, q.next(5000, CloseQueue::MAX_IN_FLIGHT - 1, pumpOff));
}

static void test_local_closes_do_not_wait_for_the_radio()
{
    CloseQueue q;
    q.push(1, true);
    q.push(2, false);
    q.push(3, false);
    TEST_ASSERT_EQUAL_UINT8(2, q.next(5000, CloseQueue::MAX_IN_FLIGHT, pumpOff));
    TEST_ASSERT_EQUAL_UINT8(3, q.next(5000, CloseQueue::MAX_IN_FLIGHT, pumpOff));
    TEST_ASSERT_EQUAL_UINT8(0, q.next(5000, CloseQueue::MAX_IN_FLIGHT, pumpOff));
    TEST_ASSERT_TRUE(q.has(1));
}

static void test_valve_waits_for_pump_stop_and_drain()
{
    CloseQueue q;
    q.push(1, false, 9, 8);
    TEST_ASSERT_EQUAL_UINT8(0, q.next(100000, 0, pumpWait));
    TEST_ASSERT_EQUAL_UINT8(0, q.next(200000, 0, pumpOff)); // pump stopped just now
    TEST_ASSERT_EQUAL_UINT8(0, q.next(207999, 0, pumpOff));
    TEST_ASSERT_EQUAL_UINT8(1, q.next(208000, 0, pumpOff));
}

static void test_valve_stays_open_when_its_pump_did_not_stop()
{
    CloseQueue q;
    q.push(1, false, 9, 8);
    q.push(2, false);
    TEST_ASSERT_EQUAL_UINT8(2, q.next(1000, 0, pumpFailed));
    TEST_ASSERT_EQUAL_UINT(0, q.size());
}

static void test_reopened_zone_leaves_the_close_queue()
{
    CloseQueue q;
    q.push(1, true);
    q.push(1, true); // pressed twice
    q.push(2, true);
    TEST_ASSERT_EQUAL_UINT(2, q.size());
    q.cancel(1);
    q.cancel(50); // not queued
    TEST_ASSERT_EQUAL_UINT8(2, q.next(1000, 0, pumpOff));
    TEST_ASSERT_EQUAL_UINT(0, q.size());
}

static void test_cancel_frees_slot_and_drops_only_its_queued_open()
{
    OpenGate g;
    g.setCap(1);
    g.request(1, 60);
    g.request(2, 60);
    g.request(3, 70);
    g.request(4, 80);
    g.cancel(3); // waiting
    TEST_ASSERT_TRUE(g.isOpen(1));
    g.cancel(1); // open
    TEST_ASSERT_FALSE(g.isOpen(1));
    TEST_ASSERT_EQUAL_UINT8(2, g.nextAdmittable().zoneId);
    OpenGate::Pending p = g.nextAdmittable();
    TEST_ASSERT_EQUAL_UINT8(4, p.zoneId);
    TEST_ASSERT_EQUAL_UINT16(80, p.durationS);
    TEST_ASSERT_EQUAL_UINT8(0, g.nextAdmittable().zoneId);
}

// Bug E: only opens made by the scheduler were counted.
static void test_sync_counts_outputs_opened_by_any_origin()
{
    OpenGate g;
    g.setCap(2);
    const uint8_t live[] = {4, 9};
    g.sync(live, 2);
    TEST_ASSERT_EQUAL_UINT32(2, g.openCount());
    TEST_ASSERT_FALSE(g.admits(5));
    TEST_ASSERT_TRUE(g.admits(4)); // renewal of an open zone
    TEST_ASSERT_EQUAL(OpenGate::Decision::HOLD, g.request(5, 60));
    g.sync(live, 1); // 9 closed on its own timer, with no release()
    TEST_ASSERT_TRUE(g.admits(5));
    TEST_ASSERT_EQUAL_UINT8(5, g.nextAdmittable().zoneId); // sync() kept the queue
}

static void test_admits_neither_registers_nor_queues()
{
    OpenGate g;
    g.setCap(1);
    TEST_ASSERT_TRUE(g.admits(1));
    TEST_ASSERT_EQUAL_UINT32(0, g.openCount());
    g.request(1, 60);
    TEST_ASSERT_FALSE(g.admits(2));
    TEST_ASSERT_FALSE(g.isQueued(2)); // a refused manual open must not happen later
}

static void test_outputs_shared_by_two_zones_count_once()
{
    ZoneTable t;
    const uint8_t index[] = {0, 0, 1, 2}; // zones 1 and 2 drive the same valve
    for (uint8_t i = 0; i < 4; i++) {
        Zone z;
        z.id = (uint8_t)(i + 1);
        z.node = 0xA;
        z.index = index[i];
        TEST_ASSERT_TRUE(t.upsert(z));
    }
    uint8_t ids[ZoneTable::MAX];
    TEST_ASSERT_EQUAL_UINT(2, collectOpenOutputs(t, ids, [](const Zone &z) { return z.id != 4; }));
    TEST_ASSERT_EQUAL_UINT8(1, ids[0]);
    TEST_ASSERT_EQUAL_UINT8(3, ids[1]);
}

// RestartSequence (OpenGate.h): phase and time limits of a gateway reboot or factory reset. The reset erases the radio
// key, so whatever is open at a station has to be closed before it; an unreachable station must not block it for ever.
// Regression guarded: the key was erased at once and station valves stayed open until their own fail-safe timer.
using Goal = RestartSequence::Goal;
using Step = RestartSequence::Step;

static void test_restart_with_nothing_open_finishes_at_once()
{
    RestartSequence s;
    TEST_ASSERT_FALSE(s.active());
    TEST_ASSERT_EQUAL(Step::NONE, s.tick(1000, true, true)); // not requested
    TEST_ASSERT_TRUE(s.request(Goal::FACTORY_RESET, 1000));
    TEST_ASSERT_EQUAL(Step::FINISH, s.tick(1000, false, false));
    TEST_ASSERT_EQUAL(Step::NONE, s.tick(2000, false, false)); // wipes only once
    TEST_ASSERT_TRUE(s.active());                              // nothing may open until the reboot
}

static void test_restart_waits_for_confirmation_and_insists()
{
    RestartSequence s;
    s.request(Goal::FACTORY_RESET, 0);
    TEST_ASSERT_EQUAL(Step::WAIT, s.tick(1000, true, true));
    TEST_ASSERT_EQUAL(Step::CLOSE_AGAIN, s.tick(26000, true, false)); // retries ran out, still reported open
    TEST_ASSERT_EQUAL(Step::WAIT, s.tick(RestartSequence::UNSURE_MS + 1000, true, true));
    TEST_ASSERT_EQUAL(Step::FINISH, s.tick(40000, false, false));
}

static void test_restart_waits_less_for_outputs_not_reported_open()
{
    RestartSequence s;
    s.request(Goal::FACTORY_RESET, 0);
    TEST_ASSERT_EQUAL(Step::WAIT, s.tick(RestartSequence::UNSURE_MS - 1, false, true));
    TEST_ASSERT_EQUAL(Step::FINISH, s.tick(RestartSequence::UNSURE_MS, false, true));
}

static void test_restart_hurries_once_then_gives_up_at_the_limit_across_millis_wrap()
{
    RestartSequence s;
    const uint32_t t0 = 0xFFFFFF00u;
    s.request(Goal::FACTORY_RESET, t0);
    TEST_ASSERT_EQUAL(Step::WAIT, s.tick(t0 + RestartSequence::HURRY_MS - 1, true, true));
    TEST_ASSERT_FALSE(s.hurried());
    TEST_ASSERT_EQUAL(Step::HURRY, s.tick(t0 + RestartSequence::HURRY_MS, true, true));
    TEST_ASSERT_TRUE(s.hurried());
    TEST_ASSERT_EQUAL(Step::WAIT, s.tick(t0 + RestartSequence::HURRY_MS + 1, true, true));
    TEST_ASSERT_EQUAL(Step::WAIT, s.tick(t0 + RestartSequence::LIMIT_MS - 1, true, true));
    TEST_ASSERT_EQUAL(Step::FINISH, s.tick(t0 + RestartSequence::LIMIT_MS, true, true));
}

static void test_restart_repeated_request_does_not_extend_the_limit()
{
    RestartSequence s;
    TEST_ASSERT_TRUE(s.request(Goal::FACTORY_RESET, 0));
    TEST_ASSERT_FALSE(s.request(Goal::FACTORY_RESET, RestartSequence::LIMIT_MS - 1));
    TEST_ASSERT_FALSE(s.request(Goal::REBOOT, RestartSequence::LIMIT_MS - 1));
    TEST_ASSERT_EQUAL(Goal::FACTORY_RESET, s.goal()); // a reboot does not undo the reset
    TEST_ASSERT_EQUAL(Step::FINISH, s.tick(RestartSequence::LIMIT_MS, true, true));
    TEST_ASSERT_FALSE(s.request(Goal::FACTORY_RESET, RestartSequence::LIMIT_MS + 1));
    TEST_ASSERT_EQUAL(Step::NONE, s.tick(RestartSequence::LIMIT_MS + 1, true, true));
}

static void test_factory_reset_replaces_a_reboot_even_after_it_finished()
{
    RestartSequence s;
    s.request(Goal::REBOOT, 0);
    TEST_ASSERT_EQUAL(Step::FINISH, s.tick(0, false, false)); // reboot due in 2 s
    TEST_ASSERT_FALSE(s.request(Goal::FACTORY_RESET, 1000));  // everything was already told to close
    TEST_ASSERT_EQUAL(Goal::FACTORY_RESET, s.goal());
    TEST_ASSERT_EQUAL(Step::FINISH, s.tick(1000, false, false));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_admite_ate_cap_depois_enfileira);
    RUN_TEST(test_release_libera_fila_em_ordem);
    RUN_TEST(test_cap_zero_sem_limite);
    RUN_TEST(test_request_zona_ja_aberta_idempotente);
    RUN_TEST(test_dropQueued_forgets_waiting_opens);
    RUN_TEST(test_closes_by_radio_are_spaced_across_millis_wrap);
    RUN_TEST(test_closes_wait_for_unanswered_commands);
    RUN_TEST(test_local_closes_do_not_wait_for_the_radio);
    RUN_TEST(test_valve_waits_for_pump_stop_and_drain);
    RUN_TEST(test_valve_stays_open_when_its_pump_did_not_stop);
    RUN_TEST(test_reopened_zone_leaves_the_close_queue);
    RUN_TEST(test_cancel_frees_slot_and_drops_only_its_queued_open);
    RUN_TEST(test_sync_counts_outputs_opened_by_any_origin);
    RUN_TEST(test_admits_neither_registers_nor_queues);
    RUN_TEST(test_outputs_shared_by_two_zones_count_once);
    RUN_TEST(test_restart_with_nothing_open_finishes_at_once);
    RUN_TEST(test_restart_waits_for_confirmation_and_insists);
    RUN_TEST(test_restart_waits_less_for_outputs_not_reported_open);
    RUN_TEST(test_restart_hurries_once_then_gives_up_at_the_limit_across_millis_wrap);
    RUN_TEST(test_restart_repeated_request_does_not_extend_the_limit);
    RUN_TEST(test_factory_reset_replaces_a_reboot_even_after_it_finished);
    exit(UNITY_END());
}
void loop() {}
