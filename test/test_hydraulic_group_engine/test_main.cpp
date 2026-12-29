#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/HydraulicGroupEngine.h"
#include "modules/irrigation/ProgramScheduler.h"
#include <initializer_list>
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

// The outputs carry spare time to close in order without the gateway; people see what they asked for.
static void test_time_left_is_what_was_asked()
{
    ZoneTable z; seedZones(z);
    HydraulicGroupTable t; t.upsert(grp());
    HydraulicGroupEngine e; e.reset();
    TEST_ASSERT_EQUAL_UINT32(0, e.wishLeftS(1, 1, 1000));
    e.setDesired(1, 1, true, 300);
    TEST_ASSERT_EQUAL_UINT32(300, e.wishLeftS(1, 1, 1000)); // not sent yet
    TEST_ASSERT_EQUAL_UINT32(0, e.wishLeftS(1, 0, 1000));
    tick1(e, t, z, 1000);
    e.noteSent(NODE, 1, 1, 501);
    e.onAck(NODE, 501);
    TEST_ASSERT_UINT32_WITHIN(1, 200, e.wishLeftS(1, 1, 101000));
    TEST_ASSERT_UINT32_WITHIN(1, 200, e.wishLeftS(1, 0, 101000)); // the pump
    TEST_ASSERT_EQUAL_UINT32(0, e.wishLeftS(1, 2, 101000));
    TEST_ASSERT_EQUAL_UINT32(0, e.wishLeftS(1, 1, 302000)); // finishing
    e.setDesired(1, 1, false, 0);
    TEST_ASSERT_EQUAL_UINT32(0, e.wishLeftS(1, 1, 101000));
    TEST_ASSERT_EQUAL_UINT32(0, e.wishLeftS(9, 1, 101000));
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
    TEST_ASSERT_EQUAL_UINT16(768, em.durationS); // 600 + folga: o timer da estação vence depois da parada da bomba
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
    g.bombaZoneId = 0; // com bomba a opção é ignorada
    HydraulicGroupTable t; t.upsert(g);
    HydraulicGroupEngine e; e.reset();

    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000); e.noteSent(NODE, 1, 1, 1); e.onAck(NODE, 1); // abre V1
    tickNone(e, t, z, 6000);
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
    tick1(e, t, z, 1000);
    e.noteSent(NODE, 1, 1, 1);
    e.onAck(NODE, 1); // timer da estação: 30 + 168 s -> 199000ms
    tick1(e, t, z, 6000); e.noteSent(NODE, 9, 1, 2); e.onAck(NODE, 2);
    e.setDesired(1, 1, false, 0);
    e.setDesired(1, 2, true, 600);
    tick1(e, t, z, 25000); e.noteSent(NODE, 2, 1, 3);
    e.onCmdFailed(NODE, 2, 1);
    GroupEmit poff = tick1(e, t, z, 141000); // faltam 58 s p/ V1 fechar: o tempo de uma parada ordenada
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
    // sem resposta, a bomba pode ter ligado: o desligar tem de ser confirmado antes de fechar V1.
    TEST_ASSERT_EQUAL(State::PUMP_OFF_WAIT, st);
    TEST_ASSERT_EQUAL_UINT32(1, n);
    TEST_ASSERT_EQUAL_UINT8(9, out[0].zoneId);
    TEST_ASSERT_EQUAL_UINT8(0, out[0].action);
    e.noteSent(NODE, 9, 0, 3);
    e.onAck(NODE, 3);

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

// Stations, radio and heartbeats around the engine, one step per second, zone ids as indexes. Every step checks the
// property the whole suite exists for: a running pump always has minOpen valves physically open.
struct Rig {
    struct Output {
        bool on = false;
        uint32_t offAtMs = 0;
    } out[10];
    struct Command { // what CommandTracker does: 3 sends, 8 s apart
        bool active = false;
        GroupEmit em;
        uint32_t seq = 0, sentMs = 0;
        uint8_t left = 0;
        bool acked = false;
    } cmd[10];
    ZoneTable z;
    HydraulicGroupTable t;
    HydraulicGroup g;
    HydraulicGroupEngine e;
    uint32_t now;
    uint32_t seq = 0;
    uint32_t steps = 0;
    uint16_t stationMaxS = 0;
    bool deaf[10] = {false};  // command never reaches the output
    bool noAck[10] = {false}; // it does, but the answer is lost
    bool offline = false;     // gateway gone: stations left to their own timers
    uint32_t pumpStarts = 0, commands = 0, maxValves = 0;
    uint32_t openS[10] = {0}; // seconds each output was on
    uint32_t alerts[16] = {0};

