#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/StationMonitor.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_batteryLevelsWithHysteresis()
{
    StationMonitor m;
    Alert out[3];
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x11, 1250, 0, 1000, out)); // normal
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 1210, 0, 2000, out)); // < 12,2
    TEST_ASSERT_EQUAL(AlertType::BATT_AVISO, out[0].type);
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x11, 1215, 0, 3000, out)); // dentro da histerese: nada
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 1170, 0, 4000, out)); // < 11,8
    TEST_ASSERT_EQUAL(AlertType::BATT_CRITICO, out[0].type);
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 1140, 0, 5000, out)); // < 11,5
    TEST_ASSERT_EQUAL(AlertType::BATT_HIBERNACAO, out[0].type);
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x11, 1190, 0, 6000, out)); // subiu mas < crítico+hist? 1190 >= 1180+20? não (1200) → continua hibern.? sobe p/ crítico? ver regra
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 1250, 0, 7000, out)); // >= 1220+20 → recuperou
    TEST_ASSERT_EQUAL(AlertType::BATT_RECUPEROU, out[0].type);
}

static void test_silenceFiresOnceAndBackOnline()
{
    StationMonitor m;
    Alert out[3], a;
    m.onHeartbeat(0x11, 1250, 0, 1000, out);
    TEST_ASSERT_FALSE(m.checkSilence(0x11, 60000, 50000, a));
    TEST_ASSERT_TRUE(m.checkSilence(0x11, 60000, 62000, a));
    TEST_ASSERT_EQUAL(AlertType::SILENT, a.type);
    TEST_ASSERT_FALSE(m.checkSilence(0x11, 60000, 70000, a)); // 1× só
    int n = m.onHeartbeat(0x11, 1250, 0, 80000, out);         // voltou
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL(AlertType::BACK_ONLINE, out[0].type);
}

static void test_silenceNeverHeardDoesNotFire()
{
    StationMonitor m;
    Alert a;
    TEST_ASSERT_FALSE(m.checkSilence(0x99, 60000, 100000, a));
}

static void test_rebootAnomaly()
{
    StationMonitor m;
    Alert out[3];
    m.onHeartbeat(0x11, 1250, 10, 1000, out);                          // baseline 10
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x11, 1250, 14, 2000, out)); // +4
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 1250, 16, 3000, out)); // +6 > 5
    TEST_ASSERT_EQUAL(AlertType::REBOOT_ANOMALY, out[0].type);
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x11, 1250, 18, 4000, out)); // 1× por janela
}

static void test_alertRing()
{
    AlertCenter c;
    for (uint32_t i = 0; i < 40; i++)
        c.push({AlertType::SILENT, i, 0, i});
    TEST_ASSERT_EQUAL_UINT(AlertCenter::MAX, c.count());
    TEST_ASSERT_EQUAL_UINT32(39, c.at(0).node);                    // mais recente
    TEST_ASSERT_EQUAL_UINT32(8, c.at(AlertCenter::MAX - 1).node);  // mais antigo restante
}

static void test_tripleAlertSameHeartbeat()
{
    StationMonitor m;
    Alert out[3];
    Alert a;
    m.onHeartbeat(0x11, 1250, 10, 1000, out);              // baseline
    TEST_ASSERT_TRUE(m.checkSilence(0x11, 60000, 70000, a)); // SILENT armado
    // volta com bateria em aviso E anomalia de reboot: 3 alertas de uma vez
    int n = m.onHeartbeat(0x11, 1210, 17, 80000, out);
    TEST_ASSERT_EQUAL_INT(3, n);
    bool hasBack = false, hasBatt = false, hasReboot = false;
    for (int i = 0; i < n; i++) {
        if (out[i].type == AlertType::BACK_ONLINE) hasBack = true;
        if (out[i].type == AlertType::BATT_AVISO) hasBatt = true;
        if (out[i].type == AlertType::REBOOT_ANOMALY) hasReboot = true;
    }
    TEST_ASSERT_TRUE(hasBack);
    TEST_ASSERT_TRUE(hasBatt);
    TEST_ASSERT_TRUE(hasReboot);
}

static void test_rebootAnomalyFromZeroBaseline()
{
    StationMonitor m;
    Alert out[3];
    m.onHeartbeat(0x22, 1250, 0, 1000, out);                            // baseline 0 (placa recém-flashada)
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x22, 1250, 4, 2000, out));  // +4
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x22, 1250, 6, 3000, out));  // +6 > 5
    TEST_ASSERT_EQUAL(AlertType::REBOOT_ANOMALY, out[0].type);
}

// Enche a tabela com MAX estações registradas (nós 1..MAX), a de número 1 sendo a menos ouvida.
static void fillRegistered(StationMonitor &m, uint32_t baseMs)
{
    Alert out[3];
    for (uint32_t i = 0; i < StationMonitor::MAX; i++)
        m.onHeartbeat(i + 1, 1250, 0, baseMs + i * 1000, out, true);
}

// StationMonitor::remove(): sem liberar o slot, a 17ª estação distinta da vida do gateway ficava sem
// alerta de silêncio e de bateria até o próximo reboot.
static void test_removeFreesSlot()
{
    StationMonitor m;
    Alert out[3], a;
    fillRegistered(m, 1000);
    m.remove(5);
    TEST_ASSERT_EQUAL_UINT32(0, m.lastHeardMs(5));
    m.onHeartbeat(100, 1250, 0, 60000, out, true);
    TEST_ASSERT_EQUAL_UINT32(60000, m.lastHeardMs(100));
    TEST_ASSERT_EQUAL_UINT32(1000, m.lastHeardMs(1)); // ninguém mais foi desalojado
    TEST_ASSERT_TRUE(m.checkSilence(100, 60000, 130000, a));
}

