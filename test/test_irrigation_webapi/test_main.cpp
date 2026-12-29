#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/AccessWindowPolicy.h" // WebRequestPolicy
#include "modules/irrigation/GatewayTables.h"
#include "modules/irrigation/HydraulicGroupTable.h"
#include "modules/irrigation/InterlockTable.h"
#include "modules/irrigation/IrrigationWebApi.h"
#include "modules/irrigation/LevelControlTable.h"
#include "modules/irrigation/ProgramScheduler.h"
#include "modules/irrigation/RemoteButtonTable.h"
#include "modules/irrigation/ScratchBuffer.h"
#include <string.h>
#include <string>
#include <unity.h>

using namespace IrrigationWeb;

void setUp(void) {}
void tearDown(void) {}

static bool contains(const char *hay, const char *needle) { return strstr(hay, needle) != nullptr; }

static void test_computeSync_states()
{
    TEST_ASSERT_EQUAL(SyncState::INALCANCAVEL, computeSync(5, 5, true));
    TEST_ASSERT_EQUAL(SyncState::SINCRONIZADA, computeSync(5, 5, false));
    TEST_ASSERT_EQUAL(SyncState::PENDENTE, computeSync(6, 5, false));
    TEST_ASSERT_EQUAL(SyncState::PENDENTE, computeSync(1, 0, false));
}

static void test_buildOverview_json()
{
    OverviewCtx c = {};
    c.hasRtc = false;
    c.stationCount = 3;
    c.running = 0;
    c.alertCount = 2;
    c.pairingPending = true;
    c.pairingNodeId = 0xABCD;
    c.pairingSecondsLeft = 90;
    char buf[512];
    size_t n = buildOverview(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"hasRtc\":false"));
    TEST_ASSERT_TRUE(contains(buf, "\"stationCount\":3"));
    TEST_ASSERT_TRUE(contains(buf, "\"alertCount\":2"));
    TEST_ASSERT_TRUE(contains(buf, "\"pairingPending\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"pairingNodeId\":43981")); // 0xABCD
    TEST_ASSERT_TRUE(contains(buf, "\"removedUnconfirmed\":[]"));
    TEST_ASSERT_TRUE(contains(buf, "\"farmName\":\"\""));

    c.removedCount = 2;
    c.removedNodes[0] = 0xFFFFFFFE; // node numbers use all 32 bits
    c.removedNodes[1] = 7;
    TEST_ASSERT_GREATER_THAN(0, buildOverview(c, buf, sizeof(buf)));
    TEST_ASSERT_TRUE(contains(buf, "\"removedUnconfirmed\":[4294967294,7]"));
}

// hOverview() uses a 1120-byte buffer: a full list of removed stations must not turn the overview into an HTTP 500.
static void test_buildOverview_worstCaseFitsEndpointBuffer()
{
    OverviewCtx c = {};
    c.hasRtc = c.pairingPending = false; // "false" is the longer literal
    c.stationCount = c.alertCount = c.pairingSecondsLeft = 0xFFFF;
    c.running = c.runningZoneId = c.openCount = 0xFF;
    c.pairingNodeId = c.runningRemainS = c.nowEpoch = c.selfNode = 0xFFFFFFFF;
    c.removedCount = 16;
    for (uint32_t &node : c.removedNodes)
        node = 0xFFFFFFFF;
    c.farmName = "\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\""; // 23 characters that need escaping
    c.self.outputCount = BoardHardware::MAX_OUTPUTS;
    for (uint8_t i = 0; i < BoardHardware::MAX_OUTPUTS; i++)
        c.self.outputs[i] = {(uint8_t)(i / 8), (uint8_t)(i % 8)};
    c.self.inputMask = c.self.sensorMask = 0x0F;
    char buf[1120];
    TEST_ASSERT_GREATER_THAN(0, buildOverview(c, buf, sizeof(buf)));
}

static void test_buildOverview_truncationReturnsZero()
{
    OverviewCtx c = {};
    char buf[8];
    TEST_ASSERT_EQUAL_UINT(0, buildOverview(c, buf, sizeof(buf)));
}

static void test_overview_emits_self_node()
{
    OverviewCtx c = {};
    c.selfNode = 0xDEADBEEF;
    char buf[512];
    size_t n = buildOverview(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"selfNode\":3735928559")); // 0xDEADBEEF
}

// Arrays de escalares precisam de vírgula entre elementos (str/num/boolean chamam sep_).
static void test_jsonWriter_scalarArrayCommas()
{
    char buf[128];
    JsonWriter w(buf, sizeof(buf));
    w.beginArray();
    w.str("a");
    w.str("b");
    w.endArray();
    TEST_ASSERT_EQUAL_STRING("[\"a\",\"b\"]", buf);

    JsonWriter w2(buf, sizeof(buf));
    w2.beginArray();
    w2.num(1);
    w2.num(2);
    w2.endArray();
    TEST_ASSERT_EQUAL_STRING("[1,2]", buf);
}

// str() escapa aspas/barra/newline e descarta controle.
static void test_jsonWriter_strEscaping()
{
    char buf[64];
    // "\x01" separado de "e" por concatenação: senão \x01e vira um único hex 0x1E (greedy).
    JsonWriter w(buf, sizeof(buf));
    w.str("a\"b\\c\nd\x01"
          "e");
    TEST_ASSERT_EQUAL_STRING("\"a\\\"b\\\\c\\nde\"", buf);
}

static void test_buildStations_json()
{
    StationView v[2] = {};
    v[0].node = 0x1111;
    v[0].name = "Pasto Norte";
    v[0].sync = SyncState::SINCRONIZADA;
    v[0].secsSinceHeard = 120;
    v[0].vbatCentiV = 1250;
    v[0].vpanelCentiV = 1800;
    v[0].snrQuarterDb = 40;
    v[0].rebootCount = 2;
    v[0].flags = 0;
    v[0].lat = -2212340;
    v[0].lon = -4765430;
    v[1].node = 0x2222;
    v[1].name = "Horta";
    v[1].sync = SyncState::INALCANCAVEL;
    v[1].secsSinceHeard = 4000;
    char buf[1024];
    size_t n = buildStations(v, 2, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"node\":4369")); // 0x1111
    TEST_ASSERT_TRUE(contains(buf, "\"name\":\"Pasto Norte\""));
    TEST_ASSERT_TRUE(contains(buf, "\"sync\":\"sincronizada\""));
    TEST_ASSERT_TRUE(contains(buf, "\"sync\":\"inalcancavel\""));
    TEST_ASSERT_TRUE(contains(buf, "\"vbatCentiV\":1250"));
    TEST_ASSERT_TRUE(contains(buf, "\"lat\":-2212340"));
}

static void test_buildZones_json()
{
    ZoneTable t;
    Zone z;
    z.id = 1;
    snprintf(z.name, sizeof(z.name), "Horta");
    z.node = 0x1111;
    z.tipo = 0;
    z.index = 2;
    z.maxMin = 45;
    z.padraoMin = 20;
    TEST_ASSERT_TRUE(t.upsert(z));
    char buf[1024];
    size_t n = buildZones(t, nullptr, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"id\":1"));
    TEST_ASSERT_TRUE(contains(buf, "\"name\":\"Horta\""));
    TEST_ASSERT_TRUE(contains(buf, "\"node\":4369"));
    TEST_ASSERT_TRUE(contains(buf, "\"tipo\":0"));
    TEST_ASSERT_TRUE(contains(buf, "\"index\":2"));
    TEST_ASSERT_TRUE(contains(buf, "\"maxMin\":45"));
}

static void test_buildPrograms_json()
{
    ProgramScheduler s;
    Program p;
    p.id = 1;
    p.enabled = true;
    p.daysMask = 0x7F;
    p.startMinute = 360;
    p.stepCount = 1;
    p.steps[0].zoneId = 1;
    p.steps[0].durationMin = 15;
    TEST_ASSERT_TRUE(s.upsert(p));
    char buf[1024];
    size_t n = buildPrograms(s, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"id\":1"));
    TEST_ASSERT_TRUE(contains(buf, "\"enabled\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"daysMask\":127"));
    TEST_ASSERT_TRUE(contains(buf, "\"startMinute\":360"));
    TEST_ASSERT_TRUE(contains(buf, "\"zoneId\":1"));
    TEST_ASSERT_TRUE(contains(buf, "\"durationMin\":15"));
}

static void test_parseZoneUpsert_ok()
{
    const char *j = "{\"id\":3,\"name\":\"Horta\",\"node\":4369,\"tipo\":0,\"index\":2,\"maxMin\":45,\"padraoMin\":20}";
    Zone z;
    ParseResult r = parseZoneUpsert(j, strlen(j), z);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(3, z.id);
    TEST_ASSERT_EQUAL_STRING("Horta", z.name);
    TEST_ASSERT_EQUAL_HEX32(4369, z.node);
    TEST_ASSERT_EQUAL_UINT16(45, z.maxMin);
}

static void test_parseZoneUpsert_rejectsBadRange()
{
    Zone z;
    const char *j1 = "{\"id\":0,\"name\":\"X\",\"node\":1,\"tipo\":0,\"index\":0,\"maxMin\":10,\"padraoMin\":5}";
    TEST_ASSERT_FALSE(parseZoneUpsert(j1, strlen(j1), z).ok); // id 0
    const char *j2 = "{\"id\":1,\"name\":\"X\",\"node\":1,\"tipo\":0,\"index\":0,\"maxMin\":200,\"padraoMin\":5}";
    TEST_ASSERT_FALSE(parseZoneUpsert(j2, strlen(j2), z).ok); // maxMin > 120
    const char *j3 = "{\"id\":1,\"name\":\"\",\"node\":1,\"tipo\":0,\"index\":0,\"maxMin\":10,\"padraoMin\":5}";
    TEST_ASSERT_FALSE(parseZoneUpsert(j3, strlen(j3), z).ok); // nome vazio
    const char *j4 = "{\"id\":1,\"name\":\"X\",\"node\":0,\"tipo\":0,\"index\":0,\"maxMin\":10,\"padraoMin\":5}";
    TEST_ASSERT_FALSE(parseZoneUpsert(j4, strlen(j4), z).ok); // node 0
    const char *j5 = "{\"id\":1,\"name\":\"X\",\"node\":1,\"tipo\":0,\"index\":0,\"maxMin\":10,\"padraoMin\":50}";
    TEST_ASSERT_FALSE(parseZoneUpsert(j5, strlen(j5), z).ok); // padrao > max
}

static void test_parseZoneDelete_ok()
{
    const char *j = "{\"id\":7}";
    uint8_t id = 0;
    TEST_ASSERT_TRUE(parseZoneDelete(j, strlen(j), id).ok);
    TEST_ASSERT_EQUAL_UINT8(7, id);
    const char *jb = "{\"id\":0}";
    TEST_ASSERT_FALSE(parseZoneDelete(jb, strlen(jb), id).ok);
}

static void test_parseProgramUpsert_ok()
{
    const char *j = "{\"id\":2,\"enabled\":true,\"daysMask\":127,\"startMinute\":360,"
                    "\"steps\":[{\"zoneId\":1,\"durationMin\":15},{\"zoneId\":2,\"durationMin\":20}]}";
    Program p;
    ParseResult r = parseProgramUpsert(j, strlen(j), p);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(2, p.id);
    TEST_ASSERT_EQUAL_UINT8(2, p.stepCount);
    TEST_ASSERT_EQUAL_UINT8(1, p.steps[0].zoneId);
    TEST_ASSERT_EQUAL_UINT16(20, p.steps[1].durationMin);
}

static void test_parseProgramUpsert_rejectsTooManySteps()
{
    // 9 etapas > 8
    const char *j = "{\"id\":1,\"daysMask\":1,\"startMinute\":0,\"steps\":["
        "{\"zoneId\":1,\"durationMin\":1},{\"zoneId\":1,\"durationMin\":1},{\"zoneId\":1,\"durationMin\":1},"
        "{\"zoneId\":1,\"durationMin\":1},{\"zoneId\":1,\"durationMin\":1},{\"zoneId\":1,\"durationMin\":1},"
        "{\"zoneId\":1,\"durationMin\":1},{\"zoneId\":1,\"durationMin\":1},{\"zoneId\":1,\"durationMin\":1}]}";
    Program p;
    TEST_ASSERT_FALSE(parseProgramUpsert(j, strlen(j), p).ok);
}

static void test_parseProgramUpsert_rejectsNoSteps()
{
    const char *j = "{\"id\":1,\"daysMask\":1,\"startMinute\":0,\"steps\":[]}";
    Program p;
    TEST_ASSERT_FALSE(parseProgramUpsert(j, strlen(j), p).ok);
}

// Uma etapa sem durationMin não pode "pegar emprestado" o valor de uma etapa posterior:
// o slice de JsonReader deve respeitar _len e rejeitar.
static void test_parseProgramUpsert_rejectsTruncatedStep()
{
    const char *j = "{\"id\":1,\"daysMask\":1,\"startMinute\":0,\"steps\":[{\"zoneId\":1}]}";
    Program p;
    TEST_ASSERT_FALSE(parseProgramUpsert(j, strlen(j), p).ok);
}

// String sem aspa de fechamento: getStr deve retornar false.
static void test_jsonReader_unterminatedString()
{
    const char *s = "{\"name\":\"abc}";
    JsonReader r(s, strlen(s));
    char name[16] = {0};
    TEST_ASSERT_FALSE(r.getStr("name", name, sizeof(name)));
}

// Valor ausente após ':' — getInt deve retornar false (sem dígitos).
static void test_jsonReader_missingValue()
{
    const char *s = "{\"id\":}";
    JsonReader r(s, strlen(s));
    int64_t v = 0;
    TEST_ASSERT_FALSE(r.getInt("id", v));
}

// _len é honrado (não o NUL): "id":5 está APÓS len, logo é invisível.
static void test_jsonReader_respectsLen()
{
    const char *s = "{\"x\":1} \"id\":5";
    JsonReader r(s, 7); // apenas {"x":1}
    int64_t v = 0;
    TEST_ASSERT_FALSE(r.getInt("id", v)); // "id" está além de len
    TEST_ASSERT_TRUE(r.getInt("x", v));   // "x" está dentro de len
    TEST_ASSERT_EQUAL_INT64(1, v);
}

static void test_parseProgramToggle_ok()
{
    const char *j = "{\"id\":4,\"enabled\":false}";
    uint8_t id = 0; bool en = true;
    TEST_ASSERT_TRUE(parseProgramToggle(j, strlen(j), id, en).ok);
    TEST_ASSERT_EQUAL_UINT8(4, id);
    TEST_ASSERT_FALSE(en);
}

static void test_parseCommand_kinds()
{
    WebCommand c;
    const char *jp = "{\"kind\":\"pulse\",\"zoneId\":1}";
    TEST_ASSERT_TRUE(parseCommand(jp, strlen(jp), c).ok);
    TEST_ASSERT_EQUAL(CmdKind::PULSE_TEST, c.kind);
    TEST_ASSERT_EQUAL_UINT16(10, c.durationS);

    const char *jo = "{\"kind\":\"open\",\"zoneId\":2,\"durationS\":600}";
    TEST_ASSERT_TRUE(parseCommand(jo, strlen(jo), c).ok);
    TEST_ASSERT_EQUAL(CmdKind::OPEN, c.kind);
    TEST_ASSERT_EQUAL_UINT16(600, c.durationS);

    const char *ja = "{\"kind\":\"approve_pairing\"}";
    TEST_ASSERT_TRUE(parseCommand(ja, strlen(ja), c).ok);
    TEST_ASSERT_EQUAL(CmdKind::APPROVE_PAIRING, c.kind);

    const char *jbad = "{\"kind\":\"open\",\"zoneId\":0,\"durationS\":600}";
    TEST_ASSERT_FALSE(parseCommand(jbad, strlen(jbad), c).ok); // zoneId 0
}

// ack carrega a identidade do alerta clicado (node+type+arg+atMs) para ack por-alerta.
static void test_parseCommand_ackIdentity()
{
    WebCommand c;
    const char *j = "{\"kind\":\"ack\",\"node\":187,\"type\":2,\"arg\":7,\"atMs\":5000}";
    TEST_ASSERT_TRUE(parseCommand(j, strlen(j), c).ok);
    TEST_ASSERT_EQUAL(CmdKind::ACK_ALERT, c.kind);
    TEST_ASSERT_EQUAL_UINT32(187, c.node);
    TEST_ASSERT_EQUAL_UINT8(2, c.alertType);
    TEST_ASSERT_EQUAL_UINT32(7, c.arg);
    TEST_ASSERT_EQUAL_UINT32(5000, c.atMs);

    // ack sem identidade (legado) continua válido → atMs 0 sinaliza "reconhecer todos".
    WebCommand c2;
    const char *j2 = "{\"kind\":\"ack\"}";
    TEST_ASSERT_TRUE(parseCommand(j2, strlen(j2), c2).ok);
    TEST_ASSERT_EQUAL(CmdKind::ACK_ALERT, c2.kind);
    TEST_ASSERT_EQUAL_UINT32(0, c2.atMs);
}

