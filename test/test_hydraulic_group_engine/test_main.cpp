#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/HydraulicGroupEngine.h"
#include <unity.h>

using State = HydraulicGroupEngine::State;

static const uint32_t NODE = 0xAABBCCDD;

void setUp(void) {}
void tearDown(void) {}

// Monta ZoneTable: válvulas 1,2 (tipo valvula, index 0/1) + bomba zona 9 (gpo, index 0), todas em NODE.
static void seedZones(ZoneTable &z)
{
    Zone v1; v1.id = 1; v1.node = NODE; v1.tipo = 0; v1.index = 0; v1.maxMin = 120; z.upsert(v1);
    Zone v2; v2.id = 2; v2.node = NODE; v2.tipo = 0; v2.index = 1; v2.maxMin = 120; z.upsert(v2);
    Zone pb; pb.id = 9; pb.node = NODE; pb.tipo = 1; pb.index = 0; pb.maxMin = 120; z.upsert(pb);
}

static HydraulicGroup grp()
{
    HydraulicGroup g;
    g.id = 1; g.bombaZoneId = 9;
    g.zoneIds[0] = 1; g.zoneIds[1] = 2; g.zoneCount = 2;
    g.minOpen = 1; g.maxOpen = 1; g.transicao = 0; // abrir_antes_de_fechar
    g.overlapS = 10; g.startAfterOpenS = 5; g.stopBeforeCloseS = 8;
    g.minRunMin = 0; g.maxStartsHour = 0; // sem bridging/rate p/ este teste
    return g;
}

// helper: dá 1 tick e devolve o único emit esperado (falha se != 1).
static GroupEmit tick1(HydraulicGroupEngine &e, const HydraulicGroupTable &t, const ZoneTable &z, uint32_t ms)
{
    GroupEmit out[4];
    size_t n = e.tick(t, z, ms, out, 4);
    TEST_ASSERT_EQUAL_UINT32(1, n);
    return out[0];
}

static void tickNone(HydraulicGroupEngine &e, const HydraulicGroupTable &t, const ZoneTable &z, uint32_t ms)
{
    GroupEmit out[4];
    TEST_ASSERT_EQUAL_UINT32(0, e.tick(t, z, ms, out, 4));
}

static void test_happy_path_min1()
{
    ZoneTable z; seedZones(z);
    HydraulicGroupTable t; t.upsert(grp());
    HydraulicGroupEngine e; e.reset();

    // Cronograma manda abrir V1 por 600 s.
    e.setDesired(1, 1, true, 600);

    // tick 1: abre V1.
    GroupEmit em = tick1(e, t, z, 1000);
    TEST_ASSERT_EQUAL_UINT8(1, em.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, em.action);
    TEST_ASSERT_EQUAL_UINT16(600, em.durationS);
    TEST_ASSERT_EQUAL_HEX32(NODE, em.node);
    e.noteSent(NODE, 1, 1, 501);

    // sem ACK ainda -> nada.
    tickNone(e, t, z, 1000);
    e.onAck(NODE, 501); // V1 confirmada

    // ainda dentro de startAfterOpenS (5 s) -> nada.
    tickNone(e, t, z, 2000);

    // 5 s depois: liga bomba (zona 9, gpo, index 0), dur = 600+120.
    GroupEmit pump = tick1(e, t, z, 6000);
    TEST_ASSERT_EQUAL_UINT8(9, pump.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, pump.action);
    TEST_ASSERT_EQUAL_UINT8(1, pump.tipo);
    TEST_ASSERT_EQUAL_UINT16(720, pump.durationS);
    e.noteSent(NODE, 9, 1, 502);
    e.onAck(NODE, 502);

    // RUNNING, desejo satisfeito -> nada.
    tickNone(e, t, z, 6000);
    TEST_ASSERT_EQUAL(State::RUNNING, e.stateOf(1));
    TEST_ASSERT_TRUE(e.pumpOn(1));

    // Transição: cronograma fecha V1, abre V2 (mesmo tick).
    e.setDesired(1, 1, false, 0);
    e.setDesired(1, 2, true, 600);

    // abrir_antes_de_fechar: abre V2 primeiro.
    GroupEmit o2 = tick1(e, t, z, 100000);
    TEST_ASSERT_EQUAL_UINT8(2, o2.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, o2.action);
    e.noteSent(NODE, 2, 1, 503);
    e.onAck(NODE, 503);

    // durante a sobreposição (10 s) -> nada.
    tickNone(e, t, z, 105000);

    // após overlap: fecha V1.
    GroupEmit c1 = tick1(e, t, z, 110001);
    TEST_ASSERT_EQUAL_UINT8(1, c1.zoneId);
    TEST_ASSERT_EQUAL_UINT8(0, c1.action);
    e.noteSent(NODE, 1, 0, 504);
    e.onAck(NODE, 504);
    TEST_ASSERT_EQUAL(State::RUNNING, e.stateOf(1));

    // Fim: cronograma fecha V2 (última).
    e.setDesired(1, 2, false, 0);

    // desliga bomba primeiro.
    GroupEmit poff = tick1(e, t, z, 700000);
    TEST_ASSERT_EQUAL_UINT8(9, poff.zoneId);
    TEST_ASSERT_EQUAL_UINT8(0, poff.action);
    e.noteSent(NODE, 9, 0, 505);
    e.onAck(NODE, 505);
    TEST_ASSERT_FALSE(e.pumpOn(1));

    // drena parar_antes_de_fechar_s (8 s) -> nada.
    tickNone(e, t, z, 702000);

    // fecha última válvula.
    GroupEmit clast = tick1(e, t, z, 708001);
    TEST_ASSERT_EQUAL_UINT8(2, clast.zoneId);
    TEST_ASSERT_EQUAL_UINT8(0, clast.action);
    e.noteSent(NODE, 2, 0, 506);
    e.onAck(NODE, 506);

    tickNone(e, t, z, 708001);
    TEST_ASSERT_EQUAL(State::IDLE, e.stateOf(1));
}

