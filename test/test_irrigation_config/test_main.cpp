#include "Arduino.h"
#include "FSCommon.h"
#include "TestUtil.h"
#include "modules/irrigation/IrrigationSettings.h"
#include <new>
#include <string.h>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

// Constante legada: magic IRR1 (esquema v1..v8, rejeitado pelo migrate v9).
static constexpr uint32_t MAGIC_IRR1 = 0x49525231u;

// ---- Testes de rejeicao: blobs com magic antigo (IRR1) ou tamanho errado ----

static void test_migrate_rejectsBadInput()
{
    IrrigationSettings s;
    // Blob curto demais
    uint8_t buf[sizeof(IrrigationSettings)];
    memset(buf, 0, sizeof(buf));
    uint32_t newMagic = IrrigationSettings::MAGIC;
    memcpy(buf, &newMagic, 4);
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, 5, s)); // n < 6

    // Magic errado
    uint8_t buf2[sizeof(IrrigationSettings)];
    IrrigationSettings def;
    memcpy(buf2, &def, sizeof(def));
    buf2[0] ^= 0xFF;
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf2, sizeof(buf2), s));

    // Tamanho correto mas magic IRR1 (legado)
    uint8_t buf3[sizeof(IrrigationSettings)];
    memcpy(buf3, &def, sizeof(def));
    memcpy(buf3, &MAGIC_IRR1, 4);
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf3, sizeof(buf3), s));
}

// Blobs IRR1 de tamanhos antigos (v1=40, v3=52, v4=128, v5=176, v6=180, v7=184, v8=208)
// devem ser rejeitados (magic incorreto e/ou tamanho incorreto).
static void test_legacy_blobs_rejected()
{
    IrrigationSettings out;
    uint8_t buf[sizeof(IrrigationSettings)];
    memset(buf, 0, sizeof(buf));
    // Usa magic IRR1 em todos
    memcpy(buf, &MAGIC_IRR1, 4);

    // v1 (40 B)
    uint16_t ver = 1;
    memcpy(buf + 4, &ver, 2);
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, IRRIGATION_SETTINGS_V1_SIZE, out));

    // v3 (52 B)
    ver = 3;
    memcpy(buf + 4, &ver, 2);
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, IRRIGATION_SETTINGS_V3_SIZE, out));

    // v4 (128 B)
    ver = 4;
    memcpy(buf + 4, &ver, 2);
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, IRRIGATION_SETTINGS_V4_SIZE, out));

    // v5 (176 B)
    ver = 5;
    memcpy(buf + 4, &ver, 2);
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, IRRIGATION_SETTINGS_V5_SIZE, out));

    // v6 (180 B)
    ver = 6;
    memcpy(buf + 4, &ver, 2);
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, IRRIGATION_SETTINGS_V6_SIZE, out));

    // v7 (184 B)
    ver = 7;
    memcpy(buf + 4, &ver, 2);
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, IRRIGATION_SETTINGS_V7_SIZE, out));

    // v8 (208 B) com magic IRR1 — tamanho errado (212 esperado) E magic errado
    ver = 8;
    memcpy(buf + 4, &ver, 2);
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, IRRIGATION_SETTINGS_V8_SIZE, out));
}

// Blob com magic IRR2 (novo) mas tamanho errado tambem e rejeitado.
static void test_migrate_wrongSize_rejected()
{
    IrrigationSettings def;
    IrrigationSettings out;
    uint8_t buf[sizeof(IrrigationSettings) + 4];
    memcpy(buf, &def, sizeof(def));
    // Tamanho -1 (211)
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, sizeof(IrrigationSettings) - 1, out));
    // Tamanho +1 (213)
    TEST_ASSERT_FALSE(migrateIrrigationSettings(buf, sizeof(IrrigationSettings) + 1, out));
}

// ---- Testes de struct/defaults v9 ----

