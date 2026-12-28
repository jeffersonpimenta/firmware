#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/GatewayTables.h"
#include "modules/irrigation/InterlockEngine.h"
#include "modules/irrigation/InterlockTable.h"
#include <string.h>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_digital_ativo()
{
    bool latch = false;
    TEST_ASSERT_TRUE(evalCondition(COND_ATIVO, true, 0, 0, 0, latch));
    TEST_ASSERT_FALSE(evalCondition(COND_ATIVO, false, 0, 0, 0, latch));
}

static void test_analog_menor_que_com_histerese()
{
    // limiar 150 (1,50), histerese 10 (0,10): dispara <150, só desarma >=160.
    bool latch = false;
    TEST_ASSERT_FALSE(evalCondition(COND_MENOR_QUE, false, 200, 150, 10, latch));
    TEST_ASSERT_TRUE(evalCondition(COND_MENOR_QUE, false, 149, 150, 10, latch));  // dispara
    TEST_ASSERT_TRUE(evalCondition(COND_MENOR_QUE, false, 155, 150, 10, latch));  // banda: segue latched
    TEST_ASSERT_FALSE(evalCondition(COND_MENOR_QUE, false, 160, 150, 10, latch)); // desarma
}

static void test_analog_maior_que_com_histerese()
{
    bool latch = false;
    TEST_ASSERT_TRUE(evalCondition(COND_MAIOR_QUE, false, 300, 250, 20, latch));  // >250 dispara
    TEST_ASSERT_TRUE(evalCondition(COND_MAIOR_QUE, false, 235, 250, 20, latch));  // banda [230,250]: latched
    TEST_ASSERT_FALSE(evalCondition(COND_MAIOR_QUE, false, 229, 250, 20, latch)); // <230 desarma
}

static void test_engine_fecha_e_bloqueia_zona()
{
    InterlockTable tbl;
    InterlockRule r; r.id = 1; r.tipo = IL_SENSOR; r.node = 0xAA; r.sensorIdx = 0;
    r.condicao = COND_MENOR_QUE; r.valorCenti = 150; r.histereseCenti = 10;
    r.acao = ACAO_FECHAR_E_BLOQUEAR; r.zoneIds[0] = 4;
    tbl.upsert(r);
    InterlockEngine eng;
    SensorSnapshot s{0xAA, 0, true, false, 149};
    eng.evaluate(tbl, &s, 1);
    ZoneVerdict v = eng.zoneVerdict(4);
    TEST_ASSERT_TRUE(v.deveFechar);
    TEST_ASSERT_TRUE(v.bloqueada);
    TEST_ASSERT_EQUAL_UINT8(1, v.ruleId);
    TEST_ASSERT_FALSE(eng.zoneVerdict(9).bloqueada); // zona não coberta
}

static void test_engine_todas_zonas_e_bloquear_abertura()
{
    InterlockTable tbl;
    InterlockRule r; r.id = 2; r.tipo = IL_SENSOR; r.node = 0xBB; r.sensorIdx = 1;
    r.condicao = COND_ATIVO; r.acao = ACAO_BLOQUEAR_ABERTURA; r.todas = true;
    tbl.upsert(r);
    InterlockEngine eng;
    SensorSnapshot s{0xBB, 1, true, true, 0};
    eng.evaluate(tbl, &s, 1);
    ZoneVerdict v = eng.zoneVerdict(123);
    TEST_ASSERT_TRUE(v.bloqueada);
    TEST_ASSERT_FALSE(v.deveFechar); // bloquear_abertura não fecha o que já está aberto
}

static void test_engine_cap_simultaneidade()
{
    InterlockTable tbl;
    InterlockRule r; r.id = 3; r.tipo = IL_SIMULTANEIDADE; r.maxAbertas = 2;
    tbl.upsert(r);
    InterlockEngine eng;
    TEST_ASSERT_EQUAL_UINT8(2, eng.evaluate(tbl, nullptr, 0));
}