static void test_fechar_antes_de_abrir()
{
    ZoneTable z; seedZones(z);
    HydraulicGroup g = grp();
    g.transicao = 1; // fechar_antes_de_abrir
    HydraulicGroupTable t; t.upsert(g);
    HydraulicGroupEngine e; e.reset();

    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1); // abre V1
    tick1(e, t, z, 6000); e.noteSent(NODE, 9, 1, 2); e.onAck(NODE, 2); // bomba
    TEST_ASSERT_EQUAL(State::RUNNING, e.stateOf(1));

    // transição: fecha V1 ANTES de abrir V2 (sem overlap).
    e.setDesired(1, 1, false, 0);
    e.setDesired(1, 2, true, 600);
    GroupEmit c1 = tick1(e, t, z, 100000);
    TEST_ASSERT_EQUAL_UINT8(1, c1.zoneId);
    TEST_ASSERT_EQUAL_UINT8(0, c1.action); // fecha primeiro
    e.noteSent(NODE, 1, 0, 3); e.onAck(NODE, 3);
    GroupEmit o2 = tick1(e, t, z, 100000);
    TEST_ASSERT_EQUAL_UINT8(2, o2.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, o2.action); // abre depois
}

static void test_min_open_2()
{
    ZoneTable z; seedZones(z);
    HydraulicGroup g = grp();
    g.minOpen = 2; g.maxOpen = 2;
    HydraulicGroupTable t; t.upsert(g);
    HydraulicGroupEngine e; e.reset();

    e.setDesired(1, 1, true, 600);
    e.setDesired(1, 2, true, 600);
    // abre as 2 válvulas antes da bomba.
    GroupEmit a = tick1(e, t, z, 1000); e.noteSent(NODE, a.zoneId, 1, 1); e.onAck(NODE, 1);
    GroupEmit b = tick1(e, t, z, 1000); e.noteSent(NODE, b.zoneId, 1, 2); e.onAck(NODE, 2);
    TEST_ASSERT_TRUE((a.zoneId == 1 && b.zoneId == 2) || (a.zoneId == 2 && b.zoneId == 1));
    TEST_ASSERT_EQUAL_UINT8(1, a.action);
    TEST_ASSERT_EQUAL_UINT8(1, b.action);
    // só então a bomba.
    GroupEmit pump = tick1(e, t, z, 6000);
    TEST_ASSERT_EQUAL_UINT8(9, pump.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, pump.action);
    e.noteSent(NODE, 9, 1, 3);
    e.onAck(NODE, 3);
    TEST_ASSERT_EQUAL(State::RUNNING, e.stateOf(1));
    TEST_ASSERT_TRUE(e.pumpOn(1));
}

static void test_renova_bomba_na_transicao()
{
    ZoneTable z; seedZones(z);
    HydraulicGroupTable t; t.upsert(grp());
    HydraulicGroupEngine e; e.reset();

    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1);
    GroupEmit p1 = tick1(e, t, z, 6000); e.noteSent(NODE, 9, 1, 2); e.onAck(NODE, 2);
    TEST_ASSERT_EQUAL_UINT16(720, p1.durationS);

    // transição V1->V2 com nova duração menor.
    e.setDesired(1, 1, false, 0);
    e.setDesired(1, 2, true, 300);
    GroupEmit o2 = tick1(e, t, z, 100000); e.noteSent(NODE, 2, 1, 3); e.onAck(NODE, 3); // abre V2
    GroupEmit c1 = tick1(e, t, z, 110001); e.noteSent(NODE, 1, 0, 4); e.onAck(NODE, 4); // fecha V1
    // renovação: bomba re-enviada com dur = 300+120 = 420.
    GroupEmit pr = tick1(e, t, z, 110001);
    TEST_ASSERT_EQUAL_UINT8(9, pr.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, pr.action);
    TEST_ASSERT_EQUAL_UINT16(420, pr.durationS);
}

