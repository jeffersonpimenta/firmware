#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/Allowlist.h"
#include "modules/irrigation/IrrigationProtocol.h"
#include "modules/irrigation/Pairing.h"
#include <string.h>
#include <unity.h>

using State = StationPairing::State;

void setUp(void) {}
void tearDown(void) {}

static IrrigationProto::PairGrant makeGrant()
{
    IrrigationProto::PairGrant g = {};
    for (int i = 0; i < 32; i++)
        g.psk[i] = (uint8_t)i;
    g.nameLen = 4;
    memcpy(g.channelName, "farm", 5);
    g.gatewayId = 0xa1b2c3d4;
    return g;
}

static void test_station_windowLifecycleAndAnnounceCadence()
{
    StationPairing sp;
    TEST_ASSERT_EQUAL(State::IDLE, sp.state());
    TEST_ASSERT_FALSE(sp.announceDue(0));

    sp.openWindow(1000);
    TEST_ASSERT_EQUAL(State::WINDOW, sp.state());
    TEST_ASSERT_TRUE(sp.announceDue(1000));   // primeiro imediato
    TEST_ASSERT_FALSE(sp.announceDue(5000));  // <10 s
    TEST_ASSERT_TRUE(sp.announceDue(11000));  // 10 s depois
    sp.tick(1000 + 2 * 60 * 1000 + 1);        // janela expira
    TEST_ASSERT_EQUAL(State::IDLE, sp.state());
    TEST_ASSERT_FALSE(sp.announceDue(200000));
}

static void test_station_grantOnlyInsideWindow()
{
    StationPairing sp;
    TEST_ASSERT_FALSE(sp.onGrant(makeGrant(), 0)); // IDLE: ignora
    sp.openWindow(1000);
    TEST_ASSERT_TRUE(sp.onGrant(makeGrant(), 2000));
    TEST_ASSERT_EQUAL(State::COMMITTED, sp.state());
    TEST_ASSERT_EQUAL_HEX32(0xa1b2c3d4, sp.grant().gatewayId);
    TEST_ASSERT_FALSE(sp.announceDue(3000)); // após commit, para de anunciar
}

static void test_gateway_windowAndCooldown()
{
    GatewayPairing gp;
    TEST_ASSERT_FALSE(gp.approveAnnounce(0x11, 0)); // janela fechada
    gp.openWindow(1000);
    TEST_ASSERT_TRUE(gp.windowOpen());
    TEST_ASSERT_TRUE(gp.approveAnnounce(0x11, 2000));
    TEST_ASSERT_FALSE(gp.approveAnnounce(0x11, 4000)); // cooldown 5 s
    TEST_ASSERT_TRUE(gp.approveAnnounce(0x22, 4000));  // outro nó, independente
    TEST_ASSERT_TRUE(gp.approveAnnounce(0x11, 8000));  // cooldown venceu
    gp.tick(1000 + 2 * 60 * 1000 + 1);
    TEST_ASSERT_FALSE(gp.windowOpen());
    TEST_ASSERT_FALSE(gp.approveAnnounce(0x33, 200000));
}

// The key of the farm goes to the board that was approved and to no other, even one that calls first.
static void test_gateway_windowForOneBoard()
{
    GatewayPairing gp;
    gp.openWindow(1000, 0x22);
    TEST_ASSERT_FALSE(gp.approveAnnounce(0x11, 2000));
    TEST_ASSERT_TRUE(gp.approveAnnounce(0x22, 2000));
    TEST_ASSERT_FALSE(gp.approveAnnounce(0x11, 9000));
    gp.openWindow(10000); // the button of the gateway
    TEST_ASSERT_TRUE(gp.approveAnnounce(0x11, 11000));
}

static void test_gateway_pendingTracking()
{
    GatewayPairing gp;
    TEST_ASSERT_FALSE(gp.hasPending(0));
    // §6: announce com janela fechada → registra pendente p/ o painel.
    TEST_ASSERT_TRUE(gp.notePending(0xC0FFEE, 1000));
    TEST_ASSERT_FALSE(gp.notePending(0xC0FFEE, 1000)); // the same node calling again is not a new request
    TEST_ASSERT_TRUE(gp.hasPending(2000));
    TEST_ASSERT_EQUAL_HEX32(0xC0FFEE, gp.pendingNode());
    TEST_ASSERT_TRUE(gp.pendingSecondsLeft(2000) > 0);
    // node==0 é ignorado (não sobrescreve pendente válido).
    TEST_ASSERT_FALSE(gp.notePending(0, 2500));
    TEST_ASSERT_EQUAL_HEX32(0xC0FFEE, gp.pendingNode());
    // Expira após o TTL.
    TEST_ASSERT_FALSE(gp.hasPending(1000 + GatewayPairing::PENDING_TTL_MS + 1));
    TEST_ASSERT_EQUAL_UINT16(0, gp.pendingSecondsLeft(1000 + GatewayPairing::PENDING_TTL_MS + 1));
    // Conceder limpa o pendente.
    gp.notePending(0xAB, 5000);
    TEST_ASSERT_TRUE(gp.hasPending(5000));
    gp.clearPending();
    TEST_ASSERT_FALSE(gp.hasPending(5000));
}

