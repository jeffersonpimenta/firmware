#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/AuditLog.h"
#include "modules/irrigation/PortalApi.h"
#include <cstring>
#include <stdio.h>
#include <string.h>
#include <string>
#include <unity.h>

using namespace IrrigationWeb;

void setUp(void) {}
void tearDown(void) {}

static bool contains(const char *hay, const char *needle) { return strstr(hay, needle) != nullptr; }

static void test_buildNodeState_json()
{
    NodeStateCtx c = {};
    c.role = 0; // ESTACAO
    c.name = "Pasto Norte";
    c.boundGateway = 0x1234;
    c.configEpoch = 7;
    c.safeMode = false;
    c.numValves = 2;
    c.numGpos = 1;
    c.valveStates = 0x01;
    c.gpoStates = 0;
    c.vbatCentiV = 1250;
    c.flags = 0;
    c.apSecondsLeft = 540;
    c.gwHeardS = 90;
    c.gwSnrQuarterDb = -14;
    char buf[640];
    size_t n = buildNodeState(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"role\":0"));
    TEST_ASSERT_TRUE(contains(buf, "\"name\":\"Pasto Norte\""));
    TEST_ASSERT_TRUE(contains(buf, "\"boundGateway\":4660")); // 0x1234
    TEST_ASSERT_TRUE(contains(buf, "\"numGpos\":1"));
    TEST_ASSERT_TRUE(contains(buf, "\"valveStates\":1"));
    TEST_ASSERT_TRUE(contains(buf, "\"vbatCentiV\":1250"));
    TEST_ASSERT_TRUE(contains(buf, "\"apSecondsLeft\":540"));
    TEST_ASSERT_TRUE(contains(buf, "\"gwHeardS\":90"));
    TEST_ASSERT_TRUE(contains(buf, "\"gwSnrQuarterDb\":-14"));
    TEST_ASSERT_TRUE(contains(buf, "\"hasBle\":false"));
}

static void test_buildNodeState_truncationReturnsZero()
{
    NodeStateCtx c = {};
    c.name = "x";
    char buf[8];
    TEST_ASSERT_EQUAL_UINT(0, buildNodeState(c, buf, sizeof(buf)));
}

static void test_parsePulse_valid()
{
    PortalPulseReq p = {};
    ParseResult r = parsePulse("{\"valveId\":1,\"durationS\":10}", 28, p);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(1, p.valveId);
    TEST_ASSERT_EQUAL_UINT16(10, p.durationS);
}

static void test_parsePulse_rejectsBadValve()
{
    PortalPulseReq p = {};
    ParseResult r = parsePulse("{\"valveId\":9,\"durationS\":10}", 28, p);
    TEST_ASSERT_FALSE(r.ok);
}

static void test_parsePulse_rejectsBadDuration()
{
    PortalPulseReq p = {};
    ParseResult r = parsePulse("{\"valveId\":0,\"durationS\":0}", 27, p);
    TEST_ASSERT_FALSE(r.ok);
}

static void test_parseNetCommand_open()
{
    NetCommand c = {};
    ParseResult r = parseNetCommand("{\"kind\":\"open\",\"zoneId\":3,\"durationS\":300}", 41, c);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(3, c.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, c.action);
    TEST_ASSERT_EQUAL_UINT16(300, c.durationS);
}

static void test_parseNetCommand_close()
{
    NetCommand c = {};
    ParseResult r = parseNetCommand("{\"kind\":\"close\",\"zoneId\":3}", 27, c);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(0, c.action);
}

static void test_parseNetCommand_rejectsBadZone()
{
    NetCommand c = {};
    ParseResult r = parseNetCommand("{\"kind\":\"open\",\"zoneId\":0,\"durationS\":10}", 40, c);
    TEST_ASSERT_FALSE(r.ok);
}

static void test_buildRoster_gateway()
{
    ZoneTable zt;
    Zone z = {};
    z.id = 3;
    snprintf(z.name, sizeof(z.name), "Horta");
    z.node = 0xAA;
    zt.upsert(z);
    char buf[512];
    size_t n = buildRoster(&zt, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"id\":3"));
    TEST_ASSERT_TRUE(contains(buf, "\"name\":\"Horta\""));
}

