#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/RemoteButtonEdge.h"
#include "modules/irrigation/RemoteButtonTable.h"
#include <string.h>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static RemoteAssoc mkAssoc(uint8_t id, uint8_t zoneId, uint32_t n0, uint8_t in0)
{
    RemoteAssoc a;
    a.id = id;
    a.enabled = 1;
    a.targetZoneId = zoneId;
    a.triggers[0] = {n0, in0, 0};
    return a;
}

static void test_upsert_lookup_count()
{
    RemoteButtonTable t;
    TEST_ASSERT_TRUE(t.upsert(mkAssoc(1, 5, 0xAA, 2)));
    TEST_ASSERT_TRUE(t.upsert(mkAssoc(2, 6, 0xBB, 0)));
    TEST_ASSERT_EQUAL_UINT(2, t.count());
    RemoteAssoc a1b = mkAssoc(1, 9, 0xCC, 1); // mesmo id substitui
    TEST_ASSERT_TRUE(t.upsert(a1b));
    TEST_ASSERT_EQUAL_UINT(2, t.count());
    TEST_ASSERT_EQUAL_UINT8(9, t.byId(1)->targetZoneId);
    TEST_ASSERT_NULL(t.byId(99));
    TEST_ASSERT_TRUE(t.removeById(1));
    TEST_ASSERT_NULL(t.byId(1));
}

static void test_findByTrigger_multi()
{
    RemoteButtonTable t;
    RemoteAssoc a = mkAssoc(1, 5, 0xAA, 2);
    a.triggers[1] = {0xBB, 3, 1}; // segunda botoeira, outro nó
    t.upsert(a);
    t.upsert(mkAssoc(2, 5, 0xBB, 3)); // outra assoc, MESMO gatilho (0xBB,3) → mesma saída
    const RemoteAssoc *out[RemoteButtonTable::MAX];
    size_t k = t.findByTrigger(0xBB, 3, out, RemoteButtonTable::MAX);
    TEST_ASSERT_EQUAL_UINT(2, k); // ambas casam
    TEST_ASSERT_EQUAL_UINT(0, t.findByTrigger(0x99, 0, out, RemoteButtonTable::MAX));
    TEST_ASSERT_EQUAL_UINT8(2, t.byId(1)->triggerCount());
}

static void test_full_and_idzero_rejected()
{
    RemoteButtonTable t;
    for (uint8_t i = 1; i <= RemoteButtonTable::MAX; i++)
        TEST_ASSERT_TRUE(t.upsert(mkAssoc(i, i, i, 0)));
    TEST_ASSERT_FALSE(t.upsert(mkAssoc(200, 1, 1, 0)));
    TEST_ASSERT_FALSE(t.upsert(mkAssoc(0, 1, 1, 0)));
}