static void test_struct_defaults_v9()
{
    IrrigationSettings s;
    TEST_ASSERT_EQUAL_UINT32(IrrigationSettings::MAGIC, s.magic);
    TEST_ASSERT_EQUAL_UINT32(0x49525232u, s.magic); // IRR2
    TEST_ASSERT_EQUAL_UINT16(9, s.version);
    TEST_ASSERT_EQUAL_UINT8(2, s.numValves);
    TEST_ASSERT_EQUAL_UINT16(10, s.hbMinutes);
    TEST_ASSERT_EQUAL_UINT16(1180, s.vbatMinAbrirCentiV);
    TEST_ASSERT_EQUAL_INT8(-1, s.pinBtn);
    TEST_ASSERT_EQUAL_INT8(-1, s.pinLed);
    TEST_ASSERT_EQUAL_UINT16(1220, s.vbatAvisoCentiV);
    TEST_ASSERT_EQUAL_UINT16(1180, s.vbatCriticaCentiV);
    TEST_ASSERT_EQUAL_INT8(-1, s.pinsRemoteLed[0]);
    TEST_ASSERT_EQUAL_INT8(-1, s.pinsRemoteLed[1]);
    TEST_ASSERT_EQUAL_UINT32(0, s.btnFallbackNode[0]);
    TEST_ASSERT_EQUAL_UINT8(0xFF, s.btnFallbackKind);
}

static void test_v5_size_and_offsets()
{
    TEST_ASSERT_EQUAL_UINT32(212, sizeof(IrrigationSettings));
    TEST_ASSERT_EQUAL_UINT32(12, sizeof(IrrigationSettings::LocalInterlock));
    TEST_ASSERT_EQUAL_UINT32(128, offsetof(IrrigationSettings, localInterlocks));
    IrrigationSettings s;
    TEST_ASSERT_EQUAL_UINT16(9, s.version);
}

// Offsets v6 preservados.
static void test_v6_defaults_and_size()
{
    IrrigationSettings s;
    TEST_ASSERT_EQUAL_UINT16(9, s.version);
    TEST_ASSERT_EQUAL_UINT16(1220, s.vbatAvisoCentiV);
    TEST_ASSERT_EQUAL_UINT16(1180, s.vbatCriticaCentiV);
    TEST_ASSERT_EQUAL_UINT32(212, sizeof(IrrigationSettings));
    TEST_ASSERT_EQUAL_UINT32(176, offsetof(IrrigationSettings, vbatAvisoCentiV));
    TEST_ASSERT_EQUAL_UINT32(178, offsetof(IrrigationSettings, vbatCriticaCentiV));
}

static void test_settings_v7_size()
{
    TEST_ASSERT_EQUAL_UINT(212, sizeof(IrrigationSettings));
}

// Roundtrip v9: blob com magic IRR2 e tamanho 212 e aceito e campos preservados.
static void test_v9_roundtrip()
{
    IrrigationSettings s;
    s.sensores[1] = {36, 1, 0, 30, 0, 300, 3800, 0, 1000, 1, 0}; // analogico bar
    s.pinsGpo[0] = 27;
    s.latE7 = -221234560;
    s.btnFallbackNode[2] = 0x0A0B0C0D;
    s.remoteFallbackMs = 1500;
    uint8_t raw[sizeof(IrrigationSettings)];
    memcpy(raw, &s, sizeof(s));
    IrrigationSettings out;
    TEST_ASSERT_TRUE(migrateIrrigationSettings(raw, sizeof(raw), out));
    TEST_ASSERT_EQUAL_INT8(36, out.sensores[1].pino);
    TEST_ASSERT_EQUAL_INT16(1000, out.sensores[1].engMax);
    TEST_ASSERT_EQUAL_INT32(-221234560, out.latE7);
    TEST_ASSERT_EQUAL_UINT32(0x0A0B0C0D, out.btnFallbackNode[2]);
    TEST_ASSERT_EQUAL_UINT16(1500, out.remoteFallbackMs);
}

static void test_defaultStruct_bytesDeterministic()
{
    // Constroi duas instancias sobre lixo de memoria diferente: todos os bytes
    // (incluindo padding explicito) devem ser identicos — CRC estavel p/ o gateway.
    alignas(IrrigationSettings) uint8_t rawA[sizeof(IrrigationSettings)];
    alignas(IrrigationSettings) uint8_t rawB[sizeof(IrrigationSettings)];
    memset(rawA, 0xAA, sizeof(rawA));
    memset(rawB, 0x55, sizeof(rawB));
    IrrigationSettings *a = new (rawA) IrrigationSettings();
    IrrigationSettings *b = new (rawB) IrrigationSettings();
    TEST_ASSERT_EQUAL_MEMORY(a, b, sizeof(IrrigationSettings));
    a->~IrrigationSettings();
    b->~IrrigationSettings();
}