static void test_buildRoster_stationEmpty()
{
    char buf[64];
    size_t n = buildRoster(nullptr, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL_STRING("[]", buf);
}

static void test_buildSensors_json()
{
    PortalSensorsCtx c = {};
    c.count = 2;
    c.items[0] = {0, 1, 1, 152}; // analógico, bar, 1,52
    c.items[1] = {1, 0, 0, 100}; // digital ativo
    char buf[256];
    size_t n = buildSensors(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"id\":0"));
    TEST_ASSERT_TRUE(contains(buf, "\"unidade\":\"bar\""));
    TEST_ASSERT_TRUE(contains(buf, "\"valor\":152"));
    TEST_ASSERT_TRUE(contains(buf, "\"tipo\":0"));
}

static void test_buildPortalLog_json()
{
    AuditRecord store[8];
    AuditLog log(store, 8);
    AuditRecord r1 = {};
    r1.tsSecs = 10;
    r1.origin = 4;
    r1.action = 0;
    r1.target = 1;
    r1.result = 0;
    AuditRecord r2 = {};
    r2.tsSecs = 20;
    r2.origin = 3;
    r2.action = 1;
    r2.target = 2;
    r2.result = 1;
    log.append(r1);
    log.append(r2);
    char buf[512];
    size_t n = buildPortalLog(log, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"ts\":20"));
    TEST_ASSERT_TRUE(contains(buf, "\"origem\":3"));
    // mais recente primeiro: ts=20 aparece ANTES de ts=10 no JSON
    const char *p20 = strstr(buf, "\"ts\":20");
    const char *p10 = strstr(buf, "\"ts\":10");
    TEST_ASSERT_NOT_NULL(p20);
    TEST_ASSERT_NOT_NULL(p10);
    TEST_ASSERT_TRUE(p20 < p10);
}

static void test_parseGpoReq_valid()
{
    PortalGpoReq g = {};
    const char *j = "{\"gpo\":1,\"action\":1,\"durationS\":0,\"confirm\":true}";
    ParseResult r = parseGpoReq(j, strlen(j), g);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(1, g.gpoId);
    TEST_ASSERT_EQUAL_UINT8(1, g.action);
    TEST_ASSERT_EQUAL_UINT16(0, g.durationS);
    TEST_ASSERT_TRUE(g.confirm);
}

static void test_parseGpoReq_confirmAbsentDefaultsFalse()
{
    PortalGpoReq g = {};
    const char *j = "{\"gpo\":0,\"action\":1,\"durationS\":60}";
    ParseResult r = parseGpoReq(j, strlen(j), g);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_FALSE(g.confirm);
}

static void test_parseGpoReq_rejectsBadGpo()
{
    PortalGpoReq g = {};
    const char *j = "{\"gpo\":5,\"action\":1,\"durationS\":0}";
    ParseResult r = parseGpoReq(j, strlen(j), g);
    TEST_ASSERT_FALSE(r.ok);
}

static void test_coords_roundtrip()
{
    PortalCoords c = {};
    const char *j = "{\"latE7\":-221234560,\"lonE7\":-476543210}";
    ParseResult r = parseCoords(j, strlen(j), c);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_INT32(-221234560, c.latE7);
    TEST_ASSERT_EQUAL_INT32(-476543210, c.lonE7);
    char buf[128];
    size_t n = buildCoords(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"latE7\":-221234560"));
}

static void test_parseCoords_rejectsOutOfRange()
{
    PortalCoords c = {};
    const char *j = "{\"latE7\":2000000000,\"lonE7\":0}";
    ParseResult r = parseCoords(j, strlen(j), c);
    TEST_ASSERT_FALSE(r.ok);
}

static void test_parseProvision_valid()
{
    ProvisionReq p = {};
    const char *j = "{\"role\":1,\"farmName\":\"Bela Vista\"}";
    ParseResult r = parseProvision(j, strlen(j), p);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(1, p.role);
    TEST_ASSERT_TRUE(p.hasFarmName);
    TEST_ASSERT_EQUAL_STRING("Bela Vista", p.farmName);
}

static void test_parseProvision_rejectsBadRole()
{
    ProvisionReq p = {};
    const char *j = "{\"role\":9}";
    ParseResult r = parseProvision(j, strlen(j), p);
    TEST_ASSERT_FALSE(r.ok);
}