static void test_engine_sensor_ausente_nao_dispara()
{
    InterlockTable tbl;
    InterlockRule r; r.id = 1; r.tipo = IL_SENSOR; r.node = 0xAA; r.sensorIdx = 0;
    r.condicao = COND_ATIVO; r.acao = ACAO_FECHAR_E_BLOQUEAR; r.todas = true;
    tbl.upsert(r);
    InterlockEngine eng;
    SensorSnapshot s{0xAA, 0, false, true, 0}; // present=false
    eng.evaluate(tbl, &s, 1);
    TEST_ASSERT_FALSE(eng.zoneVerdict(1).deveFechar);
}

static void test_engine_duas_regras_mesma_zona_combina()
{
    // Uma BLOQUEAR_ABERTURA + uma FECHAR_E_BLOQUEAR, ambas disparando na zona 4.
    InterlockTable tbl;
    InterlockRule a; a.id = 1; a.tipo = IL_SENSOR; a.node = 0xAA; a.sensorIdx = 0;
    a.condicao = COND_ATIVO; a.acao = ACAO_BLOQUEAR_ABERTURA; a.zoneIds[0] = 4;
    InterlockRule b; b.id = 2; b.tipo = IL_SENSOR; b.node = 0xBB; b.sensorIdx = 1;
    b.condicao = COND_ATIVO; b.acao = ACAO_FECHAR_E_BLOQUEAR; b.zoneIds[0] = 4;
    tbl.upsert(a); tbl.upsert(b);
    InterlockEngine eng;
    SensorSnapshot s[2] = { {0xAA, 0, true, true, 0}, {0xBB, 1, true, true, 0} };
    eng.evaluate(tbl, s, 2);
    ZoneVerdict v = eng.zoneVerdict(4);
    TEST_ASSERT_TRUE(v.bloqueada);
    TEST_ASSERT_TRUE(v.deveFechar); // acumula as duas regras (sem early-return)
}

static void test_engine_latch_persiste_entre_ticks()
{
    // Histerese: dispara <150, tick seguinte com valor na banda [150,160) segue latched.
    InterlockTable tbl;
    InterlockRule r; r.id = 1; r.tipo = IL_SENSOR; r.node = 0xAA; r.sensorIdx = 0;
    r.condicao = COND_MENOR_QUE; r.valorCenti = 150; r.histereseCenti = 10;
    r.acao = ACAO_FECHAR_E_BLOQUEAR; r.zoneIds[0] = 4;
    tbl.upsert(r);
    InterlockEngine eng;
    SensorSnapshot lo{0xAA, 0, true, false, 149};
    eng.evaluate(tbl, &lo, 1);
    TEST_ASSERT_TRUE(eng.zoneVerdict(4).deveFechar); // disparou
    SensorSnapshot band{0xAA, 0, true, false, 155};
    eng.evaluate(tbl, &band, 1);
    TEST_ASSERT_TRUE(eng.zoneVerdict(4).deveFechar); // banda: latch persiste
    SensorSnapshot hi{0xAA, 0, true, false, 160};
    eng.evaluate(tbl, &hi, 1);
    TEST_ASSERT_FALSE(eng.zoneVerdict(4).deveFechar); // desarmou
}

// Editing a rule in place kept the trip of the old one: a reading inside the new hysteresis band stayed blocked by a
// condition the new rule never met.
static void test_engine_edited_trigger_starts_disarmed()
{
    InterlockTable tbl;
    InterlockRule r;
    r.id = 1;
    r.tipo = IL_SENSOR;
    r.node = 0xAA;
    r.condicao = COND_MENOR_QUE;
    r.valorCenti = 300;
    r.histereseCenti = 10;
    r.acao = ACAO_FECHAR_E_BLOQUEAR;
    r.zoneIds[0] = 4;
    tbl.upsert(r);
    InterlockEngine eng;
    SensorSnapshot s{0xAA, 0, true, false, 155};
    eng.evaluate(tbl, &s, 1);
    TEST_ASSERT_TRUE(eng.zoneVerdict(4).deveFechar);

    InterlockRule edited = r;
    edited.valorCenti = 150; // 155 is not below 150, but it is inside the 150..160 band
    TEST_ASSERT_FALSE(sameInterlockTrigger(r, edited));
    tbl.upsert(edited);
    eng.rearm(tbl, 1);
    TEST_ASSERT_TRUE(eng.zoneVerdict(4).bloqueada); // nothing is released before the new rule is evaluated
    eng.evaluate(tbl, &s, 1);
    TEST_ASSERT_FALSE(eng.zoneVerdict(4).bloqueada);

    InterlockRule renamed = edited; // same trigger: a trip in force must survive the edit
    strcpy(renamed.mensagem, "x");
    renamed.zoneIds[1] = 5;
    TEST_ASSERT_TRUE(sameInterlockTrigger(edited, renamed));
}

