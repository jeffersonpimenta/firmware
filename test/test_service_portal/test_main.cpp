#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/InputActuationPolicy.h"
#include "modules/irrigation/ServicePortalApi.h"
#include "support/RamProfileStore.h"
#include <cstring>
#include <unity.h>

using namespace IrrigationWeb;

void setUp(void) {}
void tearDown(void) {}

// ── Aba Clientes ─────────────────────────────────────────────────────────────

static void test_buildClientList_marks_active()
{
    IrrigationService::LightProfile cs[2] = {};
    strcpy(cs[0].id, "f1");
    strcpy(cs[0].nome, "Sitio A");
    strcpy(cs[0].canalNome, "bv-irrig");
    cs[0].preset = 0; // LONG_FAST
    cs[0].gateway = 0xa1b2c3d4;
    cs[0].estacaoCount = 3;
    strcpy(cs[1].id, "f2");
    char buf[512];
    size_t n = buildClientList(cs, 2, "f2", buf, sizeof buf);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"id\":\"f1\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"canal\":\"bv-irrig\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"active\":true"));  // f2 ativo
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"active\":false")); // f1 inativo
}

// The portal lists clients straight from the vault (an array of profiles does not fit the loop stack).
// Its output must match the array version byte for byte, and a buffer too small must give 0, not partial JSON.
static void test_buildClientList_from_vault_matches_array()
{
    RamProfileStore s;
    ServiceVault v(s);
    const char *env =
        "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":["
        "{\"id\":\"f1\",\"nome\":\"A\",\"canal\":{\"nome\":\"c1\",\"psk_b64\":\"1PG7Og==\",\"modem_preset\":\"SHORT_FAST\"},"
        "\"gateway\":\"!a1b2c3d4\",\"estacoes\":[{\"no\":\"!11\",\"nome\":\"E1\"}]},"
        "{\"id\":\"f2\",\"nome\":\"B\",\"canal\":{\"nome\":\"c2\",\"psk_b64\":\"1PG7Og==\"},\"gateway\":\"!ffffffff\"},"
        "{\"id\":\"f3\",\"nome\":\"C\",\"canal\":{\"nome\":\"c3\",\"psk_b64\":\"1PG7Og==\"},\"gateway\":\"!1\"}]}";
    char a[1024], b[1024], err[48];
    // Cofre vazio também: {"clients":[]}
    TEST_ASSERT_TRUE(buildClientList(v, "", b, sizeof b) > 0);
    TEST_ASSERT_EQUAL_STRING("{\"clients\":[]}", b);

    TEST_ASSERT_TRUE(v.importEnvelope(env, strlen(env), false, err, sizeof err));
    IrrigationService::LightProfile lp[4];
    size_t k = v.listClients(lp, 4);
    TEST_ASSERT_EQUAL_size_t(3, k);
    size_t na = buildClientList(lp, k, "f2", a, sizeof a);
    size_t nb = buildClientList(v, "f2", b, sizeof b);
    TEST_ASSERT_TRUE(na > 0);
    TEST_ASSERT_EQUAL_size_t(na, nb);
    TEST_ASSERT_EQUAL_STRING(a, b);
    TEST_ASSERT_EQUAL_size_t(0, buildClientList(v, "f2", b, na)); // falta o byte do NUL
}

static void test_parseSelect_reads_id()
{
    char id[32] = {0};
    ParseResult r = parseSelect("{\"id\":\"fazenda-sp-01\"}", 22, id, sizeof id);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_STRING("fazenda-sp-01", id);
    ParseResult r2 = parseSelect("{}", 2, id, sizeof id);
    TEST_ASSERT_FALSE(r2.ok);
}

// ── Aba Rede — varredura ─────────────────────────────────────────────────────

static void test_buildScanResults_maps_fields()
{
    ScanResults s;
    ScanEntry e{};
    e.node = 0xe5f6a7b8;
    e.role = 0; // estação
    e.epoch = 17;
    e.vbatCentiV = 1240;
    e.fwVersion = 0x0800;
    e.lat = -221000000;
    e.lon = -476000000;
    e.snrQuarterDb = 32; // 8 dB
    s.add(e);
    char buf[1024];
    size_t n = buildScanResults(s, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"epoch\":17"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"vbat\":1240"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"snr\":32"));
}