static void test_parseProvision_farmNameOptional()
{
    ProvisionReq p = {};
    const char *j = "{\"role\":0}";
    ParseResult r = parseProvision(j, strlen(j), p);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(0, p.role);
    TEST_ASSERT_FALSE(p.hasFarmName);
}

static void test_buildNodeState_provisioned()
{
    NodeStateCtx c = {};
    c.name = "x";
    c.provisioned = true;
    char buf[512];
    size_t n = buildNodeState(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"provisioned\":true"));
}

static void test_buildNodeState_uptimeS()
{
    NodeStateCtx c = {};
    c.role = 2;
    c.name = "";
    c.uptimeS = 1234567;
    char buf[512];
    size_t n = buildNodeState(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"uptimeS\":1234567"));
}

static void test_buildNodeState_emits_clock()
{
    NodeStateCtx c = {};
    c.role = 0;
    c.name = "Est 1";
    c.nowEpoch = 1754500320;
    c.hasTime = true;
    char buf[512];
    size_t n = buildNodeState(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"nowEpoch\":1754500320"));
    TEST_ASSERT_TRUE(contains(buf, "\"hasTime\":true"));
}

static void test_buildLink_serializa()
{
    IrrigationWeb::LinkCtx ctx;
    ctx.snrQuarterDb = 33;
    ctx.rssiDbm = -72;
    ctx.histCount = 3;
    ctx.hist[0] = 40; ctx.hist[1] = 60; ctx.hist[2] = 80;
    ctx.neighborCount = 1;
    ctx.neighbors[0].node = 0xA1B2C3D4u;
    ctx.neighbors[0].snrQuarterDb = 33;
    ctx.neighbors[0].hops = 1;
    strncpy(ctx.neighbors[0].name, "GW", sizeof(ctx.neighbors[0].name) - 1);
    char buf[1024];
    size_t n = IrrigationWeb::buildLink(ctx, buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    std::string s(buf, n);
    TEST_ASSERT_TRUE(s.find("\"snrQuarterDb\":33") != std::string::npos);
    TEST_ASSERT_TRUE(s.find("\"rssiDbm\":-72") != std::string::npos);
    TEST_ASSERT_TRUE(s.find("\"history\":[40,60,80]") != std::string::npos);
    TEST_ASSERT_TRUE(s.find("2712847316") != std::string::npos); // 0xA1B2C3D4
    TEST_ASSERT_TRUE(s.find("\"hops\":1") != std::string::npos);
    TEST_ASSERT_TRUE(s.find("\"name\":\"GW\"") != std::string::npos);
}

static void test_buildWifiStatus_connected()
{
    WifiStatusCtx c = {};
    c.enabled = true; c.staUp = true;
    strcpy(c.connectedSsid, "Fazenda_Escritorio");
    strcpy(c.ip, "192.168.0.42");
    char buf[128];
    size_t n = buildWifiStatus(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"enabled\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"staUp\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"connectedSsid\":\"Fazenda_Escritorio\""));
    TEST_ASSERT_TRUE(contains(buf, "\"ip\":\"192.168.0.42\""));
}
static void test_buildWifiStatus_disconnected()
{
    WifiStatusCtx c = {};
    char buf[128];
    size_t n = buildWifiStatus(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"enabled\":false"));
    TEST_ASSERT_TRUE(contains(buf, "\"staUp\":false"));
    TEST_ASSERT_TRUE(contains(buf, "\"connectedSsid\":\"\""));
}
static void test_buildWifiScan_list()
{
    WifiScanCtx c = {};
    c.count = 2;
    strcpy(c.items[0].ssid, "Fazenda_Escritorio"); c.items[0].rssi = -48; c.items[0].secure = true;
    strcpy(c.items[1].ssid, "Aberta");             c.items[1].rssi = -70; c.items[1].secure = false;
    char buf[512];
    size_t n = buildWifiScan(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"scanning\":false"));
    TEST_ASSERT_TRUE(contains(buf, "\"ssid\":\"Fazenda_Escritorio\""));
    TEST_ASSERT_TRUE(contains(buf, "\"rssi\":-48"));
    TEST_ASSERT_TRUE(contains(buf, "\"secure\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"secure\":false"));
    TEST_ASSERT_TRUE(contains(buf, "\"ssid\":\"Aberta\""));
}
static void test_buildWifiScan_scanning()
{
    WifiScanCtx c = {};
    c.scanning = true;
    char buf[128];
    size_t n = buildWifiScan(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"scanning\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"networks\":[]"));
}
static void test_parseWifiConnect_valid()
{
    WifiConnectReq p = {};
    const char *j = "{\"ssid\":\"Fazenda\",\"psk\":\"segredo123\"}";
    ParseResult r = parseWifiConnect(j, strlen(j), p);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_STRING("Fazenda", p.ssid);
    TEST_ASSERT_EQUAL_STRING("segredo123", p.psk);
}
static void test_parseWifiConnect_openNetwork()
{
    WifiConnectReq p = {};
    const char *j = "{\"ssid\":\"Aberta\",\"psk\":\"\"}";
    ParseResult r = parseWifiConnect(j, strlen(j), p);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_STRING("", p.psk);
}
static void test_parseWifiConnect_rejectsEmptySsid()
{
    WifiConnectReq p = {};
    const char *j = "{\"ssid\":\"\",\"psk\":\"segredo123\"}";
    ParseResult r = parseWifiConnect(j, strlen(j), p);
    TEST_ASSERT_FALSE(r.ok);
}
static void test_parseWifiConnect_rejectsShortPsk()
{
    WifiConnectReq p = {};
    const char *j = "{\"ssid\":\"Fazenda\",\"psk\":\"curta\"}";
    ParseResult r = parseWifiConnect(j, strlen(j), p);
    TEST_ASSERT_FALSE(r.ok);
}
static void test_buildWifiConnect_connecting()
{
    WifiConnectCtx c = {};
    c.state = WifiConnectState::Connecting;
    strcpy(c.ssid, "Fazenda");
    char buf[128];
    size_t n = buildWifiConnect(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"state\":\"connecting\""));
    TEST_ASSERT_TRUE(contains(buf, "\"ssid\":\"Fazenda\""));
}
static void test_buildWifiConnect_error()
{
    WifiConnectCtx c = {};
    c.state = WifiConnectState::Error;
    strcpy(c.ssid, "Fazenda");
    strcpy(c.error, "Senha incorreta.");
    char buf[128];
    size_t n = buildWifiConnect(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"state\":\"error\""));
    TEST_ASSERT_TRUE(contains(buf, "\"error\":\"Senha incorreta.\""));
}
static void test_buildWifiConnect_success()
{
    WifiConnectCtx c = {};
    c.state = WifiConnectState::Success;
    strcpy(c.ssid, "Fazenda");
    char buf[128];
    size_t n = buildWifiConnect(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"state\":\"success\""));
}
// Guards POST /wifi/connect followed by an immediate poll: while the gateway is still on the old network the
// UI must not be told the new one connected, and it must always get an end state.
static WifiAttempt runningAttempt()
{
    WifiAttempt a;
    a.enabled = true;
    a.canReconnect = true;
    return a;
}
static WifiConnectCtx progressOf(const WifiAttempt &a)
{
    WifiConnectCtx c = {};
    wifiConnectProgress(a, c);
    return c;
}
static void test_wifiConnectProgress_old_link_is_not_success()
{
    WifiAttempt a = runningAttempt();
    a.connected = true; // old network, reconnect not started
    TEST_ASSERT_TRUE(progressOf(a).state == WifiConnectState::Connecting);
    a.ssidMatches = true; // same SSID with a new password: still the old link
    TEST_ASSERT_TRUE(progressOf(a).state == WifiConnectState::Connecting);
    a.begun = true;
    a.ssidMatches = false;
    TEST_ASSERT_TRUE(progressOf(a).state == WifiConnectState::Connecting);
}
static void test_wifiConnectProgress_success_wins_over_earlier_failure()
{
    WifiAttempt a = runningAttempt();
    a.begun = a.connected = a.ssidMatches = true;
    a.timedOut = true;
    a.failure = "Rede nao encontrada."; // the client keeps retrying and may still get in
    WifiConnectCtx c = progressOf(a);
    TEST_ASSERT_TRUE(c.state == WifiConnectState::Success);
    TEST_ASSERT_EQUAL_STRING("", c.error);
}
static void test_wifiConnectProgress_always_ends()
{
    WifiAttempt a = runningAttempt();
    TEST_ASSERT_TRUE(progressOf(a).state == WifiConnectState::Connecting);
    a.timedOut = true;
    TEST_ASSERT_TRUE(progressOf(a).state == WifiConnectState::Error);
    a.failure = "Senha incorreta."; // the specific cause beats the timeout text
    TEST_ASSERT_EQUAL_STRING("Senha incorreta.", progressOf(a).error);

    a = runningAttempt();
    a.enabled = false; // forgotten or switched off mid-attempt
    TEST_ASSERT_EQUAL_STRING("Wi-Fi desativado.", progressOf(a).error);

    a = runningAttempt();
    a.canReconnect = false; // nothing will retry before a reboot
    WifiConnectCtx c = progressOf(a);
    TEST_ASSERT_TRUE(c.state == WifiConnectState::Restart); // saved, not a failure
    TEST_ASSERT_EQUAL_STRING("", c.error);
    char buf[160];
    TEST_ASSERT_TRUE(buildWifiConnect(c, buf, sizeof(buf)) > 0);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state\":\"restart\""));
}
static void test_wifiAttemptFailure_ignores_previous_attempt()
{
    TEST_ASSERT_NULL(wifiAttemptFailure(201, false, false)); // before begin() can have run
    TEST_ASSERT_NULL(wifiAttemptFailure(15, true, true));    // between disconnect and begin()
}
static void test_wifiAttemptFailure_maps_definitive_reasons()
{
    TEST_ASSERT_EQUAL_STRING("Rede nao encontrada.", wifiAttemptFailure(201, false, true));
    TEST_ASSERT_EQUAL_STRING("Senha incorreta.", wifiAttemptFailure(15, false, true));
    TEST_ASSERT_EQUAL_STRING("Senha incorreta.", wifiAttemptFailure(202, false, true));
    TEST_ASSERT_EQUAL_STRING("Senha incorreta.", wifiAttemptFailure(204, false, true));
    TEST_ASSERT_NULL(wifiAttemptFailure(8, false, true)); // ASSOC_LEAVE: our own disconnect
    TEST_ASSERT_NULL(wifiAttemptFailure(2, false, true)); // AUTH_EXPIRE: transient, retried
}
static void test_parseWifiToggle_true()
{
    WifiToggleReq t = {};
    const char *j = "{\"enabled\":true}";
    ParseResult r = parseWifiToggle(j, strlen(j), t);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_TRUE(t.enabled);
}
static void test_parseWifiToggle_rejectsMissing()
{
    WifiToggleReq t = {};
    const char *j = "{}";
    ParseResult r = parseWifiToggle(j, strlen(j), t);
    TEST_ASSERT_FALSE(r.ok);
}
static void test_buildWifiScan_truncationReturnsZero()
{
    WifiScanCtx c = {};
    c.count = 16;
    for (uint8_t i = 0; i < 16; i++) {
        strcpy(c.items[i].ssid, "RedeLongaParaEstourarBuffer"); // 27 chars (cabe em ssid[33])
        c.items[i].rssi = -55;
        c.items[i].secure = true;
    }
    char buf[64]; // pequeno de propósito
    TEST_ASSERT_EQUAL_UINT(0, buildWifiScan(c, buf, sizeof(buf)));
}
static void test_parseWifiConnect_missingPskKey()
{
    WifiConnectReq p = {};
    const char *j = "{\"ssid\":\"Aberta\"}";
    ParseResult r = parseWifiConnect(j, strlen(j), p);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_STRING("", p.psk);
}