// ---- Task 4 (greenfield v9): digitalInMode[] apendado, magic "IRR2", version=9 ----
// Testa via migrateIrrigationSettings (caminho real de (de)serializacao).

static void test_digitalInMode_defaults_disabled()
{
    IrrigationSettings s;
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
        TEST_ASSERT_EQUAL_UINT8((uint8_t)InputMode::OFF, (uint8_t)s.digitalInMode[i]);
}

static void test_digitalInMode_roundtrip_via_migrate()
{
    IrrigationSettings src;
    src.digitalInMode[1] = InputMode::FOLLOW;
    src.digitalInMode[2] = InputMode::EDGE_BOTH;
    src.digitalInActiveLow = 0b0010;
    uint8_t raw[sizeof(IrrigationSettings)];
    memcpy(raw, &src, sizeof(raw));
    IrrigationSettings out;
    // Deve passar pelo caminho v9 (magic IRR2 + size=sizeof)
    TEST_ASSERT_TRUE(migrateIrrigationSettings(raw, sizeof(raw), out));
    TEST_ASSERT_EQUAL_UINT8((uint8_t)InputMode::FOLLOW, (uint8_t)out.digitalInMode[1]);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)InputMode::EDGE_BOTH, (uint8_t)out.digitalInMode[2]);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)InputMode::OFF, (uint8_t)out.digitalInMode[0]);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)InputMode::OFF, (uint8_t)out.digitalInMode[3]);
    TEST_ASSERT_EQUAL_UINT8(0b0010, out.digitalInActiveLow);
}

static void test_old_magic_blob_rejected()
{
    // Blob com magic IRR1 (antigo) deve ser rejeitado (greenfield), mesmo com tamanho correto.
    IrrigationSettings src;
    uint8_t raw[sizeof(IrrigationSettings)];
    memcpy(raw, &src, sizeof(raw));
    // Sobrescreve magic com IRR1
    memcpy(raw, &MAGIC_IRR1, 4);
    IrrigationSettings out;
    TEST_ASSERT_FALSE(migrateIrrigationSettings(raw, sizeof(raw), out));
}

static void test_digitalInIsButton_uses_mode()
{
    IrrigationSettings s;
    // Todos DISABLED por default
    TEST_ASSERT_FALSE(digitalInIsButton(s, 0));
    TEST_ASSERT_FALSE(digitalInIsButton(s, 1));
    s.digitalInMode[0] = InputMode::FOLLOW;
    TEST_ASSERT_TRUE(digitalInIsButton(s, 0));
    TEST_ASSERT_FALSE(digitalInIsButton(s, 1));
    s.digitalInMode[1] = InputMode::EDGE_TOGGLE;
    TEST_ASSERT_TRUE(digitalInIsButton(s, 1));
    // Fora do range
    TEST_ASSERT_FALSE(digitalInIsButton(s, IrrigationSettings::MAX_DIGITAL_IN));
}

static void test_digitalInMode_offset_and_size()
{
    TEST_ASSERT_EQUAL_UINT32(208, offsetof(IrrigationSettings, digitalInMode));
    TEST_ASSERT_EQUAL_UINT32(212, sizeof(IrrigationSettings));
}

// digitalInLedSlot permanece funcional (deprecado, removido na Task 7).
static void test_digitalInLedSlot_still_works()
{
    IrrigationSettings s;
    // default digitalInLedIdx = 0xFF -> todos os 2-bit fields = 0x3 = 3 (nenhum)
    TEST_ASSERT_EQUAL_UINT8(3u, digitalInLedSlot(s, 0));
    TEST_ASSERT_EQUAL_UINT8(3u, digitalInLedSlot(s, 1));
}

