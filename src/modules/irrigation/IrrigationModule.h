#pragma once
#include "SinglePortModule.h"
#include "concurrency/OSThread.h"
#include "modules/irrigation/Allowlist.h"
#include "modules/irrigation/AuditLog.h"
#include "modules/irrigation/BatteryCutoff.h"
#include "modules/irrigation/ButtonGesture.h"
#include "modules/irrigation/FlashAuditRing.h"
#include "modules/irrigation/FlashWriter.h"
#include "modules/irrigation/FragmentReassembler.h"
#include "modules/irrigation/GpoController.h"
#include "modules/irrigation/IrrigationAirtime.h"
#include "modules/irrigation/IrrigationGateway.h"
#include "modules/irrigation/IrrigationProtocol.h"
#include "modules/irrigation/IrrigationSettings.h"
#include "modules/irrigation/LedPattern.h"
#include "modules/irrigation/LittleFsProfileStore.h"
#include "modules/irrigation/MqttConfig.h"
#include "modules/irrigation/MqttPolicy.h"
#include "modules/irrigation/MqttSummary.h"
#include "modules/irrigation/LittleFsSegmentStore.h"
#include "modules/irrigation/Pairing.h"
#include "modules/irrigation/PortalSession.h"
#include "modules/irrigation/RateLimiter.h"
#include "modules/irrigation/RemoteFallbackTracker.h"
#include "modules/irrigation/SensorSampler.h"
#include "modules/irrigation/SeqTable.h"
#include "modules/irrigation/ServiceController.h"
#include "modules/irrigation/ServicePortalApi.h" // Fase 8c: tipos/builders do portal SERVICO
#include "modules/irrigation/ServiceVault.h"     // ChunkSink
#include "modules/irrigation/SurveyBeacon.h"
#include "modules/irrigation/SurveyLog.h"
#include "modules/irrigation/TxSequence.h"
#include "modules/irrigation/ValveController.h"
#include "modules/irrigation/ValvePulseQueue.h"
#include "modules/irrigation/WeatherClient.h"
#include "modules/irrigation/ZoneFeedback.h"
#if defined(ARCH_ESP32)
#include <driver/gpio.h>
#include <esp_timer.h>
#elif defined(IRRIGATION_SIM)
#include "platform/portduino/irrigation_sim/IrrigationSim.h"
#endif

// Pinos reais, ou os do simulador (test/irrigation_sim). Os testes nativos não têm nenhum dos dois.
#if !defined(ARCH_PORTDUINO) || defined(IRRIGATION_SIM)
#define IRRIGATION_GPIO 1
#else
#define IRRIGATION_GPIO 0
#endif
// Acesso remoto: precisa da tabela de rotas do painel, que os testes nativos não compilam.
// Nas placas ESP32 só há esp-mqtt onde o platformio.ini não o ignora: ver [irrigation_s3_psram].
#if (defined(ARCH_ESP32) && !MESHTASTIC_EXCLUDE_WEBSERVER && __has_include(<mqtt_client.h>)) || defined(IRRIGATION_SIM)
#define IRRIGATION_REMOTE 1
#else
#define IRRIGATION_REMOTE 0
#endif
#if defined(IRRIGATION_MQTT_TEST_CA) && !IRRIGATION_REMOTE
#error "bench build without remote access: mqtt_client.h is not on the include path"
#endif
#if defined(ARCH_ESP32) || defined(IRRIGATION_SIM)
#define IRRIGATION_PULSE_TIMER 1
#else
#define IRRIGATION_PULSE_TIMER 0
#endif

class MqttGateway;

// Forward-decl da cola web (definida em IrrigationWebApi.h, incluída só no .cpp).
namespace IrrigationWeb
{
struct WebCommand;
struct OverviewCtx;
struct NodeStateCtx;
struct PortalPulseReq;
struct NetCommand;
struct GwSensorItem;
struct PortalSensorsCtx;
struct PortalGpoReq;
struct PortalCoords;
struct SurveyStartReq;
struct ProvisionReq;
struct LinkCtx;
// Fase 8a — provisionamento WiFi STA
struct WifiStatusCtx;
struct WifiScanCtx;
struct WifiConnectReq;
struct WifiConnectCtx;
struct WifiToggleReq;
// Modo Remoto
struct RemoteUpsertReq;
// OTA local por contato (BLE) — §3.3/§9. ESP32/webserver-only.
struct OtaArmReq;
struct OtaStatusCtx;
}

// Saída de nível (relé/MOSFET) dos GPOs.
class GpioGpoDriver : public IGpoDriver
{
  public:
    void configure(const IrrigationSettings &s);
    void set(uint8_t index, bool on) override;

  private:
    int8_t pins[IrrigationSettings::MAX_GPO] = {-1, -1};
};

// Ponte H latching: pulso em A abre, pulso em B fecha.
// No ESP32 a duração do pulso é contada por esp_timer: não bloqueia o loop nem depende dele para terminar.
class GpioValveDriver : public IValveDriver, private IValveCoils
{
  public:
    void configure(const IrrigationSettings &s);
    void pulse(uint8_t index, bool open) override;
    void flush(); // espera os pulsos enfileirados terminarem

  private:
    int8_t pinsA[IrrigationSettings::MAX_VALVES];
    int8_t pinsB[IrrigationSettings::MAX_VALVES];
    ValvePulseQueue queue{*this};
#if IRRIGATION_PULSE_TIMER
    esp_timer_handle_t timer = nullptr;
#endif
    void drive(uint8_t valve, bool open, bool on) override;
    void advance();
};

class IrrigationModule : public SinglePortModule, private concurrency::OSThread
{
  public:
    IrrigationModule();

    // Called by IrrigationUiThread (25 ms poll) to dispatch button gestures.
    void onButtonEvent(ButtonGestureDetector::Event ev);
    // Janela de acesso (spec 2026-08-11): aplica a ação de SHORT press (reabre a
    // janela ou agenda reboot conforme o BLE já ter sido liberado neste boot).
    void applyAccessWindowShort();
    void pollInputs(); // Called by IrrigationUiThread (25 ms poll)
    // Called by IrrigationUiThread to read current LED state (pure function of time).
    bool ledOnNow() { return led.ledOn(millis()); }