static void test_otaArmAllowed_gate()
{
    TEST_ASSERT_TRUE(otaArmAllowed(false, false, false)); // livre
    TEST_ASSERT_FALSE(otaArmAllowed(true, false, false)); // valvula aberta
    TEST_ASSERT_FALSE(otaArmAllowed(false, true, false)); // gpo ligado
    TEST_ASSERT_FALSE(otaArmAllowed(false, false, true)); // grupo/scheduler ativo
}

static void test_parseOtaArm_optional_hash()
{
    OtaArmReq a = {};
    const char *no = "{}";
    ParseResult pr = parseOtaArm(no, strlen(no), a);
    TEST_ASSERT_TRUE(pr.ok);
    TEST_ASSERT_FALSE(a.hasHash);

    OtaArmReq b = {};
    const char *yes = "{\"hash\":\"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\"}";
    ParseResult pr2 = parseOtaArm(yes, strlen(yes), b);
    TEST_ASSERT_TRUE(pr2.ok);
    TEST_ASSERT_TRUE(b.hasHash);
    TEST_ASSERT_EQUAL_UINT8(0x00, b.hash[0]);
    TEST_ASSERT_EQUAL_UINT8(0x11, b.hash[1]);
    TEST_ASSERT_EQUAL_UINT8(0xff, b.hash[31]);

    OtaArmReq c = {};
    const char *bad = "{\"hash\":\"xyz\"}";
    ParseResult pr3 = parseOtaArm(bad, strlen(bad), c);
    TEST_ASSERT_FALSE(pr3.ok);
}