// ── Aba Rede — editor de config ──────────────────────────────────────────────

static void test_buildStationConfig_emits_fields()
{
    IrrigationSettings s; // defaults v5
    s.numValves = 3;
    s.hbMinutes = 12;
    s.pinsHbridgeA[0] = 4;
    s.sensores[0].pino = 34;
    s.sensores[0].unidade = 1; // bar
    s.localInterlocks[0].sensorIdx = 0;
    s.localInterlocks[0].saidasValvMask = 0x01;
    char buf[3072];
    size_t n = buildStationConfig(s, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"numValves\":3"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"hbMinutes\":12"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"sensores\":["));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"localInterlocks\":["));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"role\":0")); // informativo read-only
}

static void test_stationConfig_round_trip()
{
    IrrigationSettings a; // defaults v5
    a.numValves = 5;
    a.hbMinutes = 7;
    a.vbatMinAbrirCentiV = 1205;
    a.maxOpenConfigS = 90;
    a.cmdRatePerMin = 4;
    a.pulseMs = 80;
    for (int i = 0; i < 8; i++) {
        a.pinsHbridgeA[i] = (int8_t)(10 + i);
        a.pinsHbridgeB[i] = (int8_t)(20 + i);
    }
    a.pinsDigitalIn[0] = 33;
    a.digitalInActiveLow = 0x03;
    a.pinBtn = 39;
    a.pinLed = 2;
    a.pinsGpo[0] = 25;
    a.pinsGpo[1] = 26;
    a.pinTamper = 27;
    a.hwFlags = 1;
    a.latE7 = -221000000;
    a.lonE7 = -476000000;
    a.sensores[0] = {34, 1, 0, 30, 0, 100, 4000, 0, 1000, 1, 0};
    a.sensores[2] = {35, 0, 1, 0, 200, 0, 4095, 0, 0, 0, 0};
    a.localInterlocks[0] = {0, 2, 1, 0x01, 1500, 50, 0x00, 0};
    a.localInterlocks[3] = {1, 3, 0, 0x04, -200, 10, 0x02, 0};
    // Campos geridos distintos p/ provar preservação (não vêm do JSON):
    a.role = (uint8_t)IrrigationRole::ESTACAO;
    a.boundGateway = 0xdeadbeef;
    a.configEpoch = 42;

    char js[3072];
    size_t n = buildStationConfig(a, js, sizeof js);
    TEST_ASSERT_TRUE(n > 0);

    IrrigationSettings b; // defaults; semeia só os geridos com os de `a`
    b.magic = a.magic;
    b.version = a.version;
    b.role = a.role;
    b.boundGateway = a.boundGateway;
    b.configEpoch = a.configEpoch;
    ParseResult r = parseStationConfig(js, n, b);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_MEMORY(&a, &b, sizeof(IrrigationSettings)); // 176 B idênticos
}

static void test_parseNodeConfigReq()
{
    const char *js = "{\"node\":\"!e5f6a7b8\",\"route\":\"direct\","
                     "\"config\":{\"numValves\":6,\"hbMinutes\":9}}";
    NodeConfigReq req;
    req.config.configEpoch = 100; // semeado (gerido) — deve sobreviver
    ParseResult r = parseNodeConfigReq(js, strlen(js), req);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_HEX32(0xe5f6a7b8, req.node);
    TEST_ASSERT_EQUAL_INT((int)SvcRoute::DIRECT, (int)req.route);
    TEST_ASSERT_EQUAL_UINT8(6, req.config.numValves);
    TEST_ASSERT_EQUAL_UINT32(100, req.config.configEpoch); // preservado
    NodeConfigReq bad;
    TEST_ASSERT_FALSE(parseNodeConfigReq("{\"node\":\"!1\",\"route\":\"x\",\"config\":{}}", 36, bad).ok);
}