    explicit Rig(const HydraulicGroup &cfg, uint32_t startMs = 1000) : g(cfg), now(startMs)
    {
        seedZones(z);
        for (uint8_t id = 3; id <= 4; id++) {
            Zone v;
            v.id = id;
            v.node = NODE;
            v.index = id - 1;
            v.maxMin = 120;
            z.upsert(v);
        }
        TEST_ASSERT_TRUE(t.upsert(cfg));
    }
    uint32_t valvesOpen() const
    {
        uint32_t n = 0;
        for (uint8_t id = 1; id <= 4; id++)
            n += out[id].on;
        return n;
    }
    void deliver(Command &c)
    {
        const uint8_t id = c.em.zoneId;
        if (deaf[id])
            return;
        uint32_t dur = c.em.durationS;
        if (id != 9 && stationMaxS && dur > stationMaxS)
            dur = stationMaxS;
        if (c.em.action && id == 9 && !out[id].on)
            pumpStarts++;
        TEST_ASSERT_FALSE_MESSAGE(c.em.action && dur == 0, "output opened without a timer");
        out[id].on = c.em.action != 0;
        out[id].offAtMs = now + dur * 1000;
        c.acked = !noAck[id];
    }
    void check()
    {
        if (out[9].on)
            TEST_ASSERT_TRUE_MESSAGE(valvesOpen() >= g.minOpen, "pump running against closed valves");
        if (valvesOpen() > maxValves)
            maxValves = valvesOpen();
    }
    void step()
    {
        now += 1000;
        steps++;
        for (uint8_t id = 1; id < 10; id++) {
            openS[id] += out[id].on;
            if (out[id].on && (int32_t)(now - out[id].offAtMs) >= 0)
                out[id].on = false;
        }
        check();
        if (offline)
            return;
        for (auto &c : cmd) {
            if (!c.active)
                continue;
            if (c.acked) {
                c.active = false;
                e.onAck(NODE, c.seq);
            } else if (now - c.sentMs >= 8000 && c.left-- > 1) {
                c.sentMs = now;
                c.seq = ++seq;
                e.noteSent(NODE, c.em.zoneId, c.em.action, c.seq);
                deliver(c);
            } else if (now - c.sentMs >= 8000) {
                c.active = false;
                e.onCmdFailed(NODE, c.em.zoneId, c.em.action);
            }
        }
        if (steps % 60 == 0)
            for (uint8_t id = 1; id <= 4; id++)
                if (!cmd[id].active)
                    e.observeActual(1, id, out[id].on);
        if (steps % 60 == 0 && !cmd[9].active)
            e.observePump(1, out[9].on);
        GroupEmit em[4];
        const size_t n = e.tick(t, z, now, em, 4);
        for (size_t i = 0; i < n; i++) {
            Command &c = cmd[em[i].zoneId];
            c = Command{};
            c.active = true;
            c.em = em[i];
            c.seq = ++seq;
            c.sentMs = now;
            c.left = 3;
            commands++;
            if (stationMaxS && em[i].action == 1 && em[i].zoneId != 9)
                e.limitOpen(NODE, em[i].zoneId, stationMaxS);
            e.noteSent(NODE, em[i].zoneId, em[i].action, c.seq);
            deliver(c);
        }
        HydraulicGroupEngine::GroupAlert ga;
        while (e.takeAlert(ga))
            alerts[ga.code]++;
        check();
    }
    void run(uint32_t seconds)
    {
        while (seconds--)
            step();
    }
    void assertAllOff()
    {
        TEST_ASSERT_FALSE(out[9].on);
        TEST_ASSERT_EQUAL_UINT32(0, valvesOpen());
        TEST_ASSERT_EQUAL(State::IDLE, e.stateOf(1));
    }
};

static HydraulicGroup grp4(uint8_t minOpen, uint8_t maxOpen)
{
    HydraulicGroup g = grp();
    g.zoneIds[2] = 3;
    g.zoneIds[3] = 4;
    g.zoneCount = 4;
    g.minOpen = minOpen;
    g.maxOpen = maxOpen;
    return g;
}