static void test_allowlist_addRemoveContainsIdempotent()
{
    Allowlist al;
    TEST_ASSERT_TRUE(al.add(0x11));
    TEST_ASSERT_TRUE(al.add(0x11)); // idempotente
    TEST_ASSERT_EQUAL_UINT(1, al.count());
    TEST_ASSERT_TRUE(al.contains(0x11));
    TEST_ASSERT_TRUE(al.remove(0x11));
    TEST_ASSERT_FALSE(al.contains(0x11));
    TEST_ASSERT_FALSE(al.remove(0x11));
}

static void test_allowlist_fullRejects()
{
    Allowlist al;
    for (uint32_t i = 1; i <= Allowlist::MAX; i++)
        TEST_ASSERT_TRUE(al.add(i));
    TEST_ASSERT_FALSE(al.add(999));
    TEST_ASSERT_EQUAL_UINT(Allowlist::MAX, al.count());
}

static void test_station_resetAllowsRepairAfterCommit()
{
    StationPairing sp;
    sp.openWindow(1000);
    TEST_ASSERT_TRUE(sp.onGrant(makeGrant(), 2000));
    TEST_ASSERT_EQUAL(State::COMMITTED, sp.state());
    sp.reset();
    TEST_ASSERT_EQUAL(State::IDLE, sp.state());
    sp.openWindow(3000);
    TEST_ASSERT_EQUAL(State::WINDOW, sp.state());
    TEST_ASSERT_TRUE(sp.announceDue(3000));
}

