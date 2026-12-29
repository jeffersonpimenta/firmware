#pragma once
#include "modules/irrigation/GatewayTables.h"
#include "modules/irrigation/HydraulicGroupTable.h"
#include "modules/irrigation/InterlockTable.h"
#include "modules/irrigation/IrrigationProtocol.h"
#include "modules/irrigation/IrrigationSettings.h"
#include "modules/irrigation/LevelControlTable.h"
#include "modules/irrigation/ProgramScheduler.h"
#include "modules/irrigation/RemoteButtonTable.h"
#include "modules/irrigation/SensorNameTable.h"
#include "modules/irrigation/StationMonitor.h" // AlertCenter/Alert p/ buildAlerts
#include "modules/irrigation/StationTelemetryCache.h"
#include "modules/irrigation/SurveyLog.h"
#include "modules/irrigation/WeatherConfig.h"
#include "modules/irrigation/WeatherForecast.h"
#include "modules/irrigation/WeatherRuleTable.h"
#include "modules/irrigation/ZoneFeedback.h" // ZoneLive
#include "modules/irrigation/ZoneUsage.h"
#include <cstddef>
#include <cstdint>

namespace IrrigationWeb
{

// Writer JSON mínimo: escreve em um buffer fixo do chamador. overflow() vira true e
// todas as escritas subsequentes viram no-op; done() devolve bytes escritos ou 0 se
// houve overflow. Sem alocação, sem dependência externa.
// Com `sink`, o buffer é só um bloco: quando enche vai para o sink, e a saída não tem limite.
class JsonWriter
{
  public:
    using Sink = bool (*)(void *ctx, const char *data, size_t n); // false = desiste do resto
    JsonWriter(char *buf, size_t cap, Sink sink = nullptr, void *ctx = nullptr) : _b(buf), _cap(cap), _sink(sink), _ctx(ctx) {}
    void beginObject();
    void endObject();
    void beginArray();
    void endArray();
    void key(const char *k);          // escreve "k": e arma vírgula pós-valor
    void str(const char *v);          // valor string (com escape básico; descarta UTF-8 inválido)
    void num(int64_t v);              // valor inteiro
    void boolean(bool v);
    void raw(const char *v);          // valor já-JSON (ex.: objeto aninhado montado à parte)
    void keyStr(const char *k, const char *v) { key(k); str(v); }
    void keyNum(const char *k, int64_t v) { key(k); num(v); }
    void keyBool(const char *k, bool v) { key(k); boolean(v); }
    bool overflow() const { return _ovf; }
    size_t done(); // fecha nada; entrega o último bloco e devolve o total (0 se overflow)