    // --- Serviço do painel web (gateway). Chamados pela cola HTTP (IrrigationWebEndpoints). ---
    bool gwIsGateway() const;
    bool isProvisioned() const { return provisioned; }
    const IrrigationGateway &gwState() const { return gateway; }
    // Badge "Alertas" do overview: conta pendentes (aplica a mesma régua de reconhecimento de gwBuildAlerts).
    uint16_t gwUnackedAlertCount() const { return (uint16_t)gateway.alerts.unackedCount(); }
    bool gwHasRtc() const;
    uint32_t gwLocalSecs() const;
    // Supressão meteorológica — wrappers finos para os endpoints /weather.
    bool gwStaConnected() const; // true se WiFi STA conectado (ARCH_ESP32); false caso contrário
    const char *gwFarmName() const { return farmName; } // rótulo do painel; "" = sem nome
    uint32_t gwSelfNode() const;     // nodeDB->getNodeNum() — painel oferece "Gateway (local)" no form de zona
    bool gwOutputExists(uint32_t node, uint8_t tipo, uint8_t index) const;     // saída com pino na placa do nó
    uint8_t gwOwnSensors(IrrigationWeb::GwSensorItem *out, uint8_t cap) const; // sensores ligados ao próprio gateway
    // Fase 9: estado de pareamento pendente (§6) para o overview/painel.
    bool gwPairingPending() const;
    uint32_t gwPairingNode() const;
    uint16_t gwPairingSecondsLeft() const;
    // Acesso remoto (MQTT). A senha entra por gwApplyMqtt e nunca volta.
    size_t gwBuildMqttStatus(char *buf, size_t cap) const;
    const char *gwApplyMqtt(const char *json, size_t n); // nullptr = salvo e reconectando; senão o motivo
    void gwFillSummary(MqttSummary &s) const;
    void auditRemotePaused();
    // Enquanto existe, o que o painel faria é auditado como App.
    class RemoteScope
    {
      public:
        RemoteScope(IrrigationModule &m, const MqttPolicy::Request &r);
        ~RemoteScope();
        void done(int status); // pedido aceito que não deixou registro próprio ganha um

      private:
        IrrigationModule &m;
        const MqttPolicy::Request &r;
    };
    void gwFillOverview(IrrigationWeb::OverviewCtx &c) const;
    void gwFillRemoved(IrrigationWeb::OverviewCtx &c) const; // removidas que não confirmaram a saída
    // false = recusado, com o motivo em err (>= 96 bytes): saída presa a um ciclo de grupo, zona em uso, tabela cheia.
    bool gwApplyZoneUpsert(const Zone &z, char *err, size_t errCap);
    bool gwApplyZoneDelete(uint8_t id, char *err, size_t errCap);
    void gwDropZoneRefs(uint8_t id); // tira o id dos intertravamentos e regras de clima
    bool gwApplyProgramUpsert(const Program &p);
    bool gwApplyProgramToggle(uint8_t id, bool enabled);
    bool gwApplyProgramDelete(uint8_t id);
    bool gwRunCommand(const IrrigationWeb::WebCommand &c);
    // Por que gwRunCommand acabou de recusar, em uma frase. Só vale logo a seguir.
    void gwRefusalText(const IrrigationWeb::WebCommand &c, char *out, size_t cap);
    // "Fechar tudo": aborta programas e para grupos e zonas; `sent` = zonas mandadas fechar (as remotas saem aos
    // poucos no gwTick). false = há zona remota a fechar e o rádio está desligado.
    bool gwCloseAll(uint8_t &sent, bool everything = false);  // everything: também as que constam fechadas
    bool gwRestarting() const { return restartSeq.active(); } // a fechar para reiniciar: recusar qualquer mudança
    bool gwNeedsClosing() const;                              // há saída aberta ou de estado incerto
    // live[i] = estado ao vivo de zones.zoneAt(i). Devolve quantas estão abertas.
    uint8_t gwFillZonesLive(ZoneLive (&live)[ZoneTable::MAX]) const;
    // Fase 9: painel de estação. config = muta blob desejado + bump epoch + re-push §5.4.
    // false = motivo em err. Sem blob adotado, o nome é guardado mesmo assim e só o resto é recusado.
    bool gwApplyStationConfig(const IrrigationWeb::StationConfigReq &r, char *err, size_t errCap);
    int gwCountZonesForNode(uint32_t node) const;                       // zonas vinculadas ao nó
    bool gwRemoveStation(uint32_t node); // false se há zonas vinculadas; tira também a autorização e os botões dela
    bool gwStationPulse(const IrrigationWeb::StationPulseReq &r);       // false se estação/saída ausente
    // Fase 6b, Task 14b: remonta e empurra regras locais de intertravamento para cada estação.
    // Deve ser chamado após loadInterlocks()+loadGatewayState() (init) e após CRUD de interlocks (Task 18).
    void gwRebuildLocalInterlocks(); // GATEWAY-only
    // Fase 6b Task 18: métodos de alto nível para os endpoints de intertravamentos/sensores/manutenção.
    // Espelham o padrão gwApplyZone*/gwApplyProgram*: mutam, persistem e retornam false se falhar.
    bool gwApplyInterlockUpsert(const InterlockRule &r); // upsert + saveInterlocks() + gwRebuildLocalInterlocks()
    bool gwApplyInterlockDelete(uint8_t id);             // removeById + saveInterlocks() + gwRebuildLocalInterlocks()
    // Fase 7b: grupos hidráulicos (painel). Espelham gwApplyInterlock*.
    bool gwApplyGroupUpsert(HydraulicGroup &g, char *err, size_t errCap); // valida + aloca id se 0 + saveGroups()
    bool gwApplyGroupDelete(uint8_t id, char *err, size_t errCap);        // recusa com o ciclo em curso
    bool gwRunGroupCommand(uint8_t id, bool open, uint16_t durationS);    // controle manual do grupo
    // Controle de nível por boia (Task 5): avaliação, executor e CRUD.
    void gwLevelTick(uint32_t nowMs);
    void gwUsageTick(uint32_t nowMs);
    bool gwResetUsage(uint8_t zoneId); // só a parcial; false = zona que nunca abriu
    bool saveUsage();
    void auditZoneCommand(AuditOrigin o, uint8_t tipo, uint8_t action, uint8_t zoneId, uint8_t index, AuditResult res,
                          uint32_t node, uint32_t seq); // comando do gateway a uma estação
    bool gwDriveZone(uint8_t zoneId, bool open, uint16_t durS,
                     AuditOrigin origin = AuditOrigin::NIVEL);       // false = abertura recusada (auditada) ou não enviada
    bool gwApplyLevelUpsert(LevelRule &r, char *err, size_t errCap); // aloca id se 0; salva
    bool gwApplyLevelDelete(uint8_t id);
    bool gwApplySensorName(uint32_t node, uint8_t sensorIdx, const char *name); // set + saveSensorNames()
    void gwOpenMaintWindow(uint32_t node, uint16_t minutes); // chama gwSendMaintWindow() privado
    // Acesso de leitura ao log de auditoria flash do gateway (Task 16). GATEWAY-only.
    const FlashAuditRing &auditFlashRef() const { return auditFlash; }
    // Fase 8b: backup §5.5 completo (PSK + tabelas) num envelope de 1 cliente, p/ o cofre
    // do device SERVICO / botão de export do painel. GATEWAY-only. → bytes escritos (0 se falhou).
    size_t gwBuildBackup(char *buf, size_t cap);
    // Sistema restore: substitui as tabelas de config pelas de um envelope de backup (NÃO toca PSK nem a lista de estações).
    // Tudo ou nada: valida o arquivo inteiro antes de trocar qualquer tabela. Sucesso: persiste, audita e escreve
    // buildImportResult() em resp. Falha: {ok:false,errors:[...]} em resp, retorna false.
    bool gwImportTables(const char *json, size_t len, char *resp, size_t respCap);
    // Alertas não reconhecidos (§8.1–§8.3) p/ a Visão Geral do painel. Vazio ("[]") fora do gateway.
    size_t gwBuildAlerts(char *buf, size_t cap);

