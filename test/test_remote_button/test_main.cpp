#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/RemoteButtonEdge.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_edge_debounce_risingOnce()
{
    RemoteButtonEdge e;
    TEST_ASSERT_FALSE(e.update(false, 0));
    TEST_ASSERT_FALSE(e.update(true, 10));   // subiu mas dentro do debounce
    TEST_ASSERT_FALSE(e.update(true, 40));   // ainda instável (< 50ms)
    TEST_ASSERT_TRUE(e.update(true, 70));    // estável → 1 borda
    TEST_ASSERT_FALSE(e.update(true, 200));  // segurando: sem repetir
    TEST_ASSERT_FALSE(e.update(false, 260)); // soltou (debounce)
    TEST_ASSERT_FALSE(e.update(false, 320)); // estável baixo, rearma
    TEST_ASSERT_FALSE(e.update(true, 370));  // nova subida: inicia debounce
    TEST_ASSERT_TRUE(e.update(true, 425));   // estável ≥50ms → nova borda
}

static void test_toggle_action()
{
    TEST_ASSERT_EQUAL_UINT8(1, remoteToggleAction(false)); // desligado → abrir
    TEST_ASSERT_EQUAL_UINT8(0, remoteToggleAction(true));  // ligado → fechar
}

static void test_compileFallbackRoute_single_node()
{
    FallbackRoute r = compileFallbackRoute(/*zoneNode=*/0x11223344, /*zoneIndex=*/2,
                                           /*zoneTipo=*/0, /*isGroup=*/false, /*fwOk=*/true);
    TEST_ASSERT_EQUAL_UINT32(0x11223344, r.node);
    TEST_ASSERT_EQUAL_UINT8(0, r.kind);      // válvula
    TEST_ASSERT_EQUAL_UINT8(2, r.outputId);
}

static void test_compileFallbackRoute_group_is_empty()
{
    FallbackRoute r = compileFallbackRoute(0x11223344, 2, 0, /*isGroup=*/true, true);
    TEST_ASSERT_EQUAL_UINT32(0, r.node);
}

static void test_compileFallbackRoute_old_fw_is_empty()
{
    FallbackRoute r = compileFallbackRoute(0x11223344, 2, 0, false, /*fwOk=*/false);
    TEST_ASSERT_EQUAL_UINT32(0, r.node);
}

static void test_compileFallbackRoute_gpo_kind()
{
    FallbackRoute r = compileFallbackRoute(0xAABBCCDD, 1, /*zoneTipo=*/1, false, true);
    TEST_ASSERT_EQUAL_UINT8(1, r.kind); // GPO
}

static void test_every_trigger_outcome_has_an_answer()
{
    TEST_ASSERT_EQUAL_UINT8(IrrigationProto::REASON_NONE, remoteTriggerReason(true, true));
    TEST_ASSERT_EQUAL_UINT8(IrrigationProto::REASON_INTERLOCKED, remoteTriggerReason(true, false));
    TEST_ASSERT_EQUAL_UINT8(IrrigationProto::REASON_INVALID_ID, remoteTriggerReason(false, false));
}

// One button may act on several zones. Any accepted zone used to be enough for OK, hiding the blocked one.
static void test_partly_refused_trigger_is_not_ok()
{
    RemoteFireResult none;
    TEST_ASSERT_EQUAL_UINT8(0, none.confirmZone());

    RemoteFireResult all;
    all.add(4, true);
    all.add(5, true);
    TEST_ASSERT_EQUAL_UINT8(4, all.confirmZone());

    RemoteFireResult lastRefused;
    lastRefused.add(4, true);
    lastRefused.add(5, false);
    TEST_ASSERT_EQUAL_UINT8(0, lastRefused.confirmZone());

    RemoteFireResult firstRefused;
    firstRefused.add(4, false);
    firstRefused.add(5, true);
    TEST_ASSERT_EQUAL_UINT8(0, firstRefused.confirmZone());
}

void setup()
{
    UNITY_BEGIN();
    RUN_TEST(test_edge_debounce_risingOnce);
    RUN_TEST(test_toggle_action);
    RUN_TEST(test_compileFallbackRoute_single_node);
    RUN_TEST(test_compileFallbackRoute_group_is_empty);
    RUN_TEST(test_compileFallbackRoute_old_fw_is_empty);
    RUN_TEST(test_compileFallbackRoute_gpo_kind);
    RUN_TEST(test_every_trigger_outcome_has_an_answer);
    RUN_TEST(test_partly_refused_trigger_is_not_ok);
    exit(UNITY_END());
}

void loop() {}
