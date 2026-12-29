#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/RemoteFallbackTracker.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

// A REMOTE_LED push only reports zone state. It used to disarm the input, so the NACK that followed it was no
// longer recognised and a press refused by an interlock kept showing OK.
static void test_led_push_stops_the_direct_command_but_not_the_answer()
{
    RemoteFallbackTracker t(5000);
    t.arm(1, 1000, 77);
    t.cancelDirect();
    TEST_ASSERT_EQUAL_UINT8(1, t.answer(77));

    t.arm(1, 10000, 78);
    t.cancelDirect();
    uint32_t seq = 0;
    TEST_ASSERT_EQUAL_UINT8(1, t.takeResend(12500, seq)); // the trigger itself may have been lost
    uint8_t out[4];
    TEST_ASSERT_EQUAL_UINT(0, t.takeExpired(15000, out, 4));

    t.arm(1, 20000, 79); // the next press falls back again
    TEST_ASSERT_EQUAL_UINT(1, t.takeExpired(25000, out, 4));
}

static void test_arm_expires_fires_once()
{
    RemoteFallbackTracker t(2000);
    t.arm(2, 1000);
    uint8_t out[4];
    TEST_ASSERT_EQUAL_UINT(0, t.takeExpired(2500, out, 4)); // 1000+2000=3000, ainda não
    TEST_ASSERT_EQUAL_UINT(1, t.takeExpired(3001, out, 4));
    TEST_ASSERT_EQUAL_UINT8(2, out[0]);
    TEST_ASSERT_EQUAL_UINT(0, t.takeExpired(9000, out, 4)); // não redispara
}

static void test_rearm_same_index_resets_deadline()
{
    RemoteFallbackTracker t(2000);
    t.arm(0, 1000);
    t.arm(0, 5000); // repressionou antes de expirar → novo prazo
    uint8_t out[4];
    TEST_ASSERT_EQUAL_UINT(0, t.takeExpired(6000, out, 4));
    TEST_ASSERT_EQUAL_UINT(1, t.takeExpired(7001, out, 4));
}

// Bug A: the gateway's ACK/NACK did not cancel the fallback, so a toggle it had executed (or refused) ran again.
static void test_gateway_answer_cancels_the_direct_command()
{
    RemoteFallbackTracker t(5000);
    t.arm(1, 1000, 77);
    TEST_ASSERT_EQUAL_UINT8(1, t.answer(77));
    uint8_t out[4];
    TEST_ASSERT_EQUAL_UINT(0, t.takeExpired(60000, out, 4));
    TEST_ASSERT_EQUAL_UINT8(RemoteFallbackTracker::NONE, t.answer(77)); // duplicated answer: no second LED feedback
}

static void test_late_answer_does_not_cancel_a_newer_press()
{
    RemoteFallbackTracker t(5000);
    t.arm(1, 1000, 77);
    t.arm(1, 3000, 78);
    TEST_ASSERT_EQUAL_UINT8(RemoteFallbackTracker::NONE, t.answer(77));
    uint8_t out[4];
    TEST_ASSERT_EQUAL_UINT(1, t.takeExpired(8000, out, 4));
}

static void test_answer_only_clears_its_own_input()
{
    RemoteFallbackTracker t(5000);
    t.arm(0, 1000, 10);
    t.arm(3, 1000, 11);
    TEST_ASSERT_EQUAL_UINT8(3, t.answer(11));
    uint8_t out[4];
    TEST_ASSERT_EQUAL_UINT(1, t.takeExpired(6000, out, 4));
    TEST_ASSERT_EQUAL_UINT8(0, out[0]);
}

static void test_unanswered_trigger_is_resent_once_with_the_same_seq()
{
    RemoteFallbackTracker t(5000);
    t.arm(2, 1000, 77);
    uint32_t seq = 0;
    TEST_ASSERT_EQUAL_UINT8(RemoteFallbackTracker::NONE, t.takeResend(3499, seq));
    TEST_ASSERT_EQUAL_UINT8(2, t.takeResend(3500, seq));
    TEST_ASSERT_EQUAL_UINT32(77, seq);
    TEST_ASSERT_EQUAL_UINT8(RemoteFallbackTracker::NONE, t.takeResend(4500, seq));
    TEST_ASSERT_EQUAL_UINT8(2, t.answer(77)); // the answer to the resend still cancels the fallback
}

static void test_answered_trigger_is_not_resent()
{
    RemoteFallbackTracker t(5000);
    t.arm(2, 1000, 77);
    t.answer(77);
    uint32_t seq = 0;
    TEST_ASSERT_EQUAL_UINT8(RemoteFallbackTracker::NONE, t.takeResend(4000, seq));
}

static void test_trigger_that_was_never_sent_still_falls_back()
{
    RemoteFallbackTracker t(5000);
    t.arm(2, 1000, 0);
    uint32_t seq = 0;
    TEST_ASSERT_EQUAL_UINT8(RemoteFallbackTracker::NONE, t.takeResend(4000, seq));
    TEST_ASSERT_EQUAL_UINT8(RemoteFallbackTracker::NONE, t.answer(0));
    uint8_t out[4];
    TEST_ASSERT_EQUAL_UINT(1, t.takeExpired(6000, out, 4));
}

static void test_answer_cache_repeats_the_original_answer()
{
    RemoteAnswerCache c;
    uint8_t reason = 0;
    TEST_ASSERT_FALSE(c.find(0xA, 5, 100, reason));
    c.put(0xA, 5, 12, 100);
    TEST_ASSERT_TRUE(c.find(0xA, 5, 2600, reason));
    TEST_ASSERT_EQUAL_UINT8(12, reason);
    TEST_ASSERT_FALSE(c.find(0xB, 5, 2600, reason)); // same seq from another station
    TEST_ASSERT_FALSE(c.find(0xA, 6, 2600, reason));
    TEST_ASSERT_FALSE(c.find(0xA, 5, 100 + RemoteAnswerCache::KEEP_MS, reason)); // old replay stays unanswered
}

static void test_answer_cache_drops_the_oldest_when_full()
{
    RemoteAnswerCache c;
    for (uint32_t s = 1; s <= RemoteAnswerCache::MAX + 1; s++)
        c.put(0xA, s, 0, 100);
    uint8_t reason = 0;
    TEST_ASSERT_FALSE(c.find(0xA, 1, 100, reason));
    TEST_ASSERT_TRUE(c.find(0xA, 2, 100, reason));
    TEST_ASSERT_TRUE(c.find(0xA, RemoteAnswerCache::MAX + 1, 100, reason));
}

void setup()
{
    UNITY_BEGIN();
    RUN_TEST(test_led_push_stops_the_direct_command_but_not_the_answer);
    RUN_TEST(test_arm_expires_fires_once);
    RUN_TEST(test_rearm_same_index_resets_deadline);
    RUN_TEST(test_gateway_answer_cancels_the_direct_command);
    RUN_TEST(test_late_answer_does_not_cancel_a_newer_press);
    RUN_TEST(test_answer_only_clears_its_own_input);
    RUN_TEST(test_unanswered_trigger_is_resent_once_with_the_same_seq);
    RUN_TEST(test_answered_trigger_is_not_resent);
    RUN_TEST(test_trigger_that_was_never_sent_still_falls_back);
    RUN_TEST(test_answer_cache_repeats_the_original_answer);
    RUN_TEST(test_answer_cache_drops_the_oldest_when_full);
    exit(UNITY_END());
}

void loop() {}