static void test_local_latches_follow_their_rule()
{
    IrrigationSettings::LocalInterlock before[4] = {}, after[4] = {};
    before[0] = {0, COND_MENOR_QUE, 1, 0x01, 300, 10, 0, 0};
    before[1] = {1, COND_MENOR_QUE, 1, 0x02, 500, 10, 0, 0};
    bool latch[4] = {true, true, false, false};
    after[0] = before[1]; // rule 0 was deleted, rule 1 moved up and covers one more valve
    after[0].saidasValvMask = 0x06;
    after[1] = {0, COND_MENOR_QUE, 1, 0x01, 150, 10, 0, 0}; // new threshold
    carryLocalLatches(before, after, latch);
    TEST_ASSERT_TRUE(latch[0]);
    TEST_ASSERT_FALSE(latch[1]);
    TEST_ASSERT_FALSE(latch[2]);
}

static void test_engine_multiplos_caps_menor_vence()
{
    InterlockTable tbl;
    InterlockRule a; a.id = 1; a.tipo = IL_SIMULTANEIDADE; a.maxAbertas = 3;
    InterlockRule b; b.id = 2; b.tipo = IL_SIMULTANEIDADE; b.maxAbertas = 2;
    InterlockRule c; c.id = 3; c.tipo = IL_SIMULTANEIDADE; c.maxAbertas = 0; // ignorado
    tbl.upsert(a); tbl.upsert(b); tbl.upsert(c);
    InterlockEngine eng;
    TEST_ASSERT_EQUAL_UINT8(2, eng.evaluate(tbl, nullptr, 0)); // menor cap positivo
}

static void test_local_replica_fecha_e_bloqueia()
{
    IrrigationSettings::LocalInterlock rules[4] = {};
    rules[0].sensorIdx = 0; rules[0].condicao = COND_MAIOR_QUE; rules[0].valorCenti = 300;
    rules[0].histereseCenti = 20; rules[0].acao = ACAO_FECHAR_E_BLOQUEAR; rules[0].saidasValvMask = 0b00000010;
    IrrigationProto::SensorReading rd[1] = {};
    rd[0].id = 0; rd[0].tipo = 1; rd[0].valueCenti = 350; // > 300 -> dispara
    bool latch[4] = {false};
    LocalReplicaOut o = evalLocalInterlocks(rules, 4, rd, 1, latch);
    TEST_ASSERT_EQUAL_UINT8(0b00000010, o.fecharValvMask);
    TEST_ASSERT_EQUAL_UINT8(0b00000010, o.bloquearValvMask);
}

static void test_local_replica_slot_inativo_ignorado()
{
    IrrigationSettings::LocalInterlock rules[4] = {}; // saidasValvMask=0 && saidasGpoMask=0 -> inativo
    IrrigationProto::SensorReading rd[1] = {};
    bool latch[4] = {false};
    LocalReplicaOut o = evalLocalInterlocks(rules, 4, rd, 1, latch);
    TEST_ASSERT_EQUAL_UINT8(0, o.fecharValvMask);
    TEST_ASSERT_EQUAL_UINT8(0, o.bloquearValvMask);
    TEST_ASSERT_EQUAL_UINT8(0, o.fecharGpoMask);
    TEST_ASSERT_EQUAL_UINT8(0, o.bloquearGpoMask);
}