// ── buildInterlocks ──────────────────────────────────────────────────────────

static void test_buildInterlocks_basic()
{
    InterlockTable tbl;
    InterlockRule r = {};
    r.id = 1;
    r.tipo = IL_SENSOR;
    r.node = 2712847316u; // uint32 grande
    r.sensorIdx = 2;
    r.condicao = COND_MAIOR_QUE;
    r.valorCenti = 5000;
    r.histereseCenti = 200;
    r.acao = ACAO_FECHAR_E_BLOQUEAR;
    r.zoneIds[0] = 3;
    r.zoneIds[1] = 7;
    r.zoneIds[2] = 0; // fim
    r.todas = false;
    snprintf(r.mensagem, sizeof(r.mensagem), "Chuva forte");
    r.maxAbertas = 0;
    TEST_ASSERT_TRUE(tbl.upsert(r));

    char buf[1024];
    size_t n = buildInterlocks(tbl, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"id\":1"));
    TEST_ASSERT_TRUE(contains(buf, "\"tipo\":0"));
    TEST_ASSERT_TRUE(contains(buf, "\"node\":2712847316"));
    TEST_ASSERT_TRUE(contains(buf, "\"sensor\":2"));
    TEST_ASSERT_TRUE(contains(buf, "\"condicao\":3")); // COND_MAIOR_QUE=3
    TEST_ASSERT_TRUE(contains(buf, "\"valor\":5000"));
    TEST_ASSERT_TRUE(contains(buf, "\"histerese\":200"));
    TEST_ASSERT_TRUE(contains(buf, "\"acao\":1")); // ACAO_FECHAR_E_BLOQUEAR=1
    TEST_ASSERT_TRUE(contains(buf, "\"zonas\":[3,7]"));
    TEST_ASSERT_TRUE(contains(buf, "\"todas\":false"));
    TEST_ASSERT_TRUE(contains(buf, "\"mensagem\":\"Chuva forte\""));
    TEST_ASSERT_TRUE(contains(buf, "\"maxAbertas\":0"));
}

static void test_buildInterlocks_todas_semZonas()
{
    InterlockTable tbl;
    InterlockRule r = {};
    r.id = 5;
    r.tipo = IL_SIMULTANEIDADE;
    r.todas = true;
    r.maxAbertas = 2;
    // zoneIds todos zerados → zonas:[]
    TEST_ASSERT_TRUE(tbl.upsert(r));

    char buf[512];
    size_t n = buildInterlocks(tbl, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"tipo\":1")); // IL_SIMULTANEIDADE
    TEST_ASSERT_TRUE(contains(buf, "\"zonas\":[]"));
    TEST_ASSERT_TRUE(contains(buf, "\"todas\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"maxAbertas\":2"));
}

static void test_buildInterlocks_empty()
{
    InterlockTable tbl; // sem regras
    char buf[64];
    size_t n = buildInterlocks(tbl, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL_STRING("[]", buf);
}

// ── parseInterlockUpsert ─────────────────────────────────────────────────────

static void test_parseInterlockUpsert_ok()
{
    const char *j =
        "{\"id\":3,\"tipo\":0,\"node\":2712847316,\"sensor\":1,\"condicao\":2,"
        "\"valor\":3500,\"histerese\":100,\"acao\":0,"
        "\"zonas\":[2,5,9],\"todas\":false,\"mensagem\":\"Seco\",\"maxAbertas\":0}";
    InterlockRule out = {};
    ParseResult r = parseInterlockUpsert(j, strlen(j), out);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(3, out.id);
    TEST_ASSERT_EQUAL_UINT8(0, out.tipo); // IL_SENSOR
    TEST_ASSERT_EQUAL_HEX32(2712847316u, out.node);
    TEST_ASSERT_EQUAL_UINT8(1, out.sensorIdx);
    TEST_ASSERT_EQUAL_UINT8(2, out.condicao); // COND_MENOR_QUE
    TEST_ASSERT_EQUAL_INT32(3500, out.valorCenti);
    TEST_ASSERT_EQUAL_UINT16(100, out.histereseCenti);
    TEST_ASSERT_EQUAL_UINT8(0, out.acao); // ACAO_BLOQUEAR_ABERTURA
    TEST_ASSERT_EQUAL_UINT8(2, out.zoneIds[0]);
    TEST_ASSERT_EQUAL_UINT8(5, out.zoneIds[1]);
    TEST_ASSERT_EQUAL_UINT8(9, out.zoneIds[2]);
    TEST_ASSERT_EQUAL_UINT8(0, out.zoneIds[3]); // terminador
    TEST_ASSERT_FALSE(out.todas);
    TEST_ASSERT_EQUAL_STRING("Seco", out.mensagem);
    TEST_ASSERT_EQUAL_UINT8(0, out.maxAbertas);
}

static void test_parseInterlockUpsert_rejectsBadId()
{
    InterlockRule out = {};
    const char *j0 = "{\"id\":0,\"tipo\":0,\"node\":1,\"sensor\":0,\"condicao\":0,"
                     "\"valor\":0,\"histerese\":0,\"acao\":0,\"zonas\":[],\"todas\":false,"
                     "\"mensagem\":\"\",\"maxAbertas\":0}";
    TEST_ASSERT_FALSE(parseInterlockUpsert(j0, strlen(j0), out).ok); // id=0 inválido
}

static void test_parseInterlockUpsert_todas_comZonas()
{
    const char *j =
        "{\"id\":10,\"tipo\":1,\"node\":0,\"sensor\":0,\"condicao\":0,"
        "\"valor\":0,\"histerese\":0,\"acao\":0,"
        "\"zonas\":[],\"todas\":true,\"mensagem\":\"\",\"maxAbertas\":3}";
    InterlockRule out = {};
    ParseResult r = parseInterlockUpsert(j, strlen(j), out);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(10, out.id);
    TEST_ASSERT_TRUE(out.todas);
    TEST_ASSERT_EQUAL_UINT8(3, out.maxAbertas);
    TEST_ASSERT_EQUAL_UINT8(0, out.zoneIds[0]); // array vazio
}

// zonas[] com 10 elementos: o guard zCount<8 deve descartar os dois últimos.
static void test_parseInterlockUpsert_zonasOverflowGuard()
{
    const char *j =
        "{\"id\":1,\"tipo\":0,\"node\":1,\"sensor\":0,\"condicao\":0,"
        "\"valor\":0,\"histerese\":0,\"acao\":0,"
        "\"zonas\":[1,2,3,4,5,6,7,8,9,10],\"todas\":false,\"mensagem\":\"\",\"maxAbertas\":0}";
    InterlockRule out = {};
    ParseResult pr = parseInterlockUpsert(j, strlen(j), out);
    TEST_ASSERT_TRUE(pr.ok);
    // Os 8 primeiros devem ter chegado intactos
    TEST_ASSERT_EQUAL_UINT8(1, out.zoneIds[0]);
    TEST_ASSERT_EQUAL_UINT8(8, out.zoneIds[7]);
    // O 9º slot seria zoneIds[8], mas o array tem só 8 entradas; validamos
    // indiretamente: os 8 slots preenchidos cobrem 1..8, nada além.
}

// "zonas" ausente: parse deve ter ok e zoneIds[0]==0 (lista vazia).
static void test_parseInterlockUpsert_zonasAusente()
{
    const char *j =
        "{\"id\":2,\"tipo\":1,\"node\":0,\"sensor\":0,\"condicao\":0,"
        "\"valor\":0,\"histerese\":0,\"acao\":0,"
        "\"todas\":false,\"mensagem\":\"\",\"maxAbertas\":2}";
    InterlockRule out = {};
    ParseResult pr = parseInterlockUpsert(j, strlen(j), out);
    TEST_ASSERT_TRUE(pr.ok);
    TEST_ASSERT_EQUAL_UINT8(0, out.zoneIds[0]); // lista vazia — nenhum id foi escrito
}

// ── parseInterlockDelete ─────────────────────────────────────────────────────

static void test_parseInterlockDelete_ok()
{
    uint8_t id = 0;
    const char *j = "{\"id\":42}";
    TEST_ASSERT_TRUE(parseInterlockDelete(j, strlen(j), id).ok);
    TEST_ASSERT_EQUAL_UINT8(42, id);
}

static void test_parseInterlockDelete_rejectsBadId()
{
    uint8_t id = 0;
    const char *j = "{\"id\":0}";
    TEST_ASSERT_FALSE(parseInterlockDelete(j, strlen(j), id).ok);
    const char *j256 = "{\"id\":256}"; // > uint8 range para validação de id
    // 256 como int64 → cast para uint8 = 0; deve rejeitar via id<1||id>255
    TEST_ASSERT_FALSE(parseInterlockDelete(j256, strlen(j256), id).ok);
}

// ── buildSensorsGateway ──────────────────────────────────────────────────────

static void test_buildSensorsGateway_basic()
{
    GwStationSensors st[2] = {};
    st[0].node = 0xAABBCCDD;
    st[0].stationName = "Pasto Norte";
    st[0].tamper = true;
    st[0].count = 2;
    st[0].itens[0] = {0, 1, 2500, "Umidade"};
    st[0].itens[1] = {1, 0, 0, ""}; // sem nome

    st[1].node = 0x11223344;
    st[1].stationName = "";
    st[1].tamper = false;
    st[1].count = 1;
    st[1].itens[0] = {3, 2, -100, "Temp"};

    char buf[2048];
    size_t n = buildSensorsGateway(st, 2, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    // estação 0
    TEST_ASSERT_TRUE(contains(buf, "\"node\":2864434397")); // 0xAABBCCDD
    TEST_ASSERT_TRUE(contains(buf, "\"nome\":\"Pasto Norte\""));
    TEST_ASSERT_TRUE(contains(buf, "\"tamper\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"sensores\":["));
    TEST_ASSERT_TRUE(contains(buf, "\"idx\":0"));
    TEST_ASSERT_TRUE(contains(buf, "\"tipo\":1"));
    TEST_ASSERT_TRUE(contains(buf, "\"valor\":2500"));
    TEST_ASSERT_TRUE(contains(buf, "\"nome\":\"Umidade\""));
    // estação 1
    TEST_ASSERT_TRUE(contains(buf, "\"tamper\":false"));
    TEST_ASSERT_TRUE(contains(buf, "\"valor\":-100"));
    TEST_ASSERT_TRUE(contains(buf, "\"nome\":\"Temp\""));
}

static void test_buildSensorsGateway_empty()
{
    char buf[32];
    size_t n = buildSensorsGateway(nullptr, 0, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL_STRING("[]", buf);
}

// ── parseMaintWindow ─────────────────────────────────────────────────────────

static void test_parseMaintWindow_ok()
{
    const char *j = "{\"node\":12345,\"minutes\":30}";
    uint32_t node = 0;
    uint16_t minutes = 0;
    TEST_ASSERT_TRUE(parseMaintWindow(j, strlen(j), node, minutes).ok);
    TEST_ASSERT_EQUAL_HEX32(12345u, node);
    TEST_ASSERT_EQUAL_UINT16(30, minutes);
}

static void test_parseMaintWindow_zero_ok()
{
    const char *j = "{\"node\":1,\"minutes\":0}";
    uint32_t node = 0;
    uint16_t minutes = 99;
    TEST_ASSERT_TRUE(parseMaintWindow(j, strlen(j), node, minutes).ok);
    TEST_ASSERT_EQUAL_UINT16(0, minutes);
}

static void test_parseMaintWindow_clampMaxMinutes()
{
    // minutes > 1440 deve falhar
    const char *j = "{\"node\":1,\"minutes\":1441}";
    uint32_t node = 0;
    uint16_t minutes = 0;
    TEST_ASSERT_FALSE(parseMaintWindow(j, strlen(j), node, minutes).ok);
}

static void test_parseMaintWindow_maxBoundaryAccepted()
{
    // minutes == 1440 é o limite máximo inclusivo
    const char *j = "{\"node\":123,\"minutes\":1440}";
    uint32_t node = 0;
    uint16_t minutes = 0;
    ParseResult pr = parseMaintWindow(j, strlen(j), node, minutes);
    TEST_ASSERT_TRUE(pr.ok);
    TEST_ASSERT_EQUAL_UINT16(1440, minutes);
}

// ── parseSensorName ──────────────────────────────────────────────────────────

static void test_parseSensorName_ok()
{
    const char *j = "{\"node\":2712847316,\"sensor\":2,\"nome\":\"Umidade\"}";
    uint32_t node = 0;
    uint8_t idx = 0;
    char name[16] = {0};
    ParseResult r = parseSensorName(j, strlen(j), node, idx, name, sizeof(name));
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_HEX32(2712847316u, node);
    TEST_ASSERT_EQUAL_UINT8(2, idx);
    TEST_ASSERT_EQUAL_STRING("Umidade", name);
}

static void test_parseSensorName_truncatesLongName()
{
    // "AbcdefghijklmnopÇ" tem > 15 chars úteis
    const char *j = "{\"node\":1,\"sensor\":0,\"nome\":\"AbcdefghijklmnopX\"}";
    uint32_t node = 0;
    uint8_t idx = 0;
    char name[16] = {0};
    ParseResult r = parseSensorName(j, strlen(j), node, idx, name, sizeof(name));
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(15, strlen(name)); // cap-1 = 15
    TEST_ASSERT_EQUAL_UINT8('\0', name[15]);   // NUL terminador
}

static void test_parseSensorName_rejectsBadSensor()
{
    const char *j = "{\"node\":1,\"sensor\":4,\"nome\":\"X\"}"; // sensor>3 inválido
    uint32_t node = 0;
    uint8_t idx = 0;
    char name[16] = {0};
    TEST_ASSERT_FALSE(parseSensorName(j, strlen(j), node, idx, name, sizeof(name)).ok);
}

// ── round-trip: buildInterlocks → conteúdo verificável ───────────────────────

static void test_buildInterlocks_roundtripFields()
{
    InterlockTable tbl;
    InterlockRule r = {};
    r.id = 7;
    r.tipo = IL_SENSOR;
    r.node = 0xDEADBEEFu;
    r.sensorIdx = 3;
    r.condicao = COND_ATIVO;
    r.valorCenti = 0;
    r.histereseCenti = 0;
    r.acao = ACAO_BLOQUEAR_ABERTURA;
    r.zoneIds[0] = 1;
    r.zoneIds[1] = 2;
    r.zoneIds[2] = 3;
    r.zoneIds[3] = 4;
    r.zoneIds[4] = 0;
    r.todas = false;
    snprintf(r.mensagem, sizeof(r.mensagem), "Tamper det.");
    r.maxAbertas = 1;
    TEST_ASSERT_TRUE(tbl.upsert(r));

    char buf[1024];
    size_t n = buildInterlocks(tbl, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"id\":7"));
    TEST_ASSERT_TRUE(contains(buf, "\"node\":3735928559")); // 0xDEADBEEF
    TEST_ASSERT_TRUE(contains(buf, "\"sensor\":3"));
    TEST_ASSERT_TRUE(contains(buf, "\"mensagem\":\"Tamper det.\""));
    TEST_ASSERT_TRUE(contains(buf, "\"zonas\":[1,2,3,4]"));
    TEST_ASSERT_TRUE(contains(buf, "\"maxAbertas\":1"));
}

// ── Fase 7b — grupos hidráulicos ─────────────────────────────────────────────

static void test_parseGroupUpsert_ok()
{
    const char *j = "{\"id\":1,\"nome\":\"Norte\",\"bombaZoneId\":9,\"zonas\":[3,4,5],"
                    "\"minOpen\":2,\"maxOpen\":3,\"transicao\":1,\"overlapS\":10,"
                    "\"startAfterOpenS\":5,\"stopBeforeCloseS\":8,\"minRunMin\":5,\"maxStartsHour\":6}";
    HydraulicGroup out;
    ParseResult r = parseGroupUpsert(j, strlen(j), out);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(1, out.id);
    TEST_ASSERT_EQUAL_STRING("Norte", out.name);
    TEST_ASSERT_EQUAL_UINT8(9, out.bombaZoneId);
    TEST_ASSERT_EQUAL_UINT8(3, out.zoneCount);
    TEST_ASSERT_EQUAL_UINT8(3, out.zoneIds[0]);
    TEST_ASSERT_EQUAL_UINT8(5, out.zoneIds[2]);
    TEST_ASSERT_EQUAL_UINT8(2, out.minOpen);
    TEST_ASSERT_EQUAL_UINT8(3, out.maxOpen);
    TEST_ASSERT_EQUAL_UINT8(1, out.transicao);
}

static void test_parseGroupUpsert_idZeroAllowed()
{
    const char *j = "{\"id\":0,\"nome\":\"Nova\",\"zonas\":[2],\"minOpen\":1,\"maxOpen\":1}";
    HydraulicGroup out;
    ParseResult r = parseGroupUpsert(j, strlen(j), out);
    TEST_ASSERT_TRUE(r.ok);          // id=0 = criar (servidor aloca)
    TEST_ASSERT_EQUAL_UINT8(0, out.id);
    TEST_ASSERT_EQUAL_UINT8(1, out.zoneCount);
}

static void test_parseGroupUpsert_rejectsMinGtMax()
{
    const char *j = "{\"id\":1,\"zonas\":[3],\"minOpen\":3,\"maxOpen\":2}";
    HydraulicGroup out;
    TEST_ASSERT_FALSE(parseGroupUpsert(j, strlen(j), out).ok);
}

static void test_parseGroupUpsert_rejectsMinGtZoneCount()
{
    const char *j = "{\"id\":1,\"zonas\":[3],\"minOpen\":5,\"maxOpen\":5}";
    HydraulicGroup out;
    TEST_ASSERT_FALSE(parseGroupUpsert(j, strlen(j), out).ok);
}

static void test_parseGroupUpsert_maxZeroMeansNoCeiling()
{
    const char *j = "{\"id\":1,\"zonas\":[3,4],\"minOpen\":2,\"maxOpen\":0}";
    HydraulicGroup out;
    TEST_ASSERT_TRUE(parseGroupUpsert(j, strlen(j), out).ok); // maxOpen=0 = sem teto, válido
}

static void test_parseGroupUpsert_rejectsNoZones()
{
    const char *j = "{\"id\":1,\"zonas\":[],\"minOpen\":1,\"maxOpen\":1}";
    HydraulicGroup out;
    TEST_ASSERT_FALSE(parseGroupUpsert(j, strlen(j), out).ok);
}

static void test_parseGroupUpsert_zonasOverflowGuard()
{
    const char *j = "{\"id\":1,\"zonas\":[1,2,3,4,5,6,7,8,9,10],\"minOpen\":1,\"maxOpen\":8}";
    HydraulicGroup out;
    ParseResult r = parseGroupUpsert(j, strlen(j), out);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(8, out.zoneCount); // trunca em 8, sem estourar
}

static void test_parseGroupDelete_ok()
{
    const char *j = "{\"id\":2}";
    uint8_t id = 0;
    TEST_ASSERT_TRUE(parseGroupDelete(j, strlen(j), id).ok);
    TEST_ASSERT_EQUAL_UINT8(2, id);
}

static void test_parseGroupDelete_rejectsBadId()
{
    const char *j0 = "{\"id\":0}";
    uint8_t id = 0;
    TEST_ASSERT_FALSE(parseGroupDelete(j0, strlen(j0), id).ok);
    const char *j9 = "{\"id\":9}";
    TEST_ASSERT_FALSE(parseGroupDelete(j9, strlen(j9), id).ok);
}

static void test_parseGroupCommand_abrir()
{
    const char *j = "{\"id\":1,\"acao\":\"abrir\",\"durationS\":300}";
    uint8_t id = 0; bool open = false; uint16_t dur = 0;
    ParseResult r = parseGroupCommand(j, strlen(j), id, open, dur);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT8(1, id);
    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_EQUAL_UINT16(300, dur);
}

static void test_parseGroupCommand_fecharNoDur()
{
    const char *j = "{\"id\":2,\"acao\":\"fechar\"}";
    uint8_t id = 0; bool open = true; uint16_t dur = 99;
    ParseResult r = parseGroupCommand(j, strlen(j), id, open, dur);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_FALSE(open);
    TEST_ASSERT_EQUAL_UINT16(0, dur); // omitido => 0
}

static void test_parseGroupCommand_rejectsBadAcao()
{
    const char *j = "{\"id\":1,\"acao\":\"xyz\"}";
    uint8_t id = 0; bool open = false; uint16_t dur = 0;
    TEST_ASSERT_FALSE(parseGroupCommand(j, strlen(j), id, open, dur).ok);
}

// ── Fase 7b — validateGroupZones ─────────────────────────────────────────────

static Zone mkZone(uint8_t id)
{
    Zone z{};
    z.id = id;
    z.node = 0x1111;
    return z;
}

static void test_validateGroupZones_ok()
{
    ZoneTable zones;
    zones.upsert(mkZone(3));
    zones.upsert(mkZone(4));
    zones.upsert(mkZone(9)); // bomba
    HydraulicGroup g{};
    g.id = 1; g.zoneCount = 2; g.zoneIds[0] = 3; g.zoneIds[1] = 4; g.bombaZoneId = 9;
    char err[48] = {0};
    TEST_ASSERT_TRUE(validateGroupZones(g, zones, err, sizeof(err)));
}

static void test_validateGroupZones_rejectsMissingMember()
{
    ZoneTable zones;
    zones.upsert(mkZone(3));
    HydraulicGroup g{};
    g.id = 1; g.zoneCount = 2; g.zoneIds[0] = 3; g.zoneIds[1] = 7; // 7 não existe
    char err[48] = {0};
    TEST_ASSERT_FALSE(validateGroupZones(g, zones, err, sizeof(err)));
}

static void test_validateGroupZones_rejectsPumpAsMember()
{
    ZoneTable zones;
    zones.upsert(mkZone(3));
    zones.upsert(mkZone(9));
    HydraulicGroup g{};
    g.id = 1; g.zoneCount = 2; g.zoneIds[0] = 3; g.zoneIds[1] = 9; g.bombaZoneId = 9; // bomba também membro
    char err[48] = {0};
    TEST_ASSERT_FALSE(validateGroupZones(g, zones, err, sizeof(err)));
}

static void test_validateGroupRules()
{
    HydraulicGroupTable groups;
    LevelControlTable levels;
    HydraulicGroup other{};
    other.id = 1;
    other.zoneCount = 1;
    other.zoneIds[0] = 3;
    other.bombaZoneId = 9;
    TEST_ASSERT_TRUE(groups.upsert(other));
    LevelRule lr{};
    lr.id = 1;
    lr.sensorNode = 0x1111;
    lr.targetZoneId = 12;
    TEST_ASSERT_TRUE(levels.upsert(lr));

    HydraulicGroup ok{};
    ok.id = 2;
    ok.zoneCount = 1;
    ok.zoneIds[0] = 4;
    ok.bombaZoneId = 10;
    char err[96] = {0};
    TEST_ASSERT_TRUE(validateGroupRules(ok, groups, levels, err, sizeof(err)));
    TEST_ASSERT_TRUE(validateGroupRules(other, groups, levels, err, sizeof(err))); // saving a group again

    auto refused = [&](void (*change)(HydraulicGroup &)) {
        HydraulicGroup g = ok;
        change(g);
        err[0] = 0;
        return !validateGroupRules(g, groups, levels, err, sizeof(err)) && err[0] != 0;
    };
    TEST_ASSERT_TRUE(refused([](HydraulicGroup &g) { g.transicao = 1; }));
    TEST_ASSERT_TRUE(refused([](HydraulicGroup &g) { g.maxStartsHour = 9; }));
    TEST_ASSERT_TRUE(refused([](HydraulicGroup &g) { g.stopBeforeCloseS = 601; }));
    TEST_ASSERT_TRUE(refused([](HydraulicGroup &g) { g.bombaZoneId = 9; }));  // pump of another group
    TEST_ASSERT_TRUE(refused([](HydraulicGroup &g) { g.bombaZoneId = 3; }));  // member of another group
    TEST_ASSERT_TRUE(refused([](HydraulicGroup &g) { g.bombaZoneId = 12; })); // driven by a level rule
    TEST_ASSERT_TRUE(refused([](HydraulicGroup &g) { g.zoneIds[0] = 9; }));   // another group's pump as a valve
    TEST_ASSERT_FALSE(refused([](HydraulicGroup &g) {                         // no pump: nothing to protect
        g.bombaZoneId = 0;
        g.transicao = 1;
    }));
}

// ── Fase 7b — buildGroups / groupStateLabel / buildGroupsStatus ───────────────

static void test_buildGroups_basic()
{
    HydraulicGroupTable tbl;
    HydraulicGroup g{};
    g.id = 1; snprintf(g.name, sizeof(g.name), "Norte");
    g.bombaZoneId = 9; g.zoneCount = 2; g.zoneIds[0] = 3; g.zoneIds[1] = 4;
    g.minOpen = 2; g.maxOpen = 3; g.transicao = 1;
    tbl.upsert(g);

    char buf[1024];
    size_t n = buildGroups(tbl, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"id\":1"));
    TEST_ASSERT_TRUE(contains(buf, "\"nome\":\"Norte\""));
    TEST_ASSERT_TRUE(contains(buf, "\"bombaZoneId\":9"));
    TEST_ASSERT_TRUE(contains(buf, "\"zonas\":[3,4]"));
    TEST_ASSERT_TRUE(contains(buf, "\"minOpen\":2"));
    TEST_ASSERT_TRUE(contains(buf, "\"maxOpen\":3"));
    TEST_ASSERT_TRUE(contains(buf, "\"transicao\":1"));
}

static void test_buildGroups_empty()
{
    HydraulicGroupTable tbl;
    char buf[64];
    size_t n = buildGroups(tbl, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL_STRING("[]", buf);
}

static void test_groupStateLabel_map()
{
    TEST_ASSERT_EQUAL_STRING("ocioso", groupStateLabel(0));
    TEST_ASSERT_EQUAL_STRING("abrindo", groupStateLabel(1));
    TEST_ASSERT_EQUAL_STRING("aguardando_partida", groupStateLabel(2));
    TEST_ASSERT_EQUAL_STRING("partindo_bomba", groupStateLabel(3));
    TEST_ASSERT_EQUAL_STRING("rodando", groupStateLabel(4));
    TEST_ASSERT_EQUAL_STRING("transicao", groupStateLabel(5));
    TEST_ASSERT_EQUAL_STRING("transicao", groupStateLabel(6));
    TEST_ASSERT_EQUAL_STRING("transicao", groupStateLabel(7));
    TEST_ASSERT_EQUAL_STRING("parando_bomba", groupStateLabel(8));
    TEST_ASSERT_EQUAL_STRING("drenando", groupStateLabel(9));
    TEST_ASSERT_EQUAL_STRING("fechando", groupStateLabel(10));
    TEST_ASSERT_EQUAL_STRING("adiado", groupStateLabel(11));
    TEST_ASSERT_EQUAL_STRING("desconhecido", groupStateLabel(99));
}

static void test_buildGroupsStatus_basic()
{
    GroupStatusView v{};
    v.id = 1; v.name = "Norte"; v.state = 4 /*RUNNING*/; v.pump = true; v.curZone = 4; v.openCount = 2;
    char buf[512];
    size_t n = buildGroupsStatus(&v, 1, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"id\":1"));
    TEST_ASSERT_TRUE(contains(buf, "\"estado\":\"rodando\""));
    TEST_ASSERT_TRUE(contains(buf, "\"bomba\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"zonaCorrente\":4"));
    TEST_ASSERT_TRUE(contains(buf, "\"abertas\":2"));
}

// ── Fase 8d — site survey ────────────────────────────────────────────────────
static void test_buildSurvey_two_points()
{
    SurveyPoint pts[2] = {};
    pts[0].node = 0xa1b2c3d4;
    pts[0].role = 0;
    pts[0].snrQuarterDb = 20; // 5 dB
    pts[0].rssiDbm = -95;
    pts[0].hasCoord = true;
    pts[0].latE7 = -221000000;
    pts[0].lonE7 = -476000000;
    pts[0].uptimeS = 40;
    pts[1].node = 0xe5f6a7b8;
    pts[1].uptimeS = 90;
    char buf[512];
    size_t n = buildSurvey(pts, 2, /*nowS*/ 100, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > 0);
    buf[n] = 0;
    TEST_ASSERT_TRUE(buf[0] == '[');
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"no\":"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"snr\":20"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"idadeS\":60")); // 100 - 40
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"coord\":true"));
}