static void test_open_next_falha_renova_corrente()
{
    ZoneTable z; seedZones(z);
    HydraulicGroupTable t; t.upsert(grp());
    HydraulicGroupEngine e; e.reset();
    // liga V1 (600 s) + bomba
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1);
    tick1(e, t, z, 6000); e.noteSent(NODE, 9, 1, 2); e.onAck(NODE, 2);
    // transição: abre V2 mas FALHA (sem ACK após retries)
    e.setDesired(1, 1, false, 0);
    e.setDesired(1, 2, true, 600);
    GroupEmit o2 = tick1(e, t, z, 100000); e.noteSent(NODE, 2, 1, 3);
    e.onCmdFailed(NODE, 2, 1);
    // V1 aberta em t=1000 por 600 s -> expira ~601000ms; agora 100000 -> longe do prazo -> renova V1.
    GroupEmit renov = tick1(e, t, z, 100000);
    TEST_ASSERT_EQUAL_UINT8(1, renov.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, renov.action);
    HydraulicGroupEngine::GroupAlert al;
    bool got = false;
    while (e.takeAlert(al)) if (al.code == HydraulicGroupEngine::GA_OPEN_FAIL_RENEW) got = true;
    TEST_ASSERT_TRUE(got);
}

static void test_open_next_falha_sem_renovar_desliga_bomba()
{
    ZoneTable z; seedZones(z);
    HydraulicGroupTable t; t.upsert(grp());
    HydraulicGroupEngine e; e.reset();
    e.setDesired(1, 1, true, 30); // dur curta: 30 s
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1); // V1 expira ~31000ms
    tick1(e, t, z, 6000); e.noteSent(NODE, 9, 1, 2); e.onAck(NODE, 2);
    e.setDesired(1, 1, false, 0);
    e.setDesired(1, 2, true, 600);
    tick1(e, t, z, 25000); e.noteSent(NODE, 2, 1, 3);
    e.onCmdFailed(NODE, 2, 1); // perto do prazo de V1 (31000)
    GroupEmit poff = tick1(e, t, z, 30000);
    TEST_ASSERT_EQUAL_UINT8(9, poff.zoneId); // desliga a bomba primeiro
    TEST_ASSERT_EQUAL_UINT8(0, poff.action);
    TEST_ASSERT_EQUAL(State::PUMP_OFF_WAIT, e.stateOf(1));
    HydraulicGroupEngine::GroupAlert al;
    bool got = false;
    while (e.takeAlert(al)) if (al.code == HydraulicGroupEngine::GA_OPEN_FAIL_PUMPOFF) got = true;
    TEST_ASSERT_TRUE(got);
}

static void test_close_prev_falha_alerta()
{
    ZoneTable z; seedZones(z);
    HydraulicGroupTable t; t.upsert(grp());
    HydraulicGroupEngine e; e.reset();
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1);
    tick1(e, t, z, 6000); e.noteSent(NODE, 9, 1, 2); e.onAck(NODE, 2);
    e.setDesired(1, 1, false, 0);
    e.setDesired(1, 2, true, 600);
    tick1(e, t, z, 100000); e.noteSent(NODE, 2, 1, 3); e.onAck(NODE, 3); // abre V2
    GroupEmit c1 = tick1(e, t, z, 110001); e.noteSent(NODE, 1, 0, 4);   // fecha V1
    e.onCmdFailed(NODE, 1, 0); // fechar V1 falha
    HydraulicGroupEngine::GroupAlert al; bool got = false;
    while (e.takeAlert(al)) if (al.code == HydraulicGroupEngine::GA_CLOSE_FAIL) got = true;
    TEST_ASSERT_TRUE(got);
    // invariante seguro: grupo segue com bomba ligada (válvula a mais = pressão menor).
    TEST_ASSERT_TRUE(e.pumpOn(1));
}

