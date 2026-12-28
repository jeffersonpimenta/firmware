#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/GatewayTables.h"
#include "modules/irrigation/IrrigationSettings.h"
#include "modules/irrigation/StationTelemetryCache.h"
#include <string.h>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static Zone mkZone(uint8_t id, uint32_t node)
{
    Zone z;
    z.id = id;
    snprintf(z.name, sizeof(z.name), "Z%u", id);
    z.node = node;
    z.maxMin = 45;
    z.padraoMin = 20;
    return z;
}

static void test_zones_upsertByIdAndLookup()
{
    ZoneTable t;
    TEST_ASSERT_TRUE(t.upsert(mkZone(1, 0x11)));
    TEST_ASSERT_TRUE(t.upsert(mkZone(2, 0x22)));
    TEST_ASSERT_EQUAL_UINT(2, t.count());

    Zone z1b = mkZone(1, 0x33); // mesmo id: substitui
    TEST_ASSERT_TRUE(t.upsert(z1b));
    TEST_ASSERT_EQUAL_UINT(2, t.count());
    TEST_ASSERT_EQUAL_HEX32(0x33, t.byId(1)->node);

    TEST_ASSERT_NULL(t.byId(99));

    TEST_ASSERT_TRUE(t.removeById(1));
    TEST_ASSERT_NULL(t.byId(1));
    TEST_ASSERT_FALSE(t.removeById(1));
}

static void test_zones_fullRejects_andIdZeroRejected()
{
    ZoneTable t;
    for (uint8_t i = 1; i <= ZoneTable::MAX; i++)
        TEST_ASSERT_TRUE(t.upsert(mkZone(i, i)));
    TEST_ASSERT_FALSE(t.upsert(mkZone(200, 200)));
    TEST_ASSERT_FALSE(t.upsert(mkZone(0, 1))); // id 0 = inválido
}