static void test_parseSurveyStart_full()
{
    const char *body = "{\"intervalS\":10,\"timeoutS\":600,\"lat\":-221000000,\"lon\":-476000000}";
    SurveyStartReq r;
    ParseResult pr = parseSurveyStart(body, strlen(body), r);
    TEST_ASSERT_TRUE(pr.ok);
    TEST_ASSERT_EQUAL_UINT16(10, r.intervalS);
    TEST_ASSERT_EQUAL_UINT16(600, r.timeoutS);
    TEST_ASSERT_TRUE(r.hasCoord);
    TEST_ASSERT_EQUAL_INT32(-221000000, r.latE7);
    TEST_ASSERT_EQUAL_INT32(-476000000, r.lonE7);
}

static void test_parseSurveyStart_defaults_and_nocoord()
{
    const char *body = "{}";
    SurveyStartReq r;
    parseSurveyStart(body, strlen(body), r);
    TEST_ASSERT_EQUAL_UINT16(5, r.intervalS);
    TEST_ASSERT_EQUAL_UINT16(300, r.timeoutS);
    TEST_ASSERT_FALSE(r.hasCoord);
}

static void test_parseSurveyStart_clamps()
{
    const char *body = "{\"intervalS\":0,\"timeoutS\":99999}";
    SurveyStartReq r;
    parseSurveyStart(body, strlen(body), r);
    TEST_ASSERT_EQUAL_UINT16(1, r.intervalS);
    TEST_ASSERT_EQUAL_UINT16(3600, r.timeoutS);
}

static void test_buildAlerts_filtersAcked()
{
    AlertCenter ac;
    Alert a1 = {AlertType::SILENT, 0xAA, 0, 1000};
    Alert a2 = {AlertType::BATT_CRITICO, 0xBB, 0, 5000};
    ac.push(a1);
    ac.ackAll(); // a1 reconhecido em massa; a2 chega depois e fica
    ac.push(a2);
    char buf[512];
    size_t n = buildAlerts(ac, 6000, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"node\":187"));  // 0xBB
    TEST_ASSERT_FALSE(contains(buf, "\"node\":170")); // 0xAA já reconhecido
    TEST_ASSERT_TRUE(contains(buf, "\"ageS\":1"));    // (6000-5000)/1000
    TEST_ASSERT_TRUE(contains(buf, "\"type\":2"));    // BATT_CRITICO
    TEST_ASSERT_TRUE(contains(buf, "\"atMs\":5000")); // identidade p/ ack por-alerta
}

// ackMatch reconhece só o alerta cujo (node,type,arg,atMs) casa; os demais permanecem.
static void test_ackMatch_singleAlert()
{
    AlertCenter ac;
    Alert a1 = {AlertType::SILENT, 0xAA, 0, 1000};
    Alert a2 = {AlertType::BATT_CRITICO, 0xBB, 0, 5000};
    ac.push(a1);
    ac.push(a2);

    TEST_ASSERT_TRUE(ac.ackMatch(0xBB, AlertType::BATT_CRITICO, 0, 5000)); // casa a2
    char buf[512];
    size_t n = buildAlerts(ac, 6000, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"node\":170"));   // 0xAA continua pendente
    TEST_ASSERT_FALSE(contains(buf, "\"node\":187"));  // 0xBB reconhecido → some

    TEST_ASSERT_FALSE(ac.ackMatch(0xCC, AlertType::SILENT, 0, 9999)); // nada casa → false
}

// unackedCount espelha o filtro de buildAlerts: exclui NONE e acked.
// Alimenta o badge "Alertas" do overview → tem de bater com o tamanho da lista.
static void test_unackedCount_matchesAlertsFilter()
{
    AlertCenter ac;
    ac.push({AlertType::SILENT, 0xAA, 0, 1000, false});
    TEST_ASSERT_EQUAL_UINT(1, ac.unackedCount()); // nada reconhecido
    ac.ackAll();
    TEST_ASSERT_EQUAL_UINT(0, ac.unackedCount());

    ac.push({AlertType::BATT_CRITICO, 0xBB, 0, 5000, false});
    ac.push({AlertType::CMD_FAIL, 0xCC, 0, 8000, false});
    TEST_ASSERT_EQUAL_UINT(2, ac.unackedCount()); // os posteriores ao ack em massa

    ac.ackMatch(0xCC, AlertType::CMD_FAIL, 0, 8000); // ack individual do 0xCC
    TEST_ASSERT_EQUAL_UINT(1, ac.unackedCount());    // resta só 0xBB
}

// O ack em massa era um horário comparado com atMs: depois da volta do millis() (49,7 dias) todo alerta
// novo tinha atMs menor e nascia escondido, no painel e no badge.
static void test_ackAll_doesNotHideAlertsAfterMillisWrap()
{
    AlertCenter ac;
    ac.push({AlertType::SILENT, 0xAA, 0, UINT32_MAX - 1999, false});
    ac.ackAll();
    ac.push({AlertType::CMD_FAIL, 0xCC, 0, UINT32_MAX - 999, false}); // 1 s antes da volta
    ac.push({AlertType::BATT_CRITICO, 0xBB, 0, 500, false});          // depois da volta

    TEST_ASSERT_EQUAL_UINT(2, ac.unackedCount());
    char buf[512];
    TEST_ASSERT_GREATER_THAN(0, buildAlerts(ac, 2000, buf, sizeof(buf)));
    TEST_ASSERT_TRUE(contains(buf, "\"node\":187"));  // 0xBB
    TEST_ASSERT_TRUE(contains(buf, "\"node\":204"));  // 0xCC
    TEST_ASSERT_FALSE(contains(buf, "\"node\":170")); // 0xAA reconhecido
    TEST_ASSERT_TRUE(contains(buf, "\"ageS\":3"));    // 0xCC: 1000 ms antes + 2000 ms depois da volta
}