static void test_bridging_sem_nova_partida()
{
    ZoneTable z; seedZones(z);
    HydraulicGroup g = grp();
    g.minRunMin = 10; g.maxStartsHour = 6;
    HydraulicGroupTable t; t.upsert(g);
    HydraulicGroupEngine e; e.reset();
    e.setDesired(1, 1, true, 60);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1);
    tick1(e, t, z, 6000); e.noteSent(NODE, 9, 1, 2); e.onAck(NODE, 2); // 1 partida
    // V1 deixa de ser desejada; gap curto -> bomba fica ligada (ponte).
    e.setDesired(1, 1, false, 0);
    tickNone(e, t, z, 120000); // 2 min depois, dentro de minRunMin(10 min): bomba NÃO desliga
    TEST_ASSERT_TRUE(e.pumpOn(1));
    TEST_ASSERT_EQUAL(State::RUNNING, e.stateOf(1));
    // chega V2 -> retoma sem nova partida.
    e.setDesired(1, 2, true, 60);
    GroupEmit o2 = tick1(e, t, z, 130000);
    TEST_ASSERT_EQUAL_UINT8(2, o2.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, o2.action);
}

static void test_max_partidas_defer()
{
    ZoneTable z; seedZones(z);
    HydraulicGroup g = grp();
    g.minRunMin = 0; g.maxStartsHour = 1; // só 1 partida/h
    HydraulicGroupTable t; t.upsert(g);
    HydraulicGroupEngine e; e.reset();
    // 1ª partida ok
    e.setDesired(1, 1, true, 60);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1);
    tick1(e, t, z, 6000); e.noteSent(NODE, 9, 1, 2); e.onAck(NODE, 2);
    // encerra tudo
    e.setDesired(1, 1, false, 0);
    tick1(e, t, z, 70000); e.noteSent(NODE, 9, 0, 3); e.onAck(NODE, 3); // bomba off
    tick1(e, t, z, 80000); e.noteSent(NODE, 1, 0, 4); e.onAck(NODE, 4); // fecha V1
    TEST_ASSERT_EQUAL(State::IDLE, e.stateOf(1));
    // 2ª demanda: partida bloqueada (1/h) -> DEFER, válvula fica fechada.
    e.setDesired(1, 2, true, 60);
    tickNone(e, t, z, 90000); // não abre V2 (não abre válvula sem bomba)
    TEST_ASSERT_EQUAL(State::DEFERRED, e.stateOf(1));
    HydraulicGroupEngine::GroupAlert al; bool got = false;
    while (e.takeAlert(al)) if (al.code == HydraulicGroupEngine::GA_DEFER_RATE) got = true;
    TEST_ASSERT_TRUE(got);
}

// pruneStarts(): a idade da partida é sem sinal. Com sinal, uma partida de 25 a 50 dias atrás parecia
// recente e a bomba ficava bloqueada por max_partidas_hora depois de um período longo sem irrigar.
static void test_max_partidas_libera_apos_30_dias_ocioso()
{
    ZoneTable z;
    seedZones(z);
    HydraulicGroup g = grp();
    g.maxStartsHour = 1;
    HydraulicGroupTable t;
    t.upsert(g);
    HydraulicGroupEngine e;
    e.reset();
    e.setDesired(1, 1, true, 60);
    tick1(e, t, z, 1000);
    e.noteSent(NODE, 1, 1, 1);
    e.onAck(NODE, 1);
    tick1(e, t, z, 6000);
    e.noteSent(NODE, 9, 1, 2);
    e.onAck(NODE, 2);
    e.setDesired(1, 1, false, 0);
    tick1(e, t, z, 70000);
    e.noteSent(NODE, 9, 0, 3);
    e.onAck(NODE, 3); // bomba off
    tick1(e, t, z, 80000);
    e.noteSent(NODE, 1, 0, 4);
    e.onAck(NODE, 4); // fecha V1
    TEST_ASSERT_EQUAL(State::IDLE, e.stateOf(1));

    const uint32_t dias30 = 30u * 24u * 3600u * 1000u; // > 2^31 ms
    e.setDesired(1, 2, true, 60);
    GroupEmit em = tick1(e, t, z, dias30);
    TEST_ASSERT_EQUAL_UINT8(2, em.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, em.action);
    TEST_ASSERT_EQUAL(State::OPENING, e.stateOf(1));
}

static void test_grupo_sem_bomba()
{
    ZoneTable z; seedZones(z);
    HydraulicGroup g = grp();
    g.bombaZoneId = 0; g.minOpen = 1; g.maxOpen = 2; // simultaneidade pura
    HydraulicGroupTable t; t.upsert(g);
    HydraulicGroupEngine e; e.reset();
    e.setDesired(1, 1, true, 600);
    GroupEmit o1 = tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1);
    TEST_ASSERT_EQUAL_UINT8(1, o1.zoneId);
    // sem bomba: nenhuma emissão de gpo de bomba; vai direto a RUNNING (sem esperar startAfterOpen).
    tickNone(e, t, z, 6000);
    TEST_ASSERT_EQUAL(State::RUNNING, e.stateOf(1));
    TEST_ASSERT_FALSE(e.pumpOn(1));
}

