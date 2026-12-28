#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/LevelControlEngine.h"
#include "modules/irrigation/LevelControlTable.h"
#include <cstring>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

using Act = LevelIntent::Act;

static LevelRule rule1()
{
    LevelRule r{};
    r.id = 1;
    r.sensorNode = 0xaa;
    r.sensorIdx = 0;
    r.ligaQuandoAtivo = true; // ATIVO = nível baixo = liga
    r.targetZoneId = 5;
    r.minOnS = 30;
    r.minOffS = 30;
    r.staleTimeoutS = 90;
    return r;
}

// Helper: 1 regra, 1 input, devolve o único intent (ou NONE).
static LevelIntent step(LevelControlEngine &e, LevelControlTable &t, LevelInput in, uint32_t nowMs)
{
    LevelIntent out[LevelControlTable::MAX];
    size_t n = e.evaluate(t, &in, 1, nowMs, out, LevelControlTable::MAX);
    if (n == 0) {
        LevelIntent none{};
        return none;
    }
    return out[0];
}

static LevelInput freshInput(bool active) { return LevelInput{true, active, true}; }

static void test_starts_when_low_after_minOff()
{
    LevelControlEngine e;
    LevelControlTable t;
    t.upsert(rule1());
    // t=0: nível baixo (ativo), minOff=30s não cumprido desde lastOff(0)? lastOff=0, now=1000ms<30000 → não liga
    TEST_ASSERT_EQUAL(Act::NONE, step(e, t, freshInput(true), 1000).act);
    // t=31s: minOff cumprido → START
    LevelIntent i = step(e, t, freshInput(true), 31000);
    TEST_ASSERT_EQUAL(Act::START, i.act);
    TEST_ASSERT_EQUAL_UINT8(5, i.zoneId);
    TEST_ASSERT_EQUAL_UINT16(LevelControlEngine::OPEN_CEILING_S, i.durS);
}

static void test_stops_when_full_after_minOn()
{
    LevelControlEngine e;
    LevelControlTable t;
    t.upsert(rule1());
    step(e, t, freshInput(true), 31000);              // START @31s
    // nível encheu (inativo) @40s: minOn=30s desde lastOn(31s) não cumprido → segura (RENEW não, <60s)
    TEST_ASSERT_EQUAL(Act::NONE, step(e, t, freshInput(false), 40000).act);
    // @62s: minOn cumprido → STOP
    TEST_ASSERT_EQUAL(Act::STOP, step(e, t, freshInput(false), 62000).act);
}

static void test_renew_while_on()
{
    LevelControlEngine e;
    LevelControlTable t;
    t.upsert(rule1());
    step(e, t, freshInput(true), 31000);              // START @31s, lastRenew=31s
    // @95s (>=31s+60s), ainda quer encher → RENEW
    LevelIntent i = step(e, t, freshInput(true), 95000);
    TEST_ASSERT_EQUAL(Act::RENEW, i.act);
    TEST_ASSERT_EQUAL_UINT16(LevelControlEngine::OPEN_CEILING_S, i.durS);
}

static void test_stale_stops_and_alerts_once()
{
    LevelControlEngine e;
    LevelControlTable t;
    t.upsert(rule1());
    step(e, t, freshInput(true), 31000);              // START @31s (ligada)
    // boia sumiu: fresh=false → STALE_STOP (fecha + alerta)
    LevelInput stale{true, true, false};
    TEST_ASSERT_EQUAL(Act::STALE_STOP, step(e, t, stale, 40000).act);
    // ainda stale, já alertado e já desligado → NONE
    TEST_ASSERT_EQUAL(Act::NONE, step(e, t, stale, 45000).act);
    // volta fresco e baixo, minOff cumprido desde a parada(40s) → START de novo
    TEST_ASSERT_EQUAL(Act::START, step(e, t, freshInput(true), 80000).act);
}

static void test_absent_snapshot_treated_as_stale()
{
    LevelControlEngine e;
    LevelControlTable t;
    t.upsert(rule1());
    step(e, t, freshInput(true), 31000);              // START
    LevelInput absent{false, false, false};
    TEST_ASSERT_EQUAL(Act::STALE_STOP, step(e, t, absent, 35000).act);
}

static void test_polarity_inverted()
{
    LevelControlEngine e;
    LevelControlTable t;
    LevelRule r = rule1();
    r.ligaQuandoAtivo = false; // liga quando INATIVO
    t.upsert(r);
    // ativo agora significa "não ligar"
    TEST_ASSERT_EQUAL(Act::NONE, step(e, t, freshInput(true), 31000).act);
    // inativo → quer ligar; minOff ok → START
    TEST_ASSERT_EQUAL(Act::START, step(e, t, freshInput(false), 62000).act);
}