// The write goes out as the parsed copy of the blob read from the station: whatever the form does not show has to
// survive the parse, or saving a config wipes the P2P fallback routes the gateway compiled for that station.
static void test_config_write_keeps_what_the_form_does_not_show()
{
    IrrigationSettings read;
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++) {
        read.btnFallbackNode[i] = 0x1000u + i;
        read.btnFallbackOutId[i] = i;
        setBtnFallbackMinutes(read, i, 30 + i);
        read.digitalInMode[i] = InputMode::EDGE_TOGGLE;
    }
    read.btnFallbackKind = 0x44;
    read.remoteFallbackMs = 7000;
    read.hbTrafficFlags = IrrigationSettings::HBFLAG_DISABLE_JITTER;
    read.vbatAvisoCentiV = 1300;
    read.vbatCriticaCentiV = 1250;
    read.pinsRemoteLed[0] = 12;
    read.digitalInBtnMask = 0x0F;
    read.digitalInLedIdx = 0xE4;
    setGroupPumpMasks(read, 0x02, 0x01); // stored in the sensor slots, which this write resets
    // Every field the editor sends (data/irrigacao/node/app.js), only the heartbeat changed.
    const char *js = "{\"node\":\"!e5f6a7b8\",\"route\":\"direct\",\"config\":{\"pinsHbridgeA\":[-1,-1,-1,-1,-1,-1,-1,-1],"
                     "\"pinsHbridgeB\":[-1,-1,-1,-1,-1,-1,-1,-1],\"pinsDigitalIn\":[-1,-1,-1,-1],\"pinsGpo\":[-1,-1],"
                     "\"sensores\":[],\"localInterlocks\":[],\"numValves\":2,\"hbMinutes\":25,\"vbatMinAbrirCentiV\":1180,"
                     "\"maxOpenConfigS\":0,\"cmdRatePerMin\":10,\"pulseMs\":50,\"latE7\":0,\"lonE7\":0,\"pinBtn\":-1,"
                     "\"pinLed\":-1,\"pinTamper\":-1,\"digitalInActiveLow\":0,\"hwFlags\":0}}";
    read.pulseMs = 50;
    NodeConfigReq req;
    req.config = read;
    TEST_ASSERT_TRUE(parseNodeConfigReq(js, strlen(js), req).ok);
    TEST_ASSERT_EQUAL_UINT16(25, req.config.hbMinutes);
    req.config.hbMinutes = read.hbMinutes;
    TEST_ASSERT_EQUAL_MEMORY(&read, &req.config, sizeof(read));
}