static void test_reboot_reconcilia_desliga_bomba()
{
    ZoneTable z; seedZones(z);
    HydraulicGroup g = grp();
    g.minOpen = 1; g.maxOpen = 1;
    HydraulicGroupTable t; t.upsert(g);
    HydraulicGroupEngine e; e.reset();
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1);
    tick1(e, t, z, 6000); e.noteSent(NODE, 9, 1, 2); e.onAck(NODE, 2);
    TEST_ASSERT_TRUE(e.pumpOn(1));
    // estação reinicia: V1 caiu fora da orquestração -> heartbeat revela fechada.
    e.observeActual(1, 1, false); // actual-set cai < minOpen
    GroupEmit poff = tick1(e, t, z, 50000);
    TEST_ASSERT_EQUAL_UINT8(9, poff.zoneId);
    TEST_ASSERT_EQUAL_UINT8(0, poff.action); // parada ordenada da bomba
    HydraulicGroupEngine::GroupAlert al; bool got = false;
    while (e.takeAlert(al)) if (al.code == HydraulicGroupEngine::GA_REBOOT_RECONCILE) got = true;
    TEST_ASSERT_TRUE(got);
}

// Bug 1: NACK (estação rejeitou o comando) NÃO deve avançar o motor como se a bomba tivesse ligado.
static void test_nack_bomba_nao_liga()
{
    ZoneTable z; seedZones(z);
    HydraulicGroupTable t; t.upsert(grp());
    HydraulicGroupEngine e; e.reset();

    // abre V1 (ack), leva o grupo a PUMP_WAIT_ACK.
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 501); e.onAck(NODE, 501);
    GroupEmit pump = tick1(e, t, z, 6000); // emite a bomba
    TEST_ASSERT_EQUAL_UINT8(9, pump.zoneId);
    TEST_ASSERT_EQUAL_UINT8(1, pump.action);
    TEST_ASSERT_EQUAL(State::PUMP_WAIT_ACK, e.stateOf(1));
    e.noteSent(NODE, 9, 1, 502);

    // NACK na abertura da bomba: a bomba NÃO ligou.
    e.onNack(NODE, 502);
    TEST_ASSERT_FALSE(e.pumpOn(1)); // a bomba não veio ligada
    // onCmdFailed de open estaciona em RUNNING+openFailPending (pump=false); o próximo tick
    // aborta (Bug 4). O que NÃO pode acontecer é o estado falso "RUNNING com bomba ligada".
    TEST_ASSERT_FALSE(e.stateOf(1) == State::RUNNING && e.pumpOn(1));

    // NACK == falha de open da bomba -> mesmo tratamento de onCmdFailed: openFailPending.
    // O próximo tick (Bug 4) aborta com segurança em vez de fingir que a bomba está ligada.
    GroupEmit out[4];
    e.tick(t, z, 6000, out, 4);
    TEST_ASSERT_FALSE(e.pumpOn(1)); // continua sem bomba
}

static void test_getters_currentZone_openCount()
{
    // Fixture: 1 grupo, 2 zonas (ids 3 e 4), minOpen=1, sem bomba.
    static const uint32_t N2 = 0x11223344;
    ZoneTable z;
    Zone v3; v3.id = 3; v3.node = N2; v3.tipo = 0; v3.index = 0; v3.maxMin = 120; z.upsert(v3);
    Zone v4; v4.id = 4; v4.node = N2; v4.tipo = 0; v4.index = 1; v4.maxMin = 120; z.upsert(v4);
    HydraulicGroup g;
    g.id = 1; g.bombaZoneId = 0;
    g.zoneIds[0] = 3; g.zoneIds[1] = 4; g.zoneCount = 2;
    g.minOpen = 1; g.maxOpen = 2; g.transicao = 0;
    g.overlapS = 0; g.startAfterOpenS = 0; g.stopBeforeCloseS = 0;
    g.minRunMin = 0; g.maxStartsHour = 0;
    HydraulicGroupTable t; t.upsert(g);
    HydraulicGroupEngine eng; eng.reset();

    // Ocioso: getters retornam zero.
    TEST_ASSERT_EQUAL_UINT8(0, eng.currentZone(1));
    TEST_ASSERT_EQUAL_UINT8(0, eng.openConfirmedCount(1));
    TEST_ASSERT_EQUAL_UINT8(0, eng.currentZone(0));   // groupId inválido
    TEST_ASSERT_EQUAL_UINT8(0, eng.currentZone(9));   // groupId inválido

    // Deseja abrir z3; drena tick e confirma via observeActual.
    GroupEmit emits[8];
    eng.setDesired(1, 3, true, 60);
    eng.tick(t, z, 1000, emits, 8);
    eng.observeActual(1, 3, true);
    eng.tick(t, z, 2000, emits, 8);

    TEST_ASSERT_EQUAL_UINT8(1, eng.openConfirmedCount(1));
}