// After "close all" the float must not reopen the zone at once, even with no rest time configured.
static void test_holdOff_rests_before_filling_again()
{
    LevelControlEngine e;
    LevelControlTable t;
    LevelRule r = rule1();
    r.minOffS = 0;
    t.upsert(r);
    TEST_ASSERT_EQUAL(Act::START, step(e, t, freshInput(true), 1000).act);
    const uint32_t stop = 40000, rest = LevelControlEngine::HOLD_MIN_S * 1000u;
    e.holdOff(stop);
    TEST_ASSERT_EQUAL(Act::NONE, step(e, t, freshInput(true), stop + rest - 1).act); // no START, no RENEW
    TEST_ASSERT_EQUAL(Act::START, step(e, t, freshInput(true), stop + rest).act);
}

static const LevelInput LOW_LEVEL{true, true, true}; // present, active, fresh

// Rule on and its zone opened by the executor.
static void startFilling(LevelControlEngine &e, LevelControlTable &t, uint32_t nowMs)
{
    TEST_ASSERT_EQUAL(Act::START, step(e, t, LOW_LEVEL, nowMs).act);
    TEST_ASSERT_TRUE(e.noteDriven(1));
}

// Bug C: deleting or rewiring a rule that was filling left the pump on with nobody watching the float.
static void test_deleted_rule_closes_what_it_opened()
{
    LevelControlTable t;
    t.upsert(rule1());
    LevelControlEngine e;
    startFilling(e, t, 60000);
    t.removeById(1);
    TEST_ASSERT_TRUE(e.release(t, rule1(), 61000));
    TEST_ASSERT_FALSE(e.release(t, rule1(), 62000)); // closed once
}

static void test_rewired_rule_closes_old_target_and_rests_before_restarting()
{
    LevelControlTable t;
    t.upsert(rule1());
    LevelControlEngine e;
    startFilling(e, t, 60000);
    LevelRule r = rule1();
    r.targetZoneId = 6;
    t.upsert(r);
    TEST_ASSERT_TRUE(e.release(t, rule1(), 61000));
    TEST_ASSERT_EQUAL(Act::NONE, step(e, t, LOW_LEVEL, 62000).act); // minOffS
    LevelIntent it = step(e, t, LOW_LEVEL, 91000);
    TEST_ASSERT_EQUAL(Act::START, it.act);
    TEST_ASSERT_EQUAL_UINT8(6, it.zoneId);
}

static void test_release_spares_a_target_the_rule_did_not_open()
{
    LevelControlTable t;
    t.upsert(rule1());
    LevelControlEngine e;
    TEST_ASSERT_FALSE(e.release(t, rule1(), 1000)); // never evaluated
    TEST_ASSERT_EQUAL(Act::START, step(e, t, LOW_LEVEL, 60000).act);
    TEST_ASSERT_FALSE(e.release(t, rule1(), 61000)); // START was refused: noteDriven never came
}

static void test_shared_target_stays_open_while_another_rule_drives_it()
{
    LevelControlTable t;
    t.upsert(rule1());
    LevelRule other = rule1();
    other.id = 2;
    other.sensorIdx = 1;
    t.upsert(other);
    LevelControlEngine e;
    const LevelInput both[2] = {LOW_LEVEL, LOW_LEVEL};
    LevelIntent out[LevelControlTable::MAX];
    TEST_ASSERT_EQUAL_UINT(2, e.evaluate(t, both, 2, 60000, out, LevelControlTable::MAX));
    TEST_ASSERT_TRUE(e.noteDriven(1));
    TEST_ASSERT_TRUE(e.noteDriven(2));
    t.removeById(1);
    TEST_ASSERT_FALSE(e.release(t, rule1(), 61000));
    t.removeById(2);
    TEST_ASSERT_TRUE(e.release(t, other, 62000)); // the last rule closes it
}

static void test_noteDriven_reports_only_the_first_open_of_a_cycle()
{
    LevelControlTable t;
    t.upsert(rule1());
    LevelControlEngine e;
    TEST_ASSERT_FALSE(e.noteDriven(1));
    startFilling(e, t, 60000);
    TEST_ASSERT_FALSE(e.noteDriven(1));
    const LevelInput full{true, false, true};
    TEST_ASSERT_EQUAL(Act::STOP, step(e, t, full, 100000).act);
    TEST_ASSERT_FALSE(e.noteDriven(1));
    startFilling(e, t, 140000);
}

static void test_only_float_polarity_or_target_rewire_a_rule()
{
    LevelRule r = rule1();
    r.minOnS = 99;
    r.staleTimeoutS = 600;
    TEST_ASSERT_FALSE(levelRuleRewired(rule1(), r));
    r = rule1();
    r.sensorNode = 0xbb;
    TEST_ASSERT_TRUE(levelRuleRewired(rule1(), r));
    r = rule1();
    r.sensorIdx = 1;
    TEST_ASSERT_TRUE(levelRuleRewired(rule1(), r));
    r = rule1();
    r.ligaQuandoAtivo = false;
    TEST_ASSERT_TRUE(levelRuleRewired(rule1(), r));
    r = rule1();
    r.targetZoneId = 6;
    TEST_ASSERT_TRUE(levelRuleRewired(rule1(), r));
}