    // Fase 8b: página Horário. gwBuildTimeStatus monta o TimeStatusCtx + serializa.
    size_t gwBuildTimeStatus(char *buf, size_t cap);
    bool gwSetManualTime(uint32_t epoch);  // perhapsSetRTC(Device, force) — true se aplicou
    bool gwSetTimezone(const char *posix); // grava config.device.tzdef + setenv + persiste
    bool gwSyncNtpNow();                   // dispara NTP; false se WiFi STA down

    // Supressão meteorológica (Open-Meteo) — Task 10.
    // Modo Remoto (Task 6): CRUD de associações botoeira→saída.
    bool gwApplyRemoteUpsert(const IrrigationWeb::RemoteUpsertReq &u); // upsert + save + push LED
    bool gwApplyRemoteDelete(uint8_t id);                              // removeById + save + recompute cfg
    bool gwRunRemoteCommand(uint8_t targetZoneId);                     // toggle manual (botão "Acionar" da UI)
    // Modo Remoto (Task 8): acessores públicos chamados pelos endpoints CI-only /api/gateway/remote/*.
    size_t remoteBuildStatus(char *buf, size_t cap);           // estado ao vivo (dedup por targetZoneId)
    bool   remoteApplyUpsert(const char *json, size_t n);     // parse → gwApplyRemoteUpsert
    bool   remoteApplyDelete(const char *json, size_t n);     // parse → gwApplyRemoteDelete
    bool   remoteRunCommand(const char *json, size_t n);      // parse → gwRunRemoteCommand
    // UI-Task 1: estado ao vivo da InputActuationPolicy do nó local (i in [0,MAX_DIGITAL_IN)).
    bool gwInputActive(uint8_t i) const
    {
        return i < IrrigationSettings::MAX_DIGITAL_IN && _inputPolicy[i].active();
    }
    // UI-Task 2: accessor sem flash-read para o hAcionamento e handlers de upsert/delete.
    const IrrigationSettings &getSettings() const { return settings; }
    // UI-Task 2: upsert de uma entrada de acionamento (digitalInMode[i] + RemoteButtonTable + push).
    // false se node desconhecido, i fora de 0..3 ou mode fora de 0..5; nó remoto: false se sem config adotada.
    bool gwApplyAcionamentoEntrada(uint32_t node, uint8_t i, uint8_t mode, bool invertido, uint8_t targetZoneId);
    // UI-Task 2: limpa entrada i de um nó (mode=DISABLED, targetZoneId=0).
    bool gwApplyAcionamentoEntradaDelete(uint32_t node, uint8_t i);

    bool gwWeatherSetConfig(uint8_t enabled, int32_t latE7, int32_t lonE7);
    uint8_t gwWeatherUpsertRule(const WeatherRule &r); // retorna id atribuído (0=falha/sem espaço)
    bool gwWeatherDeleteRule(uint8_t id);
    const char *gwWeatherRefresh(); // inicia o poll em segundo plano; nullptr = iniciado, senão o motivo da recusa
    const WeatherConfig    &gwWeatherConfig() const { return gateway.weatherConfig; }
    const WeatherRuleTable &gwWeatherRules()  const { return gateway.weatherRules;  }
    const WeatherCache     &gwWeatherCache()  const { return gateway.weatherCache;  }

