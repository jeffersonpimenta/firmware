#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/IrrigationProtocol.h"
#include "modules/irrigation/RateLimiter.h"
#include "modules/irrigation/SeqTable.h"
#include <unity.h>

using namespace IrrigationProto;

void setUp(void) {}
void tearDown(void) {}

static void test_firstSeqFromSender_accepted()
{
    SeqTable t;
    TEST_ASSERT_TRUE(t.checkAndUpdate(0xa1b2c3d4, 100));
    TEST_ASSERT_EQUAL_UINT32(100, t.lastSeq(0xa1b2c3d4));
}

static void test_replayAndOldSeq_rejected()
{
    SeqTable t;
    t.checkAndUpdate(0xa1b2c3d4, 100);
    TEST_ASSERT_FALSE(t.checkAndUpdate(0xa1b2c3d4, 100)); // replay
    TEST_ASSERT_FALSE(t.checkAndUpdate(0xa1b2c3d4, 99));  // antiga
    TEST_ASSERT_TRUE(t.checkAndUpdate(0xa1b2c3d4, 101));
}

static void test_savedTable_rejectsReplayAfterReboot()
{
    SeqTable before, after;
    before.checkAndUpdate(0xa1b2c3d4, 100);
    memcpy(after.entries(), before.entries(), sizeof(after.entries()));
    TEST_ASSERT_FALSE(after.checkAndUpdate(0xa1b2c3d4, 100));
    TEST_ASSERT_TRUE(after.checkAndUpdate(0xa1b2c3d4, 101));
}

static void test_newPairing_acceptsAGatewayThatCountsFromTheStart()
{
    SeqTable t;
    t.checkAndUpdate(0xa1b2c3d4, 9000);
    t.checkAndUpdate(0x22222222, 50);
    t.restart(0xa1b2c3d4, 3);
    TEST_ASSERT_FALSE(t.checkAndUpdate(0xa1b2c3d4, 3));
    TEST_ASSERT_TRUE(t.checkAndUpdate(0xa1b2c3d4, 4));
    TEST_ASSERT_EQUAL_UINT32(50, t.lastSeq(0x22222222));
}

static void test_sendersIndependent()
{
    SeqTable t;
    TEST_ASSERT_TRUE(t.checkAndUpdate(0x11111111, 50));
    TEST_ASSERT_TRUE(t.checkAndUpdate(0x22222222, 50)); // mesmo seq, remetente diferente
}

static void test_tableFull_overwritesLowestSeq()
{
    SeqTable t;
    for (uint32_t i = 0; i < SeqTable::MAX_PEERS; i++)
        TEST_ASSERT_TRUE(t.checkAndUpdate(0x1000 + i, 10 + i));
    // Tabela cheia: novo remetente desaloja a entrada de menor seq (0x1000)
    TEST_ASSERT_TRUE(t.checkAndUpdate(0x9999, 5));
    TEST_ASSERT_EQUAL_UINT32(5, t.lastSeq(0x9999));
    TEST_ASSERT_EQUAL_UINT32(0, t.lastSeq(0x1000)); // esquecido
}

static void test_rateLimiter_blocksAboveLimit()
{
    RateLimiter rl(3);
    TEST_ASSERT_TRUE(rl.allow(1000));
    TEST_ASSERT_TRUE(rl.allow(2000));
    TEST_ASSERT_TRUE(rl.allow(3000));
    TEST_ASSERT_FALSE(rl.allow(4000));
}

static void test_rateLimiter_windowResets()
{
    RateLimiter rl(2);
    TEST_ASSERT_TRUE(rl.allow(1000));
    TEST_ASSERT_TRUE(rl.allow(2000));
    TEST_ASSERT_FALSE(rl.allow(3000));
    TEST_ASSERT_TRUE(rl.allow(1000 + 60000)); // nova janela de 60 s
}

static void test_rateLimiter_millisRollover()
{
    RateLimiter rl(1);
    TEST_ASSERT_TRUE(rl.allow(0xFFFFF000u));
    TEST_ASSERT_FALSE(rl.allow(0xFFFFFF00u));
    TEST_ASSERT_TRUE(rl.allow(0xFFFFF000u + 60000)); // atravessa o wrap
}

static void test_senderAuthorized_unbound_acceptsAny()
{
    TEST_ASSERT_TRUE(senderAuthorizedBy(0, 0x1234, 0)); // boundGateway==0 → modo aberto
}

static void test_senderAuthorized_bound_onlyGateway()
{
    TEST_ASSERT_TRUE(senderAuthorizedBy(0, 0xAAAA, 0xAAAA));  // from==gateway vinculado
    TEST_ASSERT_FALSE(senderAuthorizedBy(0, 0xBBBB, 0xAAAA)); // outro nó → rejeitado
}

static void test_senderAuthorized_serviceFlag_bypassesBinding()
{
    TEST_ASSERT_TRUE(senderAuthorizedBy(FLAG_FROM_SERVICE, 0xBBBB, 0xAAAA)); // marca dispensa vínculo
}

// A gateway serves up to 16 stations plus service devices. With fewer slots the table forgets a sender and
// its old packets become acceptable again.
static void test_table_holds_every_station_of_a_full_farm()
{
    SeqTable t;
    for (uint32_t i = 0; i < 20; i++)
        t.checkAndUpdate(0x1000 + i, 100 + i);
    for (uint32_t i = 0; i < 20; i++)
        TEST_ASSERT_FALSE(t.checkAndUpdate(0x1000 + i, 100 + i));
}

// Rate limiting protects against floods of opens; refusing a close leaves water running.
static void test_rateLimiter_never_refuses_close()
{
    RateLimiter rl(1);
    TEST_ASSERT_TRUE(rl.allowCommand(1, 1000));
    TEST_ASSERT_FALSE(rl.allowCommand(1, 1001));
    TEST_ASSERT_TRUE(rl.allowCommand(0, 1002));
    TEST_ASSERT_TRUE(rl.allowCommand(0, 1003));
}

static void test_rateLimiter_close_does_not_use_quota()
{
    RateLimiter rl(1);
    rl.allowCommand(0, 1000);
    TEST_ASSERT_TRUE(rl.allowCommand(1, 1001));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_firstSeqFromSender_accepted);
    RUN_TEST(test_replayAndOldSeq_rejected);
    RUN_TEST(test_savedTable_rejectsReplayAfterReboot);
    RUN_TEST(test_newPairing_acceptsAGatewayThatCountsFromTheStart);
    RUN_TEST(test_sendersIndependent);
    RUN_TEST(test_tableFull_overwritesLowestSeq);
    RUN_TEST(test_rateLimiter_blocksAboveLimit);
    RUN_TEST(test_rateLimiter_windowResets);
    RUN_TEST(test_rateLimiter_millisRollover);
    RUN_TEST(test_senderAuthorized_unbound_acceptsAny);
    RUN_TEST(test_senderAuthorized_bound_onlyGateway);
    RUN_TEST(test_senderAuthorized_serviceFlag_bypassesBinding);
    RUN_TEST(test_table_holds_every_station_of_a_full_farm);
    RUN_TEST(test_rateLimiter_never_refuses_close);
    RUN_TEST(test_rateLimiter_close_does_not_use_quota);
    exit(UNITY_END());
}

void loop() {}
