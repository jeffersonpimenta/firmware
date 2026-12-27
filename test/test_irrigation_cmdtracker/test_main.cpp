#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/CommandTracker.h"
#include <unity.h>

using What = CommandTracker::Retry::What;

void setUp(void) {}
void tearDown(void) {}

static void test_ackClearsPending()
{
    CommandTracker t;
    TEST_ASSERT_TRUE(t.track(100, 0x11, 1, 1, 600, 3, 1000, 0, 0));
    TEST_ASSERT_TRUE(t.onAck(0x11, 100));
    TEST_ASSERT_FALSE(t.onAck(0x11, 100)); // já resolvido
    TEST_ASSERT_EQUAL(What::NONE, t.poll(20000).what);
}

static void test_timeoutYieldsResendThenFailed()
{
    CommandTracker t;
    t.track(100, 0x11, 1, 1, 600, 2, 1000, 0, 0);
    TEST_ASSERT_EQUAL(What::NONE, t.poll(8999).what); // 7.999 s
    auto r = t.poll(9000);                            // 8 s
    TEST_ASSERT_EQUAL(What::RESEND, r.what);
    TEST_ASSERT_EQUAL_UINT8(1, r.attemptsLeft);
    TEST_ASSERT_EQUAL_HEX32(0x11, r.node);

    t.retrack(101, r, 9000);
    auto f = t.poll(17000); // +8 s
    TEST_ASSERT_EQUAL(What::FAILED, f.what);
    TEST_ASSERT_EQUAL_UINT8(1, f.zoneId);
    TEST_ASSERT_EQUAL(What::NONE, t.poll(30000).what);
}

static void test_wrongNodeOrSeqDoesNotClear()
{
    CommandTracker t;
    t.track(100, 0x11, 1, 1, 600, 3, 1000, 0, 0);
    TEST_ASSERT_FALSE(t.onAck(0x22, 100));
    TEST_ASSERT_FALSE(t.onAck(0x11, 999));
    TEST_ASSERT_EQUAL(What::RESEND, t.poll(9001).what);
}

static void test_queueFullRejects()
{
    CommandTracker t;
    for (uint32_t i = 0; i < CommandTracker::MAX_PENDING; i++)
        TEST_ASSERT_TRUE(t.track(100 + i, i + 1, 1, 1, 60, 3, 0, 0, 0));
    TEST_ASSERT_FALSE(t.track(200, 99, 1, 1, 60, 3, 0, 0, 0));
    TEST_ASSERT_TRUE(t.onAck(1, 100));
    TEST_ASSERT_TRUE(t.track(200, 99, 1, 1, 60, 3, 0, 0, 0));
}

static void test_rolloverSafe()
{
    CommandTracker t;
    t.track(100, 0x11, 1, 1, 60, 2, 0xFFFFF000u, 0, 0);
    TEST_ASSERT_EQUAL(What::NONE, t.poll(0xFFFFF000u + 7000).what);
    TEST_ASSERT_EQUAL(What::RESEND, t.poll(0xFFFFF000u + 8000).what); // atravessa o wrap
}

// Resending used to look the output up by zone; a station test pulse has no zone, so its retry opened valve 0.
static void test_resend_keeps_the_original_output()
{
    CommandTracker t;
    t.track(100, 0x11, 0, 1, 60, 3, 0, 5, 1);
    auto r = t.poll(8000);
    TEST_ASSERT_EQUAL(What::RESEND, r.what);
    TEST_ASSERT_EQUAL_UINT8(5, r.index);
    TEST_ASSERT_EQUAL_UINT8(1, r.tipo);
    t.retrack(101, r, 8000);
    TEST_ASSERT_EQUAL_UINT8(5, t.poll(16000).index);
}

// An unacknowledged OPEN followed by a CLOSE must not be retried: the retry would reopen the valve.
static void test_newer_command_cancels_retry_of_the_same_output()
{
    CommandTracker t;
    t.track(100, 0x11, 1, 1, 600, 3, 0, 2, 0);
    t.track(101, 0x11, 1, 0, 0, 3, 3000, 2, 0);
    TEST_ASSERT_EQUAL(What::NONE, t.poll(8000).what);
    auto r = t.poll(11000);
    TEST_ASSERT_EQUAL(What::RESEND, r.what);
    TEST_ASSERT_EQUAL_UINT8(0, r.action);
}