    // --- Serviço do portal de campo (todos os papéis). Chamados pela cola HTTP (IrrigationPortalEndpoints). ---
    void portalFillNodeState(IrrigationWeb::NodeStateCtx &out) const;
    void portalFillLink(IrrigationWeb::LinkCtx &out) const;
    bool portalPulse(const IrrigationWeb::PortalPulseReq &p);
    bool portalCloseValve(uint8_t valveId); // sempre pulsa; false = válvula inexistente
    bool portalRunNetCommand(const IrrigationWeb::NetCommand &c);
    void portalFillSensors(IrrigationWeb::PortalSensorsCtx &out) const;
    bool portalGpo(const IrrigationWeb::PortalGpoReq &r); // biestável (durationS==0 ao ligar) exige confirm
    void portalGetCoords(IrrigationWeb::PortalCoords &out) const;
    bool portalSetCoords(const IrrigationWeb::PortalCoords &c); // persiste settings (coordenada é local, não mexe em epoch)
    // Reaplica um backup JSON neste nó: parse → merge (preserva role/boundGateway) → sobe epoch → avisa gw.
    bool portalRestoreConfig(const char *json, size_t len, uint32_t &newEpochOut);
    bool savePortalSettings(const IrrigationSettings &s);
    // Wizard de 1º boot (§6): grava o papel escolhido (+ PSK da fazenda se GATEWAY) e reinicia.
    bool portalProvision(const IrrigationWeb::ProvisionReq &r);
    const char *ownName() const; // o digitado ou, sem ele, o nome curto do rádio
    size_t ownNameCap() const;   // com o terminador; o nome de uma estação tem de caber no cadastro do gateway
    bool setOwnName(const char *name);
    bool portalSetName(const char *name); // o mesmo, e avisa o gateway
    void startBleWindow(uint8_t minutes); // janela BLE sob demanda: grava flag RTC + reboot
    // OTA local por contato (BLE) — §3.3/§9. ESP32/webserver-only.
    bool portalOtaArm(const IrrigationWeb::OtaArmReq &r);
    void portalFillOtaStatus(IrrigationWeb::OtaStatusCtx &c);
    void portalReboot();
    void portalFactoryReset();
    PortalSession &portalSession() { return portal; }
    // Acesso de leitura ao mini-log de auditoria (Task 10: portal de campo). §8.9
    const AuditLog &auditLogRef() const { return audit; }

    // Fase 8c — portal do device SERVICO (§11.8). Chamados pelos endpoints /api/node/service/*.
    bool svcIsService() const;
    size_t svcPortalListClients(char *buf, size_t cap);
    bool svcPortalSelect(const char *id); // planRetune + applyRetune (re-tune + reboot)
    void svcPortalStartScan();
    size_t svcPortalScanResults(char *buf, size_t cap);
    bool svcPortalReadConfig(uint32_t node);  // envia GET_CONFIG direto, se não houver um em espera
    bool svcPortalConfigReady(uint32_t node); // reply remontado pronto e recente?
    size_t svcPortalGetReadConfig(char *buf, size_t cap);
    bool svcPortalWriteConfig(const IrrigationWeb::NodeConfigReq &req); // rota DIRECT (§11.6); VIA_GATEWAY=follow-on
    bool svcPortalNodeAction(const IrrigationWeb::NodeAction &a);       // pulso/zona/resync; approve_pair=follow-on
    size_t svcPortalBuildLog(char *buf, size_t cap);
    bool svcPortalExport(void *ctx, ChunkSink sink); // §11.7 despeja o envelope multi-cliente do cofre, em pedaços
    bool svcPortalImport(const char *json, size_t n, bool replace, char *err, size_t errCap); // §11.7 valida+merge
    bool svcPortalSeedConfig(uint32_t node, IrrigationSettings &out); // out = último blob lido do nó (campos geridos)
    uint32_t gwTimeAdopted() const { return 0; } // TODO banca: ts adotado do gateway (HB/ACK); 0=sem RTC

    // Fase 8a — provisionamento WiFi STA (glue ESP32; stub no native)
    void portalWifiStatus(IrrigationWeb::WifiStatusCtx &out);
    void portalWifiStartScan();
    void portalWifiScanResult(IrrigationWeb::WifiScanCtx &out);
    bool portalWifiConnect(const IrrigationWeb::WifiConnectReq &req);
    void portalWifiConnectProgress(IrrigationWeb::WifiConnectCtx &out);
    void portalWifiForget();
    void portalWifiToggle(bool enabled);

    // Fase 8d — site survey (§8.5). Portais (nó §7.2 / SERVICO §11.8) iniciam o beacon;
    // o painel do gateway lê o log. portalStart/Stop valem p/ qualquer papel que beacona.
    bool portalStartSurvey(const IrrigationWeb::SurveyStartReq &r);
    void portalStopSurvey();
    size_t buildSurveyLog(char *buf, size_t cap); // GATEWAY: tabela Cobertura do painel
    void clearSurveyLog();

  protected:
    bool wantPacket(const meshtastic_MeshPacket *p) override;
    ProcessMessage handleReceived(const meshtastic_MeshPacket &received) override;
    int32_t runOnce() override;

  private:
    // §8.9: mini-log de auditoria da estação (100 registros em ring).
    static constexpr size_t AUDIT_CAP = 100;
    AuditRecord auditStore[AUDIT_CAP];
    AuditLog audit{auditStore, AUDIT_CAP};
    bool auditDirty = false;
    uint32_t lastAuditSaveMs = 0;
    void auditEvent(AuditOrigin o, AuditAction a, uint8_t target, AuditResult res, uint32_t node = 0, uint32_t seq = 0);
    bool loadAuditLog();
    bool saveAuditLog();

    // Fase 6b Task 16: log de auditoria persistente em flash no gateway (~5 meses, 256 KB).
    // Somente usado quando role == GATEWAY; inicializado em loadGatewayState().
    LittleFsSegmentStore auditFlashStore{"/prefs/irrig_audit_", FlashAuditRing::MAX_SEGMENTS};
    FlashAuditRing auditFlash{auditFlashStore, 1024}; // 16 segmentos x 1024 registros