// Opens from the panel, portal, level rules and remote buttons send no close. The wish used to outlive its duration: the
// valve closed on its own timer under the running pump, the heartbeat stopped the group, and it started again, forever.
static void test_timed_open_ends_once_pump_first()
{
    HydraulicGroup g = grp();
    g.minRunMin = 5;
    Rig r(g);
    r.e.setDesired(1, 1, true, 600);
    r.run(4 * 3600);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_UINT32_WITHIN(15, 600, r.openS[9]);
    TEST_ASSERT_UINT32_WITHIN(25, 610, r.openS[1]); // closed by command, not by the longer station timer
    TEST_ASSERT_EQUAL_UINT32(0, r.alerts[HydraulicGroupEngine::GA_REBOOT_RECONCILE]);
}

// Deadlines on the far side of the 32-bit wrap must neither expire at once nor never.
static void test_timed_open_across_millis_wrap()
{
    for (uint32_t before = 0; before <= 900; before += 60) {
        Rig r(grp(), 0u - before * 1000);
        r.e.setDesired(1, 1, true, 600);
        r.run(1200);
        r.assertAllOff();
        TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
        TEST_ASSERT_UINT32_WITHIN(15, 600, r.openS[9]);
    }
}

// The minimum run time holds the pump on after the last wish, but the valve still closes by itself.
static void test_min_run_does_not_outlive_the_valve()
{
    HydraulicGroup g = grp();
    g.minRunMin = 30;
    Rig r(g);
    r.e.setDesired(1, 1, true, 60);
    r.run(3600);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_GREATER_THAN_UINT32(100, r.openS[9]);
}

// If the gateway disappears nobody stops the pump: its own timer has to run out before the valve's.
static void test_pump_timer_ends_before_valve_timer()
{
    const uint16_t durations[] = {10, 60, 600, 7200};
    for (uint16_t d : durations) {
        Rig r(grp());
        r.e.setDesired(1, 1, true, d);
        while (r.steps < 60 && !r.e.pumpOn(1))
            r.step();
        TEST_ASSERT_TRUE(r.out[9].on);
        r.offline = true;
        r.run(7400);
        TEST_ASSERT_FALSE(r.out[9].on);
        TEST_ASSERT_EQUAL_UINT32(0, r.valvesOpen());
    }
}

// A station may cap openings below what was asked for. The gateway has to stop the pump by the capped time.
static void test_station_limit_stops_pump_in_time()
{
    Rig r(grp());
    r.stationMaxS = 300;
    r.e.setDesired(1, 1, true, 3600);
    r.run(7200);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_LESS_THAN_UINT32(300, r.openS[9]);
}

// Opening again used to change nothing at the station, whose first timer then closed the valve under the pump.
static void test_reopen_extends_the_run()
{
    Rig r(grp());
    r.e.setDesired(1, 1, true, 300);
    r.run(250);
    r.e.setDesired(1, 1, true, 900);
    r.run(2400);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_UINT32_WITHIN(20, 1150, r.openS[9]);
}

// Level rules ask for the 2 h ceiling every minute for as long as the tank is low. The pump must not cycle, and the
// renewals must not become a valve and a pump command per minute on the air.
static void test_level_rule_renewals_keep_one_run()
{
    Rig r(grp());
    for (uint32_t min = 0; min < 5 * 60; min++) {
        r.e.setDesired(1, 1, true, 7200);
        r.run(60);
    }
    TEST_ASSERT_TRUE(r.out[9].on);
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_LESS_THAN_UINT32(12, r.commands);
    r.e.setDesired(1, 1, false, 0);
    r.run(120);
    r.assertAllOff();
}

// At the 2 h ceiling there is no room for the valve to outlast the pump; one renewal makes it.
static void test_full_two_hours()
{
    Rig r(grp());
    r.e.setDesired(1, 1, true, 7200);
    r.run(3 * 3600);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_UINT32_WITHIN(15, 7200, r.openS[9]);
}

// Stations refuse a valve open without a timer, and a pump with 0 s would run to the ceiling.
static void test_zero_duration_opens_nothing()
{
    Rig r(grp());
    r.e.setDesired(1, 1, true, 0);
    r.run(60);
    TEST_ASSERT_EQUAL_UINT32(0, r.commands);
    r.e.setDesired(1, 1, true, 300);
    r.run(60);
    r.e.setDesired(1, 1, true, 0); // leaves the running wish alone
    r.run(600);
    TEST_ASSERT_UINT32_WITHIN(15, 300, r.openS[9]);
    r.assertAllOff();
}