static void test_buildOtaStatus_json()
{
    OtaStatusCtx c = {};
    c.fwVersion = "2.5.0.irrig";
    c.loaderPresent = true;
    c.loaderBle = true;
    c.cycleActive = false;
    char buf[256];
    size_t n = buildOtaStatus(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"fwVersion\":\"2.5.0.irrig\""));
    TEST_ASSERT_TRUE(contains(buf, "\"loaderPresent\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"loaderBle\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"cycleActive\":false"));
    TEST_ASSERT_TRUE(contains(buf, "\"canArm\":true"));

    OtaStatusCtx c2 = c;
    c2.cycleActive = true;
    char buf2[256];
    buildOtaStatus(c2, buf2, sizeof(buf2));
    TEST_ASSERT_TRUE(contains(buf2, "\"canArm\":false"));
}

static void test_buildNodeState_valve_remaining()
{
    NodeStateCtx c = {};
    c.numValves = 3;
    c.valveStates = 0b010;
    c.valveRemainS[1] = 9;
    c.valveRemainS[3] = 7; // beyond numValves: not sent
    char buf[512];
    TEST_ASSERT_GREATER_THAN(0, buildNodeState(c, buf, sizeof(buf)));
    TEST_ASSERT_TRUE(contains(buf, "\"valveRemainS\":[0,9,0]"));
}

