#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/IrrigationSettings.h" // localEditEpoch
#include "modules/irrigation/ServiceBackup.h"
#include "modules/irrigation/ServiceController.h"
#include "support/RamProfileStore.h"
#include <cstring>
#include <string>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static const char *kEnv1 =
    "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":["
    "{\"id\":\"f1\",\"nome\":\"A\",\"canal\":{\"nome\":\"bv-irrig\",\"psk_b64\":\"1PG7Og==\",\"modem_preset\":\"LONG_FAST\"},\"gateway\":\"!a1b2c3d4\",\"estacoes\":[]}"
    "]}";

static void test_channelFromProfile_decodes()
{
    IrrigationService::LightProfile p{};
    strcpy(p.canalNome, "bv-irrig");
    strcpy(p.pskB64, "1PG7Og==");
    p.preset = 1;
    RetunePlan r = channelFromProfile(p);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_STRING("bv-irrig", r.name);
    TEST_ASSERT_EQUAL_size_t(4, r.pskLen);
    TEST_ASSERT_EQUAL_UINT8(1, r.preset);
}

static void test_channelFromProfile_clamps_long_name()
{
    IrrigationService::LightProfile p{};
    strcpy(p.canalNome, "abc");
    strcpy(p.pskB64, "1PG7Og==");
    RetunePlan r = channelFromProfile(p);
    TEST_ASSERT_TRUE(strlen(r.name) <= 12);
}

static void test_channelFromProfile_bad_psk_not_ok()
{
    IrrigationService::LightProfile p{};
    strcpy(p.canalNome, "c");
    strcpy(p.pskB64, "!!!!");
    RetunePlan r = channelFromProfile(p);
    TEST_ASSERT_FALSE(r.ok);
}

// Tuning to a guessed preset would silently cut the service device off the farm.
static void test_channelFromProfile_refuses_unknown_preset()
{
    IrrigationService::LightProfile p{};
    strcpy(p.canalNome, "c");
    strcpy(p.pskB64, "1PG7Og==");
    p.preset = 8; // SHORT_TURBO
    TEST_ASSERT_TRUE(channelFromProfile(p).ok);
    TEST_ASSERT_EQUAL_UINT8(8, channelFromProfile(p).preset);
    p.preset = IrrigationService::PRESET_UNKNOWN;
    TEST_ASSERT_FALSE(channelFromProfile(p).ok);
}

static void test_route_via_gateway_when_reachable()
{
    RouteDecision d = decideConfigRoute(true, 17);
    TEST_ASSERT_EQUAL_INT((int)ConfigRoute::VIA_GATEWAY, (int)d.route);
    TEST_ASSERT_EQUAL_UINT32(0, d.epochToWrite);
}

// The gateway numbers its own pending edits one by one. A direct write that also took the next number would look in sync
// with a gateway holding a different config, and neither side would ever notice.
static void test_route_direct_never_reuses_a_pending_gateway_epoch()
{
    RouteDecision d = decideConfigRoute(false, 17);
    TEST_ASSERT_EQUAL_INT((int)ConfigRoute::DIRECT, (int)d.route);
    TEST_ASSERT_GREATER_THAN_UINT32(17 + 100, d.epochToWrite); // 100 edits while the station was out of reach
    TEST_ASSERT_EQUAL_UINT32(localEditEpoch(17), d.epochToWrite);
}

static void test_resync_helpers()
{
    TEST_ASSERT_TRUE(needsResync(false));
    TEST_ASSERT_FALSE(needsResync(true));
    TEST_ASSERT_EQUAL_UINT32(4214, resumeSeqFrom(4213));
}

static void test_scan_dedupes_by_node()
{
    ScanResults s;
    ScanEntry a{};
    a.node = 0x11;
    a.epoch = 1;
    s.add(a);
    a.epoch = 5; // same node, newer read
    s.add(a);
    ScanEntry b{};
    b.node = 0x22;
    s.add(b);
    TEST_ASSERT_EQUAL_size_t(2, s.count());
    TEST_ASSERT_EQUAL_UINT32(5, s.at(0)->epoch);
}

static void test_controller_planRetune_finds_client()
{
    RamProfileStore s;
    ServiceController c(s);
    char err[48];
    c.getVault().importEnvelope(kEnv1, strlen(kEnv1), false, err, sizeof err);
    RetunePlan r;
    TEST_ASSERT_TRUE(c.planRetune("f1", r));
    TEST_ASSERT_EQUAL_STRING("bv-irrig", r.name);
    RetunePlan r2;
    TEST_ASSERT_FALSE(c.planRetune("nope", r2));
}

// Full vault: the lookup visits one profile at a time, so every position must still be reachable.
static void test_controller_planRetune_finds_each_of_16_clients()
{
    RamProfileStore s;
    ServiceController c(s);
    std::string env = "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":[";
    for (int i = 0; i < 16; i++) {
        std::string k = std::to_string(i);
        env += std::string(i ? "," : "") + "{\"id\":\"c" + k + "\",\"canal\":{\"nome\":\"ch" + k +
               "\",\"psk_b64\":\"1PG7Og==\"},\"gateway\":\"!1\"}";
    }
    env += "]}";
    char err[48];
    TEST_ASSERT_TRUE(c.getVault().importEnvelope(env.c_str(), env.size(), false, err, sizeof err));
    for (int i = 0; i < 16; i++) {
        RetunePlan r;
        std::string k = std::to_string(i);
        TEST_ASSERT_TRUE(c.planRetune(("c" + k).c_str(), r));
        TEST_ASSERT_EQUAL_STRING(("ch" + k).c_str(), r.name);
    }
    RetunePlan r;
    TEST_ASSERT_FALSE(c.planRetune("c16", r));
}

static void test_controller_nextSeq_resync_flow()
{
    RamProfileStore s;
    ServiceController c(s);
    char err[48];
    c.getVault().importEnvelope(kEnv1, strlen(kEnv1), false, err, sizeof err);
    bool need = false;
    c.nextSeq("f1", 0x55, need);
    TEST_ASSERT_TRUE(need); // unknown counter → needs resync
    c.onResyncReply("f1", 0x55, 4213);
    uint32_t s1 = c.nextSeq("f1", 0x55, need);
    TEST_ASSERT_FALSE(need);
    TEST_ASSERT_EQUAL_UINT32(4214, s1); // resume outgoing at lastSeq+1 (§11.5)
}

static void test_controller_scan_collects()
{
    RamProfileStore s;
    ServiceController c(s);
    ScanEntry e{};
    e.node = 0x99;
    e.epoch = 3;
    c.onSurveyReply(e);
    TEST_ASSERT_EQUAL_size_t(1, c.scanResults().count());
    TEST_ASSERT_EQUAL_HEX32(0x99, c.scanResults().at(0)->node);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_channelFromProfile_decodes);
    RUN_TEST(test_channelFromProfile_clamps_long_name);
    RUN_TEST(test_channelFromProfile_bad_psk_not_ok);
    RUN_TEST(test_channelFromProfile_refuses_unknown_preset);
    RUN_TEST(test_route_via_gateway_when_reachable);
    RUN_TEST(test_route_direct_never_reuses_a_pending_gateway_epoch);
    RUN_TEST(test_resync_helpers);
    RUN_TEST(test_scan_dedupes_by_node);
    RUN_TEST(test_controller_planRetune_finds_client);
    RUN_TEST(test_controller_planRetune_finds_each_of_16_clients);
    RUN_TEST(test_controller_nextSeq_resync_flow);
    RUN_TEST(test_controller_scan_collects);
    exit(UNITY_END());
}
void loop() {}