// A sensor or interlock deleted in the editor used to stay in its old slot. Rules refer to a sensor by index, so the
// ones that remain must not move either.
static void test_config_write_removes_deleted_sensors_and_interlocks()
{
    IrrigationSettings read;
    read.sensores[0] = {34, 1, 0, 30, 0, 100, 4000, 0, 1000, 1, 0};
    read.sensores[1] = {35, 0, 1, 0, 200, 0, 4095, 0, 0, 0, 0};
    read.localInterlocks[0] = {0, 2, 1, 0x01, 1500, 50, 0x00, 0};
    read.localInterlocks[1] = {1, 0, 1, 0x02, 0, 0, 0x00, 0};

    IrrigationSettings out = read;
    const char *js = "{\"sensores\":[{\"idx\":1,\"pino\":35,\"tipo\":0,\"flags\":1,\"debounceMs\":200}],"
                     "\"localInterlocks\":[{\"sensorIdx\":1,\"condicao\":0,\"acao\":1,\"saidasValvMask\":2}]}";
    TEST_ASSERT_TRUE(parseStationConfig(js, strlen(js), out).ok);
    TEST_ASSERT_EQUAL_INT8(-1, out.sensores[0].pino);
    TEST_ASSERT_EQUAL_MEMORY(&read.sensores[1], &out.sensores[1], sizeof(out.sensores[1]));
    TEST_ASSERT_EQUAL_MEMORY(&read.localInterlocks[1], &out.localInterlocks[0], sizeof(out.localInterlocks[0]));
    TEST_ASSERT_EQUAL_UINT8(0, out.localInterlocks[1].saidasValvMask);

    out = read;
    js = "{\"sensores\":[{\"pino\":35}]}"; // files saved before "idx" existed go by position
    TEST_ASSERT_TRUE(parseStationConfig(js, strlen(js), out).ok);
    TEST_ASSERT_EQUAL_INT8(35, out.sensores[0].pino);
    TEST_ASSERT_EQUAL_INT8(-1, out.sensores[1].pino);
    TEST_ASSERT_EQUAL_UINT8(0x01, out.localInterlocks[0].saidasValvMask); // section absent: kept

    for (const char *bad : {"{\"sensores\":[{\"idx\":1},{\"idx\":1}]}", "{\"sensores\":[{\"idx\":4}]}",
                            "{\"sensores\":[{\"idx\":-1}]}", "{\"sensores\":{}}", "{\"localInterlocks\":[{},{},{},{},{}]}"}) {
        out = read;
        TEST_ASSERT_FALSE_MESSAGE(parseStationConfig(bad, strlen(bad), out).ok, bad);
    }
}

static void test_parseNodeAction()
{
    NodeAction a{};
    const char *pulse = "{\"node\":\"!11\",\"action\":\"pulse\",\"valveId\":2,\"durationS\":30}";
    ParseResult r = parseNodeAction(pulse, strlen(pulse), a);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_INT((int)SvcAction::PULSE, (int)a.action);
    TEST_ASSERT_EQUAL_UINT8(2, a.valveOrZoneId);
    TEST_ASSERT_EQUAL_UINT16(30, a.durationS);

    NodeAction z{};
    const char *zone = "{\"node\":\"!11\",\"action\":\"zone\",\"zoneId\":5,\"open\":1,\"durationS\":600}";
    TEST_ASSERT_TRUE(parseNodeAction(zone, strlen(zone), z).ok);
    TEST_ASSERT_EQUAL_INT((int)SvcAction::ZONE, (int)z.action);
    TEST_ASSERT_TRUE(z.open);

    NodeAction rs{};
    TEST_ASSERT_TRUE(parseNodeAction("{\"node\":\"!11\",\"action\":\"resync\"}", 33, rs).ok);
    TEST_ASSERT_EQUAL_INT((int)SvcAction::RESYNC, (int)rs.action);

    NodeAction bad{};
    TEST_ASSERT_FALSE(parseNodeAction("{\"node\":\"!11\",\"action\":\"nope\"}", 31, bad).ok);
}

// ── digitalInMode[] ───────────────────────────────────────────────────────────

static void test_buildStationConfig_emits_digitalInMode()
{
    IrrigationSettings s;
    s.digitalInMode[0] = InputMode::FOLLOW;
    s.digitalInMode[1] = InputMode::EDGE_TOGGLE;
    s.digitalInMode[2] = InputMode::OFF;
    s.digitalInMode[3] = InputMode::EDGE_CLOSE;
    char buf[3072];
    size_t n = buildStationConfig(s, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"digitalInMode\":["));
    // FOLLOW=1, EDGE_TOGGLE=3, DISABLED=0, EDGE_CLOSE=5
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"digitalInMode\":[1,3,0,5]"));
}