  private:
    void putc_(char c);
    bool flush_();
    void puts_(const char *s);
    void sep_();                      // vírgula entre itens conforme estado
    char *_b;
    size_t _cap;
    Sink _sink;
    void *_ctx;
    size_t _len = 0;
    size_t _sent = 0; // já entregue ao sink
    bool _ovf = false;
    bool _needComma = false;
};

enum class SyncState : uint8_t { SINCRONIZADA = 0, PENDENTE = 1, INALCANCAVEL = 2 };
SyncState computeSync(uint32_t desiredEpoch, uint32_t reportedEpoch, bool silent);
const char *syncLabel(SyncState s); // "sincronizada" | "pendente" | "inalcancavel"

// Saída física de uma estação (deriva dos pinos configurados no blob). tipo: 0=válvula, 1=gpo.
struct StationOutput {
    uint8_t tipo = 0;
    uint8_t index = 0;
};

// O que a placa tem ligado a pinos: é o que o painel oferece.
struct BoardHardware {
    static constexpr uint8_t MAX_OUTPUTS = 10; // MAX_VALVES(8) + MAX_GPO(2)
    StationOutput outputs[MAX_OUTPUTS];
    uint8_t outputCount = 0;
    uint8_t inputMask = 0;  // bit i = entrada digital i
    uint8_t sensorMask = 0; // bit i = sensor i
};
BoardHardware hardwareOf(const IrrigationSettings &cfg);

struct OverviewCtx {
    bool hasRtc = false;
    uint16_t stationCount = 0;
    uint8_t running = 0; // 0 = ocioso, 1 = executando
    uint16_t alertCount = 0;
    bool pairingPending = false;
    uint32_t pairingNodeId = 0;
    uint16_t pairingSecondsLeft = 0;
    uint8_t runningZoneId = 0;
    uint32_t runningRemainS = 0; // resto da etapa do programa (runningRemainMin sai daqui, arredondado para cima)
    uint8_t openCount = 0;       // zonas abertas agora, qualquer que seja a origem
    uint32_t nowEpoch = 0;       // UTC do gateway; 0 = sem relógio
    uint32_t selfNode = 0; // node do próprio gateway (p/ opção "Gateway (local)" no form de zona)
    uint8_t removedCount = 0; // removidas que não confirmaram a saída: seguem com a chave e a config da fazenda
    uint32_t removedNodes[16] = {};
    const char *farmName = nullptr; // rótulo digitado no assistente
    BoardHardware self;             // a placa do próprio gateway
};
size_t buildOverview(const OverviewCtx &ctx, char *buf, size_t cap);

// --- Fase 8b: Horário (relógio do gateway) ---
struct TzPreset {
    const char *label; // IANA-like exibido na UI
    const char *posix; // string gravada em config.device.tzdef
};
extern const TzPreset TZ_PRESETS[];
extern const size_t TZ_PRESETS_COUNT;
// "Personalizado" se posix não bate nenhum preset (ou é vazio).
const char *tzLabelFor(const char *posix);
bool tzIsValidPreset(const char *posix);

struct TimeStatusCtx {
    uint32_t nowEpoch = 0;      // 0 = sem relógio válido
    int quality = 0;            // getRTCQuality() cru (NTP=3, GPS=2, Device=1, None=0)
    const char *ntpServer = ""; // config.network.ntp_server
    int32_t lastSyncS = -1;     // segundos desde o último NTP set; -1 = nunca
    const char *tz = "";        // config.device.tzdef
    bool staUp = false;         // WiFi STA conectado
};
size_t buildTimeStatus(const TimeStatusCtx &ctx, char *buf, size_t cap);

// Alertas não reconhecidos (§8.1-§8.3): serializa os alertas do AlertCenter ainda sem acked.
// ageS = (nowMs - atMs)/1000. JSON: [{type,node,arg,ageS}]. "[]" se nada pendente.
size_t buildAlerts(const AlertCenter &ac, uint32_t nowMs, char *buf, size_t cap);

struct StationView : BoardHardware {
    uint32_t node = 0;
    const char *name = "";
    SyncState sync = SyncState::SINCRONIZADA;
    bool heard = false; // false = nunca ouvida desde o boot (secsSinceHeard fica 0)
    uint32_t secsSinceHeard = 0;
    uint16_t vbatCentiV = 0;
    uint16_t vpanelCentiV = 0;
    int8_t snrQuarterDb = 0;
    int16_t rssiDbm = 0;
    uint16_t rebootCount = 0;
    uint8_t flags = 0; // HbFlags: tamper/safe/hibernation
    int32_t lat = 0, lon = 0;
    // Fase 9: config desejada (do blob) exposta p/ leitura/edição no sheet.
    uint16_t hbMinutes = 0;
    uint16_t vbatAvisoCentiV = 0;
    uint16_t vbatCriticaCentiV = 0;
};
void writeStations(JsonWriter &w, const StationView *views, size_t n);
size_t buildStations(const StationView *views, size_t n, char *buf, size_t cap);

// live[i] = estado ao vivo de zoneAt(i); nullptr omite aberta/restanteS (backup: só configuração).
size_t buildZones(const ZoneTable &zones, const ZoneLive *live, char *buf, size_t cap);
size_t buildPrograms(const ProgramScheduler &sched, char *buf, size_t cap);

struct ParseError {
    char msg[48];
};
struct ParseResult {
    bool ok = true;
    uint8_t errorCount = 0;
    ParseError errors[4];
    void fail(const char *m);
};

// Reader de objeto JSON plano: só o nível superior, valores número/string/bool.
// Sem aninhamento (arrays/objetos são ignorados pelas getters escalares). Suficiente
// para os corpos que o painel envia. Para programas (com array), ver Task 7.
class JsonReader
{
  public:
    JsonReader(const char *json, size_t len) : _j(json), _len(len) {}
    bool getInt(const char *key, int64_t &out) const;
    bool getStr(const char *key, char *out, size_t cap) const; // false se não couber: identificadores, senhas
    // Texto livre (nomes, mensagens): o que não couber é cortado, sem partir um caractere UTF-8.
    bool getText(const char *key, char *out, size_t cap) const;
    bool getBool(const char *key, bool &out) const;