// ── Fase 8b — controle de nível (boia) ───────────────────────────────────────

static void test_buildLevelControls_shape()
{
    LevelControlTable t;
    LevelRule r{};
    r.id = 1;
    r.sensorNode = 0xa1b2c3d4;
    r.sensorIdx = 2;
    r.ligaQuandoAtivo = true;
    r.targetZoneId = 5;
    r.minOnS = 45;
    r.minOffS = 60;
    r.staleTimeoutS = 120;
    strncpy(r.mensagem, "cisterna baixa", sizeof(r.mensagem) - 1);
    t.upsert(r);
    char buf[512];
    size_t n = IrrigationWeb::buildLevelControls(t, buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    buf[n] = 0;
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"targetZoneId\":5"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"sensorIdx\":2"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"ligaQuandoAtivo\":true"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"minOffS\":60"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "cisterna baixa"));
}

static void test_parseLevelUpsert_ok()
{
    const char *j = "{\"id\":0,\"sensorNode\":2712847316,\"sensorIdx\":2,\"ligaQuandoAtivo\":true,"
                    "\"targetZoneId\":5,\"minOnS\":45,\"minOffS\":60,\"staleTimeoutS\":120,"
                    "\"mensagem\":\"poco\"}";
    LevelRule out{};
    IrrigationWeb::ParseResult pr = IrrigationWeb::parseLevelUpsert(j, strlen(j), out);
    TEST_ASSERT_TRUE(pr.ok);
    TEST_ASSERT_EQUAL_UINT8(0, out.id); // id 0 = servidor aloca
    TEST_ASSERT_EQUAL_HEX32(0xa1b2c3d4, out.sensorNode);
    TEST_ASSERT_EQUAL_UINT8(5, out.targetZoneId);
    TEST_ASSERT_TRUE(out.ligaQuandoAtivo);
    TEST_ASSERT_EQUAL_UINT16(60, out.minOffS);
    TEST_ASSERT_EQUAL_STRING("poco", out.mensagem);
}

static void test_parseLevelUpsert_rejects_no_target()
{
    const char *j = "{\"id\":1,\"sensorNode\":1,\"sensorIdx\":0,\"targetZoneId\":0}";
    LevelRule out{};
    IrrigationWeb::ParseResult pr = IrrigationWeb::parseLevelUpsert(j, strlen(j), out);
    TEST_ASSERT_FALSE(pr.ok);
}

static void test_parseLevelDelete_ok()
{
    const char *j = "{\"id\":3}";
    uint8_t id = 0;
    IrrigationWeb::ParseResult pr = IrrigationWeb::parseLevelDelete(j, strlen(j), id);
    TEST_ASSERT_TRUE(pr.ok);
    TEST_ASSERT_EQUAL_UINT8(3, id);
}

// ── Fase 9 — painel de estação ───────────────────────────────────────────────

// The panel offers what this lists: a valve beyond numValves, or a pin left at -1, does not exist on the board.
static void test_hardwareOf_lists_only_wired_pins()
{
    IrrigationSettings cfg;
    cfg.numValves = 3;
    cfg.pinsHbridgeA[0] = 16;
    cfg.pinsHbridgeA[2] = 4;
    cfg.pinsHbridgeA[3] = 5;
    cfg.pinsGpo[1] = 12;
    cfg.pinsDigitalIn[0] = 34;
    cfg.pinsDigitalIn[3] = 35;
    cfg.sensores[1].pino = 33;
    const BoardHardware h = hardwareOf(cfg);
    TEST_ASSERT_EQUAL_UINT8(3, h.outputCount);
    TEST_ASSERT_TRUE(h.outputs[0].tipo == 0 && h.outputs[0].index == 0);
    TEST_ASSERT_TRUE(h.outputs[1].tipo == 0 && h.outputs[1].index == 2);
    TEST_ASSERT_TRUE(h.outputs[2].tipo == 1 && h.outputs[2].index == 1);
    TEST_ASSERT_EQUAL_UINT8(0x09, h.inputMask);
    TEST_ASSERT_EQUAL_UINT8(0x02, h.sensorMask);
}

static void test_buildStations_emits_rssi_config_outputs()
{
    StationView v = {};
    v.node = 0x3333;
    v.name = "Casa";
    v.rssiDbm = -72;
    v.hbMinutes = 15;
    v.vbatAvisoCentiV = 1220;
    v.vbatCriticaCentiV = 1180;
    v.outputCount = 2;
    v.outputs[0] = {0, 0}; // válvula 0
    v.outputs[1] = {1, 1}; // gpo 1
    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, buildStations(&v, 1, buf, sizeof(buf)));
    TEST_ASSERT_TRUE(contains(buf, "\"rssiDbm\":-72"));
    TEST_ASSERT_TRUE(contains(buf, "\"hbMinutes\":15"));
    TEST_ASSERT_TRUE(contains(buf, "\"vbatAvisoCentiV\":1220"));
    TEST_ASSERT_TRUE(contains(buf, "\"vbatCriticaCentiV\":1180"));
    TEST_ASSERT_TRUE(contains(buf, "\"outputs\":[{\"tipo\":0,\"index\":0},{\"tipo\":1,\"index\":1}]"));
}

static void test_parseStationConfig_ok()
{
    const char *j =
        "{\"node\":123,\"hbMinutes\":15,\"vbatAvisoCentiV\":1200,\"vbatCriticaCentiV\":1150,"
        "\"latE7\":-229068000,\"lonE7\":-470616000}";
    StationConfigReq r;
    ParseResult pr = parseStationConfig(j, strlen(j), r);
    TEST_ASSERT_TRUE(pr.ok);
    TEST_ASSERT_EQUAL_UINT32(123, r.node);
    TEST_ASSERT_EQUAL_UINT16(15, r.hbMinutes);
    TEST_ASSERT_EQUAL_UINT16(1200, r.vbatAvisoCentiV);
    TEST_ASSERT_EQUAL_UINT16(1150, r.vbatCriticaCentiV);
    TEST_ASSERT_EQUAL_INT32(-229068000, r.latE7);
    TEST_ASSERT_EQUAL_INT32(-470616000, r.lonE7);
}

static void test_parseStationConfig_rejects_aviso_le_critica()
{
    const char *j =
        "{\"node\":1,\"hbMinutes\":10,\"vbatAvisoCentiV\":1150,\"vbatCriticaCentiV\":1200,\"latE7\":0,\"lonE7\":0}";
    StationConfigReq r;
    ParseResult pr = parseStationConfig(j, strlen(j), r);
    TEST_ASSERT_FALSE(pr.ok);
}

static void test_parseStationConfig_rejects_bad_hb()
{
    const char *j =
        "{\"node\":1,\"hbMinutes\":0,\"vbatAvisoCentiV\":1220,\"vbatCriticaCentiV\":1180,\"latE7\":0,\"lonE7\":0}";
    StationConfigReq r;
    ParseResult pr = parseStationConfig(j, strlen(j), r);
    TEST_ASSERT_FALSE(pr.ok);
}

static void test_parseStationDelete_ok()
{
    const char *j = "{\"node\":48879}";
    uint32_t node = 0;
    ParseResult pr = parseStationDelete(j, strlen(j), node);
    TEST_ASSERT_TRUE(pr.ok);
    TEST_ASSERT_EQUAL_UINT32(48879, node);
}

static void test_parseStationDelete_rejects_zero()
{
    const char *j = "{\"node\":0}";
    uint32_t node = 1;
    ParseResult pr = parseStationDelete(j, strlen(j), node);
    TEST_ASSERT_FALSE(pr.ok);
}

static void test_parseStationPulse_ok()
{
    const char *j = "{\"node\":7,\"tipo\":1,\"index\":0,\"durationS\":10}";
    StationPulseReq r;
    ParseResult pr = parseStationPulse(j, strlen(j), r);
    TEST_ASSERT_TRUE(pr.ok);
    TEST_ASSERT_EQUAL_UINT32(7, r.node);
    TEST_ASSERT_EQUAL_UINT8(1, r.tipo);
    TEST_ASSERT_EQUAL_UINT8(0, r.index);
    TEST_ASSERT_EQUAL_UINT16(10, r.durationS);
}

static void test_parseStationPulse_rejects_bad_tipo()
{
    const char *j = "{\"node\":7,\"tipo\":2,\"index\":0}";
    StationPulseReq r;
    ParseResult pr = parseStationPulse(j, strlen(j), r);
    TEST_ASSERT_FALSE(pr.ok);
}

// ── Sistema restore — importBackupTables ──────────────────────────────────────