// Bug 4: falha de PARTIDA da bomba não deve laçar re-abrindo válvula; aborta e fecha tudo.
static void test_pump_start_falha_fecha_tudo()
{
    ZoneTable z; seedZones(z);
    HydraulicGroup g = grp();
    g.minOpen = 1;
    HydraulicGroupTable t; t.upsert(g);
    HydraulicGroupEngine e; e.reset();

    // abre V1 (ack); tick emite a bomba.
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1);
    GroupEmit pump = tick1(e, t, z, 6000);
    TEST_ASSERT_EQUAL_UINT8(9, pump.zoneId);
    e.noteSent(NODE, 9, 1, 2);

    // a partida da bomba FALHA (esgotou retries): openFailPending com openFailZone == bomba.
    e.onCmdFailed(NODE, 9, 1);
    TEST_ASSERT_FALSE(e.pumpOn(1));

    // tick: NÃO re-abre V1 como "renovação"; aborta -> DRAIN e alerta GA_OPEN_FAIL_PUMPOFF.
    GroupEmit out[4];
    size_t n = e.tick(t, z, 6000, out, 4);
    for (size_t i = 0; i < n; i++) {
        // nada re-aberto: não pode emitir abrir V1.
        TEST_ASSERT_FALSE(out[i].zoneId == 1 && out[i].action == 1);
    }
    TEST_ASSERT_FALSE(e.pumpOn(1));
    State st = e.stateOf(1);
    TEST_ASSERT_TRUE(st == State::DRAIN || st == State::CLOSE_LAST_WAIT || st == State::IDLE);

    HydraulicGroupEngine::GroupAlert al; bool got = false;
    while (e.takeAlert(al)) if (al.code == HydraulicGroupEngine::GA_OPEN_FAIL_PUMPOFF) got = true;
    TEST_ASSERT_TRUE(got);

    // segue fechando V1 (drena parar_antes_de_fechar_s = 8 s, depois fecha a última).
    GroupEmit clast = tick1(e, t, z, 20000);
    TEST_ASSERT_EQUAL_UINT8(1, clast.zoneId);
    TEST_ASSERT_EQUAL_UINT8(0, clast.action);
    TEST_ASSERT_FALSE(e.pumpOn(1)); // bomba nunca ligou
}

// Stopping before the pump started used to switch the pump on just to switch it off again.
static void test_stop_before_pump_start_never_starts_it()
{
    ZoneTable z;
    seedZones(z);
    HydraulicGroupTable t;
    t.upsert(grp());
    HydraulicGroupEngine e;
    e.reset();
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000);
    e.noteSent(NODE, 1, 1, 1);
    e.onAck(NODE, 1);
    e.setDesired(1, 1, false, 0);
    tickNone(e, t, z, 6000); // the pump was due here
    GroupEmit c = tick1(e, t, z, 14000);
    TEST_ASSERT_EQUAL_UINT8(1, c.zoneId);
    TEST_ASSERT_EQUAL_UINT8(0, c.action);
    e.noteSent(NODE, 1, 0, 2);
    e.onAck(NODE, 2);
    TEST_ASSERT_EQUAL(State::IDLE, e.stateOf(1));
}

// The cycle used to end after the first close, leaving the other valves open.
static void test_stop_closes_every_open_valve()
{
    ZoneTable z;
    seedZones(z);
    HydraulicGroup g = grp();
    g.minOpen = g.maxOpen = 2;
    HydraulicGroupTable t;
    t.upsert(g);
    HydraulicGroupEngine e;
    e.reset();
    e.setDesired(1, 1, true, 600);
    e.setDesired(1, 2, true, 600);
    for (uint32_t seq = 1; seq <= 3; seq++) { // two valves, then the pump
        GroupEmit em = tick1(e, t, z, 6000 * seq);
        e.noteSent(NODE, em.zoneId, 1, seq);
        e.onAck(NODE, seq);
    }
    TEST_ASSERT_TRUE(e.pumpOn(1));
    e.setDesired(1, 1, false, 0);
    e.setDesired(1, 2, false, 0);
    GroupEmit off = tick1(e, t, z, 100000);
    TEST_ASSERT_EQUAL_UINT8(9, off.zoneId);
    e.noteSent(NODE, 9, 0, 4);
    e.onAck(NODE, 4);
    GroupEmit c1 = tick1(e, t, z, 108000);
    e.noteSent(NODE, c1.zoneId, 0, 5);
    e.onAck(NODE, 5);
    GroupEmit c2 = tick1(e, t, z, 109000);
    TEST_ASSERT_EQUAL_UINT8(0, c2.action);
    TEST_ASSERT_NOT_EQUAL(c1.zoneId, c2.zoneId);
    e.noteSent(NODE, c2.zoneId, 0, 6);
    e.onAck(NODE, 6);
    TEST_ASSERT_EQUAL(State::IDLE, e.stateOf(1));
}