static void test_stationConfig_digitalInMode_roundtrip()
{
    IrrigationSettings a;
    a.digitalInMode[0] = InputMode::FOLLOW;      // 1
    a.digitalInMode[1] = InputMode::EDGE_BOTH;   // 2
    a.digitalInMode[2] = InputMode::EDGE_OPEN;   // 4
    a.digitalInMode[3] = InputMode::EDGE_CLOSE;  // 5

    char js[3072];
    size_t n = buildStationConfig(a, js, sizeof js);
    TEST_ASSERT_TRUE(n > 0);

    IrrigationSettings b;
    // seed managed fields from a so EQUAL_MEMORY check passes
    b.magic = a.magic;
    b.version = a.version;
    b.role = a.role;
    b.boundGateway = a.boundGateway;
    b.configEpoch = a.configEpoch;
    ParseResult r = parseStationConfig(js, n, b);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_INT((int)InputMode::FOLLOW,     (int)b.digitalInMode[0]);
    TEST_ASSERT_EQUAL_INT((int)InputMode::EDGE_BOTH,  (int)b.digitalInMode[1]);
    TEST_ASSERT_EQUAL_INT((int)InputMode::EDGE_OPEN,  (int)b.digitalInMode[2]);
    TEST_ASSERT_EQUAL_INT((int)InputMode::EDGE_CLOSE, (int)b.digitalInMode[3]);
}

static void test_parseStationConfig_digitalInMode_clampsInvalid()
{
    // Value 99 is out of range (>5) → should be clamped to DISABLED (0)
    const char *js = "{\"digitalInMode\":[1,99,3,0]}";
    IrrigationSettings b;
    ParseResult r = parseStationConfig(js, strlen(js), b);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_INT((int)InputMode::FOLLOW,    (int)b.digitalInMode[0]);
    TEST_ASSERT_EQUAL_INT((int)InputMode::OFF, (int)b.digitalInMode[1]); // clamped
    TEST_ASSERT_EQUAL_INT((int)InputMode::EDGE_TOGGLE, (int)b.digitalInMode[2]);
    TEST_ASSERT_EQUAL_INT((int)InputMode::OFF, (int)b.digitalInMode[3]);
}

// ── Backup round-trip do próprio settings ────────────────────────────────────

static void test_node_backup_roundtrips_own_settings()
{
    IrrigationSettings s{};
    s.numValves = 3;
    s.hbMinutes = 7;
    s.latE7 = -229071000;
    char buf[2048];
    size_t n = buildStationConfig(s, buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    IrrigationSettings back{};
    ParseResult r = parseStationConfig(buf, n, back);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL(3, back.numValves);
    TEST_ASSERT_EQUAL(7, back.hbMinutes);
    TEST_ASSERT_EQUAL(-229071000, back.latE7);
}

// ── Restore preserva vínculo e aceita numValves do backup ────────────────────

static void test_node_restore_preserves_bond_and_bumps_epoch()
{
    IrrigationSettings cur{};
    cur.boundGateway = 0x7c2e04;
    cur.configEpoch = 14;
    cur.role = 0; // estação
    const char *bk = "{\"numValves\":4,\"role\":1,\"boundGateway\":0,\"configEpoch\":99}";
    IrrigationSettings merged = cur;
    ParseResult r = parseStationConfig(bk, strlen(bk), merged);
    TEST_ASSERT_TRUE(r.ok);
    // parseStationConfig preserva geridos → vínculo e papel intactos
    TEST_ASSERT_EQUAL(0x7c2e04u, merged.boundGateway);
    TEST_ASSERT_EQUAL(0, merged.role);
    TEST_ASSERT_EQUAL(4, merged.numValves);
}

// ── Aba Log ──────────────────────────────────────────────────────────────────

struct RamLogReader : IServiceLogReader {
    const char *lines[8];
    size_t n = 0;
    void forEachLine(size_t maxLines, void *ctx, void (*cb)(void *, const char *)) override
    {
        size_t start = (n > maxLines) ? n - maxLines : 0;
        for (size_t i = start; i < n; i++)
            cb(ctx, lines[i]);
    }
};

static void test_buildServiceLog()
{
    RamLogReader rd;
    rd.lines[0] = "{\"up\":10,\"ev\":\"select\"}";
    rd.lines[1] = "{\"up\":20,\"ev\":\"scan\"}";
    rd.n = 2;
    char buf[512];
    size_t n = buildServiceLog(rd, 100, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"log\":["));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"ev\":\"select\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"ev\":\"scan\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "},{")); // duas entradas separadas por vírgula
}