static void test_import_config_tables_ok()
{
    // Envelope §5.5 mínimo com sub-objeto "config" (como buildClientBackup gera).
    // parseZoneUpsert requer: id(1..255), name(não vazio), node(inteiro!=0),
    //   tipo(0|1), index(0..7), maxMin(1..120), padraoMin(1..maxMin).
    // parseGroupUpsert requer: id(0..8), zonas([inteiros]!=vazio), minOpen>=1,
    //   maxOpen==0 ou >=minOpen.
    const char *env =
        "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":[{"
        "\"id\":\"faz1\",\"gateway\":\"!a1b2c3d4\","
        "\"canal\":{\"psk_b64\":\"AAAA\"},"
        "\"config\":{"
          "\"zonas\":[{\"id\":3,\"name\":\"Horta\",\"node\":16,\"tipo\":0,\"index\":0,\"maxMin\":120,\"padraoMin\":20}],"
          "\"programas\":[],"
          "\"intertravamentos\":[],"
          "\"grupos\":[{\"id\":1,\"nome\":\"G1\",\"zonas\":[3],\"minOpen\":1,\"maxOpen\":1}]"
        "}"
        "}]}";
    ConfigTables t;
    ImportCounts c;
    char err[96] = {0};
    bool ok = importBackupTables(env, strlen(env), t, c, err, sizeof(err));
    TEST_ASSERT_TRUE_MESSAGE(ok, err);
    TEST_ASSERT_EQUAL_UINT8(1, c.n[SEC_ZONAS]);
    TEST_ASSERT_EQUAL_UINT8(0, c.n[SEC_PROGRAMAS]);
    TEST_ASSERT_EQUAL_UINT8(0, c.n[SEC_INTERTRAVAMENTOS]);
    TEST_ASSERT_EQUAL_UINT8(1, c.n[SEC_GRUPOS]);
    TEST_ASSERT_NOT_NULL(t.zones.byId(3));
}

static void test_import_rejects_bad_envelope()
{
    const char *bad = "{\"fmt\":\"nope\"}";
    ConfigTables t;
    ImportCounts c;
    char err[96] = {0};
    bool ok = importBackupTables(bad, strlen(bad), t, c, err, sizeof(err));
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_EQUAL_size_t(0, t.zones.count());
}

// Dois elementos de zona no mesmo array: cada um deve ser parseado com seu próprio
// slice NUL-terminado, sem vazar o node de um elemento para o vizinho.
static void test_import_two_zones_isolated()
{
    // Zona 1: node=0x0010 (16)  Zona 2: node=0x0020 (32) — valores distintos.
    const char *env =
        "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":[{"
        "\"id\":\"faz1\",\"gateway\":\"!a1b2c3d4\","
        "\"canal\":{\"psk_b64\":\"AAAA\"},"
        "\"config\":{"
          "\"zonas\":["
            "{\"id\":1,\"name\":\"Horta\",\"node\":16,\"tipo\":0,\"index\":0,\"maxMin\":60,\"padraoMin\":20},"
            "{\"id\":2,\"name\":\"Pomar\",\"node\":32,\"tipo\":0,\"index\":1,\"maxMin\":60,\"padraoMin\":20}"
          "],"
          "\"programas\":[],"
          "\"intertravamentos\":[],"
          "\"grupos\":[]"
        "}"
        "}]}";
    ConfigTables t;
    ImportCounts c;
    char err[96] = {0};
    bool ok = importBackupTables(env, strlen(env), t, c, err, sizeof(err));
    TEST_ASSERT_TRUE_MESSAGE(ok, err);
    TEST_ASSERT_EQUAL_UINT8(2, c.n[SEC_ZONAS]);
    // Cada zona deve existir com o seu próprio node — sem contaminação cruzada de slice.
    const Zone *z1 = t.zones.byId(1);
    const Zone *z2 = t.zones.byId(2);
    TEST_ASSERT_NOT_NULL(z1);
    TEST_ASSERT_NOT_NULL(z2);
    TEST_ASSERT_EQUAL_HEX32(16u, z1->node);  // 0x10
    TEST_ASSERT_EQUAL_HEX32(32u, z2->node);  // 0x20 — não deve ter "herdado" node da zona 1
}

static void test_buildTimeStatus_ntp()
{
    TimeStatusCtx c = {};
    c.nowEpoch = 1754500320;
    c.quality = 3; // RTCQualityNTP
    c.ntpServer = "pool.ntp.org";
    c.lastSyncS = 120;
    c.tz = "<-03>3";
    c.staUp = true;
    char buf[512];
    size_t n = buildTimeStatus(c, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE(contains(buf, "\"nowEpoch\":1754500320"));
    TEST_ASSERT_TRUE(contains(buf, "\"hasRtc\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"source\":\"ntp\""));
    TEST_ASSERT_TRUE(contains(buf, "\"ntpServer\":\"pool.ntp.org\""));
    TEST_ASSERT_TRUE(contains(buf, "\"lastSyncS\":120"));
    TEST_ASSERT_TRUE(contains(buf, "\"tz\":\"<-03>3\""));
    TEST_ASSERT_TRUE(contains(buf, "\"tzLabel\":\"America/Sao_Paulo\""));
    TEST_ASSERT_TRUE(contains(buf, "\"staUp\":true"));
}

static void test_buildTimeStatus_manual_and_none()
{
    TimeStatusCtx c = {};
    c.nowEpoch = 1754500320;
    c.quality = 1; // RTCQualityDevice -> manual
    c.lastSyncS = -1;
    c.tz = "GMT0";
    char buf[512];
    TEST_ASSERT_GREATER_THAN(0, buildTimeStatus(c, buf, sizeof(buf)));
    TEST_ASSERT_TRUE(contains(buf, "\"source\":\"manual\""));
    TEST_ASSERT_TRUE(contains(buf, "\"lastSyncS\":-1"));
    TEST_ASSERT_TRUE(contains(buf, "\"tzLabel\":\"UTC\""));

    TimeStatusCtx z = {};
    z.nowEpoch = 0; z.quality = 0; z.tz = "";
    char buf2[512];
    TEST_ASSERT_GREATER_THAN(0, buildTimeStatus(z, buf2, sizeof(buf2)));
    TEST_ASSERT_TRUE(contains(buf2, "\"source\":\"none\""));
    TEST_ASSERT_TRUE(contains(buf2, "\"hasRtc\":false"));
    TEST_ASSERT_TRUE(contains(buf2, "\"tzLabel\":\"Personalizado\""));
}

static void test_tzPresets_lookup()
{
    TEST_ASSERT_TRUE(tzIsValidPreset("<-03>3"));
    TEST_ASSERT_TRUE(tzIsValidPreset("GMT0"));
    TEST_ASSERT_FALSE(tzIsValidPreset("Europe/Paris"));
    TEST_ASSERT_EQUAL_STRING("America/Manaus", tzLabelFor("<-04>4"));
    TEST_ASSERT_EQUAL_STRING("Personalizado", tzLabelFor("bogus"));
}

static void test_parseTimeSet_ok()
{
    const char *j = "{\"epoch\":1754500320}";
    uint32_t epoch = 0;
    ParseResult r = parseTimeSet(j, strlen(j), epoch);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT32(1754500320u, epoch);
}
static void test_parseTimeSet_rejectsImplausible()
{
    const char *j = "{\"epoch\":100}"; // antes de 2020 -> inválido
    uint32_t epoch = 0;
    ParseResult r = parseTimeSet(j, strlen(j), epoch);
    TEST_ASSERT_FALSE(r.ok);
}
static void test_parseTimezone_ok_and_reject()
{
    char tz[40] = {0};
    const char *ok = "{\"tz\":\"<-03>3\"}";
    ParseResult r = parseTimezone(ok, strlen(ok), tz, sizeof(tz));
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_STRING("<-03>3", tz);

    char tz2[40] = {0};
    const char *bad = "{\"tz\":\"Europe/Paris\"}"; // fora do preset
    ParseResult r2 = parseTimezone(bad, strlen(bad), tz2, sizeof(tz2));
    TEST_ASSERT_FALSE(r2.ok);
}

// ── Modo Remoto — Task 5 ─────────────────────────────────────────────────────

static void test_parseRemoteUpsert_and_validate()
{
    const char *j = "{\"id\":0,\"enabled\":true,\"targetZoneId\":5,"
                    "\"triggers\":[{\"node\":170,\"inputIdx\":2,\"ledSlot\":0},"
                    "{\"node\":187,\"inputIdx\":3,\"ledSlot\":255}]}";
    IrrigationWeb::RemoteUpsertReq u{};
    TEST_ASSERT_TRUE(IrrigationWeb::parseRemoteUpsert(j, strlen(j), u));
    TEST_ASSERT_EQUAL_UINT8(5, u.targetZoneId);
    TEST_ASSERT_EQUAL_UINT8(2, u.triggerCount);
    TEST_ASSERT_EQUAL_HEX32(170, u.triggers[0].node);
    TEST_ASSERT_EQUAL_UINT8(0, u.triggers[0].ledSlot);
    TEST_ASSERT_TRUE(IrrigationWeb::validateRemoteTriggers(u));

    IrrigationWeb::RemoteUpsertReq dup = u; // mesmo nó nos 2 gatilhos → inválido
    dup.triggers[1].node = 170;
    TEST_ASSERT_FALSE(IrrigationWeb::validateRemoteTriggers(dup));

    IrrigationWeb::RemoteUpsertReq empty{};
    empty.targetZoneId = 5;
    TEST_ASSERT_FALSE(IrrigationWeb::validateRemoteTriggers(empty)); // sem gatilho
}

static void test_buildRemoteStatus_dedupByOutput()
{
    ZoneTable z;
    Zone zz; zz.id = 5; snprintf(zz.name, sizeof(zz.name), "Bomba"); zz.node = 170;
    z.upsert(zz);
    RemoteButtonTable t;
    RemoteAssoc a1; a1.id = 1; a1.targetZoneId = 5; a1.triggers[0] = {170, 2, 0}; t.upsert(a1);
    RemoteAssoc a2; a2.id = 2; a2.targetZoneId = 5; a2.triggers[0] = {187, 3, 1}; t.upsert(a2);
    bool open[256] = {false}; open[5] = true;
    char buf[1024];
    size_t n = IrrigationWeb::buildRemoteStatus(buf, sizeof(buf), t, z, open);
    TEST_ASSERT_TRUE(n > 0);
    // saída 5 aparece UMA vez apesar de 2 associações
    const char *first = strstr(buf, "\"targetZoneId\":5");
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NULL(strstr(first + 1, "\"targetZoneId\":5"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"on\":true"));
}

// ── UI-Task 1 — buildAcionamento ─────────────────────────────────────────────

// selfNode deve ser o primeiro nó no array, com isSelf:true.
static void test_buildAcionamento_selfNode_first()
{
    ZoneTable zones;
    RemoteButtonTable rbt;
    IrrigationSettings settings;
    StationRegistry stations;
    StationTelemetryCache cache;
    bool liveActive[IrrigationSettings::MAX_DIGITAL_IN] = {false, false, false, false};

    char buf[2048];
    size_t n = buildAcionamento(buf, sizeof(buf), 0xDEADBEEFu, "Gateway", zones, rbt, settings, stations, cache, liveActive);
    TEST_ASSERT_GREATER_THAN(0, n);
    // nodes[] deve existir e selfNode aparecer primeiro com isSelf:true
    TEST_ASSERT_TRUE(contains(buf, "\"nodes\":[{"));
    TEST_ASSERT_TRUE(contains(buf, "\"node\":3735928559")); // 0xDEADBEEF
    TEST_ASSERT_TRUE(contains(buf, "\"isSelf\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"name\":\"Gateway\""));
}

// Entrada local em modo FOLLOW ligada a zona via RemoteButtonTable:
// mode==1 (FOLLOW), targetZoneId e zoneName corretos, driving conforme active.
static void test_buildAcionamento_follow_mode_zone()
{
    ZoneTable zones;
    Zone z; z.id = 3; snprintf(z.name, sizeof(z.name), "Canteiro"); z.node = 0x1111; z.tipo = 0; z.index = 0;
    zones.upsert(z);

    RemoteButtonTable rbt;
    RemoteAssoc assoc; assoc.id = 1; assoc.enabled = 1; assoc.targetZoneId = 3;
    assoc.triggers[0] = {0xABCD0000u, 0, 255}; // node=0xABCD0000, inputIdx=0
    rbt.upsert(assoc);

    IrrigationSettings settings;
    settings.digitalInMode[0] = InputMode::FOLLOW; // mode=1
    settings.digitalInActiveLow = 0; // invertido=false

    StationRegistry stations;
    StationTelemetryCache cache;
    bool liveActive[IrrigationSettings::MAX_DIGITAL_IN] = {true, false, false, false};

    char buf[2048];
    size_t n = buildAcionamento(buf, sizeof(buf), 0xABCD0000u, "GW-Test", zones, rbt, settings, stations, cache, liveActive);
    TEST_ASSERT_GREATER_THAN(0, n);
    // nó local primeiro, isSelf=true
    TEST_ASSERT_TRUE(contains(buf, "\"isSelf\":true"));
    // input[0]: mode=1 (FOLLOW)
    TEST_ASSERT_TRUE(contains(buf, "\"mode\":1"));
    // targetZoneId=3, zoneName=Canteiro
    TEST_ASSERT_TRUE(contains(buf, "\"targetZoneId\":3"));
    TEST_ASSERT_TRUE(contains(buf, "\"zoneName\":\"Canteiro\""));
    // active=true, driving=true (mode!=DISABLED && active)
    TEST_ASSERT_TRUE(contains(buf, "\"active\":true"));
    TEST_ASSERT_TRUE(contains(buf, "\"driving\":true"));
    // invertido=false
    TEST_ASSERT_TRUE(contains(buf, "\"invertido\":false"));
}

// Estação com inputCount==0 não deve aparecer no JSON (não reportou ainda → DESCONHECIDA).
static void test_buildAcionamento_station_inputCount_zero_omitted()
{
    ZoneTable zones;
    RemoteButtonTable rbt;
    IrrigationSettings settings;
    StationRegistry stations;
    StationTelemetryCache cache;
    TEST_ASSERT_TRUE(stations.registerPaired(0xBBBBu, "", 0));

    // Estação com inputCount=0 (não reportou ainda)
    StationTelemetry tel; tel.node = 0xBBBBu; tel.inputCount = 0;
    cache.update(tel);

    bool liveActive[IrrigationSettings::MAX_DIGITAL_IN] = {false, false, false, false};
    char buf[2048];
    size_t n = buildAcionamento(buf, sizeof(buf), 0x1111u, "GW", zones, rbt, settings, stations, cache, liveActive);
    TEST_ASSERT_GREATER_THAN(0, n);
    // Estação 0xBBBB não deve aparecer (inputCount==0)
    TEST_ASSERT_FALSE(contains(buf, "\"node\":48059")); // 0xBBBB = 48059
    // Apenas o nó local deve estar presente
    TEST_ASSERT_TRUE(contains(buf, "\"isSelf\":true"));
}

// A board that only asked to pair (or was removed) still reports: its inputs are not offered until it is a station.
static void test_buildAcionamento_lists_only_paired_stations()
{
    ZoneTable zones;
    RemoteButtonTable rbt;
    IrrigationSettings settings;
    StationRegistry stations;
    StationTelemetryCache cache;
    StationTelemetry tel;
    tel.node = 0xBBBBu;
    tel.inputCount = 2;
    cache.update(tel);
    const bool liveActive[IrrigationSettings::MAX_DIGITAL_IN] = {false, false, false, false};
    char buf[2048];

    TEST_ASSERT_GREATER_THAN(
        0, buildAcionamento(buf, sizeof(buf), 0x1111u, "GW", zones, rbt, settings, stations, cache, liveActive));
    TEST_ASSERT_FALSE(contains(buf, "\"node\":48059"));

    TEST_ASSERT_TRUE(stations.registerPaired(0xBBBBu, "", 0));
    TEST_ASSERT_GREATER_THAN(
        0, buildAcionamento(buf, sizeof(buf), 0x1111u, "GW", zones, rbt, settings, stations, cache, liveActive));
    TEST_ASSERT_TRUE(contains(buf, "\"node\":48059"));

    TEST_ASSERT_TRUE(stations.removeByNode(0xBBBBu));
    TEST_ASSERT_GREATER_THAN(
        0, buildAcionamento(buf, sizeof(buf), 0x1111u, "GW", zones, rbt, settings, stations, cache, liveActive));
    TEST_ASSERT_FALSE(contains(buf, "\"node\":48059"));
}

// ── UI-Task 2 — parseAcionamentoEntrada / parseAcionamentoEntradaDelete ─────────

static void test_parseAcionamentoEntrada_ok()
{
    const char *j = "{\"node\":123,\"i\":1,\"mode\":2,\"invertido\":true,\"targetZoneId\":5}";
    AcionamentoEntradaReq out{};
    ParseResult r = parseAcionamentoEntrada(j, strlen(j), out);
    TEST_ASSERT_TRUE_MESSAGE(r.ok, r.errorCount ? r.errors[0].msg : "ok");
    TEST_ASSERT_EQUAL_UINT32(123, out.node);
    TEST_ASSERT_EQUAL_UINT8(1, out.i);
    TEST_ASSERT_EQUAL_UINT8(2, out.mode);
    TEST_ASSERT_TRUE(out.invertido);
    TEST_ASSERT_EQUAL_UINT8(5, out.targetZoneId);
}

static void test_parseAcionamentoEntrada_rejects_bad_mode()
{
    const char *j = "{\"node\":123,\"i\":0,\"mode\":9,\"invertido\":false,\"targetZoneId\":0}";
    AcionamentoEntradaReq out{};
    ParseResult r = parseAcionamentoEntrada(j, strlen(j), out);
    TEST_ASSERT_FALSE(r.ok);
}

static void test_parseAcionamentoEntrada_rejects_bad_i()
{
    const char *j = "{\"node\":123,\"i\":7,\"mode\":1,\"invertido\":false,\"targetZoneId\":0}";
    AcionamentoEntradaReq out{};
    ParseResult r = parseAcionamentoEntrada(j, strlen(j), out);
    TEST_ASSERT_FALSE(r.ok);
}

static void test_parseAcionamentoEntrada_invertido_false_targetZone_zero()
{
    const char *j = "{\"node\":456,\"i\":3,\"mode\":5,\"invertido\":false,\"targetZoneId\":0}";
    AcionamentoEntradaReq out{};
    ParseResult r = parseAcionamentoEntrada(j, strlen(j), out);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT32(456, out.node);
    TEST_ASSERT_EQUAL_UINT8(3, out.i);
    TEST_ASSERT_EQUAL_UINT8(5, out.mode);
    TEST_ASSERT_FALSE(out.invertido);
    TEST_ASSERT_EQUAL_UINT8(0, out.targetZoneId);
}

static void test_parseAcionamentoEntrada_rejects_node_zero()
{
    const char *j = "{\"node\":0,\"i\":0,\"mode\":1,\"invertido\":false,\"targetZoneId\":0}";
    AcionamentoEntradaReq out{};
    ParseResult r = parseAcionamentoEntrada(j, strlen(j), out);
    TEST_ASSERT_FALSE(r.ok);
}

static void test_parseAcionamentoEntradaDelete_ok()
{
    const char *j = "{\"node\":999,\"i\":2}";
    uint32_t node = 0; uint8_t idx = 99;
    ParseResult r = parseAcionamentoEntradaDelete(j, strlen(j), node, idx);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL_UINT32(999, node);
    TEST_ASSERT_EQUAL_UINT8(2, idx);
}

static void test_parseAcionamentoEntradaDelete_rejects_bad_i()
{
    const char *j = "{\"node\":1,\"i\":4}"; // i=4 invalido
    uint32_t node = 0; uint8_t idx = 0;
    ParseResult r = parseAcionamentoEntradaDelete(j, strlen(j), node, idx);
    TEST_ASSERT_FALSE(r.ok);
}

// ── Estado ao vivo do painel ─────────────────────────────────────────────────

static void test_overview_live_fields()
{
    OverviewCtx c = {};
    c.running = 1;
    c.runningZoneId = 3;
    c.runningRemainS = 61;
    c.openCount = 2;
    c.nowEpoch = 1754500320;
    char buf[512];
    TEST_ASSERT_GREATER_THAN(0, buildOverview(c, buf, sizeof(buf)));
    TEST_ASSERT_TRUE(contains(buf, "\"runningRemainMin\":2,")); // rounded up
    TEST_ASSERT_TRUE(contains(buf, "\"runningRemainS\":61,"));
    TEST_ASSERT_TRUE(contains(buf, "\"openCount\":2,"));
    TEST_ASSERT_TRUE(contains(buf, "\"nowEpoch\":1754500320"));
}

// hOverview builds on a 512-byte stack buffer.
static void test_overview_worst_case_fits_handler_buffer()
{
    OverviewCtx c = {};
    c.stationCount = c.alertCount = c.pairingSecondsLeft = 0xFFFF;
    c.running = c.runningZoneId = c.openCount = 0xFF;
    c.pairingNodeId = c.selfNode = c.nowEpoch = c.runningRemainS = 0xFFFFFFFF;
    char buf[512];
    TEST_ASSERT_GREATER_THAN(0, buildOverview(c, buf, sizeof(buf)));
}

static void test_stations_heard_flag()
{
    StationView v[2] = {};
    v[0].node = 1;
    v[0].heard = true;
    v[1].node = 2;
    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, buildStations(v, 2, buf, sizeof(buf)));
    const char *second = strstr(buf, "\"node\":2");
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_TRUE(contains(buf, "\"heard\":true"));
    TEST_ASSERT_TRUE(contains(second, "\"heard\":false,\"secsSinceHeard\":0"));
}

static void test_zones_live_state()
{
    ZoneTable t;
    Zone z;
    z.id = 1;
    z.node = 0x1111;
    t.upsert(z);
    z.id = 2;
    t.upsert(z);
    ZoneLive live[ZoneTable::MAX];
    live[1] = {true, 90};
    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, buildZones(t, live, buf, sizeof(buf)));
    const char *second = strstr(buf, "\"id\":2");
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_TRUE(contains(buf, "\"aberta\":false,\"restanteS\":0"));
    TEST_ASSERT_TRUE(contains(second, "\"aberta\":true,\"restanteS\":90"));
}

// Backups reuse buildZones: live state is not configuration and must not be exported.
static void test_zones_backup_has_no_live_state()
{
    ZoneTable t;
    Zone z;
    z.id = 1;
    t.upsert(z);
    char buf[512];
    TEST_ASSERT_GREATER_THAN(0, buildZones(t, nullptr, buf, sizeof(buf)));
    TEST_ASSERT_FALSE(contains(buf, "aberta"));
    TEST_ASSERT_FALSE(contains(buf, "restanteS"));
}

// Both lists are sent from the shared ScratchBuffer; quotes in names double in size when escaped.
static void test_full_tables_fit_scratch_buffer()
{
    static char buf[ScratchBuffer::SIZE];
    ZoneTable t;
    ZoneLive live[ZoneTable::MAX];
    for (size_t i = 0; i < ZoneTable::MAX; i++) {
        Zone z;
        z.id = (uint8_t)(255 - i);
        memset(z.name, '"', sizeof(z.name) - 1);
        z.node = 0xFFFFFFFF;
        z.tipo = z.index = 0xFF;
        z.maxMin = z.padraoMin = 0xFFFF;
        TEST_ASSERT_TRUE(t.upsert(z));
        live[i] = {false, 0xFFFFFFFF};
    }
    const size_t n = buildZones(t, live, buf, sizeof(buf));
    printf("zones max = %u bytes\n", (unsigned)n);
    TEST_ASSERT_GREATER_THAN(0, n);
}

static void test_parseCommand_close_all()
{
    WebCommand c;
    const char *j = "{\"kind\":\"close_all\"}";
    TEST_ASSERT_TRUE(parseCommand(j, strlen(j), c).ok);
    TEST_ASSERT_EQUAL(CmdKind::CLOSE_ALL, c.kind);
}

// ── Names with accents ───────────────────────────────────────────────────────
// 15 letters with accents need more than 15 bytes: the name was refused as empty, or stored with half a character.

static void test_getText_cuts_between_characters()
{
    const char *j = "{\"a\":\"Irrigação do Pomar\",\"b\":\"xxxxxxxxxxxxxxç\",\"c\":\"abc\",\"d\":\"sem fim";
    JsonReader rd(j, strlen(j));
    char out[16];
    TEST_ASSERT_TRUE(rd.getText("a", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("Irrigação do ", out); // 14 bytes
    TEST_ASSERT_FALSE(rd.getStr("a", out, sizeof(out)));
    TEST_ASSERT_TRUE(rd.getText("b", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("xxxxxxxxxxxxxx", out); // the "ç" would take bytes 15 and 16
    TEST_ASSERT_TRUE(rd.getText("c", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("abc", out);
    TEST_ASSERT_FALSE(rd.getText("d", out, sizeof(out)));
    TEST_ASSERT_FALSE(rd.getText("e", out, sizeof(out)));
}

static void test_long_accented_text_accepted_in_every_form()
{
    Zone z;
    const char *jz = "{\"id\":1,\"name\":\"Válvula do sótão\",\"node\":1,\"tipo\":0,\"index\":0,\"maxMin\":30,\"padraoMin\":15}";
    TEST_ASSERT_TRUE(parseZoneUpsert(jz, strlen(jz), z).ok);
    TEST_ASSERT_EQUAL_STRING("Válvula do só", z.name);

    HydraulicGroup g;
    const char *jg = "{\"id\":0,\"nome\":\"Irrigação áéíóú\",\"zonas\":[1]}";
    TEST_ASSERT_TRUE(parseGroupUpsert(jg, strlen(jg), g).ok);
    TEST_ASSERT_EQUAL_STRING("Irrigação á", g.name);

    InterlockRule r;
    const char *ji = "{\"id\":1,\"mensagem\":\"Pressão baixa na tubulação\"}";
    TEST_ASSERT_TRUE(parseInterlockUpsert(ji, strlen(ji), r).ok);
    TEST_ASSERT_EQUAL_STRING("Pressão baixa na tubul", r.mensagem);

    LevelRule l;
    const char *jl = "{\"id\":0,\"sensorNode\":1,\"targetZoneId\":2,\"mensagem\":\"Caixa d'água não enche já\"}";
    TEST_ASSERT_TRUE(parseLevelUpsert(jl, strlen(jl), l).ok);
    TEST_ASSERT_EQUAL_STRING("Caixa d'água não ench", l.mensagem);

    uint32_t node;
    uint8_t idx;
    char name[16];
    const char *js = "{\"node\":1,\"sensor\":0,\"nome\":\"Pressão da linhá\"}";
    TEST_ASSERT_TRUE(parseSensorName(js, strlen(js), node, idx, name, sizeof(name)).ok);
    TEST_ASSERT_EQUAL_STRING("Pressão da lin", name);
}

// Older versions stored names cut in the middle of a character; the reply must still be valid UTF-8.
static void test_jsonWriter_drops_broken_utf8()
{
    char buf[128];
    JsonWriter w(buf, sizeof(buf));
    w.beginArray();
    w.str("ação");
    w.str("a\xC3");     // cut
    w.str("a\xE2\x82"); // cut
    w.str("\xA7"
          "b"); // stray continuation
    w.str("\xC0\xAF"
          "c"); // overlong
    w.str("\xED\xA0\x80"
          "d"); // surrogate
    w.str("€\xF0\x9F\x92\xA7");
    w.endArray();
    TEST_ASSERT_GREATER_THAN(0, w.done());
    TEST_ASSERT_EQUAL_STRING("[\"ação\",\"a\",\"a\",\"b\",\"c\",\"d\",\"€\xF0\x9F\x92\xA7\"]", buf);
}

// ── Station name ─────────────────────────────────────────────────────────────

static void test_parseStationConfig_name_is_optional()
{
    StationConfigReq r;
    const char *full = "{\"node\":1,\"name\":\"Pomar\",\"hbMinutes\":10,\"vbatAvisoCentiV\":1220,\"vbatCriticaCentiV\":1180}";
    TEST_ASSERT_TRUE(parseStationConfig(full, strlen(full), r).ok);
    TEST_ASSERT_TRUE(r.hasName && r.hasConfig);
    TEST_ASSERT_EQUAL_STRING("Pomar", r.name);

    const char *old = "{\"node\":1,\"hbMinutes\":10,\"vbatAvisoCentiV\":1220,\"vbatCriticaCentiV\":1180}";
    TEST_ASSERT_TRUE(parseStationConfig(old, strlen(old), r).ok);
    TEST_ASSERT_FALSE(r.hasName); // absent keeps the current name

    const char *clear = "{\"node\":1,\"name\":\"\"}";
    TEST_ASSERT_TRUE(parseStationConfig(clear, strlen(clear), r).ok);
    TEST_ASSERT_TRUE(r.hasName);
    TEST_ASSERT_FALSE(r.hasConfig);
    TEST_ASSERT_EQUAL_STRING("", r.name);

    const char *partial = "{\"node\":1,\"name\":\"x\",\"hbMinutes\":10}";
    TEST_ASSERT_FALSE(parseStationConfig(partial, strlen(partial), r).ok);
    TEST_ASSERT_FALSE(parseStationConfig("{\"node\":1}", 10, r).ok);
}

// ── Zone still referenced ────────────────────────────────────────────────────
// The panel gives the lowest free id to the next zone, which would inherit whatever still points to the old one.

static void test_zoneInUse_reports_who_can_open_it()
{
    HydraulicGroupTable groups;
    LevelControlTable levels;
    ProgramScheduler sched;
    RemoteButtonTable remotes;
    char where[32];
    auto used = [&](uint8_t id) { return zoneInUse(id, groups, levels, sched, remotes, where, sizeof(where)); };
    TEST_ASSERT_FALSE(used(1));

    HydraulicGroup g;
    g.id = 1;
    strcpy(g.name, "Horta");
    g.bombaZoneId = 9;
    g.zoneIds[0] = 1;
    g.zoneCount = 1;
    TEST_ASSERT_TRUE(groups.upsert(g));
    TEST_ASSERT_TRUE(used(1));
    TEST_ASSERT_EQUAL_STRING("no grupo Horta", where);
    TEST_ASSERT_TRUE(used(9)); // pump

    LevelRule l;
    l.id = 1;
    l.sensorNode = 5;
    l.targetZoneId = 2;
    TEST_ASSERT_TRUE(levels.upsert(l));
    TEST_ASSERT_TRUE(used(2));
    TEST_ASSERT_EQUAL_STRING("no controle de nível", where);

    Program p;
    p.id = 4;
    p.stepCount = 1;
    p.steps[0] = {3, 10};
    p.steps[1] = {5, 10}; // beyond stepCount
    TEST_ASSERT_TRUE(sched.upsert(p));
    TEST_ASSERT_TRUE(used(3));
    TEST_ASSERT_EQUAL_STRING("no programa 4", where);
    TEST_ASSERT_FALSE(used(5));

    RemoteAssoc a;
    a.id = 1;
    a.targetZoneId = 6;
    a.triggers[0].node = 7;
    TEST_ASSERT_TRUE(remotes.upsert(a));
    TEST_ASSERT_TRUE(used(6));
    TEST_ASSERT_EQUAL_STRING("numa entrada de acionamento", where);
}

// ── Replies larger than the shared buffer ────────────────────────────────────

struct Collected {
    std::string text;
    size_t blocks = 0;
    size_t failAt = 0; // 0 = never
};
static bool collect(void *ctx, const char *data, size_t n)
{
    auto *c = static_cast<Collected *>(ctx);
    if (++c->blocks == c->failAt)
        return false;
    c->text.append(data, n);
    return true;
}

static const char *const WORST_NAME = "\"\"\"\"\"\"\"\"\"\"\"\"\"\"\""; // 15 quotes: each one becomes two bytes

static void fillWorstStations(StationView (&v)[StationRegistry::MAX])
{
    for (auto &s : v) {
        s.node = s.secsSinceHeard = 0xFFFFFFFF;
        s.name = WORST_NAME;
        s.sync = SyncState::INALCANCAVEL;
        s.vbatCentiV = s.vpanelCentiV = s.rebootCount = s.hbMinutes = s.vbatAvisoCentiV = s.vbatCriticaCentiV = 0xFFFF;
        s.snrQuarterDb = -128;
        s.rssiDbm = -32768;
        s.flags = 0xFF;
        s.lat = s.lon = -18000000;
        s.outputCount = StationView::MAX_OUTPUTS;
    }
}

static void test_stations_at_maximum_are_sent_in_blocks()
{
    StationView v[StationRegistry::MAX];
    fillWorstStations(v);
    static char whole[16384];
    const size_t n = buildStations(v, StationRegistry::MAX, whole, sizeof(whole));
    printf("stations max = %u bytes\n", (unsigned)n);
    static char scratch[8193];                    // the shared buffer of a board without PSRAM
    TEST_ASSERT_GREATER_THAN(sizeof(scratch), n); // why it answered 500
    TEST_ASSERT_EQUAL_UINT(0, buildStations(v, StationRegistry::MAX, scratch, sizeof(scratch)));

    Collected out;
    char chunk[512]; // = sendStreamed
    JsonWriter w(chunk, sizeof(chunk), collect, &out);
    writeStations(w, v, StationRegistry::MAX);
    TEST_ASSERT_EQUAL_UINT(n, w.done());
    TEST_ASSERT_EQUAL_UINT(n, out.text.size());
    TEST_ASSERT_TRUE(out.text == whole); // same JSON, byte by byte
}

static void test_blocks_stop_when_the_client_is_gone()
{
    StationView v[StationRegistry::MAX];
    fillWorstStations(v);
    Collected out;
    out.failAt = 3;
    char chunk[512];
    JsonWriter w(chunk, sizeof(chunk), collect, &out);
    writeStations(w, v, StationRegistry::MAX);
    TEST_ASSERT_EQUAL_UINT(0, w.done());
    TEST_ASSERT_EQUAL_UINT(3, out.blocks);
}

static void test_acionamento_at_maximum_is_sent_in_blocks()
{
    static ZoneTable zones;
    static RemoteButtonTable remotes;
    static StationRegistry stations;
    static StationTelemetryCache cache;
    for (uint8_t i = 0; i < RemoteButtonTable::MAX; i++) {
        Zone z;
        z.id = (uint8_t)(200 + i);
        strcpy(z.name, WORST_NAME);
        z.node = 1;
        zones.upsert(z);
        RemoteAssoc a;
        a.id = (uint8_t)(1 + i);
        a.targetZoneId = z.id;
        for (uint8_t k = 0; k < RemoteAssoc::MAX_TRIGGERS; k++) {
            a.triggers[k].node = 0xFFFFFF00u + (i % 2) * 4 + k;
            a.triggers[k].inputIdx = i / 2;
        }
        TEST_ASSERT_TRUE(remotes.upsert(a));
    }
    for (uint8_t i = 0; i < StationTelemetryCache::MAX; i++) {
        StationTelemetry t;
        t.node = 0xFFFFFF00u + i;
        t.inputCount = 4;
        cache.update(t);
        TEST_ASSERT_TRUE(stations.registerPaired(t.node, "", 0));
    }
    IrrigationSettings cfg;
    const bool live[IrrigationSettings::MAX_DIGITAL_IN] = {false};
    static char whole[16384];
    const size_t n = buildAcionamento(whole, sizeof(whole), 0xFFFFFFF0u, WORST_NAME, zones, remotes, cfg, stations, cache, live);
    printf("acionamento max = %u bytes\n", (unsigned)n);
    TEST_ASSERT_GREATER_THAN(0, n);
    Collected out;
    char chunk[512];
    JsonWriter w(chunk, sizeof(chunk), collect, &out);
    writeAcionamento(w, 0xFFFFFFF0u, WORST_NAME, zones, remotes, cfg, stations, cache, live);
    TEST_ASSERT_EQUAL_UINT(n, w.done());
    TEST_ASSERT_TRUE(out.text == whole);
}

// The other lists still use the shared buffer: with full tables and the longest values they must fit.
static void test_other_lists_at_maximum_fit_scratch_buffer()
{
    static char buf[ScratchBuffer::SIZE];
    size_t n;

    static ProgramScheduler sched;
    for (uint8_t i = 0; i < ProgramScheduler::MAX_PROGRAMS; i++) {
        Program p;
        p.id = (uint8_t)(200 + i);
        p.enabled = false;
        p.daysMask = 0xFF;
        p.startMinute = 0xFFFF;
        p.stepCount = 8;
        for (auto &s : p.steps)
            s = {255, 720};
        TEST_ASSERT_TRUE(sched.upsert(p));
    }
    n = buildPrograms(sched, buf, sizeof(buf));
    printf("programs max = %u bytes\n", (unsigned)n);
    TEST_ASSERT_GREATER_THAN(0, n);

    static InterlockTable il;
    for (uint8_t i = 0; i < InterlockTable::MAX; i++) {
        InterlockRule r;
        r.id = (uint8_t)(200 + i);
        r.tipo = r.sensorIdx = r.condicao = r.acao = r.maxAbertas = 0xFF;
        r.node = 0xFFFFFFFF;
        r.valorCenti = INT32_MIN;
        r.histereseCenti = 0xFFFF;
        memset(r.zoneIds, 0xFF, sizeof(r.zoneIds));
        memset(r.mensagem, '"', sizeof(r.mensagem) - 1);
        TEST_ASSERT_TRUE(il.upsert(r));
    }
    n = buildInterlocks(il, buf, sizeof(buf));
    printf("interlocks max = %u bytes\n", (unsigned)n);
    TEST_ASSERT_GREATER_THAN(0, n);

    static HydraulicGroupTable groups;
    for (uint8_t i = 0; i < HydraulicGroupTable::MAX; i++) {
        HydraulicGroup g;
        g.id = (uint8_t)(1 + i);
        strcpy(g.name, WORST_NAME);
        g.bombaZoneId = 255;
        g.zoneCount = 8;
        for (uint8_t k = 0; k < 8; k++)
            g.zoneIds[k] = (uint8_t)(100 + i * 8 + k);
        g.minOpen = 8;
        g.maxOpen = g.transicao = g.maxStartsHour = 0xFF;
        g.overlapS = g.startAfterOpenS = g.stopBeforeCloseS = g.minRunMin = 0xFFFF;
        TEST_ASSERT_TRUE(groups.upsert(g));
    }
    n = buildGroups(groups, buf, sizeof(buf));
    printf("groups max = %u bytes\n", (unsigned)n);
    TEST_ASSERT_GREATER_THAN(0, n);

    static GwStationSensors sens[StationTelemetryCache::MAX];
    for (auto &s : sens) {
        s.node = 0xFFFFFFFF;
        s.stationName = WORST_NAME;
        s.tamper = false;
        s.count = IrrigationProto::HB_MAX_SENSORS;
        for (auto &it : s.itens)
            it = {255, 255, -32768, WORST_NAME};
    }
    n = buildSensorsGateway(sens, StationTelemetryCache::MAX, buf, sizeof(buf));
    printf("sensors max = %u bytes\n", (unsigned)n);
    TEST_ASSERT_GREATER_THAN(0, n);

    static WeatherRuleTable rules;
    for (uint8_t i = 0; i < WeatherRuleTable::MAX; i++) {
        WeatherRule r;
        r.id = (uint8_t)(200 + i);
        r.enabled = 0;
        r.limiarMmCenti = 0xFFFF;
        r.limiarPct = 0xFF;
        memset(r.zonaIds, 0xFF, sizeof(r.zonaIds));
        memset(r.grupoIds, 0xFF, sizeof(r.grupoIds));
        memset(r.nome, '"', sizeof(r.nome) - 1);
        memset(r.mensagem, '"', sizeof(r.mensagem) - 1);
        TEST_ASSERT_TRUE(rules.upsert(r));
    }
    WeatherConfig cfg;
    cfg.latE7 = cfg.lonE7 = -1800000000;
    WeatherCache cache;
    cache.fetchEpoch = 0xFFFFFFFF;
    cache.chuvaPrevista12hCenti = cache.chuvaAcum24hCenti = cache.ventoRajadaCenti = cache.et0Centi = 0xFFFF;
    cache.probChuvaPct = cache.umidadeRelPct = cache.umidadeSoloPct = 0xFF;
    cache.tempAtualCenti = cache.tempMinCenti = cache.tempMaxCenti = -32768;
    WeatherStatusCtx ctx;
    ctx.cfg = &cfg;
    ctx.cache = &cache;
    ctx.rules = &rules;
    ctx.location = "\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\""; // long_name: 39
    n = buildWeatherStatus(ctx, buf, sizeof(buf));
    printf("weather max = %u bytes\n", (unsigned)n);
    TEST_ASSERT_GREATER_THAN(0, n);
}

// ── Web server request policy ────────────────────────────────────────────────
// The panel has no password by design, so these rules are the only thing between the secrets in /prefs and /clientes, or the
// valves, and an anonymous URL or a web page someone on the LAN happens to open. They must never lock the panel itself out.

static void test_webpolicy_root_serves_panel_files()
{
    using WebRequestPolicy::rootFileAllowed;
    TEST_ASSERT_TRUE(rootFileAllowed("irrigacao/index.html"));
    TEST_ASSERT_TRUE(rootFileAllowed("irrigacao/gateway/index.html"));
    TEST_ASSERT_TRUE(rootFileAllowed("irrigacao/shared/style.css"));
}

static void test_webpolicy_home_page_follows_the_role()
{
    using WebRequestPolicy::homePage;
    TEST_ASSERT_EQUAL_STRING("irrigacao/gateway/index.html", homePage(true, true));
    TEST_ASSERT_EQUAL_STRING("irrigacao/node/index.html", homePage(true, false));
    TEST_ASSERT_EQUAL_STRING("irrigacao/node/index.html", homePage(false, true)); // first boot: the wizard
    TEST_ASSERT_TRUE(WebRequestPolicy::rootFileAllowed(homePage(true, true)));
    TEST_ASSERT_TRUE(WebRequestPolicy::rootFileAllowed(homePage(false, false)));
}

// Regression: any LittleFS path used to be served, Wi-Fi password and private key included.
static void test_webpolicy_root_hides_everything_else()
{
    using WebRequestPolicy::rootFileAllowed;
    TEST_ASSERT_FALSE(rootFileAllowed(""));
    TEST_ASSERT_FALSE(rootFileAllowed("prefs/config.proto"));
    TEST_ASSERT_FALSE(rootFileAllowed("prefs/channels.proto"));
    TEST_ASSERT_FALSE(rootFileAllowed("/prefs/config.proto"));
    TEST_ASSERT_FALSE(rootFileAllowed("clientes/import.tmp"));
    TEST_ASSERT_FALSE(rootFileAllowed("irrigacao"));
    TEST_ASSERT_FALSE(rootFileAllowed("irrigacaoX/index.html"));
    TEST_ASSERT_FALSE(rootFileAllowed("Irrigacao/index.html")); // LittleFS is case sensitive
}

static void test_webpolicy_root_rejects_traversal()
{
    using WebRequestPolicy::rootFileAllowed;
    TEST_ASSERT_FALSE(rootFileAllowed("irrigacao/../prefs/config.proto"));
    TEST_ASSERT_FALSE(rootFileAllowed("irrigacao/gateway/../../prefs/config.proto"));
    TEST_ASSERT_FALSE(rootFileAllowed("irrigacao/%2e%2e/prefs/config.proto"));
    TEST_ASSERT_FALSE(rootFileAllowed("irrigacao/..%2fprefs/config.proto"));
    TEST_ASSERT_FALSE(rootFileAllowed("irrigacao//index.html"));
    TEST_ASSERT_FALSE(rootFileAllowed("irrigacao/..\\prefs\\config.proto"));
    TEST_ASSERT_FALSE(rootFileAllowed("irrigacao/x\\y"));
}

// If one of these fails, every POST from the panel answers 403.
static void test_webpolicy_same_origin_accepted()
{
    using WebRequestPolicy::originMatchesHost;
    TEST_ASSERT_TRUE(originMatchesHost("http://192.168.4.1", "192.168.4.1"));
    TEST_ASSERT_TRUE(originMatchesHost("https://192.168.4.1", "192.168.4.1"));
    TEST_ASSERT_TRUE(originMatchesHost("http://irrigacao.local:8080", "irrigacao.local:8080"));
    TEST_ASSERT_TRUE(originMatchesHost("http://irrigacao.local", "irrigacao.local:80")); // default port, written or not
    TEST_ASSERT_TRUE(originMatchesHost("https://irrigacao.local:443", "irrigacao.local"));
    TEST_ASSERT_TRUE(originMatchesHost("HTTP://Irrigacao.Local", "irrigacao.local"));
    TEST_ASSERT_TRUE(originMatchesHost("http://irrigacao.local.", "irrigacao.local."));
}

// Regression: any site could operate the valves and read the export, mesh key included.
static void test_webpolicy_foreign_origin_rejected()
{
    using WebRequestPolicy::originMatchesHost;
    TEST_ASSERT_FALSE(originMatchesHost("http://evil.com", "192.168.4.1"));
    TEST_ASSERT_FALSE(originMatchesHost("null", "192.168.4.1"));
    TEST_ASSERT_FALSE(originMatchesHost("null", "null"));
    TEST_ASSERT_FALSE(originMatchesHost("", "192.168.4.1"));
    TEST_ASSERT_FALSE(originMatchesHost("http://", ""));
    TEST_ASSERT_FALSE(originMatchesHost("http://192.168.4.1", "")); // no Host header
    TEST_ASSERT_FALSE(originMatchesHost("ftp://192.168.4.1", "192.168.4.1"));
    TEST_ASSERT_FALSE(originMatchesHost("192.168.4.1", "192.168.4.1"));
    TEST_ASSERT_FALSE(originMatchesHost("http://192.168.4.1:8080", "192.168.4.1")); // another service on the same machine
    TEST_ASSERT_FALSE(originMatchesHost("http://192.168.4.1", "192.168.4.1:8080"));
}

static void test_webpolicy_origin_lookalikes_rejected()
{
    using WebRequestPolicy::originMatchesHost;
    TEST_ASSERT_FALSE(originMatchesHost("http://irrigacao.local.evil.com", "irrigacao.local"));
    TEST_ASSERT_FALSE(originMatchesHost("http://evil-irrigacao.local", "irrigacao.local"));
    TEST_ASSERT_FALSE(originMatchesHost("http://192.168.4.1@evil.com", "192.168.4.1"));
    TEST_ASSERT_FALSE(originMatchesHost("http://192.168.4.1:80@evil.com", "192.168.4.1"));
    TEST_ASSERT_FALSE(originMatchesHost("http://192.168.4.10", "192.168.4.1"));
    TEST_ASSERT_FALSE(originMatchesHost("http://192.168.4.1/x", "192.168.4.1"));
}

static void test_webpolicy_host_list()
{
    using WebRequestPolicy::hostAllowed;
    const char *const known[] = {"irrigacao.local", "192.168.4.1", nullptr, ""};
    TEST_ASSERT_TRUE(hostAllowed("irrigacao.local", known, 4));
    TEST_ASSERT_TRUE(hostAllowed("IRRIGACAO.Local", known, 4));
    TEST_ASSERT_TRUE(hostAllowed("irrigacao.local.", known, 4));
    TEST_ASSERT_TRUE(hostAllowed("irrigacao.local.:80", known, 4));
    TEST_ASSERT_TRUE(hostAllowed("192.168.4.1:8080", known, 4));

    TEST_ASSERT_FALSE(hostAllowed("evil.com", known, 4)); // DNS rebinding: its name, our address
    TEST_ASSERT_FALSE(hostAllowed("irrigacao.local.evil.com", known, 4));
    TEST_ASSERT_FALSE(hostAllowed("192.168.4.10", known, 4));
    TEST_ASSERT_FALSE(hostAllowed("192.168.4.1@evil.com", known, 4));
    TEST_ASSERT_FALSE(hostAllowed("", known, 4)); // must not match the empty entry
    TEST_ASSERT_FALSE(hostAllowed(".", known, 4));
    TEST_ASSERT_FALSE(hostAllowed(":80", known, 4));
    TEST_ASSERT_FALSE(hostAllowed("192.168.4.1:", known, 4));
    TEST_ASSERT_FALSE(hostAllowed("192.168.4.1:80x", known, 4));
    TEST_ASSERT_FALSE(hostAllowed("192.168.4.1:99999", known, 4));
    TEST_ASSERT_FALSE(hostAllowed("192.168.4.1", known, 0));
}

// The second device on a LAN is renamed irrigacao-2.local by mDNS; its panel must keep working.
static void test_webpolicy_mdns_names()
{
    using WebRequestPolicy::isPanelMdnsHost;
    TEST_ASSERT_TRUE(isPanelMdnsHost("irrigacao.local"));
    TEST_ASSERT_TRUE(isPanelMdnsHost("Irrigacao.LOCAL.:80"));
    TEST_ASSERT_TRUE(isPanelMdnsHost("irrigacao-2.local"));
    TEST_ASSERT_TRUE(isPanelMdnsHost("irrigacao-12.local:80"));
    TEST_ASSERT_FALSE(isPanelMdnsHost(""));
    TEST_ASSERT_FALSE(isPanelMdnsHost("irrigacao"));
    TEST_ASSERT_FALSE(isPanelMdnsHost("irrigacao-.local"));
    TEST_ASSERT_FALSE(isPanelMdnsHost("irrigacao-x.local"));
    TEST_ASSERT_FALSE(isPanelMdnsHost("irrigacao2.local"));
    TEST_ASSERT_FALSE(isPanelMdnsHost("irrigacao.local.evil.com"));
    TEST_ASSERT_FALSE(isPanelMdnsHost("irrigacao-2.evil.com"));
}

// The captive portal answers any name, so only the API may demand a known Host.
static void test_webpolicy_known_host_only_for_api()
{
    using WebRequestPolicy::needsKnownHost;
    TEST_ASSERT_TRUE(needsKnownHost("/api/gateway/export"));
    TEST_ASSERT_TRUE(needsKnownHost("/api/node/wifi/scan?x=1"));
    TEST_ASSERT_FALSE(needsKnownHost("/"));
    TEST_ASSERT_FALSE(needsKnownHost("/generate_204"));
    TEST_ASSERT_FALSE(needsKnownHost("/hotspot-detect.html"));
    TEST_ASSERT_FALSE(needsKnownHost("/irrigacao/index.html"));
}

static std::string envelope(const std::string &config)
{
    return "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":[{\"id\":\"f\",\"gateway\":\"!a1b2c3d4\",\"canal\":{\"psk_b64\":"
           "\"AAAA\"},\"config\":{" +
           config + "}}]}";
}
static bool runImport(const std::string &env, ConfigTables &t, ImportCounts &c, char (&err)[96])
{
    err[0] = 0;
    return importBackupTables(env.c_str(), env.size(), t, c, err, sizeof(err));
}
static std::string zoneJson(int id, int index, int node = 16)
{
    char b[160];
    snprintf(b, sizeof(b), "{\"id\":%d,\"name\":\"Z%d\",\"node\":%d,\"tipo\":0,\"index\":%d,\"maxMin\":60,\"padraoMin\":20}", id,
             id, node, index);
    return b;
}

// One entry in each table, all referring to zones 1 (valve) and 2 (pump).
static void fillTables(ConfigTables &t)
{
    for (uint8_t id = 1; id <= 2; id++) {
        Zone z;
        z.id = id;
        z.node = 16;
        z.tipo = id - 1;
        z.maxMin = 60;
        z.padraoMin = 20;
        strcpy(z.name, "Pomar é \"A\"");
        TEST_ASSERT_TRUE(t.zones.upsert(z));
    }
    Program p;
    p.id = 1;
    p.daysMask = 3;
    p.startMinute = 400;
    p.stepCount = 1;
    p.steps[0] = {1, 15};
    TEST_ASSERT_TRUE(t.programs.upsert(p));
    InterlockRule i;
    i.id = 4;
    i.tipo = IL_SENSOR;
    i.node = 16;
    i.valorCenti = 150;
    i.zoneIds[0] = 1;
    strcpy(i.mensagem, "nível");
    TEST_ASSERT_TRUE(t.interlocks.upsert(i));
    HydraulicGroup g;
    g.id = 1;
    strcpy(g.name, "G");
    g.bombaZoneId = 2;
    g.zoneIds[0] = 1;
    g.zoneCount = 1;
    TEST_ASSERT_TRUE(t.groups.upsert(g));
    LevelRule l;
    l.id = 2;
    l.sensorNode = 0xF0000001;
    l.sensorIdx = 1;
    l.ligaQuandoAtivo = false;
    l.targetZoneId = 2;
    l.minOnS = 45;
    TEST_ASSERT_TRUE(t.levels.upsert(l));
    RemoteAssoc a;
    a.id = 1;
    a.enabled = 1;
    a.targetZoneId = 1;
    a.triggers[0] = {16, 2, 0};
    a.triggers[1] = {17, 3, 255};
    TEST_ASSERT_TRUE(t.remotes.upsert(a));
    TEST_ASSERT_TRUE(t.sensorNames.set(0xF0000001, 1, "bóia"));
    WeatherRule w;
    w.id = 3;
    w.enabled = 0;
    w.limiarMmCenti = 505;
    w.limiarPct = 70;
    w.zonaIds[0] = 1;
    w.grupoIds[0] = 1;
    strcpy(w.nome, "Chuva");
    strcpy(w.mensagem, "adiada");
    TEST_ASSERT_TRUE(t.weather.upsert(w));
    t.weatherCfg.ok = true;
    t.weatherCfg.enabled = 1;
    t.weatherCfg.latE7 = -5000000; // between -1 and 0: the sign is easy to lose
    t.weatherCfg.lonE7 = -476123456;
    TEST_ASSERT_TRUE(t.inputs.add({0xF0000001, {1, 3, 0, 5}, 0x0A}));
    TEST_ASSERT_TRUE(t.inputs.add({16, {0, 0, 0, 0}, 0}));
}

static std::string exportTables(const ConfigTables &t)
{
    char b[2048];
    std::string s;
    auto section = [&](const char *key, size_t n) {
        TEST_ASSERT_GREATER_THAN_MESSAGE(0, n, key);
        s += (s.empty() ? "\"" : ",\"") + std::string(key) + "\":" + b;
    };
    section("zonas", buildZones(t.zones, nullptr, b, sizeof(b)));
    section("programas", buildPrograms(t.programs, b, sizeof(b)));
    section("intertravamentos", buildInterlocks(t.interlocks, b, sizeof(b)));
    section("grupos", buildGroups(t.groups, b, sizeof(b)));
    section("niveis", buildLevelControls(t.levels, b, sizeof(b)));
    section("remoteButtons", buildRemote(b, sizeof(b), t.remotes, t.zones));
    section("nomesSensores", buildSensorNames(t.sensorNames, b, sizeof(b)));
    section("regrasClima", buildWeatherRules(t.weather, b, sizeof(b)));
    WeatherConfig wc;
    wc.enabled = t.weatherCfg.enabled;
    wc.latE7 = t.weatherCfg.latE7;
    wc.lonE7 = t.weatherCfg.lonE7;
    section("clima", buildWeatherConfig(wc, b, sizeof(b)));
    section("entradas", buildInputConfigs(t.inputs, b, sizeof(b)));
    return envelope(s);
}

// Level rules, sensor names and weather rules used to be lost on the way.
static void test_import_restores_every_exported_table()
{
    ConfigTables src, dst;
    fillTables(src);
    ImportCounts c;
    char err[96];
    const std::string env = exportTables(src);
    TEST_ASSERT_TRUE_MESSAGE(runImport(env, dst, c, err), err);
    TEST_ASSERT_EQUAL_UINT16(0, c.kept);
    const uint8_t want[SEC_COUNT] = {2, 1, 1, 1, 1, 1, 1, 1, 1, 2};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, c.n, SEC_COUNT);
    TEST_ASSERT_EQUAL_STRING(env.c_str(), exportTables(dst).c_str()); // same content, field by field
    TEST_ASSERT_EQUAL_UINT8(2, dst.levels.byId(2)->targetZoneId);
    TEST_ASSERT_EQUAL_HEX32(0xF0000001, dst.levels.byId(2)->sensorNode);
    TEST_ASSERT_EQUAL_UINT16(505, dst.weather.byId(3)->limiarMmCenti);
    TEST_ASSERT_EQUAL_UINT8(0, dst.weather.byId(3)->enabled);
    TEST_ASSERT_EQUAL_STRING("bóia", dst.sensorNames.get(0xF0000001, 1));
    TEST_ASSERT_EQUAL_INT32(-5000000, dst.weatherCfg.latE7);
    TEST_ASSERT_EQUAL_INT32(-476123456, dst.weatherCfg.lonE7);
    TEST_ASSERT_EQUAL_HEX32(0xF0000001, dst.inputs.e[0].node);
    const uint8_t modes[4] = {1, 3, 0, 5};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(modes, dst.inputs.e[0].modes, 4);
    TEST_ASSERT_EQUAL_HEX8(0x0A, dst.inputs.e[0].activeLow);
}

// Older versions could leave the weather on without a location. The parser refuses that, and with it the whole backup.
static void test_backup_of_weather_without_location_can_be_restored()
{
    WeatherConfig wc;
    wc.enabled = 1;
    char b[128];
    TEST_ASSERT_GREATER_THAN(0, buildWeatherConfig(wc, b, sizeof(b)));
    ConfigTables t;
    ImportCounts c;
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(runImport(envelope("\"clima\":" + std::string(b)), t, c, err), err);
    TEST_ASSERT_TRUE(t.weatherCfg.ok);
    TEST_ASSERT_EQUAL_UINT8(0, t.weatherCfg.enabled);
}

static void test_import_replaces_instead_of_merging()
{
    ConfigTables t;
    fillTables(t);
    ImportCounts c;
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(runImport(envelope("\"zonas\":[" + zoneJson(9, 4) +
                                                "],\"programas\":[],\"intertravamentos\":[],\"grupos\":[],\"niveis\":[],"
                                                "\"remoteButtons\":[],\"nomesSensores\":[],\"regrasClima\":[]"),
                                       t, c, err),
                             err);
    TEST_ASSERT_EQUAL_UINT(1, t.zones.count());
    TEST_ASSERT_NOT_NULL(t.zones.byId(9));
    TEST_ASSERT_EQUAL_UINT(0, t.programs.count());
    TEST_ASSERT_EQUAL_UINT(0, t.interlocks.count());
    TEST_ASSERT_EQUAL_UINT(0, t.groups.count());
    TEST_ASSERT_EQUAL_UINT(0, t.levels.count());
    TEST_ASSERT_EQUAL_UINT(0, t.remotes.count());
    TEST_ASSERT_EQUAL_UINT(0, t.sensorNames.count());
    TEST_ASSERT_EQUAL_UINT(0, t.weather.count());
}

// Backups of earlier versions: no level/button/weather sections and a "sensorNames" that was always empty.
static void test_import_old_backup_keeps_absent_sections()
{
    ConfigTables t;
    fillTables(t);
    char zones[1024];
    TEST_ASSERT_GREATER_THAN(0, buildZones(t.zones, nullptr, zones, sizeof(zones)));
    ImportCounts c;
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(runImport(envelope("\"zonas\":" + std::string(zones) +
                                                ",\"programas\":[],\"intertravamentos\":[],\"grupos\":[],\"sensorNames\":[]"),
                                       t, c, err),
                             err);
    TEST_ASSERT_EQUAL_UINT(0, t.programs.count());
    TEST_ASSERT_EQUAL_UINT(1, t.levels.count());
    TEST_ASSERT_EQUAL_UINT(1, t.remotes.count());
    TEST_ASSERT_EQUAL_UINT(1, t.sensorNames.count());
    TEST_ASSERT_EQUAL_UINT(1, t.weather.count());
    TEST_ASSERT_FALSE(t.weather.byId(3)->coversGroup(1)); // the group is gone with the import
    char res[384];
    TEST_ASSERT_GREATER_THAN(0, buildImportResult(c, res, sizeof(res)));
    TEST_ASSERT_TRUE(contains(res, "\"mantidos\":[\"niveis\",\"remoteButtons\",\"nomesSensores\",\"regrasClima\","
                                   "\"clima\",\"entradas\"]"));
}

static void test_import_refuses_the_whole_file()
{
    ImportCounts c;
    char err[96];
    auto refused = [&](const std::string &env, const char *why) {
        ConfigTables t;
        fillTables(t);
        TEST_ASSERT_FALSE_MESSAGE(runImport(env, t, c, err), why);
        TEST_ASSERT_TRUE_MESSAGE(contains(err, why), err);
    };
    const std::string z1 = zoneJson(1, 0), z2 = zoneJson(2, 1);
    refused(envelope("\"zonas\":[" + z1 + ",{\"id\":2}]"), "zonas: item 2");
    refused(envelope("\"zonas\":[" + z1 + "," + z1 + "]"), "zonas: item 2"); // repeated id
    refused(envelope("\"zonas\":{}"), "zonas: não é uma lista");
    refused(envelope("\"zonas\":[" + z1 + "]").substr(0, 150), "incompleto");
    refused("{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":[{\"id\":\"f\",\"gateway\":\"!a1b2c3d4\",\"canal\":{\"psk_b64\":"
            "\"AAAA\"}}]}",
            "configuração");
    refused(envelope("\"zonas\":[" + z1 + "," + z2 +
                     "],\"programas\":[{\"id\":1,\"daysMask\":1,\"startMinute\":1,\"steps\":[{\"zoneId\":7,\"durationMin\":5}]}],"
                     "\"grupos\":[],\"niveis\":[],\"remoteButtons\":[]"),
            "zona 7, usada no programa 1, não existe");
    std::string five = "\"niveis\":[";
    for (int i = 0; i < 5; i++)
        five += std::string(i ? "," : "") + "{\"id\":" + std::to_string(i + 1) + ",\"sensorNode\":5,\"targetZoneId\":2}";
    refused(envelope(five + "]"), "niveis: item 5");
    refused(envelope("\"clima\":[{\"enabled\":true}]"), "clima: item 1");
    const std::string in = "{\"node\":16,\"modos\":[1,0,0,0],\"invertidas\":0}";
    refused(envelope("\"entradas\":[" + in + "," + in + "]"), "entradas: item 2"); // repeated node
    refused(envelope("\"entradas\":[{\"node\":16,\"modos\":[7,0,0,0],\"invertidas\":0}]"), "entradas: item 1");
    refused(envelope("\"entradas\":[{\"node\":16,\"modos\":[1,0,0],\"invertidas\":0}]"), "entradas: item 1");
    refused(envelope("\"entradas\":[{\"node\":16,\"modos\":[1,0,0,0],\"invertidas\":16}]"), "entradas: item 1");
}

// A kept rule must not start driving another output because the file gave its zone id to something else.
static void test_import_refuses_moving_a_zone_used_by_a_kept_section()
{
    ImportCounts c;
    char err[96];
    ConfigTables t;
    fillTables(t);
    TEST_ASSERT_FALSE(
        runImport(envelope("\"zonas\":[" + zoneJson(1, 5) + "],\"programas\":[],\"grupos\":[],\"niveis\":[]"), t, c, err));
    TEST_ASSERT_TRUE_MESSAGE(contains(err, "muda a zona 1"), err);
}

static void test_import_result_worst_case_fits()
{
    ImportCounts c;
    c.kept = 0xFFFF;
    for (auto &n : c.n)
        n = 255;
    char res[384];
    TEST_ASSERT_GREATER_THAN(0, buildImportResult(c, res, sizeof(res)));
}

static void test_zoneIsOnlyTarget()
{
    ConfigTables t;
    fillTables(t);
    char where[40];
    TEST_ASSERT_TRUE(zoneIsOnlyTarget(1, t.interlocks, t.weather, where, sizeof(where)));
    TEST_ASSERT_EQUAL_STRING("do intertravamento nível", where);
    InterlockRule i = *t.interlocks.byId(4);
    i.zoneIds[1] = 2;
    t.interlocks.upsert(i);
    TEST_ASSERT_FALSE(zoneIsOnlyTarget(1, t.interlocks, t.weather, where, sizeof(where))); // weather rule also has a group
    WeatherRule w = *t.weather.byId(3);
    w.grupoIds[0] = 0;
    t.weather.upsert(w);
    TEST_ASSERT_TRUE(zoneIsOnlyTarget(1, t.interlocks, t.weather, where, sizeof(where)));
    TEST_ASSERT_EQUAL_STRING("da regra de clima Chuva", where);
    TEST_ASSERT_FALSE(zoneIsOnlyTarget(2, t.interlocks, t.weather, where, sizeof(where)));
    // "todas" covers every zone whatever the list says; a simultaneity rule does not use the list
    i.zoneIds[1] = 0;
    i.todas = true;
    t.interlocks.upsert(i);
    TEST_ASSERT_TRUE(t.weather.removeById(3));
    TEST_ASSERT_FALSE(zoneIsOnlyTarget(1, t.interlocks, t.weather, where, sizeof(where)));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_computeSync_states);
    RUN_TEST(test_buildOverview_json);
    RUN_TEST(test_buildOverview_worstCaseFitsEndpointBuffer);
    RUN_TEST(test_buildOverview_truncationReturnsZero);
    RUN_TEST(test_overview_emits_self_node);
    RUN_TEST(test_buildAlerts_filtersAcked);
    RUN_TEST(test_ackMatch_singleAlert);
    RUN_TEST(test_unackedCount_matchesAlertsFilter);
    RUN_TEST(test_ackAll_doesNotHideAlertsAfterMillisWrap);
    RUN_TEST(test_jsonWriter_scalarArrayCommas);
    RUN_TEST(test_jsonWriter_strEscaping);
    RUN_TEST(test_buildStations_json);
    RUN_TEST(test_buildZones_json);
    RUN_TEST(test_buildPrograms_json);
    RUN_TEST(test_parseZoneUpsert_ok);
    RUN_TEST(test_parseZoneUpsert_rejectsBadRange);
    RUN_TEST(test_parseZoneDelete_ok);
    RUN_TEST(test_parseProgramUpsert_ok);
    RUN_TEST(test_parseProgramUpsert_rejectsTooManySteps);
    RUN_TEST(test_parseProgramUpsert_rejectsNoSteps);
    RUN_TEST(test_parseProgramUpsert_rejectsTruncatedStep);
    RUN_TEST(test_jsonReader_unterminatedString);
    RUN_TEST(test_jsonReader_missingValue);
    RUN_TEST(test_jsonReader_respectsLen);
    RUN_TEST(test_parseProgramToggle_ok);
    RUN_TEST(test_parseCommand_kinds);
    RUN_TEST(test_parseCommand_ackIdentity);
    // Fase 6b — Task 17
    RUN_TEST(test_buildInterlocks_basic);
    RUN_TEST(test_buildInterlocks_todas_semZonas);
    RUN_TEST(test_buildInterlocks_empty);
    RUN_TEST(test_parseInterlockUpsert_ok);
    RUN_TEST(test_parseInterlockUpsert_rejectsBadId);
    RUN_TEST(test_parseInterlockUpsert_todas_comZonas);
    RUN_TEST(test_parseInterlockUpsert_zonasOverflowGuard);
    RUN_TEST(test_parseInterlockUpsert_zonasAusente);
    RUN_TEST(test_parseInterlockDelete_ok);
    RUN_TEST(test_parseInterlockDelete_rejectsBadId);
    RUN_TEST(test_buildSensorsGateway_basic);
    RUN_TEST(test_buildSensorsGateway_empty);
    RUN_TEST(test_parseMaintWindow_ok);
    RUN_TEST(test_parseMaintWindow_zero_ok);
    RUN_TEST(test_parseMaintWindow_clampMaxMinutes);
    RUN_TEST(test_parseMaintWindow_maxBoundaryAccepted);
    RUN_TEST(test_parseSensorName_ok);
    RUN_TEST(test_parseSensorName_truncatesLongName);
    RUN_TEST(test_parseSensorName_rejectsBadSensor);
    RUN_TEST(test_buildInterlocks_roundtripFields);
    // Fase 7b — grupos hidráulicos
    RUN_TEST(test_parseGroupUpsert_ok);
    RUN_TEST(test_parseGroupUpsert_idZeroAllowed);
    RUN_TEST(test_parseGroupUpsert_rejectsMinGtMax);
    RUN_TEST(test_parseGroupUpsert_rejectsMinGtZoneCount);
    RUN_TEST(test_parseGroupUpsert_maxZeroMeansNoCeiling);
    RUN_TEST(test_parseGroupUpsert_rejectsNoZones);
    RUN_TEST(test_parseGroupUpsert_zonasOverflowGuard);
    RUN_TEST(test_parseGroupDelete_ok);
    RUN_TEST(test_parseGroupDelete_rejectsBadId);
    RUN_TEST(test_parseGroupCommand_abrir);
    RUN_TEST(test_parseGroupCommand_fecharNoDur);
    RUN_TEST(test_parseGroupCommand_rejectsBadAcao);
    RUN_TEST(test_validateGroupZones_ok);
    RUN_TEST(test_validateGroupZones_rejectsMissingMember);
    RUN_TEST(test_validateGroupZones_rejectsPumpAsMember);
    RUN_TEST(test_validateGroupRules);
    RUN_TEST(test_buildGroups_basic);
    RUN_TEST(test_buildGroups_empty);
    RUN_TEST(test_groupStateLabel_map);
    RUN_TEST(test_buildGroupsStatus_basic);
    // Fase 8d — site survey
    RUN_TEST(test_buildSurvey_two_points);
    RUN_TEST(test_parseSurveyStart_full);
    RUN_TEST(test_parseSurveyStart_defaults_and_nocoord);
    RUN_TEST(test_parseSurveyStart_clamps);
    // Fase 8b — controle de nível
    RUN_TEST(test_buildLevelControls_shape);
    RUN_TEST(test_parseLevelUpsert_ok);
    RUN_TEST(test_parseLevelUpsert_rejects_no_target);
    RUN_TEST(test_parseLevelDelete_ok);
    RUN_TEST(test_hardwareOf_lists_only_wired_pins);
    RUN_TEST(test_buildStations_emits_rssi_config_outputs);
    RUN_TEST(test_parseStationConfig_ok);
    RUN_TEST(test_parseStationConfig_rejects_aviso_le_critica);
    RUN_TEST(test_parseStationConfig_rejects_bad_hb);
    RUN_TEST(test_parseStationDelete_ok);
    RUN_TEST(test_parseStationDelete_rejects_zero);
    RUN_TEST(test_parseStationPulse_ok);
    RUN_TEST(test_parseStationPulse_rejects_bad_tipo);
    // Sistema restore — Task 1
    RUN_TEST(test_import_config_tables_ok);
    RUN_TEST(test_import_rejects_bad_envelope);
    // Sistema restore — Task 3 (review fix: element isolation via NUL-terminated buffer)
    RUN_TEST(test_import_two_zones_isolated);
    // Fase 8b — Horário
    RUN_TEST(test_buildTimeStatus_ntp);
    RUN_TEST(test_buildTimeStatus_manual_and_none);
    RUN_TEST(test_tzPresets_lookup);
    RUN_TEST(test_parseTimeSet_ok);
    RUN_TEST(test_parseTimeSet_rejectsImplausible);
    RUN_TEST(test_parseTimezone_ok_and_reject);
    // Modo Remoto — Task 5
    RUN_TEST(test_parseRemoteUpsert_and_validate);
    RUN_TEST(test_buildRemoteStatus_dedupByOutput);
    // UI-Task 1 — grid de acionamento
    RUN_TEST(test_buildAcionamento_selfNode_first);
    RUN_TEST(test_buildAcionamento_follow_mode_zone);
    RUN_TEST(test_buildAcionamento_station_inputCount_zero_omitted);
    RUN_TEST(test_buildAcionamento_lists_only_paired_stations);
    // UI-Task 2 — parseAcionamentoEntrada / parseAcionamentoEntradaDelete
    RUN_TEST(test_parseAcionamentoEntrada_ok);
    RUN_TEST(test_parseAcionamentoEntrada_rejects_bad_mode);
    RUN_TEST(test_parseAcionamentoEntrada_rejects_bad_i);
    RUN_TEST(test_parseAcionamentoEntrada_invertido_false_targetZone_zero);
    RUN_TEST(test_parseAcionamentoEntrada_rejects_node_zero);
    RUN_TEST(test_parseAcionamentoEntradaDelete_ok);
    RUN_TEST(test_parseAcionamentoEntradaDelete_rejects_bad_i);
    RUN_TEST(test_overview_live_fields);
    RUN_TEST(test_overview_worst_case_fits_handler_buffer);
    RUN_TEST(test_stations_heard_flag);
    RUN_TEST(test_zones_live_state);
    RUN_TEST(test_zones_backup_has_no_live_state);
    RUN_TEST(test_full_tables_fit_scratch_buffer);
    RUN_TEST(test_parseCommand_close_all);
    RUN_TEST(test_getText_cuts_between_characters);
    RUN_TEST(test_long_accented_text_accepted_in_every_form);
    RUN_TEST(test_jsonWriter_drops_broken_utf8);
    RUN_TEST(test_parseStationConfig_name_is_optional);
    RUN_TEST(test_zoneInUse_reports_who_can_open_it);
    RUN_TEST(test_stations_at_maximum_are_sent_in_blocks);
    RUN_TEST(test_blocks_stop_when_the_client_is_gone);
    RUN_TEST(test_acionamento_at_maximum_is_sent_in_blocks);
    RUN_TEST(test_other_lists_at_maximum_fit_scratch_buffer);
    RUN_TEST(test_webpolicy_root_serves_panel_files);
    RUN_TEST(test_webpolicy_home_page_follows_the_role);
    RUN_TEST(test_webpolicy_root_hides_everything_else);
    RUN_TEST(test_webpolicy_root_rejects_traversal);
    RUN_TEST(test_webpolicy_same_origin_accepted);
    RUN_TEST(test_webpolicy_foreign_origin_rejected);
    RUN_TEST(test_webpolicy_origin_lookalikes_rejected);
    RUN_TEST(test_webpolicy_host_list);
    RUN_TEST(test_webpolicy_mdns_names);
    RUN_TEST(test_webpolicy_known_host_only_for_api);
    RUN_TEST(test_import_restores_every_exported_table);
    RUN_TEST(test_backup_of_weather_without_location_can_be_restored);
    RUN_TEST(test_import_replaces_instead_of_merging);
    RUN_TEST(test_import_old_backup_keeps_absent_sections);
    RUN_TEST(test_import_refuses_the_whole_file);
    RUN_TEST(test_import_refuses_moving_a_zone_used_by_a_kept_section);
    RUN_TEST(test_import_result_worst_case_fits);
    RUN_TEST(test_zoneIsOnlyTarget);
    exit(UNITY_END());
}

void loop() {}