static void test_other_outputs_of_the_node_keep_their_retry()
{
    CommandTracker t;
    t.track(100, 0x11, 1, 1, 600, 3, 0, 2, 0);
    t.track(101, 0x11, 2, 1, 600, 3, 0, 3, 0);
    t.track(102, 0x11, 3, 1, 600, 3, 0, 2, 1); // GPO 2, not valve 2
    int n = 0;
    while (t.poll(8000).what == What::RESEND)
        n++;
    TEST_ASSERT_EQUAL_INT(3, n);
}

// The pump sequencer waits on its own command; whoever replaces that command must be able to tell it.
static void test_pending_command_of_an_output_can_be_looked_up()
{
    CommandTracker t;
    uint8_t zone = 0, action = 0;
    t.track(100, 0x11, 7, 1, 600, 3, 0, 2, 0);
    TEST_ASSERT_FALSE(t.pendingFor(0x11, 3, 0, zone, action));
    TEST_ASSERT_FALSE(t.pendingFor(0x11, 2, 1, zone, action));
    TEST_ASSERT_TRUE(t.pendingFor(0x11, 2, 0, zone, action));
    TEST_ASSERT_EQUAL_UINT8(7, zone);
    TEST_ASSERT_EQUAL_UINT8(1, action);
}

static void test_every_zone_can_be_pending_at_once()
{
    CommandTracker t;
    for (uint8_t z = 1; z <= 24; z++)
        TEST_ASSERT_TRUE(t.track(z, z, z, 0, 0, 3, 0, 0, 0));
}

// The gateway counts a zone's time from the transmission the station answered, so a resend moves the start.
static void test_sent_time_follows_the_last_resend()
{
    CommandTracker t;
    CommandTracker::Retry c;
    uint32_t sentAt = 0;
    t.track(100, 0x11, 7, 1, 600, 3, 1000, 2, 1);
    TEST_ASSERT_TRUE(t.peekSent(0x11, 100, c, sentAt));
    TEST_ASSERT_EQUAL_UINT32(1000, sentAt);
    t.retrack(101, t.poll(9000), 9000);
    TEST_ASSERT_FALSE(t.peekSent(0x11, 100, c, sentAt));
    TEST_ASSERT_TRUE(t.peekSent(0x11, 101, c, sentAt));
    TEST_ASSERT_EQUAL_UINT32(9000, sentAt);
    TEST_ASSERT_EQUAL_UINT16(600, c.durationS);
    TEST_ASSERT_EQUAL_UINT8(1, c.action);
    TEST_ASSERT_EQUAL_UINT8(2, c.index);
    TEST_ASSERT_EQUAL_UINT8(1, c.tipo);
}

// A close waiting its turn must not be undone by the retry of an older, unanswered open.
static void test_dropOpen_stops_the_retry_but_keeps_closes()
{
    CommandTracker t;
    t.track(100, 0x11, 1, 1, 600, 3, 0, 0, 0);
    t.track(101, 0x11, 2, 0, 0, 3, 0, 1, 0);
    TEST_ASSERT_EQUAL_UINT(2, t.pendingCount());
    t.dropOpen(0x11, 0, 0);
    t.dropOpen(0x11, 1, 0); // a close
    TEST_ASSERT_EQUAL_UINT(1, t.pendingCount());
    auto r = t.poll(8000);
    TEST_ASSERT_EQUAL(What::RESEND, r.what);
    TEST_ASSERT_EQUAL_UINT8(2, r.zoneId);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_ackClearsPending);
    RUN_TEST(test_timeoutYieldsResendThenFailed);
    RUN_TEST(test_wrongNodeOrSeqDoesNotClear);
    RUN_TEST(test_queueFullRejects);
    RUN_TEST(test_rolloverSafe);
    RUN_TEST(test_resend_keeps_the_original_output);
    RUN_TEST(test_newer_command_cancels_retry_of_the_same_output);
    RUN_TEST(test_other_outputs_of_the_node_keep_their_retry);
    RUN_TEST(test_pending_command_of_an_output_can_be_looked_up);
    RUN_TEST(test_every_zone_can_be_pending_at_once);
    RUN_TEST(test_sent_time_follows_the_last_resend);
    RUN_TEST(test_dropOpen_stops_the_retry_but_keeps_closes);
    exit(UNITY_END());
}

void loop() {}