// The real scheduler against the engine: the close and the next open come in the same second, so a wish that expired
// any earlier would stop the pump between steps.
static void test_program_steps_share_one_pump_start()
{
    HydraulicGroup g = grp4(1, 1);
    g.minRunMin = 0;
    Rig r(g);
    ProgramScheduler s;
    Program p;
    p.id = 1;
    p.daysMask = 0x7F;
    p.startMinute = 1;
    p.stepCount = 4;
    const uint8_t order[] = {1, 2, 2, 4}; // the same zone twice in a row too
    for (uint8_t i = 0; i < 4; i++) {
        p.steps[i].zoneId = order[i];
        p.steps[i].durationMin = 10;
    }
    TEST_ASSERT_TRUE(s.upsert(p));
    const uint32_t day = 20000u * 86400u;
    for (uint32_t sec = 0; sec < 4000; sec++) {
        for (;;) {
            const SchedAction a = s.tick(day + 60 + sec);
            if (a.type == SchedAction::Type::NONE)
                break;
            r.e.setDesired(1, a.zoneId, a.type == SchedAction::Type::OPEN, a.durationS);
        }
        r.step();
    }
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_UINT32_WITHIN(20, 2400, r.openS[9]);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(2, r.maxValves);
}

// Waiting for a pump start allowance must not use up the time asked for.
static void test_deferred_open_keeps_its_duration()
{
    HydraulicGroup g = grp();
    g.maxStartsHour = 1;
    Rig r(g);
    r.e.setDesired(1, 1, true, 60);
    r.run(300);
    r.e.setDesired(1, 2, true, 600);
    r.run(1200);
    TEST_ASSERT_EQUAL(State::DEFERRED, r.e.stateOf(1));
    TEST_ASSERT_EQUAL_UINT32(0, r.openS[2]);
    r.run(3600);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(2, r.pumpStarts);
    TEST_ASSERT_UINT32_WITHIN(25, 610, r.openS[2]);
}

// A station that restarts closes its valves. The group recovers, with the time left and not the whole duration again.
static void test_valve_lost_mid_run_resumes_with_the_rest()
{
    Rig r(grp());
    r.e.setDesired(1, 1, true, 600);
    r.run(298); // between two of the rig's own heartbeats
    r.e.observeActual(1, 1, false);
    r.run(1500);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(2, r.pumpStarts);
    TEST_ASSERT_UINT32_WITHIN(40, 600, r.openS[9]);
}

// One lost open at the start of a cycle used to leave the valve open and the pump off for the whole run.
static void test_first_open_failing_once_still_starts_the_pump()
{
    Rig r(grp());
    r.deaf[1] = true;
    r.e.setDesired(1, 1, true, 600);
    r.run(30); // 3 sends, no answer
    TEST_ASSERT_EQUAL_UINT32(0, r.pumpStarts);
    r.deaf[1] = false;
    r.run(1200);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_UINT32_WITHIN(15, 600, r.openS[9]); // counted from the open that worked
}

// A dead station must end in an alert, not in commands on the air for ever.
static void test_failing_open_gives_up_with_an_alert()
{
    Rig r(grp());
    r.deaf[1] = true;
    r.e.setDesired(1, 1, true, 600);
    r.run(3600);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(HydraulicGroupEngine::MAX_OPEN_FAILS, r.commands);
    TEST_ASSERT_EQUAL_UINT32(1, r.alerts[HydraulicGroupEngine::GA_OPEN_FAIL_PUMPOFF]);
    TEST_ASSERT_EQUAL_UINT32(0, r.pumpStarts);
}

// The next step's station is dead: the previous valve is held open while there are tries left, then the pump stops first.
static void test_failing_next_zone_stops_in_order()
{
    Rig r(grp());
    r.e.setDesired(1, 1, true, 600);
    r.run(600);
    r.deaf[2] = true;
    r.e.setDesired(1, 1, false, 0);
    r.e.setDesired(1, 2, true, 600);
    r.run(1200);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_EQUAL_UINT32(1, r.alerts[HydraulicGroupEngine::GA_OPEN_FAIL_PUMPOFF]);
}