// hNode builds on a 512-byte stack buffer; the name is the 4-character short name.
static void test_buildNodeState_worst_case_fits_handler_buffer()
{
    NodeStateCtx c = {};
    c.role = c.numGpos = c.valveStates = c.gpoStates = c.flags = 0xFF;
    c.numValves = 8;
    c.name = "\"\"\"\"";
    c.boundGateway = c.configEpoch = c.apSecondsLeft = c.uptimeS = c.nowEpoch = 0xFFFFFFFF;
    c.vbatCentiV = c.vpanelCentiV = 0xFFFF;
    for (auto &s : c.valveRemainS)
        s = 0xFFFF;
    char buf[512];
    TEST_ASSERT_GREATER_THAN(0, buildNodeState(c, buf, sizeof(buf)));
}

static void test_parseValveClose()
{
    uint8_t id = 0xFF;
    const char *ok = "{\"valveId\":0}", *last = "{\"valveId\":7}", *high = "{\"valveId\":8}", *none = "{}";
    TEST_ASSERT_TRUE(parseValveClose(ok, strlen(ok), id).ok);
    TEST_ASSERT_EQUAL_UINT8(0, id);
    TEST_ASSERT_TRUE(parseValveClose(last, strlen(last), id).ok);
    TEST_ASSERT_EQUAL_UINT8(7, id);
    TEST_ASSERT_FALSE(parseValveClose(high, strlen(high), id).ok);
    TEST_ASSERT_FALSE(parseValveClose(none, strlen(none), id).ok);
    TEST_ASSERT_EQUAL_UINT8(7, id);
}

static void test_parseProvision_long_farm_name_is_cut_between_characters()
{
    ProvisionReq p = {};
    const char *j = "{\"role\":1,\"farmName\":\"Fazenda Nossa Senhora São João\"}";
    TEST_ASSERT_TRUE(parseProvision(j, strlen(j), p).ok);
    TEST_ASSERT_TRUE(p.hasFarmName);
    TEST_ASSERT_EQUAL_STRING("Fazenda Nossa Senhora S", p.farmName); // 23 bytes, and the next character does not fit
}