// Tabela cheia: sai a estação ouvida há mais tempo, com a idade calculada através da volta do millis().
// Comparar os horários absolutos desalojaria justamente uma recém-ouvida.
static void test_fullEvictsLeastRecentlyHeardAcrossWrap()
{
    StationMonitor m;
    Alert out[3];
    fillRegistered(m, UINT32_MAX - 7500); // nós 1..8 antes da volta, os demais depois
    m.onHeartbeat(100, 1250, 0, 20000, out, true);
    TEST_ASSERT_EQUAL_UINT32(20000, m.lastHeardMs(100));
    TEST_ASSERT_EQUAL_UINT32(0, m.lastHeardMs(1));
    TEST_ASSERT_NOT_EQUAL(0, m.lastHeardMs(2));
    TEST_ASSERT_NOT_EQUAL(0, m.lastHeardMs(9));
}

// Heartbeats de nós fora do StationRegistry não podem custar o monitoramento de uma estação registrada.
static void test_unregisteredNeverEvictsRegistered()
{
    StationMonitor m;
    Alert out[3], a;
    fillRegistered(m, 1000);
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(200, 1100, 0, 50000, out, false));
    TEST_ASSERT_EQUAL_UINT32(0, m.lastHeardMs(200));
    TEST_ASSERT_TRUE(m.checkSilence(1, 60000, 70000, a)); // a mais antiga continua vigiada

    // O inverso vale: a registrada toma o lugar do avulso, mesmo ele tendo sido ouvido por último.
    m.remove(3);
    m.onHeartbeat(200, 1250, 0, 80000, out, false);
    m.onHeartbeat(101, 1250, 0, 90000, out, true);
    TEST_ASSERT_EQUAL_UINT32(0, m.lastHeardMs(200));
    TEST_ASSERT_EQUAL_UINT32(90000, m.lastHeardMs(101));
    TEST_ASSERT_EQUAL_UINT32(1000, m.lastHeardMs(1));
}

static void test_pushUnique_skips_identical_pending_alert()
{
    AlertCenter c;
    TEST_ASSERT_TRUE(c.pushUnique({AlertType::GRUPO, 0, 0x010205, 100}));
    TEST_ASSERT_FALSE(c.pushUnique({AlertType::GRUPO, 0, 0x010205, 200}));
    TEST_ASSERT_TRUE(c.pushUnique({AlertType::GRUPO, 0, 0x010305, 200})); // another zone
    TEST_ASSERT_TRUE(c.pushUnique({AlertType::CMD_FAIL, 0, 0x010205, 200}));
    TEST_ASSERT_EQUAL_UINT(3, c.count());
    c.ackAll();
    TEST_ASSERT_TRUE(c.pushUnique({AlertType::GRUPO, 0, 0x010205, 300})); // acknowledged, happened again
    TEST_ASSERT_EQUAL_UINT8(11, (uint8_t)AlertType::GRUPO);               // number known by the panel
    TEST_ASSERT_EQUAL_UINT8(12, (uint8_t)AlertType::GRAVACAO);            // idem
}

// The limits typed in the panel used to be ignored: the alerts followed the constants.
static void test_batteryLimitsOfTheStation()
{
    StationMonitor m;
    Alert out[3];
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x11, 1280, 0, 1000, out, true, 1260, 1230));
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 1250, 0, 2000, out, true, 1260, 1230));
    TEST_ASSERT_EQUAL(AlertType::BATT_AVISO, out[0].type);
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 1225, 0, 3000, out, true, 1260, 1230));
    TEST_ASSERT_EQUAL(AlertType::BATT_CRITICO, out[0].type);
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x11, 1270, 0, 4000, out, true, 1260, 1230)); // hysteresis
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 1280, 0, 5000, out, true, 1260, 1230));
    TEST_ASSERT_EQUAL(AlertType::BATT_RECUPEROU, out[0].type);
    // 0 = not configured: the constants
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x22, 1250, 0, 1000, out, true, 0, 0));
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x22, 1210, 0, 2000, out, true, 0, 0));
    TEST_ASSERT_EQUAL(AlertType::BATT_AVISO, out[0].type);
}

// A 9 V pack with low limits must not be reported as hibernating while it is above them.
static void test_lowLimitsAlsoLowerHibernation()
{
    StationMonitor m;
    Alert out[3];
    TEST_ASSERT_EQUAL_INT(0, m.onHeartbeat(0x11, 1000, 0, 1000, out, true, 950, 900));
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 890, 0, 2000, out, true, 950, 900));
    TEST_ASSERT_EQUAL(AlertType::BATT_CRITICO, out[0].type);
    TEST_ASSERT_EQUAL_INT(1, m.onHeartbeat(0x11, 860, 0, 3000, out, true, 950, 900));
    TEST_ASSERT_EQUAL(AlertType::BATT_HIBERNACAO, out[0].type);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_batteryLevelsWithHysteresis);
    RUN_TEST(test_silenceFiresOnceAndBackOnline);
    RUN_TEST(test_silenceNeverHeardDoesNotFire);
    RUN_TEST(test_rebootAnomaly);
    RUN_TEST(test_alertRing);
    RUN_TEST(test_tripleAlertSameHeartbeat);
    RUN_TEST(test_rebootAnomalyFromZeroBaseline);
    RUN_TEST(test_removeFreesSlot);
    RUN_TEST(test_fullEvictsLeastRecentlyHeardAcrossWrap);
    RUN_TEST(test_unregisteredNeverEvictsRegistered);
    RUN_TEST(test_pushUnique_skips_identical_pending_alert);
    RUN_TEST(test_batteryLimitsOfTheStation);
    RUN_TEST(test_lowLimitsAlsoLowerHibernation);
    exit(UNITY_END());
}

void loop() {}