// Per-input default run time for the peer-to-peer fallback, stored in bytes that were padding (always 0) in v9.
static void test_fallback_minutes_use_former_padding()
{
    IrrigationSettings s;
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
        TEST_ASSERT_EQUAL_UINT16(20 * 60, btnFallbackDurationS(s, i)); // blob from older firmware
    setBtnFallbackMinutes(s, 0, 5);
    setBtnFallbackMinutes(s, 1, 6);
    setBtnFallbackMinutes(s, 2, 7);
    setBtnFallbackMinutes(s, 3, 600); // does not fit a byte: clamp, never wrap
    TEST_ASSERT_EQUAL_UINT16(5 * 60, btnFallbackDurationS(s, 0));
    TEST_ASSERT_EQUAL_UINT16(6 * 60, btnFallbackDurationS(s, 1));
    TEST_ASSERT_EQUAL_UINT16(7 * 60, btnFallbackDurationS(s, 2));
    TEST_ASSERT_EQUAL_UINT16(120 * 60, btnFallbackDurationS(s, 3));
    TEST_ASSERT_EQUAL_UINT16(10, s.cmdRatePerMin); // neighbours untouched
    TEST_ASSERT_EQUAL_UINT16(60, s.pulseMs);
    TEST_ASSERT_EQUAL_INT8(-1, s.pinLed);
}

// The marks that tell a station which outputs are group pumps live in padding bytes of the sensor slots. A blob from
// older firmware has 0 there and must mean "no pump"; the marks must also survive the file (reboot) without disturbing
// the sensor they share a slot with.
static void test_group_pump_marks_use_former_padding()
{
    FSCom.mkdir("/prefs");
    IrrigationSettings s;
    TEST_ASSERT_EQUAL_UINT8(0, groupPumpMask(s, 0));
    TEST_ASSERT_EQUAL_UINT8(0, groupPumpMask(s, 1));
    s.sensores[0].unidade = 2;
    s.sensores[1].pino = 34;
    setGroupPumpMasks(s, 0x81, 0x02);
    TEST_ASSERT_TRUE(saveIrrigationSettings(s));
    IrrigationSettings r;
    TEST_ASSERT_TRUE(loadIrrigationSettings(r));
    TEST_ASSERT_EQUAL_UINT8(0x81, groupPumpMask(r, 0));
    TEST_ASSERT_EQUAL_UINT8(0x02, groupPumpMask(r, 1));
    TEST_ASSERT_EQUAL_UINT8(2, r.sensores[0].unidade);
    TEST_ASSERT_EQUAL_INT8(34, r.sensores[1].pino);
    TEST_ASSERT_EQUAL_INT8(-1, r.sensores[2].pino);
    setGroupPumpMasks(s, 0, 0);
    s.sensores[0].unidade = 0;
    s.sensores[1].pino = -1;
    IrrigationSettings def;
    TEST_ASSERT_EQUAL_MEMORY(&def, &s, sizeof(s)); // clearing leaves no residue: the gateway compares whole blobs
    FSCom.remove("/prefs/irrigation.dat");
}

// Only the gateway's group engine opens the valves before the pump. The station portal and button (from = 0), the
// service device and a remote button's direct command (any other node) used to start the pump against closed valves.
static void test_group_pump_starts_only_from_the_bound_gateway()
{
    const uint32_t GW = 0xAABBCCDD, OTHER = 0x11223344;
    IrrigationSettings s;
    s.boundGateway = GW;
    TEST_ASSERT_TRUE(groupPumpOpenAllowed(s, 0, 0, OTHER)); // no mark received yet: as before

    setGroupPumpMasks(s, 0x80, 0x01); // valve output 7 and GPO 0
    for (uint32_t from : {(uint32_t)0, OTHER}) {
        TEST_ASSERT_FALSE(groupPumpOpenAllowed(s, 0, 7, from));
        TEST_ASSERT_FALSE(groupPumpOpenAllowed(s, 1, 0, from));
        TEST_ASSERT_TRUE(groupPumpOpenAllowed(s, 0, 0, from)); // the two kinds do not share marks
        TEST_ASSERT_TRUE(groupPumpOpenAllowed(s, 1, 1, from));
        TEST_ASSERT_TRUE(groupPumpOpenAllowed(s, 0, 8, from)); // not an output: the driver answers "invalid id"
        TEST_ASSERT_TRUE(groupPumpOpenAllowed(s, 0, 255, from));
    }
    TEST_ASSERT_TRUE(groupPumpOpenAllowed(s, 0, 7, GW));
    TEST_ASSERT_TRUE(groupPumpOpenAllowed(s, 1, 0, GW));

    s.boundGateway = 0; // no gateway: refusing would leave a pump nobody can start
    TEST_ASSERT_TRUE(groupPumpOpenAllowed(s, 0, 7, 0));
    TEST_ASSERT_TRUE(groupPumpOpenAllowed(s, 1, 0, OTHER));
}