static void test_zones_serializeRoundTrip()
{
    ZoneTable t;
    t.upsert(mkZone(1, 0x11));
    t.upsert(mkZone(7, 0x77));
    uint8_t buf[1024];
    size_t n = t.serialize(buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    ZoneTable c;
    TEST_ASSERT_TRUE(c.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT(2, c.count());
    TEST_ASSERT_EQUAL_HEX32(0x77, c.byId(7)->node);
    buf[0] ^= 0xFF;
    ZoneTable bad;
    TEST_ASSERT_FALSE(bad.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT(0, bad.count());
}

static void test_stations_upsertAdoptAndRoundTrip()
{
    StationRegistry r;
    StationEntry e;
    e.node = 0xa1b2c3d4;
    snprintf(e.name, sizeof(e.name), "Pasto");
    e.desiredEpoch = 5;
    memset(e.blob, 0xAB, sizeof(e.blob));
    TEST_ASSERT_TRUE(r.upsert(e));
    TEST_ASSERT_EQUAL_UINT32(5, r.byNode(0xa1b2c3d4)->desiredEpoch);

    // Greenfield v9: adoptConfig aceita apenas blob com magic IRR2 e tamanho 212 B.
    uint8_t newBlob[sizeof(IrrigationSettings)];
    IrrigationSettings v9src;
    v9src.numValves = 3;
    v9src.configEpoch = 9;
    memcpy(newBlob, &v9src, sizeof(v9src));

    r.adoptConfig(0xa1b2c3d4, newBlob, sizeof(newBlob), 9); // regra do maior epoch
    TEST_ASSERT_EQUAL_UINT32(9, r.byNode(0xa1b2c3d4)->desiredEpoch);
    // Apos adocao v9, magic IRR2 deve estar nos primeiros 4 bytes do blob
    uint32_t blobMagic = 0;
    memcpy(&blobMagic, r.byNode(0xa1b2c3d4)->blob, 4);
    TEST_ASSERT_EQUAL_HEX32(IrrigationSettings::MAGIC, blobMagic);
    // Confirmacao de cauda: blob[211] (ultimo byte v9) deve ser 0
    TEST_ASSERT_EQUAL_UINT8(0, r.byNode(0xa1b2c3d4)->blob[211]);

    uint8_t buf[4096];
    size_t n = r.serialize(buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    StationRegistry c;
    TEST_ASSERT_TRUE(c.deserialize(buf, n));
    TEST_ASSERT_EQUAL_UINT32(9, c.byNode(0xa1b2c3d4)->desiredEpoch);
    TEST_ASSERT_EQUAL_STRING("Pasto", c.byNode(0xa1b2c3d4)->name);
    // Cauda do blob preservada apos serializar/desserializar
    TEST_ASSERT_EQUAL_UINT8(0, c.byNode(0xa1b2c3d4)->blob[211]);
}

static void test_stations_adoptConfig_accepts_factory_epoch_zero()
{
    // A freshly paired station reports epoch 0. Its config must still be adopted, once.
    StationRegistry r;
    StationEntry e;
    e.node = 0x1234;
    TEST_ASSERT_TRUE(r.upsert(e));
    IrrigationSettings src;
    src.numValves = 3;
    r.adoptConfig(0x1234, (const uint8_t *)&src, sizeof(src), 0);
    TEST_ASSERT_EQUAL_UINT32(1, r.byNode(0x1234)->desiredEpoch);
    IrrigationSettings got;
    TEST_ASSERT_TRUE(migrateIrrigationSettings(r.byNode(0x1234)->blob, sizeof(e.blob), got));
    TEST_ASSERT_EQUAL_UINT8(3, got.numValves);

    // A late epoch-0 reply must not overwrite what the panel changed since.
    src.numValves = 1;
    r.adoptConfig(0x1234, (const uint8_t *)&src, sizeof(src), 0);
    TEST_ASSERT_TRUE(migrateIrrigationSettings(r.byNode(0x1234)->blob, sizeof(e.blob), got));
    TEST_ASSERT_EQUAL_UINT8(3, got.numValves);
}

static void test_stations_adoptConfig_rejects_legacy_blob()
{
    // adoptConfig rejeita blob IRR1 (legado) — no-op, epoch nao muda.
    StationRegistry r;
    StationEntry e;
    e.node = 0xBEEFCAFE;
    e.desiredEpoch = 5;
    TEST_ASSERT_TRUE(r.upsert(e));

    // Blob com magic IRR1 (v4, 128 B) — sera rejeitado
    uint8_t legacyBlob[IRRIGATION_SETTINGS_V4_SIZE];
    memset(legacyBlob, 0, sizeof(legacyBlob));
    uint32_t irr1 = 0x49525231u;
    uint16_t ver4 = 4;
    memcpy(legacyBlob, &irr1, 4);
    memcpy(legacyBlob + 4, &ver4, 2);
    r.adoptConfig(0xBEEFCAFE, legacyBlob, sizeof(legacyBlob), 9);    // epoch > 5 mas magic invalido
    TEST_ASSERT_EQUAL_UINT32(5, r.byNode(0xBEEFCAFE)->desiredEpoch); // no-op
}

static void test_stations_roundtrip_preserves_v8_tail_and_fields()
{
    // Regressao: os offsets pos-blob (retries/silencio/lat/lon) nao podem invadir a
    // regiao v9 do blob (bytes 208..211 = digitalInMode[]). ABI blob v9 = 212 B; STATION_ENTRY = 247.
    StationRegistry r;
    StationEntry e;
    e.node = 0x0A0B0C0D;
    e.desiredEpoch = 7;
    e.retries = 0x5A;
    e.silencioAlertaMin = 0x1234;
    e.lat = 0x11223344;
    e.lon = 0x55667788;
    memset(e.blob, 0, sizeof(e.blob));
    e.blob[184] = 0xDE; // primeiro byte v8 (btnFallbackNode[0] LSB)
    e.blob[207] = 0xAD; // último byte do blob (pad3)
    TEST_ASSERT_TRUE(r.upsert(e));

    uint8_t buf[2048];
    size_t n = r.serialize(buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    StationRegistry c;
    TEST_ASSERT_TRUE(c.deserialize(buf, n));
    const StationEntry *g = c.byNode(0x0A0B0C0D);
    TEST_ASSERT_NOT_NULL(g);
    TEST_ASSERT_EQUAL_UINT8(0xDE, g->blob[184]); // não clobbado por retries/silencio/lat/lon
    TEST_ASSERT_EQUAL_UINT8(0xAD, g->blob[207]);
    TEST_ASSERT_EQUAL_UINT8(0x5A, g->retries);
    TEST_ASSERT_EQUAL_UINT16(0x1234, g->silencioAlertaMin);
    TEST_ASSERT_EQUAL_HEX32(0x11223344u, (uint32_t)g->lat);
    TEST_ASSERT_EQUAL_HEX32(0x55667788u, (uint32_t)g->lon);
}

static void test_stations_fullAndNodeZeroRejected()
{
    StationRegistry r;
    for (uint32_t i = 1; i <= StationRegistry::MAX; i++) {
        StationEntry e;
        e.node = i;
        TEST_ASSERT_TRUE(r.upsert(e));
    }
    StationEntry x;
    x.node = 999;
    TEST_ASSERT_FALSE(r.upsert(x));
    StationEntry z; // node 0
    TEST_ASSERT_FALSE(r.upsert(z));
    TEST_ASSERT_TRUE(r.removeByNode(3));
    TEST_ASSERT_TRUE(r.upsert(x));
}

static void test_stations_nodeAtCompacted()
{
    StationRegistry r;
    StationEntry a;
    a.node = 0xAA;
    snprintf(a.name, sizeof(a.name), "A");
    StationEntry b;
    b.node = 0xBB;
    snprintf(b.name, sizeof(b.name), "B");
    TEST_ASSERT_TRUE(r.upsert(a));
    TEST_ASSERT_TRUE(r.upsert(b));
    TEST_ASSERT_TRUE(r.removeByNode(0xAA)); // abre buraco no slot 0
    TEST_ASSERT_EQUAL_UINT(1, r.count());
    const StationEntry *e0 = r.nodeAt(0);
    TEST_ASSERT_NOT_NULL(e0);
    TEST_ASSERT_EQUAL_HEX32(0xBB, e0->node); // compactado: pula o buraco
    TEST_ASSERT_NULL(r.nodeAt(1));           // fora do count
    TEST_ASSERT_NULL(r.nodeAt(99));
}

static void test_telemetryCache_upsertAndLookup()
{
    StationTelemetryCache c;
    StationTelemetry t = {};
    t.node = 0x55;
    t.vbatCentiV = 1230;
    t.vpanelCentiV = 1810;
    t.snrQuarterDb = 24;
    t.rebootCount = 4;
    t.flags = 0x02;
    t.configEpoch = 9;
    t.atMs = 1000;
    c.update(t);
    const StationTelemetry *got = c.byNode(0x55);
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL_UINT16(1230, got->vbatCentiV);
    TEST_ASSERT_EQUAL_UINT32(9, got->configEpoch);
    // update do mesmo nó sobrescreve
    t.vbatCentiV = 1200;
    t.atMs = 2000;
    c.update(t);
    TEST_ASSERT_EQUAL_UINT16(1200, c.byNode(0x55)->vbatCentiV);
    TEST_ASSERT_NULL(c.byNode(0x99));
}

static void test_cache_guarda_sensores_e_tamper()
{
    StationTelemetryCache c;
    StationTelemetry t; t.node = 0xAA; t.sensorCount = 2; t.tamper = true;
    t.sensors[0].id = 0; t.sensors[0].tipo = 1; t.sensors[0].valueCenti = 250;
    c.update(t);
    const StationTelemetry *g = c.byNode(0xAA);
    TEST_ASSERT_NOT_NULL(g);
    TEST_ASSERT_EQUAL_UINT8(2, g->sensorCount);
    TEST_ASSERT_TRUE(g->tamper);
    TEST_ASSERT_EQUAL_INT16(250, g->sensors[0].valueCenti);
}

static void test_entry_at_itera_ocupados()
{
    StationTelemetryCache c;
    StationTelemetry t; t.node = 0xBB; c.update(t);
    // entryAt cobre TODOS os slots (0..MAX-1); node==0 = vazio.
    bool achou = false;
    for (size_t i = 0; i < StationTelemetryCache::MAX; i++) {
        const StationTelemetry *e = c.entryAt(i);
        if (e && e->node == 0xBB) achou = true;
    }
    TEST_ASSERT_TRUE(achou);
    TEST_ASSERT_NULL(c.entryAt(StationTelemetryCache::MAX)); // fora de faixa
}

static void test_zone_v3_roundtrip_preserves_fields()
{
    // v3 (IZN3): layout de 27 bytes/entrada, sem fonteInput/fonteEnabled.
    ZoneTable t;
    Zone z{}; z.id = 5; z.node = 0x1234; z.tipo = 1; z.index = 3;
    z.maxMin = 90; z.padraoMin = 15;
    strncpy(z.name, "Horta", sizeof(z.name) - 1);
    TEST_ASSERT_TRUE(t.upsert(z));
    uint8_t buf[800];
    size_t n = t.serialize(buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    ZoneTable t2;
    TEST_ASSERT_TRUE(t2.deserialize(buf, n));
    const Zone *r = t2.byId(5);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_HEX32(0x1234, r->node);
    TEST_ASSERT_EQUAL_UINT8(1, r->tipo);
    TEST_ASSERT_EQUAL_UINT8(3, r->index);
    TEST_ASSERT_EQUAL_UINT16(90, r->maxMin);
    TEST_ASSERT_EQUAL_UINT16(15, r->padraoMin);
    TEST_ASSERT_EQUAL_STRING("Horta", r->name);
}

static void test_is_local_target()
{
    TEST_ASSERT_TRUE(isLocalTarget(0x1234abcd, 0x1234abcd)); // próprio nó
    TEST_ASSERT_FALSE(isLocalTarget(0x1234abcd, 0x0000beef)); // outro nó
    TEST_ASSERT_FALSE(isLocalTarget(0, 0));                    // node==0 nunca é local
    TEST_ASSERT_FALSE(isLocalTarget(0, 0x1234abcd));           // slot vazio
}

static void test_utf8Fit_never_splits_a_character()
{
    TEST_ASSERT_EQUAL_UINT(3, utf8Fit("abc", 3, 15));
    TEST_ASSERT_EQUAL_UINT(2, utf8Fit("abc", 3, 2));
    TEST_ASSERT_EQUAL_UINT(1, utf8Fit("aç", 3, 2));
    TEST_ASSERT_EQUAL_UINT(3, utf8Fit("açb", 4, 3));
    TEST_ASSERT_EQUAL_UINT(1, utf8Fit("a€", 4, 3));
    TEST_ASSERT_EQUAL_UINT(0, utf8Fit("€", 3, 2));
}

// Pairing again rewrote the whole entry, so a name typed in the panel was lost.
static void test_registerPaired_keeps_the_name_already_stored()
{
    StationRegistry r;
    TEST_ASSERT_TRUE(r.registerPaired(0x11, "Estação da várzea", strlen("Estação da várzea")));
    TEST_ASSERT_EQUAL_STRING("Estação da v", r.byNode(0x11)->name); // 15 bytes would split the "á"
    strcpy(r.mutableByNode(0x11)->name, "Pomar");
    r.mutableByNode(0x11)->desiredEpoch = 7;
    TEST_ASSERT_TRUE(r.registerPaired(0x11, "Meshtastic", 10));
    TEST_ASSERT_EQUAL_STRING("Pomar", r.byNode(0x11)->name);
    TEST_ASSERT_EQUAL_UINT32(0, r.byNode(0x11)->desiredEpoch);
    TEST_ASSERT_EQUAL_UINT(1, r.count());
    r.mutableByNode(0x11)->name[0] = '\0';
    TEST_ASSERT_TRUE(r.registerPaired(0x11, "Meshtastic", 10));
    TEST_ASSERT_EQUAL_STRING("Meshtastic", r.byNode(0x11)->name);
}

// The panel form sends back lat/lon of the entry: without them it would write 0,0 over the station's coordinates.
static void test_stations_adoptConfig_brings_coordinates()
{
    StationRegistry r;
    StationEntry e;
    e.node = 0x11;
    TEST_ASSERT_TRUE(r.upsert(e));
    IrrigationSettings s;
    s.latE7 = -229068000;
    s.lonE7 = -470616000;
    r.adoptConfig(0x11, reinterpret_cast<const uint8_t *>(&s), sizeof(s), 3);
    TEST_ASSERT_EQUAL_INT32(-2290680, r.byNode(0x11)->lat);
    TEST_ASSERT_EQUAL_INT32(-4706160, r.byNode(0x11)->lon);
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_is_local_target);
    RUN_TEST(test_zones_upsertByIdAndLookup);
    RUN_TEST(test_zones_fullRejects_andIdZeroRejected);
    RUN_TEST(test_zones_serializeRoundTrip);
    RUN_TEST(test_stations_upsertAdoptAndRoundTrip);
    RUN_TEST(test_stations_adoptConfig_accepts_factory_epoch_zero);
    RUN_TEST(test_stations_adoptConfig_rejects_legacy_blob);
    RUN_TEST(test_stations_roundtrip_preserves_v8_tail_and_fields);
    RUN_TEST(test_stations_fullAndNodeZeroRejected);
    RUN_TEST(test_stations_nodeAtCompacted);
    RUN_TEST(test_telemetryCache_upsertAndLookup);
    RUN_TEST(test_cache_guarda_sensores_e_tamper);
    RUN_TEST(test_entry_at_itera_ocupados);
    RUN_TEST(test_zone_v3_roundtrip_preserves_fields);
    RUN_TEST(test_utf8Fit_never_splits_a_character);
    RUN_TEST(test_registerPaired_keeps_the_name_already_stored);
    RUN_TEST(test_stations_adoptConfig_brings_coordinates);
    exit(UNITY_END());
}

void loop() {}