static void test_parseOwnName_limitsAndRejects()
{
    char name[16];
    const char *ok = "{\"nome\":\"Horta S\u00e3o\"}";
    TEST_ASSERT_TRUE(parseOwnName(ok, strlen(ok), name, sizeof(name)).ok);
    TEST_ASSERT_EQUAL_STRING("Horta S\u00e3o", name);
    const char *longName = "{\"nome\":\"12345678901234\u00e3\"}"; // the accent does not fit whole
    TEST_ASSERT_TRUE(parseOwnName(longName, strlen(longName), name, sizeof(name)).ok);
    TEST_ASSERT_EQUAL_STRING("12345678901234", name);
    for (const char *bad : {"{}", "{\"nome\":\"\"}"})
        TEST_ASSERT_FALSE_MESSAGE(parseOwnName(bad, strlen(bad), name, sizeof(name)).ok, bad);
}

void setup()
{
    UNITY_BEGIN();
    RUN_TEST(test_parseOwnName_limitsAndRejects);
    RUN_TEST(test_buildNodeState_json);
    RUN_TEST(test_buildNodeState_truncationReturnsZero);
    RUN_TEST(test_parsePulse_valid);
    RUN_TEST(test_parsePulse_rejectsBadValve);
    RUN_TEST(test_parsePulse_rejectsBadDuration);
    RUN_TEST(test_parseNetCommand_open);
    RUN_TEST(test_parseNetCommand_close);
    RUN_TEST(test_parseNetCommand_rejectsBadZone);
    RUN_TEST(test_buildRoster_gateway);
    RUN_TEST(test_buildRoster_stationEmpty);
    RUN_TEST(test_buildSensors_json);
    RUN_TEST(test_buildPortalLog_json);
    RUN_TEST(test_parseGpoReq_valid);
    RUN_TEST(test_parseGpoReq_confirmAbsentDefaultsFalse);
    RUN_TEST(test_parseGpoReq_rejectsBadGpo);
    RUN_TEST(test_coords_roundtrip);
    RUN_TEST(test_parseCoords_rejectsOutOfRange);
    RUN_TEST(test_parseProvision_valid);
    RUN_TEST(test_parseProvision_rejectsBadRole);
    RUN_TEST(test_parseProvision_farmNameOptional);
    RUN_TEST(test_buildNodeState_provisioned);
    RUN_TEST(test_buildNodeState_uptimeS);
    RUN_TEST(test_buildNodeState_emits_clock);
    RUN_TEST(test_buildLink_serializa);
    RUN_TEST(test_buildWifiStatus_connected);
    RUN_TEST(test_buildWifiStatus_disconnected);
    RUN_TEST(test_buildWifiScan_list);
    RUN_TEST(test_buildWifiScan_scanning);
    RUN_TEST(test_parseWifiConnect_valid);
    RUN_TEST(test_parseWifiConnect_openNetwork);
    RUN_TEST(test_parseWifiConnect_rejectsEmptySsid);
    RUN_TEST(test_parseWifiConnect_rejectsShortPsk);
    RUN_TEST(test_buildWifiConnect_connecting);
    RUN_TEST(test_buildWifiConnect_error);
    RUN_TEST(test_buildWifiConnect_success);
    RUN_TEST(test_wifiConnectProgress_old_link_is_not_success);
    RUN_TEST(test_wifiConnectProgress_success_wins_over_earlier_failure);
    RUN_TEST(test_wifiConnectProgress_always_ends);
    RUN_TEST(test_wifiAttemptFailure_ignores_previous_attempt);
    RUN_TEST(test_wifiAttemptFailure_maps_definitive_reasons);
    RUN_TEST(test_parseWifiToggle_true);
    RUN_TEST(test_parseWifiToggle_rejectsMissing);
    RUN_TEST(test_buildWifiScan_truncationReturnsZero);
    RUN_TEST(test_parseWifiConnect_missingPskKey);
    RUN_TEST(test_otaArmAllowed_gate);
    RUN_TEST(test_parseOtaArm_optional_hash);
    RUN_TEST(test_buildOtaStatus_json);
    RUN_TEST(test_buildNodeState_valve_remaining);
    RUN_TEST(test_buildNodeState_worst_case_fits_handler_buffer);
    RUN_TEST(test_parseValveClose);
    RUN_TEST(test_parseProvision_long_farm_name_is_cut_between_characters);
    UNITY_END();
}

void loop() {}