static void test_serialize_round_trip()
{
    RemoteButtonTable t;
    RemoteAssoc a = mkAssoc(1, 5, 0xAA, 2);
    a.triggers[1] = {0xBB, 3, 1};
    a.enabled = 0;
    t.upsert(a);
    uint8_t buf[512];
    size_t n = t.serialize(buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    RemoteButtonTable t2;
    TEST_ASSERT_TRUE(t2.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT(1, t2.count());
    const RemoteAssoc *r = t2.byId(1);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT8(0, r->enabled);
    TEST_ASSERT_EQUAL_HEX32(0xBB, r->triggers[1].node);
    TEST_ASSERT_EQUAL_UINT8(1, r->triggers[1].ledSlot);
    TEST_ASSERT_FALSE(t2.deserialize(buf, 3)); // curto → tabela vazia
    TEST_ASSERT_EQUAL_UINT(0, t2.count());
}

static void test_resolve_remote_action()
{
    using namespace IrrigationProto;
    // OPEN forces open regardless of current state
    TEST_ASSERT_EQUAL_UINT8(1, resolveRemoteAction(RT_ACTION_OPEN, true));
    TEST_ASSERT_EQUAL_UINT8(1, resolveRemoteAction(RT_ACTION_OPEN, false));
    // CLOSE forces close regardless of current state
    TEST_ASSERT_EQUAL_UINT8(0, resolveRemoteAction(RT_ACTION_CLOSE, true));
    TEST_ASSERT_EQUAL_UINT8(0, resolveRemoteAction(RT_ACTION_CLOSE, false));
    // TOGGLE inverts current state
    TEST_ASSERT_EQUAL_UINT8(0, resolveRemoteAction(RT_ACTION_TOGGLE, true));  // open->close
    TEST_ASSERT_EQUAL_UINT8(1, resolveRemoteAction(RT_ACTION_TOGGLE, false)); // closed->open
}

static void test_setInputTarget_creates_then_retargets()
{
    RemoteButtonTable t;
    t.upsert(mkAssoc(1, 5, 0xAA, 0));
    TEST_ASSERT_TRUE(t.setInputTarget(0xBB, 2, 7));
    TEST_ASSERT_EQUAL_UINT(2, t.count());
    TEST_ASSERT_EQUAL_UINT8(7, t.byId(2)->targetZoneId); // lowest free id
    TEST_ASSERT_EQUAL_UINT8(1, t.byId(2)->enabled);
    TEST_ASSERT_EQUAL_UINT8(255, t.byId(2)->triggers[0].ledSlot);
    TEST_ASSERT_TRUE(t.setInputTarget(0xBB, 2, 9));
    TEST_ASSERT_EQUAL_UINT(2, t.count());
    TEST_ASSERT_EQUAL_UINT8(9, t.byId(2)->targetZoneId);
    TEST_ASSERT_EQUAL_UINT8(5, t.byId(1)->targetZoneId);
}

static void test_setInputTarget_zero_removes_only_that_input()
{
    RemoteButtonTable t;
    t.upsert(mkAssoc(1, 5, 0xAA, 0));
    t.upsert(mkAssoc(2, 6, 0xAA, 0));
    t.upsert(mkAssoc(3, 7, 0xAA, 1));
    TEST_ASSERT_TRUE(t.setInputTarget(0xAA, 0, 0));
    TEST_ASSERT_EQUAL_UINT(1, t.count());
    TEST_ASSERT_NOT_NULL(t.byId(3));
    TEST_ASSERT_TRUE(t.setInputTarget(0xAA, 0, 0)); // nothing left to remove is not an error
}

// Bug B: a full table was only noticed after the station had been sent its new config.
static void test_setInputTarget_full_table_changes_nothing()
{
    RemoteButtonTable t;
    for (uint8_t id = 1; id <= RemoteButtonTable::MAX; id++)
        t.upsert(mkAssoc(id, 5, 0xAA + id, 0));
    TEST_ASSERT_FALSE(t.setInputTarget(0x99, 0, 7));
    TEST_ASSERT_EQUAL_UINT(RemoteButtonTable::MAX, t.count());
    TEST_ASSERT_FALSE(t.hasTrigger(0x99, 0));
    TEST_ASSERT_TRUE(t.setInputTarget(0xAB, 0, 7)); // retargeting an existing input needs no free slot
}

static void test_hasTrigger_ignores_disabled_associations()
{
    RemoteButtonTable t;
    RemoteAssoc a = mkAssoc(1, 5, 0xAA, 2);
    a.enabled = 0;
    t.upsert(a);
    TEST_ASSERT_FALSE(t.hasTrigger(0xAA, 2));
    a.enabled = 1;
    t.upsert(a);
    TEST_ASSERT_TRUE(t.hasTrigger(0xAA, 2));
    TEST_ASSERT_FALSE(t.hasTrigger(0xAA, 1));
}

// Clearing one button used to delete the association together with the triggers of the other stations.
static void test_setInputTarget_zero_keeps_other_triggers()
{
    RemoteButtonTable t;
    RemoteAssoc a = mkAssoc(1, 5, 0xAA, 0);
    a.triggers[1] = {0xBB, 1, 2};
    t.upsert(a);
    TEST_ASSERT_TRUE(t.setInputTarget(0xAA, 0, 0));
    TEST_ASSERT_FALSE(t.hasTrigger(0xAA, 0));
    TEST_ASSERT_TRUE(t.hasTrigger(0xBB, 1));
    TEST_ASSERT_EQUAL_UINT8(5, t.byId(1)->targetZoneId);
    TEST_ASSERT_TRUE(t.setInputTarget(0xBB, 1, 0)); // last trigger: the association goes too
    TEST_ASSERT_EQUAL_UINT(0, t.count());
}

static void test_setInputTarget_splits_shared_association()
{
    RemoteButtonTable t;
    RemoteAssoc a = mkAssoc(1, 5, 0xAA, 0);
    a.triggers[0].ledSlot = 1;
    a.triggers[1] = {0xBB, 1, 2};
    t.upsert(a);
    TEST_ASSERT_TRUE(t.setInputTarget(0xAA, 0, 5)); // already there: nothing to split
    TEST_ASSERT_EQUAL_UINT(1, t.count());

    TEST_ASSERT_TRUE(t.setInputTarget(0xAA, 0, 7));
    TEST_ASSERT_EQUAL_UINT(2, t.count());
    TEST_ASSERT_EQUAL_UINT8(5, t.byId(1)->targetZoneId);
    TEST_ASSERT_EQUAL_UINT8(1, t.byId(1)->triggerCount());
    const RemoteAssoc *hits[4];
    TEST_ASSERT_EQUAL_UINT(1, t.findByTrigger(0xAA, 0, hits, 4));
    TEST_ASSERT_EQUAL_UINT8(7, hits[0]->targetZoneId);
    TEST_ASSERT_EQUAL_UINT8(1, hits[0]->triggerCount());
    TEST_ASSERT_EQUAL_UINT8(1, hits[0]->triggers[0].ledSlot);
    TEST_ASSERT_EQUAL_UINT(1, t.findByTrigger(0xBB, 1, hits, 4));
    TEST_ASSERT_EQUAL_UINT8(5, hits[0]->targetZoneId);
}

static void test_setInputTarget_split_needs_a_free_slot()
{
    RemoteButtonTable t;
    for (uint8_t id = 1; id <= RemoteButtonTable::MAX; id++)
        t.upsert(mkAssoc(id, 5, 0xA0 + id, 0));
    RemoteAssoc a = *t.byId(3);
    a.triggers[1] = {0xEE, 1, 255};
    t.upsert(a);
    TEST_ASSERT_FALSE(t.setInputTarget(0xEE, 1, 9));
    TEST_ASSERT_EQUAL_UINT8(2, t.byId(3)->triggerCount());
    TEST_ASSERT_EQUAL_UINT8(5, t.byId(3)->targetZoneId);
}

static void test_removeNode_drops_only_that_station()
{
    RemoteButtonTable t;
    RemoteAssoc a = mkAssoc(1, 5, 0xAA, 0);
    a.triggers[1] = {0xBB, 1, 2};
    t.upsert(a);
    t.upsert(mkAssoc(2, 6, 0xAA, 3));
    t.removeNode(0xAA);
    TEST_ASSERT_EQUAL_UINT(1, t.count());
    TEST_ASSERT_TRUE(t.hasTrigger(0xBB, 1));
    TEST_ASSERT_FALSE(t.hasTrigger(0xAA, 0));
}

void setup()
{
    UNITY_BEGIN();
    RUN_TEST(test_upsert_lookup_count);
    RUN_TEST(test_findByTrigger_multi);
    RUN_TEST(test_full_and_idzero_rejected);
    RUN_TEST(test_serialize_round_trip);
    RUN_TEST(test_resolve_remote_action);
    RUN_TEST(test_setInputTarget_creates_then_retargets);
    RUN_TEST(test_setInputTarget_zero_removes_only_that_input);
    RUN_TEST(test_setInputTarget_full_table_changes_nothing);
    RUN_TEST(test_hasTrigger_ignores_disabled_associations);
    RUN_TEST(test_setInputTarget_zero_keeps_other_triggers);
    RUN_TEST(test_setInputTarget_splits_shared_association);
    RUN_TEST(test_setInputTarget_split_needs_a_free_slot);
    RUN_TEST(test_removeNode_drops_only_that_station);
    exit(UNITY_END());
}

void loop() {}
