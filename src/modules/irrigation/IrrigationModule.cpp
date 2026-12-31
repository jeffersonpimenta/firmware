#include "modules/NodeInfoModule.h"
#include "modules/irrigation/MqttGateway.h"
#include "modules/irrigation/IrrigationModule.h"
#include "FSCommon.h"
#include "airtime.h"
#include "modules/irrigation/IrrigationAirtime.h"
#include "modules/irrigation/AccessWindowPolicy.h"
#include "modules/irrigation/IrrigationWebApi.h"
#include "modules/irrigation/PortalApi.h"
#include "modules/irrigation/WeatherEngine.h"
#if defined(ARCH_ESP32) && !MESHTASTIC_EXCLUDE_WEBSERVER
#include "modules/irrigation/PortalAp.h"
#endif
#if defined(ARCH_ESP32)
#include "platform/esp32/MeshtasticOTA.h"
#endif
#include "MeshService.h"
#include "MeshTypes.h"
#include "NodeDB.h"
#include "PowerStatus.h"
#include "SPILock.h"
#include "Throttle.h"
#include "UptimeClock.h"
#include "concurrency/LockGuard.h"
#include "configuration.h"
#include "gps/RTC.h"
#include "main.h"
#include "mesh/Channels.h"
#include "mesh/wifi/WiFiAPClient.h" // Fase 8b: triggerNtpUpdate/ntpLastRunMs (free functions)
#include "modules/irrigation/IrrigationBoardDefaults.h"
#include "modules/irrigation/RemoteButtonEdge.h" // remoteToggleAction/resolveRemoteAction/FallbackRoute (free fns)
#include "modules/irrigation/StagedFile.h"
#include "sleep.h"
#include <ErriezCRC32.h>
#include <memory>
#include <new>
#include <string.h>
#if defined(ARCH_ESP32)
#include <esp_core_dump.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(BOARD_HAS_PSRAM)
// Default is 8 KB, sized for chips without PSRAM; the panel's handlers left only 2.2 KB of it unused.
size_t getArduinoLoopTaskStackSize(void)
{
    return 16 * 1024;
}
static_assert(MAX_RX_TOPHONE >= 32 && WARM_NODE_COUNT >= 2000 && MAX_SATELLITE_NODES >= 250,
              "Mesh limits of a chip without PSRAM on a board that has it");
#endif

#ifdef IRRIGATION_BENCH_NO_PSRAM
// The Arduino core leaves the PSRAM out of the heap when this check fails: the board then runs on internal RAM, as a WROOM.
extern "C" bool testSPIRAM(void)
{
    return false;
}
#endif

#ifdef IRRIGATION_BENCH_PSRAM_KB
// First thing in setup(): takes the PSRAM that the board of the farm does not have, counting what is already in use.
void earlyInitVariant()
{
    const size_t total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM), keep = IRRIGATION_BENCH_PSRAM_KB * 1024;
    if (total > keep)
        heap_caps_malloc(total - keep, MALLOC_CAP_SPIRAM); // never freed
    heap_caps_monitor_local_minimum_free_size_start(); // the minimum of the PSRAM starts at 0 otherwise
}
#endif

#ifdef IRRIGATION_BENCH_TRACE
#include <esp_rom_sys.h>
// Bench station: reports every output change with the time of the board, and takes its inputs from the serial port.
// The other side is test/irrigation_sim/board_station.py.
static int8_t benchInput[49]; // 0 = real pin, 1 = held low, 2 = held high
struct BenchPin {
    uint32_t ms;
    uint8_t pin, level;
};
static BenchPin benchLog[64];
static volatile uint32_t benchHead = 0;
static uint32_t benchTail = 0;
static portMUX_TYPE benchMux = portMUX_INITIALIZER_UNLOCKED;
// Also called by the timer of the valve pulses, inside its critical section: only takes note, benchFlush() prints.
static void benchNote(uint8_t pin, uint8_t level)
{
    static uint8_t last[49]; // 0 = unknown, else level + 1
    portENTER_CRITICAL(&benchMux);
    if (pin < sizeof(last) && last[pin] != level + 1) {
        last[pin] = level + 1;
        benchLog[benchHead % 64] = {(uint32_t)millis(), pin, level};
        benchHead = benchHead + 1;
    }
    portEXIT_CRITICAL(&benchMux);
}
static void benchFlush()
{
    if (benchHead - benchTail > 64) {
        Serial.printf("\nBENCH LOST %u\n", (unsigned)(benchHead - benchTail - 64));
        benchTail = benchHead - 64;
    }
    while (benchTail != benchHead) {
        const BenchPin b = benchLog[benchTail++ % 64];
        Serial.printf("\nBENCH PIN %u %u %u\n", (unsigned)b.ms, (unsigned)b.pin, (unsigned)b.level);
    }
}
static void benchDigitalWrite(uint8_t pin, uint8_t level)
{
    digitalWrite(pin, level);
    benchNote(pin, level);
}
static int benchDigitalRead(uint8_t pin)
{
    if (pin < sizeof(benchInput) && benchInput[pin])
        return benchInput[pin] - 1;
    return digitalRead(pin);
}
// I <pin> <level> | P <role> | R restart without a warning, like a power cut | F factory reset
static void benchCommands(IrrigationModule *module)
{
    benchFlush();
    static char line[24];
    static uint8_t len = 0;
    while (Serial.available()) {
        const char c = (char)Serial.read();
        if (c != '\n') {
            if (len < sizeof(line) - 1)
                line[len++] = c;
            continue;
        }
        line[len] = '\0';
        len = 0;
        unsigned a = 0, b = 0;
        const int n = sscanf(line + 1, "%u %u", &a, &b);
        if (line[0] == 'I' && n == 2 && a < sizeof(benchInput)) {
            benchInput[a] = b ? 2 : 1;
        } else if (line[0] == 'P' && n >= 1) {
            IrrigationWeb::ProvisionReq r = {};
            r.role = (uint8_t)a;
            module->portalProvision(r);
        } else if (line[0] == 'R') {
            esp_restart();
        } else if (line[0] == 'C') { // crash: leaves a record in the coredump partition
            abort();
        } else if (line[0] == 'F') {
            module->portalFactoryReset();
        }
        Serial.printf("\nBENCH DID %s\n", line);
    }
}
#define digitalWrite benchDigitalWrite
#define digitalRead benchDigitalRead
#endif
#endif

// Default manual open duration when the user double-presses the station button (spec §5.2).
static constexpr uint32_t DEFAULT_MANUAL_OPEN_S = 20 * 60; // 20 min

// Fechar perdido deixa água correndo: insiste mais do que o mínimo configurado para abrir.
static constexpr uint8_t CLOSE_ATTEMPTS = 3;
static constexpr uint8_t INTERLOCK_CLOSE_ATTEMPTS = 5;

static const char *ALLOWLIST_PATH = "/prefs/irrigation-allow.dat";
static const char *ALLOWLIST_TMP = "/prefs/irrigation-allow.tmp";
static const char *GW_LEAVES_PATH = "/prefs/irrigation-leaves.dat"; // removidas que ainda não confirmaram a saída
static const char *GW_LEAVES_TMP = "/prefs/irrigation-leaves.tmp";
static const char *GW_FARM_PATH = "/prefs/irrigation-farm.dat"; // nome da fazenda (gateway) ou do aparelho
static const char *GW_FARM_TMP = "/prefs/irrigation-farm.tmp";
static const char *GW_MQTT_PATH = "/prefs/irrigation-mqtt.dat"; // tem a senha: fora do backup e apagado no reset
static const char *GW_MQTT_TMP = "/prefs/irrigation-mqtt.tmp";

// Persistência do mini-log de auditoria (§8.9) — staged-write.
static const char *AUDIT_LOG_PATH = "/prefs/irrigation_log.dat";
static const char *AUDIT_LOG_TMP = "/prefs/irrigation_log.tmp";
static const char *TXSEQ_PATH = "/prefs/irrigation-txseq.dat";
static const char *TXSEQ_TMP = "/prefs/irrigation-txseq.tmp";
static const char *RXSEQ_PATH = "/prefs/irrigation-rxseq.dat"; // último comando aceito de cada remetente
static const char *RXSEQ_TMP = "/prefs/irrigation-rxseq.tmp";
static const char *AUDIT_FLASH_OLD_PATH = "/prefs/irrigation_audit.dat";
static constexpr const char *SVC_VAULT_DIR = "/clientes"; // cofre do device SERVICO

// Persistência do estado gateway (Task 6, decisão §5) — staged-write em 4 arquivos.
static const char *GW_STATIONS_PATH = "/prefs/irrigation-stations.dat";
static const char *GW_STATIONS_TMP = "/prefs/irrigation-stations.tmp";
static const char *GW_ZONES_PATH = "/prefs/irrigation-zones.dat";
static const char *GW_ZONES_TMP = "/prefs/irrigation-zones.tmp";
static const char *GW_PROGRAMS_PATH = "/prefs/irrigation-programs.dat";
static const char *GW_PROGRAMS_TMP = "/prefs/irrigation-programs.tmp";
// Fase 6b: tabela de intertravamentos (arquivo separado — não mistura com o estado do scheduler).
static const char *GW_INTERLOCKS_PATH = "/prefs/irrigation_interlocks.dat";
static const char *GW_INTERLOCKS_TMP = "/prefs/irrigation_interlocks.tmp";
// Fase 6b Task 18: nomes de sensores configurados pelo operador via painel.
static const char *GW_SENSORNAMES_PATH = "/prefs/irrigation_sensornames.dat";
static const char *GW_SENSORNAMES_TMP = "/prefs/irrigation_sensornames.tmp";
static const char *GW_USAGE_PATH = "/prefs/irrigation_usage.dat";
static const char *GW_USAGE_TMP = "/prefs/irrigation_usage.tmp";
// Fase 7a: grupos hidráulicos (bomba/válvula).
static const char *GW_GRUPOS_PATH = "/prefs/irrigation_grupos.dat";
static const char *GW_GRUPOS_TMP = "/prefs/irrigation_grupos.tmp";
// controle de nível por boia (enchimento automático).
static const char *GW_NIVEIS_PATH = "/prefs/irrigation_niveis.dat";
static const char *GW_NIVEIS_TMP = "/prefs/irrigation_niveis.tmp";
// Supressão climática Open-Meteo (config + regras, arquivo separado por blob).
static const char *GW_WEATHERCFG_PATH = "/prefs/irrigation_weathercfg.dat";
static const char *GW_WEATHERCFG_TMP  = "/prefs/irrigation_weathercfg.tmp";
static const char *GW_WEATHERRULES_PATH = "/prefs/irrigation_weatherrules.dat";
static const char *GW_WEATHERRULES_TMP  = "/prefs/irrigation_weatherrules.tmp";
// Modo Remoto (Task 6): tabela de associações botoeira→saída.
static const char *GW_REMOTE_PATH = "/prefs/irrigation-remote.dat";
static const char *GW_REMOTE_TMP  = "/prefs/irrigation-remote.tmp";

// Cooldown de reconciliação de epoch por nó (30 s)
static constexpr uint32_t EPOCH_COOLDOWN_MS = 30000;
static constexpr uint8_t EPOCH_MAX_SENDS = 4; // sem resposta: 90 s de insistência, depois só no próximo heartbeat

IrrigationModule *irrigationModule;

using namespace IrrigationProto;

namespace
{
// Leitor Arduino dos sensores; testes do SensorSampler usam mock próprio.
struct ArduinoSensorReader : ISensorReader {
    uint16_t readAdc(int8_t pin) override
    {
#if IRRIGATION_GPIO
        return (uint16_t)analogRead(pin);
#else
        (void)pin;
        return 0;
#endif
    }
    bool readLevel(int8_t pin) override
    {
#if IRRIGATION_GPIO
        return digitalRead(pin) != 0;
#else
        (void)pin;
        return false;
#endif
    }
};
ArduinoSensorReader sensorReader;
} // namespace

// Arquivo-flag da janela BLE sob demanda (spec 2026-09-27). A RTC slow memory NÃO
// sobrevive ao esp_restart nesta placa (bootCount reinicia a cada reboot), então a flag
// vai pro LittleFS. Consumida (apagada) no boot → power-loss/crash volta ao modo normal.
static const char *BLE_WINDOW_PATH = "/prefs/ble_window.dat";

static IrrigationSettings loadIrrigationSettingsOrDefault()
{
    IrrigationSettings s;
    bool wasReset;
    if (!loadBootSettings(s, wasReset) && !wasReset) // sem blob persistido = 1º boot (nenhum blob jamais gravado)
        applyBoardIrrigationDefaults(s);             // aplica o mapa de pinos da board (no-op sem variant custom)
    if (s.pulseMs > 1000)
        s.pulseMs = 1000;
    return s;
}

#if IRRIGATION_PULSE_TIMER
static portMUX_TYPE valvePulseMux = portMUX_INITIALIZER_UNLOCKED;
#endif

void GpioValveDriver::configure(const IrrigationSettings &s)
{
    flush(); // pulsos pendentes ainda saem no mapa de pinos antigo
    memcpy(pinsA, s.pinsHbridgeA, sizeof(pinsA));
    memcpy(pinsB, s.pinsHbridgeB, sizeof(pinsB));
    queue.setPulseMs(s.pulseMs);
#if IRRIGATION_GPIO
    for (uint8_t i = 0; i < IrrigationSettings::MAX_VALVES; i++) {
        if (pinsA[i] >= 0) {
            pinMode(pinsA[i], OUTPUT);
            digitalWrite(pinsA[i], LOW);
        }
        if (pinsB[i] >= 0) {
            pinMode(pinsB[i], OUTPUT);
            digitalWrite(pinsB[i], LOW);
        }
    }
#endif
#if IRRIGATION_PULSE_TIMER
    if (!timer) {
        esp_timer_create_args_t args = {};
        args.callback = [](void *self) { static_cast<GpioValveDriver *>(self)->advance(); };
        args.arg = this;
        args.name = "valvePulse";
        if (esp_timer_create(&args, &timer) != ESP_OK)
            timer = nullptr; // advance() cai no modo bloqueante
    }
#endif
}

void GpioValveDriver::pulse(uint8_t index, bool open)
{
    int8_t pin = open ? pinsA[index] : pinsB[index];
    if (pin < 0) {
        LOG_WARN("Valve %d has no %s pin mapped", index, open ? "open" : "close");
        return;
    }
#if IRRIGATION_PULSE_TIMER
    portENTER_CRITICAL(&valvePulseMux);
    bool start = queue.request(index, open);
    portEXIT_CRITICAL(&valvePulseMux);
    if (start)
        advance();
#elif IRRIGATION_GPIO
    if (queue.request(index, open))
        advance();
#endif
    LOG_INFO("Valve %d pulse queued: %s", index, open ? "OPEN" : "CLOSE");
}

void GpioValveDriver::drive(uint8_t valve, bool open, bool on)
{
    int8_t pin = open ? pinsA[valve] : pinsB[valve];
    if (pin < 0)
        return;
#if IRRIGATION_PULSE_TIMER
    gpio_set_level((gpio_num_t)pin, on ? 1 : 0); // chamado dentro da seção crítica
#ifdef IRRIGATION_BENCH_TRACE
    esp_rom_delay_us(1);
    benchNote(pin, gpio_get_level((gpio_num_t)pin)); // the level the pin really has
#endif
#elif IRRIGATION_GPIO
    digitalWrite(pin, on ? HIGH : LOW);
#else
    (void)on;
#endif
}

void GpioValveDriver::advance()
{
#if IRRIGATION_PULSE_TIMER
    for (;;) {
        portENTER_CRITICAL(&valvePulseMux);
        uint32_t ms = queue.step();
        portEXIT_CRITICAL(&valvePulseMux);
        if (ms == 0 || (timer && esp_timer_start_once(timer, (uint64_t)ms * 1000u) == ESP_OK))
            return;
        delay(ms); // sem timer: nunca deixar a bobina energizada
    }
#elif IRRIGATION_GPIO
    uint32_t ms;
    while ((ms = queue.step()) != 0)
        delay(ms);
#endif
}

void GpioValveDriver::flush()
{
#if IRRIGATION_PULSE_TIMER
    while (queue.busy())
        delay(5);
#endif
}

// Conta quantos GPOs têm pino configurado (pinsGpo[i] >= 0).
static uint8_t countGpos(const IrrigationSettings &s)
{
    uint8_t n = 0;
    for (int i = 0; i < IrrigationSettings::MAX_GPO; i++)
        if (s.pinsGpo[i] >= 0)
            n++;
    return n;
}

void GpioGpoDriver::configure(const IrrigationSettings &s)
{
    memcpy(pins, s.pinsGpo, sizeof(pins));
#if IRRIGATION_GPIO
    for (uint8_t i = 0; i < IrrigationSettings::MAX_GPO; i++) {
        if (pins[i] >= 0) {
            pinMode(pins[i], OUTPUT);
            digitalWrite(pins[i], LOW);
        }
    }
#endif
}

void GpioGpoDriver::set(uint8_t index, bool on)
{
    if (index >= IrrigationSettings::MAX_GPO)
        return;
    int8_t pin = pins[index];
    if (pin < 0)
        return;
#if IRRIGATION_GPIO
    digitalWrite(pin, on ? HIGH : LOW);
#endif
    LOG_INFO("GPO %d %s", index, on ? "ON" : "OFF");
}

#if IRRIGATION_GPIO
// GPIO34..39 do ESP32 clássico não têm pull-up interno: pedir INPUT_PULLUP neles faz o pinMode falhar.
static void configureInput(int8_t pin, bool activeLow)
{
#if defined(ARCH_ESP32)
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pin))
        activeLow = false;
#endif
    pinMode(pin, activeLow ? INPUT_PULLUP : INPUT);
}
#endif

void IrrigationModule::configureInputPins()
{
#if IRRIGATION_GPIO
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
        if (settings.pinsDigitalIn[i] >= 0)
            configureInput(settings.pinsDigitalIn[i], (settings.digitalInActiveLow >> i) & 1);
#endif
}

void IrrigationModule::configureSensorPins()
{
    configureInputPins();
#if IRRIGATION_GPIO
    for (int8_t pin : settings.pinsRemoteLed)
        if (pin >= 0)
            pinMode(pin, OUTPUT);
    for (uint8_t i = 0; i < IrrigationSettings::MAX_SENSORS; i++) {
        const auto &sl = settings.sensores[i];
        if (sl.pino < 0)
            continue;
        if (sl.tipo == 0) {
            // Digital: ativo-baixo usa pull-up interno
            configureInput(sl.pino, sl.flags & 1);
        } else {
            // Analógico
            pinMode(sl.pino, INPUT);
        }
    }
    if (settings.pinTamper >= 0) {
        // bit0 de hwFlags = ativo-baixo: usa pull-up interno
        configureInput(settings.pinTamper, settings.hwFlags & 1);
    }
#endif
}

// ---------------------------------------------------------------------------
// IrrigationUiThread — polls GPIO button at 25 ms, drives LED GPIO.
// Also samples the digital inputs, so it always runs: at the module's 1 Hz tick short presses are lost.
// Without IRRIGATION_GPIO (native tests) GPIO calls are compiled out.
// Defined before the IrrigationModule constructor that calls `new` on it.
// ---------------------------------------------------------------------------

class IrrigationUiThread : public concurrency::OSThread
{
  public:
    IrrigationUiThread(IrrigationModule *m, int8_t btnPin, int8_t ledPin)
        : OSThread("IrrigUi"), module(m), btn(btnPin), ledPin(ledPin)
    {
#ifdef IRRIGATION_BENCH_TRACE
        benchFlush();
        Serial.printf("\nBENCH BOOT %u %u\n", (unsigned)millis(), (unsigned)nodeDB->getNodeNum());
#endif
#if IRRIGATION_GPIO
        if (btn >= 0)
            configureInput(btn, true);
        if (ledPin >= 0)
            pinMode(ledPin, OUTPUT);
#endif
    }

  protected:
    int32_t runOnce() override
    {
#ifdef IRRIGATION_BENCH_TRACE
        benchCommands(module);
#endif
        bool pressed = false;
#if IRRIGATION_GPIO
        if (btn >= 0)
            pressed = (digitalRead(btn) == LOW);
#endif
        auto ev = detector.update(pressed, millis());
        if (ev != ButtonGestureDetector::Event::NONE)
            module->onButtonEvent(ev);
        module->pollInputs();
#if IRRIGATION_GPIO
        if (ledPin >= 0)
            digitalWrite(ledPin, module->ledOnNow() ? HIGH : LOW);
#endif
        return 25; // 25 ms poll — fast enough for debounce (DEBOUNCE_MS=30)
    }

  private:
    IrrigationModule *module;
    int8_t btn, ledPin;
    ButtonGestureDetector detector;
};

IrrigationModule::IrrigationModule()
    : SinglePortModule("irrigation", meshtastic_PortNum_PRIVATE_APP), concurrency::OSThread("Irrigation"),
      settings(loadIrrigationSettingsOrDefault()), valves(driver, settings.numValves),
      gpos(gpoDriver, 0), rateLimiter(settings.cmdRatePerMin)
{
    IrrigationSettings probe;
    safeMode = !loadBootSettings(probe, awaitingSetup); // sem config persistida = modo seguro (spec §5.5)
    provisioned = !safeMode;                            // sem config salva = nó de fábrica → wizard de 1º boot (§6)
    if (safeMode)
        gpos.allOff(); // §5.5 GPOs inativos em modo seguro
    if (awaitingSetup)
        eraseFarmFiles(); // o reset pode ter sido interrompido por queda de energia
    driver.configure(settings);
    gpoDriver.configure(settings);
    gpos.setNumGpos(countGpos(settings));
    configureSensorPins();
    sampler.configure(settings);
    // Boot sempre em estado fechado (spec §5.5): solenoides latching podem ter
    // ficado abertos num reset com válvula acionada. forceCloseAll() pulsa
    // incondicionalmente, sem depender do bit open interno (que está falso
    // em todos os slots recém-criados).
    valves.forceCloseAll();
    if (stagedFileLoad(GW_FARM_PATH, GW_FARM_TMP, farmName, sizeof(farmName)) != sizeof(farmName))
        farmName[0] = '\0';
    farmName[sizeof(farmName) - 1] = '\0';
    // Gateway carrega sua allowlist de estações adotadas na memória (spec §6).
    // Task 6, decisão §5: carrega state do gateway (zones, stations, programs, mirror).
    if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY) {
        loadAllowlist();
        {
            uint8_t buf[FarmLeaveTracker::SERIALIZED_MAX];
            farmLeaves.deserialize(buf, stagedFileLoad(GW_LEAVES_PATH, GW_LEAVES_TMP, buf, sizeof(buf)));
        }
#if IRRIGATION_REMOTE
        {
            uint8_t buf[MqttConfig::SERIALIZED];
            mqttConfig.deserialize(buf, stagedFileLoad(GW_MQTT_PATH, GW_MQTT_TMP, buf, sizeof(buf)));
            mqtt = new MqttGateway(this);
            mqtt->configure(mqttConfig);
        }
#endif
        loadGatewayState();
        loadInterlocks();            // Fase 6b: carrega regras de intertravamento salvas
        loadSensorNames();           // Fase 6b Task 18: carrega nomes de sensores salvos
        {
            uint8_t buf[ZoneUsage::SERIALIZED_MAX];
            gateway.usage.deserialize(buf, stagedFileLoad(GW_USAGE_PATH, GW_USAGE_TMP, buf, sizeof(buf)));
        }
        loadGroups();                // Fase 7a: carrega grupos hidráulicos salvos
        loadLevels();                // controle de nível: carrega regras salvas
        loadWeather();               // config + regras de supressão climática
        loadRemoteButtons();         // Modo Remoto (Task 6): associações botoeira→saída
        gwRebuildLocalInterlocks();  // Fase 6b Task 14b: monta réplicas locais v5 e empurra via epoch
        // Corrige rotas P2P velhas; o próximo heartbeat de cada estação dispara o envio.
        gwRefreshFallbackRoutes(false);

        // Fase 6b Task 16: inicializa o log de auditoria persistente em flash do gateway.
#ifdef FSCom
        {
            concurrency::LockGuard g(spiLock);
            if (FSCom.exists(AUDIT_FLASH_OLD_PATH))
                FSCom.remove(AUDIT_FLASH_OLD_PATH); // formato antigo: libera 256 KB
        }
#endif
        auditFlash.begin();
        flashWriter.attachRing(&auditFlash);
    }
    // Fase 8b: device SERVICO — cofre LittleFS + controlador (§11).
    if ((IrrigationRole)settings.role == IrrigationRole::SERVICO) {
        svcStore = new LittleFsProfileStore(SVC_VAULT_DIR);
        svcStore->ensureDir();
        svc = new ServiceController(*svcStore);
    }
    // Telemetria nativa é redundante com o heartbeat de irrigação; alonga o intervalo
    // em RAM (não persiste) para desocupar airtime. Só quando não configurado pelo usuário.
    {
        IrrigationRole r = (IrrigationRole)settings.role;
        bool irrigRole = (r == IrrigationRole::ESTACAO || r == IrrigationRole::GATEWAY || r == IrrigationRole::REPETIDOR);
        if (irrigRole) {
            const uint32_t kLongIntervalS = 24u * 60u * 60u; // 24 h
            if (moduleConfig.telemetry.device_update_interval == 0 ||
                moduleConfig.telemetry.device_update_interval < kLongIntervalS)
                moduleConfig.telemetry.device_update_interval = kLongIntervalS;
            if (moduleConfig.telemetry.environment_update_interval != 0 &&
                moduleConfig.telemetry.environment_update_interval < kLongIntervalS)
                moduleConfig.telemetry.environment_update_interval = kLongIntervalS;
        }
    }
    // §8.9: carrega o mini-log sobrevivente de reboot e registra o boot.
    loadAuditLog();
    uint32_t savedSeq = 0;
    if (stagedFileLoad(TXSEQ_PATH, TXSEQ_TMP, &savedSeq, sizeof(savedSeq)) != sizeof(savedSeq))
        savedSeq = 0;
    txSeq.begin(savedSeq);
    if (stagedFileLoad(RXSEQ_PATH, RXSEQ_TMP, seqTable.entries(), sizeof(seqTable.entries())) != sizeof(seqTable.entries()))
        seqTable = SeqTable();
    reserveTxSeq();      // antes de start(): fica gravado antes do primeiro envio
    flashWriter.start(); // depois das cargas: até aqui só o loop toca nestes arquivos
    rebootObserver.observe(&notifyReboot);
    deepSleepObserver.observe(&notifyDeepSleep);
    auditEvent(AuditOrigin::SISTEMA, AuditAction::REBOOT, /*target=*/0, AuditResult::OK);
    if (safeMode)
        auditEvent(AuditOrigin::SISTEMA, AuditAction::SAFE_MODE_IN, 0, AuditResult::OK);
    // §8.9: grava o registro de boot já — sem esperar o debounce de 60 s (útil p/ diagnosticar reboot loops).
    saveAuditLog();
    auditDirty = false;
    lastAuditSaveMs = millis();
    LOG_INFO("IrrigationModule role=%d valves=%d gateway=0x%08x epoch=%u safe=%d", settings.role, settings.numValves,
             settings.boundGateway, settings.configEpoch, (int)safeMode);
    // The class is defined later in this translation unit; new'd here so it owns its own lifetime.
    new IrrigationUiThread(this, settings.pinBtn, settings.pinLed);
    // Janela de acesso (spec 2026-08-11): TODO papel abre a janela Portal AP + BLE no
    // boot por um prazo determinado (PortalSession::PORTAL_TIMEOUT_MS); ela fecha por
    // inatividade e reabre a cada reboot. Sem isto, um gateway/serviço provisionado numa
    // placa sem botão (ex.: XIAO S3, pinBtn<0) ficava inalcançável pós-provisionamento.
    // O teardown de BLE na borda de fechamento segue restrito ao regime elegível
    // (estação/repetidor), via AccessWindowPolicy no runOnce.
    // Janela BLE sob demanda: consome a flag RTC no boot. Se ativa, NAO abre o portal
    // (sem WiFi) e o BLE nao e derrubado no runOnce -> device vira no Meshtastic BLE.
    {
        uint8_t reqMin = 0;
#ifdef FSCom
        concurrency::LockGuard g(spiLock);
        auto bwf = FSCom.open(BLE_WINDOW_PATH, FILE_O_READ);
        if (bwf) {
            bwf.read(&reqMin, 1);
            bwf.close();
            FSCom.remove(BLE_WINDOW_PATH); // consumo único: apaga ao ler (fail-safe)
        }
#endif
        bleWindowActive = (reqMin == 5 || reqMin == 10 || reqMin == 15);
        if (bleWindowActive)
            bleWindowDeadlineMs = millis() + (uint32_t)reqMin * 60000u;
    }
    if (!bleWindowActive)
        portal.requestOpen(millis());
}

bool IrrigationModule::wantPacket(const meshtastic_MeshPacket *p)
{
    if ((IrrigationRole)settings.role == IrrigationRole::REPETIDOR)
        return false; // repetidor só retransmite (spec §3.1)
    return p->decoded.portnum == ourPortNum;
}

bool IrrigationModule::senderAuthorized(uint32_t from, uint16_t flags) const
{
    // Predicado puro (§4.2, §11.5): marca de serviço OU não-vinculado OU vínculo com o remetente.
    // Sem vínculo gravado, qualquer nó do canal comanda (posse da PSK = autoridade, spec §4.2);
    // FLAG_FROM_SERVICE dispensa o vínculo para o nó de serviço (spec §11.5).
    return IrrigationProto::senderAuthorizedBy(flags, from, settings.boundGateway);
}

// Chave da fazenda, ou nullptr enquanto o nó não tem uma (de fábrica, antes de parear).
static const uint8_t (*farmKey())[FARM_KEY_LEN]
{
    const auto &psk = channels.getPrimary().psk;
    return psk.size == FARM_KEY_LEN ? &psk.bytes : nullptr;
}

ProcessMessage IrrigationModule::handleReceived(const meshtastic_MeshPacket &received)
{
    if (factoryResetDone)
        return ProcessMessage::STOP; // à espera do reboot: nada pode abrir saída nem regravar o que foi apagado
    meshtastic_MeshPacket mp = received; // cópia: os tratadores recebem o conteúdo sem a assinatura
    auto &d = mp.decoded;
    Header h;
    if (!decodeHeader(d.payload.bytes, d.payload.size, h)) {
        LOG_WARN("Irrigation: runt packet from 0x%08x", mp.from);
        return ProcessMessage::STOP;
    }
    if (h.version != VERSION) {
        LOG_WARN("Irrigation: protocol version %d != %d from 0x%08x", h.version, VERSION, mp.from);
        // NACK somente para pacotes diretos (não broadcast) e dentro do rate-limit
        // para evitar amplificação de NACKs em versões incompatíveis na rede.
        if (isToUs(&mp) && probeLimiter.allow(millis()))
            sendAck(mp.from, h.seq, ACK_NACK, REASON_BAD_VERSION);
        return ProcessMessage::STOP;
    }
    // Antes de qualquer efeito: um quadro alterado não pode mexer em saída nem no seq guardado do remetente.
    const auto *key = farmKey();
    if (key && isSignedType(h.type)) {
        const size_t len = checkAuthTag(d.payload.bytes, d.payload.size, *key, mp.from, mp.to);
        if (!len) {
            LOG_WARN("Irrigation: bad signature, type %d from 0x%08x dropped", h.type, mp.from);
            return ProcessMessage::STOP;
        }
        d.payload.size = (uint16_t)len;
    }

    // A fechar tudo para reiniciar: só interessa o que confirma o fechamento.
    if (restartSeq.active() && h.type != MSG_ACK && h.type != MSG_HEARTBEAT) {
        // Recusa explícita: sem resposta, a estação do botão mandaria o ABRIR direto à outra (fallback P2P).
        const bool command = h.type == MSG_REMOTE_TRIGGER || h.type == MSG_REMOTE_CMD || h.type == MSG_CMD_VALVULA ||
                             h.type == MSG_CMD_GPO;
        if (command && isToUs(&mp))
            sendAck(mp.from, h.seq, ACK_NACK, REASON_SAFE_MODE);
        return ProcessMessage::STOP;
    }

    // Track liveness of the bound gateway for NO_GATEWAY LED heuristic (spec §8.7).
    if (settings.boundGateway != 0 && mp.from == settings.boundGateway) {
        lastGatewayRxMs = millis();
        noteGatewayLink((int8_t)(mp.rx_snr * 4), (int16_t)mp.rx_rssi);
    }

    const uint32_t seqBefore = seqTable.lastSeq(mp.from);
    switch (h.type) {
    case MSG_CMD_VALVULA:
        handleCmdValvula(mp, h);
        break;
    case MSG_CMD_GPO:
        handleCmdGpo(mp, h);
        break;
    case MSG_SET_CONFIG:
        // Task 6, decisão §3: role split — GATEWAY recebe SET_CONFIG como resposta de GET_CONFIG.
        // Fase 8c: SERVICO recebe SET_CONFIG como resposta do próprio GET_CONFIG (leitura de nó), sem aplicar em si.
        if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY)
            handleGwSetConfig(mp, h);
        else if ((IrrigationRole)settings.role == IrrigationRole::SERVICO)
            handleSvcSetConfigReply(mp, h);
        else
            handleSetConfig(mp, h);
        break;
    case MSG_GET_CONFIG:
        handleGetConfig(mp, h);
        break;
    case MSG_PAIR_ANNOUNCE:
        handlePairAnnounce(mp, h);
        break;
    case MSG_PAIR_GRANT:
        handlePairGrant(mp, h);
        break;
    case MSG_RESYNC_SEQ:
        handleResyncSeq(mp, h);
        break;
    case MSG_PING_SURVEY:
        handlePingSurvey(mp, h);
        break;
    case MSG_ACK:
        // Task 6, decisão §3: gateway trata ACKs das estações.
        if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY)
            handleGwAck(mp, h);
        else {
            // Estação: trata ACK de comando direto P2P (fallback) para acionar LED de confirmação.
            IrrigationProto::Ack ack;
            if (decodeAck(mp.decoded.payload.bytes, mp.decoded.payload.size, ack)) {
                // Resposta do gateway ao gatilho: executado ou recusado, ele assumiu e o comando direto não sai.
                const uint8_t input = settings.boundGateway != 0 && mp.from == settings.boundGateway
                                          ? _fallback.answer(ack.ackedSeq)
                                          : RemoteFallbackTracker::NONE;
                if (input != RemoteFallbackTracker::NONE) {
                    if (ack.status == ACK_OK)
                        _inputAccepted |= (uint8_t)(1u << input);
                    beginCmdFeedback(ack.status == ACK_OK ? LedPatternController::Mode::CMD_OK
                                                          : LedPatternController::Mode::CMD_FAIL);
                }
                for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++) {
                    if (_pendingDirect[i].armed && _pendingDirect[i].seq == ack.ackedSeq) {
                        bool ok = (ack.status == IrrigationProto::ACK_OK);
                        if (ok)
                            _inputAccepted |= (uint8_t)(1u << i);
                        // Feedback de comando no LED de status: ACK do fallback P2P.
                        beginCmdFeedback(ok ? LedPatternController::Mode::CMD_OK : LedPatternController::Mode::CMD_FAIL);
                        _pendingDirect[i].armed = false;
                    }
                }
            } else {
                LOG_DEBUG("Irrigation: ACK from 0x%08x ignored (role=%d)", mp.from, settings.role);
            }
        }
        break;
    case MSG_HEARTBEAT:
        // Task 6, decisão §3: gateway trata HBs das estações.
        if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY)
            handleGwHeartbeat(mp, h);
        else
            LOG_DEBUG("Irrigation: HB from 0x%08x ignored (role=%d)", mp.from, settings.role);
        break;
    case MSG_EVENTO:
        if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY)
            handleGwEvento(mp, h);
        else
            LOG_DEBUG("Irrigation: EVENTO from 0x%08x ignored (role=%d)", mp.from, settings.role);
        break;
    case MSG_REMOTE_CMD:
        if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY)
            handleRemoteCmd(mp, h);
        else
            LOG_DEBUG("Irrigation: REMOTE_CMD from 0x%08x ignored (role=%d)", mp.from, settings.role);
        break;
    case MSG_REMOTE_TRIGGER:
        if (settings.role == (uint8_t)IrrigationRole::GATEWAY)
            handleRemoteTrigger(mp, h);
        else
            LOG_DEBUG("Irrigation: REMOTE_TRIGGER from 0x%08x ignored (role=%d)", mp.from, settings.role);
        break;
    case MSG_REMOTE_LED:
        handleRemoteLed(mp, h);
        break;
    case MSG_FARM_LEAVE:
        handleFarmLeave(mp);
        break;
    case MSG_STATION_NAME:
        handleStationName(mp, h);
        break;
    case MSG_CMD_MAINT:
        // Estação recebe janela de manutenção do tamper enviada pelo gateway (Fase 6b Task 15).
        if ((IrrigationRole)settings.role == IrrigationRole::ESTACAO)
            handleCmdMaint(mp, h);
        else
            LOG_DEBUG("Irrigation: CMD_MAINT from 0x%08x ignored (role=%d)", mp.from, settings.role);
        break;
    default:
        LOG_DEBUG("Irrigation: unhandled type %d from 0x%08x", h.type, mp.from);
        break;
    }
    const bool drives = h.type == MSG_CMD_VALVULA || h.type == MSG_CMD_GPO || h.type == MSG_CMD_MAINT ||
                        h.type == MSG_REMOTE_CMD || h.type == MSG_REMOTE_TRIGGER;
    if (drives && seqTable.lastSeq(mp.from) != seqBefore)
        saveSeqTable();
    return ProcessMessage::STOP;
}

void IrrigationModule::handleCmdValvula(const meshtastic_MeshPacket &mp, const Header &h)
{
    if (!senderAuthorized(mp.from, h.flags)) {
        LOG_WARN("Irrigation: unauthorized cmd from 0x%08x", mp.from);
        sendAck(mp.from, h.seq, ACK_NACK, REASON_UNAUTHORIZED);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_UNAUTHORIZED, AuditResult::NACK, mp.from, h.seq);
        return;
    }
    // Retransmissões legítimas devem usar seq novo; seq repetido = replay ou bug
    // no gateway. Comandos limitados por rate-limit consomem o seq intencionalmente.
    if (!seqTable.checkAndUpdate(mp.from, h.seq)) {
        LOG_WARN("Irrigation: replayed seq %u from 0x%08x", h.seq, mp.from);
        return; // replay: descarta em silêncio, não ACKa
    }

    CmdValvula cmd;
    if (!decodeCmdValvula(mp.decoded.payload.bytes, mp.decoded.payload.size, cmd)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_BAD_PAYLOAD);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_BAD_PAYLOAD, AuditResult::NACK, mp.from, h.seq);
        return;
    }

    // P2P fallback: TOGGLE resolvido no alvo — inverte a saída local.
    if (cmd.action == IrrigationProto::ACTION_TOGGLE)
        cmd.action = remoteToggleAction(valves.isOpen(cmd.valveId));

    if (!rateLimiter.allowCommand(cmd.action, millis())) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_RATE_LIMIT);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_RATE_LIMIT, AuditResult::NACK, mp.from, h.seq);
        return;
    }

    if (safeMode && cmd.action == 1) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_SAFE_MODE);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_SAFE_MODE, AuditResult::NACK, mp.from, h.seq);
        return;
    }

    // Nó de serviço e fallback P2P também chegam aqui: ligar bomba de grupo é só do gateway vinculado.
    if (cmd.action == 1 && refuseOwnOutputOpen(0, cmd.valveId, mp.from, AuditOrigin::PAINEL, h.seq)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_INTERLOCKED);
        return;
    }

    ValveController::Result r;
    if (cmd.action == 1)
        r = valves.open(cmd.valveId, cmd.durationS, settings.maxOpenConfigS, millis());
    else
        r = valves.close(cmd.valveId);

    uint8_t reason = REASON_NONE;
    switch (r) {
    case ValveController::Result::OK:
        break;
    case ValveController::Result::INVALID_ID:
    case ValveController::Result::ZERO_DURATION:
        reason = REASON_INVALID_ID;
        break;
    case ValveController::Result::BATTERY_LOW:
        reason = REASON_BATTERY_LOW;
        break;
    case ValveController::Result::BLOCKED:
        reason = REASON_INTERLOCKED;
        break;
    }
    bool cmdOk = (reason == REASON_NONE);
    sendAck(mp.from, h.seq, cmdOk ? ACK_OK : ACK_NACK, reason);
    // §8.9: audita comando de válvula recebido por rádio.
    auditEvent(AuditOrigin::PAINEL, cmd.action == 1 ? AuditAction::ABRIR : AuditAction::FECHAR,
               cmd.valveId, cmdOk ? AuditResult::OK : AuditResult::NACK, mp.from, h.seq);
}

void IrrigationModule::handleCmdGpo(const meshtastic_MeshPacket &mp, const Header &h)
{
    // Apenas remetentes autorizados podem acionar GPOs (§4.2).
    if (!senderAuthorized(mp.from, h.flags)) {
        LOG_WARN("Irrigation: GPO cmd não autorizado de 0x%08x", mp.from);
        sendAck(mp.from, h.seq, ACK_NACK, REASON_UNAUTHORIZED);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_UNAUTHORIZED, AuditResult::NACK, mp.from, h.seq);
        return;
    }
    // Seq repetido = replay ou bug no gateway — descarta em silêncio.
    if (!seqTable.checkAndUpdate(mp.from, h.seq)) {
        LOG_WARN("Irrigation: GPO seq repetido %u de 0x%08x", h.seq, mp.from);
        return;
    }

    CmdGpo cmd;
    if (!decodeCmdGpo(mp.decoded.payload.bytes, mp.decoded.payload.size, cmd)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_BAD_PAYLOAD);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_BAD_PAYLOAD, AuditResult::NACK, mp.from, h.seq);
        return;
    }

    if (cmd.action == IrrigationProto::ACTION_TOGGLE)
        cmd.action = remoteToggleAction(gpos.isOn(cmd.gpoId));

    if (!rateLimiter.allowCommand(cmd.action, millis())) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_RATE_LIMIT);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_RATE_LIMIT, AuditResult::NACK, mp.from, h.seq);
        return;
    }

    // Modo seguro: bloqueia ativação de saídas (§5.5). Desligar continua permitido.
    if (safeMode && cmd.action == 1) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_SAFE_MODE);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_SAFE_MODE, AuditResult::NACK, mp.from, h.seq);
        return;
    }

    if (cmd.action != 0 && refuseOwnOutputOpen(1, cmd.gpoId, mp.from, AuditOrigin::PAINEL, h.seq)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_INTERLOCKED);
        return;
    }

    GpoController::Result r = gpos.command(cmd.gpoId, cmd.action, remoteGpoDuration(cmd.action, cmd.durationS), millis());

    uint8_t reason = REASON_NONE;
    if (r == GpoController::Result::INVALID_ID)
        reason = REASON_INVALID_ID;
    else if (r == GpoController::Result::BLOCKED)
        reason = REASON_INTERLOCKED;
    bool cmdOk = (reason == REASON_NONE);
    sendAck(mp.from, h.seq, cmdOk ? ACK_OK : ACK_NACK, reason);
    // §8.9: audita comando GPO recebido por rádio.
    auditEvent(AuditOrigin::PAINEL, cmd.action == 1 ? AuditAction::GPO_ON : AuditAction::GPO_OFF,
               cmd.gpoId, cmdOk ? AuditResult::OK : AuditResult::NACK, mp.from, h.seq);
}

void IrrigationModule::handleCmdMaint(const meshtastic_MeshPacket &mp, const Header &h)
{
    // Apenas o gateway vinculado pode abrir janela de manutenção (mesma regra dos outros comandos).
    if (!senderAuthorized(mp.from, h.flags)) {
        LOG_WARN("Irrigation: CMD_MAINT não autorizado de 0x%08x", mp.from);
        sendAck(mp.from, h.seq, ACK_NACK, REASON_UNAUTHORIZED);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_UNAUTHORIZED, AuditResult::NACK, mp.from, h.seq);
        return;
    }
    // Anti-replay: seq repetido descartado em silêncio.
    if (!seqTable.checkAndUpdate(mp.from, h.seq)) {
        LOG_WARN("Irrigation: CMD_MAINT seq repetido %u de 0x%08x", h.seq, mp.from);
        return;
    }
    CmdMaint cmd;
    if (!decodeCmdMaint(mp.decoded.payload.bytes, mp.decoded.payload.size, cmd)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_BAD_PAYLOAD);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_BAD_PAYLOAD, AuditResult::NACK, mp.from, h.seq);
        return;
    }
    setTamperMaintWindow(cmd.durationMin);
    LOG_INFO("Irrigation: janela de manutenção do tamper = %u min (por 0x%08x)", cmd.durationMin, mp.from);
    sendAck(mp.from, h.seq, ACK_OK, REASON_NONE);
    // §8.9: audita abertura/fechamento de janela de manutenção (ação TAMPER + origem PAINEL).
    auditEvent(AuditOrigin::PAINEL, AuditAction::TAMPER, cmd.durationMin > 0 ? 1 : 0, AuditResult::OK, mp.from, h.seq);
}

meshtastic_MeshPacket *IrrigationModule::newPacket(NodeNum to)
{
    meshtastic_MeshPacket *p = allocDataPacket();
    if (!p) {
        LOG_WARN("Irrigation: packet pool exhausted, message to 0x%08x not sent", to);
        return nullptr;
    }
    p->to = to;
    return p;
}

void IrrigationModule::sendAck(uint32_t to, uint32_t ackedSeq, uint8_t status, uint8_t reason)
{
    Ack ack = {};
    ack.ackedSeq = ackedSeq;
    ack.status = status;
    ack.reason = reason;
    ack.valveStates = valves.stateBitmap();
    ack.gpoStates = gpos.states();
    ack.vbatCentiV = batteryCentiV();
    ack.configEpoch = settings.configEpoch;

    meshtastic_MeshPacket *p = newPacket(to);
    if (!p)
        return;
    p->decoded.payload.size = encodeAck(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, ack);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return;
    }
    txPacket(p);
}

void IrrigationModule::handleResyncSeq(const meshtastic_MeshPacket &mp, const Header &h)
{
    (void)h;
    ResyncSeq req;
    if (!decodeResyncSeq(mp.decoded.payload.bytes, mp.decoded.payload.size, req))
        return;
    if (req.kind != 0) { // REPLY: device SERVICO retoma sua numeração em lastSeq+1 (§11.5 requester)
        if (svc) {
            char cid[32];
            if (svc->getVault().activeId(cid, sizeof cid))
                svc->onResyncReply(cid, mp.from, req.lastSeq);
        }
        return;
    }
    // Query read-only: NÃO passa pelo gate anti-replay (§11.5 — o remetente pode ter contador defasado).
    if (!probeLimiter.allow(millis()))
        return;
    ResyncSeq reply = {};
    reply.kind = 1;
    reply.lastSeq = seqTable.lastSeq(mp.from);

    meshtastic_MeshPacket *p = newPacket(mp.from);
    if (!p)
        return;
    p->decoded.payload.size =
        (uint16_t)encodeResyncSeq(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, reply);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return;
    }
    txPacket(p);
}

void IrrigationModule::handlePingSurvey(const meshtastic_MeshPacket &mp, const Header &h)
{
    (void)h;
    PingSurvey req;
    if (!decodePingSurvey(mp.decoded.payload.bytes, mp.decoded.payload.size, req))
        return;
    if (req.kind == 2) { // BEACON — site survey §8.5: gateway loga, ninguém responde
        if (gwIsGateway()) {
            SurveyPoint sp{};
            sp.node = mp.from;
            sp.role = req.role;
            sp.vbatCentiV = req.vbatCentiV;
            sp.fwVersion = req.fwVersion;
            sp.latE7 = req.latE7;
            sp.lonE7 = req.lonE7;
            sp.hasCoord = (req.latE7 != 0 || req.lonE7 != 0);
            sp.snrQuarterDb = (int8_t)(mp.rx_snr * 4);
            sp.rssiDbm = (int16_t)mp.rx_rssi;
            sp.uptimeS = millis() / 1000;
            surveyLog.add(sp);
        }
        return;
    }
    if (req.kind != 0) { // REPLY: coletado pelo prober do device SERVICO (§11.4)
        if (svc) {
            ScanEntry e{};
            e.node = mp.from;
            e.role = req.role;
            e.epoch = req.configEpoch;
            e.vbatCentiV = req.vbatCentiV;
            e.fwVersion = req.fwVersion;
            e.lat = req.latE7;
            e.lon = req.lonE7;
            e.snrQuarterDb = (int8_t)(mp.rx_snr * 4);
            svc->onSurveyReply(e);
        }
        return;
    }
    // Sonda broadcast, resposta só nodeinfo: isenta de auth/seq, mas rate-limited p/ proteger airtime.
    if (!probeLimiter.allow(millis()))
        return;
    PingSurvey reply = {};
    reply.kind = 1;
    reply.role = settings.role;
    reply.configEpoch = settings.configEpoch;
    reply.vbatCentiV = batteryCentiV();
    reply.fwVersion = APP_FW_VERSION;
    reply.latE7 = settings.latE7;
    reply.lonE7 = settings.lonE7;

    meshtastic_MeshPacket *p = newPacket(mp.from);
    if (!p)
        return;
    p->decoded.payload.size =
        (uint16_t)encodePingSurvey(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, reply);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return;
    }
    txPacket(p);
}

bool IrrigationModule::txPacket(meshtastic_MeshPacket *p)
{
    // Tipo IrrigationProto vive em payload.bytes[1] (Header.type). arg do evento em bytes[8..].
    uint8_t type = p->decoded.payload.size > 1 ? p->decoded.payload.bytes[1] : 0;
    bool crit = false;
    if (type == IrrigationProto::MSG_EVENTO && p->decoded.payload.size > IrrigationProto::HEADER_LEN)
        crit = IrrigationAirtime::isCriticalEvent(p->decoded.payload.bytes[IrrigationProto::HEADER_LEN]);

    p->priority = (meshtastic_MeshPacket_Priority)IrrigationAirtime::priorityForType(type, crit);

    if (IrrigationAirtime::isGatedType(type) && airTime && !airTime->isTxAllowedChannelUtil(/*polite=*/true)) {
        LOG_DEBUG("Irrigation tx gated (type=%u, chUtil high)", type);
        packetPool.release(p);
        return false;
    }
    const auto *key = farmKey();
    if (key && IrrigationProto::isSignedType(type)) {
        auto &pl = p->decoded.payload;
        const size_t len = appendAuthTag(pl.bytes, pl.size, sizeof(pl.bytes), *key, nodeDB->getNodeNum(), p->to);
        if (!len) {
            LOG_ERROR("Irrigation: no room to sign type %u, not sent", type);
            packetPool.release(p);
            return false;
        }
        pl.size = (uint16_t)len;
    }
    service->sendToMesh(p, RX_SRC_LOCAL, false);
    return true;
}

bool IrrigationModule::sendHeartbeat()
{
    Heartbeat hb = {};
    hb.valveStates = valves.stateBitmap();
    hb.gpoStates = gpos.states();
    hb.vbatCentiV = batteryCentiV();
    hb.configEpoch = settings.configEpoch;
    hb.snrQuarterDb = linkSnrQ;
    hb.rssi = linkRssi;
    hb.rebootCount = (uint16_t)myNodeInfo.reboot_count;
    hb.flags = safeMode ? HB_FLAG_SAFE_MODE : 0;
    if (tamperActive)
        hb.flags |= HB_FLAG_TAMPER;
    IrrigationProto::SensorReading rs[IrrigationSettings::MAX_SENSORS];
    hb.sensorCount = (uint8_t)sampler.readings(rs);
    for (uint8_t i = 0; i < hb.sensorCount; i++)
        hb.sensors[i] = rs[i];
    // Task 8: relata a config de entrada ao gateway (digitalInMode[]+polaridade) p/ o grid agregado da UI.
    hb.inputCount = IrrigationSettings::MAX_DIGITAL_IN;
    hb.digitalInActiveLow = settings.digitalInActiveLow;
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN && i < IrrigationProto::HB_MAX_INPUTS; i++)
        hb.digitalInMode[i] = (uint8_t)settings.digitalInMode[i];
    reportedInputs(hb.inputKnown, hb.inputActive);

    meshtastic_MeshPacket *p = newPacket(settings.boundGateway ? settings.boundGateway : NODENUM_BROADCAST);
    if (!p)
        return false; // sem noteReported(): a mudança de sensor segue pendente
    p->decoded.payload.size = encodeHeartbeat(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, hb);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return false;
    }
    if (!txPacket(p))
        return false; // canal cheio: nada foi reportado
    sampler.noteReported(millis());
    _inputReported = hb.inputActive;
    _inputReportedKnown = hb.inputKnown;
    LOG_DEBUG("Irrigation heartbeat sent, valves=0x%x vbat=%u cV", hb.valveStates, hb.vbatCentiV);
    return true;
}

void IrrigationModule::reportedInputs(uint8_t &known, uint8_t &active) const
{
    known = active = 0;
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++) {
        if (settings.pinsDigitalIn[i] < 0 || settings.digitalInMode[i] != InputMode::REPORT ||
            _inputPolicy[i].mode() != InputMode::REPORT || !_inputPolicy[i].known())
            continue;
        known |= (uint8_t)(1u << i);
        if (_inputPolicy[i].active())
            active |= (uint8_t)(1u << i);
    }
}

// Boia que mudou não espera o próximo heartbeat; no mínimo 30 s entre avisos, como nos sensores.
bool IrrigationModule::inputReportDue() const
{
    uint8_t known, active;
    reportedInputs(known, active);
    return (known != _inputReportedKnown || active != _inputReported) &&
           Throttle::hasElapsed(lastHeartbeatMs, SensorSampler::EARLY_HB_MIN_INTERVAL_MS);
}

void IrrigationModule::requestSettledHeartbeat()
{
    bootHeartbeatPending = true;
    hbRetry.hold(millis(), HB_SETTLE_MS);
}

uint16_t IrrigationModule::batteryCentiV() const
{
#ifdef IRRIGATION_SIM
    return irrigationSim::batteryCentiV();
#endif
    if (powerStatus && powerStatus->getHasBattery())
        return powerStatus->getBatteryVoltageMv() / 10;
    return 0;
}

void IrrigationModule::setTamperMaintWindow(uint16_t minutes)
{
    tamperMaintSinceMs = millis();
    tamperMaintMs = (uint32_t)minutes * 60000u; // 0 = fecha a janela
}

void IrrigationModule::tickTamper(uint32_t nowMs)
{
    if (tamperMaintMs != 0 && Throttle::hasElapsed(tamperMaintSinceMs, tamperMaintMs))
        tamperMaintMs = 0;
    if (settings.pinTamper < 0)
        return;
    bool raw = sensorReader.readLevel(settings.pinTamper);
    // Aplica polaridade: ativo-baixo inverte o sinal
    bool ativo = (settings.hwFlags & 1) ? !raw : raw;

    // Debounce de 200 ms fixo (§8.12)
    static constexpr uint32_t TAMPER_DEBOUNCE_MS = 200;

    if (!tamperInit) {
        // Primeira amostra: inicializa estado sem emitir evento
        tamperRawLast = ativo;
        tamperRawSinceMs = nowMs;
        tamperActive = ativo;
        tamperInit = true;
        return;
    }

    if (ativo != tamperRawLast) {
        // Mudança de nível: reinicia janela de debounce
        tamperRawLast = ativo;
        tamperRawSinceMs = nowMs;
        return;
    }

    // Nível estável — verifica se já passou o debounce e se mudou o estado confirmado
    if (ativo == tamperActive)
        return; // sem mudança
    if ((nowMs - tamperRawSinceMs) < TAMPER_DEBOUNCE_MS)
        return; // ainda dentro da janela

    bool novoEstado = ativo;
    tamperActive = novoEstado;
    // §8.9: tamper sempre auditado (mesmo quando EVENTO suprimido pela janela do portal ou manutenção — §8.12).
    auditEvent(AuditOrigin::SISTEMA, AuditAction::TAMPER, tamperActive ? 1 : 0, AuditResult::OK);
    // Portal aberto OU janela de manutenção ativa suprimem o EVENTO (§8.12); estado segue no heartbeat.
    bool suprimido = portal.apShouldBeUp() || tamperMaintMs != 0;
    // O gateway é o destino do evento: difundi-lo pela malha não avisaria ninguém.
    if (!suprimido && !gwIsGateway())
        sendEvento(IrrigationProto::EV_TAMPER, tamperActive ? 1 : 0);
}

void IrrigationModule::resetTamperState()
{
    // Config nova pode trocar o pino/polaridade do tamper: reinicia o debounce
    // para que a primeira amostra inicialize sem disparar EV_TAMPER espúrio.
    tamperActive = false;
    tamperRawLast = false;
    tamperRawSinceMs = 0;
    tamperInit = false;
}

// Monta a config remota mesclada: identidade preservada, limites saneados.
IrrigationSettings IrrigationModule::mergeRemoteConfig(const IrrigationSettings &fresh, uint32_t newEpoch) const
{
    IrrigationSettings m = fresh;
    // role e boundGateway são identidade/credencial: config remota não toca (§5.5/§6)
    m.role = settings.role;
    m.boundGateway = settings.boundGateway;
    m.configEpoch = newEpoch;
    keepLocalCoords(m, settings);
    if (m.pulseMs > 1000)
        m.pulseMs = 1000;
    if (m.cmdRatePerMin == 0)
        m.cmdRatePerMin = 1; // 0 trancaria até o próprio SET_CONFIG de recuperação
    if (m.hbMinutes == 0)
        m.hbMinutes = 1;
    if (m.numValves > IrrigationSettings::MAX_VALVES)
        m.numValves = IrrigationSettings::MAX_VALVES;
    return m;
}

void IrrigationModule::activateSettings(const IrrigationSettings &merged)
{
    const bool rewired = outputWiringChanged(settings, merged);
    if (rewired) {
        // Desliga tudo ANTES de trocar o pin map: os comandos saem nos pinos antigos.
        valves.forceCloseAll();
        gpos.allOff();
    } else {
        // Saída que passou a ser bomba de grupo e está ligada à mão: o motor de grupos não sabe dela.
        const uint8_t newValvePumps = groupPumpMask(merged, 0) & ~groupPumpMask(settings, 0);
        const uint8_t newGpoPumps = groupPumpMask(merged, 1) & ~groupPumpMask(settings, 1);
        for (uint8_t i = 0; i < IrrigationSettings::MAX_VALVES; i++)
            if (((newValvePumps >> i) & 1u) && valves.isOpen(i))
                valves.close(i);
        for (uint8_t i = 0; i < IrrigationSettings::MAX_GPO; i++)
            if (((newGpoPumps >> i) & 1u) && gpos.isOn(i))
                gpos.command(i, 0, 0, millis());
    }
    carryLocalLatches(settings.localInterlocks, merged.localInterlocks, localInterlockLatch);
    settings = merged;
    if (settings.numValves == 0)
        LOG_WARN("Irrigation: config sets zero valves");
    if (rewired) {
        driver.configure(settings);
        valves.setNumValves(settings.numValves);
        gpoDriver.configure(settings);
        gpos.setNumGpos(countGpos(settings));
    }
    configureSensorPins();
    sampler.configure(settings);
    resetTamperState();
    rateLimiter = RateLimiter(settings.cmdRatePerMin);
}

void IrrigationModule::handleSetConfig(const meshtastic_MeshPacket &mp, const Header &h)
{
    if (!senderAuthorized(mp.from, h.flags)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_UNAUTHORIZED);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_UNAUTHORIZED, AuditResult::NACK, mp.from, h.seq);
        return;
    }
    if (awaitingSetup) { // o gateway antigo, se ainda estiver na mesma rede, devolveria ao nó a config apagada
        LOG_WARN("Irrigation: config from 0x%08x ignored until setup", mp.from);
        return;
    }
    if (!seqTable.checkAndUpdate(mp.from, h.seq)) {
        LOG_WARN("Irrigation: replayed config seq %u from 0x%08x", h.seq, mp.from);
        return; // replay silencioso: sem NACK, sem auditoria
    }
    if (!configLimiter.allow(millis())) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_RATE_LIMIT);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_RATE_LIMIT, AuditResult::NACK, mp.from, h.seq);
        return;
    }

    SetConfig sc;
    if (!decodeSetConfig(mp.decoded.payload.bytes, mp.decoded.payload.size, sc)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_BAD_PAYLOAD);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_BAD_PAYLOAD, AuditResult::NACK, mp.from, h.seq);
        return;
    }

    auto r = reasm.add(mp.from, sc.epoch, sc.crc, sc.totalLen, sc.fragIndex, sc.fragCount, sc.frag, sc.fragLen, millis());
    switch (r) {
    case FragmentReassembler::Add::ACCEPTED:
        return; // fragmento intermediário: sem ACK (ACK = commit, §5.5)
    case FragmentReassembler::Add::TOO_BIG:
        sendAck(mp.from, h.seq, ACK_NACK, REASON_CONFIG_TOO_BIG);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_CONFIG_TOO_BIG, AuditResult::NACK, mp.from, h.seq);
        return;
    case FragmentReassembler::Add::INVALID:
        sendAck(mp.from, h.seq, ACK_NACK, REASON_FRAG_INVALID);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_FRAG_INVALID, AuditResult::NACK, mp.from, h.seq);
        return;
    case FragmentReassembler::Add::BAD_CRC:
        sendAck(mp.from, h.seq, ACK_NACK, REASON_BAD_CRC);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_BAD_CRC, AuditResult::NACK, mp.from, h.seq);
        return;
    case FragmentReassembler::Add::COMPLETE:
        break;
    }

    IrrigationSettings fresh;
    if (!migrateIrrigationSettings(reasm.blob(), reasm.blobLen(), fresh)) {
        reasm.reset();
        sendAck(mp.from, h.seq, ACK_NACK, REASON_BAD_PAYLOAD);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_BAD_PAYLOAD, AuditResult::NACK, mp.from, h.seq);
        return;
    }
    uint32_t newEpoch = reasm.epoch();
    reasm.reset();
    if (mp.from == settings.boundGateway && newEpoch < settings.configEpoch) {
        // Saiu do gateway antes de ele saber da mudança feita aqui: aplicar a desfaria. O ACK leva o epoch atual, e o
        // gateway adota esta config.
        LOG_INFO("Irrigation: config epoch=%u is older than ours (%u), kept", newEpoch, settings.configEpoch);
        sendAck(mp.from, h.seq, ACK_OK, REASON_NONE);
        return;
    }

    IrrigationSettings merged = mergeRemoteConfig(fresh, newEpoch);
    if (settings.boundGateway != 0 && mp.from != settings.boundGateway) // só o gateway diz quais saídas são bomba
        setGroupPumpMasks(merged, groupPumpMask(settings, 0), groupPumpMask(settings, 1));
    if (!saveIrrigationSettings(merged)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_COMMIT_FAIL);
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, REASON_COMMIT_FAIL, AuditResult::NACK, mp.from, h.seq);
        return;
    }
    activateSettings(merged);
    requestSettledHeartbeat(); // sem isto, a boia que mudar agora só seria relatada no próximo heartbeat periódico
    bool wasSafe = safeMode;
    safeMode = false;
    LOG_INFO("Irrigation: config applied epoch=%u from 0x%08x", newEpoch, mp.from);
    sendAck(mp.from, h.seq, ACK_OK, REASON_NONE);
    // §8.9: audita adoção de epoch de configuração.
    auditEvent(AuditOrigin::PAINEL, AuditAction::CONFIG_EPOCH, 0, AuditResult::OK, mp.from, h.seq);
    if (wasSafe)
        auditEvent(AuditOrigin::SISTEMA, AuditAction::SAFE_MODE_OUT, 0, AuditResult::OK);
}

void IrrigationModule::handleGetConfig(const meshtastic_MeshPacket &mp, const Header &h)
{
    if (!senderAuthorized(mp.from, h.flags)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_UNAUTHORIZED);
        return;
    }
    if (!seqTable.checkAndUpdate(mp.from, h.seq))
        return;
    if (!configLimiter.allow(millis()))
        return; // leitura: sem NACK, requisitante re-tenta

    // Resposta = o blob vigente no formato SET_CONFIG (leitura não altera epoch, §11.6)
    const uint8_t *blob = (const uint8_t *)&settings;
    uint16_t totalLen = sizeof(settings);
    uint32_t crc = crc32(blob, totalLen);
    uint8_t fragCount = (uint8_t)((totalLen + FRAG_DATA_MAX - 1) / FRAG_DATA_MAX);
    for (uint8_t i = 0; i < fragCount; i++) {
        SetConfig sc = {};
        sc.epoch = settings.configEpoch;
        sc.crc = crc;
        sc.totalLen = totalLen;
        sc.fragIndex = i;
        sc.fragCount = fragCount;
        uint16_t off = (uint16_t)i * FRAG_DATA_MAX;
        sc.fragLen = (uint8_t)((totalLen - off > FRAG_DATA_MAX) ? FRAG_DATA_MAX : totalLen - off);
        sc.frag = blob + off;

        meshtastic_MeshPacket *p = newPacket(mp.from);
        if (!p)
            return; // blob incompleto não serve: o requisitante pede de novo
        p->decoded.payload.size =
            (uint16_t)encodeSetConfig(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, sc);
        if (!p->decoded.payload.size) {
            packetPool.release(p);
            return;
        }
        txPacket(p);
    }
}

// De quanto em quanto tempo uma entrada que segue o nível repete o ABRIR.
uint32_t IrrigationModule::inputRenewInterval(uint8_t i) const
{
    if ((IrrigationRole)settings.role != IrrigationRole::GATEWAY) {
        const bool known = btnFallbackMinuteByte(const_cast<IrrigationSettings &>(settings), i) != 0;
        return InputActuationPolicy::renewInterval(known ? btnFallbackDurationS(settings, i) : 0, (_inputAccepted >> i) & 1);
    }
    const RemoteAssoc *hits[RemoteButtonTable::MAX];
    const size_t k = gateway.remoteButtons.findByTrigger(nodeDB->getNodeNum(), i, hits, RemoteButtonTable::MAX);
    uint32_t shortest = 0;
    for (size_t j = 0; j < k; j++) {
        const Zone *z = hits[j]->enabled ? gateway.zones.byId(hits[j]->targetZoneId) : nullptr;
        if (!z)
            continue;
        if (!gwZoneIsOpen(z->id))
            return InputActuationPolicy::RENEW_MS;
        const uint32_t s = gwManualOpenS(*z);
        if (shortest == 0 || s < shortest)
            shortest = s;
    }
    return InputActuationPolicy::renewInterval(shortest, true);
}

void IrrigationModule::pollInputs()
{
    const IrrigationRole role = (IrrigationRole)settings.role;
    if (factoryResetDone || restartSeq.active() || (role != IrrigationRole::ESTACAO && role != IrrigationRole::GATEWAY))
        return;
    // (Re)configura a política só quando o epoch muda: configure() reseta o debounce.
    const bool reconfigInputs = (settings.configEpoch != _inputPolicyEpoch);
    if (reconfigInputs) {
        _inputPolicyEpoch = settings.configEpoch;
        configureInputPins(); // a polaridade nova pode mudar o pull-up
    }
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++) {
        if (settings.pinsDigitalIn[i] < 0 || settings.digitalInMode[i] == InputMode::OFF)
            continue;
#if IRRIGATION_GPIO
        bool rawHigh = (digitalRead(settings.pinsDigitalIn[i]) == HIGH);
#else
        bool rawHigh = false; // nativo: sem GPIO real
#endif
        if (reconfigInputs)
            _inputPolicy[i].configure(settings.digitalInMode[i], (settings.digitalInActiveLow >> i) & 1);
        if (settings.digitalInMode[i] == InputMode::FOLLOW && _inputPolicy[i].active())
            _inputPolicy[i].setRenewInterval(inputRenewInterval(i));
        InputActuationPolicy::Intent in = _inputPolicy[i].update(rawHigh, millis());
        if (in == InputActuationPolicy::Intent::NONE)
            continue;
        uint8_t action = (in == InputActuationPolicy::Intent::OPEN)    ? RT_ACTION_OPEN
                         : (in == InputActuationPolicy::Intent::CLOSE) ? RT_ACTION_CLOSE
                                                                       : RT_ACTION_TOGGLE;
        beginCmdFeedback(LedPatternController::Mode::CMD_INFLIGHT);
        if (role == IrrigationRole::GATEWAY) {
            // O LED só confirma quando a zona responder (ver confirmCommand).
            uint8_t zone = gwFireRemote(nodeDB->getNodeNum(), i, action);
            if (zone)
                _zoneFeedback.arm(zone, millis());
            else
                beginCmdFeedback(LedPatternController::Mode::CMD_FAIL);
        } else {
            stationInputFired(i, action);
        }
    }
}

bool IrrigationModule::sendRemoteTrigger(uint8_t i, uint8_t action, uint32_t seq)
{
    meshtastic_MeshPacket *p = settings.boundGateway ? newPacket(settings.boundGateway) : nullptr;
    if (!p)
        return false;
    IrrigationProto::RemoteTrigger rt{i, action};
    p->decoded.payload.size =
        (uint16_t)IrrigationProto::encodeRemoteTrigger(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), seq, rt);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return false;
    }
    return txPacket(p);
}

void IrrigationModule::stationInputFired(uint8_t i, uint8_t action)
{
    _inputLastAction[i] = action;
    _inputAccepted &= (uint8_t) ~(1u << i);
    _pendingDirect[i].armed = false; // o ACK de um comando direto anterior não fala deste acionamento
    const uint32_t seq = ++txSeq;
    const bool sent = sendRemoteTrigger(i, action, seq);
    // Não saiu (sem gateway ou sem pacote): seq 0, e o fallback P2P cobre o acionamento no fim do prazo.
    _fallback.setWindow(settings.remoteFallbackMs ? settings.remoteFallbackMs : REMOTE_FALLBACK_DEFAULT_MS);
    _fallback.arm(i, millis(), sent ? seq : 0);
}

#if defined(ARCH_ESP32)
// Motivo do último reinício e, se a imagem guarda falhas na flash, onde o firmware travou da última vez.
static void logLastCrash()
{
    LOG_INFO("Irrigation: last reset reason %d", (int)esp_reset_reason());
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF
    if (esp_core_dump_image_check() != ESP_OK)
        return;
    std::unique_ptr<esp_core_dump_summary_t> s(new (std::nothrow) esp_core_dump_summary_t);
    if (!s || esp_core_dump_get_summary(s.get()) != ESP_OK)
        return;
    LOG_WARN("Irrigation: crash record in flash, task %s pc=0x%08x", s->exc_task, (unsigned)s->exc_pc);
#if CONFIG_IDF_TARGET_ARCH_XTENSA
    char bt[16 * 11 + 1] = {0}; // " 0x12345678" cada
    for (uint32_t i = 0, off = 0; i < s->exc_bt_info.depth && i < 16; i++)
        off += snprintf(bt + off, sizeof(bt) - off, " 0x%08x", (unsigned)s->exc_bt_info.bt[i]);
    LOG_WARN("Irrigation: crash backtrace%s", bt);
#endif
#endif
}
#endif

void IrrigationModule::logMemory()
{
#if defined(ARCH_ESP32)
#ifndef IRRIGATION_MEMORY_LOG_MS
#define IRRIGATION_MEMORY_LOG_MS 3600000u
#endif
    // Primeiro registro ~1 min após o boot, já com tudo alocado; depois de hora em hora.
    if (Throttle::isWithinTimespanMs(lastMemLogMs, memLogged ? IRRIGATION_MEMORY_LOG_MS : 60000u))
        return;
    lastMemLogMs = millis();
    if (!memLogged)
        logLastCrash();
    memLogged = true;
    constexpr uint32_t CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    LOG_INFO("Irrigation memory: heap free=%u min=%u largest=%u, loop stack min free=%u bytes",
             (unsigned)heap_caps_get_free_size(CAPS), (unsigned)heap_caps_get_minimum_free_size(CAPS),
             (unsigned)heap_caps_get_largest_free_block(CAPS), (unsigned)uxTaskGetStackHighWaterMark(nullptr));
#endif
}

int32_t IrrigationModule::runOnce()
{
    if (factoryResetDone)
        return 1000; // saídas já fechadas; só falta o reboot
    if (farmLeaveDue) {
        factoryReset();
        rebootAtMsec = millis() + 6000; // dá tempo de o LEAVE_DONE ir ao ar
        return 1000;
    }
    logMemory();
#if defined(ARCH_ESP32) && !MESHTASTIC_EXCLUDE_WEBSERVER
    portalApLoop(millis());
#endif
#ifdef ARCH_ESP32
    // Janela de acesso (spec 2026-08-11): detecta a borda OPEN->CLOSED da janela
    // num nó elegível e, uma única vez por boot, derruba o BLE de verdade
    // (config.bluetooth.enabled=false em RAM → deinit → release da RAM). O AP já
    // foi derrubado pelo próprio portalApLoop() quando apShouldBeUp() virou false.
    {
        IrrigationRole role = (IrrigationRole)settings.role;
        bool eligible = AccessWindowPolicy::eligible(role, provisioned);
        bool up = portal.apShouldBeUp();
        // Estação/repetidor (elegível): derruba o BLE na BORDA DE FECHAMENTO da janela —
        // durante a janela AP+BLE convivem por design.
        // Gateway/serviço: WiFi (portal AP) é a interface principal e no ESP32-S3 WiFi e
        // BLE dividem o rádio 2.4 GHz; a coexistência derruba o AP (portal pouco
        // responsivo, abas com "load failed", desconexão frequente). Então derruba o BLE
        // assim que o AP SOBE. Em ambos os casos o release é sticky até o próximo reboot.
        bool wifiPrimary = (role == IrrigationRole::GATEWAY || role == IrrigationRole::SERVICO);
        // Durante a janela BLE sob demanda o BLE fica ON (WiFi off): nao derruba.
        bool tearNow = !bleWindowActive &&
                       (AccessWindowPolicy::shouldTearDownBle(eligible, up, apWasUp, bleReleasedThisBoot) ||
                        (wifiPrimary && up && !bleReleasedThisBoot));
        if (tearNow) {
            LOG_INFO("Irrigation: tearing down BLE (free 2.4GHz for WiFi AP; sticky until reboot)");
            nodeDB->bluetoothSuspended = config.bluetooth.enabled; // qualquer gravação até o reboot mantém o valor da flash
            config.bluetooth.enabled = false;                      // RAM only
#if !MESHTASTIC_EXCLUDE_BLUETOOTH
            if (nimbleBluetooth)
                nimbleBluetooth->deinit();
#endif
            esp32ReleaseBluetoothMemoryIfUnused(); // shouldReleaseBluetoothMemory()==true agora
            bleReleasedThisBoot = true;
        }
        apWasUp = up;
        // Auto-retorno da janela BLE: expirou -> reboot (flag ja consumida -> boot normal).
        if (bleWindowActive && !restartSeq.active() && (int32_t)(millis() - bleWindowDeadlineMs) >= 0) {
            LOG_INFO("Irrigation: janela BLE expirada - reboot para restaurar WiFi/portal");
            if (gwIsGateway())
                gwRequestRestart(RestartSequence::Goal::REBOOT);
            else
                rebootAtMsec = millis() + 100;
        }
    }
#endif
    // Fail-safe tick roda em TODOS os papéis: num nó mal-configurado nunca deve
    // sobrar válvula aberta sem timer sendo decrementado.
    // §8.9: captura estado antes do tick para detectar fechamentos por fail-safe timer.
    uint8_t vBefore = valves.stateBitmap();
    uint8_t gBefore = gpos.states();
    valves.tick(millis());
    gpos.tick(millis()); // §5.5 GPOs temporizados expirados são desligados automaticamente
    // Audita cada saída que foi fechada pelo fail-safe timer.
    uint8_t vAfter = valves.stateBitmap();
    uint8_t gAfter = gpos.states();
    for (uint8_t i = 0; i < IrrigationSettings::MAX_VALVES; i++) {
        if ((vBefore >> i & 1) && !(vAfter >> i & 1))
            auditEvent(AuditOrigin::FAILSAFE_TIMER, AuditAction::FECHAR, i, AuditResult::OK);
    }
    for (uint8_t i = 0; i < IrrigationSettings::MAX_GPO; i++) {
        if ((gBefore >> i & 1) && !(gAfter >> i & 1))
            auditEvent(AuditOrigin::FAILSAFE_TIMER, AuditAction::GPO_OFF, i, AuditResult::OK);
    }
    stationPairing.tick(millis());
    gatewayPairing.tick(millis());

    // Periodic PAIR_ANNOUNCE while the station pairing window is open (spec §6 step 1).
    // Must run before the early-return below so the role guard only needs to check ESTACAO.
    if ((IrrigationRole)settings.role == IrrigationRole::ESTACAO && stationPairing.announceDue(millis())) {
        PairAnnounce pa = {};
        pa.protoVersion = VERSION;
        pa.nameLen = (uint8_t)utf8Fit(ownName(), strlen(ownName()), sizeof(pa.name) - 1);
        memcpy(pa.name, ownName(), pa.nameLen);
        if (meshtastic_MeshPacket *p = newPacket(NODENUM_BROADCAST)) { // sem pacote: o próximo anúncio da janela cobre
            p->decoded.payload.size =
                (uint16_t)encodePairAnnounce(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, pa);
            if (p->decoded.payload.size)
                txPacket(p);
            else
                packetPool.release(p);
        }
    }

    // §8.9: flush do mini-log com debounce de 60 s — preserva flash e sobrevive a reboot.
    // Roda antes do branch de papel para garantir flush em qualquer configuração.
    if (auditDirty && millis() - lastAuditSaveMs >= 60000) {
        auditDirty = !saveAuditLog(); // falhou (ex.: sem RAM): tenta de novo em 60 s
        lastAuditSaveMs = millis();
    }

    reserveTxSeq();

    if (auditFlash.takeDue(millis()))
        flashWriter.requestRingFlush();

    // Fase 8d — site survey (§8.5): emite beacon PING_SURVEY no intervalo, em qualquer papel que o iniciou.
    if (surveyBeacon.tick(millis()))
        emitSurveyBeacon();

    // Proteções locais valem em todos os papéis: o gateway também aciona saídas próprias.
    uint16_t vbat = batteryCentiV();
    const bool cutoff = batteryCutoff.update(vbat, settings.vbatCriticaCentiV, millis());
    valves.setBatteryLockout(cutoff || (vbat != 0 && vbat < settings.vbatMinAbrirCentiV));
    if (cutoff) {
        for (uint8_t i = 0; i < ValveController::MAX_VALVES; i++) {
            if (valves.isOpen(i)) {
                LOG_WARN("Irrigation: battery critical (%u cV), closing valve %u", vbat, i);
                valves.close(i);
                auditEvent(AuditOrigin::SISTEMA, AuditAction::FECHAR, i, AuditResult::OK);
            }
        }
    }

    sampler.tick(millis(), sensorReader);
    tickTamper(millis());

    // Fase 6b Task 14c: réplica local de intertravamento — fecha saídas SEM rádio.
    // Avalia todas as regras localInterlocks (preenchidas pelo gateway via SET_CONFIG)
    // e fecha na BORDA DE SUBIDA (bit 0→1) para não re-pulsar pontes H latching.
    {
        IrrigationProto::SensorReading rd[IrrigationSettings::MAX_SENSORS];
        size_t nrd = sampler.readings(rd);
        LocalReplicaOut lr = evalLocalInterlocks(settings.localInterlocks,
                                                 IrrigationSettings::MAX_LOCAL_INTERLOCKS,
                                                 rd, nrd,
                                                 localInterlockLatch);
        valves.setBlocked(lr.bloquearValvMask);
        gpos.setBlocked(lr.bloquearGpoMask);
        // Válvulas: fecha apenas as que passaram de 0→1 neste tick.
        uint8_t valvRising = lr.fecharValvMask & ~localFecharValvPrev;
        for (uint8_t i = 0; i < ValveController::MAX_VALVES; i++) {
            if (valvRising & (1u << i)) {
                valves.close(i);
                auditEvent(AuditOrigin::INTERTRAVAMENTO, AuditAction::FECHAR, i, AuditResult::OK);
            }
        }
        // GPOs: desliga apenas os que passaram de 0→1 neste tick (action 0 = off).
        uint8_t gpoRising = lr.fecharGpoMask & ~localFecharGpoPrev;
        for (uint8_t i = 0; i < GpoController::MAX_GPO; i++) {
            if (gpoRising & (1u << i)) {
                gpos.command(i, 0, 0, millis());
                auditEvent(AuditOrigin::INTERTRAVAMENTO, AuditAction::GPO_OFF, i, AuditResult::OK);
            }
        }
        localFecharValvPrev = lr.fecharValvMask;
        localFecharGpoPrev  = lr.fecharGpoMask;
    }

    nameTick();

    if ((IrrigationRole)settings.role != IrrigationRole::ESTACAO) {
        if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY) {
            gwTick(); // Task 6, decisão §2: loop principal do gateway 1×/s
            gwFarmLeaveTick();
            gwRetryConfigPushes();
            if (restartSeq.active())
                gwRestartTick();
        }
        refreshLedMode();
        return 1000; // Task 6: cadência de 1 s (substitui 60 s/1 s condicional anterior)
    }
    {
        uint32_t baseMs = (uint32_t)settings.hbMinutes * 60u * 1000u;
        float chUtil = airTime ? airTime->channelUtilizationPercent() : 0.0f;
        uint8_t factor = settings.hbBackoffEnabled() ? IrrigationAirtime::hbBackoffFactor(chUtil) : 1;
        uint32_t effectiveMs = baseMs * factor;

        // Re-semeia o jitter quando o epoch muda (descorrelaciona flood de cena).
        if (settings.configEpoch != hbSeedEpoch) {
            hbSeedEpoch = settings.configEpoch;
            uint32_t win = settings.hbJitterEnabled() ? IrrigationAirtime::hbWindowMs(effectiveMs) : 0;
            hbJitterMs = IrrigationAirtime::hbJitterOffsetMs(nodeDB->getNodeNum(), settings.configEpoch, win);
        }

        // Mudança significativa de sensor (rate-limited no sampler), boot/config nova, ou período vencido.
        const bool due = sampler.earlyHeartbeatDue(millis()) || inputReportDue() || (bootHeartbeatPending && Throttle::hasElapsed(0, 10000)) ||
                         Throttle::hasElapsed(lastHeartbeatMs, effectiveMs + hbJitterMs);
        if (due && hbRetry.ready(millis())) {
            if (sendHeartbeat()) {
                bootHeartbeatPending = false;
                lastHeartbeatMs = millis();
                hbRetry.onSent();
            } else {
                hbRetry.onDropped(millis(), nodeDB->getNodeNum()); // segue devido: tenta de novo após a espera
            }
        }
    }

    // P2P fallback: gatilhos sem resposta do gateway a tempo → comando direto ao nó alvo.
    {
        uint8_t exp[IrrigationSettings::MAX_DIGITAL_IN];
        size_t k = _fallback.takeExpired(millis(), exp, IrrigationSettings::MAX_DIGITAL_IN);
        for (size_t j = 0; j < k; j++) {
            uint8_t i = exp[j];
            if (settings.btnFallbackNode[i] == 0)
                continue;
            uint8_t kind = btnFallbackKindOf(settings, i); // 0=válvula,1=GPO
            // Mapeia a `action` resolvida (RT_ACTION_*) para a ação de comando de saída:
            // RT_OPEN(1)->1(abrir), RT_CLOSE(2)->0(fechar), RT_TOGGLE(0)->2(toggle no alvo).
            uint8_t rtAction = _inputLastAction[i];
            uint8_t cmdAction = (rtAction == RT_ACTION_OPEN)    ? 1u
                                : (rtAction == RT_ACTION_CLOSE) ? 0u
                                                                : IrrigationProto::ACTION_TOGGLE;
            const uint16_t durS = cmdAction ? btnFallbackDurationS(settings, i) : 0;
            meshtastic_MeshPacket *p = newPacket(settings.btnFallbackNode[i]);
            if (!p) {
                // Não rearma: um toggle atrasado surpreenderia o operador. O LED de falha pede nova tentativa.
                beginCmdFeedback(LedPatternController::Mode::CMD_FAIL);
                continue;
            }
            uint32_t seq = ++txSeq;
            if (kind == 1) {
                IrrigationProto::CmdGpo c{settings.btnFallbackOutId[i], cmdAction, durS};
                p->decoded.payload.size = (uint16_t)IrrigationProto::encodeCmdGpo(
                    p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), seq, c);
            } else {
                IrrigationProto::CmdValvula c{settings.btnFallbackOutId[i], cmdAction, durS};
                p->decoded.payload.size = (uint16_t)IrrigationProto::encodeCmdValvula(
                    p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), seq, c);
            }
            if (p->decoded.payload.size) {
                // Alvo pareado só aceita comando do gateway vinculado OU marcado como serviço
                // (senderAuthorizedBy §11.5). A botoeira não é o gateway, então carimba
                // FLAG_FROM_SERVICE — mesmo mecanismo que o gateway usa nos comandos dele.
                // A PSK do canal continua sendo a fronteira de confiança real.
                IrrigationProto::setServiceFlag(p->decoded.payload.bytes, p->decoded.payload.size);
                txPacket(p);
                // Arma o casamento ACK direto → feedback de comando no LED de status.
                _pendingDirect[i] = {seq, true};
            } else {
                packetPool.release(p);
            }
        }
        // Gatilho ou resposta perdidos: repete com o mesmo seq, que o gateway nunca executa duas vezes.
        uint32_t seq = 0;
        for (uint8_t i; (i = _fallback.takeResend(millis(), seq)) != RemoteFallbackTracker::NONE;)
            sendRemoteTrigger(i, _inputLastAction[i], seq);
    }

    refreshLedMode();
    return 1000; // tick de 1 s mantém o fail-safe responsivo
}

// ---------------------------------------------------------------------------
// Pairing handlers (spec §6). No senderAuthorized check — physical window +
// button press is the authorization. Both handlers apply anti-replay and rate
// limit at entry to prevent amplification attacks.
//
// adoção exige que o gateway mantenha um canal secundário com PSK default para
// escutar anúncios; o grant volta por esse canal (exposição aceita, spec §6).
// o modelo é UM botão por lado, não dois — qualquer anunciante durante a janela
// do gateway recebe a PSK; exposição aceita pela spec §6, não sobrestimar a garantia.
// ---------------------------------------------------------------------------

void IrrigationModule::handlePairAnnounce(const meshtastic_MeshPacket &mp, const Header &h)
{
    if ((IrrigationRole)settings.role != IrrigationRole::GATEWAY)
        return;
    // Anti-replay and rate-limit before any work (spec §4 — same guards as commands).
    // Só consulta: o anúncio chega sem assinatura e não pode avançar o seq de uma estação já pareada.
    if (h.seq <= seqTable.lastSeq(mp.from)) {
        LOG_WARN("Irrigation: replayed announce seq %u from 0x%08x", h.seq, mp.from);
        return;
    }
    if (!probeLimiter.allow(millis()))
        return;
    PairAnnounce pa;
    if (!decodePairAnnounce(mp.decoded.payload.bytes, mp.decoded.payload.size, pa))
        return;
    if (!gatewayPairing.approveAnnounce(mp.from, millis())) {
        // §6: painel mostra "nó novo detectado" p/ o operador aprovar
        if (gatewayPairing.notePending(mp.from, millis()))
            auditEvent(AuditOrigin::SISTEMA, AuditAction::PEDIDO_PAREAR, 0, AuditResult::OK, mp.from, h.seq);
        LOG_INFO("Irrigation: announce from 0x%08x (%.*s) pending, window closed", mp.from, (int)pa.nameLen, pa.name);
        return;
    }
    gatewayPairing.clearPending(); // concedendo: o nó deixa de estar pendente
    // Decision §2: PSK must be exactly 32 bytes (own farm key); default/well-known PSK must not be granted.
    const meshtastic_ChannelSettings &prim = channels.getPrimary();
    if (prim.psk.size != 32) {
        LOG_WARN("Irrigation: cannot grant, primary channel has no 32-byte PSK (gateway needs its own farm key)");
        return;
    }
    PairGrant g = {};
    memcpy(g.psk, prim.psk.bytes, 32);
    const char *chName = channels.getName(channels.getPrimaryIndex());
    g.nameLen = (uint8_t)strnlen(chName, sizeof(g.channelName) - 1);
    memcpy(g.channelName, chName, g.nameLen);
    g.gatewayId = nodeDB->getNodeNum();

    const bool wasAllowed = allowlist.contains(mp.from); // re-pareamento: o rollback não pode revogar quem já entrou
    if (!allowlist.add(mp.from)) {
        LOG_ERROR("Irrigation: allowlist full, refusing grant to 0x%08x", mp.from);
        return;
    }
    meshtastic_MeshPacket *p = newPacket(mp.from);
    if (!p) {
        if (!wasAllowed)
            allowlist.remove(mp.from); // rollback: grant não foi enviado
        return;
    }
    p->channel = mp.channel; // responde no canal do anúncio: o nó de fábrica não tem a PSK primária
    p->decoded.payload.size =
        (uint16_t)encodePairGrant(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, g);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        if (!wasAllowed)
            allowlist.remove(mp.from); // rollback: grant não foi enviado
        return;
    }
    txPacket(p);
    seqTable.checkAndUpdate(mp.from, h.seq);
    saveAllowlist();

    // Task 6, decisão §4: registrar a estação no StationRegistry no momento do pareamento.
    if (gateway.stations.registerPaired(mp.from, pa.name, pa.nameLen)) {
        saveGatewayState(); // persiste após mutação (decisão §5)
        const StationEntry *e = gateway.stations.byNode(mp.from);
        if (e && strcmp(e->name, pa.name) != 0)
            queueName(mp.from, 30000); // o nome já guardado aqui prevalece; a estação reinicia ao parear
        LOG_INFO("Irrigation: station 0x%08x registered in gateway registry", mp.from);
    }

    auditEvent(pairingByApp ? AuditOrigin::APP : AuditOrigin::PAINEL, AuditAction::PAREAR, 0, AuditResult::OK, mp.from, h.seq);
    LOG_INFO("Irrigation: granted pairing to 0x%08x (%.*s)", mp.from, (int)pa.nameLen, pa.name);
}

void IrrigationModule::handlePairGrant(const meshtastic_MeshPacket &mp, const Header &h)
{
    if ((IrrigationRole)settings.role != IrrigationRole::ESTACAO)
        return;
    // Só vale na janela aberta pelo botão, e lá o seq não conta: um gateway apagado recomeça a contagem.
    // Fora dela não toca no seq guardado, porque a concessão chega sem assinatura.
    if (stationPairing.state() != StationPairing::State::WINDOW) {
        LOG_WARN("Irrigation: grant from 0x%08x outside pairing window", mp.from);
        return;
    }
    if (!probeLimiter.allow(millis()))
        return;
    PairGrant g;
    if (!decodePairGrant(mp.decoded.payload.bytes, mp.decoded.payload.size, g))
        return;
    if (!stationPairing.onGrant(g, millis())) {
        LOG_WARN("Irrigation: grant from 0x%08x outside pairing window", mp.from);
        return;
    }
    seqTable.restart(mp.from, h.seq);
    saveSeqTable();
    commitPairing();
}

void IrrigationModule::commitPairing()
{
    const PairGrant &g = stationPairing.grant();
    // Decision §2: write farm PSK and channel name into the primary channel,
    // then schedule a reboot so all subsystems reload the new crypto context.
    // Adaptation: channels.getByIndex() returns a reference (confirmed in Channels.h line 40).
    meshtastic_Channel ch = channels.getByIndex(channels.getPrimaryIndex());
    memcpy(ch.settings.psk.bytes, g.psk, 32);
    ch.settings.psk.size = 32;
    memset(ch.settings.name, 0, sizeof(ch.settings.name));
    memcpy(ch.settings.name, g.channelName, g.nameLen);
    channels.setChannel(ch);
    channels.onConfigChanged();
    service->reloadConfig(SEGMENT_CHANNELS); // persiste o canal: sem isso, queda de
    // energia antes do reboot deixaria vínculo gravado com PSK antiga em flash

    uint32_t oldGw = settings.boundGateway;
    settings.boundGateway = g.gatewayId;
    if (!saveIrrigationSettings(settings)) {
        settings.boundGateway = oldGw;
        stationPairing.reset(); // permite reabrir a janela e re-parear sem power-cycle
        LOG_ERROR("Irrigation: pairing commit failed to persist");
        return;
    }
    safeMode = false;
    // §8.9: audita pareamento concluído com o gateway.
    auditEvent(AuditOrigin::SISTEMA, AuditAction::PAREAR, 0, AuditResult::OK, g.gatewayId);
    sendEvento(EV_PAIRED, g.gatewayId);
    LOG_INFO("Irrigation: paired to gateway 0x%08x, rebooting in 3 s", g.gatewayId);
    rebootAtMsec = millis() + 3000;
}

void IrrigationModule::startBleWindow(uint8_t minutes)
{
#ifdef FSCom
    {
        concurrency::LockGuard g(spiLock);
        auto f = FSCom.open(BLE_WINDOW_PATH, FILE_O_WRITE);
        if (f) {
            f.write(&minutes, 1);
            f.close();
        }
    }
#endif
    LOG_INFO("Irrigation: janela BLE de %u min pedida; reboot em 3 s", (unsigned)minutes);
    if (gwIsGateway()) {
        gwRequestRestart(RestartSequence::Goal::REBOOT);
        return;
    }
    rebootAtMsec = millis() + 3000;
}

// Tudo o que é da fazenda em arquivo, em qualquer papel. Fica só o contador de envio (TXSEQ): se ele recuasse, quem já
// ouviu este nó descartaria os comandos dele como repetidos.
void IrrigationModule::eraseFarmFiles()
{
#ifdef FSCom
    const char *const files[] = {
        GW_PROGRAMS_PATH,   GW_PROGRAMS_TMP,    GW_NIVEIS_PATH,    GW_NIVEIS_TMP,        GW_REMOTE_PATH,
        GW_REMOTE_TMP,      GW_GRUPOS_PATH,     GW_GRUPOS_TMP,     GW_ZONES_PATH,        GW_ZONES_TMP,
        GW_INTERLOCKS_PATH, GW_INTERLOCKS_TMP,  GW_STATIONS_PATH,  GW_STATIONS_TMP,      GW_SENSORNAMES_PATH,
        GW_SENSORNAMES_TMP, GW_WEATHERCFG_PATH, GW_WEATHERCFG_TMP, GW_WEATHERRULES_PATH, GW_WEATHERRULES_TMP,
        ALLOWLIST_PATH,     ALLOWLIST_TMP,      AUDIT_LOG_PATH,    AUDIT_LOG_TMP,        AUDIT_FLASH_OLD_PATH,
        GW_LEAVES_PATH,     GW_LEAVES_TMP,      GW_FARM_PATH,      GW_FARM_TMP,          RXSEQ_PATH,
        RXSEQ_TMP,          GW_MQTT_PATH,       GW_MQTT_TMP,       GW_USAGE_PATH,        GW_USAGE_TMP};
    for (const char *path : files) {
        concurrency::LockGuard g(spiLock);
        if (FSCom.exists(path))
            FSCom.remove(path);
    }
    {
        concurrency::LockGuard g(spiLock);
        if (FSCom.exists(SVC_VAULT_DIR))
            rmDir(SVC_VAULT_DIR); // cofre do SERVICO: tem a chave de rede de cada cliente
    }
#endif
    auditFlash.clear();
    audit.clear();
    auditDirty = false;
}

void IrrigationModule::factoryReset()
{
    // Sem a chave não há como comandar as estações: o gateway fecha tudo antes de a apagar.
    if (gwIsGateway())
        gwRequestRestart(RestartSequence::Goal::FACTORY_RESET);
    else
        wipeToFactory();
}

bool IrrigationModule::gwNeedsClosing() const
{
    bool any = gateway.groupEngine.anyBusy();
    for (size_t i = 0; i < gateway.zones.count() && !any; i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        any = z && z->node != 0 && !gwZoneKnownClosed(*z);
    }
    return any;
}

void IrrigationModule::gwRequestRestart(RestartSequence::Goal goal)
{
    if (restartSeq.request(goal, millis())) {
        LOG_WARN("Irrigation GW: restart requested, closing all outputs first");
        uint8_t sent = 0;
        gwCloseAll(sent);
    }
    gwRestartTick(); // com tudo fechado, segue já
    refreshLedMode();
}

void IrrigationModule::gwRestartTick()
{
    const bool groupBusy = gateway.groupEngine.anyBusy();
    bool open = groupBusy;
    for (size_t i = 0; i < gateway.zones.count() && !open; i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        // As duas: com o FECHAR no ar gwOutputInUse() já é false, e aqui só vale fechada depois de confirmada.
        open = z && (gwZoneLive(*z).open || gwOutputInUse(*z));
    }
    const bool busy = groupBusy || gateway.closeQueue.size() != 0 || gateway.tracker.pendingCount() != 0;
    uint8_t sent = 0;
    switch (restartSeq.tick(millis(), open, busy)) {
    case RestartSequence::Step::HURRY:
        // Sai do ritmo do motor de grupos: bombas já, e cada válvula assim que a bomba dela confirmar a parada.
        LOG_WARN("Irrigation GW: restart is taking long, skipping the drain time");
        for (uint8_t id = 1; id <= HydraulicGroupTable::MAX; id++)
            gateway.groupEngine.forget(id);
        for (size_t i = 0; i < gateway.zones.count(); i++)
            if (const Zone *z = gateway.zones.zoneAt(i))
                gateway.closeQueue.cancel(z->id);
        gwCloseAll(sent);
        break;
    case RestartSequence::Step::CLOSE_AGAIN:
        gwCloseAll(sent);
        break;
    case RestartSequence::Step::FINISH:
        if (open)
            LOG_ERROR("Irrigation GW: restarting with outputs not confirmed closed");
        gpos.allOff(); // bomba local para antes de qualquer válvula local fechar
        if (restartSeq.goal() == RestartSequence::Goal::FACTORY_RESET)
            wipeToFactory();
        else
            rebootAtMsec = millis() + 2000;
        break;
    case RestartSequence::Step::WAIT:
    case RestartSequence::Step::NONE:
        break;
    }
}

void IrrigationModule::wipeToFactory()
{
    valves.forceCloseAll();
    driver.flush();
    gpos.allOff(); // §5.5 GPOs inativos em modo seguro
    safeMode = true;
    LOG_WARN("Irrigation: factory reset");
    led.setMode(LedPatternController::Mode::PAIRING); // visual confirmation for 2 s before reboot
    sendEvento(EV_FACTORY_RESET); // entrega best-effort — reboot em 2 s pode cortar o TX
    flashWriter.drain();          // grava o contador de envio pendente
    flashWriter.close();          // daqui em diante uma tabela em RAM recriaria os arquivos apagados abaixo
    factoryResetDone = true;

    // Primeiro a marca de reset e a chave: se a energia cair a seguir, o boot termina de apagar os arquivos.
    const IrrigationSettings def = factoryResetSettings(settings);
    const bool marked = saveIrrigationSettings(def);

    // Canal e rádio como numa placa nova (USERPREFS do variant, se houver); Wi-Fi e fuso também.
    memset(&channelFile, 0, sizeof(channelFile));
    channelFile.version = DEVICESTATE_CUR_VER;
    channels.initDefaults();
    channels.onConfigChanged();
    memset(config.network.wifi_ssid, 0, sizeof(config.network.wifi_ssid));
    memset(config.network.wifi_psk, 0, sizeof(config.network.wifi_psk));
    config.network.wifi_enabled = false;
    memset(config.device.tzdef, 0, sizeof(config.device.tzdef));
    const bool ble = config.bluetooth.enabled; // a janela de acesso desliga o BLE só em RAM: não gravar isso
    config.bluetooth.enabled = true;
    const bool saved = nodeDB->saveToDisk(SEGMENT_CHANNELS | SEGMENT_CONFIG);
    eraseFarmFiles();
    // Flash cheia: repete agora, que os arquivos apagados deram espaço.
    if (!marked && !saveIrrigationSettings(def))
        LOG_ERROR("Irrigation: factory reset could not save the pin map");
    if (!saved && !nodeDB->saveToDisk(SEGMENT_CHANNELS | SEGMENT_CONFIG))
        LOG_ERROR("Irrigation: factory reset could not save the default channel");
    config.bluetooth.enabled = ble;
    nodeDB->resetNodes();
    rebootAtMsec = millis() + 2000;
}

// Exports the primary channel name and PSK (base64) to the serial console for
// registration in the service device vault (spec §11.2). Physical access to the
// gateway is the authorization — same model as pairing. Phase 5 exposes this in
// the web portal (with PIN). Adaptation: inline base64 avoids a new dependency.
void IrrigationModule::logFarmKey()
{
    const meshtastic_ChannelSettings &prim = channels.getPrimary();
    if (prim.psk.size != 32) {
        LOG_WARN("Irrigation: primary channel has no 32-byte PSK to export");
        return;
    }
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char out[45];
    int o = 0;
    for (int i = 0; i < 32; i += 3) {
        uint32_t v = ((uint32_t)prim.psk.bytes[i] << 16) |
                     ((uint32_t)(i + 1 < 32 ? prim.psk.bytes[i + 1] : 0) << 8) |
                     (uint32_t)(i + 2 < 32 ? prim.psk.bytes[i + 2] : 0);
        out[o++] = b64[(v >> 18) & 63];
        out[o++] = b64[(v >> 12) & 63];
        out[o++] = (i + 1 < 32) ? b64[(v >> 6) & 63] : '=';
        out[o++] = (i + 2 < 32) ? b64[v & 63] : '=';
    }
    out[o] = '\0';
    LOG_INFO("Irrigation FARM KEY: channel=%s psk_b64=%s", channels.getName(channels.getPrimaryIndex()), out);
}

// Fase 8b — executores do device SERVICO (§11). Espelham commitPairing (re-tune) e o
// padrão allocDataPacket/encode/sendToMesh dos demais emissores.

void IrrigationModule::applyRetune(const char *clientId)
{
    if (!svc)
        return;
    RetunePlan r;
    if (!svc->planRetune(clientId, r)) {
        LOG_WARN("Irrigation SERVICO: retune plan failed for '%s'", clientId);
        return;
    }
    meshtastic_Channel ch = channels.getByIndex(channels.getPrimaryIndex());
    memset(ch.settings.psk.bytes, 0, sizeof(ch.settings.psk.bytes));
    memcpy(ch.settings.psk.bytes, r.psk, r.pskLen);
    ch.settings.psk.size = (uint16_t)r.pskLen;
    memset(ch.settings.name, 0, sizeof(ch.settings.name));
    strncpy(ch.settings.name, r.name, sizeof(ch.settings.name) - 1);
    channels.setChannel(ch);
    channels.onConfigChanged();
    config.lora.modem_preset = (meshtastic_Config_LoRaConfig_ModemPreset)r.preset;
    config.lora.use_preset = true;
    // Persiste canal + config antes do reboot (§11.3): queda de energia não deixa estado meio-trocado.
    service->reloadConfig(SEGMENT_CHANNELS | SEGMENT_CONFIG);
    svc->getVault().select(clientId); // persiste ponteiro de cliente ativo (/clientes/active)
    LOG_INFO("Irrigation SERVICO: retune to client '%s' channel '%s', rebooting in 3 s", clientId, r.name);
    rebootAtMsec = millis() + 3000;
}

void IrrigationModule::svcEmitProbe()
{
    if (!svc)
        return;
    svc->clearScan();
    PingSurvey probe = {};
    probe.kind = 0; // PROBE
    meshtastic_MeshPacket *p = newPacket(NODENUM_BROADCAST);
    if (!p)
        return;
    uint16_t sz =
        (uint16_t)encodePingSurvey(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, probe);
    if (!sz) {
        packetPool.release(p);
        return;
    }
    p->decoded.payload.size = sz;
    setServiceFlag(p->decoded.payload.bytes, p->decoded.payload.size);
    txPacket(p);
    LOG_INFO("Irrigation SERVICO: PING_SURVEY probe broadcast");
}

// Fase 8d — site survey (§8.5): beacon periódico de cobertura (kind=2), broadcast.
void IrrigationModule::emitSurveyBeacon()
{
    PingSurvey b = {};
    b.kind = 2; // BEACON
    b.role = settings.role;
    b.configEpoch = settings.configEpoch;
    b.vbatCentiV = batteryCentiV();
    b.fwVersion = APP_FW_VERSION;
    b.latE7 = surveyBeacon.hasCoord() ? surveyBeacon.latE7() : 0;
    b.lonE7 = surveyBeacon.hasCoord() ? surveyBeacon.lonE7() : 0;

    meshtastic_MeshPacket *p = newPacket(NODENUM_BROADCAST);
    if (!p)
        return;
    uint16_t sz = (uint16_t)encodePingSurvey(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, b);
    if (!sz) {
        packetPool.release(p);
        return;
    }
    p->decoded.payload.size = sz;
    if ((IrrigationRole)settings.role == IrrigationRole::SERVICO)
        setServiceFlag(p->decoded.payload.bytes, p->decoded.payload.size);
    txPacket(p);
}

bool IrrigationModule::portalStartSurvey(const IrrigationWeb::SurveyStartReq &r)
{
    surveyBeacon.start(millis(), r.intervalS, r.timeoutS, r.latE7, r.lonE7, r.hasCoord);
    return true;
}

void IrrigationModule::portalStopSurvey()
{
    surveyBeacon.stop();
}

size_t IrrigationModule::buildSurveyLog(char *buf, size_t cap)
{
    SurveyPoint tmp[SurveyLog::CAP];
    size_t k = surveyLog.count();
    for (size_t i = 0; i < k; i++)
        tmp[i] = surveyLog.at(i);
    return IrrigationWeb::buildSurvey(tmp, k, millis() / 1000, buf, cap);
}

void IrrigationModule::clearSurveyLog()
{
    surveyLog.clear();
}

bool IrrigationModule::svcSendResyncRequest(uint32_t node)
{
    ResyncSeq req = {};
    req.kind = 0; // REQUEST
    meshtastic_MeshPacket *p = newPacket(node);
    if (!p)
        return false;
    uint16_t sz = (uint16_t)encodeResyncSeq(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, req);
    if (!sz) {
        packetPool.release(p);
        return false;
    }
    p->decoded.payload.size = sz;
    setServiceFlag(p->decoded.payload.bytes, p->decoded.payload.size);
    txPacket(p);
    return true;
}

void IrrigationModule::svcExportToConsole()
{
    if (!svc)
        return;
    // Uma linha por pedaço (concatenar na ordem): nenhum buffer do tamanho do cofre fica em RAM.
    auto toLog = [](void *, const char *data, size_t n) -> bool {
        constexpr size_t LINE = 120;
        for (size_t off = 0; off < n; off += LINE)
            LOG_INFO("Irrigation SERVICO VAULT EXPORT: %.*s", (int)(n - off < LINE ? n - off : LINE), data + off);
        return true;
    };
    if (!svc->getVault().exportEnvelope(nullptr, toLog))
        LOG_WARN("Irrigation SERVICO: vault export incomplete");
}

// ── Fase 8c — portal do device SERVICO (§11.8): accessors dirigidos pelos endpoints ──

bool IrrigationModule::svcIsService() const
{
    return (IrrigationRole)settings.role == IrrigationRole::SERVICO;
}

size_t IrrigationModule::svcPortalListClients(char *buf, size_t cap)
{
    if (!svc)
        return 0;
    char active[32] = {0};
    svc->getVault().activeId(active, sizeof active);
    return IrrigationWeb::buildClientList(svc->getVault(), active, buf, cap);
}

bool IrrigationModule::svcPortalSelect(const char *id)
{
    if (!svc)
        return false;
    RetunePlan probe;
    if (!svc->planRetune(id, probe)) // valida existência + PSK antes de reiniciar
        return false;
    svc->logService("select", 0, gwTimeAdopted());
    applyRetune(id); // persiste ativo + reboot 3 s (§11.3)
    return true;
}

void IrrigationModule::svcPortalStartScan()
{
    if (!svc)
        return;
    svc->logService("scan", 0, gwTimeAdopted());
    svcEmitProbe(); // limpa scan + broadcast PROBE (8b)
}

size_t IrrigationModule::svcPortalScanResults(char *buf, size_t cap)
{
    if (!svc)
        return 0;
    return IrrigationWeb::buildScanResults(svc->scanResults(), buf, cap);
}

bool IrrigationModule::svcPortalReadConfig(uint32_t node)
{
    if (!svc || !node)
        return false;
    if (!svcRead.sendDue(node, millis()))
        return true; // resposta ainda a caminho
    meshtastic_MeshPacket *p = newPacket(node);
    if (!p)
        return false;
    p->decoded.payload.size =
        (uint16_t)encodeGetConfig(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return false;
    }
    setServiceFlag(p->decoded.payload.bytes, p->decoded.payload.size);
    txPacket(p);
    if (svcRead.sent(node, millis()))
        reasm.reset();
    svc->logService("get_config", node, gwTimeAdopted());
    return true;
}

void IrrigationModule::handleSvcSetConfigReply(const meshtastic_MeshPacket &mp, const Header &h)
{
    (void)h;
    if (!svcRead.expects(mp.from))
        return; // de outro nó, ou cópia atrasada de uma leitura já concluída
    SetConfig sc;
    if (!decodeSetConfig(mp.decoded.payload.bytes, mp.decoded.payload.size, sc))
        return;
    auto r = reasm.add(mp.from, sc.epoch, sc.crc, sc.totalLen, sc.fragIndex, sc.fragCount, sc.frag, sc.fragLen, millis());
    if (r != FragmentReassembler::Add::COMPLETE)
        return;
    IrrigationSettings blob;
    if (migrateIrrigationSettings(reasm.blob(), reasm.blobLen(), blob)) {
        svcReadBlob = blob; // cacheia p/ o editor; NÃO aplica em si
        svcRead.received(millis());
    }
    reasm.reset();
}

bool IrrigationModule::svcPortalConfigReady(uint32_t node)
{
    return svcRead.fresh(node, millis());
}

size_t IrrigationModule::svcPortalGetReadConfig(char *buf, size_t cap)
{
    return IrrigationWeb::buildStationConfig(svcReadBlob, buf, cap);
}

bool IrrigationModule::svcPortalWriteConfig(const IrrigationWeb::NodeConfigReq &req)
{
    if (!svc || !req.node)
        return false;
    if (req.route != IrrigationWeb::SvcRoute::DIRECT) {
        // VIA_GATEWAY exigiria um comando gateway-side "configurar estação X"; o wire atual não o tem
        // (SET_CONFIG ao gateway é adotado como config DELE). Follow-on; a rota direta converge via §5.4.
        svc->logService("set_config_gw_unsupported", req.node, gwTimeAdopted());
        return false;
    }
    // DIRECT (§11.6): grava na estação com epoch à frente (localEditEpoch); o gateway adota depois pela regra do maior epoch
    // (§5.4, 8a).
    IrrigationSettings blob = req.config;
    RouteDecision d = decideConfigRoute(false, req.config.configEpoch);
    blob.configEpoch = d.epochToWrite;
    // As rotas P2P ficam como lidas da estação: só o gateway tem as tabelas para as recompilar.
    const uint8_t *raw = (const uint8_t *)&blob;
    uint16_t totalLen = (uint16_t)sizeof(IrrigationSettings);
    uint32_t crc = crc32(raw, totalLen);
    uint8_t fragCount = (uint8_t)((totalLen + FRAG_DATA_MAX - 1) / FRAG_DATA_MAX);
    for (uint8_t i = 0; i < fragCount; i++) {
        SetConfig sc = {};
        sc.epoch = blob.configEpoch;
        sc.crc = crc;
        sc.totalLen = totalLen;
        sc.fragIndex = i;
        sc.fragCount = fragCount;
        uint16_t off = (uint16_t)i * FRAG_DATA_MAX;
        sc.fragLen = (uint8_t)((totalLen - off > FRAG_DATA_MAX) ? FRAG_DATA_MAX : (uint8_t)(totalLen - off));
        sc.frag = raw + off;
        meshtastic_MeshPacket *p = newPacket(req.node);
        if (!p)
            return false; // blob incompleto: a estação descarta e o operador reenvia
        p->decoded.payload.size =
            (uint16_t)encodeSetConfig(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, sc);
        if (!p->decoded.payload.size) {
            packetPool.release(p);
            return false;
        }
        setServiceFlag(p->decoded.payload.bytes, p->decoded.payload.size);
        txPacket(p);
    }
    svc->logService("set_config_direct", req.node, gwTimeAdopted());
    svcRead.invalidate(); // o nó passou ao epoch seguinte: outra escrita exige ler de novo
    return true;
}

bool IrrigationModule::svcPortalNodeAction(const IrrigationWeb::NodeAction &a)
{
    if (!svc || !a.node)
        return false;
    switch (a.action) {
    case IrrigationWeb::SvcAction::PULSE: {
        CmdValvula cv{a.valveOrZoneId, 1, a.durationS}; // abrir por durationS (pulso)
        meshtastic_MeshPacket *p = newPacket(a.node);
        if (!p)
            return false;
        p->decoded.payload.size =
            (uint16_t)encodeCmdValvula(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, cv);
        if (!p->decoded.payload.size) {
            packetPool.release(p);
            return false;
        }
        setServiceFlag(p->decoded.payload.bytes, p->decoded.payload.size);
        txPacket(p);
        svc->logService("pulse", a.node, gwTimeAdopted());
        return true;
    }
    case IrrigationWeb::SvcAction::ZONE: {
        RemoteCmd rc{a.valveOrZoneId, (uint8_t)(a.open ? 1 : 0), a.durationS};
        meshtastic_MeshPacket *p = newPacket(a.node);
        if (!p)
            return false;
        p->decoded.payload.size =
            (uint16_t)encodeRemoteCmd(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, rc);
        if (!p->decoded.payload.size) {
            packetPool.release(p);
            return false;
        }
        setServiceFlag(p->decoded.payload.bytes, p->decoded.payload.size);
        txPacket(p);
        svc->logService("zone", a.node, gwTimeAdopted());
        return true;
    }
    case IrrigationWeb::SvcAction::RESYNC:
        if (!svcSendResyncRequest(a.node)) // 8b (carimba FLAG_FROM_SERVICE)
            return false;
        svc->logService("resync", a.node, gwTimeAdopted());
        return true;
    case IrrigationWeb::SvcAction::APPROVE_PAIR:
    default:
        // Aprovação de pareamento pelo device (§11.8) exige intake device-side de PAIR_ANNOUNCE +
        // PairGrant com a PSK do cliente ativo — fluxo não presente na 8b. Follow-on.
        svc->logService("approve_pair_unsupported", a.node, gwTimeAdopted());
        return false;
    }
}

size_t IrrigationModule::svcPortalBuildLog(char *buf, size_t cap)
{
    if (!svcStore)
        return 0;
    return IrrigationWeb::buildServiceLog(svcStore->logReader(), 100, buf, cap);
}

bool IrrigationModule::svcPortalExport(void *ctx, ChunkSink sink)
{
    if (!svc)
        return false;
    return svc->getVault().exportEnvelope(ctx, sink); // envelope multi-cliente (plaintext, §11.7)
}

bool IrrigationModule::svcPortalImport(const char *json, size_t n, bool replace, char *err, size_t errCap)
{
    if (!svc)
        return false;
    bool ok = svc->getVault().importEnvelope(json, n, replace, err, errCap); // valida em staging + merge por id
    if (ok)
        svc->logService(replace ? "import_replace" : "import_merge", 0, gwTimeAdopted());
    return ok;
}

bool IrrigationModule::svcPortalSeedConfig(uint32_t node, IrrigationSettings &out)
{
    if (!svcRead.ready(node))
        return false;
    out = svcReadBlob; // magic/version/role/boundGateway/configEpoch do blob lido → preservados no parse
    return true;
}

size_t IrrigationModule::gwBuildBackup(char *buf, size_t cap)
{
    if (!gwIsGateway())
        return 0;
    // Envelope multi-cliente de 1 cliente (formato de import do cofre §11.7), montado direto em `buf`.
    static const char PREFIX[] = "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":[";
    static const char SUFFIX[] = "]}";
    constexpr size_t PRE = sizeof(PREFIX) - 1;
    if (cap <= PRE + sizeof(SUFFIX))
        return 0;

    // Bloco temporário com os sub-arrays um após o outro. Basta `cap`: a soma deles tem de caber em `buf`.
    char *work = (char *)malloc(cap);
    if (!work) {
        LOG_WARN("Irrigation GW: no RAM to build backup");
        return 0;
    }
    char *next = work;
    size_t left = cap;
    bool ok = true;
    // Guarda o sub-array de n bytes recém-escrito em `next`; n == 0 = não coube (tabela vazia dá "[]").
    auto keep = [&](size_t n) -> const char * {
        if (!ok || n == 0) {
            ok = false;
            return "";
        }
        const char *s = next;
        next += n + 1; // + NUL
        left -= n + 1;
        return s;
    };
    // Sub-arrays de config via os builders existentes do painel (DRY, Fase 5a-7b).
    const char *zonasB = keep(IrrigationWeb::buildZones(gateway.zones, nullptr, next, left));
    const char *progB = keep(IrrigationWeb::buildPrograms(gateway.scheduler, next, left));
    const char *interB = keep(IrrigationWeb::buildInterlocks(gateway.interlocks, next, left));
    const char *grupB = keep(IrrigationWeb::buildGroups(gateway.groups, next, left));
    const char *niveisB = keep(IrrigationWeb::buildLevelControls(gateway.levels, next, left));
    const char *remoteB = keep(IrrigationWeb::buildRemote(next, left, gateway.remoteButtons, gateway.zones));
    // estacoes[] + snapshot_epoch{} a partir do registro de estações.
    const char *estB, *epoB;
    {
        IrrigationWeb::JsonWriter w(next, left);
        w.beginArray();
        for (size_t i = 0; i < gateway.stations.count(); i++) {
            const StationEntry *s = gateway.stations.nodeAt(i);
            if (!s)
                continue;
            char no[12];
            snprintf(no, sizeof no, "!%08x", s->node);
            w.beginObject();
            w.keyStr("no", no);
            w.keyStr("nome", s->name);
            w.keyNum("lat", s->lat);
            w.keyNum("lon", s->lon);
            // Fase 9: config v6 desejada (heartbeat + limiares de bateria) p/ backup lossless.
            // Importador antigo ignora chaves desconhecidas (extractLight faz key-seek).
            IrrigationSettings cfg;
            if (s->desiredEpoch != 0 && migrateIrrigationSettings(s->blob, sizeof(s->blob), cfg)) {
                w.keyNum("hbMinutes", cfg.hbMinutes);
                w.keyNum("vbatAvisoCentiV", cfg.vbatAvisoCentiV);
                w.keyNum("vbatCriticaCentiV", cfg.vbatCriticaCentiV);
            }
            w.endObject();
        }
        w.endArray();
        estB = keep(w.done());
    }
    {
        IrrigationWeb::JsonWriter w(next, left);
        w.beginObject();
        for (size_t i = 0; i < gateway.stations.count(); i++) {
            const StationEntry *s = gateway.stations.nodeAt(i);
            if (!s)
                continue;
            char no[12];
            snprintf(no, sizeof no, "!%08x", s->node);
            w.keyNum(no, (int64_t)s->desiredEpoch);
        }
        w.endObject();
        epoB = keep(w.done());
    }
    if (!ok) {
        free(work);
        LOG_WARN("Irrigation GW: backup does not fit in %u bytes", (unsigned)cap);
        return 0;
    }
    // Por último e só se couberem: um backup que já saía antes não pode deixar de sair por causa delas.
    IrrigationService::BackupSource s{};
    if (size_t n = IrrigationWeb::buildWeatherConfig(gateway.weatherConfig, next, left))
        s.weatherConfigJson = keep(n);
    {
        IrrigationWeb::InputConfigTable inputs;
        auto add = [&](uint32_t node, const IrrigationSettings &cfg) {
            IrrigationWeb::InputConfigEntry x;
            x.node = node;
            for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
                x.modes[i] = (uint8_t)cfg.digitalInMode[i];
            x.activeLow = cfg.digitalInActiveLow & ((1u << IrrigationSettings::MAX_DIGITAL_IN) - 1u);
            inputs.add(x);
        };
        add(nodeDB->getNodeNum(), settings);
        for (size_t i = 0; i < gateway.stations.count(); i++) {
            const StationEntry *st = gateway.stations.nodeAt(i);
            IrrigationSettings cfg;
            if (st && st->desiredEpoch != 0 && migrateIrrigationSettings(st->blob, sizeof(st->blob), cfg))
                add(st->node, cfg);
        }
        if (size_t n = IrrigationWeb::buildInputConfigs(inputs, next, left))
            s.inputsJson = keep(n);
    }
    if (size_t n = IrrigationWeb::buildWeatherRules(gateway.weatherRules, next, left))
        s.weatherRulesJson = keep(n);
    if (size_t n = IrrigationWeb::buildSensorNames(gateway.sensorNames, next, left))
        s.sensorNamesJson = keep(n);
    // PSK do canal primário → base64.
    const meshtastic_ChannelSettings &prim = channels.getPrimary();
    char pskB[48] = {0};
    if (prim.psk.size > 0)
        IrrigationService::base64Encode(prim.psk.bytes, prim.psk.size, pskB, sizeof pskB);
    const char *chName = channels.getName(channels.getPrimaryIndex());
    char id[32];
    IrrigationService::farmId(nodeDB->getNodeNum(), id);
    s.id = id;
    s.nome = chName;
    s.canalNome = chName;
    s.pskB64 = pskB;
    // Sem use_preset o modem_preset não é o do ar: UNKNOWN faz o SERVICO recusar em vez de sintonizar errado.
    s.preset = config.lora.use_preset ? (uint8_t)config.lora.modem_preset : IrrigationService::PRESET_UNKNOWN;
    s.gateway = nodeDB->getNodeNum();
    s.estacoesJson = estB;
    s.snapshotEpochJson = epoB;
    s.zonasJson = zonasB;
    s.programasJson = progB;
    s.intertravamentosJson = interB;
    s.gruposJson = grupB;
    s.niveisJson = niveisB;
    s.remoteButtonsJson = remoteB;
    memcpy(buf, PREFIX, PRE);
    // Reserva o sufixo: cn + NUL cabem em cap - PRE - 2, logo o "]}" + NUL cabe sempre.
    const size_t room = cap - PRE - (sizeof(SUFFIX) - 1);
    size_t cn = IrrigationService::buildClientBackup(s, buf + PRE, room);
    bool dropped = false;
    for (const char **opt : {&s.sensorNamesJson, &s.weatherRulesJson, &s.inputsJson, &s.weatherConfigJson}) {
        if (!cn && *opt) {
            *opt = nullptr;
            cn = IrrigationService::buildClientBackup(s, buf + PRE, room);
        }
        dropped |= !*opt;
    }
    if (cn && dropped)
        LOG_WARN("Irrigation GW: backup without some optional sections (no room)");
    free(work);
    if (!cn)
        return 0;
    memcpy(buf + PRE + cn, SUFFIX, sizeof(SUFFIX)); // inclui o NUL
    return PRE + cn + sizeof(SUFFIX) - 1;
}

void IrrigationModule::sendEvento(uint8_t code, uint32_t arg)
{
    Evento ev = {code, arg};
    meshtastic_MeshPacket *p = newPacket(settings.boundGateway ? settings.boundGateway : NODENUM_BROADCAST);
    if (!p)
        return;
    p->decoded.payload.size =
        (uint16_t)encodeEvento(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, ev);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return;
    }
    txPacket(p);
}

// Janela de acesso (spec 2026-08-11): traduz o SHORT press num nó elegível.
// BLE vivo -> reabre a janela in-loco (portal + BLE seguem de pé). BLE já
// liberado (release sticky) -> só um reboot reabre a janela; agenda-o com LED de
// confirmação. Fora do regime elegível a política devolve NONE (no-op).
void IrrigationModule::applyAccessWindowShort()
{
    using Action = AccessWindowPolicy::ButtonAction;
    bool eligible = AccessWindowPolicy::eligible((IrrigationRole)settings.role, provisioned);
    switch (AccessWindowPolicy::buttonShortAction(eligible, bleReleasedThisBoot)) {
    case Action::REOPEN_LIVE:
        portal.requestOpen(millis());
        LOG_INFO("Irrigation: access window reopened (portal + BLE live)");
        break;
    case Action::REBOOT_TO_REOPEN:
        led.setMode(LedPatternController::Mode::PAIRING); // confirmação visual antes do reboot
        LOG_INFO("Irrigation: BLE released — rebooting in 1.5 s to reopen access window");
        rebootAtMsec = millis() + 1500;
        break;
    case Action::NONE:
    default:
        break;
    }
}

// Decision §6: button gestures per role/state.
void IrrigationModule::onButtonEvent(ButtonGestureDetector::Event ev)
{
    using Ev = ButtonGestureDetector::Event;
    if (factoryResetDone || (restartSeq.active() && ev != Ev::HOLD_10S)) // o reset ainda pode substituir um reboot
        return;
    IrrigationRole role = (IrrigationRole)settings.role;
    if (ev == Ev::HOLD_10S) { // factory reset valid in any role/state
        factoryReset();
        return;
    }
    if (role == IrrigationRole::ESTACAO && settings.boundGateway == 0) {
        // Factory node: any button event opens the pairing window (spec §8.6).
        stationPairing.openWindow(millis());
        refreshLedMode();
        LOG_INFO("Irrigation: pairing window open (2 min)");
        return;
    }
    if (role == IrrigationRole::GATEWAY) {
        if (ev == Ev::SHORT) {
            gatewayPairing.openWindow(millis());
            pairingByApp = false;
            refreshLedMode();
            LOG_INFO("Irrigation: gateway accept window open (2 min)");
        } else if (ev == Ev::LONG_3S) {
            logFarmKey(); // export PSK to service device vault (spec §11.2)
        }
        return;
    }
    if (role == IrrigationRole::SERVICO) {
        // Fase 8b: device SERVICO. LONG = despeja o cofre no serial (bancada §11.7);
        // SHORT = sobe o portal (abas Clientes/Rede/Log chegam na 8c).
        if (ev == Ev::LONG_3S)
            svcExportToConsole();
        else if (ev == Ev::SHORT)
            portal.requestOpen(millis());
        return;
    }
    if (role == IrrigationRole::REPETIDOR) {
        // Repetidor provisionado: SHORT reabre a janela de acesso (spec 2026-08-11).
        if (ev == Ev::SHORT)
            applyAccessWindowShort();
        return;
    }
    if (role != IrrigationRole::ESTACAO)
        return;
    // Paired station gestures.
    switch (ev) {
    case Ev::SHORT:
        applyAccessWindowShort(); // Janela de acesso: REOPEN_LIVE ou REBOOT_TO_REOPEN (spec 2026-08-11)
        break;
    case Ev::DOUBLE:
        if (valves.isOpen(0)) {
            valves.close(0);
            sendEvento(EV_MANUAL_CLOSE);
            // §8.9: fechamento manual por botão físico.
            auditEvent(AuditOrigin::BOTAO_FISICO, AuditAction::FECHAR, 0, AuditResult::OK);
        } else if (groupPumpOpenAllowed(settings, 0, 0, 0) &&
                   valves.open(0, DEFAULT_MANUAL_OPEN_S, settings.maxOpenConfigS, millis()) ==
                       ValveController::Result::OK) {
            sendEvento(EV_MANUAL_OPEN, DEFAULT_MANUAL_OPEN_S);
            // §8.9: abertura manual por botão físico.
            auditEvent(AuditOrigin::BOTAO_FISICO, AuditAction::ABRIR, 0, AuditResult::OK);
        } else {
            // §8.9: abertura manual rejeitada (bateria baixa, configuração ou bomba de grupo).
            auditEvent(AuditOrigin::BOTAO_FISICO, AuditAction::ABRIR, 0, AuditResult::NACK);
        }
        break;
    case Ev::LONG_3S:
        if (groupPumpOpenAllowed(settings, 0, 0, 0) &&
            valves.open(0, 10, settings.maxOpenConfigS, millis()) == ValveController::Result::OK) {
            sendEvento(EV_TEST_PULSE);
            // §8.9: pulso de teste por botão físico.
            auditEvent(AuditOrigin::BOTAO_FISICO, AuditAction::PULSO, 0, AuditResult::OK);
        } else {
            auditEvent(AuditOrigin::BOTAO_FISICO, AuditAction::PULSO, 0, AuditResult::NACK);
        }
        break;
    default:
        break;
    }
}

// Decision §5: LED priority table (spec §8.7).
// PAIRING > BATTERY_SOS > OUTPUT_OPEN > CONFIG_PENDING > NO_GATEWAY > NORMAL.
// NO_GATEWAY heuristic: bound but never received a packet from the gateway since boot.
// Refined in Phase 4 with a proper heartbeat timeout.
// Feedback transiente de comando no LED de status. CMD_INFLIGHT decai em ~7 s
// (cobre retries do fallback); CMD_OK/CMD_FAIL em ~4 s.
void IrrigationModule::beginCmdFeedback(LedPatternController::Mode m)
{
    _cmdFeedbackMode = m;
    _cmdFeedbackSinceMs = millis();
    _cmdFeedbackActive = true;
}

void IrrigationModule::resolveZoneFeedback(uint8_t zoneId, bool ok)
{
    if (_zoneFeedback.resolve(zoneId, millis()))
        beginCmdFeedback(ok ? LedPatternController::Mode::CMD_OK : LedPatternController::Mode::CMD_FAIL);
}

void IrrigationModule::refreshLedMode()
{
    using Mode = LedPatternController::Mode;
    if (restartSeq.active()) { // mesmo pisca rápido do reset, desde o pedido até o reboot
        led.setMode(Mode::PAIRING);
        return;
    }
    uint16_t vbat = batteryCentiV();
    // Janela transiente de feedback de comando, priorizada acima da cadeia normal —
    // mas segurança (PAIRING / BATTERY_SOS) ainda tem precedência.
    if (_cmdFeedbackActive && Throttle::hasElapsed(_cmdFeedbackSinceMs, _cmdFeedbackMode == Mode::CMD_INFLIGHT ? 7000u : 4000u))
        _cmdFeedbackActive = false; // desarma de vez: um prazo antigo não volta a valer com o millis() alto
    if (_cmdFeedbackActive) {
        bool pairing = (stationPairing.state() == StationPairing::State::WINDOW || gatewayPairing.windowOpen());
        bool battSos = (vbat != 0 && vbat < settings.vbatMinAbrirCentiV);
        if (!pairing && !battSos) {
            led.setMode(_cmdFeedbackMode);
            return;
        }
    }
    if (stationPairing.state() == StationPairing::State::WINDOW || gatewayPairing.windowOpen())
        led.setMode(Mode::PAIRING);
    else if (vbat != 0 && vbat < settings.vbatMinAbrirCentiV)
        led.setMode(Mode::BATTERY_SOS);
    else if (valves.stateBitmap() != 0)
        led.setMode(Mode::OUTPUT_OPEN);
    else if (safeMode)
        led.setMode(Mode::CONFIG_PENDING);
    else if (settings.boundGateway != 0 && lastGatewayRxMs == 0)
        led.setMode(Mode::NO_GATEWAY);
    else
        led.setMode(Mode::NORMAL);
}

// ---------------------------------------------------------------------------
// Allowlist persistence — same staged-write pattern as IrrigationSettings.
// formato = magic(4)+versão(1)+count(1)+ids LE (host little-endian).
// Buffer: MAGIC(4) + versão(1) + count(1) + ids[MAX](4*16) = 70 bytes max.
// ---------------------------------------------------------------------------

bool IrrigationModule::loadAllowlist()
{
    uint8_t buf[6 + Allowlist::MAX * 4];
    size_t n = stagedFileLoad(ALLOWLIST_PATH, ALLOWLIST_TMP, buf, sizeof(buf));
    return n > 0 && allowlist.deserialize(buf, n);
}

bool IrrigationModule::saveAllowlist()
{
    uint8_t buf[6 + Allowlist::MAX * 4];
    size_t n = allowlist.serialize(buf, sizeof(buf));
    return flashWriter.save(ALLOWLIST_PATH, ALLOWLIST_TMP, buf, n);
}

// ---------------------------------------------------------------------------
// Mini-log de auditoria (§8.9) — staged-write, espelha padrão da allowlist.
// Buffer: magic(4) + count(2) + reservado(2) + 100×16 bytes + CRC32(4) = 1612 bytes.
// ---------------------------------------------------------------------------

void IrrigationModule::auditEvent(AuditOrigin o, AuditAction a, uint8_t target, AuditResult res, uint32_t node, uint32_t seq)
{
    AuditRecord r = {};
    computeLocalSecs(r.tsSecs); // 0 se sem RTC no momento (tolerado pela spec)
    r.origin = (uint8_t)actor(o);
    remoteAudited |= r.origin == (uint8_t)AuditOrigin::APP;
    r.action = (uint8_t)a;
    r.target = target;
    r.result = (uint8_t)res;
    r.node = node;
    r.seq = seq;
    audit.append(r);
    auditDirty = true;
    // Fase 6b Task 16: persiste no log de flash do gateway (meses de histórico).
    if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY)
        auditFlash.append(r, millis());
}

bool IrrigationModule::loadAuditLog()
{
    constexpr size_t CAP = 8 + AUDIT_CAP * 16 + 4; // heap: 1,6 KB pesa na pilha de 8 KB do loopTask
    uint8_t *raw = (uint8_t *)malloc(CAP);
    if (!raw)
        return false;
    size_t n = stagedFileLoad(AUDIT_LOG_PATH, AUDIT_LOG_TMP, raw, CAP);
    bool ok = n > 0 && audit.deserialize(raw, n);
    free(raw);
    return ok;
}

bool IrrigationModule::saveAuditLog()
{
    constexpr size_t CAP = 8 + AUDIT_CAP * 16 + 4;
    uint8_t *raw = (uint8_t *)malloc(CAP);
    if (!raw)
        return false;
    size_t n = audit.serialize(raw, CAP);
    bool ok = flashWriter.save(AUDIT_LOG_PATH, AUDIT_LOG_TMP, raw, n);
    free(raw);
    return ok;
}

void IrrigationModule::saveSeqTable()
{
    if (!factoryResetDone && !flashWriter.save(RXSEQ_PATH, RXSEQ_TMP, seqTable.entries(), sizeof(seqTable.entries())))
        LOG_WARN("Irrigation: last command numbers not saved");
}

void IrrigationModule::reserveTxSeq()
{
    uint32_t limit;
    if (txSeq.takeReservation(limit))
        flashWriter.save(TXSEQ_PATH, TXSEQ_TMP, &limit, sizeof(limit));
}

// Antes de reiniciar, dormir ou entrar em OTA: nada pode ficar só em RAM.
int IrrigationModule::persistAll(void *)
{
    if (auditDirty && !factoryResetDone) {
        saveAuditLog();
        auditDirty = false;
    }
    if (gateway.usage.dirty() && !factoryResetDone && (IrrigationRole)settings.role == IrrigationRole::GATEWAY)
        saveUsage();
    if (!flashWriter.drain())
        LOG_ERROR("Irrigation: some state could not be saved before reboot");
    return 0;
}

// ---------------------------------------------------------------------------
// Gateway state persistence (Task 6, decisão §5) — staged-write, 4 arquivos.
// Helper macro para não repetir o padrão 4×.
// ---------------------------------------------------------------------------

// A gravação (staged-write) corre na task do FlashWriter; aqui só se serializa e enfileira.
// Tamanho máximo dos buffers:
//   stations: MAGIC(4)+ver(1)+count(1)+16*87 = 1398 bytes → 1400
//   zones:    MAGIC(4)+ver(1)+count(1)+24*29 = 702 bytes (buffer = 6 + MAX*29)
//   programs: MAGIC(4)+ver(1)+count(1)+8*... = ~600 bytes → 700
//   mirror:   MAGIC(4)+ver(1)+1             = 6    bytes → 16

static bool stagedRead(const char *path, const char *tmp, uint8_t *buf, size_t cap, size_t &outN)
{
    outN = stagedFileLoad(path, tmp, buf, cap);
    return outN > 0;
}

bool IrrigationModule::loadGatewayState()
{
    size_t n = 0;
    bool ok = true;

    // Buffers de (de)serialização vão pro heap: somados na stack passavam de ~5 KB
    // (SERIALIZED_MAX=3894 + zonas + programas) e estouravam o canário da stack do
    // loopTask no boot do gateway (bootloop / Double exception). Um único buffer do
    // tamanho do maior bloco, reutilizado, resolve.
    constexpr size_t CAP = StationRegistry::SERIALIZED_MAX;
    uint8_t *buf = (uint8_t *)malloc(CAP);
    if (!buf)
        return false;

    // Stations
    if (stagedRead(GW_STATIONS_PATH, GW_STATIONS_TMP, buf, StationRegistry::SERIALIZED_MAX, n))
        ok &= gateway.stations.deserialize(buf, n);
    // Zones
    if (stagedRead(GW_ZONES_PATH, GW_ZONES_TMP, buf, 6 + ZoneTable::MAX * 27, n))
        ok &= gateway.zones.deserialize(buf, n);
    // Programs
    if (stagedRead(GW_PROGRAMS_PATH, GW_PROGRAMS_TMP, buf, ProgramScheduler::SERIALIZED_MAX, n))
        ok &= gateway.scheduler.deserialize(buf, n);

    free(buf);
    return ok;
}

bool IrrigationModule::saveTable(MqttSummary::Table t, const char *path, const char *tmp, const void *buf, size_t n)
{
    const uint32_t crc = crc32((const uint8_t *)buf, n);
    for (TableCrc &c : tableCrc) {
        if (c.path && c.path != path)
            continue;
        if (!c.path || c.crc != crc)
            tableRev[t]++;
        c.path = path;
        c.crc = crc;
        break;
    }
    return flashWriter.save(path, tmp, buf, n);
}

bool IrrigationModule::saveGatewayState()
{
    bool ok = true;
    // Mesmo motivo do loadGatewayState: buffer único no heap em vez de ~5 KB de stack.
    constexpr size_t CAP = StationRegistry::SERIALIZED_MAX;
    uint8_t *buf = (uint8_t *)malloc(CAP);
    if (!buf)
        return false;
    {
        size_t n = gateway.stations.serialize(buf, StationRegistry::SERIALIZED_MAX);
        ok &= saveTable(MqttSummary::EST, GW_STATIONS_PATH, GW_STATIONS_TMP, buf, n);
    }
    {
        size_t n = gateway.zones.serialize(buf, 6 + ZoneTable::MAX * 27);
        ok &= saveTable(MqttSummary::ZONAS, GW_ZONES_PATH, GW_ZONES_TMP, buf, n);
    }
    {
        size_t n = gateway.scheduler.serialize(buf, ProgramScheduler::SERIALIZED_MAX);
        ok &= saveTable(MqttSummary::PROG, GW_PROGRAMS_PATH, GW_PROGRAMS_TMP, buf, n);
    }
    free(buf);
    ok &= saveRemoteButtons(); // Modo Remoto: persiste associações botoeira→saída
    return ok;
}

// ---------------------------------------------------------------------------
// Fase 6b: persistência da tabela de intertravamentos (arquivo separado).
// ---------------------------------------------------------------------------

bool IrrigationModule::loadInterlocks()
{
    size_t n = 0;
    uint8_t buf[6 + InterlockTable::MAX * 48]; // margem folgada para serialização futura
    if (!stagedRead(GW_INTERLOCKS_PATH, GW_INTERLOCKS_TMP, buf, sizeof(buf), n))
        return false; // arquivo ausente na primeira inicialização — ok, tabela vazia
    return gateway.interlocks.deserialize(buf, n);
}

bool IrrigationModule::saveInterlocks()
{
    uint8_t buf[6 + InterlockTable::MAX * 48];
    size_t n = gateway.interlocks.serialize(buf, sizeof(buf));
    return saveTable(MqttSummary::REGRAS, GW_INTERLOCKS_PATH, GW_INTERLOCKS_TMP, buf, n);
}

// ---------------------------------------------------------------------------
// Fase 6b Task 18: persistência de nomes de sensores (arquivo separado).
// Espelha loadInterlocks/saveInterlocks EXATAMENTE.
// ---------------------------------------------------------------------------

bool IrrigationModule::loadSensorNames()
{
    size_t n = 0;
    uint8_t buf[4 + 2 + SensorNameTable::MAX * sizeof(SensorName) + 4]; // magic+count+MAX×entry+crc
    if (!stagedRead(GW_SENSORNAMES_PATH, GW_SENSORNAMES_TMP, buf, sizeof(buf), n))
        return false; // arquivo ausente na primeira inicialização — ok, tabela vazia
    return gateway.sensorNames.deserialize(buf, n);
}

bool IrrigationModule::saveUsage()
{
    uint8_t buf[ZoneUsage::SERIALIZED_MAX];
    const size_t n = gateway.usage.serialize(buf, sizeof(buf));
    gateway.usage.saved(millis());
    return flashWriter.save(GW_USAGE_PATH, GW_USAGE_TMP, buf, n);
}

void IrrigationModule::gwUsageTick(uint32_t nowMs)
{
    ZoneLive live[ZoneTable::MAX];
    gwFillZonesLive(live);
    uint32_t local = 0;
    computeLocalSecs(local);
    gateway.usage.tick(gateway.zones, live, nowMs, local);
    if (gateway.usage.saveDue(nowMs))
        saveUsage();
}

bool IrrigationModule::gwResetUsage(uint8_t zoneId)
{
    uint32_t local = 0;
    computeLocalSecs(local);
    if (!gateway.usage.reset(zoneId, local))
        return false;
    saveUsage();
    return true;
}

bool IrrigationModule::saveSensorNames()
{
    uint8_t buf[4 + 2 + SensorNameTable::MAX * sizeof(SensorName) + 4];
    size_t n = gateway.sensorNames.serialize(buf, sizeof(buf));
    return flashWriter.save(GW_SENSORNAMES_PATH, GW_SENSORNAMES_TMP, buf, n);
}

// ---------------------------------------------------------------------------
// Fase 7a: persistência da tabela de grupos hidráulicos (arquivo separado).
// Espelha loadInterlocks/saveInterlocks EXATAMENTE.
// ---------------------------------------------------------------------------

bool IrrigationModule::loadGroups()
{
    size_t n = 0;
    uint8_t buf[6 + HydraulicGroupTable::MAX * 41 + 4]; // margem folgada (entry real 39 B)
    if (!stagedRead(GW_GRUPOS_PATH, GW_GRUPOS_TMP, buf, sizeof(buf), n))
        return false; // ausente na 1ª init — ok, tabela vazia
    return gateway.groups.deserialize(buf, n);
}

bool IrrigationModule::saveGroups()
{
    uint8_t buf[6 + HydraulicGroupTable::MAX * 41 + 4];
    size_t n = gateway.groups.serialize(buf, sizeof(buf));
    return saveTable(MqttSummary::GRUPOS, GW_GRUPOS_PATH, GW_GRUPOS_TMP, buf, n);
}

// Persistência da tabela de controle de nível (arquivo separado). Espelha loadGroups/saveGroups.
bool IrrigationModule::loadLevels()
{
    size_t n = 0;
    uint8_t buf[6 + LevelControlTable::MAX * sizeof(LevelRule) + 4];
    if (!stagedRead(GW_NIVEIS_PATH, GW_NIVEIS_TMP, buf, sizeof(buf), n))
        return false; // ausente na 1ª init — ok, tabela vazia
    return gateway.levels.deserialize(buf, n);
}

bool IrrigationModule::saveLevels()
{
    uint8_t buf[6 + LevelControlTable::MAX * sizeof(LevelRule) + 4];
    size_t n = gateway.levels.serialize(buf, sizeof(buf));
    return saveTable(MqttSummary::REGRAS, GW_NIVEIS_PATH, GW_NIVEIS_TMP, buf, n);
}

// Persistência de clima (config + regras). Espelha loadLevels/saveLevels.
bool IrrigationModule::loadWeather()
{
    bool ok = true;
    size_t n = 0;
    {
        uint8_t buf[WeatherConfig::SERIALIZED];
        if (stagedRead(GW_WEATHERCFG_PATH, GW_WEATHERCFG_TMP, buf, sizeof(buf), n))
            ok &= gateway.weatherConfig.deserialize(buf, n);
    }
    {
        uint8_t buf[4 + 2 + WeatherRuleTable::MAX * sizeof(WeatherRule) + 4];
        if (stagedRead(GW_WEATHERRULES_PATH, GW_WEATHERRULES_TMP, buf, sizeof(buf), n))
            ok &= gateway.weatherRules.deserialize(buf, n);
    }
    return ok;
}

bool IrrigationModule::saveWeatherConfig()
{
    uint8_t buf[WeatherConfig::SERIALIZED];
    size_t n = gateway.weatherConfig.serialize(buf, sizeof(buf));
    return flashWriter.save(GW_WEATHERCFG_PATH, GW_WEATHERCFG_TMP, buf, n);
}

bool IrrigationModule::saveWeatherRules()
{
    uint8_t buf[4 + 2 + WeatherRuleTable::MAX * sizeof(WeatherRule) + 4];
    size_t n = gateway.weatherRules.serialize(buf, sizeof(buf));
    return saveTable(MqttSummary::REGRAS, GW_WEATHERRULES_PATH, GW_WEATHERRULES_TMP, buf, n);
}

// Gate de supressão climática: retorna veredito para a zona (OR zona-direta + grupo-dono).
// Fail-open: sem config habilitada, sem RTC ou cache velho → WeatherVerdict{} (suppress=false).
WeatherVerdict IrrigationModule::weatherVerdictForZone(uint8_t zoneId)
{
    if (!gateway.weatherConfig.enabled)
        return WeatherVerdict{};
    uint32_t nowLocal = 0;
    computeLocalSecs(nowLocal);
    const WeatherCache &cache = gateway.weatherCache;
    const WeatherRuleTable &rules = gateway.weatherRules;
    const uint16_t ttl = gateway.weatherConfig.staleTtlH;
    // 1) veredito direto por zona
    WeatherVerdict v = WeatherEngine::zoneVerdict(zoneId, cache, rules, nowLocal, ttl);
    if (v.suppress)
        return v;
    // 2) veredito pelo grupo-dono (se a zona for membro de algum grupo hidráulico).
    //    Usa gateway.groups.byZone() — mesmo acesso que routeZoneToGroup.
    const HydraulicGroup *hg = gateway.groups.byZone(zoneId);
    if (hg) {
        WeatherVerdict gv = WeatherEngine::groupVerdict(hg->id, cache, rules, nowLocal, ttl);
        if (gv.suppress)
            return gv;
    }
    return WeatherVerdict{};
}

// ---------------------------------------------------------------------------
// Task 5: controle de nível por boia — executor de zona, tick, apply-helpers.
// ---------------------------------------------------------------------------

// Abre/fecha uma zona pelo caminho canônico: grupo hidráulico se for zona-membro,
// senão comando direto de válvula/GPO. Espelha o bloco OPEN/CLOSE do scheduler.
bool IrrigationModule::gwDriveZone(uint8_t zoneId, bool open, uint16_t durS, AuditOrigin origin)
{
    const Zone *z = gateway.zones.byId(zoneId);
    if (!z)
        return false;
    const StationEntry *st = gateway.stations.byNode(z->node);
    uint8_t attempts = (st && st->retries > 0) ? st->retries : 3;
    if (open) {
        // Veto antes de tudo: senão o controle de nível reabriria uma bomba fechada+bloqueada por segurança (review I1).
        if (gateway.interlockEngine.zoneVerdict(zoneId).bloqueada) {
            auditEvent(AuditOrigin::INTERTRAVAMENTO, AuditAction::CMD_REJEITADO, zoneId, AuditResult::NACK, z->node);
            return false;
        }
        if (routeZoneToGroup(zoneId, true, durS)) // grupo cuida da coreografia da bomba
            return true;
        if (!gwHasOpenSlot(*z)) { // sem fila: a regra tenta de novo na próxima renovação (60 s)
            auditEvent(AuditOrigin::INTERTRAVAMENTO, AuditAction::CMD_REJEITADO, zoneId, AuditResult::NACK, z->node);
            return false;
        }
        return gwSendValveCmd(z->node, z->index, z->tipo, 1, durS, z->id, attempts, origin) != 0;
    }
    if (routeZoneToGroup(zoneId, false, 0))
        return true;
    if (const HydraulicGroup *g = gwGroupOfPump(zoneId))
        if (gwGroupBusy(g->id))
            return true; // regra ou programa que nunca pôde abrir esta bomba: não para o ciclo do grupo
    gateway.openGate.cancel(zoneId);
    if (!gwSendValveCmd(z->node, z->index, z->tipo, 0, 0, z->id, 1, origin)) // sem pacote livre: a fila insiste
        gateway.closeQueue.push(zoneId, !isLocalTarget(z->node, nodeDB->getNodeNum()));
    return true;
}

bool IrrigationModule::gwOutputInUse(const Zone &z) const
{
    uint8_t zone = 0, action = 0;
    if (gateway.tracker.pendingFor(z.node, z.index, z.tipo, zone, action))
        return action == 1; // vale a ordem no ar: abrindo conta, fechando não
    return gwZoneLive(z).open;
}

void IrrigationModule::gwSyncOpenGate()
{
    uint8_t ids[ZoneTable::MAX];
    // A bomba de um grupo acompanha as válvulas dele: não ocupa vaga.
    const size_t n =
        collectOpenOutputs(gateway.zones, ids, [this](const Zone &z) { return !gwGroupOfPump(z.id) && gwOutputInUse(z); });
    gateway.openGate.sync(ids, n);
}

bool IrrigationModule::gwHasOpenSlot(const Zone &z)
{
    if (gwGroupOfPump(z.id) || gwOutputInUse(z)) // já aberta, talvez por outra zona da mesma saída: é renovação
        return true;
    gwSyncOpenGate();
    return gateway.openGate.admits(z.id);
}

bool IrrigationModule::gwRefuseOutputOpen(uint32_t node, uint8_t tipo, uint8_t index, AuditOrigin origin)
{
    uint8_t zoneId = 0;
    const ZoneVerdict v = gateway.interlockEngine.outputVerdict(gateway.zones, node, tipo, index, zoneId);
    const Zone *z = gateway.zones.byId(zoneId);
    if (!restartSeq.active() && !v.bloqueada && !gwGroupOwnsOutput(node, tipo, index) && (!z || gwHasOpenSlot(*z)))
        return false;
    auditEvent(origin, AuditAction::CMD_REJEITADO, zoneId, AuditResult::NACK, node);
    return true;
}

bool IrrigationModule::refuseOwnOutputOpen(uint8_t tipo, uint8_t index, uint32_t from, AuditOrigin origin, uint32_t seq)
{
    if (gwIsGateway())
        return gwRefuseOutputOpen(nodeDB->getNodeNum(), tipo, index, origin);
    if (groupPumpOpenAllowed(settings, tipo, index, from))
        return false;
    LOG_WARN("Irrigation: output %u (type %u) is a group pump, open from 0x%08x refused", index, tipo, from);
    auditEvent(origin, AuditAction::CMD_REJEITADO, REASON_INTERLOCKED, AuditResult::NACK, from, seq);
    return true;
}

bool IrrigationModule::gwGroupOwnsOutput(uint32_t node, uint8_t tipo, uint8_t index) const
{
    for (size_t i = 0; i < gateway.zones.count(); i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        if (!z || z->node != node || z->tipo != tipo || z->index != index)
            continue;
        const HydraulicGroup *member = gateway.groups.byZone(z->id);
        if (gwGroupOfPump(z->id) || (member && gwGroupBusy(member->id)))
            return true;
    }
    return false;
}

bool IrrigationModule::gwStopGroupOfPump(uint8_t zoneId)
{
    const HydraulicGroup *g = gwGroupOfPump(zoneId);
    if (!g || !gwGroupBusy(g->id))
        return false;
    gateway.groupEngine.stopNow(g->id);
    return true;
}

void IrrigationModule::gwStopProgramZone(uint8_t zoneId)
{
    if (zoneId == 0)
        return;
    gateway.openGate.cancel(zoneId); // podia ainda estar à espera de vaga: não abrir depois
    gwDriveZone(zoneId, false, 0, AuditOrigin::CRONOGRAMA);
}

bool IrrigationModule::gwStopZoneOutput(const Zone &z)
{
    uint8_t zone = 0, action = 0;
    const bool opening = gateway.tracker.pendingFor(z.node, z.index, z.tipo, zone, action) && action == 1;
    if ((opening || gateway.closeQueue.has(z.id) || gateway.openGate.isOpen(z.id) || gwZoneLive(z).open) &&
        !gwSendValveCmd(z.node, z.index, z.tipo, 0, 0, z.id, CLOSE_ATTEMPTS))
        return false;
    gateway.openGate.cancel(z.id);
    gateway.closeQueue.cancel(z.id);
    return true;
}

// Avalia as regras de controle de nível 1×/tick. Resolve cada boia no cache de
// telemetria (leitura digital + frescor via atMs) e executa os intents do engine.
void IrrigationModule::gwLevelTick(uint32_t nowMs)
{
    if (gateway.levels.count() == 0)
        return;

    LevelInput inputs[LevelControlTable::MAX];
    for (size_t i = 0; i < gateway.levels.count() && i < LevelControlTable::MAX; i++) {
        const LevelRule *r = gateway.levels.ruleAt(i);
        LevelInput in{};
        const StationTelemetry *t = gateway.telemetry.byNode(r->sensorNode);
        const bool isInput = r->sensorIdx >= LEVEL_INPUT_BASE;
        const uint8_t bit = isInput ? (uint8_t)(1u << (r->sensorIdx - LEVEL_INPUT_BASE)) : 0;
        if (isInput && r->sensorNode == nodeDB->getNodeNum()) {
            uint8_t known, active;
            reportedInputs(known, active);
            in.present = in.fresh = (known & bit) != 0;
            in.active = (active & bit) != 0;
            in.waiting = !in.present && !Throttle::hasElapsed(0, 10000); // a primeira leitura leva menos de 1 s
        } else if (isInput && t && t->node) {
            in.present = (t->inputKnown & bit) != 0;
            in.active = (t->inputActive & bit) != 0;
            in.fresh = ((uint32_t)(nowMs - t->atMs) <= levelStaleMs(r->staleTimeoutS, gwStationHbMinutes(r->sensorNode)));
            // Regra nova: a estação ainda não recebeu o pedido para informar esta entrada.
            in.waiting = in.fresh && !in.present &&
                         t->digitalInMode[r->sensorIdx - LEVEL_INPUT_BASE] != (uint8_t)InputMode::REPORT;
        } else if (t && t->node) {
            for (uint8_t k = 0; k < t->sensorCount && k < IrrigationProto::HB_MAX_SENSORS; k++)
                if (t->sensors[k].id == r->sensorIdx) {
                    in.present = true;
                    in.active = (t->sensors[k].valueCenti != 0);
                    break;
                }
            in.fresh = ((uint32_t)(nowMs - t->atMs) <= levelStaleMs(r->staleTimeoutS, gwStationHbMinutes(r->sensorNode)));
        } else if (r->sensorNode == nodeDB->getNodeNum()) {
            IrrigationProto::SensorReading own[IrrigationSettings::MAX_SENSORS];
            size_t nOwn = sampler.readings(own);
            for (size_t k = 0; k < nOwn; k++)
                if (own[k].id == r->sensorIdx) {
                    in.present = in.fresh = true;
                    in.active = (own[k].valueCenti != 0);
                    break;
                }
        } else {
            in.waiting = !Throttle::hasElapsed(0, levelStaleMs(r->staleTimeoutS, gwStationHbMinutes(r->sensorNode)));
        }
        inputs[i] = in;
    }

    LevelIntent out[LevelControlTable::MAX];
    size_t n = gateway.levelEngine.evaluate(gateway.levels, inputs, gateway.levels.count(), nowMs, out,
                                            LevelControlTable::MAX);
    for (size_t i = 0; i < n; i++) {
        const LevelIntent &it = out[i];
        switch (it.act) {
        case LevelIntent::Act::START:
        case LevelIntent::Act::RENEW:
            // A recusa já foi auditada; se a renovação conseguir abrir depois, é ali que o ABRIR entra no log.
            if (gwDriveZone(it.zoneId, true, it.durS) && gateway.levelEngine.noteDriven(it.ruleId)) {
                const Zone *z = gateway.zones.byId(it.zoneId);
                auditEvent(AuditOrigin::NIVEL, AuditAction::ABRIR, it.zoneId, AuditResult::OK, z ? z->node : 0);
            }
            break;
        case LevelIntent::Act::STOP:
            if (gateway.levelEngine.drivenByOther(gateway.levels, it.ruleId, it.zoneId))
                break;
            gwDriveZone(it.zoneId, false, 0);
            {
                const Zone *z = gateway.zones.byId(it.zoneId);
                auditEvent(AuditOrigin::NIVEL, AuditAction::FECHAR, it.zoneId, AuditResult::OK, z ? z->node : 0);
            }
            break;
        case LevelIntent::Act::STALE_STOP: {
            if (!gateway.levelEngine.drivenByOther(gateway.levels, it.ruleId, it.zoneId))
                gwDriveZone(it.zoneId, false, 0);
            const Zone *z = gateway.zones.byId(it.zoneId);
            auditEvent(AuditOrigin::NIVEL, AuditAction::FECHAR, it.zoneId, AuditResult::TIMEOUT, z ? z->node : 0);
            const LevelRule *r = gateway.levels.byId(it.ruleId);
            Alert a{};
            a.type = AlertType::NIVEL_BOIA_MUDA;
            a.node = r ? r->sensorNode : 0;
            a.arg = it.zoneId;
            a.atMs = nowMs;
            gateway.alerts.push(a);
            break;
        }
        case LevelIntent::Act::NONE:
            break;
        }
    }
}

bool IrrigationModule::gwApplyLevelUpsert(LevelRule &r, char *err, size_t errCap)
{
    if (gwGroupOfPump(r.targetZoneId)) {
        snprintf(err, errCap, "essa zona é a bomba de um grupo: escolha uma válvula do grupo");
        return false;
    }
    if (r.sensorIdx >= LEVEL_INPUT_BASE) {
        uint8_t modes[IrrigationSettings::MAX_DIGITAL_IN], low;
        if (!gwInputModes(r.sensorNode, modes, low)) {
            snprintf(err, errCap, "a estação da boia ainda não enviou a configuração dela");
            return false;
        }
        const uint8_t mode = modes[r.sensorIdx - LEVEL_INPUT_BASE];
        if (mode != (uint8_t)InputMode::OFF && mode != (uint8_t)InputMode::REPORT) {
            snprintf(err, errCap, "essa entrada já é usada em Acionamento");
            return false;
        }
    }
    if (r.id == 0) { // aloca menor id livre 1..MAX
        for (uint8_t cand = 1; cand <= LevelControlTable::MAX; cand++)
            if (!gateway.levels.byId(cand)) {
                r.id = cand;
                break;
            }
        if (r.id == 0) {
            snprintf(err, errCap, "tabela de niveis cheia");
            return false;
        }
    }
    const LevelRule *cur = gateway.levels.byId(r.id);
    const LevelRule old = cur ? *cur : LevelRule{};
    if (!gateway.levels.upsert(r)) {
        snprintf(err, errCap, "tabela de niveis cheia");
        return false;
    }
    if (old.id != 0 && levelRuleRewired(old, r))
        gwReleaseLevelRule(old);
    saveLevels();
    gwSyncLevelInputs();
    return true;
}

void IrrigationModule::gwReleaseLevelRule(const LevelRule &old)
{
    if (!gateway.levelEngine.release(gateway.levels, old, millis()))
        return;
    gwDriveZone(old.targetZoneId, false, 0);
    const Zone *z = gateway.zones.byId(old.targetZoneId);
    auditEvent(AuditOrigin::NIVEL, AuditAction::FECHAR, old.targetZoneId, AuditResult::OK, z ? z->node : 0);
}

bool IrrigationModule::gwApplyLevelDelete(uint8_t id)
{
    const LevelRule *cur = gateway.levels.byId(id);
    if (!cur)
        return false;
    const LevelRule old = *cur;
    gateway.levels.removeById(id);
    gwReleaseLevelRule(old);
    saveLevels();
    gwSyncLevelInputs();
    return true;
}

// ---------------------------------------------------------------------------
// Fase 6b, Task 14b: reconstrói e empurra regras locais de intertravamento
// para cada estação conhecida. Deve ser chamado no init (após loadInterlocks +
// loadGatewayState) e após mutações na tabela de interlocks (Task 18).
//
// Epoch idiom: o gateway nunca "inventa" um epoch novo; ele usa
//   entry->desiredEpoch + 1
// para sinalizar que o blob foi modificado pelo gateway, superando o epoch
// que a estação já conhece. O guard de memcmp garante que reboots sem
// mudança real não causam epoch-bump nem churn de push.
// ---------------------------------------------------------------------------
void IrrigationModule::gwRebuildLocalInterlocks()
{
    bool anyChanged = false;
    uint32_t changed[StationRegistry::MAX];
    size_t changedCount = 0;

    for (size_t si = 0; si < gateway.stations.count(); si++) {
        // Acessa a entrada mutável (por índice de ocupação).
        // nodeAt() retorna const; precisamos do ponteiro mutável via mutableByNode.
        const StationEntry *centry = gateway.stations.nodeAt(si);
        if (!centry || centry->node == 0)
            continue;
        StationEntry *entry = gateway.stations.mutableByNode(centry->node);
        if (!entry)
            continue;

        // Só faz sentido modificar entradas que já receberam blob válido (desiredEpoch != 0).
        // Se desiredEpoch == 0 a entrada ainda não tem blob e não deve ser tocada (§5.4).
        if (entry->desiredEpoch == 0)
            continue;

        // 1. Carrega a config desejada atual do blob.
        IrrigationSettings s;
        if (!migrateIrrigationSettings(entry->blob, sizeof(entry->blob), s))
            continue;

        // 2. Guarda o estado anterior dos slots locais para comparação final.
        IrrigationSettings::LocalInterlock oldRules[IrrigationSettings::MAX_LOCAL_INTERLOCKS];
        memcpy(oldRules, s.localInterlocks, sizeof(oldRules));

        // 3. Zera os slots (serão recomputados a seguir).
        for (auto &li : s.localInterlocks)
            li = {};

        // 4. Percorre todas as regras de intertravamento do gateway e calcula
        //    as máscaras de saída locais para esta estação.
        uint8_t nextSlot = 0;
        for (size_t ri = 0; ri < InterlockTable::MAX && nextSlot < IrrigationSettings::MAX_LOCAL_INTERLOCKS; ri++) {
            const InterlockRule *r = gateway.interlocks.ruleAtSlot(ri);
            if (!r || r->id == 0)
                continue; // slot vazio
            if (r->tipo != IL_SENSOR)
                continue; // só regras de sensor geram réplica local
            if (r->node != entry->node)
                continue; // regra pertence a outra estação

            // Calcula quais saídas desta estação são cobertas pela regra.
            uint8_t valvMask = 0, gpoMask = 0;
            for (size_t zi = 0; zi < gateway.zones.count(); zi++) {
                const Zone *z = gateway.zones.zoneAt(zi);
                if (!z || z->node != entry->node)
                    continue;
                bool coberta = r->todas;
                if (!coberta) {
                    for (uint8_t k = 0; k < 8; k++) {
                        if (r->zoneIds[k] == 0)
                            break;
                        if (r->zoneIds[k] == z->id) {
                            coberta = true;
                            break;
                        }
                    }
                }
                if (!coberta)
                    continue;
                if (z->tipo == 1)
                    gpoMask |= (uint8_t)(1u << (z->index & 7));
                else
                    valvMask |= (uint8_t)(1u << (z->index & 7));
            }

            // Se a regra não afeta nenhuma saída local desta estação, pula.
            if (!valvMask && !gpoMask)
                continue;

            // Preenche o próximo slot livre.
            IrrigationSettings::LocalInterlock &li = s.localInterlocks[nextSlot++];
            li.sensorIdx       = r->sensorIdx;
            li.condicao        = r->condicao;
            li.acao            = r->acao;
            li.saidasValvMask  = valvMask;
            li.valorCenti      = r->valorCenti;
            li.histereseCenti  = r->histereseCenti;
            li.saidasGpoMask   = gpoMask;
            li.pad             = 0;
        }

        // 5. Verifica se algo mudou (guard contra boot-churn).
        if (memcmp(oldRules, s.localInterlocks, sizeof(oldRules)) == 0)
            continue; // sem mudança: não toca o epoch nem o blob

        // 6. Escreve o blob de volta (version e magic vêm intactos do migrate→v5).
        //    Epoch sobe em +1 para sinalizar ao mecanismo de reconciliação que o
        //    gateway quer empurrar esta config atualizada para a estação.
        memcpy(entry->blob, &s, sizeof(s));
        entry->desiredEpoch += 1;
        changed[changedCount++] = entry->node;
        anyChanged = true;
        LOG_INFO("Irrigation GW: rebuilt local interlocks for node=0x%08x (%u slots), epoch→%u",
                 entry->node, nextSlot, entry->desiredEpoch);
    }

    // 7. Persiste o estado do gateway uma única vez se qualquer estação mudou.
    if (anyChanged)
        saveGatewayState();
    // Sem telemetria (gateway a ligar) o primeiro heartbeat da estação trata disso.
    for (size_t i = 0; i < changedCount; i++)
        if (const StationTelemetry *tel = gateway.telemetry.byNode(changed[i]))
            gwReconcileEpoch(changed[i], tel->configEpoch);
}

// ---------------------------------------------------------------------------
// Gateway engine — handlers e tick (Task 6, decisões 1–6)
// ---------------------------------------------------------------------------

// Nível, intertravamento, grupo e portal registram por conta própria: a regra de nível, por exemplo, reenvia o ABRIR a
// cada renovação, e só a primeira entra no log.
static bool callerAudits(AuditOrigin o)
{
    return o == AuditOrigin::NIVEL || o == AuditOrigin::INTERTRAVAMENTO || o == AuditOrigin::PORTAL_CAMPO;
}

void IrrigationModule::auditZoneCommand(AuditOrigin o, uint8_t tipo, uint8_t action, uint8_t zoneId, uint8_t index,
                                        AuditResult res, uint32_t node, uint32_t seq)
{
    if (o == AuditOrigin::NIVEL && action == 1 && res != AuditResult::OK)
        return;                   // repetido a cada minuto com a estação muda; o alerta já avisa
    if (zoneId == 0 && tipo == 0) // teste de pulso: vai para uma saída, sem zona
        auditEvent(o, AuditAction::PULSO, index, res, node, seq);
    else
        auditEvent(o,
                   action ? (tipo == 1 ? AuditAction::GPO_ON : AuditAction::ABRIR)
                          : (tipo == 1 ? AuditAction::GPO_OFF : AuditAction::FECHAR),
                   zoneId, res, node, seq);
}

// Decisão §1: envia CmdValvula ou CmdGpo e registra no tracker.
uint32_t IrrigationModule::gwSendValveCmd(uint32_t node, uint8_t index, uint8_t tipo, uint8_t action, uint16_t durationS,
                                          uint8_t zoneId, uint8_t attempts, AuditOrigin origin)
{
    // Entrada que segue o nível renova o ABRIR a cada 60 s: só o que abre a zona entra no log.
    const bool renewal = origin == AuditOrigin::MODO_REMOTO && action == 1 && gwZoneIsOpen(zoneId);
    origin = actor(origin); // aqui e não só no registro: a falta de resposta, mais tarde, também é do App
    if (action == 1 &&
        (restartSeq.active() || (origin != AuditOrigin::GRUPO_HIDRAULICO && gwGroupOwnsOutput(node, tipo, index)))) {
        auditEvent(origin, AuditAction::CMD_REJEITADO, zoneId, AuditResult::NACK, node);
        return 0;
    }
    if (action == 1)
        gateway.closeQueue.cancel(zoneId); // reaberta depois do "fechar tudo": vale a ordem mais nova
    // Alvo = próprio gateway ⇒ aciona a saída LOCAL diretamente (sem rádio).
    if (isLocalTarget(node, nodeDB->getNodeNum())) {
        // Modo seguro: bloqueia ativação (paridade com a estação); desligar segue permitido.
        if (safeMode && action == 1) {
            auditEvent(origin, tipo == 1 ? AuditAction::GPO_ON : AuditAction::ABRIR, index, AuditResult::NACK, node);
            outputRefusal = REASON_SAFE_MODE;
            return 0;
        }
        uint8_t reason = REASON_NONE;
        if (tipo == 1) {
            GpoController::Result r = gpos.command(index, action, remoteGpoDuration(action, durationS), millis());
            if (r != GpoController::Result::OK)
                reason = (r == GpoController::Result::BLOCKED) ? REASON_INTERLOCKED : REASON_INVALID_ID;
        } else {
            // teto compilado; clamp de maxMin já no chamador
            ValveController::Result r = action ? valves.open(index, durationS, 0, millis()) : valves.close(index);
            if (r != ValveController::Result::OK)
                reason = (r == ValveController::Result::BATTERY_LOW) ? REASON_BATTERY_LOW
                         : (r == ValveController::Result::BLOCKED)   ? REASON_INTERLOCKED
                                                                     : REASON_INVALID_ID;
        }
        const bool group = origin == AuditOrigin::GRUPO_HIDRAULICO; // registra a zona, e quem chama registra o sucesso
        if (reason != REASON_NONE || (!group && !callerAudits(origin) && !renewal))
            auditEvent(origin,
                       action ? (tipo == 1 ? AuditAction::GPO_ON : AuditAction::ABRIR)
                              : (tipo == 1 ? AuditAction::GPO_OFF : AuditAction::FECHAR),
                       group ? zoneId : index, reason == REASON_NONE ? AuditResult::OK : AuditResult::NACK, node);
        // Alguém espera a resposta (painel, botão): recusa já, em vez de "enviado" seguido de alerta.
        if (action == 1 && reason != REASON_NONE && origin != AuditOrigin::GRUPO_HIDRAULICO && origin != AuditOrigin::CRONOGRAMA) {
            outputRefusal = reason;
            return 0;
        }
        uint32_t usedSeq = ++txSeq;
        // Enfileira ACK sintético (drenado no gwTick, após noteSent do motor de grupos).
        if (pendingLocalAckCount < sizeof(pendingLocalAck) / sizeof(pendingLocalAck[0]))
            pendingLocalAck[pendingLocalAckCount++] = {node, usedSeq, zoneId, reason};
        else
            LOG_ERROR("Irrigation GW: local ACK queue full, zone=%u", zoneId);
        LOG_DEBUG("Irrigation GW: drive LOCAL zone=%u idx=%u tipo=%u action=%u dur=%u", zoneId, index, tipo, action,
                  durationS);
        return usedSeq;
    }

    meshtastic_MeshPacket *p = newPacket(node);
    if (!p) {
        // Nem todo chamador trata o 0: avisa aqui, sem repetir enquanto houver alerta igual pendente.
        gateway.alerts.pushUnique({AlertType::CMD_FAIL, node, zoneId, millis()});
        return 0;
    }
    uint32_t usedSeq = ++txSeq; // mesmo seq p/ CmdGpo/CmdValvula e o tracker.track abaixo
    if (tipo == 1) {
        CmdGpo cmd = {};
        cmd.gpoId = index;
        cmd.action = action;
        cmd.durationS = durationS;
        p->decoded.payload.size = (uint16_t)encodeCmdGpo(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), usedSeq, cmd);
    } else {
        CmdValvula cmd = {};
        cmd.valveId = index;
        cmd.action = action;
        cmd.durationS = durationS;
        p->decoded.payload.size = (uint16_t)encodeCmdValvula(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), usedSeq, cmd);
    }
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return 0;
    }
    txPacket(p);
    if (!callerAudits(origin) && origin != AuditOrigin::GRUPO_HIDRAULICO && !renewal)
        auditZoneCommand(origin, tipo, action, zoneId, index, AuditResult::OK, node, usedSeq);
    if (action == 0 && attempts < CLOSE_ATTEMPTS)
        attempts = CLOSE_ATTEMPTS;
    // track() descarta a pendência anterior desta saída: libera o motor de grupos que a esperava.
    uint8_t oldZone = 0, oldAction = 0;
    bool superseded = gateway.tracker.pendingFor(node, index, tipo, oldZone, oldAction);
    if (!gateway.tracker.track(usedSeq, node, zoneId, action, durationS, attempts, millis(), index, tipo, (uint8_t)origin)) {
        LOG_ERROR("Irrigation GW: command tracker full, zone=%u will not be retried", zoneId);
        gateway.alerts.push({AlertType::CMD_FAIL, node, zoneId, millis()});
    }
    if (superseded && (oldZone != zoneId || oldAction != action))
        gateway.groupEngine.onCmdFailed(node, oldZone, oldAction);
    LOG_DEBUG("Irrigation GW: sent cmd zone=%u node=0x%08x action=%u dur=%u", zoneId, node, action, durationS);
    return usedSeq;
}

// Fase 6b Task 15: envia MSG_CMD_MAINT a uma estação para abrir/fechar janela de manutenção do tamper.
// minutes == 0 fecha a janela imediatamente. Task 18 chamará este helper do endpoint.
void IrrigationModule::gwSendMaintWindow(uint32_t node, uint16_t minutes)
{
    CmdMaint cmd = {};
    cmd.durationMin = minutes;
    meshtastic_MeshPacket *p = newPacket(node);
    if (!p)
        return;
    p->decoded.payload.size =
        (uint16_t)encodeCmdMaint(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, cmd);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return;
    }
    txPacket(p);
    LOG_INFO("Irrigation GW: CMD_MAINT enviado para 0x%08x (%u min)", node, minutes);
}

// Fonte única de hora local do gateway (mesma que o scheduler consome no gwTick).
bool IrrigationModule::computeLocalSecs(uint32_t &out) const
{
    uint32_t epochLocal = getValidTime(RTCQualityDevice, true);
    out = epochLocal;
    return epochLocal != 0;
}

// --- Fase 8b: cola da página Horário (fonte de hora / manual / fuso / sync NTP) ---
size_t IrrigationModule::gwBuildTimeStatus(char *buf, size_t cap)
{
    IrrigationWeb::TimeStatusCtx c = {};
    // Epoch UTC real (local=false): o navegador aplica o fuso ao formatar. Passar local=true
    // embutiria o offset do fuso e o cliente o somaria de novo (hora dobrada).
    c.nowEpoch = getValidTime(RTCQualityDevice, false);
    c.quality = (int)getRTCQuality();
#if defined(ARCH_ESP32)
    c.staUp = WiFi.isConnected();
    unsigned long last = ntpLastRunMs();
    c.lastSyncS = (last != 0) ? (int32_t)((millis() - last) / 1000UL) : -1;
#else
    c.staUp = false;
    c.lastSyncS = -1;
#endif
    c.ntpServer = config.network.ntp_server[0] ? config.network.ntp_server : "pool.ntp.org";
    c.tz = config.device.tzdef; // "" se não definido
    return IrrigationWeb::buildTimeStatus(c, buf, cap);
}

bool IrrigationModule::gwSetManualTime(uint32_t epoch)
{
    if (epoch < 1600000000u)
        return false;
    struct timeval tv;
    tv.tv_sec = (time_t)epoch;
    tv.tv_usec = 0;
    perhapsSetRTC(RTCQualityDevice, &tv, /*forceUpdate=*/true);
    LOG_INFO("Irrigation GW: hora definida manualmente (epoch=%u)", epoch);
    return true;
}

bool IrrigationModule::gwSetTimezone(const char *posix)
{
    if (!posix || !IrrigationWeb::tzIsValidPreset(posix))
        return false;
    strncpy(config.device.tzdef, posix, sizeof(config.device.tzdef) - 1);
    config.device.tzdef[sizeof(config.device.tzdef) - 1] = '\0';
    setenv("TZ", config.device.tzdef, 1);
    tzset(); // aplica o fuso já neste boot (localtime passa a usar o novo TZ)
    // Persiste só o segmento de config (main.cpp relê tzdef no próximo boot). Evita o
    // reloadConfig(), que dispara reconfig de rádio/observers — desnecessário p/ um fuso.
    nodeDB->saveToDisk(SEGMENT_CONFIG);
    LOG_INFO("Irrigation GW: fuso ajustado (%s)", config.device.tzdef);
    return true;
}

bool IrrigationModule::gwSyncNtpNow()
{
#if defined(ARCH_ESP32)
    if (!WiFi.isConnected())
        return false;
    triggerNtpUpdate();
    return true;
#else
    return false;
#endif
}

// --- Supressão meteorológica (Task 10) ---
bool IrrigationModule::gwWeatherSetConfig(uint8_t enabled, int32_t latE7, int32_t lonE7)
{
    const WeatherConfig old = gateway.weatherConfig;
    gateway.weatherConfig.enabled = enabled ? 1 : 0;
    gateway.weatherConfig.latE7 = latE7;
    gateway.weatherConfig.lonE7 = lonE7;
    if (!saveWeatherConfig()) {
        gateway.weatherConfig = old; // o painel vai dizer que falhou: não deixar a mudança valendo até o reboot
        return false;
    }
    const bool moved = old.latE7 != latE7 || old.lonE7 != lonE7;
    if (moved)
        gateway.weatherCache = WeatherCache{}; // previsão de outro lugar não suprime nada
    if (moved || (enabled && !old.enabled))
        weatherClient.requestPoll(moved);
    return true;
}

uint8_t IrrigationModule::gwWeatherUpsertRule(const WeatherRule &rIn)
{
    WeatherRule r = rIn;
    if (!r.id) {
        r.id = gateway.weatherRules.nextFreeId();
        if (!r.id)
            return 0; // tabela cheia
    }
    if (!gateway.weatherRules.upsert(r))
        return 0;
    if (!saveWeatherRules())
        return 0;
    return r.id;
}

bool IrrigationModule::gwWeatherDeleteRule(uint8_t id)
{
    if (!gateway.weatherRules.removeById(id))
        return false;
    return saveWeatherRules();
}

const char *IrrigationModule::gwWeatherRefresh()
{
    if (!gateway.weatherConfig.enabled)
        return "meteorologia desativada: ative-a e informe a localização";
    if (!gwStaConnected())
        return "gateway sem Wi-Fi";
    if (!gwHasRtc())
        return "relógio do gateway não acertado";
    if (!weatherClient.startPoll(gateway.weatherConfig))
        return "sem memória para a consulta agora: tente mais tarde";
    return nullptr;
}

// --- Acesso remoto (MQTT) ---
size_t IrrigationModule::gwBuildMqttStatus(char *buf, size_t cap) const
{
#if IRRIGATION_REMOTE
    static const char *const NAMES[] = {"desligado",      "sem_wifi",          "sem_hora",             "conectando",     "conectado",
                                        "senha_recusada", "servidor_ausente", "certificado_invalido", "conexao_perdida", "sem_memoria"};
    IrrigationWeb::JsonWriter w(buf, cap);
    w.beginObject();
    w.keyBool("ativo", mqttConfig.enabled);
    w.keyStr("servidor", mqttConfig.host);
    w.keyNum("porta", mqttConfig.port);
    w.keyStr("usuario", mqttConfig.user);
    w.keyBool("temSenha", mqttConfig.pass[0] != 0);
    w.keyStr("estado", mqtt ? NAMES[(uint8_t)mqtt->connection().state()] : NAMES[0]);
    w.keyNum("haS", mqtt ? mqtt->connection().stateSinceS() : 0);
    w.endObject();
    return w.done();
#else
    (void)buf;
    (void)cap;
    return 0;
#endif
}

const char *IrrigationModule::gwApplyMqtt(const char *json, size_t n)
{
    MqttConfig c = mqttConfig;
    if (const char *err = c.applyJson(json, n))
        return err;
    uint8_t buf[MqttConfig::SERIALIZED];
    if (!flashWriter.save(GW_MQTT_PATH, GW_MQTT_TMP, buf, c.serialize(buf, sizeof(buf))))
        return "não foi possível salvar a configuração";
    mqttConfig = c;
#if IRRIGATION_REMOTE
    if (mqtt)
        mqtt->configure(c);
#endif
    auditEvent(AuditOrigin::PAINEL, AuditAction::CONFIG_EPOCH, 0, AuditResult::OK);
    return nullptr;
}

void IrrigationModule::auditRemotePaused()
{
    auditEvent(AuditOrigin::SISTEMA, AuditAction::REMOTO_PAUSADO, 0, AuditResult::OK);
}

void IrrigationModule::gwFillOverview(IrrigationWeb::OverviewCtx &c) const
{
    c = IrrigationWeb::OverviewCtx{};
    const IrrigationGateway &g = gateway;
    c.hasRtc = gwHasRtc();
    c.stationCount = (uint16_t)g.stations.count();
    c.running = g.scheduler.running() ? 1 : 0;
    c.runningZoneId = g.scheduler.currentZone();
    c.runningRemainS = g.scheduler.remainingS(gwLocalSecs());
    ZoneLive live[ZoneTable::MAX];
    c.openCount = gwFillZonesLive(live);
    c.nowEpoch = getValidTime(RTCQualityDevice, false);
    c.alertCount = gwUnackedAlertCount(); // pendentes (não o total do ring)
    // Fase 9: estado de pareamento pendente (§6) — announce recebido com a janela fechada.
    c.pairingPending = gwPairingPending();
    c.pairingNodeId = gwPairingNode();
    c.pairingSecondsLeft = gwPairingSecondsLeft();
    c.selfNode = gwSelfNode();
    c.farmName = gwFarmName();
    c.self = IrrigationWeb::hardwareOf(settings);
    gwFillRemoved(c);
}

void IrrigationModule::gwFillSummary(MqttSummary &s) const
{
    gwFillOverview(s.overview);
    s.nowEpoch = s.overview.nowEpoch;
    ZoneLive live[ZoneTable::MAX];
    gwFillZonesLive(live);
    s.zoneCount = 0;
    for (size_t i = 0; i < gateway.zones.count(); i++)
        if (const Zone *z = gateway.zones.zoneAt(i)) {
            MqttSummary::ZoneItem &it = s.zones[s.zoneCount++];
            it.id = z->id;
            it.open = live[i].open;
            it.remainS = live[i].remainS;
        }
    s.stationCount = 0;
    const uint32_t nowMs = millis();
    for (size_t i = 0; i < gateway.stations.count(); i++)
        if (const StationEntry *e = gateway.stations.nodeAt(i)) {
            const StationTelemetry *tel = gateway.telemetry.byNode(e->node);
            const uint32_t heard = gateway.monitor.lastHeardMs(e->node);
            MqttSummary::StationItem &it = s.stations[s.stationCount++];
            it.node = e->node;
            it.heard = heard != 0;
            it.secs = heard ? (nowMs - heard) / 1000 : 0;
            it.vbatCentiV = tel ? tel->vbatCentiV : 0;
        }
    memcpy(s.rev, tableRev, sizeof(s.rev));
}

IrrigationModule::RemoteScope::RemoteScope(IrrigationModule &m, const MqttPolicy::Request &r) : m(m), r(r)
{
    m.remoteActor = true;
    m.remoteAudited = false;
}

IrrigationModule::RemoteScope::~RemoteScope()
{
    m.remoteActor = false;
}

void IrrigationModule::RemoteScope::done(int status)
{
    if (!r.post || status != 200 || m.remoteAudited)
        return;
    AuditAction a = AuditAction::CONFIG_EPOCH;
    uint8_t target = 0;
    uint32_t node = 0;
    if (strcmp(r.route, "command") == 0) { // zona de grupo ou "fechar tudo": a abertura em si é registrada depois, pelo motor
        IrrigationWeb::WebCommand c;
        IrrigationWeb::parseCommand(r.body, r.bodyLen, c);
        if (c.kind == IrrigationWeb::CmdKind::ACK_ALERT || c.kind == IrrigationWeb::CmdKind::APPROVE_PAIRING)
            return; // o pareamento é registrado quando a chave é entregue
        const bool open = c.kind == IrrigationWeb::CmdKind::OPEN || c.kind == IrrigationWeb::CmdKind::PULSE_TEST;
        a = open ? AuditAction::ABRIR : AuditAction::FECHAR;
        target = c.zoneId;
        // Como um comando direto: por rádio, a zona; no gateway, a saída. Sem nó, o alvo é um grupo.
        if (const Zone *z = m.gateway.zones.byId(c.zoneId)) {
            node = z->node;
            if (isLocalTarget(z->node, nodeDB->getNodeNum())) {
                target = z->index;
                if (z->tipo == 1)
                    a = open ? AuditAction::GPO_ON : AuditAction::GPO_OFF;
            }
        }
    } else if (strcmp(r.route, "weather/refresh") == 0) {
        return;
    }
    m.auditEvent(AuditOrigin::APP, a, target, AuditResult::OK, node);
}

// --- Serviço do painel web (gateway). Ponte entre a cola HTTP (Task 10) e o estado do gateway. ---
bool IrrigationModule::gwIsGateway() const
{
    return settings.role == (uint8_t)IrrigationRole::GATEWAY;
}

static const char *const ERR_GROUP_BUSY = "grupo em irrigação: feche as zonas e aguarde a bomba parar";
static const char *const ERR_CLOSE_NOT_SENT = "não foi possível fechar a saída da zona: tente de novo";

// --- Fase 6b Task 18: gwApply* para intertravamentos/sensores (remove const_cast dos endpoints) ---
bool IrrigationModule::gwApplyInterlockUpsert(const InterlockRule &r)
{
    const InterlockRule *cur = gateway.interlocks.byId(r.id);
    const bool sameTrigger = cur && sameInterlockTrigger(*cur, r);
    if (!gateway.interlocks.upsert(r))
        return false;
    if (!sameTrigger)
        gateway.interlockEngine.rearm(gateway.interlocks, r.id);
    saveInterlocks();
    gwRebuildLocalInterlocks();
    return true;
}
bool IrrigationModule::gwApplyInterlockDelete(uint8_t id)
{
    if (!gateway.interlocks.removeById(id))
        return false;
    saveInterlocks();
    gwRebuildLocalInterlocks();
    return true;
}
bool IrrigationModule::gwApplyGroupUpsert(HydraulicGroup &g, char *err, size_t errCap)
{
    // Com a bomba ligada, trocar bomba ou membros deixaria o motor sem quem desligar.
    if (gwGroupBusy(g.id)) {
        snprintf(err, errCap, "%s", ERR_GROUP_BUSY);
        return false;
    }
    if (!IrrigationWeb::validateGroupZones(g, gateway.zones, err, errCap))
        return false; // err preenchido
    if (!IrrigationWeb::validateGroupRules(g, gateway.groups, gateway.levels, err, errCap))
        return false;
    if (g.id == 0) {
        // Aloca 1º id livre 1..MAX.
        uint8_t freeId = 0;
        for (uint8_t cand = 1; cand <= HydraulicGroupTable::MAX; cand++) {
            if (!gateway.groups.byId(cand)) { freeId = cand; break; }
        }
        if (freeId == 0) {
            snprintf(err, errCap, "tabela de grupos cheia");
            return false;
        }
        g.id = freeId;
    }
    uint8_t joined = 0; // bit k = zoneIds[k] não era membro deste grupo
    for (uint8_t k = 0; k < g.zoneCount && k < 8; k++) {
        const HydraulicGroup *prev = gateway.groups.byZone(g.zoneIds[k]);
        if (!prev || prev->id != g.id)
            joined |= (uint8_t)(1u << k);
    }
    if (!gateway.groups.upsert(g)) {
        snprintf(err, errCap, "grupo invalido (zona em outro grupo?)");
        return false;
    }
    gateway.groupEngine.keepMembers(g);
    // Zona que entrou já aberta: o motor não a sabe aberta e nunca a fecharia.
    for (uint8_t k = 0; k < g.zoneCount && k < 8; k++) {
        const Zone *z = (joined >> k) & 1u ? gateway.zones.byId(g.zoneIds[k]) : nullptr;
        if (z && !gwStopZoneOutput(*z))
            gateway.closeQueue.push(z->id, true);
    }
    saveGroups();
    gwRefreshFallbackRoutes(true); // membro de grupo não tem rota P2P direta
    return true;
}

bool IrrigationModule::gwApplyGroupDelete(uint8_t id, char *err, size_t errCap)
{
    if (gwGroupBusy(id)) {
        snprintf(err, errCap, "%s", ERR_GROUP_BUSY);
        return false;
    }
    if (!gateway.groups.removeById(id)) {
        snprintf(err, errCap, "grupo inexistente");
        return false;
    }
    gateway.groupEngine.forget(id);
    saveGroups();
    const size_t before = gateway.weatherRules.count();
    if (gateway.weatherRules.retainTargets([](uint8_t) { return true; }, [id](uint8_t g) { return g != id; }))
        saveWeatherRules();                     // o próximo grupo recebe o id livre e herdaria a regra
    if (gateway.weatherRules.count() != before) // regra de clima que só tinha este grupo
        auditEvent(AuditOrigin::SISTEMA, AuditAction::CONFIG_EPOCH, id, AuditResult::OK);
    gwRefreshFallbackRoutes(true);
    return true;
}

bool IrrigationModule::gwRunGroupCommand(uint8_t id, bool open, uint16_t durationS)
{
    const HydraulicGroup *g = gateway.groups.byId(id);
    if (!g)
        return false;
    const bool pumpBlocked =
        restartSeq.active() || (g->bombaZoneId != 0 && gateway.interlockEngine.zoneVerdict(g->bombaZoneId).bloqueada);
    bool anyOpened = false;
    for (uint8_t i = 0; i < g->zoneCount && i < 8; i++) {
        uint8_t zid = g->zoneIds[i];
        const Zone *z = gateway.zones.byId(zid);
        if (!z)
            continue;
        if (open) {
            if (pumpBlocked || gateway.interlockEngine.zoneVerdict(zid).bloqueada)
                continue; // pula zona bloqueada
            const uint32_t maxS = z->maxMin * 60u; // o limite é de cada zona
            uint32_t dur = durationS ? durationS : (maxS ? maxS : 600u);
            if (maxS && dur > maxS)
                dur = maxS;
            if (dur > HydraulicGroupEngine::PUMP_CEILING_S)
                dur = HydraulicGroupEngine::PUMP_CEILING_S;
            gateway.groupEngine.setDesired(id, zid, true, (uint16_t)dur);
            anyOpened = true;
        } else {
            gateway.groupEngine.setDesired(id, zid, false, 0);
        }
    }
    if (open && !anyOpened)
        auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, id, AuditResult::NACK);
    else
        auditEvent(AuditOrigin::PAINEL, open ? AuditAction::ABRIR : AuditAction::FECHAR, id, AuditResult::OK);
    return !open || anyOpened;
}

bool IrrigationModule::gwApplySensorName(uint32_t node, uint8_t sensorIdx, const char *name)
{
    if (!gateway.sensorNames.set(node, sensorIdx, name))
        return false;
    saveSensorNames();
    return true;
}
void IrrigationModule::gwOpenMaintWindow(uint32_t node, uint16_t minutes)
{
    if (isLocalTarget(node, nodeDB->getNodeNum()))
        setTamperMaintWindow(minutes);
    else
        gwSendMaintWindow(node, minutes);
}

bool IrrigationModule::gwHasRtc() const
{
    uint32_t s = 0;
    return computeLocalSecs(s);
}
bool IrrigationModule::gwPairingPending() const
{
    return gatewayPairing.hasPending(millis());
}
uint32_t IrrigationModule::gwPairingNode() const
{
    return gatewayPairing.pendingNode();
}
uint16_t IrrigationModule::gwPairingSecondsLeft() const
{
    return gatewayPairing.pendingSecondsLeft(millis());
}
uint32_t IrrigationModule::gwLocalSecs() const
{
    uint32_t s = 0;
    computeLocalSecs(s);
    return s;
}

bool IrrigationModule::gwStaConnected() const
{
#if defined(ARCH_ESP32)
    return WiFi.isConnected();
#else
    return false;
#endif
}

uint32_t IrrigationModule::gwSelfNode() const
{
    return nodeDB->getNodeNum();
}

bool IrrigationModule::gwOutputExists(uint32_t node, uint8_t tipo, uint8_t index) const
{
    IrrigationSettings cfg;
    if (isLocalTarget(node, nodeDB->getNodeNum())) {
        cfg = settings;
    } else {
        const StationEntry *e = gateway.stations.byNode(node);
        if (!e || e->desiredEpoch == 0 || !migrateIrrigationSettings(e->blob, sizeof(e->blob), cfg))
            return true; // config ainda desconhecida: quem decide é a estação
    }
    if (tipo == 1)
        return index < IrrigationSettings::MAX_GPO && cfg.pinsGpo[index] >= 0;
    return index < cfg.numValves && index < IrrigationSettings::MAX_VALVES && cfg.pinsHbridgeA[index] >= 0;
}

bool IrrigationModule::gwApplyZoneUpsert(const Zone &z, char *err, size_t errCap)
{
    const Zone *old = gateway.zones.byId(z.id);
    const bool moved = !old || old->node != z.node || old->tipo != z.tipo || old->index != z.index;
    if (moved && !gwOutputExists(z.node, z.tipo, z.index)) {
        snprintf(err, errCap, "esta placa não tem %s %u", z.tipo == 1 ? "o relé" : "a válvula", z.index + 1);
        return false;
    }
    if (old && moved) { // nome e limites podem mudar a qualquer hora; a saída, só fechada
        if (gateway.groupEngine.zoneBusy(gateway.groups, z.id)) {
            snprintf(err, errCap, "%s", ERR_GROUP_BUSY);
            return false;
        }
        if (!gwStopZoneOutput(*old)) {
            snprintf(err, errCap, "%s", ERR_CLOSE_NOT_SENT);
            return false;
        }
    }
    if (!gateway.zones.upsert(z)) {
        snprintf(err, errCap, "tabela cheia");
        return false;
    }
    if (!old)
        gwDropZoneRefs(z.id); // regra que versões antigas deixaram a apontar para uma zona excluída com este id
    if (moved) {
        gateway.zoneTimers.clear(z.id);
        interlockClosedMask[z.id >> 3] &= (uint8_t) ~(1u << (z.id & 7)); // regra ativa: fecha também a saída nova
    }
    saveGatewayState();
    if (moved)
        gwRebuildLocalInterlocks(); // a réplica na estação é por saída, não por zona
    gwRefreshFallbackRoutes(true);  // idem a rota P2P das botoeiras (saída e duração)
    return true;
}
void IrrigationModule::gwDropZoneRefs(uint8_t id)
{
    if (gateway.interlocks.retainZones([id](uint8_t z) { return z != id; }))
        saveInterlocks();
    const size_t before = gateway.weatherRules.count();
    if (gateway.weatherRules.retainTargets([id](uint8_t z) { return z != id; }, [](uint8_t) { return true; }))
        saveWeatherRules();
    if (gateway.weatherRules.count() != before) // regra de clima que só tinha esta zona
        auditEvent(AuditOrigin::SISTEMA, AuditAction::CONFIG_EPOCH, id, AuditResult::OK);
}
bool IrrigationModule::gwApplyZoneDelete(uint8_t id, char *err, size_t errCap)
{
    const Zone *z = gateway.zones.byId(id);
    if (!z) {
        snprintf(err, errCap, "zona inexistente");
        return false;
    }
    if (gateway.groupEngine.zoneBusy(gateway.groups, id)) {
        snprintf(err, errCap, "%s", ERR_GROUP_BUSY);
        return false;
    }
    char where[32];
    if (IrrigationWeb::zoneInUse(id, gateway.groups, gateway.levels, gateway.scheduler, gateway.remoteButtons, where,
                                 sizeof(where))) {
        snprintf(err, errCap, "zona em uso %s: retire-a de lá antes de excluir", where);
        return false;
    }
    char rule[52];
    if (IrrigationWeb::zoneIsOnlyTarget(id, gateway.interlocks, gateway.weatherRules, rule, sizeof(rule))) {
        snprintf(err, errCap, "é a única zona %s: mude a regra antes", rule);
        return false;
    }
    if (!gwStopZoneOutput(*z)) {
        snprintf(err, errCap, "%s", ERR_CLOSE_NOT_SENT);
        return false;
    }
    gateway.zones.removeById(id);
    gateway.usage.forget(id);
    gwDropZoneRefs(id); // a próxima zona criada recebe o id livre e herdaria as regras
    gateway.zoneTimers.clear(id);
    interlockClosedMask[id >> 3] &= (uint8_t) ~(1u << (id & 7));
    saveGatewayState();
    gwRebuildLocalInterlocks();
    return true;
}
bool IrrigationModule::gwApplyProgramUpsert(const Program &p)
{
    const uint8_t zoneId = gateway.scheduler.openZoneOf(p.id);
    if (!gateway.scheduler.upsert(p)) // em execução: upsert aborta, mas quem fecha a zona é a cola
        return false;
    gwStopProgramZone(zoneId);
    saveGatewayState();
    return true;
}
bool IrrigationModule::gwApplyProgramToggle(uint8_t id, bool enabled)
{
    // Localiza o programa atual e re-upsert com enabled ajustado.
    for (size_t i = 0; i < gateway.scheduler.count(); i++) {
        const Program *cur = gateway.scheduler.programAt(i);
        if (cur && cur->id == id) {
            if (cur->enabled == enabled)
                return true; // nada muda: não interromper um programa em execução
            Program np = *cur;
            np.enabled = enabled;
            return gwApplyProgramUpsert(np);
        }
    }
    return false;
}
bool IrrigationModule::gwApplyProgramDelete(uint8_t id)
{
    // Só mexe na saída se o programa EXCLUÍDO for o que está em execução. removeById()
    // já aborta o scheduler internamente, mas não emite o CLOSE de rádio — a cola fecha
    // a zona corrente aqui. Excluir um programa ocioso não deve perturbar outro em curso.
    const uint8_t zoneId = gateway.scheduler.openZoneOf(id);
    if (!gateway.scheduler.removeById(id))
        return false;
    gwStopProgramZone(zoneId);
    saveGatewayState();
    return true;
}
void IrrigationModule::gwRefusalText(const IrrigationWeb::WebCommand &c, char *out, size_t cap)
{
    const char *why = "sem comunicação com a estação: tente de novo";
    const Zone *z = gateway.zones.byId(c.zoneId);
    const HydraulicGroup *member = z ? gateway.groups.byZone(z->id) : nullptr;
    const HydraulicGroup *pumpOf = z ? gwGroupOfPump(z->id) : nullptr;
    if (restartSeq.active()) {
        why = "o gateway está reiniciando";
    } else if (!z) {
        why = "esta zona não existe mais";
    } else if (gateway.interlockEngine.openBlocked(z->id, member ? member->bombaZoneId : 0)) {
        why = "bloqueada por intertravamento";
    } else if (pumpOf) {
        snprintf(out, cap, "abra uma válvula do grupo %s e a bomba liga sozinha", pumpOf->name[0] ? pumpOf->name : "hidráulico");
        return;
    } else if (gwGroupOwnsOutput(z->node, z->tipo, z->index)) {
        why = "esta saída está em uso por um grupo hidráulico";
    } else if (!gwHasOpenSlot(*z)) {
        why = "limite de zonas abertas ao mesmo tempo atingido";
    } else if (isLocalTarget(z->node, nodeDB->getNodeNum())) {
        why = outputRefusal == REASON_BATTERY_LOW   ? "bateria baixa"
              : outputRefusal == REASON_INTERLOCKED ? "bloqueada por intertravamento"
              : outputRefusal == REASON_SAFE_MODE   ? "o gateway está em modo seguro"
                                                    : "esta placa não tem essa saída";
    }
    snprintf(out, cap, "%s", why);
}

bool IrrigationModule::gwRunCommand(const IrrigationWeb::WebCommand &c)
{
    using K = IrrigationWeb::CmdKind;
    if (c.kind == K::APPROVE_PAIRING) {
        if (restartSeq.active())
            return false;
        // Aprovar pareamento pelo painel = mesmo gesto do botão SHORT no gateway:
        // abre a janela de aceite (2 min) para conceder aos anúncios que chegarem.
        // NÃO é commitPairing() (esse é o commit do lado ESTAÇÃO: grava PSK e reinicia).
        // Com a placa dita no pedido, só ela recebe a chave. À distância é obrigatório (MqttPolicy::allowed).
        gatewayPairing.openWindow(millis(), c.node);
        pairingByApp = remoteActor;
        refreshLedMode();
        return true;
    }
    if (c.kind == K::ACK_ALERT) {
        if (c.atMs != 0)
            gateway.alerts.ackMatch(c.node, (AlertType)c.alertType, c.arg, c.atMs); // ack por-alerta (botão)
        else
            gateway.alerts.ackAll(); // sem identidade ⇒ reconhecer todos (legado)
        return true;
    }
    if (c.kind == K::CLOSE_ALL) {
        uint8_t sent = 0;
        return gwCloseAll(sent, true);
    }
    const Zone *z = gateway.zones.byId(c.zoneId);
    if (!z)
        return false;
    const StationEntry *st = gateway.stations.byNode(z->node);
    uint8_t attempts = (st && st->retries > 0) ? st->retries : 3;
    if (c.kind == K::OPEN || c.kind == K::PULSE_TEST) {
        // Comando manual do painel: override explícito do operador — sem supressão de
        // espelho (diferente do gwTick, onde o scheduler cede a zona ao espelho).
        // Fase 6b: bloqueia abertura manual se intertravamento está ativo para esta zona.
        const HydraulicGroup *hg = gateway.groups.byZone(z->id); // bomba bloqueada também recusa: o motor não a ligaria
        if (gateway.interlockEngine.openBlocked(z->id, hg ? hg->bombaZoneId : 0)) {
            auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, z->id, AuditResult::NACK, z->node);
            return false;
        }
        uint16_t dur = c.durationS;
        if (z->maxMin > 0 && dur > (uint16_t)(z->maxMin * 60))
            dur = (uint16_t)(z->maxMin * 60);
        // Fase 7b: zona de grupo vai pelo motor (bomba + coreografia), não válvula direta.
        if (routeZoneToGroup(z->id, true, dur))
            return true;
        if (!gwHasOpenSlot(*z)) { // recusa em vez de fila: abrir muito depois, sem ninguém olhando, é pior
            auditEvent(AuditOrigin::PAINEL, AuditAction::CMD_REJEITADO, z->id, AuditResult::NACK, z->node);
            return false;
        }
        return gwSendValveCmd(z->node, z->index, z->tipo, 1, dur, z->id, attempts) != 0;
    }
    if (c.kind == K::CLOSE) {
        if (routeZoneToGroup(z->id, false, 0) || gwStopGroupOfPump(z->id))
            return true;
        gateway.openGate.cancel(z->id); // libera a vaga e desiste da abertura que ainda a esperava
        return gwSendValveCmd(z->node, z->index, z->tipo, 0, 0, z->id, 1) != 0;
    }
    return false;
}

bool IrrigationModule::gwGroupBusy(uint8_t groupId) const
{
    return gateway.groupEngine.busy(groupId);
}

const HydraulicGroup *IrrigationModule::gwGroupOfPump(uint8_t zoneId) const
{
    for (size_t i = 0; i < gateway.groups.count(); i++) {
        const HydraulicGroup *g = gateway.groups.groupAt(i);
        if (g && g->bombaZoneId == zoneId)
            return g;
    }
    return nullptr;
}

bool IrrigationModule::gwCloseAll(uint8_t &sent, bool everything)
{
    sent = 0;
    // Programas: o corrente e os que esperavam a vez. Horários futuros seguem valendo.
    gateway.scheduler.abort();
    gateway.scheduler.dropQueued();
    gateway.openGate.dropQueued();
    gateway.levelEngine.holdOff(millis());

    // Grupo com ciclo em curso: retira o desejo e o motor faz bomba -> drenagem -> válvulas.
    for (size_t i = 0; i < gateway.groups.count(); i++) {
        if (const HydraulicGroup *g = gateway.groups.groupAt(i))
            gateway.groupEngine.stopNow(g->id);
    }

    // Ordem na fila: bombas, zonas abertas, zonas de estado incerto (a estação pode nem responder).
    enum : uint8_t { RANK_PUMP, RANK_OPEN, RANK_UNSURE, RANK_COUNT };
    bool needRadio = false;
    for (uint8_t rank = 0; rank < RANK_COUNT; rank++) {
        for (size_t i = 0; i < gateway.zones.count(); i++) {
            const Zone *z = gateway.zones.zoneAt(i);
            if (!z || z->node == 0)
                continue;
            uint8_t pendZone = 0, pendAction = 0;
            const bool opening = gateway.tracker.pendingFor(z->node, z->index, z->tipo, pendZone, pendAction) && pendAction == 1;
            const bool open = opening || gwZoneLive(*z).open;
            const HydraulicGroup *pumpOf = gwGroupOfPump(z->id);
            if ((pumpOf ? RANK_PUMP : open ? RANK_OPEN : RANK_UNSURE) != rank || gwZoneKnownClosed(*z))
                continue;
            sent++;
            const bool radio = !isLocalTarget(z->node, nodeDB->getNodeNum());
            needRadio |= radio;
            if (pumpOf && gwGroupBusy(pumpOf->id) && (opening || gateway.groupEngine.pumpOn(pumpOf->id)))
                continue; // o motor desliga
            const HydraulicGroup *member = pumpOf ? nullptr : gateway.groups.byZone(z->id);
            if (member && open && gwGroupBusy(member->id)) {
                gateway.groupEngine.observeActual(member->id, z->id, true); // mesmo aberta por fora, o motor a drena
                continue;
            }
            gateway.tracker.dropOpen(z->node, z->index, z->tipo); // senão o ABRIR seria reenviado enquanto espera a vez
            gateway.openGate.release(z->id);
            const Zone *pump = member ? gateway.zones.byId(member->bombaZoneId) : nullptr;
            const bool waitPump = pump && (gateway.closeQueue.has(pump->id) || !gwZoneKnownClosed(*pump));
            const uint16_t drainS = (waitPump && !restartSeq.hurried()) ? member->stopBeforeCloseS : 0;
            gateway.closeQueue.push(z->id, radio, waitPump ? pump->id : 0, drainS);
        }
    }
    // Pedido de uma pessoa: por último, também as que constam fechadas. O gateway pode não saber de uma aberta.
    for (size_t i = 0; everything && i < gateway.zones.count(); i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        if (z && z->node != 0 && !gateway.closeQueue.has(z->id) && gwZoneKnownClosed(*z))
            gateway.closeQueue.push(z->id, !isLocalTarget(z->node, nodeDB->getNodeNum()), 0, 0);
    }
    LOG_INFO("Irrigation GW: close all, %u zone(s)", sent);
    gwCloseQueueTick();
    return !needRadio || (config.lora.tx_enabled && config.lora.region != meshtastic_Config_LoRaConfig_RegionCode_UNSET);
}

void IrrigationModule::gwCloseQueueTick()
{
    auto pumpState = [this](uint8_t zoneId) {
        const Zone *p = gateway.zones.byId(zoneId);
        if (!p)
            return CloseQueue::Pump::OFF;
        uint8_t zone = 0, action = 0;
        const HydraulicGroup *g = gwGroupOfPump(zoneId);
        if (gateway.closeQueue.has(zoneId) || (g && gwGroupBusy(g->id)) ||
            gateway.tracker.pendingFor(p->node, p->index, p->tipo, zone, action))
            return CloseQueue::Pump::WAIT;
        return gwZoneKnownClosed(*p) ? CloseQueue::Pump::OFF : CloseQueue::Pump::FAILED;
    };
    // Saídas locais saem todas; por rádio, no máximo uma por chamada.
    while (uint8_t id = gateway.closeQueue.next(millis(), gateway.tracker.pendingCount(), pumpState)) {
        const Zone *z = gateway.zones.byId(id);
        if (!z)
            continue;
        const bool radio = !isLocalTarget(z->node, nodeDB->getNodeNum());
        if (!gwSendValveCmd(z->node, z->index, z->tipo, 0, 0, id, CLOSE_ATTEMPTS)) {
            gateway.closeQueue.push(id, radio); // sem pacote livre: volta para a fila
            break;
        }
        if (const HydraulicGroup *hg = gateway.groups.byZone(id))
            gateway.groupEngine.observeActual(hg->id, id, false); // senão o motor a julgaria aberta no próximo ciclo
    }
}

// --- Fase 9: painel de estação (config / remoção / pulso) ---

bool IrrigationModule::gwApplyStationConfig(const IrrigationWeb::StationConfigReq &r, char *err, size_t errCap)
{
    StationEntry *e = gateway.stations.mutableByNode(r.node);
    if (!e) {
        snprintf(err, errCap, "estação inexistente");
        return false;
    }
    if (r.hasName && strcmp(e->name, r.name) != 0) { // não depende da config da estação
        memcpy(e->name, r.name, sizeof(e->name));
        saveGatewayState();
        queueName(r.node, 0);
    }
    if (!r.hasConfig)
        return true;
    IrrigationSettings cfg;
    // Sem blob adotado ainda (§5.4) não há o que editar nem empurrar.
    if (e->desiredEpoch == 0 || !migrateIrrigationSettings(e->blob, sizeof(e->blob), cfg)) {
        snprintf(err, errCap, "%sa estação ainda não enviou a configuração dela", r.hasName ? "só o nome foi salvo: " : "");
        return false;
    }
    cfg.hbMinutes = r.hbMinutes;
    cfg.vbatAvisoCentiV = r.vbatAvisoCentiV;
    cfg.vbatCriticaCentiV = r.vbatCriticaCentiV;
    cfg.latE7 = r.latE7;
    cfg.lonE7 = r.lonE7;
    memcpy(e->blob, &cfg, sizeof(e->blob));
    e->desiredEpoch += 1;   // §5.4: bump → estação fica "pendente" até ACKar o novo epoch
    e->lat = r.latE7 / 100; // ×1e7 (blob) → ×1e5 (exibição do /stations)
    e->lon = r.lonE7 / 100;
    saveGatewayState();
    const StationTelemetry *tel = gateway.telemetry.byNode(r.node);
    gwReconcileEpoch(r.node, tel ? tel->configEpoch : 0); // push imediato do SET_CONFIG (respeita cooldown)
    return true;
}

int IrrigationModule::gwCountZonesForNode(uint32_t node) const
{
    int n = 0;
    for (size_t i = 0; i < gateway.zones.count(); i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        if (z && z->node == node)
            n++;
    }
    return n;
}

bool IrrigationModule::gwRemoveStation(uint32_t node)
{
    if (gwCountZonesForNode(node) > 0)
        return false; // trava: mova as zonas vinculadas primeiro
    if (!gateway.stations.removeByNode(node))
        return false;
    // Limpa cooldown de epoch do nó (telemetria é só-RAM e expira sozinha).
    for (uint8_t i = 0; i < StationRegistry::MAX; i++)
        if (epochCooldowns[i].node == node) {
            epochCooldowns[i] = EpochCooldown{};
        }
    dropName(node);
    gateway.monitor.remove(node); // libera o slot de silêncio/bateria para outra estação
    if (allowlist.remove(node))
        saveAllowlist();
    if (gateway.sensorNames.removeNode(node))
        saveSensorNames();
    gateway.remoteButtons.removeNode(node); // senão os botões dela continuariam a abrir zonas
    for (size_t i = 0; i < _ledCacheCount; i++)
        if (_ledCache[i].node == node)
            _ledCache[i].node = 0; // se voltar, recebe o estado dos LEDs de novo
    farmLeaves.add(node);
    saveFarmLeaves();
    saveGatewayState(); // inclui as associações de botões
    return true;
}

// ---------------------------------------------------------------------------
// Saída de uma estação removida: ela apaga tudo da fazenda. É cooperativo: um nó adulterado pode ignorar o pedido e
// continua com a chave da rede. REQUEST -> CHALLENGE -> CONFIRM -> DONE.
// ---------------------------------------------------------------------------

// O número do nó é o CRC da chave pública dele: recusa uma chave anunciada por outro nó.
static bool keyBelongsToNode(const uint8_t *key, size_t size, uint32_t node)
{
    return size == 32 && crc32Buffer(key, 32) == node;
}

bool IrrigationModule::saveFarmLeaves()
{
    uint8_t buf[FarmLeaveTracker::SERIALIZED_MAX];
    size_t n = farmLeaves.serialize(buf, sizeof(buf));
    return flashWriter.save(GW_LEAVES_PATH, GW_LEAVES_TMP, buf, n);
}

void IrrigationModule::gwFillRemoved(IrrigationWeb::OverviewCtx &c) const
{
    constexpr size_t cap = sizeof(c.removedNodes) / sizeof(c.removedNodes[0]);
    static_assert(cap >= FarmLeaveTracker::MAX, "OverviewCtx::removedNodes too small");
    c.removedCount = (uint8_t)farmLeaves.count();
    for (size_t i = 0; i < farmLeaves.count(); i++)
        c.removedNodes[i] = farmLeaves.nodeAt(i);
}

void IrrigationModule::gwFarmLeaveTick()
{
    // Pareada de novo (ou voltou por importação): deixa de ser uma removida.
    for (size_t i = farmLeaves.count(); i-- > 0;) {
        if (gwKnowsStation(farmLeaves.nodeAt(i))) {
            farmLeaves.remove(farmLeaves.nodeAt(i));
            saveFarmLeaves();
        }
    }
    if (uint32_t node = farmLeaves.takeDue(millis())) {
        // Sem a nossa chave pública ela não lê o pedido, e o próximo anúncio pode demorar horas.
        if (nodeInfoModule)
            nodeInfoModule->sendOurNodeInfo(node, false, channels.getPrimaryIndex(), true);
        sendFarmLeave(node, LEAVE_REQUEST, 0);
    }
}

bool IrrigationModule::sendFarmLeave(uint32_t node, uint8_t kind, uint32_t nonce)
{
    meshtastic_NodeInfoLite_public_key_t key = {0, {0}};
    if (!nodeDB->copyPublicKeyAuthoritative(node, key) || !keyBelongsToNode(key.bytes, key.size, node)) {
        LOG_WARN("Irrigation: no public key for 0x%08x, leave message not sent", node);
        return false;
    }
    meshtastic_MeshPacket *p = newPacket(node);
    if (!p)
        return false;
    p->decoded.payload.size =
        (uint16_t)encodeFarmLeave(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, FarmLeave{kind, nonce});
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return false;
    }
    p->pki_encrypted = true; // sem PKI o Router recusa o envio, em vez de usar a chave da rede
    return txPacket(p);
}

void IrrigationModule::handleFarmLeave(const meshtastic_MeshPacket &mp)
{
    if (!mp.pki_encrypted || !keyBelongsToNode(mp.public_key.bytes, mp.public_key.size, mp.from)) {
        LOG_WARN("Irrigation: unauthenticated leave message from 0x%08x ignored", mp.from);
        return;
    }
    FarmLeave m;
    if (!decodeFarmLeave(mp.decoded.payload.bytes, mp.decoded.payload.size, m))
        return;

    if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY) {
        if (!farmLeaves.contains(mp.from) || gwKnowsStation(mp.from))
            return;
        if (m.kind == LEAVE_CHALLENGE && probeLimiter.allow(millis())) {
            sendFarmLeave(mp.from, LEAVE_CONFIRM, m.nonce);
        } else if (m.kind == LEAVE_DONE) {
            LOG_INFO("Irrigation: removed station 0x%08x reports it is erasing itself", mp.from);
            farmLeaves.remove(mp.from);
            saveFarmLeaves();
        }
        return;
    }

    if ((IrrigationRole)settings.role != IrrigationRole::ESTACAO || settings.boundGateway == 0 ||
        mp.from != settings.boundGateway)
        return;
    if (m.kind == LEAVE_REQUEST) {
        const uint32_t rnd = ((uint32_t)random(0x10000) << 16) | (uint32_t)random(0x10000);
        sendFarmLeave(mp.from, LEAVE_CHALLENGE, farmLeaveAsk.issue(rnd, millis()));
    } else if (m.kind == LEAVE_CONFIRM && farmLeaveAsk.confirm(m.nonce, millis())) {
        LOG_WARN("Irrigation: removed by gateway 0x%08x, erasing farm data", mp.from);
        sendFarmLeave(mp.from, LEAVE_DONE, m.nonce); // antes do reset, que apaga a chave pública do gateway
        farmLeaveDue = true;
    }
}

// ---------------------------------------------------------------------------
// Nome da estação: pode mudar no painel do gateway ou no portal dela. Quem mudou reenvia até o outro lado confirmar.
// ---------------------------------------------------------------------------
const char *IrrigationModule::ownName() const
{
    return farmName[0] ? farmName : owner.short_name;
}

size_t IrrigationModule::ownNameCap() const
{
    return (IrrigationRole)settings.role == IrrigationRole::GATEWAY ? sizeof(farmName) : sizeof(StationEntry::name);
}

bool IrrigationModule::setOwnName(const char *name)
{
    if (factoryResetDone || restartSeq.active())
        return false; // desfaria o reset
    char next[sizeof(farmName)] = {0};
    memcpy(next, name, utf8Fit(name, strlen(name), ownNameCap() - 1));
    if (memcmp(next, farmName, sizeof(next)) == 0)
        return true;
    if (!flashWriter.save(GW_FARM_PATH, GW_FARM_TMP, next, sizeof(next)))
        return false;
    memcpy(farmName, next, sizeof(farmName));
    return true;
}

bool IrrigationModule::portalSetName(const char *name)
{
    if (!setOwnName(name))
        return false;
    if ((IrrigationRole)settings.role == IrrigationRole::ESTACAO)
        queueName(settings.boundGateway, 0);
    return true;
}

void IrrigationModule::queueName(uint32_t node, uint32_t delayMs)
{
    if (!node)
        return;
    dropName(node);
    for (auto &s : nameSends)
        if (!s.node) {
            s = {node, (uint32_t)millis() + delayMs, 0};
            return;
        }
}

void IrrigationModule::dropName(uint32_t node)
{
    for (auto &s : nameSends)
        if (s.node == node)
            s = {};
}

void IrrigationModule::nameTick()
{
    constexpr uint8_t MAX_TRIES = 10; // com o intervalo dobrando de 30 s até 1 h, cerca de 4 h
    for (auto &s : nameSends) {
        if (!s.node || (int32_t)(millis() - s.dueMs) < 0)
            continue;
        if (s.tries >= MAX_TRIES) {
            LOG_WARN("Irrigation: name not confirmed by 0x%08x, giving up", s.node);
            s = {};
            continue;
        }
        sendName(s.node, NAME_SET);
        const uint32_t waitMs = 30000UL << s.tries++;
        s.dueMs = millis() + (waitMs < 3600000UL ? waitMs : 3600000UL);
        return; // um por volta: não enche a fila do rádio
    }
}

bool IrrigationModule::sendName(uint32_t node, uint8_t kind)
{
    StationName m = {};
    m.kind = kind;
    const char *name = farmName;
    if ((IrrigationRole)settings.role == IrrigationRole::GATEWAY) {
        const StationEntry *e = gateway.stations.byNode(node);
        name = e ? e->name : "";
    }
    memcpy(m.name, name, utf8Fit(name, strlen(name), sizeof(m.name) - 1));
    if (!m.name[0]) {
        dropName(node);
        return false;
    }
    meshtastic_MeshPacket *p = newPacket(node);
    if (!p)
        return false;
    p->decoded.payload.size =
        (uint16_t)encodeStationName(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, m);
    if (!p->decoded.payload.size) {
        packetPool.release(p);
        return false;
    }
    return txPacket(p);
}

void IrrigationModule::handleStationName(const meshtastic_MeshPacket &mp, const Header &h)
{
    if (!isToUs(&mp))
        return;
    const bool atGateway = (IrrigationRole)settings.role == IrrigationRole::GATEWAY;
    StationEntry *e = atGateway ? gateway.stations.mutableByNode(mp.from) : nullptr;
    const bool atStation = (IrrigationRole)settings.role == IrrigationRole::ESTACAO && settings.boundGateway != 0 &&
                           mp.from == settings.boundGateway;
    StationName m;
    if (!(e || atStation) || !seqTable.checkAndUpdate(mp.from, h.seq) ||
        !decodeStationName(mp.decoded.payload.bytes, mp.decoded.payload.size, m))
        return;
    if (m.kind == NAME_DONE) {
        if (strcmp(m.name, e ? e->name : farmName) == 0) // senão confirma um nome já trocado: continua a enviar
            dropName(mp.from);
        return;
    }
    if (e) {
        for (const auto &s : nameSends)
            if (s.node == mp.from)
                return; // mudou nos dois lados: vale o do gateway, que já está a caminho
        if (strcmp(e->name, m.name) != 0) {
            memcpy(e->name, m.name, sizeof(e->name));
            saveGatewayState();
        }
    } else {
        if (!setOwnName(m.name))
            return; // sem confirmação, o gateway repete
        dropName(mp.from);
    }
    sendName(mp.from, NAME_DONE);
}

bool IrrigationModule::gwStationPulse(const IrrigationWeb::StationPulseReq &r)
{
    const StationEntry *e = gateway.stations.byNode(r.node);
    if (!e)
        return false;
    // Valida que a saída existe no blob desejado (pino configurado != -1), quando há blob.
    IrrigationSettings cfg;
    if (e->desiredEpoch != 0 && migrateIrrigationSettings(e->blob, sizeof(e->blob), cfg)) {
        if (r.tipo == 1) {
            if (r.index >= IrrigationSettings::MAX_GPO || cfg.pinsGpo[r.index] < 0)
                return false;
        } else {
            if (r.index >= IrrigationSettings::MAX_VALVES || cfg.pinsHbridgeA[r.index] < 0)
                return false;
        }
    }
    if (gwRefuseOutputOpen(r.node, r.tipo, r.index, AuditOrigin::PAINEL))
        return false;
    uint8_t attempts = e->retries > 0 ? e->retries : 3;
    return gwSendValveCmd(r.node, r.index, r.tipo, 1 /*abrir*/, r.durationS, 0 /*sem zona*/, attempts) != 0;
}

// --- Serviço do portal de campo (Fase 5b). Role-agnóstico. ---
void IrrigationModule::portalFillNodeState(IrrigationWeb::NodeStateCtx &out) const
{
    out.role = settings.role;
    out.name = ownName();
    out.boundGateway = settings.boundGateway;
    out.configEpoch = settings.configEpoch;
    out.safeMode = safeMode;
    out.provisioned = provisioned;
    out.numValves = settings.numValves;
    out.numGpos = countGpos(settings);
    out.valveStates = valves.stateBitmap();
    for (uint8_t i = 0; i < sizeof(out.valveRemainS) / sizeof(out.valveRemainS[0]); i++)
        out.valveRemainS[i] = (uint16_t)valves.remainingS(i, millis()); // <= MAX_OPEN_SECONDS
    out.gpoStates = gpos.states();
    out.vbatCentiV = batteryCentiV();
    out.vpanelCentiV = 0; // tensão de painel não medida na estação por enquanto (follow-up)
    out.flags = safeMode ? HB_FLAG_SAFE_MODE : 0;
    out.apSecondsLeft = portal.secondsLeft(millis());
    out.uptimeS = millis() / 1000;
    out.nowEpoch = getValidTime(RTCQualityDevice, false); // UTC real; o portal aplica o fuso ao formatar
    out.hasTime = out.nowEpoch != 0;
    out.gwHeardS = linkHistCount ? (int32_t)((uint32_t)(Time::getMillisMonotonic() / 1000) - linkAtS) : -1;
    out.gwSnrQuarterDb = linkSnrQ;
#if HAS_BLUETOOTH && !MESHTASTIC_EXCLUDE_BLUETOOTH
    out.hasBle = true;
#endif
}

void IrrigationModule::noteGatewayLink(int8_t snrQ, int16_t rssi)
{
    linkSnrQ = snrQ;
    linkRssi = rssi;
    linkAtS = (uint32_t)(Time::getMillisMonotonic() / 1000);
    // normaliza SNR (~ -10..+10 dB → 0..80 quarter-dB deslocado) p/ 0..100 (altura de barra)
    int v = snrQ + 40;
    if (v < 0) v = 0;
    if (v > 80) v = 80;
    linkHist[linkHistHead] = (uint8_t)(v * 100 / 80);
    linkHistHead = (linkHistHead + 1) % 12;
    if (linkHistCount < 12)
        linkHistCount++;
}

void IrrigationModule::portalFillLink(IrrigationWeb::LinkCtx &out) const
{
    out.snrQuarterDb = linkSnrQ;
    out.rssiDbm = linkRssi;
    out.histCount = linkHistCount;
    for (uint8_t i = 0; i < linkHistCount; i++)
        out.hist[i] = linkHist[(linkHistHead + 12 - linkHistCount + i) % 12];
    out.neighborCount = 0;
    size_t total = nodeDB->getNumMeshNodes();
    for (size_t i = 0; i < total && out.neighborCount < 8; i++) {
        meshtastic_NodeInfoLite *n = nodeDB->getMeshNodeByIndex(i);
        if (!n || n->num == nodeDB->getNodeNum())
            continue;
        IrrigationWeb::LinkNeighbor &ln = out.neighbors[out.neighborCount++];
        ln.node = n->num;
        ln.snrQuarterDb = (int8_t)(n->snr * 4);
        ln.hops = n->has_hops_away ? n->hops_away : 0;
        const char *nm = (n->short_name[0]) ? n->short_name : "";
        strncpy(ln.name, nm, sizeof(ln.name) - 1);
        ln.name[sizeof(ln.name) - 1] = 0;
    }
}

// Wizard de 1º boot (§6): grava o papel escolhido e reinicia. Um GATEWAY de fábrica
// gera aqui a PSK AES-256 própria da fazenda (spec §3.2/§6) se o canal ainda não a tem.
// provisioned=true no boot seguinte (config salva) faz o wizard nunca mais reaparecer.
bool IrrigationModule::portalProvision(const IrrigationWeb::ProvisionReq &r)
{
    if (r.role > (uint8_t)IrrigationRole::SERVICO)
        return false;
    if (provisioned) // trocar de papel exige reset de fábrica; repetir o mesmo pedido (resposta perdida) não é erro
        return r.role == settings.role;
    settings.role = r.role;
    if (r.role == (uint8_t)IrrigationRole::GATEWAY) {
        meshtastic_Channel ch = channels.getByIndex(channels.getPrimaryIndex());
        if (ch.settings.psk.size != 32) {
            for (int i = 0; i < 32; i++)
                ch.settings.psk.bytes[i] = (uint8_t)random(256);
            ch.settings.psk.size = 32;
            if (r.hasFarmName) {
                size_t n = strnlen(r.farmName, sizeof(ch.settings.name) - 1);
                while (n > 0 && ((uint8_t)r.farmName[n] & 0xC0) == 0x80)
                    n--; // não corta um caractere acentuado ao meio
                memset(ch.settings.name, 0, sizeof(ch.settings.name));
                memcpy(ch.settings.name, r.farmName, n);
            }
        }
        // Com a chave de fábrica o canal mantém o nome: ele define o hash e a frequência, e as estações novas esperam no
        // canal de fábrica. O nome da fazenda é só o rótulo do painel.
        channels.setChannel(ch);
        channels.onConfigChanged();
        service->reloadConfig(SEGMENT_CHANNELS);
    }
    if (r.hasFarmName && !setOwnName(r.farmName))
        LOG_WARN("Irrigation: name not saved");
    if (!saveIrrigationSettings(settings)) {
        LOG_ERROR("Irrigation: provision failed to persist");
        return false;
    }
    provisioned = true;
    safeMode = false;
    auditEvent(AuditOrigin::SISTEMA, AuditAction::CONFIG_EPOCH, r.role, AuditResult::OK);
    LOG_INFO("Irrigation: provisioned role=%u, rebooting in 3 s", r.role);
    rebootAtMsec = millis() + 3000;
    return true;
}

#if defined(ARCH_ESP32) && !MESHTASTIC_EXCLUDE_WEBSERVER

void IrrigationModule::otaCycleDecompose(bool &anyValve, bool &anyGpo, bool &groupActive)
{
    // Válvulas locais abertas?
    anyValve = false;
    for (uint8_t i = 0; i < settings.numValves; i++)
        if (valves.isOpen(i)) {
            anyValve = true;
            break;
        }
    // GPOs locais ligados?
    anyGpo = false;
    uint8_t ng = countGpos(settings);
    for (uint8_t i = 0; i < ng; i++)
        if (gpos.isOn(i)) {
            anyGpo = true;
            break;
        }
    // Gateway: grupo hidráulico ou programa em execução?
    groupActive = false;
    if (gwIsGateway()) {
        if (gateway.scheduler.runningProgramId() != 0)
            groupActive = true;
        if (!groupActive) {
            for (size_t gi = 0; gi < gateway.groups.count(); gi++) {
                const HydraulicGroup *grp = gateway.groups.groupAt(gi);
                if (grp && gateway.groupEngine.openConfirmedCount(grp->id) > 0) {
                    groupActive = true;
                    break;
                }
            }
        }
    }
}

bool IrrigationModule::otaCycleActive()
{
    bool anyValve, anyGpo, groupActive;
    otaCycleDecompose(anyValve, anyGpo, groupActive);
    return anyValve || anyGpo || groupActive;
}

void IrrigationModule::portalFillOtaStatus(IrrigationWeb::OtaStatusCtx &c)
{
    c.fwVersion = optstr(APP_VERSION);
    const esp_partition_t *part = MeshtasticOTA::getAppPartition();
    c.loaderPresent = (part != nullptr);
    c.loaderBle = false;
    if (part) {
        static esp_app_desc_t desc;
        if (MeshtasticOTA::getAppDesc(part, &desc))
            c.loaderBle = MeshtasticOTA::checkOTACapability(&desc, METHOD_OTA_BLE);
    }
    c.cycleActive = otaCycleActive();
}

bool IrrigationModule::portalOtaArm(const IrrigationWeb::OtaArmReq &r)
{
    // Gate: nunca entrar em OTA com ciclo ativo (o loader não roda o fail-safe de 120 min).
    bool anyValve, anyGpo, groupActive;
    otaCycleDecompose(anyValve, anyGpo, groupActive);
    if (!IrrigationWeb::otaArmAllowed(anyValve, anyGpo, groupActive)) {
        LOG_WARN("Irrigation: OTA recusado — ciclo ativo");
        return false;
    }

    // Preflight do loader.
    const esp_partition_t *part = MeshtasticOTA::getAppPartition();
    if (!part)
        return false;
    static esp_app_desc_t desc;
    if (!MeshtasticOTA::getAppDesc(part, &desc) || !MeshtasticOTA::checkOTACapability(&desc, METHOD_OTA_BLE))
        return false;

    // Defense-in-depth: força-fecha tudo antes de perder o app.
    valves.forceCloseAll();
    driver.flush();
    gpos.allOff();

    if (!MeshtasticOTA::trySwitchToOTA()) {
        LOG_ERROR("Irrigation: trySwitchToOTA falhou");
        return false;
    }
    MeshtasticOTA::saveConfig(&config.network, meshtastic_OTAMode_OTA_BLE, (uint8_t *)r.hash);
    auditEvent(AuditOrigin::PAINEL, AuditAction::OTA_ARM, 0, AuditResult::OK);
    persistAll(nullptr); // o próximo boot já é o loader
    LOG_INFO("Irrigation: OTA armado (BLE), reboot no loader em 2 s");
    rebootAtMsec = millis() + 2000;
    return true;
}

#endif // defined(ARCH_ESP32) && !MESHTASTIC_EXCLUDE_WEBSERVER

void IrrigationModule::portalReboot()
{
    if (gwIsGateway()) { // o boot fecha as saídas locais e esquece os ciclos: parar antes, na ordem segura
        gwRequestRestart(RestartSequence::Goal::REBOOT);
        return;
    }
    rebootAtMsec = millis() + 2000; // reboot limpo, sem apagar config
}

void IrrigationModule::portalFactoryReset()
{
    factoryReset(); // apaga credenciais + agenda reboot; boot seguinte cai no wizard
}

size_t IrrigationModule::gwBuildAlerts(char *buf, size_t cap)
{
    return IrrigationWeb::buildAlerts(gateway.alerts, millis(), buf, cap);
}

// ---------------------------------------------------------------------------
// Sistema restore — importa tabelas de config de um envelope de backup (§5.5).
// NÃO toca PSK/canal nem reinicializa. Das estações só muda o modo das entradas (e as réplicas das regras).
// ---------------------------------------------------------------------------

bool IrrigationModule::gwImportTables(const char *json, size_t len, char *resp, size_t respCap)
{
    // Trocar zonas e grupos sob irrigação deixaria saídas abertas sem quem as feche.
    const char *busy = gateway.groupEngine.anyBusy() ? ERR_GROUP_BUSY
                       : gateway.scheduler.running() ? "programa em execução: feche tudo antes de importar"
                                                     : nullptr;
    for (size_t i = 0; !busy && i < gateway.zones.count(); i++) {
        const Zone &z = *gateway.zones.zoneAt(i);
        if (gwZoneLive(z).open || gwOutputInUse(z)) // aberta, ou com ABRIR a caminho
            busy = "há zona aberta: feche tudo antes de importar";
    }
    if (!busy && gateway.closeQueue.size() != 0)
        busy = "zonas ainda a fechar: aguarde e tente de novo";
    if (busy) {
        snprintf(resp, respCap, "{\"ok\":false,\"errors\":[\"%s\"]}", busy);
        return false;
    }
    IrrigationWeb::ImportCounts c;
    char err[96] = "sem memória: tente de novo";
    std::unique_ptr<IrrigationWeb::ConfigTables> t(new (std::nothrow) IrrigationWeb::ConfigTables);
    bool ok = t != nullptr;
    if (ok) {
        t->zones = gateway.zones;
        t->programs = gateway.scheduler;
        t->interlocks = gateway.interlocks;
        t->groups = gateway.groups;
        t->levels = gateway.levels;
        t->remotes = gateway.remoteButtons;
        t->sensorNames = gateway.sensorNames;
        t->weather = gateway.weatherRules;
        ok = IrrigationWeb::importBackupTables(json, len, *t, c, err, sizeof(err));
    }
    if (!ok) { // nada foi tocado
        snprintf(resp, respCap, "{\"ok\":false,\"errors\":[\"%s\"]}", err);
        return false;
    }

    // Regras de nível primeiro: soltar a bomba de uma regra ainda precisa das zonas e grupos antigos.
    LevelRule oldLevels[LevelControlTable::MAX];
    const size_t nOld = gateway.levels.count();
    for (size_t i = 0; i < nOld; i++)
        oldLevels[i] = *gateway.levels.ruleAt(i);
    gateway.levels = t->levels;
    for (size_t i = 0; i < nOld; i++)
        gwReleaseLevelRule(oldLevels[i]);

    for (uint8_t id = 1; id <= HydraulicGroupTable::MAX; id++)
        if (!t->groups.byId(id))
            gateway.groupEngine.forget(id);
    gateway.zones = t->zones;
    gateway.usage.keepOnly(gateway.zones);
    gateway.scheduler = t->programs;
    gateway.interlocks = t->interlocks;
    gateway.groups = t->groups;
    gateway.remoteButtons = t->remotes;
    gateway.sensorNames = t->sensorNames;
    gateway.weatherRules = t->weather;
    const IrrigationWeb::WeatherConfigParse wcfg = t->weatherCfg;
    const IrrigationWeb::InputConfigTable inputs = t->inputs;
    t.reset();                                   // as gravações abaixo também usam o heap
    gateway.interlockEngine = InterlockEngine{}; // o estado é por posição na tabela, que mudou
    gateway.openGate.dropQueued();
    gateway.zoneTimers.clearAll(); // os ids podem apontar agora para outras saídas
    memset(interlockClosedMask, 0, sizeof(interlockClosedMask));
    for (size_t i = 0; i < gateway.groups.count(); i++)
        gateway.groupEngine.keepMembers(*gateway.groups.groupAt(i));

    ok = saveGatewayState(); // zonas, programas e botões (as estações vão junto, sem mudança)
    ok &= saveInterlocks();
    ok &= saveGroups();
    ok &= saveLevels();
    ok &= saveSensorNames();
    ok &= saveWeatherRules();
    if (wcfg.ok)
        ok &= gwWeatherSetConfig(wcfg.enabled, wcfg.latE7, wcfg.lonE7);
    gwRebuildLocalInterlocks();
    // Depois da tabela de botões, de onde sai a rota de fallback que segue na config de cada estação.
    c.n[IrrigationWeb::SEC_ENTRADAS] = 0;
    for (uint8_t i = 0; i < inputs.n; i++) // estação que este gateway não conhece fica de fora da contagem
        c.n[IrrigationWeb::SEC_ENTRADAS] += gwPushStationInputConfig(inputs.e[i].node, inputs.e[i].modes, inputs.e[i].activeLow);
    gwRefreshFallbackRoutes(true);
    gwSyncLevelInputs();
    // §8.9: audita importação de configuração — CONFIG_EPOCH é a ação existente mais próxima
    // de "substituição em bloco das tabelas de config via painel".
    auditEvent(AuditOrigin::PAINEL, AuditAction::CONFIG_EPOCH, 0, ok ? AuditResult::OK : AuditResult::NACK);
    if (!ok) {
        snprintf(resp, respCap,
                 "{\"ok\":false,\"errors\":[\"restaurado, mas a gravação falhou: ao reiniciar pode perder-se. Repita\"]}");
        return false;
    }
    IrrigationWeb::buildImportResult(c, resp, respCap);
    return true;
}

bool IrrigationModule::portalPulse(const IrrigationWeb::PortalPulseReq &p)
{
    // No gateway não há réplica local das regras: a saída própria passa pelo mesmo veto das zonas.
    if (refuseOwnOutputOpen(0, p.valveId, 0, AuditOrigin::PORTAL_CAMPO))
        return false;
    // Teste de pulso local: abre a válvula com fechamento automático pelo timer fail-safe.
    bool ok = valves.open(p.valveId, p.durationS, settings.maxOpenConfigS, millis()) == ValveController::Result::OK;
    // §8.9: audita pulso solicitado pelo portal de campo.
    auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::PULSO, p.valveId, ok ? AuditResult::OK : AuditResult::NACK);
    if (!ok)
        return false;
    sendEvento(EV_TEST_PULSE);
    return true;
}

bool IrrigationModule::portalCloseValve(uint8_t valveId)
{
    if (gwIsGateway()) {
        // Válvula de um grupo com a bomba ligada: fecha pela sequência do motor, não contra a bomba.
        for (size_t i = 0; i < gateway.zones.count(); i++) {
            const Zone *z = gateway.zones.zoneAt(i);
            if (!z || z->tipo != 0 || z->index != valveId || !isLocalTarget(z->node, nodeDB->getNodeNum()))
                continue;
            const HydraulicGroup *hg = gateway.groups.byZone(z->id);
            if (hg && gateway.groupEngine.pumpOn(hg->id)) {
                routeZoneToGroup(z->id, false, 0);
                auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::FECHAR, valveId, AuditResult::OK);
                return true;
            }
        }
    }
    const bool ok = valves.close(valveId) == ValveController::Result::OK;
    auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::FECHAR, valveId, ok ? AuditResult::OK : AuditResult::NACK);
    return ok;
}

bool IrrigationModule::portalRunNetCommand(const IrrigationWeb::NetCommand &c)
{
    // Ação desconhecida (só 0=fechar, 1=abrir): rejeita — não trata silenciosamente como fechar.
    if (c.action != 0 && c.action != 1) {
        auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::CMD_REJEITADO, REASON_BAD_PAYLOAD, AuditResult::NACK);
        return false;
    }
    if (gwIsGateway()) {
        // Modo seguro: não abre (mesmo intertravamento de handleCmdValvula). Fechar continua permitido.
        if (safeMode && c.action == 1) {
            auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::ABRIR, c.zoneId, AuditResult::NACK);
            return false;
        }
        // Este nó é o gateway: aplica local sem rádio (reusa a validação de zona do gateway).
        const Zone *z = gateway.zones.byId(c.zoneId);
        if (!z) {
            auditEvent(AuditOrigin::PORTAL_CAMPO, c.action == 1 ? AuditAction::ABRIR : AuditAction::FECHAR,
                       c.zoneId, AuditResult::NACK);
            return false;
        }
        const StationEntry *st = gateway.stations.byNode(z->node);
        uint8_t attempts = (st && st->retries > 0) ? st->retries : 3;
        bool sent;
        if (c.action == 1) {
            // Fase 6b: bloqueia abertura via portal se intertravamento está ativo para esta zona.
            const HydraulicGroup *hg = gateway.groups.byZone(z->id);
            if (gateway.interlockEngine.openBlocked(z->id, hg ? hg->bombaZoneId : 0)) {
                auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::CMD_REJEITADO, z->id, AuditResult::NACK, z->node);
                return false;
            }
            uint16_t dur = c.durationS;
            if (z->maxMin > 0 && dur > (uint16_t)(z->maxMin * 60))
                dur = (uint16_t)(z->maxMin * 60);
            if (routeZoneToGroup(z->id, true, dur)) {
                auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::ABRIR, c.zoneId, AuditResult::OK);
                return true;
            }
            if (!gwHasOpenSlot(*z)) {
                auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::CMD_REJEITADO, z->id, AuditResult::NACK, z->node);
                return false;
            }
            sent = gwSendValveCmd(z->node, z->index, z->tipo, 1, dur, z->id, attempts, AuditOrigin::PORTAL_CAMPO) != 0;
        } else {
            if (routeZoneToGroup(z->id, false, 0) || gwStopGroupOfPump(z->id)) {
                auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::FECHAR, c.zoneId, AuditResult::OK);
                return true;
            }
            gateway.openGate.cancel(z->id); // libera a vaga e desiste da abertura que ainda a esperava
            sent = gwSendValveCmd(z->node, z->index, z->tipo, 0, 0, z->id, 1, AuditOrigin::PORTAL_CAMPO) != 0;
        }
        // §8.9: audita comando de rede via portal (gateway aplica localmente).
        auditEvent(AuditOrigin::PORTAL_CAMPO, c.action == 1 ? AuditAction::ABRIR : AuditAction::FECHAR, c.zoneId,
                   sent ? AuditResult::OK : AuditResult::NACK);
        return sent;
    }
    // Nó de campo: encaminha ao gateway vinculado por rádio.
    if (settings.boundGateway == 0) {
        auditEvent(AuditOrigin::PORTAL_CAMPO, c.action == 1 ? AuditAction::ABRIR : AuditAction::FECHAR,
                   c.zoneId, AuditResult::NACK);
        return false;
    }
    IrrigationProto::RemoteCmd m = {};
    m.zoneId = c.zoneId;
    m.action = c.action;
    m.durationS = c.durationS;
    meshtastic_MeshPacket *p = newPacket(settings.boundGateway);
    if (p)
        p->decoded.payload.size =
            (uint16_t)IrrigationProto::encodeRemoteCmd(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, m);
    if (!p || !p->decoded.payload.size) {
        if (p)
            packetPool.release(p);
        // §8.9: falha de encode ou pool esgotado = rejeição local.
        auditEvent(AuditOrigin::PORTAL_CAMPO, c.action == 1 ? AuditAction::ABRIR : AuditAction::FECHAR,
                   c.zoneId, AuditResult::NACK);
        return false;
    }
    txPacket(p);
    // §8.9: TX despachado ao gateway — OK = rádio TX enviado (sem confirmação end-to-end aqui).
    auditEvent(AuditOrigin::PORTAL_CAMPO, c.action == 1 ? AuditAction::ABRIR : AuditAction::FECHAR,
               c.zoneId, AuditResult::OK);
    return true;
}

uint8_t IrrigationModule::gwOwnSensors(IrrigationWeb::GwSensorItem *out, uint8_t cap) const
{
    IrrigationProto::SensorReading rs[IrrigationSettings::MAX_SENSORS];
    const size_t n = sampler.readings(rs);
    uint8_t count = 0;
    for (size_t i = 0; i < n && count < cap; i++) {
        const char *nm = gateway.sensorNames.get(nodeDB->getNodeNum(), rs[i].id);
        IrrigationWeb::GwSensorItem &item = out[count++];
        item.idx = rs[i].id;
        item.tipo = rs[i].tipo;
        item.valueCenti = rs[i].valueCenti;
        item.name = nm ? nm : "";
    }
    return count;
}

void IrrigationModule::portalFillSensors(IrrigationWeb::PortalSensorsCtx &out) const
{
    IrrigationProto::SensorReading rs[IrrigationSettings::MAX_SENSORS];
    size_t n = sampler.readings(rs);
    out.count = (uint8_t)n;
    for (size_t i = 0; i < n; i++) {
        out.items[i].id = rs[i].id;
        out.items[i].tipo = rs[i].tipo;
        out.items[i].valueCenti = rs[i].valueCenti;
        // unidade vem do slot correspondente no pin map (rs[i].id = índice do slot)
        out.items[i].unidade = (rs[i].id < IrrigationSettings::MAX_SENSORS) ? settings.sensores[rs[i].id].unidade : 0;
    }
}

bool IrrigationModule::portalGpo(const IrrigationWeb::PortalGpoReq &r)
{
    // Intertravamento: modo seguro nunca liga (mesma regra de handleCmdGpo/portalPulse).
    if (r.action == 1 && safeMode) {
        auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::CMD_REJEITADO, REASON_SAFE_MODE, AuditResult::NACK);
        return false;
    }
    // Biestável (durationS==0 ao ligar) exige confirmação extra da UI (§8.11).
    if (r.action == 1 && r.durationS == 0 && !r.confirm) {
        auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::CMD_REJEITADO, REASON_BAD_PAYLOAD, AuditResult::NACK);
        return false;
    }
    if (r.action == 1 && refuseOwnOutputOpen(1, r.gpoId, 0, AuditOrigin::PORTAL_CAMPO))
        return false;
    GpoController::Result res = gpos.command(r.gpoId, r.action, r.durationS, millis());
    bool ok = (res == GpoController::Result::OK);
    auditEvent(AuditOrigin::PORTAL_CAMPO, r.action ? AuditAction::GPO_ON : AuditAction::GPO_OFF, r.gpoId,
               ok ? AuditResult::OK : AuditResult::NACK);
    return ok;
}

void IrrigationModule::portalGetCoords(IrrigationWeb::PortalCoords &out) const
{
    out.latE7 = settings.latE7;
    out.lonE7 = settings.lonE7;
}

bool IrrigationModule::portalSetCoords(const IrrigationWeb::PortalCoords &c)
{
    settings.latE7 = c.latE7;
    settings.lonE7 = c.lonE7;
    // Coordenada é local (§8.8): NÃO incrementa config_epoch.
    return savePortalSettings(settings);
}

// Um arquivo gravado antes de o nó ter papel faria o próximo boot pular o assistente (§6): até lá a mudança fica em
// RAM, e portalProvision grava tudo junto.
bool IrrigationModule::savePortalSettings(const IrrigationSettings &s)
{
    if (factoryResetDone || restartSeq.active())
        return false; // desfaria a marca do reset
    return safeMode || saveIrrigationSettings(s);
}

bool IrrigationModule::portalRestoreConfig(const char *json, size_t len, uint32_t &newEpochOut)
{
    IrrigationSettings merged = settings; // geridos preservados pelo parse
    IrrigationWeb::ParseResult r = IrrigationWeb::parseStationConfig(json, len, merged);
    if (!r.ok)
        return false;
    newEpochOut = localEditEpoch(settings.configEpoch);
    merged = mergeRemoteConfig(merged, newEpochOut); // força role/boundGateway, seta epoch, clampa
    if (!savePortalSettings(merged))
        return false;
    activateSettings(merged);
    // Reporta o novo epoch ao gateway (= "o gateway é avisado").
    if ((IrrigationRole)settings.role == IrrigationRole::ESTACAO)
        requestSettledHeartbeat();
    else
        sendHeartbeat();
    auditEvent(AuditOrigin::PORTAL_CAMPO, AuditAction::CONFIG_EPOCH, 0, AuditResult::OK);
    return true;
}

bool IrrigationModule::routeZoneToGroup(uint8_t zoneId, bool open, uint16_t durationS)
{
    const HydraulicGroup *hg = gateway.groups.byZone(zoneId);
    if (!hg)
        return false; // zona livre — chamador segue caminho direto/OpenGate
    if (open) {
        // Intertravamento: zona ou bomba bloqueada não entra no desejado (mesma política do scheduler).
        if (restartSeq.active() || gateway.interlockEngine.openBlocked(zoneId, hg->bombaZoneId)) {
            const Zone *z = gateway.zones.byId(zoneId);
            auditEvent(AuditOrigin::INTERTRAVAMENTO, AuditAction::CMD_REJEITADO, zoneId,
                       AuditResult::NACK, z ? z->node : 0);
        } else {
            gateway.groupEngine.setDesired(hg->id, zoneId, true, durationS);
        }
    } else {
        gateway.groupEngine.setDesired(hg->id, zoneId, false, 0);
    }
    return true;
}

uint32_t IrrigationModule::gwSensorStaleMs(uint32_t node) const
{
    const StationEntry *st = gateway.stations.byNode(node);
    uint16_t silencioMin = st ? st->silencioAlertaMin : StationEntry{}.silencioAlertaMin;
    IrrigationSettings cfg; // sem config adotada: valores de fábrica
    if (st && st->desiredEpoch != 0)
        migrateIrrigationSettings(st->blob, sizeof(st->blob), cfg);
    uint32_t hbMin = cfg.hbMinutes;
    // Canal congestionado: a estação espaça os heartbeats pelo mesmo fator.
    if (cfg.hbBackoffEnabled() && airTime)
        hbMin *= IrrigationAirtime::hbBackoffFactor(airTime->channelUtilizationPercent());
    return sensorStaleAfterMs(silencioMin, (uint16_t)(hbMin > 0x5555 ? 0x5555 : hbMin));
}

// Teto de abertura configurado na estação (ValveController::open o aplica por cima do comando); 0 = nenhum.
static uint16_t stationMaxOpenS(const StationEntry *st)
{
    IrrigationSettings cfg;
    if (!st || st->desiredEpoch == 0 || !migrateIrrigationSettings(st->blob, sizeof(st->blob), cfg))
        return 0;
    return cfg.maxOpenConfigS;
}

uint16_t IrrigationModule::gwStationHbMinutes(uint32_t node) const
{
    const StationEntry *st = gateway.stations.byNode(node);
    IrrigationSettings cfg; // sem config adotada: valores de fábrica
    if (st && st->desiredEpoch != 0)
        migrateIrrigationSettings(st->blob, sizeof(st->blob), cfg);
    return cfg.hbMinutes;
}

// Decisão §2: loop principal do gateway — scheduler, espelho, retries, silêncio.
void IrrigationModule::gwTick()
{
    // Drena ACKs sintéticos do drive local: confirma DEPOIS que o loop de emissão
    // do motor de grupos registrou noteSent (evita reentrância).
    for (uint8_t i = 0; i < pendingLocalAckCount; i++)
        confirmLocalCommand(pendingLocalAck[i]);
    pendingLocalAckCount = 0;
    gateway.zoneTimers.tick(millis());
    if (const uint32_t lost = flashWriter.lostWrites(); lost != lostWritesSeen) {
        lostWritesSeen = lost; // a resposta ao painel saiu antes da gravação: só o alerta conta que ela falhou
        gateway.alerts.pushUnique({AlertType::GRAVACAO, 0, 0, millis()});
    }
    if (!restartSeq.active())
        gwAutomationTick();
    gwActuationTick();
}

void IrrigationModule::gwAutomationTick()
{
    // --- Fase 6b: motor de intertravamentos — avaliação 1×/tick, antes do scheduler ---
    {
        // Monta snapshot de sensores a partir do cache de telemetria das estações.
        SensorSnapshot snaps[StationTelemetryCache::MAX * IrrigationProto::HB_MAX_SENSORS + IrrigationSettings::MAX_SENSORS];
        size_t ns = 0;
        for (size_t i = 0; i < StationTelemetryCache::MAX; i++) {
            const StationTelemetry *t = gateway.telemetry.entryAt(i);
            if (!t || !t->node)
                continue;
            const bool stale = t->sensorCount > 0 && Throttle::hasElapsed(t->atMs, gwSensorStaleMs(t->node));
            for (uint8_t k = 0; k < t->sensorCount && k < IrrigationProto::HB_MAX_SENSORS; k++)
                snaps[ns++] = SensorSnapshot{
                    t->node, t->sensors[k].id, true, t->sensors[k].valueCenti != 0, (int32_t)t->sensors[k].valueCenti, stale};
        }
        // Sensores ligados ao próprio gateway: lidos aqui, sem heartbeat.
        IrrigationProto::SensorReading own[IrrigationSettings::MAX_SENSORS];
        size_t nOwn = sampler.readings(own);
        for (size_t k = 0; k < nOwn; k++)
            snaps[ns++] =
                SensorSnapshot{nodeDB->getNodeNum(), own[k].id, true, own[k].valueCenti != 0, (int32_t)own[k].valueCenti, false};
        // Avalia regras; cap == 0 = sem limite de simultaneidade.
        uint8_t cap = gateway.interlockEngine.evaluate(gateway.interlocks, snaps, ns);
        gateway.openGate.setCap(cap);
        gwSyncOpenGate(); // conta o que está aberto de fato, por qualquer origem

        // fechar_e_bloquear: fecha zona na BORDA DE SUBIDA (evita spam rádio por tick).
        // interlockClosedMask é um bitmap de 256 bits indexado por zoneId.
        for (size_t i = 0; i < gateway.zones.count(); i++) {
            const Zone *z = gateway.zones.zoneAt(i);
            if (!z)
                continue;
            ZoneVerdict v = gateway.interlockEngine.zoneVerdict(z->id);
            uint8_t byteIdx = z->id >> 3;
            uint8_t bitMask = (uint8_t)(1u << (z->id & 0x07));
            bool jaFechada = (interlockClosedMask[byteIdx] & bitMask) != 0;
            if (v.deveFechar) {
                if (!jaFechada) {
                    // Fase 7a: zona de grupo hidráulico é fechada PELO MOTOR (sequência bomba-off
                    // -> válvula, ordem hidráulica correta). Fechar direto na estação faria o motor
                    // reabri-la no próximo tick (wanted ainda true), quicando o intertravamento.
                    const HydraulicGroup *hg = gateway.groups.byZone(z->id);
                    if (hg) {
                        if (gateway.groupEngine.wants(hg->id, z->id))
                            resolveZoneFeedback(z->id, false); // senão o ACK do FECHAR confirmaria o botão que abriu
                        gateway.groupEngine.setDesired(hg->id, z->id, false, 0);
                        gateway.groupEngine.skipBridge(hg->id); // última zona: não segura a válvula pelo tempo mínimo
                    } else {
                        uint8_t pendZone = 0, pendAction = 0;
                        if (gateway.tracker.pendingFor(z->node, z->index, z->tipo, pendZone, pendAction) && pendAction == 1)
                            resolveZoneFeedback(pendZone, false);
                        // Borda de subida: envia FECHAR direto (zona não agrupada).
                        if (!gwSendValveCmd(z->node, z->index, z->tipo, 0, 0, z->id, INTERLOCK_CLOSE_ATTEMPTS,
                                            AuditOrigin::INTERTRAVAMENTO))
                            continue; // nada foi enviado: a borda segue aberta e o próximo tick tenta de novo
                    }
                    auditEvent(AuditOrigin::INTERTRAVAMENTO, AuditAction::FECHAR, z->id, AuditResult::OK, z->node);
                    interlockClosedMask[byteIdx] |= bitMask;
                }
            } else {
                // Intertravamento desarmado: libera para reabrir.
                interlockClosedMask[byteIdx] &= (uint8_t)(~bitMask);
            }
        }
    }

    // --- Controle de nível por boia (enchimento) — após intertravamentos ---
    gwLevelTick(millis());
    gwUsageTick(millis());

    // --- Scheduler (programa/cronograma) ---
    // RTC-OPTIONAL: se não há RTC válido, idle com LOG_WARN 1×/h.
    uint32_t epochLocal = 0;
    bool hasRtc = computeLocalSecs(epochLocal);
    if (!hasRtc) {
        if (millis() - lastRtcWarnMs > 3600000U) {
            LOG_WARN("Irrigation GW: no valid RTC — scheduler idle");
            lastRtcWarnMs = millis();
        }
    } else {
        // Drena ações do scheduler até NONE.
        for (;;) {
            SchedAction a = gateway.scheduler.tick(epochLocal);
            if (a.type == SchedAction::Type::NONE)
                break;
            const Zone *z = gateway.zones.byId(a.zoneId);
            if (!z) {
                LOG_WARN("Irrigation GW: scheduler zone %u not found", a.zoneId);
                continue;
            }
            // --- Gate de supressão climática (Open-Meteo) — fail-open por design ---
            if (a.type == SchedAction::Type::OPEN) {
                WeatherVerdict wv = weatherVerdictForZone(a.zoneId);
                if (wv.suppress) {
                    LOG_INFO("Irrigation GW: OPEN zona=%u suprimido por clima (regra %u)", a.zoneId, wv.ruleId);
                    auditEvent(AuditOrigin::CLIMA, AuditAction::CMD_SUPRIMIDO, a.zoneId, AuditResult::OK, z->node);
                    continue; // não abre; próximo tick reavalia (fail-open embutido)
                }
            }
            // --- Fase 7a/7b: zonas de grupo são orquestradas pelo motor (roteamento único) ---
            if (a.type == SchedAction::Type::OPEN) {
                uint16_t durG = a.durationS;
                if (z->maxMin > 0 && durG > (uint16_t)(z->maxMin * 60))
                    durG = (uint16_t)(z->maxMin * 60);
                if (routeZoneToGroup(a.zoneId, true, durG))
                    continue;
            } else { // CLOSE
                if (routeZoneToGroup(a.zoneId, false, 0))
                    continue;
                const HydraulicGroup *pumpOf = gwGroupOfPump(a.zoneId);
                if (pumpOf && gwGroupBusy(pumpOf->id))
                    continue; // a etapa nunca pôde abrir esta bomba: não para o ciclo do grupo
            }
            if (a.type == SchedAction::Type::OPEN) {
                // Clamp pela maxMin da zona (scheduler já conhece durationS).
                uint16_t dur = a.durationS;
                if (z->maxMin > 0 && dur > (uint16_t)(z->maxMin * 60))
                    dur = (uint16_t)(z->maxMin * 60);
                // Retries: obtém da entrada de registro da estação (default 3).
                const StationEntry *stEntry = gateway.stations.byNode(z->node);
                uint8_t attempts = (stEntry && stEntry->retries > 0) ? stEntry->retries : 3;
                // Fase 6b: verifica bloqueio por intertravamento antes de abrir.
                ZoneVerdict sv = gateway.interlockEngine.zoneVerdict(a.zoneId);
                if (sv.bloqueada) {
                    auditEvent(AuditOrigin::INTERTRAVAMENTO, AuditAction::CMD_REJEITADO, a.zoneId,
                               AuditResult::NACK, z->node);
                    // Não abre; se a regra persistir, continuará bloqueado no próximo tick.
                } else if (gwHasOpenSlot(*z)) {
                    gwSendValveCmd(z->node, z->index, z->tipo, 1, dur, a.zoneId, attempts, AuditOrigin::CRONOGRAMA);
                } else {
                    gateway.openGate.request(a.zoneId, dur); // sem vaga: espera na fila até o fim da etapa
                }
            } else { // CLOSE
                // A etapa acabou à espera de vaga: não regou, e não pode abrir fora do horário.
                if (gateway.openGate.isQueued(a.zoneId))
                    auditEvent(AuditOrigin::CRONOGRAMA, AuditAction::CMD_REJEITADO, a.zoneId, AuditResult::NACK, z->node);
                gateway.openGate.cancel(a.zoneId);
                gwSendValveCmd(z->node, z->index, z->tipo, 0, 0, a.zoneId, 1, AuditOrigin::CRONOGRAMA);
            }
        }
    }

    while (uint8_t skippedId = gateway.scheduler.takeSkipped()) {
        LOG_WARN("Irrigation GW: program %u skipped, dropped from queue", skippedId);
        auditEvent(AuditOrigin::CRONOGRAMA, AuditAction::CMD_REJEITADO, skippedId, AuditResult::NACK);
    }

    // --- Supressão meteorológica: tick do client (2×/dia + seed pós-boot) ---
    {
#if defined(ARCH_ESP32)
        bool staUp = WiFi.isConnected();
#else
        bool staUp = false;
#endif
        if (weatherClient.tick(gateway.weatherConfig, epochLocal, staUp, gateway.weatherCache))
            LOG_INFO("Weather: cache atualizado (12h=%u cmm, prob=%u%%)",
                     gateway.weatherCache.chuvaPrevista12hCenti, gateway.weatherCache.probChuvaPct);
    }

    // --- Fase 6b: drena a fila de simultaneidade enquanto houver capacidade ---
    {
        OpenGate::Pending p;
        gwSyncOpenGate(); // inclui o que o nível e o cronograma abriram neste tick
        while ((p = gateway.openGate.nextAdmittable()).zoneId != 0) {
            const Zone *qz = gateway.zones.byId(p.zoneId);
            if (!qz)
                continue; // zona removida enquanto na fila
            if (gateway.interlockEngine.zoneVerdict(p.zoneId).bloqueada) {
                auditEvent(AuditOrigin::INTERTRAVAMENTO, AuditAction::CMD_REJEITADO, p.zoneId, AuditResult::NACK, qz->node);
                continue; // bloqueou nesse meio-tempo — descarta da fila
            }
            gateway.openGate.request(p.zoneId, p.durationS); // registra a abertura no slot
            gwSendValveCmd(qz->node, qz->index, qz->tipo, 1, p.durationS, p.zoneId, 1, AuditOrigin::CRONOGRAMA);
        }
    }
}

void IrrigationModule::gwActuationTick()
{
    // --- Fase 7a: motor de grupos hidráulicos ---
    {
        for (size_t i = 0; i < gateway.groups.count(); i++)
            if (const HydraulicGroup *hg = gateway.groups.groupAt(i)) {
                const bool blocked = hg->bombaZoneId != 0 && gateway.interlockEngine.zoneVerdict(hg->bombaZoneId).bloqueada;
                gateway.groupEngine.setPumpBlocked(hg->id, blocked);
                // O tick() abaixo desiste destes pedidos: o botão do gateway que ainda esperava recebe FALHA.
                for (uint8_t k = 0; blocked && k < hg->zoneCount && k < 8; k++)
                    if (gateway.groupEngine.wants(hg->id, hg->zoneIds[k]))
                        resolveZoneFeedback(hg->zoneIds[k], false);
            }
        GroupEmit emits[HydraulicGroupEngine::MAX_GROUPS * 2];
        size_t ne = gateway.groupEngine.tick(gateway.groups, gateway.zones, millis(), emits,
                                             sizeof(emits) / sizeof(emits[0]));
        for (size_t i = 0; i < ne; i++) {
            const GroupEmit &em = emits[i];
            const StationEntry *st = gateway.stations.byNode(em.node);
            uint8_t attempts = (st && st->retries > 0) ? st->retries : 3;
            const uint16_t stationMaxS = (em.action == 1 && em.tipo == 0) ? stationMaxOpenS(st) : 0;
            if (stationMaxS != 0)
                gateway.groupEngine.limitOpen(em.node, em.zoneId, stationMaxS);
            uint32_t seq = gwSendValveCmd(em.node, em.index, em.tipo, em.action, em.durationS, em.zoneId, attempts,
                                          AuditOrigin::GRUPO_HIDRAULICO);
            if (seq == 0) {
                // encode/alloc falhou: tick() já armou pend.inUse=true; limpa para que o próximo tick reemita
                gateway.groupEngine.onCmdFailed(em.node, em.zoneId, em.action);
                continue;
            }
            gateway.groupEngine.noteSent(em.node, em.zoneId, em.action, seq);
            auditEvent(AuditOrigin::GRUPO_HIDRAULICO, em.action ? AuditAction::ABRIR : AuditAction::FECHAR,
                       em.zoneId, AuditResult::OK, em.node);
        }
        HydraulicGroupEngine::GroupAlert ga;
        while (gateway.groupEngine.takeAlert(ga)) {
            uint32_t arg = 0;
            if (HydraulicGroupEngine::alertArg(ga, arg) && gateway.alerts.pushUnique({AlertType::GRUPO, 0, arg, millis()}))
                auditEvent(AuditOrigin::GRUPO_HIDRAULICO, AuditAction::CMD_REJEITADO, ga.zoneId, AuditResult::NACK, 0);
        }
    }

    gwCloseQueueTick(); // "fechar tudo" em andamento

    // --- Retries (tracker) ---
    for (;;) {
        CommandTracker::Retry r = gateway.tracker.poll(millis());
        if (r.what == CommandTracker::Retry::What::NONE)
            break;
        if (restartSeq.active() && r.action == 1)
            r.what = CommandTracker::Retry::What::FAILED; // a fechar para reiniciar: um ABRIR sem resposta não se repete
        if (r.what == CommandTracker::Retry::What::RESEND) {
            LOG_DEBUG("Irrigation GW: RESEND node=0x%08x zone=%u attempts_left=%u", r.node, r.zoneId, r.attemptsLeft);
            meshtastic_MeshPacket *p = newPacket(r.node);
            if (!p) {
                // Conta como tentativa perdida no ar: tenta em 8 s e, esgotando, cai no FAILED abaixo.
                gateway.tracker.retrack(++txSeq, r, millis());
                continue;
            }
            if (r.tipo == 1) {
                CmdGpo cmd = {};
                cmd.gpoId = r.index;
                cmd.action = r.action;
                cmd.durationS = r.durationS;
                p->decoded.payload.size = (uint16_t)encodeCmdGpo(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, cmd);
            } else {
                CmdValvula cmd = {};
                cmd.valveId = r.index;
                cmd.action = r.action;
                cmd.durationS = r.durationS;
                p->decoded.payload.size = (uint16_t)encodeCmdValvula(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, cmd);
            }
            if (!p->decoded.payload.size) {
                packetPool.release(p);
                gateway.alerts.push({AlertType::CMD_FAIL, r.node, 0xFF, millis()}); // 0xFF = falha interna de encode
            } else {
                txPacket(p);
                gateway.tracker.retrack(txSeq, r, millis());
                // O ACK do reenvio traz o seq novo: sem isto o motor não o reconhece e o grupo trava.
                gateway.groupEngine.noteSent(r.node, r.zoneId, r.action, txSeq);
            }
        } else { // FAILED
            LOG_WARN("Irrigation GW: CMD_FAIL node=0x%08x zone=%u — alerting", r.node, r.zoneId);
            auditZoneCommand((AuditOrigin)r.origin, r.tipo, r.action, r.zoneId, r.index, AuditResult::TIMEOUT, r.node, 0);
            Alert a;
            a.type = AlertType::CMD_FAIL;
            a.node = r.node;
            a.arg = r.zoneId;
            a.atMs = millis();
            gateway.alerts.pushUnique(a); // o motor de grupos insiste: a mesma falha volta a cada ~24 s
            // Fase 7a: notifica o motor de grupos p/ tratar falha de comando da zona.
            gateway.groupEngine.onCmdFailed(r.node, r.zoneId, r.action);
            resolveZoneFeedback(r.zoneId, false);
        }
    }

    // --- Silêncio por estação (itera o registry diretamente, não em paralelo à allowlist) ---
    for (size_t i = 0; i < gateway.stations.count(); i++) {
        const StationEntry *entry = gateway.stations.nodeAt(i);
        if (!entry)
            break;
        uint32_t silMs = (uint32_t)entry->silencioAlertaMin * 60000UL;
        Alert a;
        if (gateway.monitor.checkSilence(entry->node, silMs, millis(), a)) {
            gateway.alerts.push(a);
            LOG_WARN("Irrigation GW: SILENT node=0x%08x", entry->node);
        }
    }

    // Modo Remoto: refresh periódico dos LEDs de estado compartilhado.
    // Garante que alterações por scheduler, grupos, fail-safe ou heartbeat de estação
    // repintem a botoeira-nó corretamente. gwPushRemoteLed() é change-driven (_ledCache
    // suprime RF quando o bitmap não mudou), então chamar a cada tick é barato.
    if (gateway.remoteButtons.count() > 0)
        gwPushRemoteLed();
}

// Preenche os campos de rota de fallback P2P de `cfg` (config de UMA estação `stationNode`)
// a partir das associações de botoeira + zonas + grupos do gateway. Chamado no momento do
// push de SET_CONFIG. Deixa campos zerados/"nenhum" quando não há fallback (zona grupo,
// zona ausente, ou entrada sem associação).
void IrrigationModule::gwOverlayFallbackRoute(uint32_t stationNode, IrrigationSettings &cfg)
{
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++) {
        // default: sem fallback / "nenhum"
        setBtnFallbackMinutes(cfg, i, 0);
        cfg.btnFallbackNode[i] = 0;
        cfg.btnFallbackOutId[i] = 0;
        cfg.btnFallbackKind = (uint8_t)((cfg.btnFallbackKind & ~(0x3u << (2 * i))) | (0x3u << (2 * i)));
        const RemoteAssoc *hits[RemoteButtonTable::MAX];
        size_t k = gateway.remoteButtons.findByTrigger(stationNode, i, hits, RemoteButtonTable::MAX);
        if (k == 0)
            continue;
        const RemoteAssoc *a = hits[0];
        if (!a->enabled)
            continue;
        const Zone *z = gateway.zones.byId(a->targetZoneId);
        if (!z)
            continue;
        // Também sem rota direta: a estação renova o ABRIR conforme este prazo. Várias zonas: vale o menor.
        uint16_t minutes = 0;
        for (size_t j = 0; j < k; j++) {
            const Zone *t = hits[j]->enabled ? gateway.zones.byId(hits[j]->targetZoneId) : nullptr;
            if (!t)
                continue;
            uint16_t m = t->padraoMin > 0 ? t->padraoMin : FALLBACK_DEFAULT_MIN;
            if (t->maxMin > 0 && m > t->maxMin)
                m = t->maxMin;
            minutes = (minutes == 0 || m < minutes) ? m : minutes;
        }
        setBtnFallbackMinutes(cfg, i, minutes);
        const bool isGroup = gateway.groups.byZone(z->id) || gwGroupOfPump(z->id); // a bomba sozinha, nunca
        bool fwOk = true; // TODO(follow-up): gate on target node survey APP_FW_VERSION>=0x0900.
                          // Old node receiving action==2 falls into the close path (safe direction).
        FallbackRoute r = compileFallbackRoute(z->node, z->index, z->tipo, isGroup, fwOk);
        if (r.node == 0)
            continue; // grupo/zona inválida → mantém "nenhum"
        cfg.btnFallbackNode[i] = r.node;
        cfg.btnFallbackOutId[i] = r.outputId;
        cfg.btnFallbackKind = (uint8_t)((cfg.btnFallbackKind & ~(0x3u << (2 * i))) | ((r.kind & 0x3u) << (2 * i)));
    }
    cfg.remoteFallbackMs = 0; // usa o default compilado (REMOTE_FALLBACK_DEFAULT_MS)
    gwOverlayGroupPumps(stationNode, cfg);
}

// Segue no mesmo passo das rotas P2P porque muda com as mesmas edições: grupo, zona, importação e config adotada.
void IrrigationModule::gwOverlayGroupPumps(uint32_t stationNode, IrrigationSettings &cfg)
{
    uint8_t valvMask = 0, gpoMask = 0;
    for (size_t i = 0; i < gateway.zones.count(); i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        if (!z || z->node != stationNode || z->index >= 8 || !gwGroupOfPump(z->id))
            continue;
        (z->tipo == 1 ? gpoMask : valvMask) |= (uint8_t)(1u << z->index);
    }
    setGroupPumpMasks(cfg, valvMask, gpoMask);
}

// Recompila as rotas P2P e sobe o epoch só das estações em que mudaram: cada envio fecha as saídas da estação.
void IrrigationModule::gwRefreshFallbackRoutes(bool pushNow)
{
    uint32_t changed[StationRegistry::MAX];
    size_t n = 0;
    for (size_t i = 0; i < gateway.stations.count(); i++) {
        StationEntry *e = gateway.stations.mutableByNode(gateway.stations.nodeAt(i)->node);
        IrrigationSettings cfg;
        if (e->desiredEpoch == 0 || !migrateIrrigationSettings(e->blob, sizeof(e->blob), cfg))
            continue;
        gwOverlayFallbackRoute(e->node, cfg);
        if (memcmp(e->blob, &cfg, sizeof(e->blob)) == 0)
            continue;
        memcpy(e->blob, &cfg, sizeof(e->blob));
        e->desiredEpoch += 1;
        changed[n++] = e->node;
    }
    if (n == 0)
        return;
    saveGatewayState();
    for (size_t i = 0; pushNow && i < n; i++) {
        const StationTelemetry *tel = gateway.telemetry.byNode(changed[i]);
        gwReconcileEpoch(changed[i], tel ? tel->configEpoch : 0);
    }
}

bool IrrigationModule::gwStationInBusyGroup(uint32_t node) const
{
    for (size_t i = 0; i < gateway.zones.count(); i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        if (z && z->node == node && gateway.groupEngine.zoneBusy(gateway.groups, z->id))
            return true;
    }
    return false;
}

void IrrigationModule::gwRetryConfigPushes()
{
    for (const EpochCooldown &c : epochCooldowns) {
        if (!c.node || !c.due)
            continue;
        gwReconcileEpoch(c.node, c.remoteEpoch, true);
    }
}

// Decisão §3: reconciliação de epoch com cooldown de 30 s.
void IrrigationModule::gwReconcileEpoch(uint32_t node, uint32_t remoteEpoch, bool retry)
{
    const StationEntry *entry = gateway.stations.byNode(node);
    if (!entry || restartSeq.active()) // config nova fecha as válvulas da estação sem esperar a bomba
        return;

    // Fix 3: cooldown indexado por nó (não por posição na allowlist).
    // Localiza slot existente ou toma o mais antigo (find-or-create).
    uint8_t slot = 0xFF;
    uint8_t oldestSlot = 0;
    uint32_t oldestMs = epochCooldowns[0].lastMs;
    for (uint8_t i = 0; i < StationRegistry::MAX; i++) {
        if (epochCooldowns[i].node == node) {
            slot = i;
            break;
        }
        if (epochCooldowns[i].node == 0 && slot == 0xFF) {
            slot = i; // preferência por slot vazio
            break;
        }
        if (epochCooldowns[i].lastMs < oldestMs) {
            oldestMs = epochCooldowns[i].lastMs;
            oldestSlot = i;
        }
    }
    if (slot == 0xFF)
        slot = oldestSlot; // todos ocupados: recicla o mais antigo
    epochCooldowns[slot].node = node;

    uint32_t now = millis();
    // Config por entregar ou por adotar que não pode seguir agora: gwRetryConfigPushes() insiste, sem esperar o próximo
    // heartbeat.
    epochCooldowns[slot].remoteEpoch = remoteEpoch;
    if (!retry)
        epochCooldowns[slot].sent = 0;
    // desiredEpoch 0 = config ainda não adotada: a estação nova também reporta 0, e o 1º pedido cai no reboot do pareamento.
    epochCooldowns[slot].due = remoteEpoch != entry->desiredEpoch || entry->desiredEpoch == 0;
    if (now - epochCooldowns[slot].lastMs < EPOCH_COOLDOWN_MS)
        return; // cooldown ainda ativo
    // Pode fechar as válvulas da estação sem o motor saber, e a bomba ligaria contra tudo fechado.
    if (remoteEpoch < entry->desiredEpoch && gwStationInBusyGroup(node))
        return;
    // Um fragmento perdido no ar perde a config toda: reenvia até a estação confirmar, mas não para sempre.
    if (epochCooldowns[slot].due && ++epochCooldowns[slot].sent >= EPOCH_MAX_SENDS)
        epochCooldowns[slot].due = false;

    if (remoteEpoch < entry->desiredEpoch) {
        // Estação está atrás: envia SET_CONFIG com o blob desejado.
        epochCooldowns[slot].lastMs = now;
        // P2P fallback: sobrepõe a rota compilada nesta cópia local antes de calcular o CRC.
        IrrigationSettings _cfgTx;
        const uint8_t *blob;
        uint16_t totalLen = (uint16_t)sizeof(entry->blob);
        if (migrateIrrigationSettings(entry->blob, sizeof(entry->blob), _cfgTx)) {
            gwOverlayFallbackRoute(entry->node, _cfgTx);
            blob = (const uint8_t *)&_cfgTx;
        } else {
            blob = entry->blob; // blob inválido: empurra como está (comportamento anterior)
        }
        uint32_t crc = crc32(blob, totalLen);
        uint8_t fragCount = (uint8_t)((totalLen + FRAG_DATA_MAX - 1) / FRAG_DATA_MAX);
        for (uint8_t i = 0; i < fragCount; i++) {
            SetConfig sc = {};
            sc.epoch = entry->desiredEpoch;
            sc.crc = crc;
            sc.totalLen = totalLen;
            sc.fragIndex = i;
            sc.fragCount = fragCount;
            uint16_t off = (uint16_t)i * FRAG_DATA_MAX;
            sc.fragLen = (uint8_t)((totalLen - off > FRAG_DATA_MAX) ? FRAG_DATA_MAX : (uint8_t)(totalLen - off));
            sc.frag = blob + off;
            meshtastic_MeshPacket *p = newPacket(node);
            if (!p)
                return; // epoch continua atrasado: o próximo HB/ACK após o cooldown reenvia tudo
            p->decoded.payload.size =
                (uint16_t)encodeSetConfig(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, sc);
            if (!p->decoded.payload.size) {
                packetPool.release(p);
                return;
            }
            txPacket(p);
        }
        LOG_INFO("Irrigation GW: pushed config epoch=%u to node=0x%08x", entry->desiredEpoch, node);
    } else if (remoteEpoch > entry->desiredEpoch || entry->desiredEpoch == 0) {
        // Estação à frente do desejado, ou ainda sem config adotada (0; a de fábrica também reporta 0): pede para adotar.
        epochCooldowns[slot].lastMs = now;
        meshtastic_MeshPacket *p = newPacket(node);
        if (!p)
            return;
        p->decoded.payload.size = (uint16_t)encodeGetConfig(p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq);
        if (!p->decoded.payload.size) {
            packetPool.release(p);
            return;
        }
        txPacket(p);
        LOG_INFO("Irrigation GW: GET_CONFIG from node=0x%08x (remote epoch=%u > desired=%u)", node, remoteEpoch,
                 entry->desiredEpoch);
    }
    // remoteEpoch == desiredEpoch: em sincronia, nada a fazer.
}

void IrrigationModule::handleRemoteCmd(const meshtastic_MeshPacket &mp, const Header &h)
{
    // Autoridade = posse da PSK da fazenda (spec §7.2); anti-replay por seq ainda vale.
    if (!seqTable.checkAndUpdate(mp.from, h.seq)) {
        LOG_WARN("Irrigation GW: replayed remote-cmd seq %u from 0x%08x", h.seq, mp.from);
        return;
    }
    RemoteCmd cmd;
    if (!decodeRemoteCmd(mp.decoded.payload.bytes, mp.decoded.payload.size, cmd)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_BAD_PAYLOAD);
        return;
    }
    if (!rateLimiter.allowCommand(cmd.action, millis())) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_RATE_LIMIT);
        return;
    }
    IrrigationWeb::NetCommand nc = {};
    nc.zoneId = cmd.zoneId;
    nc.action = cmd.action;
    nc.durationS = cmd.durationS;
    bool ok = portalRunNetCommand(nc); // gateway => aplica local
    sendAck(mp.from, h.seq, ok ? ACK_OK : ACK_NACK, ok ? REASON_NONE : REASON_INVALID_ID);
}

void IrrigationModule::confirmLocalCommand(const LocalAck &a)
{
    const bool ok = (a.reason == REASON_NONE);
    if (!ok)
        gateway.alerts.pushUnique({AlertType::CMD_FAIL, a.node, cmdFailArg(a.zoneId, a.reason), millis()});
    confirmCommand(a.node, a.seq, a.reason, ok); // sem pendência no tracker: só o motor de grupos reage
    resolveZoneFeedback(a.zoneId, ok);
}

// Decisão §3: MSG_ACK recebido pelo gateway.
void IrrigationModule::confirmCommand(uint32_t node, uint32_t seq, uint8_t reason, bool ok)
{
    uint8_t ackZoneId = 0, ackAction_ = 0;
    // Peek zoneId ANTES de onAck remover o slot.
    bool hadPending = gateway.tracker.peekZone(node, seq, ackZoneId, ackAction_);
    if (hadPending)
        resolveZoneFeedback(ackZoneId, ok);
    if (!ok) {
        // Task 6, decisão §6: NACK é resposta definitiva — remove pendência e alerta.
        // onAck remove a pendência independente do status.
        CommandTracker::Retry refused;
        uint32_t sentAtMs = 0;
        if (gateway.tracker.peekSent(node, seq, refused, sentAtMs))
            auditZoneCommand((AuditOrigin)refused.origin, refused.tipo, refused.action, refused.zoneId, refused.index,
                             AuditResult::NACK, node, seq);
        if (gateway.tracker.onAck(node, seq)) {
            LOG_WARN("Irrigation GW: NACK from 0x%08x seq=%u reason=%u", node, seq, reason);
            Alert a;
            a.type = AlertType::CMD_FAIL;
            a.node = node;
            a.arg = cmdFailArg(ackZoneId, reason);
            a.atMs = millis();
            gateway.alerts.pushUnique(a);
        }
        // Fase 7a: NACK é FALHA — o motor de grupos NÃO deve avançar como se tivesse ligado.
        gateway.groupEngine.onNack(node, seq);
    } else {
        CommandTracker::Retry cmd;
        uint32_t sentAtMs = 0;
        if (gateway.tracker.peekSent(node, seq, cmd, sentAtMs))
            gwNoteCommandAcked(cmd, sentAtMs);
        gateway.tracker.onAck(node, seq);
        // Fase 7a: só o ACK OK avança o handshake do motor de grupos.
        gateway.groupEngine.onAck(node, seq);
        // Modo Remoto: atualiza LED de feedback quando o estado de zona muda por qualquer origem.
        if (hadPending && ackZoneId != 0 && gateway.remoteButtons.count() > 0)
            gwPushRemoteLed();
    }
}

void IrrigationModule::handleGwAck(const meshtastic_MeshPacket &mp, const Header &h)
{
    Ack ack;
    if (!decodeAck(mp.decoded.payload.bytes, mp.decoded.payload.size, ack)) {
        LOG_WARN("Irrigation GW: bad ACK payload from 0x%08x", mp.from);
        return;
    }

    // Modo Remoto (Task 6 fix): ACK traz o estado pós-comando das saídas — atualiza cache
    // ANTES de confirmCommand para que gwZoneIsOpen (chamado internamente via gwPushRemoteLed)
    // já enxergue o estado real pós-comando quando calcula o bitmap de LED.
    {
        const StationTelemetry *existing = gateway.telemetry.byNode(mp.from);
        StationTelemetry tel = existing ? *existing : StationTelemetry{};
        tel.node = mp.from;
        applyOutputStates(tel, existing, ack.valveStates, ack.gpoStates, h.seq, millis());
        gateway.telemetry.update(tel);
        gwObserveOutputs(tel);
    }

    confirmCommand(mp.from, ack.ackedSeq, ack.reason, ack.status == ACK_OK);

    // Reconciliação de epoch (mesma regra do HB — decisão §3).
    gwReconcileEpoch(mp.from, ack.configEpoch);
}

// Decisão §3: MSG_HEARTBEAT recebido pelo gateway.
void IrrigationModule::handleGwHeartbeat(const meshtastic_MeshPacket &mp, const Header &h)
{
    Heartbeat hb;
    if (!decodeHeartbeat(mp.decoded.payload.bytes, mp.decoded.payload.size, hb)) {
        LOG_WARN("Irrigation GW: bad HB payload from 0x%08x", mp.from);
        return;
    }

    // Alertas de bateria e reboot via StationMonitor.
    Alert monAlerts[3];
    const StationEntry *st = gateway.stations.byNode(mp.from);
    IrrigationSettings cfg; // sem config adotada: valores de fábrica
    if (st && st->desiredEpoch != 0)
        migrateIrrigationSettings(st->blob, sizeof(st->blob), cfg);
    int cnt = gateway.monitor.onHeartbeat(mp.from, hb.vbatCentiV, hb.rebootCount, millis(), monAlerts, st != nullptr,
                                          cfg.vbatAvisoCentiV, cfg.vbatCriticaCentiV);
    for (int i = 0; i < cnt; i++)
        gateway.alerts.push(monAlerts[i]);

    // Reconciliação de epoch.
    gwReconcileEpoch(mp.from, hb.configEpoch);

    // Telemetria por estação (RAM; alimenta o painel web).
    StationTelemetry tel = {};
    tel.node = mp.from;
    tel.vbatCentiV = hb.vbatCentiV;
    tel.vpanelCentiV = hb.vpanelCentiV;
    tel.snrQuarterDb = hb.snrQuarterDb;
    tel.rssiDbm = hb.rssi;
    if (hb.rssi == 0) { // estação ainda não mediu o enlace: usa o que o gateway ouviu
        tel.snrQuarterDb = (int8_t)(mp.rx_snr * 4);
        tel.rssiDbm = (int16_t)mp.rx_rssi;
    }
    tel.rebootCount = hb.rebootCount;
    tel.flags = hb.flags;
    tel.configEpoch = hb.configEpoch;
    tel.atMs = millis();
    // Fase 6b (Task 11): copia bloco de sensores e bit tamper do heartbeat para o cache.
    tel.sensorCount = hb.sensorCount;
    for (uint8_t i = 0; i < hb.sensorCount && i < IrrigationProto::HB_MAX_SENSORS; i++)
        tel.sensors[i] = hb.sensors[i];
    tel.tamper = (hb.flags & IrrigationProto::HB_FLAG_TAMPER) != 0;
    // Modo Remoto (Task 6 fix): estado real das saídas — alimenta gwZoneIsOpen para zonas remotas.
    applyOutputStates(tel, gateway.telemetry.byNode(mp.from), hb.valveStates, hb.gpoStates, h.seq, millis());
    // Task 8: config de entrada relatada pela estação (alimenta o GET /acionamento da UI).
    tel.inputCount = hb.inputCount;
    tel.digitalInActiveLow = hb.digitalInActiveLow;
    for (uint8_t i = 0; i < hb.inputCount && i < IrrigationProto::HB_MAX_INPUTS; i++)
        tel.digitalInMode[i] = hb.digitalInMode[i];
    tel.inputKnown = hb.inputKnown;
    tel.inputActive = hb.inputActive;
    gateway.telemetry.update(tel);
    gwObserveOutputs(tel);

    // Fase 7a: reporta o estado real das saídas ao motor de grupos.
    for (size_t i = 0; i < gateway.zones.count(); i++) {
        const Zone *zz = gateway.zones.zoneAt(i);
        if (!zz || zz->node != mp.from)
            continue;
        const bool open = (zz->tipo == 1) ? ((tel.gpoStates >> zz->index) & 1) : ((tel.valveStates >> zz->index) & 1);
        if (const HydraulicGroup *pumpOf = gwGroupOfPump(zz->id))
            gateway.groupEngine.observePump(pumpOf->id, open);
        const HydraulicGroup *hg = gateway.groups.byZone(zz->id);
        if (!hg)
            continue;
        gateway.groupEngine.observeActual(hg->id, zz->id, open);
    }
}

// Decisão §3: MSG_EVENTO recebido pelo gateway (auditoria; Fase 6 processa detalhes).
void IrrigationModule::handleGwEvento(const meshtastic_MeshPacket &mp, const Header &h)
{
    Evento ev;
    if (!decodeEvento(mp.decoded.payload.bytes, mp.decoded.payload.size, ev)) {
        LOG_WARN("Irrigation GW: bad EVENTO from 0x%08x", mp.from);
        return;
    }
    LOG_INFO("Irrigation GW: EVENTO code=%u arg=%u from 0x%08x (audit log)", ev.code, ev.arg, mp.from);
}

// Decisão §3: MSG_SET_CONFIG no role GATEWAY = resposta de GET_CONFIG.
void IrrigationModule::handleGwSetConfig(const meshtastic_MeshPacket &mp, const Header &h)
{
    SetConfig sc;
    if (!decodeSetConfig(mp.decoded.payload.bytes, mp.decoded.payload.size, sc)) {
        LOG_WARN("Irrigation GW: bad SET_CONFIG from 0x%08x", mp.from);
        return;
    }

    auto r = reasm.add(mp.from, sc.epoch, sc.crc, sc.totalLen, sc.fragIndex, sc.fragCount, sc.frag, sc.fragLen, millis());
    if (r != FragmentReassembler::Add::COMPLETE)
        return; // intermediário ou inválido: sem ação por enquanto

    // Blob completo: adoptar como config da estação (adoptConfig migra p/ v5 canônico).
    if (reasm.blobLen() <= sizeof(StationEntry::blob)) {
        gateway.stations.adoptConfig(mp.from, reasm.blob(), reasm.blobLen(), reasm.epoch());
        saveGatewayState(); // persiste após mutação (decisão §5)
        gwRebuildLocalInterlocks(); // Fase 6b Task 14c: re-injeta regras locais após adoptConfig sobrescrever o blob
        gwRefreshFallbackRoutes(true); // idem as rotas P2P (o nó de serviço as grava vazias)
        gwSyncLevelInputs();

        Alert a;
        a.type = AlertType::CONFIG_ADOPTED;
        a.node = mp.from;
        a.arg = reasm.epoch();
        a.atMs = millis();
        gateway.alerts.push(a);
        LOG_INFO("Irrigation GW: adopted config epoch=%u from 0x%08x", reasm.epoch(), mp.from);
        // As regras do gateway acabam de entrar na config adotada: a estação ainda não as tem.
        const StationEntry *adopted = gateway.stations.byNode(mp.from);
        if (adopted && reasm.epoch() < adopted->desiredEpoch)
            gwReconcileEpoch(mp.from, reasm.epoch());
    } else {
        LOG_WARN("Irrigation GW: SET_CONFIG blob too large (%u) from 0x%08x", reasm.blobLen(), mp.from);
    }
    reasm.reset();
}

// --- Fase 8a — provisionamento WiFi STA ---
// Glue real somente no ESP32; stubs vazios garantem linkagem no native.
#if defined(ARCH_ESP32)
#include "mesh/wifi/WiFiAPClient.h" // needReconnect (extern bool)
#include <WiFi.h>

extern bool isReconnecting; // WiFiAPClient.cpp: true entre o disconnect e o WiFi.begin()

static volatile uint32_t wifiAttemptMs = 0;
static const char *volatile wifiAttemptError = nullptr; // escrito pela task de eventos do WiFi

static void startWifiAttempt()
{
    static bool hooked = false;
    if (!hooked) {
        hooked = true;
        // WiFi.status() volta a WL_DISCONNECTED entre as tentativas: o motivo só é confiável no evento.
        WiFi.onEvent(
            [](WiFiEvent_t, WiFiEventInfo_t info) {
                const bool delayElapsed = Throttle::hasElapsed(wifiAttemptMs, IrrigationWeb::WIFI_BEGIN_DELAY_MS);
                const char *e =
                    IrrigationWeb::wifiAttemptFailure(info.wifi_sta_disconnected.reason, isReconnecting, delayElapsed);
                if (e)
                    wifiAttemptError = e;
            },
            WiFiEvent_t::ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    }
    wifiAttemptMs = millis();
    wifiAttemptError = nullptr;
    needReconnect = true;
    if (wifiReconnect)
        wifiReconnect->setIntervalFromNow(1000); // conectado, ele dorme 5 min; 1 s deixa a resposta HTTP sair
}

void IrrigationModule::portalWifiStatus(IrrigationWeb::WifiStatusCtx &out)
{
    out.enabled = config.network.wifi_enabled;
    out.staUp = WiFi.isConnected();
    if (out.staUp) {
        strncpy(out.connectedSsid, WiFi.SSID().c_str(), sizeof(out.connectedSsid) - 1);
        strncpy(out.ip, WiFi.localIP().toString().c_str(), sizeof(out.ip) - 1);
    }
}

void IrrigationModule::portalWifiStartScan()
{
    WiFi.scanDelete();
    WiFi.scanNetworks(true /*async*/, false /*hidden*/);
}

void IrrigationModule::portalWifiScanResult(IrrigationWeb::WifiScanCtx &out)
{
    int16_t n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) { // -1: ainda em curso → mantém spinner
        out.scanning = true;
        return;
    }
    out.scanning = false;
    if (n < 0) { // WIFI_SCAN_FAILED(-2) ou erro: lista vazia (não trava o spinner)
        out.count = 0;
        return;
    }
    uint8_t cnt = 0;
    for (int16_t i = 0; i < n && cnt < 16; i++) {
        strncpy(out.items[cnt].ssid, WiFi.SSID(i).c_str(), sizeof(out.items[cnt].ssid) - 1);
        out.items[cnt].rssi = (int16_t)WiFi.RSSI(i);
        out.items[cnt].secure = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
        cnt++;
    }
    out.count = cnt;
}

bool IrrigationModule::portalWifiConnect(const IrrigationWeb::WifiConnectReq &req)
{
    strncpy(config.network.wifi_ssid, req.ssid, sizeof(config.network.wifi_ssid) - 1);
    strncpy(config.network.wifi_psk, req.psk, sizeof(config.network.wifi_psk) - 1);
    config.network.wifi_enabled = true;
    nodeDB->saveToDisk(SEGMENT_CONFIG);
    startWifiAttempt();
    return true;
}

void IrrigationModule::portalWifiConnectProgress(IrrigationWeb::WifiConnectCtx &out)
{
    strncpy(out.ssid, config.network.wifi_ssid, sizeof(out.ssid) - 1);
    IrrigationWeb::WifiAttempt a;
    a.enabled = config.network.wifi_enabled;
    a.canReconnect = wifiReconnect != nullptr;
    a.begun = !needReconnect && !isReconnecting;
    a.connected = WiFi.isConnected();
    a.ssidMatches = WiFi.SSID() == config.network.wifi_ssid;
    a.timedOut = Throttle::hasElapsed(wifiAttemptMs, IrrigationWeb::WIFI_ATTEMPT_TIMEOUT_MS);
    a.failure = wifiAttemptError;
    IrrigationWeb::wifiConnectProgress(a, out);
}

void IrrigationModule::portalWifiForget()
{
    config.network.wifi_ssid[0] = '\0';
    config.network.wifi_psk[0] = '\0';
    config.network.wifi_enabled = false;
    nodeDB->saveToDisk(SEGMENT_CONFIG);
    WiFi.disconnect(false, true);
}

void IrrigationModule::portalWifiToggle(bool enabled)
{
    config.network.wifi_enabled = enabled;
    nodeDB->saveToDisk(SEGMENT_CONFIG);
    if (enabled) {
        startWifiAttempt();
    } else {
        WiFi.disconnect(false, true);
    }
}
#else
void IrrigationModule::portalWifiStatus(IrrigationWeb::WifiStatusCtx &) {}
void IrrigationModule::portalWifiStartScan() {}
void IrrigationModule::portalWifiScanResult(IrrigationWeb::WifiScanCtx &) {}
bool IrrigationModule::portalWifiConnect(const IrrigationWeb::WifiConnectReq &) { return false; }
void IrrigationModule::portalWifiConnectProgress(IrrigationWeb::WifiConnectCtx &) {}
void IrrigationModule::portalWifiForget() {}
void IrrigationModule::portalWifiToggle(bool) {}
#endif

// ---------------------------------------------------------------------------
// Modo Remoto (Task 6): persistência da tabela de associações botoeira→saída.
// ---------------------------------------------------------------------------

bool IrrigationModule::loadRemoteButtons()
{
    size_t n = 0;
    uint8_t buf[6 + RemoteButtonTable::MAX * 27];
    if (!stagedRead(GW_REMOTE_PATH, GW_REMOTE_TMP, buf, sizeof(buf), n))
        return false; // arquivo ausente na primeira inicialização — ok, tabela vazia
    return gateway.remoteButtons.deserialize(buf, n);
}

bool IrrigationModule::saveRemoteButtons()
{
    uint8_t buf[6 + RemoteButtonTable::MAX * 27];
    size_t n = gateway.remoteButtons.serialize(buf, sizeof(buf));
    return saveTable(MqttSummary::REGRAS, GW_REMOTE_PATH, GW_REMOTE_TMP, buf, n);
}

// ---------------------------------------------------------------------------
// Estado de zona: driver para saída do gateway; último relato da estação (HB ou ACK) para zona remota.
// Comando enviado e ainda sem ACK não conta como aberta.
// ---------------------------------------------------------------------------

static bool reportedOpen(const StationTelemetry &tel, const Zone &z)
{
    return ((z.tipo == 1 ? tel.gpoStates : tel.valveStates) >> z.index) & 1u;
}

ZoneLive IrrigationModule::gwZoneLive(const Zone &z) const
{
    ZoneLive live = gwOutputLive(z);
    if (!live.open)
        return live;
    // Num grupo, a saída leva folgas para fechar na ordem certa se o gateway sumir: mostra o que foi pedido.
    const HydraulicGroup *pumpOf = gwGroupOfPump(z.id);
    const HydraulicGroup *g = pumpOf ? pumpOf : gateway.groups.byZone(z.id);
    if (g && gateway.groupEngine.busy(g->id)) {
        const uint32_t left = gateway.groupEngine.wishLeftS(g->id, pumpOf ? 0 : z.id, millis());
        if (live.remainS == 0 || left < live.remainS)
            live.remainS = left;
    }
    return live;
}

ZoneLive IrrigationModule::gwOutputLive(const Zone &z) const
{
    if (isLocalTarget(z.node, nodeDB->getNodeNum())) {
        if (z.tipo == 1)
            return {gpos.isOn(z.index), gpos.remainingS(z.index, millis())};
        return {valves.isOpen(z.index), valves.remainingS(z.index, millis())};
    }
    const StationTelemetry *tel = z.node ? gateway.telemetry.byNode(z.node) : nullptr;
    return gateway.zoneTimers.live(z.id, tel && reportedOpen(*tel, z), millis());
}

bool IrrigationModule::gwZoneIsOpen(uint8_t zoneId) const
{
    const Zone *z = gateway.zones.byId(zoneId);
    return z && gwZoneLive(*z).open;
}

bool IrrigationModule::gwZoneKnownClosed(const Zone &z) const
{
    if (isLocalTarget(z.node, nodeDB->getNodeNum()))
        return !gwZoneLive(z).open;
    uint8_t zone = 0, action = 0;
    if (gateway.tracker.pendingFor(z.node, z.index, z.tipo, zone, action) && action == 1)
        return false;
    const StationTelemetry *tel = z.node ? gateway.telemetry.byNode(z.node) : nullptr;
    return tel && tel->stateSeq != 0 && !reportedOpen(*tel, z) && !Throttle::hasElapsed(tel->stateAtMs, gwSensorStaleMs(z.node));
}

uint8_t IrrigationModule::gwFillZonesLive(ZoneLive (&live)[ZoneTable::MAX]) const
{
    uint8_t open = 0;
    for (size_t i = 0; i < ZoneTable::MAX; i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        live[i] = z ? gwZoneLive(*z) : ZoneLive{};
        open += live[i].open;
    }
    return open;
}

void IrrigationModule::gwNoteCommandAcked(const CommandTracker::Retry &cmd, uint32_t sentAtMs)
{
    uint32_t durS = cmd.durationS;
    if (cmd.tipo == 1) {
        durS = remoteGpoDuration(cmd.action, cmd.durationS);
    } else {
        // Mesmos tetos que a estação aplica em ValveController::open.
        const StationEntry *st = gateway.stations.byNode(cmd.node);
        IrrigationSettings cfg;
        if (st && st->desiredEpoch != 0 && migrateIrrigationSettings(st->blob, sizeof(st->blob), cfg) &&
            cfg.maxOpenConfigS != 0 && durS > cfg.maxOpenConfigS)
            durS = cfg.maxOpenConfigS;
        if (durS > ValveController::MAX_OPEN_SECONDS)
            durS = ValveController::MAX_OPEN_SECONDS;
    }
    // Pela saída e não por zoneId: o pulso de teste não tem zona e também muda o prazo.
    for (size_t i = 0; i < gateway.zones.count(); i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        if (!z || z->node != cmd.node || z->index != cmd.index || z->tipo != cmd.tipo)
            continue;
        if (cmd.action == 1)
            gateway.zoneTimers.start(z->id, sentAtMs, durS);
        else
            gateway.zoneTimers.clear(z->id);
    }
}

void IrrigationModule::gwObserveOutputs(const StationTelemetry &tel)
{
    for (size_t i = 0; i < gateway.zones.count(); i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        if (z && z->node == tel.node)
            gateway.zoneTimers.observe(z->id, reportedOpen(tel, *z), millis());
    }
}

// ---------------------------------------------------------------------------
// Modo Remoto (Task 7): handler de MSG_REMOTE_LED na estação.
// Aceita somente do gateway vinculado (boundGateway); sem boundGateway, aceita de qualquer nó.
// ---------------------------------------------------------------------------

void IrrigationModule::handleRemoteLed(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &)
{
    // Checagem leve de origem: posse da PSK do canal já garante confiança; isto é defesa extra.
    if (settings.boundGateway != 0 && mp.from != settings.boundGateway)
        return;
    IrrigationProto::RemoteLed rl;
    if (!decodeRemoteLed(mp.decoded.payload.bytes, mp.decoded.payload.size, rl))
        return;
    // É só estado das zonas, mudado por qualquer origem: quem diz OK ou FALHA ao botão é o ACK/NACK do gatilho.
    _fallback.cancelDirect();
}

// ---------------------------------------------------------------------------
// Modo Remoto (Task 6 Step 4): handler de MSG_REMOTE_TRIGGER no gateway.
// ---------------------------------------------------------------------------

void IrrigationModule::handleRemoteTrigger(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h)
{
    // Todo gatilho tem resposta, recusa inclusive: sem ela a estação manda o comando direto à válvula.
    if (!senderAuthorized(mp.from, h.flags)) {
        sendAck(mp.from, h.seq, ACK_NACK, REASON_UNAUTHORIZED);
        return;
    }
    uint8_t reason = REASON_NONE;
    if (!seqTable.checkAndUpdate(mp.from, h.seq)) {
        LOG_WARN("Irrigation GW: replayed remote-trigger seq %u from 0x%08x", h.seq, mp.from);
        if (_remoteAnswers.find(mp.from, h.seq, millis(), reason)) // a resposta se perdeu: repete, sem acionar
            sendAck(mp.from, h.seq, reason == REASON_NONE ? ACK_OK : ACK_NACK, reason);
        return;
    }
    IrrigationProto::RemoteTrigger rt;
    if (!decodeRemoteTrigger(mp.decoded.payload.bytes, mp.decoded.payload.size, rt))
        reason = REASON_BAD_PAYLOAD;
    else if (!rateLimiter.allowCommand(gwRemoteWouldOpen(mp.from, rt.inputIdx, rt.action), millis()))
        reason = REASON_RATE_LIMIT;
    else
        reason = remoteTriggerReason(gateway.remoteButtons.hasTrigger(mp.from, rt.inputIdx),
                                     gwFireRemote(mp.from, rt.inputIdx, rt.action) != 0);
    _remoteAnswers.put(mp.from, h.seq, reason, millis());
    sendAck(mp.from, h.seq, reason == REASON_NONE ? ACK_OK : ACK_NACK, reason);
}

// ---------------------------------------------------------------------------
// Modo Remoto (Task 6 Step 5): resolve associações e toggla saída.
// ---------------------------------------------------------------------------

// Quanto a zona fica aberta quando ninguém diz o tempo.
uint16_t IrrigationModule::gwManualOpenS(const Zone &z)
{
    const uint16_t dur = z.padraoMin > 0 ? (uint16_t)(z.padraoMin * 60) : DEFAULT_MANUAL_OPEN_S;
    return (z.maxMin > 0 && dur > (uint16_t)(z.maxMin * 60)) ? (uint16_t)(z.maxMin * 60) : dur;
}

bool IrrigationModule::gwRunCommandOpen(uint8_t zoneId)
{
    const Zone *z = gateway.zones.byId(zoneId);
    if (!z || safeMode)
        return false;
    // Zona de grupo não disputa vaga: quem a admite é o motor. Bomba bloqueada recusa já aqui, para o botão ver FALHA.
    const HydraulicGroup *hg = gateway.groups.byZone(z->id);
    if (gateway.interlockEngine.openBlocked(z->id, hg ? hg->bombaZoneId : 0) || (!hg && !gwHasOpenSlot(*z))) {
        auditEvent(AuditOrigin::MODO_REMOTO, AuditAction::CMD_REJEITADO, z->id, AuditResult::NACK, z->node);
        return false;
    }
    const uint16_t dur = gwManualOpenS(*z);
    if (routeZoneToGroup(z->id, true, dur))
        return true;
    const StationEntry *st = gateway.stations.byNode(z->node);
    uint8_t attempts = (st && st->retries > 0) ? st->retries : 3;
    return gwSendValveCmd(z->node, z->index, z->tipo, 1, dur, z->id, attempts, AuditOrigin::MODO_REMOTO) != 0;
}

bool IrrigationModule::gwRunCommandClose(uint8_t zoneId)
{
    const Zone *z = gateway.zones.byId(zoneId);
    if (!z)
        return false;
    if (routeZoneToGroup(z->id, false, 0) || gwStopGroupOfPump(z->id))
        return true;
    gateway.openGate.cancel(z->id);
    return gwSendValveCmd(z->node, z->index, z->tipo, 0, 0, z->id, 1, AuditOrigin::MODO_REMOTO) != 0;
}

uint8_t IrrigationModule::gwRemoteWouldOpen(uint32_t node, uint8_t inputIdx, uint8_t action) const
{
    const RemoteAssoc *hits[RemoteButtonTable::MAX];
    size_t k = gateway.remoteButtons.findByTrigger(node, inputIdx, hits, RemoteButtonTable::MAX);
    for (size_t i = 0; i < k; i++)
        if (hits[i]->enabled && resolveRemoteAction(action, gwZoneIsOpen(hits[i]->targetZoneId)) == 1)
            return 1;
    return 0;
}

uint8_t IrrigationModule::gwFireRemote(uint32_t node, uint8_t inputIdx, uint8_t action)
{
    RemoteFireResult result;
    const RemoteAssoc *hits[RemoteButtonTable::MAX];
    size_t k = gateway.remoteButtons.findByTrigger(node, inputIdx, hits, RemoteButtonTable::MAX);
    for (size_t i = 0; i < k; i++) {
        const RemoteAssoc *a = hits[i];
        if (!a->enabled)
            continue;
        if (!gateway.zones.byId(a->targetZoneId))
            continue;
        uint8_t act = resolveRemoteAction(action, gwZoneIsOpen(a->targetZoneId));
        bool sent = (act == 1) ? gwRunCommandOpen(a->targetZoneId) : gwRunCommandClose(a->targetZoneId);
        result.add(a->targetZoneId, sent);
        gwPushRemoteLed();
    }
    return result.confirmZone();
}

// ---------------------------------------------------------------------------
// Modo Remoto (Task 6 Step 7): push de LED de feedback change-driven.
// ---------------------------------------------------------------------------

uint8_t IrrigationModule::_ledCacheLookup(uint32_t node) const
{
    for (size_t i = 0; i < _ledCacheCount; i++)
        if (_ledCache[i].node == node)
            return _ledCache[i].states;
    return 0xFF;
}

void IrrigationModule::_ledCacheSet(uint32_t node, uint8_t states)
{
    for (size_t i = 0; i < _ledCacheCount; i++) {
        if (_ledCache[i].node == node) {
            _ledCache[i].states = states;
            return;
        }
    }
    if (_ledCacheCount < LED_CACHE_MAX) {
        _ledCache[_ledCacheCount].node = node;
        _ledCache[_ledCacheCount].states = states;
        _ledCacheCount++;
        return;
    }
    // Cheio de nós antigos: recicla em rodízio; sem slot, o nó novo receberia REMOTE_LED a cada tick.
    _ledCache[_ledCacheNext].node = node;
    _ledCache[_ledCacheNext].states = states;
    _ledCacheNext = (_ledCacheNext + 1) % LED_CACHE_MAX;
}

void IrrigationModule::applyLocalRemoteLeds(uint8_t states)
{
    for (uint8_t slot = 0; slot <= 1; slot++) {
        bool on = (states >> slot) & 1u;
        if (settings.pinsRemoteLed[slot] >= 0) {
#if IRRIGATION_GPIO
            digitalWrite((uint8_t)settings.pinsRemoteLed[slot], on ? HIGH : LOW);
#endif
        }
    }
}

void IrrigationModule::gwPushRemoteLed()
{
    // Acumula, por nó-gatilho, o estado de LED consolidado de TODAS as associações.
    struct NodeLed {
        uint32_t node;
        uint8_t states;
    };
    NodeLed acc[RemoteButtonTable::MAX * RemoteAssoc::MAX_TRIGGERS];
    size_t na = 0;

    for (size_t ai = 0; ai < RemoteButtonTable::MAX; ai++) {
        const RemoteAssoc *a = gateway.remoteButtons.assocAt(ai);
        if (!a)
            break;
        bool on = gwZoneIsOpen(a->targetZoneId);
        for (size_t ti = 0; ti < RemoteAssoc::MAX_TRIGGERS; ti++) {
            const RemoteTriggerRef &t = a->triggers[ti];
            if (t.node == 0 || t.ledSlot > 1)
                continue;
            size_t j = 0;
            for (; j < na; j++)
                if (acc[j].node == t.node)
                    break;
            if (j == na) {
                if (na >= sizeof(acc) / sizeof(acc[0]))
                    continue; // sem espaço no acumulador
                acc[na++] = {t.node, 0};
            }
            if (on)
                acc[j].states |= (uint8_t)(1u << t.ledSlot);
        }
    }

    for (size_t j = 0; j < na; j++) {
        uint8_t prev = _ledCacheLookup(acc[j].node);
        if (prev != 0xFF && prev == acc[j].states)
            continue; // sem mudança
        if (acc[j].node == nodeDB->getNodeNum()) {
            _ledCacheSet(acc[j].node, acc[j].states);
            applyLocalRemoteLeds(acc[j].states);
            continue;
        }
        meshtastic_MeshPacket *p = newPacket(acc[j].node);
        if (!p)
            continue; // fora do cache: o próximo tick reenvia
        IrrigationProto::RemoteLed rl;
        rl.ledStates = acc[j].states;
        p->decoded.payload.size = (uint16_t)IrrigationProto::encodeRemoteLed(
            p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), ++txSeq, rl);
        if (!p->decoded.payload.size) {
            packetPool.release(p);
            continue;
        }
        if (txPacket(p))
            _ledCacheSet(acc[j].node, acc[j].states);
    }
}

// ---------------------------------------------------------------------------
// Modo Remoto (Task 6 Step 8): helpers de config de botoeira por estação/gateway.
// ---------------------------------------------------------------------------

uint8_t IrrigationModule::gwAllocRemoteId() const
{
    for (uint8_t cand = 1; cand <= (uint8_t)RemoteButtonTable::MAX; cand++)
        if (!gateway.remoteButtons.byId(cand))
            return cand;
    return 0;
}

// Recomputa btnMask e ledIdx para um nó-gatilho com base na tabela inteira.
// Limpa bits que não têm mais gatilho registrado (evita entradas órfãs).
void IrrigationModule::gwRecomputeNodeBtnConfig(uint32_t node)
{
    uint8_t btnMask = 0;
    uint8_t ledIdx = 0xFF; // default: todos os slots = 3 (nenhum)

    for (size_t ai = 0; ai < RemoteButtonTable::MAX; ai++) {
        const RemoteAssoc *a = gateway.remoteButtons.assocAt(ai);
        if (!a)
            break;
        for (size_t ti = 0; ti < RemoteAssoc::MAX_TRIGGERS; ti++) {
            const RemoteTriggerRef &t = a->triggers[ti];
            if (t.node != node)
                continue;
            if (t.inputIdx < IrrigationSettings::MAX_DIGITAL_IN) {
                btnMask |= (uint8_t)(1u << t.inputIdx);
                if (t.ledSlot <= 1) {
                    // Limpa os 2 bits do slot de LED para esta entrada e escreve o novo valor.
                    uint8_t shift = (uint8_t)(2u * t.inputIdx);
                    ledIdx &= ~(uint8_t)(0x3u << shift);
                    ledIdx |= (uint8_t)(t.ledSlot << shift);
                }
            }
        }
    }

    if (node == nodeDB->getNodeNum()) {
        // Nó local: grava nos settings do próprio gateway.
        settings.digitalInBtnMask = btnMask;
        settings.digitalInLedIdx = ledIdx;
        saveIrrigationSettings(settings);
    } else {
        // Estação remota: muta blob desejado + bump epoch + re-push SET_CONFIG.
        StationEntry *e = gateway.stations.mutableByNode(node);
        if (!e || e->desiredEpoch == 0)
            return;
        IrrigationSettings cfg;
        if (!migrateIrrigationSettings(e->blob, sizeof(e->blob), cfg))
            return;
        cfg.digitalInBtnMask = btnMask;
        cfg.digitalInLedIdx = ledIdx;
        gwOverlayFallbackRoute(node, cfg);
        if (memcmp(e->blob, &cfg, sizeof(e->blob)) == 0)
            return; // nada mudou: não reenviar
        memcpy(e->blob, &cfg, sizeof(e->blob));
        e->desiredEpoch += 1;
        saveGatewayState();
        const StationTelemetry *tel = gateway.telemetry.byNode(node);
        gwReconcileEpoch(node, tel ? tel->configEpoch : 0);
    }
}

bool IrrigationModule::gwPushStationInputConfig(uint32_t node,
                                                const uint8_t modes[IrrigationSettings::MAX_DIGITAL_IN],
                                                uint8_t activeLow)
{
    if (node == nodeDB->getNodeNum()) {
        // Nó local: grava direto nos settings do próprio gateway e aplica.
        for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
            settings.digitalInMode[i] = (InputMode)modes[i];
        settings.digitalInActiveLow = activeLow;
        settings.configEpoch += 1; // força reconfiguração local das políticas de entrada
        saveIrrigationSettings(settings);
        return true;
    }

    // Estação remota: muta blob desejado + bump epoch + re-push SET_CONFIG (reusa configEpoch).
    StationEntry *e = gateway.stations.mutableByNode(node);
    if (!e || e->desiredEpoch == 0)
        return false; // sem config adotada ainda: nada a empurrar (§5.4)
    IrrigationSettings cfg;
    if (!migrateIrrigationSettings(e->blob, sizeof(e->blob), cfg))
        return false;
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
        cfg.digitalInMode[i] = (InputMode)modes[i];
    cfg.digitalInActiveLow = activeLow;
    gwOverlayFallbackRoute(node, cfg);
    if (memcmp(e->blob, &cfg, sizeof(e->blob)) == 0)
        return true; // nada mudou: não reenviar
    memcpy(e->blob, &cfg, sizeof(e->blob));
    e->desiredEpoch += 1;
    saveGatewayState();
    const StationTelemetry *tel = gateway.telemetry.byNode(node);
    gwReconcileEpoch(node, tel ? tel->configEpoch : 0); // push imediato (respeita cooldown)
    return true;
}

void IrrigationModule::gwPushStationBtnConfig(const RemoteAssoc &a)
{
    // Recomputa para todos os nós-gatilho desta associação.
    for (size_t ti = 0; ti < RemoteAssoc::MAX_TRIGGERS; ti++) {
        uint32_t node = a.triggers[ti].node;
        if (node == 0)
            continue;
        gwRecomputeNodeBtnConfig(node);
    }
}

// ---------------------------------------------------------------------------
// UI-Task 2: upsert/delete de entrada de acionamento.
// ---------------------------------------------------------------------------

// Modos desejados das entradas de um nó. false = estação sem configuração adotada.
bool IrrigationModule::gwInputModes(uint32_t node, uint8_t modes[IrrigationSettings::MAX_DIGITAL_IN], uint8_t &activeLow) const
{
    IrrigationSettings remote;
    const IrrigationSettings *cfg = &settings;
    if (node != nodeDB->getNodeNum()) {
        const StationEntry *e = gateway.stations.byNode(node);
        if (!e || e->desiredEpoch == 0 || !migrateIrrigationSettings(e->blob, sizeof(e->blob), remote))
            return false;
        cfg = &remote;
    }
    for (uint8_t k = 0; k < IrrigationSettings::MAX_DIGITAL_IN; k++)
        modes[k] = (uint8_t)cfg->digitalInMode[k];
    activeLow = cfg->digitalInActiveLow;
    return true;
}

void IrrigationModule::gwSyncLevelInputs()
{
    for (size_t s = 0; s <= gateway.stations.count(); s++) {
        const StationEntry *e = s ? gateway.stations.nodeAt(s - 1) : nullptr;
        const uint32_t node = s ? (e ? e->node : 0) : nodeDB->getNodeNum();
        uint8_t modes[IrrigationSettings::MAX_DIGITAL_IN], activeLow = 0;
        if (!node || !gwInputModes(node, modes, activeLow))
            continue;
        bool changed = false;
        for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++) {
            bool used = false;
            for (size_t k = 0; k < gateway.levels.count(); k++) {
                const LevelRule *r = gateway.levels.ruleAt(k);
                used |= r->sensorNode == node && r->sensorIdx == LEVEL_INPUT_BASE + i;
            }
            const uint8_t from = (uint8_t)(used ? InputMode::OFF : InputMode::REPORT);
            const uint8_t to = (uint8_t)(used ? InputMode::REPORT : InputMode::OFF);
            if (modes[i] == from) {
                modes[i] = to;
                if (used)
                    activeLow |= (uint8_t)(1u << i); // ativa = contato fechado, com o pull-up
                changed = true;
            }
        }
        if (changed)
            gwPushStationInputConfig(node, modes, activeLow);
    }
}

bool IrrigationModule::gwApplyAcionamentoEntrada(uint32_t node, uint8_t i, uint8_t mode,
                                                 bool invertido, uint8_t targetZoneId)
{
    if (i >= IrrigationSettings::MAX_DIGITAL_IN) return false;
    if (mode > 5) return false; // InputMode 0..5

    // Lê os modos atuais do nó-alvo para fazer upsert apenas da entrada i.
    uint8_t modes[IrrigationSettings::MAX_DIGITAL_IN] = {0};
    uint8_t activeLow = 0;
    if (!gwInputModes(node, modes, activeLow))
        return false;
    if (modes[i] == (uint8_t)InputMode::REPORT)
        return false; // é a boia de uma regra de nível: apague ou mude a regra

    // Aplica a mudanca na entrada i.
    modes[i] = mode;
    // Ajusta bit de polaridade para a entrada i.
    if (invertido)
        activeLow |= (uint8_t)(1u << i);
    else
        activeLow &= (uint8_t)~(uint8_t)(1u << i);

    // Tabela ANTES do envio: a rota de fallback que segue na config é compilada a partir dela.
    const RemoteButtonTable before = gateway.remoteButtons;
    if (!gateway.remoteButtons.setInputTarget(node, i, targetZoneId))
        return false; // tabela cheia: nem a tabela nem a estação mudaram
    if (!gwPushStationInputConfig(node, modes, activeLow)) {
        gateway.remoteButtons = before;
        return false;
    }
    saveRemoteButtons();
    gwRefreshFallbackRoutes(true); // outras estações que partilhavam a associação
    gwPushRemoteLed();
    return true;
}

bool IrrigationModule::gwApplyAcionamentoEntradaDelete(uint32_t node, uint8_t i)
{
    // Delete = upsert com mode=DISABLED e targetZoneId=0.
    return gwApplyAcionamentoEntrada(node, i, 0 /*DISABLED*/, false, 0);
}

// ---------------------------------------------------------------------------
// Modo Remoto (Task 6 Step 8): apply-helpers de CRUD.
// ---------------------------------------------------------------------------

bool IrrigationModule::gwApplyRemoteUpsert(const IrrigationWeb::RemoteUpsertReq &u)
{
    if (!IrrigationWeb::validateRemoteTriggers(u))
        return false;
    RemoteAssoc a;
    a.id = u.id ? u.id : gwAllocRemoteId();
    if (a.id == 0)
        return false; // tabela cheia
    a.enabled = u.enabled;
    a.targetZoneId = u.targetZoneId;
    for (size_t i = 0; i < RemoteAssoc::MAX_TRIGGERS; i++)
        a.triggers[i] = u.triggers[i];
    if (!gateway.remoteButtons.upsert(a))
        return false;
    saveRemoteButtons();
    gwPushStationBtnConfig(a);
    gwRefreshFallbackRoutes(true); // nós que saíram desta associação
    gwPushRemoteLed();
    return true;
}

bool IrrigationModule::gwApplyRemoteDelete(uint8_t id)
{
    const RemoteAssoc *a = gateway.remoteButtons.byId(id);
    if (!a)
        return false;
    // Coleta os nós afetados antes de remover.
    uint32_t affectedNodes[RemoteAssoc::MAX_TRIGGERS] = {0};
    for (size_t ti = 0; ti < RemoteAssoc::MAX_TRIGGERS; ti++)
        affectedNodes[ti] = a->triggers[ti].node;
    if (!gateway.remoteButtons.removeById(id))
        return false;
    saveRemoteButtons();
    // Recomputa config das estações afetadas (limpa bits órfãos).
    for (size_t ti = 0; ti < RemoteAssoc::MAX_TRIGGERS; ti++) {
        if (affectedNodes[ti] != 0)
            gwRecomputeNodeBtnConfig(affectedNodes[ti]);
    }
    // Finding 3: atualiza LEDs dos nós cuja associação foi removida.
    gwPushRemoteLed();
    return true;
}

bool IrrigationModule::gwRunRemoteCommand(uint8_t targetZoneId)
{
    if (!gateway.zones.byId(targetZoneId))
        return false;
    bool on = gwZoneIsOpen(targetZoneId);
    const bool sent = remoteToggleAction(on) == 1 ? gwRunCommandOpen(targetZoneId) : gwRunCommandClose(targetZoneId);
    gwPushRemoteLed();
    return sent;
}

// ---------------------------------------------------------------------------
// Modo Remoto (Task 8): acessores públicos para os endpoints CI-only.
// ---------------------------------------------------------------------------

size_t IrrigationModule::remoteBuildStatus(char *buf, size_t cap)
{
    bool zoneOpenById[256] = {};
    size_t cnt = gateway.zones.count();
    for (size_t i = 0; i < cnt; i++) {
        const Zone *z = gateway.zones.zoneAt(i);
        if (z)
            zoneOpenById[z->id] = gwZoneIsOpen(z->id);
    }
    return IrrigationWeb::buildRemoteStatus(buf, cap, gateway.remoteButtons, gateway.zones,
                                            zoneOpenById);
}

bool IrrigationModule::remoteApplyUpsert(const char *json, size_t n)
{
    IrrigationWeb::RemoteUpsertReq u;
    if (!IrrigationWeb::parseRemoteUpsert(json, n, u))
        return false;
    return gwApplyRemoteUpsert(u);
}

bool IrrigationModule::remoteApplyDelete(const char *json, size_t n)
{
    uint8_t id = 0;
    if (!IrrigationWeb::parseRemoteDelete(json, n, id))
        return false;
    return gwApplyRemoteDelete(id);
}

bool IrrigationModule::remoteRunCommand(const char *json, size_t n)
{
    uint8_t targetZoneId = 0;
    if (!IrrigationWeb::parseRemoteCommand(json, n, targetZoneId))
        return false;
    return gwRunRemoteCommand(targetZoneId);
}