// Older firmware removed the live file before renaming the staged one; power loss in between left only .tmp.
static void test_load_recovers_staged_file_left_by_power_loss()
{
    FSCom.mkdir("/prefs"); // NodeDB creates it on a device
    IrrigationSettings s;
    s.boundGateway = 0x12345678;
    TEST_ASSERT_TRUE(saveIrrigationSettings(s));
    TEST_ASSERT_TRUE(FSCom.rename("/prefs/irrigation.dat", "/prefs/irrigation.tmp"));
    IrrigationSettings r;
    TEST_ASSERT_TRUE(loadIrrigationSettings(r));
    TEST_ASSERT_EQUAL_UINT32(0x12345678, r.boundGateway);
    TEST_ASSERT_TRUE(FSCom.exists("/prefs/irrigation.dat"));
    FSCom.remove("/prefs/irrigation.dat");
}

static void test_save_replaces_existing_file()
{
    FSCom.mkdir("/prefs"); // NodeDB creates it on a device
    IrrigationSettings s;
    s.boundGateway = 1;
    TEST_ASSERT_TRUE(saveIrrigationSettings(s));
    s.boundGateway = 2;
    TEST_ASSERT_TRUE(saveIrrigationSettings(s));
    IrrigationSettings r;
    TEST_ASSERT_TRUE(loadIrrigationSettings(r));
    TEST_ASSERT_EQUAL_UINT32(2, r.boundGateway);
    FSCom.remove("/prefs/irrigation.dat");
}

// Coordinates typed in the station portal were erased by the next config the gateway pushed (0,0).
static void test_keepLocalCoords()
{
    IrrigationSettings local, in;
    local.latE7 = -229068000;
    local.lonE7 = -470616000;
    keepLocalCoords(in, local);
    TEST_ASSERT_EQUAL_INT32(-229068000, in.latE7);
    TEST_ASSERT_EQUAL_INT32(-470616000, in.lonE7);
    in.latE7 = 10;
    in.lonE7 = 0; // on the Greenwich meridian: still a coordinate
    keepLocalCoords(in, local);
    TEST_ASSERT_EQUAL_INT32(10, in.latE7);
    TEST_ASSERT_EQUAL_INT32(0, in.lonE7);
}

// The reset lost the relay pins, and because it saved a normal config the first-boot assistant never came back.
static void test_factory_reset_keeps_only_the_wiring()
{
    IrrigationSettings cur;
    cur.role = (uint8_t)IrrigationRole::GATEWAY;
    cur.boundGateway = 0xAABBCCDD;
    cur.configEpoch = 42;
    cur.latE7 = -221000000;
    cur.digitalInMode[0] = InputMode::FOLLOW;
    cur.localInterlocks[0].saidasValvMask = 1;
    cur.btnFallbackNode[0] = 0x11;
    cur.sensores[1].debounceMs = 900;
    setGroupPumpMasks(cur, 0x05, 0x01); // no gateway any more: nobody else could ever start the output
    IrrigationSettings wiring; // what must be left
    wiring.role = IRRIGATION_ROLE_UNSET;
    for (IrrigationSettings *s : {&cur, &wiring}) {
        s->numValves = 3;
        for (int8_t i = 0; i < IrrigationSettings::MAX_VALVES; i++) {
            s->pinsHbridgeA[i] = i;
            s->pinsHbridgeB[i] = (int8_t)(10 + i);
        }
        s->pinsDigitalIn[3] = 39;
        s->digitalInActiveLow = 0x0B;
        s->pinBtn = 0;
        s->pinLed = 25;
        s->pinsGpo[0] = 33;
        s->pinsGpo[1] = 32;
        s->pinTamper = 37;
        s->hwFlags = 1;
        s->pinsRemoteLed[1] = 13;
        s->sensores[1].pino = 34;
        s->sensores[1].tipo = 1;
        s->sensores[1].flags = 1;
    }
    IrrigationSettings got = factoryResetSettings(cur);
    TEST_ASSERT_EQUAL_MEMORY(&wiring, &got, sizeof(got));
}