static void test_local_replica_gpo()
{
    IrrigationSettings::LocalInterlock rules[4] = {};
    rules[0].sensorIdx = 1; rules[0].condicao = COND_ATIVO;
    rules[0].acao = ACAO_FECHAR_E_BLOQUEAR; rules[0].saidasGpoMask = 0b00000001; // bomba = GPO 0
    IrrigationProto::SensorReading rd[1] = {};
    rd[0].id = 1; rd[0].tipo = 0; rd[0].valueCenti = 100; // digital ativo
    bool latch[4] = {false};
    LocalReplicaOut o = evalLocalInterlocks(rules, 4, rd, 1, latch);
    TEST_ASSERT_EQUAL_UINT8(0b00000001, o.fecharGpoMask);
    TEST_ASSERT_EQUAL_UINT8(0b00000001, o.bloquearGpoMask);
    TEST_ASSERT_EQUAL_UINT8(0, o.fecharValvMask);
}

// A station that went silent used to leave its last good reading in force, so a pump could run dry behind an
// interlock that looked healthy. Stale data now trips the rule.
static InterlockRule stale_rule(uint8_t acao)
{
    InterlockRule r;
    r.id = 1;
    r.tipo = IL_SENSOR;
    r.node = 0xAA;
    r.condicao = COND_MENOR_QUE;
    r.valorCenti = 150;
    r.histereseCenti = 10;
    r.acao = acao;
    r.zoneIds[0] = 4;
    return r;
}

static void test_engine_stale_sensor_fails_closed()
{
    InterlockTable tbl;
    tbl.upsert(stale_rule(ACAO_FECHAR_E_BLOQUEAR));
    InterlockEngine eng;
    SensorSnapshot s{0xAA, 0, true, false, 500};
    eng.evaluate(tbl, &s, 1);
    TEST_ASSERT_FALSE(eng.zoneVerdict(4).bloqueada);
    s.stale = true;
    eng.evaluate(tbl, &s, 1);
    TEST_ASSERT_TRUE(eng.zoneVerdict(4).deveFechar);
}

static void test_engine_stale_sensor_respects_block_only_action()
{
    InterlockTable tbl;
    tbl.upsert(stale_rule(ACAO_BLOQUEAR_ABERTURA));
    InterlockEngine eng;
    SensorSnapshot s{0xAA, 0, true, false, 500};
    s.stale = true;
    eng.evaluate(tbl, &s, 1);
    TEST_ASSERT_TRUE(eng.zoneVerdict(4).bloqueada);
    TEST_ASSERT_FALSE(eng.zoneVerdict(4).deveFechar);
}

static void test_engine_recovers_when_reading_is_fresh_again()
{
    InterlockTable tbl;
    tbl.upsert(stale_rule(ACAO_FECHAR_E_BLOQUEAR));
    InterlockEngine eng;
    SensorSnapshot s{0xAA, 0, true, false, 155}; // inside the hysteresis band, never tripped
    eng.evaluate(tbl, &s, 1);
    s.stale = true;
    eng.evaluate(tbl, &s, 1);
    s.stale = false;
    eng.evaluate(tbl, &s, 1);
    TEST_ASSERT_FALSE(eng.zoneVerdict(4).bloqueada); // staleness must not set the hysteresis latch
}

static void test_stale_deadline_follows_station_settings()
{
    TEST_ASSERT_EQUAL_UINT32(35u * 60000u, sensorStaleAfterMs(35, 10));
    TEST_ASSERT_EQUAL_UINT32(180u * 60000u, sensorStaleAfterMs(35, 60)); // slow heartbeat is not silence
}

static Zone out_zone(uint8_t id, uint32_t node, uint8_t tipo, uint8_t index)
{
    Zone z;
    z.id = id;
    z.node = node;
    z.tipo = tipo;
    z.index = index;
    return z;
}