// Asked for again while draining, the valve is still open: the group went idle and never started the pump.
static void test_request_during_drain_starts_the_pump_again()
{
    Rig r(grp());
    r.e.setDesired(1, 1, true, 600);
    r.run(60);
    r.e.setDesired(1, 1, false, 0);
    while (r.e.stateOf(1) != State::DRAIN && r.steps < 100)
        r.step();
    TEST_ASSERT_EQUAL(State::DRAIN, r.e.stateOf(1));
    r.e.setDesired(1, 1, true, 600);
    r.run(60);
    TEST_ASSERT_TRUE(r.out[9].on);
    TEST_ASSERT_EQUAL_UINT32(2, r.pumpStarts);
    r.run(1200);
    r.assertAllOff();
}

// Same request with the pump out of starts: it waits, and the valve does not stay open without a pump.
static void test_request_during_drain_respects_max_starts()
{
    HydraulicGroup g = grp();
    g.maxStartsHour = 1;
    Rig r(g);
    r.e.setDesired(1, 1, true, 600);
    r.run(60);
    r.e.setDesired(1, 1, false, 0);
    while (r.e.stateOf(1) != State::DRAIN && r.steps < 100)
        r.step();
    r.e.setDesired(1, 1, true, 600);
    r.run(30);
    TEST_ASSERT_EQUAL(State::DEFERRED, r.e.stateOf(1));
    TEST_ASSERT_EQUAL_UINT32(0, r.valvesOpen());
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    r.run(5000);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(2, r.pumpStarts);
}

// A pump renewal without answer was read as "the pump never started": the valves closed with it running.
static void test_failed_pump_renewal_stops_the_pump_before_the_valves()
{
    Rig r(grp());
    r.e.setDesired(1, 1, true, 600);
    r.run(100);
    r.noAck[9] = true;
    r.e.setDesired(1, 1, false, 0);
    r.e.setDesired(1, 2, true, 600);
    r.run(60);
    r.noAck[9] = false;
    r.run(1200);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.alerts[HydraulicGroupEngine::GA_OPEN_FAIL_PUMPOFF]);
}

// The start reached the pump but every answer was lost: it is told to stop before the valve closes.
static void test_unanswered_pump_start_is_switched_off()
{
    Rig r(grp());
    r.noAck[9] = true;
    r.e.setDesired(1, 1, true, 600);
    r.run(100);
    TEST_ASSERT_FALSE(r.out[9].on);
    r.run(1200); // never confirmed off: the group is free again once the pump's own timer is over
    r.assertAllOff();
}

// Fewer zones than the minimum: the pump must not start, no valve may open, and the wait costs no time.
static void test_waits_for_min_open_zones()
{
    Rig r(grp4(2, 2));
    r.e.setDesired(1, 1, true, 600);
    r.run(900);
    TEST_ASSERT_EQUAL(State::DEFERRED, r.e.stateOf(1));
    TEST_ASSERT_EQUAL_UINT32(0, r.commands);
    TEST_ASSERT_EQUAL_UINT32(1, r.alerts[HydraulicGroupEngine::GA_DEFER_MINOPEN]);
    r.e.setDesired(1, 2, true, 600);
    r.run(1200);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    TEST_ASSERT_UINT32_WITHIN(25, 600, r.openS[9]);
}

// The interlock of the pump's own zone was only checked for the member zones.
static void test_blocked_pump_never_starts()
{
    Rig r(grp());
    r.e.setPumpBlocked(1, true);
    r.e.setDesired(1, 1, true, 600);
    r.run(120);
    TEST_ASSERT_EQUAL_UINT32(0, r.commands);
    TEST_ASSERT_EQUAL_UINT32(1, r.alerts[HydraulicGroupEngine::GA_OPEN_FAIL_PUMPOFF]);
    r.e.setPumpBlocked(1, false);
    r.run(120);
    TEST_ASSERT_EQUAL_UINT32(0, r.commands); // clearing the interlock does not bring an old order back
    r.e.setDesired(1, 1, true, 600);
    r.run(60);
    TEST_ASSERT_TRUE(r.out[9].on);
}