// Bug G: 90 s or 600 s of silence is normal for a station that reports every 10 minutes.
static void test_float_deadline_tolerates_one_lost_heartbeat()
{
    TEST_ASSERT_EQUAL_UINT32(22u * 60000u, levelStaleMs(90, 10));
    TEST_ASSERT_EQUAL_UINT32(22u * 60000u, levelStaleMs(600, 10));
    TEST_ASSERT_EQUAL_UINT32(4u * 60000u, levelStaleMs(90, 1));
    TEST_ASSERT_EQUAL_UINT32(1800u * 1000u, levelStaleMs(1800, 10)); // a longer explicit value wins
}

static void test_float_deadline_never_exceeds_one_hour_on_its_own()
{
    TEST_ASSERT_EQUAL_UINT32(58u * 60000u, levelStaleMs(90, 28));
    TEST_ASSERT_EQUAL_UINT32(LEVEL_STALE_AUTO_MAX_MS, levelStaleMs(90, 29));
    TEST_ASSERT_EQUAL_UINT32(LEVEL_STALE_AUTO_MAX_MS, levelStaleMs(90, 65535));
    TEST_ASSERT_EQUAL_UINT32(7200u * 1000u, levelStaleMs(7200, 60));
}

// After a gateway restart no heartbeat has arrived yet: close what may be open, but that is not a silent float.
static void test_waiting_for_first_heartbeat_closes_without_alert()
{
    LevelControlEngine e;
    LevelControlTable t;
    t.upsert(rule1());
    LevelInput waiting;
    waiting.waiting = true;
    TEST_ASSERT_EQUAL(Act::STOP, step(e, t, waiting, 1000).act);
    TEST_ASSERT_EQUAL(Act::NONE, step(e, t, waiting, 2000).act);
    TEST_ASSERT_EQUAL(Act::STALE_STOP, step(e, t, LevelInput{}, 1320000).act); // it never came
}

static void test_waiting_then_reading_starts_normally()
{
    LevelControlEngine e;
    LevelControlTable t;
    t.upsert(rule1());
    LevelInput waiting;
    waiting.waiting = true;
    step(e, t, waiting, 1000);
    TEST_ASSERT_EQUAL(Act::NONE, step(e, t, freshInput(true), 20000).act); // minOffS counts from that close
    TEST_ASSERT_EQUAL(Act::START, step(e, t, freshInput(true), 31000).act);
}

static void test_driven_by_other_ignores_self_and_other_targets()
{
    LevelControlEngine e;
    LevelControlTable t;
    LevelRule a = rule1(), b = rule1(), c = rule1();
    b.id = 2;
    c.id = 3;
    c.targetZoneId = 6;
    t.upsert(a);
    t.upsert(b);
    t.upsert(c);
    LevelInput in[3] = {freshInput(true), freshInput(true), freshInput(true)};
    LevelIntent out[LevelControlTable::MAX];
    TEST_ASSERT_EQUAL_UINT32(3, e.evaluate(t, in, 3, 31000, out, LevelControlTable::MAX));
    e.noteDriven(1);
    e.noteDriven(3);
    TEST_ASSERT_FALSE(e.drivenByOther(t, 1, 5));
    TEST_ASSERT_TRUE(e.drivenByOther(t, 2, 5));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_starts_when_low_after_minOff);
    RUN_TEST(test_stops_when_full_after_minOn);
    RUN_TEST(test_renew_while_on);
    RUN_TEST(test_stale_stops_and_alerts_once);
    RUN_TEST(test_absent_snapshot_treated_as_stale);
    RUN_TEST(test_polarity_inverted);
    RUN_TEST(test_holdOff_rests_before_filling_again);
    RUN_TEST(test_deleted_rule_closes_what_it_opened);
    RUN_TEST(test_rewired_rule_closes_old_target_and_rests_before_restarting);
    RUN_TEST(test_release_spares_a_target_the_rule_did_not_open);
    RUN_TEST(test_shared_target_stays_open_while_another_rule_drives_it);
    RUN_TEST(test_noteDriven_reports_only_the_first_open_of_a_cycle);
    RUN_TEST(test_only_float_polarity_or_target_rewire_a_rule);
    RUN_TEST(test_float_deadline_tolerates_one_lost_heartbeat);
    RUN_TEST(test_float_deadline_never_exceeds_one_hour_on_its_own);
    RUN_TEST(test_waiting_for_first_heartbeat_closes_without_alert);
    RUN_TEST(test_waiting_then_reading_starts_normally);
    RUN_TEST(test_driven_by_other_ignores_self_and_other_targets);
    exit(UNITY_END());
}
void loop() {}