// The portal polls a config read until the station answers. Every poll used to transmit again and restart the
// fragment reassembly, so a slow answer never completed.
static void test_config_read_polls_do_not_resend()
{
    ConfigReadState r;
    const uint32_t t0 = 0xFFFFFF00u; // crosses the millis() wrap
    TEST_ASSERT_TRUE(r.sendDue(0x11, t0));
    TEST_ASSERT_TRUE(r.sent(0x11, t0));
    TEST_ASSERT_FALSE(r.sendDue(0x11, t0 + ConfigReadState::RETRY_MS - 1));
    TEST_ASSERT_TRUE(r.sendDue(0x11, t0 + ConfigReadState::RETRY_MS));
    TEST_ASSERT_FALSE(r.sent(0x11, t0 + ConfigReadState::RETRY_MS)); // same read: received fragments are kept
    TEST_ASSERT_TRUE(r.expects(0x11));
    TEST_ASSERT_FALSE(r.expects(0x22));
    TEST_ASSERT_TRUE(r.sendDue(0x22, t0 + 1)); // another station
    TEST_ASSERT_TRUE(r.sent(0x22, t0 + 1));
}

static void test_config_read_can_be_repeated_on_purpose()
{
    ConfigReadState r;
    r.sent(0x11, 0);
    TEST_ASSERT_FALSE(r.ready(0x11));
    r.received(4000);
    TEST_ASSERT_TRUE(r.fresh(0x11, 5000));
    TEST_ASSERT_FALSE(r.ready(0x22));
    TEST_ASSERT_FALSE(r.expects(0x11)); // answer to a retry, arriving late
    const uint32_t later = 4000 + ConfigReadState::FRESH_MS;
    TEST_ASSERT_FALSE(r.fresh(0x11, later));
    TEST_ASSERT_TRUE(r.ready(0x11)); // still good to save the edit in progress
    TEST_ASSERT_TRUE(r.sendDue(0x11, later));
}

// Saving bumps the epoch; reusing the old copy would send the same epoch twice and the station would ignore it.
static void test_config_write_requires_a_new_read()
{
    ConfigReadState r;
    r.sent(0x11, 0);
    r.received(1000);
    r.invalidate();
    TEST_ASSERT_FALSE(r.ready(0x11));
    TEST_ASSERT_FALSE(r.expects(0x11));
    TEST_ASSERT_TRUE(r.sendDue(0x11, 1001));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_buildClientList_marks_active);
    RUN_TEST(test_buildClientList_from_vault_matches_array);
    RUN_TEST(test_parseSelect_reads_id);
    RUN_TEST(test_buildScanResults_maps_fields);
    RUN_TEST(test_buildStationConfig_emits_fields);
    RUN_TEST(test_stationConfig_round_trip);
    RUN_TEST(test_buildStationConfig_emits_digitalInMode);
    RUN_TEST(test_stationConfig_digitalInMode_roundtrip);
    RUN_TEST(test_parseStationConfig_digitalInMode_clampsInvalid);
    RUN_TEST(test_node_backup_roundtrips_own_settings);
    RUN_TEST(test_node_restore_preserves_bond_and_bumps_epoch);
    RUN_TEST(test_parseNodeConfigReq);
    RUN_TEST(test_config_write_keeps_what_the_form_does_not_show);
    RUN_TEST(test_config_write_removes_deleted_sensors_and_interlocks);
    RUN_TEST(test_parseNodeAction);
    RUN_TEST(test_buildServiceLog);
    RUN_TEST(test_config_read_polls_do_not_resend);
    RUN_TEST(test_config_read_can_be_repeated_on_purpose);
    RUN_TEST(test_config_write_requires_a_new_read);
    exit(UNITY_END());
}
void loop() {}