    FlashWriter flashWriter;
    // Grava a tabela e, se o conteúdo mudou, sobe a versão que o app consulta (MqttSummary::rev).
    bool saveTable(MqttSummary::Table t, const char *path, const char *tmp, const void *buf, size_t n);
    uint16_t tableRev[MqttSummary::TABLES] = {0};
    struct TableCrc {
        const char *path = nullptr;
        uint32_t crc = 0;
    };
    TableCrc tableCrc[8];
    MqttConfig mqttConfig;
    MqttGateway *mqtt = nullptr;
    bool remoteActor = false, remoteAudited = false;
    bool pairingByApp = false; // quem abriu a janela de pareamento foi o aplicativo
    AuditOrigin actor(AuditOrigin o) const
    {
        return remoteActor && (o == AuditOrigin::PAINEL || o == AuditOrigin::MODO_REMOTO) ? AuditOrigin::APP : o;
    }
    BatteryCutoff batteryCutoff;
    bool factoryResetDone = false; // reset feito, à espera do reboot: o módulo fica parado
    int persistAll(void *);
    CallbackObserver<IrrigationModule, void *> rebootObserver{this, &IrrigationModule::persistAll};
    CallbackObserver<IrrigationModule, void *> deepSleepObserver{this, &IrrigationModule::persistAll};