// The gateway fails a waiting button only for zones still asked to open: a close must not be reported as refused.
static void test_wants_follows_open_requests_only()
{
    HydraulicGroupEngine e;
    e.reset();
    TEST_ASSERT_FALSE(e.wants(1, 1));
    TEST_ASSERT_FALSE(e.wants(1, 0));
    TEST_ASSERT_FALSE(e.wants(0, 1));
    e.setDesired(1, 1, true, 600);
    TEST_ASSERT_TRUE(e.wants(1, 1));
    TEST_ASSERT_FALSE(e.wants(1, 2));
    e.setDesired(1, 1, false, 0);
    TEST_ASSERT_FALSE(e.wants(1, 1));

    Rig r(grp());
    r.e.setDesired(1, 1, true, 600);
    r.e.setPumpBlocked(1, true);
    r.run(1);
    TEST_ASSERT_FALSE(r.e.wants(1, 1)); // given up by the engine
}

// Blocked at any point of the cycle: the pump goes off at once, minimum run or not, then the valves close.
static void test_block_mid_cycle_stops_and_drains()
{
    for (uint32_t at = 1; at <= 140; at++) {
        HydraulicGroup g = grp();
        g.minRunMin = 60;
        Rig r(g);
        r.e.setDesired(1, 1, true, 100);
        for (uint32_t s = 1; s <= at; s++) {
            if (s == 100) { // a transition too
                r.e.setDesired(1, 1, false, 0);
                r.e.setDesired(1, 2, true, 600);
            }
            r.step();
        }
        r.e.setPumpBlocked(1, true);
        r.run(5);
        TEST_ASSERT_FALSE(r.out[9].on);
        const uint32_t starts = r.pumpStarts;
        r.run(60);
        r.assertAllOff();
        TEST_ASSERT_EQUAL_UINT32(starts, r.pumpStarts);
    }
}

// "Open group" with the panel default of one open zone used to open them all.
static void test_max_open_one_runs_zones_in_turn()
{
    Rig r(grp4(1, 1));
    for (uint8_t id = 1; id <= 4; id++)
        r.e.setDesired(1, id, true, 300);
    r.run(300);
    TEST_ASSERT_EQUAL_UINT32(1, r.maxValves);
    r.run(1500);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(2, r.maxValves); // the overlap of a change
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    for (uint8_t id = 1; id <= 4; id++)
        TEST_ASSERT_UINT32_WITHIN(40, 320, r.openS[id]);
}

// Close-before-open has no overlap at all.
static void test_max_open_close_first_never_exceeds()
{
    HydraulicGroup g = grp4(1, 1);
    g.transicao = 1;
    g.bombaZoneId = 0;
    Rig r(g);
    for (uint8_t id = 1; id <= 4; id++)
        r.e.setDesired(1, id, true, 300);
    r.run(2000);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.maxValves);
    for (uint8_t id = 1; id <= 4; id++)
        TEST_ASSERT_UINT32_WITHIN(40, 310, r.openS[id]);
}

// Minimum equal to maximum, more zones than fit, and one left over: no deadlock, and never the pump on one valve.
static void test_min_equals_max_open_does_not_deadlock()
{
    for (uint8_t wanted = 2; wanted <= 4; wanted++) {
        Rig r(grp4(2, 2));
        for (uint8_t id = 1; id <= wanted; id++)
            r.e.setDesired(1, id, true, 300);
        r.run(4000);
        r.assertAllOff();
        TEST_ASSERT_LESS_OR_EQUAL_UINT32(3, r.maxValves);
        for (uint8_t id = 1; id <= wanted; id++)
            TEST_ASSERT_GREATER_THAN_UINT32(90, r.openS[id]);
    }
}

// A zone asked for again while its replacement is opening leaves two wanted valves open: one has to go back to the queue.
static void test_max_open_after_reopen_during_overlap()
{
    Rig r(grp());
    r.e.setDesired(1, 1, true, 600);
    r.run(60);
    r.e.setDesired(1, 1, false, 0);
    r.e.setDesired(1, 2, true, 600);
    r.run(5);
    TEST_ASSERT_EQUAL_UINT32(2, r.valvesOpen());
    r.e.setDesired(1, 1, true, 600);
    r.run(60);
    TEST_ASSERT_EQUAL_UINT32(1, r.valvesOpen());
    TEST_ASSERT_TRUE(r.out[2].on);
    r.run(3000);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
}