static void test_allowlist_serializeRoundTripAndRejectsGarbage()
{
    Allowlist al;
    al.add(0x11);
    al.add(0x22);
    uint8_t buf[128];
    size_t n = al.serialize(buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);

    Allowlist copy;
    TEST_ASSERT_TRUE(copy.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT(2, copy.count());
    TEST_ASSERT_TRUE(copy.contains(0x22));

    buf[0] ^= 0xFF; // magic corrompido
    Allowlist bad;
    TEST_ASSERT_FALSE(bad.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT(0, bad.count());
}

// FarmLeaveTracker (Pairing.h): the gateway keeps asking a removed station to erase itself until it confirms, across
// reboots. Without this a station that was off during the removal keeps the farm config, and its button fallback goes on
// opening valves directly.
static void test_farmLeave_retriesWithBackoffUntilRemoved()
{
    FarmLeaveTracker t;
    TEST_ASSERT_EQUAL_HEX32(0, t.takeDue(0));
    t.add(0x11);
    TEST_ASSERT_EQUAL_HEX32(0x11, t.takeDue(1000)); // at once
    TEST_ASSERT_EQUAL_HEX32(0, t.takeDue(30999));
    TEST_ASSERT_EQUAL_HEX32(0x11, t.takeDue(31000)); // 30 s
    TEST_ASSERT_EQUAL_HEX32(0, t.takeDue(90999));
    TEST_ASSERT_EQUAL_HEX32(0x11, t.takeDue(91000)); // 60 s

    uint32_t now = 91000;
    for (int i = 0; i < 20; i++) { // the wait stops growing at 1 h: it never gives up
        now += FarmLeaveTracker::MAX_RETRY_MS;
        TEST_ASSERT_EQUAL_HEX32(0x11, t.takeDue(now));
    }
    TEST_ASSERT_EQUAL_HEX32(0, t.takeDue(now + FarmLeaveTracker::MAX_RETRY_MS - 1));

    TEST_ASSERT_TRUE(t.remove(0x11));
    TEST_ASSERT_FALSE(t.remove(0x11));
    TEST_ASSERT_EQUAL_HEX32(0, t.takeDue(now + 2 * FarmLeaveTracker::MAX_RETRY_MS));
}

static void test_farmLeave_retryAcrossMillisWrap()
{
    FarmLeaveTracker t;
    t.add(0x11);
    TEST_ASSERT_EQUAL_HEX32(0x11, t.takeDue(0xFFFFF000));
    TEST_ASSERT_EQUAL_HEX32(0, t.takeDue(0xFFFFF000 + 29999));
    TEST_ASSERT_EQUAL_HEX32(0x11, t.takeDue(0xFFFFF000 + 30000));
}

static void test_farmLeave_fullDropsOldestAndIgnoresDuplicates()
{
    FarmLeaveTracker t;
    t.add(0);
    TEST_ASSERT_EQUAL_UINT(0, t.count());
    for (uint32_t i = 1; i <= FarmLeaveTracker::MAX; i++)
        t.add(i);
    t.add(2);
    TEST_ASSERT_EQUAL_UINT(FarmLeaveTracker::MAX, t.count());
    TEST_ASSERT_TRUE(t.contains(1));
    t.add(100);
    TEST_ASSERT_EQUAL_UINT(FarmLeaveTracker::MAX, t.count());
    TEST_ASSERT_FALSE(t.contains(1));
    TEST_ASSERT_TRUE(t.contains(2));
    TEST_ASSERT_TRUE(t.contains(100));
}

static void test_farmLeave_survivesRebootAndRejectsGarbage()
{
    FarmLeaveTracker t;
    t.add(0x11);
    t.add(0x22);
    t.takeDue(1000);
    uint8_t buf[FarmLeaveTracker::SERIALIZED_MAX];
    TEST_ASSERT_EQUAL_UINT(0, t.serialize(buf, 13));
    size_t n = t.serialize(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT(14, n);

    FarmLeaveTracker copy;
    TEST_ASSERT_TRUE(copy.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT(2, copy.count());
    TEST_ASSERT_EQUAL_HEX32(0x11, copy.takeDue(5)); // after a reboot every request is due again
    TEST_ASSERT_EQUAL_HEX32(0x22, copy.takeDue(6));

    TEST_ASSERT_FALSE(copy.deserialize(buf, n - 1));
    TEST_ASSERT_EQUAL_UINT(0, copy.count());
    TEST_ASSERT_FALSE(copy.deserialize(buf, 0));
    buf[0] ^= 0xFF;
    TEST_ASSERT_FALSE(copy.deserialize(buf, n));
}

// FarmLeaveChallenge (Pairing.h): a station erases itself only for the number it drew itself. If this is relaxed, a leave
// message recorded off the air wipes the station after it was paired again.
static void test_farmLeave_challengeIsSingleUseAndExpires()
{
    FarmLeaveChallenge c;
    TEST_ASSERT_FALSE(c.confirm(0, 0)); // nothing issued
    TEST_ASSERT_EQUAL_HEX32(0xAB, c.issue(0xAB, 1000));
    TEST_ASSERT_EQUAL_HEX32(0xAB, c.issue(0xCD, 2000)); // repeated request: the answer may already be on its way
    TEST_ASSERT_FALSE(c.confirm(0xCD, 2000));
    TEST_ASSERT_TRUE(c.confirm(0xAB, 3000));
    TEST_ASSERT_FALSE(c.confirm(0xAB, 3000)); // replay

    TEST_ASSERT_EQUAL_HEX32(0xEF, c.issue(0xEF, 10000));
    TEST_ASSERT_FALSE(c.confirm(0xEF, 10000 + FarmLeaveChallenge::VALID_MS));
    TEST_ASSERT_EQUAL_HEX32(0x12, c.issue(0x12, 10000 + FarmLeaveChallenge::VALID_MS));

    FarmLeaveChallenge zero;
    TEST_ASSERT_NOT_EQUAL(0, zero.issue(0, 0)); // 0 means "none open"
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_station_windowLifecycleAndAnnounceCadence);
    RUN_TEST(test_station_grantOnlyInsideWindow);
    RUN_TEST(test_station_resetAllowsRepairAfterCommit);
    RUN_TEST(test_gateway_windowAndCooldown);
    RUN_TEST(test_gateway_windowForOneBoard);
    RUN_TEST(test_gateway_pendingTracking);
    RUN_TEST(test_allowlist_addRemoveContainsIdempotent);
    RUN_TEST(test_allowlist_fullRejects);
    RUN_TEST(test_allowlist_serializeRoundTripAndRejectsGarbage);
    RUN_TEST(test_farmLeave_retriesWithBackoffUntilRemoved);
    RUN_TEST(test_farmLeave_retryAcrossMillisWrap);
    RUN_TEST(test_farmLeave_fullDropsOldestAndIgnoresDuplicates);
    RUN_TEST(test_farmLeave_survivesRebootAndRejectsGarbage);
    RUN_TEST(test_farmLeave_challengeIsSingleUseAndExpires);
    exit(UNITY_END());
}

void loop() {}
