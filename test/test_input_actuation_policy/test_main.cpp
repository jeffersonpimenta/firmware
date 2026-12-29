#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/InputActuationPolicy.h"
#include <unity.h>

using Intent = InputActuationPolicy::Intent;

void setUp(void) {}
void tearDown(void) {}

// estabiliza um nível por >= debounceMs chamando a cada 25 ms; retorna a última intenção != NONE
static Intent settle(InputActuationPolicy &p, bool rawHigh, uint32_t from, uint32_t spanMs = 125)
{
    Intent last = Intent::NONE;
    for (uint32_t t = from; t <= from + spanMs; t += 25) {
        Intent a = p.update(rawHigh, t);
        if (a != Intent::NONE)
            last = a;
    }
    return last;
}

static void test_disabled_never_fires()
{
    InputActuationPolicy p;
    p.configure(InputMode::OFF, false);
    TEST_ASSERT_EQUAL(Intent::NONE, settle(p, true, 1000));
    TEST_ASSERT_FALSE(p.active());
}

static void test_follow_rise_open_fall_close()
{
    InputActuationPolicy p;
    p.configure(InputMode::FOLLOW, false);
    TEST_ASSERT_EQUAL(Intent::OPEN, settle(p, true, 1000));
    TEST_ASSERT_TRUE(p.active());
    TEST_ASSERT_EQUAL(Intent::CLOSE, settle(p, false, 5000));
    TEST_ASSERT_FALSE(p.active());
}

static void test_follow_renews_every_60s()
{
    InputActuationPolicy p;
    p.configure(InputMode::FOLLOW, false);
    settle(p, true, 1000);
    TEST_ASSERT_EQUAL(Intent::NONE, p.update(true, 30000));
    TEST_ASSERT_EQUAL(Intent::OPEN, p.update(true, 1000 + 125 + 60000));
}

static void test_follow_renewal_leaves_room_for_two_lost_ones()
{
    TEST_ASSERT_EQUAL_UINT32(200000, InputActuationPolicy::renewInterval(600, true));
    TEST_ASSERT_EQUAL_UINT32(60000, InputActuationPolicy::renewInterval(600, false)); // not accepted yet: insist
    TEST_ASSERT_EQUAL_UINT32(60000, InputActuationPolicy::renewInterval(0, true));    // unknown duration
    TEST_ASSERT_EQUAL_UINT32(20000, InputActuationPolicy::renewInterval(60, true));
    InputActuationPolicy p;
    p.configure(InputMode::FOLLOW, false);
    settle(p, true, 1000);
    p.setRenewInterval(200000);
    TEST_ASSERT_EQUAL(Intent::NONE, p.update(true, 1000 + 125 + 60000));
    TEST_ASSERT_EQUAL(Intent::OPEN, p.update(true, 1000 + 125 + 200000));
}

static void test_follow_active_low_inverts()
{
    InputActuationPolicy p;
    p.configure(InputMode::FOLLOW, true); // ativo-baixo: LOW = ativo
    TEST_ASSERT_EQUAL(Intent::OPEN, settle(p, false, 1000));
    TEST_ASSERT_EQUAL(Intent::CLOSE, settle(p, true, 5000));
}

static void test_edge_both_rise_open_fall_close_no_renew()
{
    InputActuationPolicy p;
    p.configure(InputMode::EDGE_BOTH, false);
    p.update(false, 0); // released: the reference level
    TEST_ASSERT_EQUAL(Intent::OPEN, settle(p, true, 1000, 75));
    TEST_ASSERT_EQUAL(Intent::NONE, p.update(true, 1000 + 75 + 60000)); // sem renovação
    TEST_ASSERT_EQUAL(Intent::CLOSE, settle(p, false, 200000, 75));
}

static void test_edge_toggle_once_per_press()
{
    InputActuationPolicy p;
    p.configure(InputMode::EDGE_TOGGLE, false);
    p.update(false, 0); // released: the reference level
    TEST_ASSERT_EQUAL(Intent::TOGGLE, settle(p, true, 1000, 75));
    TEST_ASSERT_EQUAL(Intent::NONE, settle(p, true, 2000, 75)); // segurar não re-dispara
    settle(p, false, 3000, 75);                                 // solta (rearma)
    TEST_ASSERT_EQUAL(Intent::TOGGLE, settle(p, true, 4000, 75));
}

static void test_edge_open_and_close_fixed()
{
    InputActuationPolicy po;
    po.configure(InputMode::EDGE_OPEN, false);
    po.update(false, 0); // released: the reference level
    TEST_ASSERT_EQUAL(Intent::OPEN, settle(po, true, 1000, 75));
    InputActuationPolicy pc;
    pc.configure(InputMode::EDGE_CLOSE, false);
    pc.update(false, 0); // released: the reference level
    TEST_ASSERT_EQUAL(Intent::CLOSE, settle(pc, true, 1000, 75));
}