static void test_boot_after_reset_waits_for_the_assistant()
{
    FSCom.mkdir("/prefs");
    FSCom.remove("/prefs/irrigation.dat");
    IrrigationSettings s;
    bool wasReset = true;
    TEST_ASSERT_FALSE(loadBootSettings(s, wasReset)); // new board: no file
    TEST_ASSERT_FALSE(wasReset);

    s.role = (uint8_t)IrrigationRole::GATEWAY;
    s.pinsGpo[0] = 33;
    TEST_ASSERT_TRUE(saveIrrigationSettings(factoryResetSettings(s)));
    IrrigationSettings r;
    TEST_ASSERT_FALSE(loadBootSettings(r, wasReset));
    TEST_ASSERT_TRUE(wasReset);
    TEST_ASSERT_EQUAL_INT8(33, r.pinsGpo[0]);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)IrrigationRole::ESTACAO, r.role); // the marker never reaches the module

    r.role = (uint8_t)IrrigationRole::SERVICO; // the assistant saves the chosen role
    TEST_ASSERT_TRUE(saveIrrigationSettings(r));
    TEST_ASSERT_TRUE(loadBootSettings(s, wasReset));
    TEST_ASSERT_FALSE(wasReset);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)IrrigationRole::SERVICO, s.role);
    FSCom.remove("/prefs/irrigation.dat");
}

// Why: a new config used to turn every output off, even when it only changed a button, and the gateway then started the
// group pump against closed valves.
static void test_only_wiring_changes_need_the_outputs_off()
{
    IrrigationSettings a, b;
    TEST_ASSERT_FALSE(outputWiringChanged(a, b));
    b.hbMinutes = 3;
    b.configEpoch = 9;
    b.digitalInMode[0] = InputMode::EDGE_TOGGLE;
    b.btnFallbackNode[0] = 0x1234;
    setGroupPumpMasks(b, 1, 1);
    TEST_ASSERT_FALSE(outputWiringChanged(a, b));
    b = a;
    b.pinsHbridgeB[1] = 13;
    TEST_ASSERT_TRUE(outputWiringChanged(a, b));
    b = a;
    b.pinsGpo[0] = 2;
    TEST_ASSERT_TRUE(outputWiringChanged(a, b));
    b = a;
    b.numValves = 1;
    TEST_ASSERT_TRUE(outputWiringChanged(a, b));
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_migrate_rejectsBadInput);
    RUN_TEST(test_legacy_blobs_rejected);
    RUN_TEST(test_migrate_wrongSize_rejected);
    RUN_TEST(test_struct_defaults_v9);
    RUN_TEST(test_v5_size_and_offsets);
    RUN_TEST(test_v6_defaults_and_size);
    RUN_TEST(test_settings_v7_size);
    RUN_TEST(test_v9_roundtrip);
    RUN_TEST(test_defaultStruct_bytesDeterministic);
    RUN_TEST(test_digitalInMode_defaults_disabled);
    RUN_TEST(test_digitalInMode_roundtrip_via_migrate);
    RUN_TEST(test_old_magic_blob_rejected);
    RUN_TEST(test_digitalInIsButton_uses_mode);
    RUN_TEST(test_digitalInMode_offset_and_size);
    RUN_TEST(test_digitalInLedSlot_still_works);
    RUN_TEST(test_fallback_minutes_use_former_padding);
    RUN_TEST(test_group_pump_marks_use_former_padding);
    RUN_TEST(test_group_pump_starts_only_from_the_bound_gateway);
    RUN_TEST(test_load_recovers_staged_file_left_by_power_loss);
    RUN_TEST(test_save_replaces_existing_file);
    RUN_TEST(test_keepLocalCoords);
    RUN_TEST(test_only_wiring_changes_need_the_outputs_off);
    RUN_TEST(test_factory_reset_keeps_only_the_wiring);
    RUN_TEST(test_boot_after_reset_waits_for_the_assistant);
    exit(UNITY_END());
}

void loop() {}