// A failed open is retried by renewing the current zone. After a stop there is nothing to renew.
static void test_failed_open_after_stop_does_not_reopen()
{
    ZoneTable z;
    seedZones(z);
    HydraulicGroupTable t;
    t.upsert(grp());
    HydraulicGroupEngine e;
    e.reset();
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000);
    e.noteSent(NODE, 1, 1, 1);
    e.setDesired(1, 1, false, 0);
    e.onCmdFailed(NODE, 1, 1);
    for (uint32_t ms = 25000; ms < 60000; ms += 1000)
        tickNone(e, t, z, ms);
    TEST_ASSERT_EQUAL(State::IDLE, e.stateOf(1));
}

// Normal pump starts and stops used to reach the panel as "command failed".
static void test_alert_arg_skips_pump_on_and_off()
{
    using E = HydraulicGroupEngine;
    uint32_t arg = 0;
    TEST_ASSERT_FALSE(E::alertArg({3, E::GA_PUMP_ON, 9}, arg));
    TEST_ASSERT_FALSE(E::alertArg({3, E::GA_PUMP_OFF, 9}, arg));
    TEST_ASSERT_FALSE(E::alertArg({3, E::GA_NONE, 0}, arg));
}

// The panel decodes this layout: code | zone << 8 | group << 16, with these exact code values.
static void test_alert_arg_layout()
{
    using E = HydraulicGroupEngine;
    const uint8_t codes[] = {E::GA_OPEN_FAIL_RENEW, E::GA_OPEN_FAIL_PUMPOFF, E::GA_CLOSE_FAIL,      E::GA_ORDERED_SHUTDOWN,
                             E::GA_DEFER_RATE,      E::GA_DEFER_MINOPEN,     E::GA_REBOOT_RECONCILE};
    for (uint8_t i = 0; i < sizeof(codes); i++) {
        uint32_t arg = 0;
        TEST_ASSERT_TRUE(E::alertArg({8, codes[i], 255}, arg));
        TEST_ASSERT_EQUAL_HEX32(0x08FF00u | (3u + i), arg);
    }
}

static void startPump(HydraulicGroupEngine &e, const HydraulicGroupTable &t, const ZoneTable &z)
{
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000);
    e.noteSent(NODE, 1, 1, 1);
    e.onAck(NODE, 1);
    tick1(e, t, z, 6000);
    e.noteSent(NODE, 9, 1, 2);
    e.onAck(NODE, 2);
    TEST_ASSERT_TRUE(e.pumpOn(1));
}

// Edits are refused on this answer: it must cover the pump and every member, and only while the cycle runs.
static void test_busy_covers_pump_and_members_during_cycle()
{
    ZoneTable z;
    seedZones(z);
    HydraulicGroupTable t;
    t.upsert(grp());
    HydraulicGroupEngine e;
    TEST_ASSERT_FALSE(e.anyBusy());
    TEST_ASSERT_FALSE(e.zoneBusy(t, 1));
    startPump(e, t, z);
    TEST_ASSERT_TRUE(e.anyBusy());
    TEST_ASSERT_TRUE(e.busy(1));
    TEST_ASSERT_TRUE(e.zoneBusy(t, 1));
    TEST_ASSERT_TRUE(e.zoneBusy(t, 2)); // closed member, still part of the cycle
    TEST_ASSERT_TRUE(e.zoneBusy(t, 9));
    TEST_ASSERT_FALSE(e.zoneBusy(t, 5));
    TEST_ASSERT_FALSE(e.busy(0));
}