// Bug D: a pulse names an output, not a zone, so the rules of the zone behind it were never consulted.
static void test_output_verdict_finds_the_blocked_zone_behind_an_output()
{
    InterlockTable tbl;
    tbl.upsert(stale_rule(ACAO_FECHAR_E_BLOQUEAR)); // blocks zone 4
    InterlockEngine eng;
    SensorSnapshot s{0xAA, 0, true, false, 100}; // below the 150 threshold
    eng.evaluate(tbl, &s, 1);
    ZoneTable zones;
    zones.upsert(out_zone(3, 0xB, 0, 1)); // shares the valve with zone 4
    zones.upsert(out_zone(4, 0xB, 0, 1));
    uint8_t zoneId = 0;
    TEST_ASSERT_TRUE(eng.outputVerdict(zones, 0xB, 0, 1, zoneId).bloqueada);
    TEST_ASSERT_EQUAL_UINT8(4, zoneId);
    TEST_ASSERT_FALSE(eng.outputVerdict(zones, 0xB, 1, 1, zoneId).bloqueada); // same index, but a GPO
    TEST_ASSERT_EQUAL_UINT8(0, zoneId);
    TEST_ASSERT_FALSE(eng.outputVerdict(zones, 0xC, 0, 1, zoneId).bloqueada);
}

static void test_output_verdict_reports_the_zone_when_free()
{
    InterlockEngine eng;
    ZoneTable zones;
    zones.upsert(out_zone(7, 0xB, 1, 0));
    uint8_t zoneId = 0;
    TEST_ASSERT_FALSE(eng.outputVerdict(zones, 0xB, 1, 0, zoneId).bloqueada);
    TEST_ASSERT_EQUAL_UINT8(7, zoneId);
}

// A button got OK for a zone whose group pump was interlocked: only the zone's own verdict was checked.
static void test_open_is_blocked_by_the_zone_or_its_pump()
{
    InterlockTable tbl;
    InterlockRule r;
    r.id = 1;
    r.tipo = IL_SENSOR;
    r.node = 0xAA;
    r.condicao = COND_ATIVO;
    r.acao = ACAO_BLOQUEAR_ABERTURA;
    r.zoneIds[0] = 9; // the pump
    tbl.upsert(r);
    InterlockEngine eng;
    SensorSnapshot s{0xAA, 0, true, true, 0};
    eng.evaluate(tbl, &s, 1);
    TEST_ASSERT_TRUE(eng.openBlocked(4, 9));
    TEST_ASSERT_TRUE(eng.openBlocked(9, 0));
    TEST_ASSERT_FALSE(eng.openBlocked(4, 0)); // group without a pump
    TEST_ASSERT_FALSE(eng.openBlocked(4, 8));
    s.active = false;
    eng.evaluate(tbl, &s, 1);
    TEST_ASSERT_FALSE(eng.openBlocked(4, 9));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_digital_ativo);
    RUN_TEST(test_analog_menor_que_com_histerese);
    RUN_TEST(test_analog_maior_que_com_histerese);
    RUN_TEST(test_engine_fecha_e_bloqueia_zona);
    RUN_TEST(test_engine_todas_zonas_e_bloquear_abertura);
    RUN_TEST(test_engine_cap_simultaneidade);
    RUN_TEST(test_engine_sensor_ausente_nao_dispara);
    RUN_TEST(test_engine_duas_regras_mesma_zona_combina);
    RUN_TEST(test_engine_latch_persiste_entre_ticks);
    RUN_TEST(test_engine_edited_trigger_starts_disarmed);
    RUN_TEST(test_local_latches_follow_their_rule);
    RUN_TEST(test_engine_multiplos_caps_menor_vence);
    RUN_TEST(test_local_replica_fecha_e_bloqueia);
    RUN_TEST(test_local_replica_slot_inativo_ignorado);
    RUN_TEST(test_local_replica_gpo);
    RUN_TEST(test_engine_stale_sensor_fails_closed);
    RUN_TEST(test_engine_stale_sensor_respects_block_only_action);
    RUN_TEST(test_engine_recovers_when_reading_is_fresh_again);
    RUN_TEST(test_stale_deadline_follows_station_settings);
    RUN_TEST(test_output_verdict_finds_the_blocked_zone_behind_an_output);
    RUN_TEST(test_output_verdict_reports_the_zone_when_free);
    RUN_TEST(test_open_is_blocked_by_the_zone_or_its_pump);
    exit(UNITY_END());
}
void loop() {}