  private:
    const char *findValue(const char *key) const; // aponta pro 1º char do valor, ou nullptr
    const char *_j;
    size_t _len;
};

ParseResult parseZoneUpsert(const char *json, size_t len, Zone &out);
ParseResult parseZoneDelete(const char *json, size_t len, uint8_t &outId);

// --- Fase 8b: Horário (parsers) ---
// epoch plausível: >= 1_600_000_000 (2020-09) e <= 4_102_444_800 (2100).
ParseResult parseTimeSet(const char *json, size_t len, uint32_t &epochOut);
// Copia tz para out (validado contra TZ_PRESETS). Rejeita fora do preset.
ParseResult parseTimezone(const char *json, size_t len, char *out, size_t outCap);

ParseResult parseProgramUpsert(const char *json, size_t len, Program &out);
ParseResult parseProgramToggle(const char *json, size_t len, uint8_t &outId, bool &outEnabled);
ParseResult parseProgramDelete(const char *json, size_t len, uint8_t &outId);

enum class CmdKind : uint8_t { NONE, PULSE_TEST, OPEN, CLOSE, ACK_ALERT, APPROVE_PAIRING, CLOSE_ALL };
struct WebCommand {
    CmdKind kind = CmdKind::NONE;
    uint8_t zoneId = 0;
    uint16_t durationS = 0;
    uint32_t node = 0;
    // ACK_ALERT: identidade do alerta clicado (node acima + estes 3). atMs==0 ⇒ reconhecer todos (legado).
    uint8_t alertType = 0;
    uint32_t arg = 0;
    uint32_t atMs = 0;
};
ParseResult parseCommand(const char *json, size_t len, WebCommand &out);

// ── Fase 9 — configuração/remoção/pulso de estação ───────────────────────────
// Config de estação (POST /stations/config). Tudo inteiro (JsonReader é int-only):
// volts em centi-volt, coordenadas em graus×1e7 (mesma escala do blob latE7/lonE7).
// `name` é opcional (vazio = apagar). Só com node + name, hasConfig fica false e o resto não muda.
struct StationConfigReq {
    uint32_t node = 0;
    bool hasName = false;
    bool hasConfig = false;
    char name[sizeof(StationEntry::name)] = {0};
    uint16_t hbMinutes = 10;
    uint16_t vbatAvisoCentiV = 1220;
    uint16_t vbatCriticaCentiV = 1180;
    int32_t latE7 = 0;
    int32_t lonE7 = 0;
};
ParseResult parseStationConfig(const char *json, size_t len, StationConfigReq &out);
ParseResult parseStationDelete(const char *json, size_t len, uint32_t &outNode);

// Teste de pulso por saída (POST /stations/pulse).
struct StationPulseReq {
    uint32_t node = 0;
    uint8_t tipo = 0; // 0=válvula, 1=gpo
    uint8_t index = 0;
    uint16_t durationS = 10;
};
ParseResult parseStationPulse(const char *json, size_t len, StationPulseReq &out);

// ── Fase 6b — intertravamentos ───────────────────────────────────────────────

size_t buildInterlocks(const InterlockTable &tbl, char *buf, size_t cap);
ParseResult parseInterlockUpsert(const char *json, size_t len, InterlockRule &out);
ParseResult parseInterlockDelete(const char *json, size_t len, uint8_t &outId);

// ── Fase 6b — sensores do gateway ────────────────────────────────────────────

// Item de sensor individual para exibição no painel.
struct GwSensorItem {
    uint8_t idx;           // 0..HB_MAX_SENSORS-1
    uint8_t tipo;          // tipo de sensor (campo raw do protocolo)
    int16_t valueCenti;    // valor em centésimos da unidade
    const char *name;      // ponteiro p/ nome — "" = sem nome configurado
};

// Vista de uma estação com seus sensores, pronta para serialização.
struct GwStationSensors {
    uint32_t node;
    const char *stationName; // "" = sem nome
    bool tamper;
    uint8_t count;           // quantos itens válidos em `itens`
    GwSensorItem itens[IrrigationProto::HB_MAX_SENSORS];
};

// Serializa array de estações com sensores.
// JSON: [{node,nome,tamper,sensores:[{idx,tipo,valor,nome},...]}]
size_t buildSensorsGateway(const GwStationSensors *views, size_t n, char *buf, size_t cap);

// ── Fase 6b — janela de manutenção / nomes de sensor ─────────────────────────

// Parse {node, minutes}. minutes validado em 0..1440.
ParseResult parseMaintWindow(const char *json, size_t len, uint32_t &outNode, uint16_t &outMinutes);

// Parse {node, sensor, nome}. sensor validado em 0..3; nome truncado a nameCap-1.
ParseResult parseSensorName(const char *json, size_t len,
                            uint32_t &outNode, uint8_t &outIdx,
                            char *outName, size_t nameCap);

// ── Fase 7b — grupos hidráulicos ─────────────────────────────────────────────

ParseResult parseGroupUpsert(const char *json, size_t len, HydraulicGroup &out);
ParseResult parseGroupDelete(const char *json, size_t len, uint8_t &outId);
// {id, acao:"abrir"|"fechar", durationS?}. durationS omitido => 0 (módulo aplica default).
ParseResult parseGroupCommand(const char *json, size_t len, uint8_t &outId, bool &outOpen, uint16_t &outDurationS);

// Validação semântica (precisa da ZoneTable). true=ok; senão preenche err (>=48 bytes).
bool validateGroupZones(const HydraulicGroup &g, const ZoneTable &zones, char *err, size_t errCap);
// Combinações que deixariam a bomba contra válvulas fechadas, ou com dois donos. Só ao salvar: a importação aceita.
bool validateGroupRules(const HydraulicGroup &g, const HydraulicGroupTable &groups, const LevelControlTable &levels, char *err,
                        size_t errCap);

// Quem ainda pode abrir esta zona sozinho ("no grupo X", "num programa"...); false = ninguém. Impede a exclusão:
// a próxima zona criada recebe o id livre e herdaria os comandos da antiga.
bool zoneInUse(uint8_t zoneId, const HydraulicGroupTable &groups, const LevelControlTable &levels, const ProgramScheduler &sched,
               const RemoteButtonTable &remotes, char *where, size_t cap);

// A zona é o único alvo de um intertravamento ou regra de clima? A exclusão deixaria a regra sem zona nenhuma.
bool zoneIsOnlyTarget(uint8_t zoneId, const InterlockTable &interlocks, const WeatherRuleTable &weather, char *where, size_t cap);

const char *groupStateLabel(uint8_t state);
size_t buildGroups(const HydraulicGroupTable &tbl, char *buf, size_t cap);

struct GroupStatusView {
    uint8_t id = 0;
    const char *name = "";
    uint8_t state = 0;     // HydraulicGroupEngine::State
    bool pump = false;
    uint8_t curZone = 0;
    uint8_t openCount = 0;
};
size_t buildGroupsStatus(const GroupStatusView *views, size_t n, char *buf, size_t cap);

// ── Fase 8b — controle de nível (boia) ───────────────────────────────────────

size_t buildLevelControls(const LevelControlTable &tbl, char *buf, size_t cap);
size_t buildUsage(const ZoneTable &zones, const ZoneUsage &usage, char *buf, size_t cap);
ParseResult parseLevelUpsert(const char *json, size_t len, LevelRule &out);
ParseResult parseLevelDelete(const char *json, size_t len, uint8_t &outId);

// ── Fase 8d — site survey (§8.5) ─────────────────────────────────────────────
// Serializa pontos de survey p/ a tabela Cobertura do painel. idadeS = nowS - uptimeS.
size_t buildSurvey(const SurveyPoint *pts, size_t n, uint32_t nowS, char *buf, size_t cap);

struct SurveyStartReq {
    uint16_t intervalS = 5;
    uint16_t timeoutS = 300;
    int32_t latE7 = 0, lonE7 = 0;
    bool hasCoord = false;
};
// {intervalS?, timeoutS?, lat?, lon?}. Defaults 5 s / 300 s; clamp [1,3600].
// hasCoord = lat E lon presentes. Nunca falha (pr.ok sempre true).
ParseResult parseSurveyStart(const char *json, size_t len, SurveyStartReq &out);

// ── Sistema restore — import de tabelas de configuração (§5.5) ───────────────

struct InputConfigEntry {
    uint32_t node = 0;
    uint8_t modes[IrrigationSettings::MAX_DIGITAL_IN] = {0}; // InputMode
    uint8_t activeLow = 0;                                   // bit = entrada invertida
};
// Modo das entradas digitais de cada estação e do próprio gateway.
struct InputConfigTable {
    static constexpr size_t MAX = StationRegistry::MAX + 1;
    InputConfigEntry e[MAX];
    uint8_t n = 0;
    bool add(const InputConfigEntry &x); // false = nó repetido ou tabela cheia
};
struct WeatherConfigParse {
    bool ok = false;
    uint8_t enabled = 0;
    int32_t latE7 = 0;
    int32_t lonE7 = 0;
    const char *err = "";
};
// Tudo o que o restore substitui (~5 KB: só no heap).
struct ConfigTables {
    ZoneTable zones;
    ProgramScheduler programs;
    InterlockTable interlocks;
    HydraulicGroupTable groups;
    LevelControlTable levels;
    RemoteButtonTable remotes;
    SensorNameTable sensorNames;
    WeatherRuleTable weather;
    // Estas duas entram vazias: quem importa aplica o que saiu delas.
    WeatherConfigParse weatherCfg; // !ok = o arquivo não traz
    InputConfigTable inputs;
};

enum BackupSection : uint8_t {
    SEC_ZONAS,
    SEC_PROGRAMAS,
    SEC_INTERTRAVAMENTOS,
    SEC_GRUPOS,
    SEC_NIVEIS,
    SEC_REMOTE_BUTTONS,
    SEC_NOMES_SENSORES,
    SEC_REGRAS_CLIMA,
    SEC_CLIMA,
    SEC_ENTRADAS,
    SEC_COUNT
};
struct ImportCounts {
    uint8_t n[SEC_COUNT] = {0};
    uint16_t kept = 0; // bit = BackupSection ausente do arquivo: a tabela atual fica
};
// Lê as tabelas do primeiro client do envelope. `t` entra com as tabelas atuais (cópia) e sai com o resultado: a
// seção presente substitui a tabela, a ausente a mantém. NÃO toca PSK/estações.
// false = arquivo recusado, motivo em err (>= 96 bytes) e `t` a descartar.
bool importBackupTables(const char *json, size_t len, ConfigTables &t, ImportCounts &out, char *err, size_t errCap);
// {"ok":true,"zonas":N,...,"mantidos":["niveis",...]}
size_t buildImportResult(const ImportCounts &c, char *buf, size_t cap);

// Seções do backup sem outro builder. weatherRules usa o formato que parseWeatherRule lê.
size_t buildSensorNames(const SensorNameTable &tbl, char *buf, size_t cap);
size_t buildWeatherRules(const WeatherRuleTable &tbl, char *buf, size_t cap);
// Lista de um item, no formato que parseWeatherConfig lê.
size_t buildWeatherConfig(const WeatherConfig &cfg, char *buf, size_t cap);
// [{"node":N,"modos":[m0,m1,m2,m3],"invertidas":mask}]
size_t buildInputConfigs(const InputConfigTable &tbl, char *buf, size_t cap);

// ── Supressão meteorológica (fase 11) ────────────────────────────────────────

// Contexto de status agregado da página Meteorologia.
struct WeatherStatusCtx {
    const WeatherConfig *cfg = nullptr;
    const WeatherCache *cache = nullptr;
    const WeatherRuleTable *rules = nullptr;
    uint32_t nowEpoch = 0;
    bool staUp = false;
    const char *location = ""; // rótulo (nome do nó / "Gateway")
};
size_t buildWeatherStatus(const WeatherStatusCtx &ctx, char *buf, size_t cap);

// Parse do POST de regra. Espelha saveWeatherRule() do mockup.
struct WeatherRuleParse {
    bool ok = false;
    WeatherRule rule;
    const char *err = "";
};
WeatherRuleParse parseWeatherRule(const char *body, size_t n);

WeatherConfigParse parseWeatherConfig(const char *body, size_t n);

// ── Modo Remoto — web helpers ─────────────────────────────────────────────────

struct RemoteUpsertReq {
    uint8_t id = 0;
    uint8_t enabled = 1;
    uint8_t targetZoneId = 0;
    RemoteTriggerRef triggers[4];
    uint8_t triggerCount = 0;
};

// {id, enabled?, targetZoneId, triggers:[{node,inputIdx,ledSlot?}]}
// ledSlot ausente → 255. Falha se targetZoneId==0 ou triggers ausente/vazio.
bool parseRemoteUpsert(const char *json, size_t n, RemoteUpsertReq &out);

// {id:1..255}
bool parseRemoteDelete(const char *json, size_t n, uint8_t &idOut);

// {targetZoneId:1..255}
bool parseRemoteCommand(const char *json, size_t n, uint8_t &targetZoneIdOut);

// Valida semântica: targetZoneId!=0, triggerCount>=1, cada inputIdx<4,
// cada ledSlot in {0,1,255}, sem nó duplicado entre gatilhos.
bool validateRemoteTriggers(const RemoteUpsertReq &u);

// Serializa array de associações: [{id,enabled,targetZoneId,zoneName,triggers:[{node,inputIdx,ledSlot}]}]
size_t buildRemote(char *buf, size_t cap, const RemoteButtonTable &t, const ZoneTable &zones);

// Serializa status por saída distinta (dedup por targetZoneId):
// [{targetZoneId,name,on,triggers:[{node,inputIdx,ledSlot}]}]
// on = zoneOpenById[targetZoneId]. Cada saída emitida UMA vez mesmo com múltiplas associações.
size_t buildRemoteStatus(char *buf, size_t cap, const RemoteButtonTable &t, const ZoneTable &zones,
                         const bool *zoneOpenById /*index 0..255*/);

// ── UI-Task 2 — upsert/delete de entrada de acionamento ──────────────────────

struct AcionamentoEntradaReq {
    uint32_t node = 0;
    uint8_t i = 0;           // 0..3
    uint8_t mode = 0;        // InputMode 0..5
    bool invertido = false;
    uint8_t targetZoneId = 0; // 0 = limpar
};

// {node, i, mode, invertido, targetZoneId}
// Valida: i in 0..3, mode in 0..5. targetZoneId 0 = limpar (aceito).
// node 0 rejeitado.
ParseResult parseAcionamentoEntrada(const char *json, size_t len, AcionamentoEntradaReq &out);

// {node, i} — i in 0..3, node != 0.
ParseResult parseAcionamentoEntradaDelete(const char *json, size_t len, uint32_t &outNode, uint8_t &outI);

// ── UI-Task 1 — grid de acionamento (fonte de acionamento por nó) ─────────────
// Serializa: {"nodes":[{"node":<u32>,"name":"...","isSelf":true,
//   "inputs":[{"i":0,"mode":<0..5>,"invertido":<bool>,"active":<bool>,
//              "targetZoneId":<u8>,"zoneName":"...","driving":<bool>}]},...]}
// Nó local (isSelf=true) primeiro; depois estações pareadas do cache com inputCount>0.
// liveActive[MAX_DIGITAL_IN]: estado ao vivo das InputActuationPolicy do gateway (nó local).
// selfName: label do nó local (long_name do gateway ou "Gateway").
void writeAcionamento(JsonWriter &w, uint32_t selfNode, const char *selfName, const ZoneTable &zones,
                      const RemoteButtonTable &remoteButtons, const IrrigationSettings &settings, const StationRegistry &stations,
                      const StationTelemetryCache &telemetry, const bool liveActive[IrrigationSettings::MAX_DIGITAL_IN]);
size_t buildAcionamento(char *buf, size_t cap, uint32_t selfNode, const char *selfName, const ZoneTable &zones,
                        const RemoteButtonTable &remoteButtons, const IrrigationSettings &settings,
                        const StationRegistry &stations, const StationTelemetryCache &telemetry,
                        const bool liveActive[IrrigationSettings::MAX_DIGITAL_IN]);

} // namespace IrrigationWeb