// Closing one of several zones left it open until the end of the cycle.
static void test_closing_one_zone_closes_its_valve()
{
    Rig r(grp4(1, 0));
    r.e.setDesired(1, 1, true, 600);
    r.e.setDesired(1, 2, true, 600);
    r.run(100);
    TEST_ASSERT_EQUAL_UINT32(2, r.valvesOpen());
    r.e.setDesired(1, 1, false, 0);
    r.run(20);
    TEST_ASSERT_FALSE(r.out[1].on);
    TEST_ASSERT_TRUE(r.out[2].on);
    TEST_ASSERT_TRUE(r.out[9].on);
}

// A stored close-before-open group with a pump used to run it against closed valves at every change (Rig::check()).
static void test_close_first_is_ignored_with_a_pump()
{
    HydraulicGroup g = grp4(1, 1);
    g.transicao = 1;
    Rig r(g);
    for (uint8_t id = 1; id <= 4; id++)
        r.e.setDesired(1, id, true, 300);
    r.run(2000);
    r.assertAllOff();
    TEST_ASSERT_EQUAL_UINT32(1, r.pumpStarts);
    for (uint8_t id = 1; id <= 4; id++)
        TEST_ASSERT_GREATER_THAN_UINT32(290, r.openS[id]);
}

static void test_stop_now_does_not_wait_for_the_minimum_run()
{
    HydraulicGroup g = grp4(1, 1);
    g.minRunMin = 30;
    Rig normal(g), now(g);
    for (Rig *r : {&normal, &now}) {
        r->e.setDesired(1, 1, true, 3600);
        r->run(120);
        TEST_ASSERT_TRUE(r->out[9].on);
    }
    normal.e.setDesired(1, 1, false, 0);
    now.e.stopNow(1);
    normal.run(60);
    now.run(60);
    TEST_ASSERT_TRUE(normal.out[9].on); // the ordinary close keeps protecting the pump from short runs
    now.assertAllOff();

    now.e.setDesired(1, 1, true, 60); // and so does the next cycle
    now.run(100);
    TEST_ASSERT_TRUE(now.out[9].on);
}

static void test_skip_bridge_spares_the_other_zones()
{
    HydraulicGroup g = grp4(1, 2);
    g.minRunMin = 30;
    Rig r(g);
    r.e.setDesired(1, 1, true, 600);
    r.e.setDesired(1, 2, true, 600);
    r.run(60);
    r.e.setDesired(1, 1, false, 0);
    r.e.skipBridge(1);
    r.run(60);
    TEST_ASSERT_FALSE(r.out[1].on);
    TEST_ASSERT_TRUE(r.out[2].on);
    TEST_ASSERT_TRUE(r.out[9].on);
    r.e.setDesired(1, 2, false, 0);
    r.e.skipBridge(1);
    r.run(60);
    r.assertAllOff();
}

// The pump station restarts at each point of the cycle: the engine must notice, start it again and still finish.
static void test_pump_station_restart_is_noticed()
{
    for (uint32_t at = 20; at <= 700; at += 7) {
        Rig r(grp4(1, 1));
        r.e.setDesired(1, 1, true, 300);
        r.e.setDesired(1, 2, true, 300);
        r.run(at);
        const bool wasOn = r.out[9].on;
        const uint32_t starts = r.pumpStarts;
        r.out[9].on = false;
        r.run(61);
        if (wasOn && at < 500) {
            r.run(60);
            TEST_ASSERT_GREATER_THAN_UINT32(starts, r.pumpStarts);
        }
        r.run(2000);
        r.assertAllOff();
        TEST_ASSERT_FALSE(r.e.pumpOn(1));
    }
}

static void test_observed_pump_waits_for_the_command_in_flight()
{
    ZoneTable z;
    seedZones(z);
    HydraulicGroupTable t;
    t.upsert(grp());
    HydraulicGroupEngine e;
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000);
    e.noteSent(NODE, 1, 1, 1);
    e.onAck(NODE, 1);
    tick1(e, t, z, 6000);
    e.noteSent(NODE, 9, 1, 2);
    e.observePump(1, false); // heartbeat sent before the start arrived
    e.onAck(NODE, 2);
    TEST_ASSERT_TRUE(e.pumpOn(1));
    e.observePump(1, true);
    TEST_ASSERT_TRUE(e.pumpOn(1));
    e.observePump(1, false);
    TEST_ASSERT_FALSE(e.pumpOn(1));
}