// EDGE_OPEN / EDGE_CLOSE: holding high does NOT re-fire; releasing then pressing again DOES.
static void test_edge_open_rearm_after_release()
{
    InputActuationPolicy p;
    p.configure(InputMode::EDGE_OPEN, false);
    p.update(false, 0); // released: the reference level

    // (a) First press fires OPEN
    TEST_ASSERT_EQUAL(Intent::OPEN, settle(p, true, 1000, 75));

    // (b) Holding high (continued updates past debounce) must NOT fire again
    TEST_ASSERT_EQUAL(Intent::NONE, settle(p, true, 2000, 75));
    TEST_ASSERT_EQUAL(Intent::NONE, p.update(true, 3000));

    // (c) Release (settle low) — no intent from falling edge in EDGE_OPEN
    TEST_ASSERT_EQUAL(Intent::NONE, settle(p, false, 4000, 75));

    // (d) Press again DOES fire OPEN
    TEST_ASSERT_EQUAL(Intent::OPEN, settle(p, true, 5000, 75));
}

static void test_edge_close_rearm_after_release()
{
    InputActuationPolicy p;
    p.configure(InputMode::EDGE_CLOSE, false);
    p.update(false, 0); // released: the reference level

    // (a) First press fires CLOSE
    TEST_ASSERT_EQUAL(Intent::CLOSE, settle(p, true, 1000, 75));

    // (b) Holding high does NOT fire again
    TEST_ASSERT_EQUAL(Intent::NONE, settle(p, true, 2000, 75));
    TEST_ASSERT_EQUAL(Intent::NONE, p.update(true, 3000));

    // (c) Release — no intent from falling edge in EDGE_CLOSE
    TEST_ASSERT_EQUAL(Intent::NONE, settle(p, false, 4000, 75));

    // (d) Press again DOES fire CLOSE
    TEST_ASSERT_EQUAL(Intent::CLOSE, settle(p, true, 5000, 75));
}

static void test_glitch_shorter_than_debounce_ignored()
{
    InputActuationPolicy p;
    p.configure(InputMode::FOLLOW, false);
    p.update(true, 1000);
    p.update(false, 1050); // caiu antes de 100 ms
    TEST_ASSERT_EQUAL(Intent::NONE, p.update(false, 1200));
    TEST_ASSERT_FALSE(p.active());
}

// Why: a switch left closed used to count as a press at every power-up, and as another one when the panel changed the
// polarity of the input, so a valve opened by itself.
static void test_edge_modes_take_the_first_level_as_reference()
{
    const InputMode modes[] = {InputMode::EDGE_BOTH, InputMode::EDGE_TOGGLE, InputMode::EDGE_OPEN, InputMode::EDGE_CLOSE};
    for (InputMode m : modes) {
        InputActuationPolicy p;
        p.configure(m, false);
        for (uint32_t t = 0; t < 1000; t += 25)
            TEST_ASSERT_EQUAL(Intent::NONE, p.update(true, t));
        TEST_ASSERT_TRUE(p.active());
        for (uint32_t t = 1000; t < 1200; t += 25)
            p.update(false, t);
        Intent got = Intent::NONE;
        for (uint32_t t = 1200; t < 1400 && got == Intent::NONE; t += 25)
            got = p.update(true, t);
        TEST_ASSERT_NOT_EQUAL(Intent::NONE, got); // released and pressed again: a real press
    }
}

// The input of a float drives nothing by itself, and has no reading until the contact is stable.
static void test_report_only_reads()
{
    InputActuationPolicy p;
    p.configure(InputMode::REPORT, true);
    TEST_ASSERT_FALSE(p.known());
    p.update(false, 1000);
    p.update(false, 1150);
    TEST_ASSERT_FALSE(p.known());
    p.update(false, 1200);
    TEST_ASSERT_TRUE(p.known());
    TEST_ASSERT_TRUE(p.active()); // closed contact
    TEST_ASSERT_EQUAL(Intent::NONE, settle(p, true, 2000, 100)); // a wave
    TEST_ASSERT_EQUAL(Intent::NONE, settle(p, false, 2125, 300));
    TEST_ASSERT_TRUE(p.active());
    TEST_ASSERT_EQUAL(Intent::NONE, settle(p, true, 3000, 300));
    TEST_ASSERT_FALSE(p.active());
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_report_only_reads);
    RUN_TEST(test_edge_modes_take_the_first_level_as_reference);
    RUN_TEST(test_disabled_never_fires);
    RUN_TEST(test_follow_rise_open_fall_close);
    RUN_TEST(test_follow_renews_every_60s);
    RUN_TEST(test_follow_renewal_leaves_room_for_two_lost_ones);
    RUN_TEST(test_follow_active_low_inverts);
    RUN_TEST(test_edge_both_rise_open_fall_close_no_renew);
    RUN_TEST(test_edge_toggle_once_per_press);
    RUN_TEST(test_edge_open_and_close_fixed);
    RUN_TEST(test_edge_open_rearm_after_release);
    RUN_TEST(test_edge_close_rearm_after_release);
    RUN_TEST(test_glitch_shorter_than_debounce_ignored);
    exit(UNITY_END());
}
void loop() {}
