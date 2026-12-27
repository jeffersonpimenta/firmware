#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/GpoController.h"
#include <unity.h>

struct FakeGpoDriver : IGpoDriver {
    bool level[GpoController::MAX_GPO] = {};
    int setCount = 0;
    void set(uint8_t i, bool on) override { level[i] = on; setCount++; }
};

void setUp(void) {}
void tearDown(void) {}

static void test_bistable_stays_on()
{
    FakeGpoDriver d;
    GpoController g(d, 2);
    TEST_ASSERT_EQUAL(GpoController::Result::OK, g.command(0, 1, 0, 1000));
    TEST_ASSERT_TRUE(d.level[0]);
    g.tick(1000 + 24u * 3600u * 1000u); // 24 h depois: continua ligado
    TEST_ASSERT_TRUE(g.isOn(0));
    TEST_ASSERT_EQUAL_UINT8(0x1, g.states());
    g.command(0, 0, 0, 0);
    TEST_ASSERT_FALSE(d.level[0]);
}

static void test_timed_auto_off()
{
    FakeGpoDriver d;
    GpoController g(d, 2);
    g.command(1, 1, 60, 0); // 60 s
    g.tick(59999);
    TEST_ASSERT_TRUE(g.isOn(1));
    g.tick(60000);
    TEST_ASSERT_FALSE(g.isOn(1)); // fail-safe local
    TEST_ASSERT_FALSE(d.level[1]);
}

static void test_invalid_id_and_alloff()
{
    FakeGpoDriver d;
    GpoController g(d, 1);
    TEST_ASSERT_EQUAL(GpoController::Result::INVALID_ID, g.command(1, 1, 0, 0));
    g.command(0, 1, 0, 0);
    g.allOff();
    TEST_ASSERT_EQUAL_UINT8(0, g.states());
}

static void test_shrink_turns_off_removed()
{
    FakeGpoDriver d;
    GpoController g(d, 2);
    g.command(1, 1, 0, 0);
    g.setNumGpos(1);
    TEST_ASSERT_FALSE(d.level[1]);
    TEST_ASSERT_EQUAL_UINT8(0, g.states());
}

static void test_grow_forces_new_slots_off()
{
    FakeGpoDriver d;
    GpoController g(d, 1);
    d.level[1] = true; // estado físico desconhecido (ex.: reconfig em runtime)
    g.setNumGpos(2);
    TEST_ASSERT_FALSE(d.level[1]); // driver forçado a desligar o slot novo
    TEST_ASSERT_FALSE(g.isOn(1));
}

static void test_reissue_renews_timer_without_redriving()
{
    FakeGpoDriver d;
    GpoController g(d, 2);
    g.command(0, 1, 60, 0);
    int setsAfterOn = d.setCount;
    g.command(0, 1, 60, 30000); // re-emissão: renova prazo, sem novo set()
    TEST_ASSERT_EQUAL_INT(setsAfterOn, d.setCount);
    g.tick(60000); // prazo antigo (0+60s) já renovado → continua ligado
    TEST_ASSERT_TRUE(g.isOn(0));
    g.tick(90000); // novo prazo (30000+60s) vence
    TEST_ASSERT_FALSE(g.isOn(0));
}

// A pump switched on over radio with no duration used to stay on until someone noticed. The local portal keeps
// its confirmed "no timer" mode; remote commands get the same compiled ceiling as valves.
static void test_remote_on_without_duration_gets_ceiling()
{
    TEST_ASSERT_EQUAL_UINT16(GpoController::REMOTE_MAX_ON_S, remoteGpoDuration(1, 0));
    TEST_ASSERT_EQUAL_UINT16(300, remoteGpoDuration(1, 300));
    TEST_ASSERT_EQUAL_UINT16(0, remoteGpoDuration(0, 0));
}

static void test_blocked_output_rejects_on_but_accepts_off()
{
    FakeGpoDriver d;
    GpoController g(d, 2);
    g.command(0, 1, 60, 0);
    g.setBlocked(0b01);
    TEST_ASSERT_EQUAL(GpoController::Result::BLOCKED, g.command(0, 1, 60, 30000));
    g.tick(60000); // rejected renewal did not extend the timer
    TEST_ASSERT_FALSE(g.isOn(0));
    TEST_ASSERT_EQUAL(GpoController::Result::BLOCKED, g.command(0, 1, 0, 61000));
    TEST_ASSERT_FALSE(d.level[0]);
    TEST_ASSERT_EQUAL(GpoController::Result::OK, g.command(0, 0, 0, 61000));
    TEST_ASSERT_EQUAL(GpoController::Result::OK, g.command(1, 1, 60, 61000));
    g.setBlocked(0);
    TEST_ASSERT_EQUAL(GpoController::Result::OK, g.command(0, 1, 60, 62000));
}

static void test_remaining_time_is_zero_when_off_or_bistable()
{
    FakeGpoDriver d;
    GpoController g(d, 2);
    TEST_ASSERT_EQUAL_UINT32(0, g.remainingS(0, 0));
    g.command(0, 1, 60, 0xFFFFF000u);
    TEST_ASSERT_EQUAL_UINT32(50, g.remainingS(0, 0xFFFFF000u + 10000));
    g.command(0, 1, 0, 0);
    TEST_ASSERT_TRUE(g.isOn(0));
    TEST_ASSERT_EQUAL_UINT32(0, g.remainingS(0, 1000));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_bistable_stays_on);
    RUN_TEST(test_timed_auto_off);
    RUN_TEST(test_invalid_id_and_alloff);
    RUN_TEST(test_shrink_turns_off_removed);
    RUN_TEST(test_grow_forces_new_slots_off);
    RUN_TEST(test_reissue_renews_timer_without_redriving);
    RUN_TEST(test_remote_on_without_duration_gets_ceiling);
    RUN_TEST(test_blocked_output_rejects_on_but_accepts_off);
    RUN_TEST(test_remaining_time_is_zero_when_off_or_bistable);
    exit(UNITY_END());
}

void loop() {}