// A deferred group is not busy, but it still holds the wish to open; a new group reusing the id must not inherit it.
static void test_forget_drops_deferred_wish()
{
    ZoneTable z;
    seedZones(z);
    HydraulicGroupTable t;
    HydraulicGroup g = grp();
    g.maxStartsHour = 1;
    t.upsert(g);
    HydraulicGroupEngine e;
    startPump(e, t, z);
    e.setDesired(1, 1, false, 0);
    tick1(e, t, z, 7000); // pump off
    e.noteSent(NODE, 9, 0, 3);
    e.onAck(NODE, 3);
    tick1(e, t, z, 20000);
    e.noteSent(NODE, 1, 0, 4);
    e.onAck(NODE, 4);
    e.setDesired(1, 2, true, 600);
    tickNone(e, t, z, 21000);
    TEST_ASSERT_EQUAL(State::DEFERRED, e.stateOf(1));
    TEST_ASSERT_FALSE(e.busy(1));

    t.removeById(1);
    e.forget(1);
    t.upsert(g);
    TEST_ASSERT_EQUAL(State::IDLE, e.stateOf(1));
    tickNone(e, t, z, 22000);
    tickNone(e, t, z, 21000 + HydraulicGroupEngine::START_WINDOW_MS);
}

// Zones that left the group kept their runtime slot: their wish still fired, and after 8 of them no zone could enter.
static void test_keepMembers_drops_zones_that_left()
{
    ZoneTable z;
    seedZones(z);
    HydraulicGroupTable t;
    HydraulicGroupEngine e;
    HydraulicGroup g = grp();
    for (uint8_t id = 20; id < 28; id++)
        e.setDesired(1, id, true, 60); // former members, all 8 slots taken
    t.upsert(g);
    e.keepMembers(g);
    tickNone(e, t, z, 1000);
    e.setDesired(1, 2, true, 60);
    TEST_ASSERT_EQUAL_UINT8(2, tick1(e, t, z, 2000).zoneId);
}

// A restored backup can name a pump that does not exist. The group must not open valves and then wait for it forever.
static void test_missing_pump_zone_never_opens_a_valve()
{
    ZoneTable z;
    seedZones(z);
    z.removeById(9);
    HydraulicGroupTable t;
    t.upsert(grp());
    HydraulicGroupEngine e;
    e.setDesired(1, 1, true, 600);
    tickNone(e, t, z, 1000);
    tickNone(e, t, z, 2000);
    TEST_ASSERT_EQUAL(State::IDLE, e.stateOf(1));
    HydraulicGroupEngine::GroupAlert ga;
    TEST_ASSERT_TRUE(e.takeAlert(ga));
    TEST_ASSERT_EQUAL_UINT8(HydraulicGroupEngine::GA_OPEN_FAIL_PUMPOFF, ga.code);
    TEST_ASSERT_FALSE(e.takeAlert(ga)); // once, not every tick
}

static void test_missing_member_zone_does_not_block_the_others()
{
    ZoneTable z;
    seedZones(z);
    z.removeById(1);
    HydraulicGroupTable t;
    t.upsert(grp());
    HydraulicGroupEngine e;
    e.setDesired(1, 1, true, 600);
    e.setDesired(1, 2, true, 600);
    tickNone(e, t, z, 1000);
    TEST_ASSERT_EQUAL_UINT8(2, tick1(e, t, z, 2000).zoneId);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_happy_path_min1);
    RUN_TEST(test_fechar_antes_de_abrir);
    RUN_TEST(test_min_open_2);
    RUN_TEST(test_renova_bomba_na_transicao);
    RUN_TEST(test_open_next_falha_renova_corrente);
    RUN_TEST(test_open_next_falha_sem_renovar_desliga_bomba);
    RUN_TEST(test_close_prev_falha_alerta);
    RUN_TEST(test_bridging_sem_nova_partida);
    RUN_TEST(test_max_partidas_defer);
    RUN_TEST(test_max_partidas_libera_apos_30_dias_ocioso);
    RUN_TEST(test_grupo_sem_bomba);
    RUN_TEST(test_reboot_reconcilia_desliga_bomba);
    RUN_TEST(test_nack_bomba_nao_liga);
    RUN_TEST(test_pump_start_falha_fecha_tudo);
    RUN_TEST(test_getters_currentZone_openCount);
    RUN_TEST(test_stop_before_pump_start_never_starts_it);
    RUN_TEST(test_stop_closes_every_open_valve);
    RUN_TEST(test_failed_open_after_stop_does_not_reopen);
    RUN_TEST(test_alert_arg_skips_pump_on_and_off);
    RUN_TEST(test_alert_arg_layout);
    RUN_TEST(test_busy_covers_pump_and_members_during_cycle);
    RUN_TEST(test_forget_drops_deferred_wish);
    RUN_TEST(test_keepMembers_drops_zones_that_left);
    RUN_TEST(test_missing_pump_zone_never_opens_a_valve);
    RUN_TEST(test_missing_member_zone_does_not_block_the_others);
    exit(UNITY_END());
}
void loop() {}