    void handleCmdValvula(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    void handleCmdGpo(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    void handleCmdMaint(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    void handleSetConfig(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    void handleGetConfig(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    // Pairing handlers — no senderAuthorized check; physical window + button is the authorization (spec §6).
    void handlePairAnnounce(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    void handlePairGrant(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    // Gateway handlers (Fase 4, Task 6: decisões 1-6)
    void handleRemoteCmd(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    void handleResyncSeq(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);   // §11.5 responder
    void handlePingSurvey(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);  // §11.4 responder (todos papéis)
    // Fase 8b — device SERVICO (role == SERVICO). Executores das intents do ServiceController.
    void applyRetune(const char *clientId);   // §11.3 re-tune do canal + reboot
    void svcEmitProbe();                       // §11.4 emissor da sonda PING_SURVEY (broadcast, FROM_SERVICE)
    void emitSurveyBeacon();                   // §8.5 beacon de cobertura PING_SURVEY kind=2 (broadcast)
    bool svcSendResyncRequest(uint32_t node);  // §11.5 RESYNC_SEQ REQUEST (FROM_SERVICE); false = não enviado
    void svcExportToConsole();                 // §11.7 despeja o envelope do cofre no serial (bancada)
    void handleGwAck(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    // OTA local por contato (BLE) — §3.3/§9. ESP32/webserver-only. Helper privado: decompõe o estado de ciclo.
#if defined(ARCH_ESP32) && !MESHTASTIC_EXCLUDE_WEBSERVER
    void otaCycleDecompose(bool &anyValve, bool &anyGpo, bool &groupActive);
    bool otaCycleActive();
#endif
    // Núcleo de confirmação de comando: tracker + motor de grupos + alerta no NACK.
    // Chamado pelo ACK de rádio (handleGwAck) e pelo drive local (ACK sintético no gwTick).
    void confirmCommand(uint32_t node, uint32_t seq, uint8_t reason, bool ok);
    void handleGwHeartbeat(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    void handleGwEvento(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    void handleGwSetConfig(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    uint32_t gwSensorStaleMs(uint32_t node) const; // validade da leitura de sensor de uma estação
    uint16_t gwStationHbMinutes(uint32_t node) const;
    void gwReleaseLevelRule(const LevelRule &old); // regra excluída ou trocada: fecha o que ela mantinha aberto
    // Limite de simultaneidade (OpenGate): vale para toda abertura fora de grupo; renovação nunca é recusada.
    bool gwOutputInUse(const Zone &z) const; // saída aberta, ou com ABRIR a caminho
    void gwSyncOpenGate();
    bool gwHasOpenSlot(const Zone &z);
    // Abertura direta numa saída (pulso, portal): true = proibida por intertravamento ou limite, e já auditada.
    bool gwRefuseOutputOpen(uint32_t node, uint8_t tipo, uint8_t index, AuditOrigin origin);
    // Mesmo veto para uma saída deste nó, em qualquer papel. `from` = quem manda por rádio; 0 = ordem local.
    bool refuseOwnOutputOpen(uint8_t tipo, uint8_t index, uint32_t from, AuditOrigin origin, uint32_t seq = 0);
    // Bomba de um grupo, ou válvula de um grupo em ciclo: só o motor de grupos pode abrir esta saída.
    bool gwGroupOwnsOutput(uint32_t node, uint8_t tipo, uint8_t index) const;
    // Fechar a bomba de um grupo em ciclo = parar o grupo na ordem segura. false = não é o caso.
    bool gwStopGroupOfPump(uint8_t zoneId);
    void gwTick(); // chamado no runOnce do GATEWAY 1×/s
    void gwAutomationTick(); // o que pode abrir saídas: intertravamentos, nível, cronograma, clima, fila de vagas
    void gwActuationTick();  // o que conclui comandos: grupos, "fechar tudo", reenvios
    // Reinício pedido (portal, botão): fecha tudo na ordem segura e só então reinicia ou apaga.
    RestartSequence restartSeq;
    void gwRequestRestart(RestartSequence::Goal goal);
    void gwRestartTick();
    // Fonte única de hora local do gateway: true + segundos-de-epoch local se há RTC válido; false caso contrário.
    bool computeLocalSecs(uint32_t &out) const;
    uint32_t gwSendValveCmd(uint32_t node, uint8_t index, uint8_t tipo, uint8_t action, uint16_t durationS, uint8_t zoneId,
                            uint8_t attempts,
                            AuditOrigin origin = AuditOrigin::PAINEL); // decisão §1 — retorna o txSeq usado (0 se falhou)
                                                                       // node==self ⇒ aciona saída LOCAL
    // Fase 7b: ponto único de decisão de roteamento de open/close de UMA zona.
    // Zona de grupo hidráulico => motor (setDesired); zona livre => false (caminho atual).
    bool routeZoneToGroup(uint8_t zoneId, bool open, uint16_t durationS);
    void gwSendMaintWindow(uint32_t node, uint16_t minutes); // Fase 6b Task 15: janela de manutenção do tamper
    void gwReconcileEpoch(uint32_t node, uint32_t remoteEpoch, bool retry = false);
    void gwRetryConfigPushes();                     // configs que não puderam sair na hora
    bool gwStationInBusyGroup(uint32_t node) const; // tem saída num grupo com ciclo em curso
    // P2P-fallback: preenche os campos de rota de fallback de `cfg` (config de UMA estação
    // `stationNode`) a partir das botoeiras/zonas/grupos do gateway, no push de SET_CONFIG.
    void gwOverlayFallbackRoute(uint32_t stationNode, IrrigationSettings &cfg);
    void gwOverlayGroupPumps(uint32_t stationNode, IrrigationSettings &cfg); // marca as saídas que são bomba de grupo
    void gwRefreshFallbackRoutes(bool pushNow); // após mexer em zona, grupo ou associação
    void commitPairing();
    void factoryReset();  // no gateway fecha as estações antes; nos outros papéis apaga já
    void wipeToFactory(); // apaga chave, config e arquivos e agenda o reboot
    void eraseFarmFiles();
    void logFarmKey(); // dumps primary PSK as base64 to serial (spec §11.2)
    void sendEvento(uint8_t code, uint32_t arg = 0);
    void refreshLedMode(); // call at end of runOnce
    void tickTamper(uint32_t nowMs);
    void resetTamperState();
    void configureSensorPins();
    void configureInputPins();
    void stationInputFired(uint8_t i, uint8_t action); // avisa o gateway e arma o fallback P2P
    bool sendRemoteTrigger(uint8_t i, uint8_t action, uint32_t seq);
    bool loadAllowlist();
    bool saveAllowlist();
    // Saída de uma estação removida. Só entre o gateway e ela, cifrado com a chave do par: quem só tem a chave da
    // rede não consegue apagar uma estação.
    FarmLeaveTracker farmLeaves;     // gateway
    char farmName[24] = {0};         // nome da fazenda no gateway, do aparelho nos outros papéis
    // Nomes por entregar: ao gateway (estação) ou às estações (gateway). Só em RAM: um reinício esquece o envio.
    struct NameSend {
        uint32_t node = 0;
        uint32_t dueMs = 0;
        uint8_t tries = 0;
    } nameSends[StationRegistry::MAX];
    void queueName(uint32_t node, uint32_t delayMs);
    void dropName(uint32_t node);
    void nameTick();
    bool sendName(uint32_t node, uint8_t kind);
    void handleStationName(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    FarmLeaveChallenge farmLeaveAsk; // estação
    bool farmLeaveDue = false;       // estação: apagar-se no próximo runOnce, fora da recepção do pacote
    bool gwKnowsStation(uint32_t node) const { return allowlist.contains(node) || gateway.stations.byNode(node); }
    void gwFarmLeaveTick();
    bool saveFarmLeaves();
    bool sendFarmLeave(uint32_t node, uint8_t kind, uint32_t nonce);
    void handleFarmLeave(const meshtastic_MeshPacket &mp);
    bool loadGatewayState();
    bool saveGatewayState(); // persiste stations, zones, programs, mirror
    bool loadInterlocks();      // Fase 6b: carrega tabela de intertravamentos do flash
    bool saveInterlocks();      // Fase 6b: persiste tabela de intertravamentos (staged-write)
    bool loadSensorNames();     // Fase 6b Task 18: carrega nomes de sensores do flash
    bool saveSensorNames();     // Fase 6b Task 18: persiste nomes de sensores (staged-write)
    bool loadGroups();          // Fase 7a: carrega tabela de grupos hidráulicos do flash
    bool saveGroups();          // Fase 7a: persiste tabela de grupos hidráulicos (staged-write)
    bool loadLevels();          // controle de nível: carrega tabela do flash
    bool saveLevels();          // controle de nível: persiste tabela (staged-write)
    bool loadWeather();         // carrega config + regras de supressão climática
    bool saveWeatherConfig();   // persiste WeatherConfig (staged-write)
    bool saveWeatherRules();    // persiste WeatherRuleTable (staged-write)
    // Veredito de supressão climática para a zona (resolve grupo-dono via OR).
    WeatherVerdict weatherVerdictForZone(uint8_t zoneId);
    IrrigationSettings mergeRemoteConfig(const IrrigationSettings &fresh, uint32_t newEpoch) const;
    void activateSettings(const IrrigationSettings &merged);
    void sendAck(uint32_t to, uint32_t ackedSeq, uint8_t status, uint8_t reason);
    bool sendHeartbeat(); // false = não saiu: nada conta como reportado
    static constexpr uint32_t HB_SETTLE_MS = 5000;
    void requestSettledHeartbeat(); // após trocar a config: espera o debounce, senão iria sem os sensores
    // Pacote de dados já endereçado; nullptr (com LOG_WARN) se o pool esgotou: quem chama desiste do envio.
    meshtastic_MeshPacket *newPacket(NodeNum to);
    void logMemory(); // 1×/h: no longo prazo, um mínimo que só cai denuncia vazamento
    // Choke point de envio: aplica prioridade por tipo e o gate de airtime
    // (HB/survey cedem sob congestionamento; comando/ACK/alarme sempre passam).
    // Devolve true se enviado, false se barrado (pacote é liberado).
    bool txPacket(meshtastic_MeshPacket *p);
    bool senderAuthorized(uint32_t from, uint16_t flags) const;
    uint16_t batteryCentiV() const;

    // settings must be declared before driver and valves so it is constructed
    // first and can feed the ValveController initializer (reference member).
    IrrigationSettings settings;
    GpioValveDriver driver;
    ValveController valves;
    GpioGpoDriver gpoDriver;
    GpoController gpos;
    SeqTable seqTable;
    RateLimiter rateLimiter;       // comandos de saída (cmdRatePerMin)
    RateLimiter configLimiter{20}; // SET/GET_CONFIG: não competem com comandos
    RateLimiter probeLimiter{10};  // sondas, pareamento e resync
    FragmentReassembler reasm;
    StationPairing stationPairing;
    GatewayPairing gatewayPairing;
    Allowlist allowlist;
    LedPatternController led;
    PortalSession portal; // ciclo de vida do AP do captive portal (Fase 5b)
    // Gateway aggregate — only meaningful when role == GATEWAY (Task 6, decisão §1).
    IrrigationGateway gateway;
    // Fase supressão meteorológica: cliente de rede (ARCH_ESP32 only; no-op no nativo).
    WeatherClient weatherClient;
    // Fase 6b: bitmask de zonas já fechadas por intertravamento (borda de subida).
    // Indexado por zoneId (0..255); usa array compacto de 32 bytes (256 bits).
    uint8_t interlockClosedMask[32] = {0};
    // Cooldowns de reconciliação de epoch indexados por nó (Fix 3: node-keyed, não por posição na allowlist).
    struct EpochCooldown {
        uint32_t node = 0;
        uint32_t lastMs = 0;
        uint32_t remoteEpoch = 0; // o último que a estação disse ter
        uint8_t sent = 0;         // envios seguidos sem notícia da estação
        bool due = false;         // há config à espera de poder sair ou ser pedida, ou enviada e por confirmar
    };
    EpochCooldown epochCooldowns[StationRegistry::MAX];
    uint32_t lostWritesSeen = 0; // gateway: gravações perdidas que já viraram alerta
    TxSequence txSeq;
    void saveSeqTable();
    void reserveTxSeq(); // salva o próximo bloco quando o atual está acabando
    // ACK sintético do drive local: confirmado no próximo gwTick para não reentrar no
    // loop de emissão do motor de grupos (noteSent roda depois de gwSendValveCmd).
    struct LocalAck {
        uint32_t node = 0;
        uint32_t seq = 0;
        uint8_t zoneId = 0;
        uint8_t reason = 0; // REASON_NONE = acionou
    };
    LocalAck pendingLocalAck[ZoneTable::MAX];
    uint8_t pendingLocalAckCount = 0;
    void confirmLocalCommand(const LocalAck &a);
    uint32_t lastHeartbeatMs = 0;
    uint32_t hbJitterMs = 0;           // offset de jitter atual (reavaliado no epoch)
    uint32_t hbSeedEpoch = 0xFFFFFFFF; // epoch com que hbJitterMs foi semeado
    uint32_t lastGatewayRxMs = 0; // last millis() we received a packet from boundGateway
    // Enlace (repetidor): última métrica de rx do gateway + ring de histórico p/ o portal.
    int8_t linkSnrQ = 0;
    int16_t linkRssi = 0;
    uint32_t linkAtS = 0; // Time::getMillisMonotonic() / 1000 da última escuta
    uint8_t linkHist[12] = {0};
    uint8_t linkHistCount = 0;
    uint8_t linkHistHead = 0;
    void noteGatewayLink(int8_t snrQ, int16_t rssi);
    bool safeMode = false;
    bool provisioned = false; // false = nó de fábrica (sem config salva no boot) → wizard de 1º boot (§6)
    bool awaitingSetup = false; // boot logo após um reset de fábrica: só o assistente ou o pareamento configuram o nó
    // Janela de acesso (Portal AP + BLE) nos nós de campo — spec 2026-08-11.
    bool bleReleasedThisBoot = false; // BLE já foi liberado (RAM) nesta sessão; release é sticky até reboot.
    bool apWasUp = false;             // nível anterior de portal.apShouldBeUp() p/ detectar a borda OPEN->CLOSED.
    bool bleWindowActive = false;     // janela BLE sob demanda ativa neste boot (WiFi off, BLE on)
    uint32_t bleWindowDeadlineMs = 0; // fim da janela BLE -> reboot de retorno
    bool bootHeartbeatPending = true; // boot ou config nova: heartbeat assim que possível
    IrrigationAirtime::HeartbeatRetry hbRetry;
    // Controle de LOG_WARN de RTC (1×/h para não spam)
    uint32_t lastRtcWarnMs = 0;
    uint32_t lastMemLogMs = 0;
    bool memLogged = false;
    SensorSampler sampler;
    // Fase 8d — site survey (§8.5): beacon (qualquer papel que beacona) + log (gateway).
    SurveyBeacon surveyBeacon;
    SurveyLog surveyLog;
    // Fase 8b — device SERVICO: cofre + controlador. Alocados só quando role == SERVICO.
    LittleFsProfileStore *svcStore = nullptr;
    ServiceController *svc = nullptr;
    // Fase 8c — leitura de config de um nó pelo device: GET_CONFIG → SET_CONFIG reply remontado
    // (cacheado, NÃO aplicado em si mesmo, ao contrário de handleSetConfig da estação).
    void handleSvcSetConfigReply(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    IrrigationWeb::ConfigReadState svcRead;
    IrrigationSettings svcReadBlob;
    // Fase 6b Task 14c: estado da réplica local de intertravamento (estação).
    // Latch por regra (>= MAX_LOCAL_INTERLOCKS entradas); prev-mask p/ borda de subida.
    bool localInterlockLatch[IrrigationSettings::MAX_LOCAL_INTERLOCKS] = {false};
    uint8_t localFecharValvPrev = 0;
    uint8_t localFecharGpoPrev = 0;
    // Tamper (§8.12): debounce próprio, fora dos 4 slots de sensor.
    bool tamperActive = false;
    bool tamperRawLast = false;
    uint32_t tamperRawSinceMs = 0;
    bool tamperInit = false;
    // Janela de manutenção do tamper (Fase 6b Task 15): suprime EV_TAMPER enquanto durar.
    // tamperMaintMs == 0 = janela fechada. Combinado com portal.apShouldBeUp() por OR.
    uint32_t tamperMaintSinceMs = 0;
    uint32_t tamperMaintMs = 0;
    void setTamperMaintWindow(uint16_t minutes);

    // ── Modo Remoto (Task 6/7) ────────────────────────────────────────────────
    // Política de acionamento por entrada (fonte): aplica polaridade, debounce,
    // nível/borda e emite Intent. Fonte única de acionamento por GPIO.
    InputActuationPolicy _inputPolicy[IrrigationSettings::MAX_DIGITAL_IN];
    // Epoch com que _inputPolicy[] foi (re)configurado. configure() reseta o debounce,
    // então só reconfiguramos quando o epoch muda (ou na 1ª passagem).
    uint32_t _inputPolicyEpoch = 0xFFFFFFFF;
    // Última `action` resolvida por entrada (p/ o fallback P2P despachar com a mesma intenção).
    uint8_t _inputLastAction[IrrigationSettings::MAX_DIGITAL_IN] = {0};
    uint8_t _inputReported = 0, _inputReportedKnown = 0; // estação: o que o último heartbeat levou das entradas REPORT
    void reportedInputs(uint8_t &known, uint8_t &active) const;
    bool inputReportDue() const;
    // Reserva para as regras de nível as entradas que elas usam, e liberta as que deixaram de usar.
    void gwSyncLevelInputs();
    bool gwInputModes(uint32_t node, uint8_t modes[IrrigationSettings::MAX_DIGITAL_IN], uint8_t &activeLow) const;
    uint8_t _inputAccepted = 0; // estação: bit i = o último acionamento da entrada i teve resposta OK
    uint32_t inputRenewInterval(uint8_t i) const;
    // Feedback transiente de comando no LED de status (CMD_INFLIGHT/CMD_OK/CMD_FAIL).
    bool _cmdFeedbackActive = false;
    uint32_t _cmdFeedbackSinceMs = 0;
    LedPatternController::Mode _cmdFeedbackMode = LedPatternController::Mode::CMD_OK;
    void beginCmdFeedback(LedPatternController::Mode m);
    ZoneFeedback _zoneFeedback; // zona acionada por entrada local do gateway, à espera do ACK
    void resolveZoneFeedback(uint8_t zoneId, bool ok);
    RemoteFallbackTracker _fallback{REMOTE_FALLBACK_DEFAULT_MS};
    RemoteAnswerCache _remoteAnswers; // gateway
    // casamento ACK direto → feedback de comando: seq do comando direto P2P emitido por entrada.
    struct PendingDirect { uint32_t seq = 0; bool armed = false; };
    PendingDirect _pendingDirect[IrrigationSettings::MAX_DIGITAL_IN];
    // Cache change-driven: último estado de LEDs por nó-gatilho (até 16 entradas).
    static constexpr size_t LED_CACHE_MAX = 16;
    struct LedCacheEntry { uint32_t node = 0; uint8_t states = 0; };
    LedCacheEntry _ledCache[LED_CACHE_MAX];
    uint8_t _ledCacheCount = 0;
    uint8_t _ledCacheNext = 0; // próximo slot a reciclar quando cheio
    // Lê/atualiza o cache node→states; retorna 0xFF se node não está no cache.
    uint8_t _ledCacheLookup(uint32_t node) const;
    void _ledCacheSet(uint32_t node, uint8_t states);
    // Persistência da tabela de associações.
    bool loadRemoteButtons();
    bool saveRemoteButtons();
    // Estado de zona: driver local (válvula/GPO) para zona do próprio gateway; StationTelemetry (ACK ou HB)
    // com o prazo de zoneTimers para zona remota, seja ou não de grupo.
    ZoneLive gwZoneLive(const Zone &z) const;
    uint8_t outputRefusal = 0; // NackReason da última saída do próprio gateway que recusou abrir
    ZoneLive gwOutputLive(const Zone &z) const; // o timer da própria saída, com as folgas do grupo
    bool gwZoneIsOpen(uint8_t zoneId) const;
    bool gwZoneKnownClosed(const Zone &z) const; // relato recente de fechada e nenhum ABRIR a caminho
    bool gwGroupBusy(uint8_t groupId) const;     // ciclo em curso: só o motor mexe na bomba e nas válvulas
    const HydraulicGroup *gwGroupOfPump(uint8_t zoneId) const;
    void gwCloseQueueTick();
    bool gwStopZoneOutput(const Zone &z);   // fecha direto na saída se puder estar aberta; false = nada foi enviado
    void gwStopProgramZone(uint8_t zoneId); // programa interrompido: fecha a zona da etapa (0 = nenhuma)
    void gwNoteCommandAcked(const CommandTracker::Retry &cmd, uint32_t sentAtMs); // atualiza zoneTimers
    void gwObserveOutputs(const StationTelemetry &tel);                           // idem, a partir do relato
    // Handlers de botoeira remota.
    void handleRemoteLed(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    void handleRemoteTrigger(const meshtastic_MeshPacket &mp, const IrrigationProto::Header &h);
    // Retorna a 1ª zona comandada; 0 = nenhuma associação ou tudo bloqueado.
    uint8_t gwFireRemote(uint32_t node, uint8_t inputIdx, uint8_t action);
    uint8_t gwRemoteWouldOpen(uint32_t node, uint8_t inputIdx, uint8_t action) const; // 0 = só fecha
    void gwPushRemoteLed();
    void applyLocalRemoteLeds(uint8_t states);
    // Apply-helpers chamados pelo CRUD de associações (endpoints Task 8).
    uint8_t gwAllocRemoteId() const;
    void gwPushStationBtnConfig(const RemoteAssoc &a);
    // Recomputa e grava btnMask/ledIdx para um nó-gatilho a partir da tabela inteira.
    void gwRecomputeNodeBtnConfig(uint32_t node);
    // Task 8: grava digitalInMode[4]+polaridade de uma estação (ou do próprio gateway) e
    // empurra via SET_CONFIG reusando configEpoch (bump desiredEpoch + gwReconcileEpoch).
    // modes[] traz InputMode como uint8_t; retorna false se o nó não é conhecido.
    bool gwPushStationInputConfig(uint32_t node, const uint8_t modes[IrrigationSettings::MAX_DIGITAL_IN],
                                  uint8_t activeLow);
    // Abertura/fechamento pelo caminho manual (extrai helper para reuso sem duplicar coreografia).
    bool gwRunCommandOpen(uint8_t zoneId);
    static uint16_t gwManualOpenS(const Zone &z);
    bool gwRunCommandClose(uint8_t zoneId);
};

extern IrrigationModule *irrigationModule;