// The start history holds 8 entries, so a limit above that was never reached.
static void test_start_limit_above_the_history_still_limits()
{
    HydraulicGroup g = grp4(1, 1);
    g.maxStartsHour = 20;
    Rig r(g);
    for (int i = 0; i < 25; i++) {
        r.e.setDesired(1, 1, true, 20);
        r.run(100);
    }
    TEST_ASSERT_EQUAL_UINT32(HydraulicGroupEngine::MAX_STARTS_HOUR, r.pumpStarts);
}

// OFF confirmed only on a resend: the drain time still runs after the pump really stopped.
static void test_drain_counts_from_the_confirmed_stop()
{
    ZoneTable z;
    seedZones(z);
    HydraulicGroupTable t;
    t.upsert(grp());
    HydraulicGroupEngine e;
    e.setDesired(1, 1, true, 600);
    tick1(e, t, z, 1000);
    e.noteSent(NODE, 1, 1, 1);
    e.onAck(NODE, 1);
    tick1(e, t, z, 6000);
    e.noteSent(NODE, 9, 1, 2);
    e.onAck(NODE, 2);
    e.setDesired(1, 1, false, 0);
    TEST_ASSERT_EQUAL_UINT8(9, tick1(e, t, z, 100000).zoneId);
    e.noteSent(NODE, 9, 0, 3);
    tickNone(e, t, z, 116000);
    e.noteSent(NODE, 9, 0, 4); // resend
    e.onAck(NODE, 4);
    tickNone(e, t, z, 117000);
    tickNone(e, t, z, 124000);
    TEST_ASSERT_EQUAL_UINT8(1, tick1(e, t, z, 125000).zoneId);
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
    RUN_TEST(test_timed_open_ends_once_pump_first);
    RUN_TEST(test_timed_open_across_millis_wrap);
    RUN_TEST(test_min_run_does_not_outlive_the_valve);
    RUN_TEST(test_pump_timer_ends_before_valve_timer);
    RUN_TEST(test_station_limit_stops_pump_in_time);
    RUN_TEST(test_reopen_extends_the_run);
    RUN_TEST(test_level_rule_renewals_keep_one_run);
    RUN_TEST(test_full_two_hours);
    RUN_TEST(test_zero_duration_opens_nothing);
    RUN_TEST(test_time_left_is_what_was_asked);
    RUN_TEST(test_program_steps_share_one_pump_start);
    RUN_TEST(test_deferred_open_keeps_its_duration);
    RUN_TEST(test_valve_lost_mid_run_resumes_with_the_rest);
    RUN_TEST(test_first_open_failing_once_still_starts_the_pump);
    RUN_TEST(test_failing_open_gives_up_with_an_alert);
    RUN_TEST(test_failing_next_zone_stops_in_order);
    RUN_TEST(test_request_during_drain_starts_the_pump_again);
    RUN_TEST(test_request_during_drain_respects_max_starts);
    RUN_TEST(test_failed_pump_renewal_stops_the_pump_before_the_valves);
    RUN_TEST(test_unanswered_pump_start_is_switched_off);
    RUN_TEST(test_waits_for_min_open_zones);
    RUN_TEST(test_blocked_pump_never_starts);
    RUN_TEST(test_wants_follows_open_requests_only);
    RUN_TEST(test_block_mid_cycle_stops_and_drains);
    RUN_TEST(test_max_open_one_runs_zones_in_turn);
    RUN_TEST(test_max_open_close_first_never_exceeds);
    RUN_TEST(test_min_equals_max_open_does_not_deadlock);
    RUN_TEST(test_max_open_after_reopen_during_overlap);
    RUN_TEST(test_closing_one_zone_closes_its_valve);
    RUN_TEST(test_close_first_is_ignored_with_a_pump);
    RUN_TEST(test_stop_now_does_not_wait_for_the_minimum_run);
    RUN_TEST(test_skip_bridge_spares_the_other_zones);
    RUN_TEST(test_pump_station_restart_is_noticed);
    RUN_TEST(test_observed_pump_waits_for_the_command_in_flight);
    RUN_TEST(test_start_limit_above_the_history_still_limits);
    RUN_TEST(test_drain_counts_from_the_confirmed_stop);
    exit(UNITY_END());
}
void loop() {}
