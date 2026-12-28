#include "modules/irrigation/IrrigationWebEndpoints.h"
#if !MESHTASTIC_EXCLUDE_WEBSERVER

#include "gps/RTC.h"
#include "modules/irrigation/IrrigationEndpointHelpers.h" // sendJson/sendParseErrors/readBody
#include "modules/irrigation/IrrigationModule.h"
#include "modules/irrigation/IrrigationSettings.h" // migrateIrrigationSettings (hStations lê o blob)
#include "modules/irrigation/IrrigationWebApi.h"

#include <Arduino.h> // millis()
#include <cstdlib>   // atoi
#include <memory>
#include <new>    // std::nothrow
#include <string> // std::string (getQueryParameter)

// Mesma sequência de include do esp32_https_server usada por ContentHandler.cpp:
// "#undef str" antes dos headers do servidor (workaround gcc bug 57824).
#undef str
#include <ResourceNode.hpp>

using namespace httpsserver;
using namespace IrrigationWeb;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static bool gwReady()
{
    return irrigationModule && irrigationModule->gwIsGateway();
}

// Monta a resposta no buffer partilhado (não cabe na stack de 8 KB do loopTask). build(buf, cap) devolve 0 em erro.
template <class Build> static void sendBuilt(HTTPResponse *res, Build build)
{
    ScratchBuffer sb;
    if (!scratchOk(sb, res))
        return;
    if (!build(sb.data(), sb.size())) {
        res->setStatusCode(500);
        return;
    }
    sendJson(res, sb.data());
}

// Para o que pode passar do buffer partilhado: write(JsonWriter &) sai em blocos, à medida que é gerado.
template <class Write> static void sendStreamed(HTTPResponse *res, Write write)
{
    char chunk[512];
    res->setStatusCode(200);
    res->setHeader("Content-Type", "application/json");
    res->setHeader("Cache-Control", "no-store");
    JsonWriter w(
        chunk, sizeof(chunk),
        [](void *ctx, const char *data, size_t n) { return writeAll(static_cast<HTTPResponse *>(ctx), data, n); }, res);
    write(w);
    w.done();
}

// {"errors":["msg"]}
static void sendError(HTTPResponse *res, const char *msg, int status = 400)
{
    char out[192];
    JsonWriter w(out, sizeof(out));
    w.beginObject();
    w.key("errors");
    w.beginArray();
    w.str(msg[0] ? msg : "erro");
    w.endArray();
    w.endObject();
    sendJson(res, w.done() ? out : "{\"errors\":[\"erro\"]}", status);
}

static void sendZones(HTTPResponse *res)
{
    ZoneLive live[ZoneTable::MAX];
    irrigationModule->gwFillZonesLive(live);
    sendBuilt(res, [&](char *b, size_t cap) { return buildZones(irrigationModule->gwState().zones, live, b, cap); });
}

static void sendPrograms(HTTPResponse *res)
{
    sendBuilt(res, [](char *b, size_t cap) { return buildPrograms(irrigationModule->gwState().scheduler, b, cap); });
}

static void sendInterlocks(HTTPResponse *res)
{
    sendBuilt(res, [](char *b, size_t cap) { return buildInterlocks(irrigationModule->gwState().interlocks, b, cap); });
}

static void sendGroups(HTTPResponse *res)
{
    sendBuilt(res, [](char *b, size_t cap) { return buildGroups(irrigationModule->gwState().groups, b, cap); });
}

static void sendLevels(HTTPResponse *res)
{
    sendBuilt(res, [](char *b, size_t cap) { return buildLevelControls(irrigationModule->gwState().levels, b, cap); });
}

static void sendRemote(HTTPResponse *res)
{
    sendBuilt(res, [](char *b, size_t cap) { return irrigationModule->remoteBuildStatus(b, cap); });
}

// ---------------------------------------------------------------------------
// GET handlers
// ---------------------------------------------------------------------------

static void hAlerts(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    sendBuilt(res, [](char *b, size_t cap) { return irrigationModule->gwBuildAlerts(b, cap); });
}

static void hOverview(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    const IrrigationGateway &g = irrigationModule->gwState();
    OverviewCtx c = {};
    c.hasRtc = irrigationModule->gwHasRtc();
    c.stationCount = (uint16_t)g.stations.count();
    c.running = g.scheduler.running() ? 1 : 0;
    c.runningZoneId = g.scheduler.currentZone();
    c.runningRemainS = g.scheduler.remainingS(irrigationModule->gwLocalSecs());
    ZoneLive live[ZoneTable::MAX];
    c.openCount = irrigationModule->gwFillZonesLive(live);
    c.nowEpoch = getValidTime(RTCQualityDevice, false);
    c.alertCount = irrigationModule->gwUnackedAlertCount(); // pendentes (não o total do ring)
    // Fase 9: estado de pareamento pendente (§6) — announce recebido com a janela fechada.
    c.pairingPending = irrigationModule->gwPairingPending();
    c.pairingNodeId = irrigationModule->gwPairingNode();
    c.pairingSecondsLeft = irrigationModule->gwPairingSecondsLeft();
    c.selfNode = irrigationModule->gwSelfNode();
    c.farmName = irrigationModule->gwFarmName();
    irrigationModule->gwFillRemoved(c);
    char buf[832];
    if (!buildOverview(c, buf, sizeof(buf))) {
        res->setStatusCode(500);
        return;
    }
    sendJson(res, buf);
}

static void hStations(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    const IrrigationGateway &g = irrigationModule->gwState();
    const uint32_t nowMs = millis();

    std::unique_ptr<StationView[]> views(new (std::nothrow) StationView[StationRegistry::MAX]); // ~1,1 KB: fora da stack
    if (!views) {
        res->setStatusCode(503);
        return;
    }
    size_t n = 0;
    for (size_t i = 0; i < g.stations.count() && n < StationRegistry::MAX; i++) {
        const StationEntry *e = g.stations.nodeAt(i);
        if (!e)
            continue;
        const StationTelemetry *tel = g.telemetry.byNode(e->node);

        uint32_t lastHeard = g.monitor.lastHeardMs(e->node);
        // Subtração sem sinal: continua certa depois da volta do millis(). 0 = nunca ouvida (contrato da UI).
        uint32_t secsSinceHeard = lastHeard ? (nowMs - lastHeard) / 1000 : 0;
        bool silent = (uint64_t)secsSinceHeard * 1000 > (uint64_t)e->silencioAlertaMin * 60000;

        StationView &v = views[n++];
        v.node = e->node;
        v.name = e->name;
        v.sync = computeSync(e->desiredEpoch, tel ? tel->configEpoch : 0, silent);
        v.heard = lastHeard != 0;
        v.secsSinceHeard = secsSinceHeard;
        v.vbatCentiV = tel ? tel->vbatCentiV : 0;
        v.vpanelCentiV = tel ? tel->vpanelCentiV : 0;
        v.snrQuarterDb = tel ? tel->snrQuarterDb : 0;
        v.rebootCount = tel ? tel->rebootCount : 0;
        v.flags = tel ? tel->flags : 0;
        v.rssiDbm = tel ? tel->rssiDbm : 0;
        v.lat = e->lat;
        v.lon = e->lon;

        // Fase 9: config desejada (heartbeat + limiares) e saídas físicas, do blob adotado.
        IrrigationSettings cfg;
        if (e->desiredEpoch != 0 && migrateIrrigationSettings(e->blob, sizeof(e->blob), cfg)) {
            v.hbMinutes = cfg.hbMinutes;
            v.vbatAvisoCentiV = cfg.vbatAvisoCentiV;
            v.vbatCriticaCentiV = cfg.vbatCriticaCentiV;
            uint8_t oc = 0;
            for (uint8_t k = 0; k < IrrigationSettings::MAX_VALVES && oc < StationView::MAX_OUTPUTS; k++)
                if (cfg.pinsHbridgeA[k] >= 0) {
                    v.outputs[oc].tipo = 0;
                    v.outputs[oc].index = k;
                    oc++;
                }
            for (uint8_t k = 0; k < IrrigationSettings::MAX_GPO && oc < StationView::MAX_OUTPUTS; k++)
                if (cfg.pinsGpo[k] >= 0) {
                    v.outputs[oc].tipo = 1;
                    v.outputs[oc].index = k;
                    oc++;
                }
            v.outputCount = oc;
        }
    }

    sendStreamed(res, [&](JsonWriter &w) { writeStations(w, views.get(), n); }); // 16 estações passam de 8 KB
}

// POST /api/gateway/stations/config — edita nome (só no gateway) e heartbeat/limiares/coords + re-push §5.4
static void hStationsConfig(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[512];
    size_t nb = readBody(req, body, sizeof(body));
    StationConfigReq r;
    ParseResult pr = parseStationConfig(body, nb, r);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    char err[96] = {0};
    if (!irrigationModule->gwApplyStationConfig(r, err, sizeof(err))) {
        sendError(res, err);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// POST /api/gateway/stations/delete — remove estação (trava se há zonas vinculadas)
static void hStationsDelete(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[128];
    size_t nb = readBody(req, body, sizeof(body));
    uint32_t node = 0;
    ParseResult pr = parseStationDelete(body, nb, node);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    int deps = irrigationModule->gwCountZonesForNode(node);
    if (deps > 0) {
        char out[96];
        snprintf(out, sizeof(out), "{\"errors\":[\"%d zona(s) vinculada(s) — mova-as primeiro\"]}", deps);
        sendJson(res, out, 400);
        return;
    }
    if (!irrigationModule->gwRemoveStation(node)) {
        sendJson(res, "{\"errors\":[\"estação inexistente\"]}", 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// POST /api/gateway/stations/pulse — teste de pulso por saída física
static void hStationsPulse(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[128];
    size_t nb = readBody(req, body, sizeof(body));
    StationPulseReq r;
    ParseResult pr = parseStationPulse(body, nb, r);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->gwStationPulse(r)) {
        sendJson(res,
                 "{\"errors\":[\"pulso recusado: saída inexistente, intertravamento ativo, limite de saídas abertas "
                 "atingido ou rádio indisponível\"]}",
                 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

static void hZonesGet(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    sendZones(res);
}

static void hProgramsGet(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    sendPrograms(res);
}

// ---------------------------------------------------------------------------
// POST handlers (parse -> apply -> responder)
// ---------------------------------------------------------------------------

static void hZonesPost(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[512];
    size_t nb = readBody(req, body, sizeof(body));
    Zone z;
    ParseResult pr = parseZoneUpsert(body, nb, z);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    char err[96] = {0};
    if (!irrigationModule->gwApplyZoneUpsert(z, err, sizeof(err))) {
        sendError(res, err);
        return;
    }
    sendZones(res);
}

static void hZonesDelete(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[256];
    size_t nb = readBody(req, body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseZoneDelete(body, nb, id);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    char err[96] = {0};
    if (!irrigationModule->gwApplyZoneDelete(id, err, sizeof(err))) {
        sendError(res, err);
        return;
    }
    sendZones(res);
}

static void hProgramsPost(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[1024];
    size_t nb = readBody(req, body, sizeof(body));
    Program p;
    ParseResult pr = parseProgramUpsert(body, nb, p);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->gwApplyProgramUpsert(p)) {
        sendJson(res, "{\"errors\":[\"tabela cheia\"]}", 400);
        return;
    }
    sendPrograms(res);
}

static void hProgramsToggle(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[256];
    size_t nb = readBody(req, body, sizeof(body));
    uint8_t id = 0;
    bool enabled = false;
    ParseResult pr = parseProgramToggle(body, nb, id, enabled);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->gwApplyProgramToggle(id, enabled)) {
        sendJson(res, "{\"errors\":[\"programa inexistente\"]}", 400);
        return;
    }
    sendPrograms(res);
}

static void hProgramsDelete(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[256];
    size_t nb = readBody(req, body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseProgramDelete(body, nb, id);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->gwApplyProgramDelete(id)) {
        sendJson(res, "{\"errors\":[\"programa inexistente\"]}", 400);
        return;
    }
    sendPrograms(res);
}

static void hCommand(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[512];
    size_t nb = readBody(req, body, sizeof(body));
    WebCommand cmd;
    ParseResult pr = parseCommand(body, nb, cmd);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (cmd.kind == CmdKind::CLOSE_ALL) {
        uint8_t sent = 0;
        if (!irrigationModule->gwCloseAll(sent, true)) {
            sendJson(res, "{\"errors\":[\"rádio desligado: há zonas remotas que não foram fechadas\"]}", 400);
            return;
        }
        char out[40];
        snprintf(out, sizeof(out), "{\"ok\":true,\"sent\":%u}", sent);
        sendJson(res, out);
        return;
    }
    if (!irrigationModule->gwRunCommand(cmd)) {
        sendJson(res,
                 "{\"errors\":[\"comando recusado: zona ou saída inexistente, bateria baixa, intertravamento ativo, limite de "
                 "zonas abertas "
                 "atingido ou rádio indisponível\"]}",
                 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Fase 6b Task 18: intertravamentos, sensores, log de auditoria, manutenção
// NOTA: estes handlers ficam dentro do mesmo guard MESHTASTIC_EXCLUDE_WEBSERVER
// que os demais endpoints — mas o bloco abaixo só compila em ARCH_ESP32 com
// webserver habilitado (condição idêntica a ContentHandler.cpp). As implementações
// são CI-only e não exercitadas pelo native test suite.
// ---------------------------------------------------------------------------

// GET /api/gateway/interlocks — lista regras de intertravamento
static void hInterlocksGet(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    sendInterlocks(res);
}

// POST /api/gateway/interlocks — upsert de uma regra
static void hInterlocksPost(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[512];
    size_t nb = readBody(req, body, sizeof(body));
    InterlockRule rule;
    ParseResult pr = parseInterlockUpsert(body, nb, rule);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->gwApplyInterlockUpsert(rule)) {
        sendJson(res, "{\"errors\":[\"tabela cheia\"]}", 400);
        return;
    }
    sendInterlocks(res);
}

// POST /api/gateway/interlocks/delete — remove uma regra por id
static void hInterlocksDelete(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[256];
    size_t nb = readBody(req, body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseInterlockDelete(body, nb, id);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->gwApplyInterlockDelete(id)) {
        sendJson(res, "{\"errors\":[\"regra inexistente\"]}", 400);
        return;
    }
    sendInterlocks(res);
}

// GET /api/gateway/sensors — leitura de sensores de todas as estações
static void hSensorsGet(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    const IrrigationGateway &g = irrigationModule->gwState();

    GwStationSensors views[StationTelemetryCache::MAX + 1]; // + o próprio gateway
    size_t nViews = 0;

    GwStationSensors &own = views[0];
    own.node = irrigationModule->gwSelfNode();
    own.stationName = "Gateway (local)";
    own.tamper = false;
    own.count = irrigationModule->gwOwnSensors(own.itens, IrrigationProto::HB_MAX_SENSORS);
    if (own.count)
        nViews = 1;

    for (size_t i = 0; i < StationTelemetryCache::MAX; i++) {
        const StationTelemetry *t = g.telemetry.entryAt(i);
        if (!t || !t->node)
            continue;

        GwStationSensors &v = views[nViews++];
        v.node = t->node;
        v.tamper = t->tamper;

        // Nome da estação via StationRegistry; "" se não registrada
        const StationEntry *st = g.stations.byNode(t->node);
        v.stationName = (st && st->name[0]) ? st->name : "";

        // Monta itens de sensor
        v.count = 0;
        for (uint8_t k = 0; k < t->sensorCount && k < IrrigationProto::HB_MAX_SENSORS; k++) {
            GwSensorItem &item = v.itens[v.count++];
            item.idx = t->sensors[k].id;
            item.tipo = t->sensors[k].tipo;
            item.valueCenti = t->sensors[k].valueCenti;
            const char *nm = g.sensorNames.get(t->node, t->sensors[k].id);
            item.name = nm ? nm : "";
        }
    }

    sendBuilt(res, [&](char *b, size_t cap) { return buildSensorsGateway(views, nViews, b, cap); });
}

// POST /api/gateway/sensors/name — define nome de um sensor de uma estação
static void hSensorsName(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[256];
    size_t nb = readBody(req, body, sizeof(body));
    uint32_t node = 0;
    uint8_t idx = 0;
    char name[sizeof(SensorName::name)];
    ParseResult pr = parseSensorName(body, nb, node, idx, name, sizeof(name));
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->gwApplySensorName(node, idx, name)) {
        sendJson(res, "{\"errors\":[\"tabela de nomes cheia\"]}", 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

static constexpr uint32_t AUDIT_SEND_MS = 8000;
static constexpr size_t AUDIT_LINE_MAX = 128; // o maior registro JSON tem ~105 bytes

// GET /api/gateway/audit — log de auditoria flash do gateway (JSON ou CSV)
// Parâmetros de query: fmt=json|csv  n=<maxRecords> (padrão 500)
static void hAudit(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    // Lê parâmetros de query: fmt e n
    ResourceParameters *params = req->getParams();
    std::string fmtVal;
    bool wantCsv = false;
    if (params->getQueryParameter("fmt", fmtVal) && fmtVal == "csv")
        wantCsv = true;

    size_t maxRecords = 500;
    std::string nVal;
    if (params->getQueryParameter("n", nVal)) {
        int parsed = 0;
        for (char c : nVal)
            if (c >= '0' && c <= '9')
                parsed = parsed * 10 + (c - '0');
        if (parsed > 0)
            maxRecords = (size_t)parsed;
    }

    res->setStatusCode(200);
    res->setHeader("Content-Type", wantCsv ? "text/csv" : "application/json");

    // Transmite registro a registro (mesmo formato de FlashAuditRing::toCsv/toJson) em vez de montar tudo no heap.
    const FlashAuditRing &log = irrigationModule->auditFlashRef();
    const size_t total = log.count();
    if (maxRecords > total)
        maxRecords = total;
    char chunk[768];
    size_t o = (size_t)snprintf(chunk, sizeof(chunk), "%s", wantCsv ? "ts,origem,acao,alvo,resultado,node,seq\n" : "[");
    const uint32_t startMs = Time::getMillis();
    for (size_t i = 0; i < maxRecords; i++) {
        AuditRecord r;
        // send() bloqueia o loop: com cliente lento, entrega só os mais recentes, em JSON ainda válido.
        if (Throttle::hasElapsed(startMs, AUDIT_SEND_MS) || !log.at(i, r))
            break;
        if (sizeof(chunk) - o < AUDIT_LINE_MAX) {
            if (!writeAll(res, chunk, o))
                return;
            o = 0;
        }
        int lw;
        if (wantCsv)
            lw = snprintf(chunk + o, sizeof(chunk) - o, "%u,%u,%u,%u,%u,%08x,%u\n", (unsigned)r.tsSecs, r.origin, r.action,
                          r.target, r.result, (unsigned)r.node, (unsigned)r.seq);
        else
            lw = snprintf(chunk + o, sizeof(chunk) - o,
                          "%s{\"ts\":%u,\"origem\":%u,\"acao\":%u,\"alvo\":%u,\"resultado\":%u,\"node\":%u,\"seq\":%u}",
                          i ? "," : "", (unsigned)r.tsSecs, r.origin, r.action, r.target, r.result, (unsigned)r.node,
                          (unsigned)r.seq);
        if (lw > 0)
            o += (size_t)lw;
    }
    if (!wantCsv)
        chunk[o++] = ']'; // cabe: o snprintf acima sempre deixa pelo menos 1 byte (o NUL)
    writeAll(res, chunk, o);
}

// POST /api/gateway/system/ble-window — janela BLE sob demanda (5/10/15 min): WiFi off,
// BLE on por N min; device reboota e volta sozinho ao normal. Ver spec 2026-09-27.
static void hBleWindow(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[128];
    size_t nb = readBody(req, body, sizeof(body));
    JsonReader rd(body, nb);
    int64_t minutes = 0;
    if (!rd.getInt("minutes", minutes) || (minutes != 5 && minutes != 10 && minutes != 15)) {
        sendJson(res, "{\"ok\":false,\"errors\":[\"minutes deve ser 5, 10 ou 15\"]}", 400);
        return;
    }
    char out[64];
    snprintf(out, sizeof(out), "{\"ok\":true,\"minutes\":%d}", (int)minutes);
    sendJson(res, out); // responde antes do reboot
    irrigationModule->startBleWindow((uint8_t)minutes);
}

// POST /api/gateway/maint — abre/fecha janela de manutenção de tamper numa estação
static void hMaint(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[256];
    size_t nb = readBody(req, body, sizeof(body));
    uint32_t node = 0;
    uint16_t minutes = 0;
    ParseResult pr = parseMaintWindow(body, nb, node, minutes);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    irrigationModule->gwOpenMaintWindow(node, minutes);
    sendJson(res, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Fase 7b: grupos hidráulicos
// ---------------------------------------------------------------------------

// GET /api/gateway/groups — lista de config dos grupos
static void hGroupsGet(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) { res->setStatusCode(404); return; }
    sendGroups(res);
}

// GET /api/gateway/groups/status — status ao vivo por grupo
static void hGroupsStatus(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) { res->setStatusCode(404); return; }
    const IrrigationGateway &g = irrigationModule->gwState();

    GroupStatusView views[HydraulicGroupTable::MAX];
    size_t nv = 0;
    for (size_t i = 0; i < g.groups.count() && nv < HydraulicGroupTable::MAX; i++) {
        const HydraulicGroup *grp = g.groups.groupAt(i);
        if (!grp) continue;
        GroupStatusView &v = views[nv++];
        v.id = grp->id;
        v.name = grp->name;
        v.state = (uint8_t)g.groupEngine.stateOf(grp->id);
        v.pump = g.groupEngine.pumpOn(grp->id);
        v.curZone = g.groupEngine.currentZone(grp->id);
        v.openCount = g.groupEngine.openConfirmedCount(grp->id);
    }
    sendBuilt(res, [&](char *b, size_t cap) { return buildGroupsStatus(views, nv, b, cap); });
}

// POST /api/gateway/groups — upsert (id=0 => servidor aloca)
static void hGroupsPost(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[768];
    size_t nb = readBody(req, body, sizeof(body));
    HydraulicGroup grp;
    ParseResult pr = parseGroupUpsert(body, nb, grp);
    if (!pr.ok) { sendParseErrors(res, pr); return; }
    char err[96] = {0};
    if (!irrigationModule->gwApplyGroupUpsert(grp, err, sizeof(err))) {
        sendError(res, err);
        return;
    }
    sendGroups(res);
}

// POST /api/gateway/groups/delete — remove por id
static void hGroupsDelete(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[128];
    size_t nb = readBody(req, body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseGroupDelete(body, nb, id);
    if (!pr.ok) { sendParseErrors(res, pr); return; }
    char err[96] = {0};
    if (!irrigationModule->gwApplyGroupDelete(id, err, sizeof(err))) {
        sendError(res, err);
        return;
    }
    sendGroups(res);
}

// POST /api/gateway/groups/command — controle manual do grupo
static void hGroupsCommand(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[256];
    size_t nb = readBody(req, body, sizeof(body));
    uint8_t id = 0; bool open = false; uint16_t dur = 0;
    ParseResult pr = parseGroupCommand(body, nb, id, open, dur);
    if (!pr.ok) { sendParseErrors(res, pr); return; }
    if (!irrigationModule->gwRunGroupCommand(id, open, dur)) {
        sendJson(res, "{\"errors\":[\"comando recusado: grupo inexistente ou bloqueado por intertravamento\"]}", 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Fase 8b (Task 7): controle de nível por boia
// ---------------------------------------------------------------------------

// GET /api/gateway/levels — lista de regras de controle de nível
static void hLevelsGet(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) { res->setStatusCode(404); return; }
    sendLevels(res);
}

// POST /api/gateway/levels — upsert (id=0 => servidor aloca)
static void hLevelsPost(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[512];
    size_t nb = readBody(req, body, sizeof(body));
    LevelRule r;
    ParseResult pr = parseLevelUpsert(body, nb, r);
    if (!pr.ok) { sendParseErrors(res, pr); return; }
    char err[96] = {0};
    if (!irrigationModule->gwApplyLevelUpsert(r, err, sizeof(err))) {
        sendError(res, err);
        return;
    }
    sendLevels(res);
}

// POST /api/gateway/levels/delete — remove por id
static void hLevelsDelete(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[128];
    size_t nb = readBody(req, body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseLevelDelete(body, nb, id);
    if (!pr.ok) { sendParseErrors(res, pr); return; }
    if (!irrigationModule->gwApplyLevelDelete(id)) {
        sendJson(res, "{\"errors\":[\"regra inexistente\"]}", 400);
        return;
    }
    sendLevels(res);
}

// ---------------------------------------------------------------------------
// Modo Remoto (Task 8): 4 endpoints CI-only.
// Gateados por gwReady() (role==GATEWAY verificado internamente pelo módulo).
// ---------------------------------------------------------------------------

// GET /api/gateway/remote — estado ao vivo das saídas remotas (dedup por targetZoneId)
static void hRemote(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    sendRemote(res);
}

// POST /api/gateway/remote — upsert de associação botoeira→saída  {id?,enabled?,targetZoneId,triggers:[...]}
static void hRemoteUpsert(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[512];
    size_t nb = readBody(req, body, sizeof(body));
    if (!irrigationModule->remoteApplyUpsert(body, nb)) {
        sendJson(res, "{\"errors\":[\"requisição inválida ou zona inexistente\"]}", 400);
        return;
    }
    sendRemote(res);
}

// POST /api/gateway/remote/delete — remove associação por id  {id:1..255}
static void hRemoteDelete(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[128];
    size_t nb = readBody(req, body, sizeof(body));
    if (!irrigationModule->remoteApplyDelete(body, nb)) {
        sendJson(res, "{\"errors\":[\"associação inexistente\"]}", 400);
        return;
    }
    sendRemote(res);
}

// POST /api/gateway/remote/command — toggle manual da saída  {targetZoneId:1..255}
static void hRemoteCommand(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[128];
    size_t nb = readBody(req, body, sizeof(body));
    if (!irrigationModule->remoteRunCommand(body, nb)) {
        sendJson(res, "{\"errors\":[\"comando inválido, zona inexistente ou recusada (intertravamento ou limite)\"]}", 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// POST /api/gateway/import — substitui as tabelas de config pelas de um envelope de backup (§5.5).
// NÃO toca PSK/canal; NÃO reinicializa; NÃO bumpa epoch das estações. CI-only.
static void hImport(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    ScratchBuffer sb; // mesma capacidade que hExport/gwBuildBackup
    if (!scratchOk(sb, res))
        return;
    size_t nb = readBody(req, sb.data(), sb.size());
    if (!bodyOk(req, res, sb.size()))
        return;
    char resp[384]; // pior caso de buildImportResult: ~300 bytes
    bool ok = irrigationModule->gwImportTables(sb.data(), nb, resp, sizeof(resp));
    sendJson(res, resp, ok ? 200 : 400);
}

// GET /api/gateway/export — backup §5.5 completo (PSK + tabelas) num envelope
// multi-cliente, para o cofre do device SERVICO (Fase 8b §11.7).
static void hExport(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    ScratchBuffer sb;
    if (!scratchOk(sb, res))
        return;
    size_t n = irrigationModule->gwBuildBackup(sb.data(), sb.size()); // CI-only
    if (!n || n >= sb.size()) {
        res->setStatusCode(500);
        return;
    }
    res->setStatusCode(200);
    res->setHeader("Content-Type", "application/json");
    res->setHeader("Content-Disposition", "attachment; filename=\"irrigacao-backup.json\"");
    writeAll(res, sb.data(), n);
}

// GET /api/gateway/survey — pontos de cobertura registrados (§8.5). GATEWAY-only.
static void hSurvey(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    sendBuilt(res, [](char *b, size_t cap) { return irrigationModule->buildSurveyLog(b, cap); }); // CI-only
}

// POST /api/gateway/survey/clear — zera o log de cobertura.
static void hSurveyClear(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    irrigationModule->clearSurveyLog();
    sendJson(res, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Fase 8b: Horário (relógio do gateway)
// ---------------------------------------------------------------------------

// GET /api/gateway/time — estado do relógio do gateway
static void hTime(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char buf[512];
    if (!irrigationModule->gwBuildTimeStatus(buf, sizeof(buf))) {
        res->setStatusCode(500);
        return;
    }
    sendJson(res, buf);
}

// POST /api/gateway/time — set manual { epoch }
static void hTimeSet(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[128];
    size_t nb = readBody(req, body, sizeof(body));
    uint32_t epoch = 0;
    ParseResult pr = parseTimeSet(body, nb, epoch);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->gwSetManualTime(epoch)) {
        sendJson(res, "{\"ok\":false,\"reason\":\"epoch inválido\"}", 400);
        return;
    }
    char buf[512];
    irrigationModule->gwBuildTimeStatus(buf, sizeof(buf));
    sendJson(res, buf);
}

// POST /api/gateway/timezone — { tz } (preset POSIX)
static void hTimezone(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    char body[128];
    size_t nb = readBody(req, body, sizeof(body));
    char tz[40] = {0};
    ParseResult pr = parseTimezone(body, nb, tz, sizeof(tz));
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->gwSetTimezone(tz)) {
        sendJson(res, "{\"ok\":false,\"reason\":\"fuso desconhecido\"}", 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// POST /api/gateway/time/sync — dispara NTP agora (só com WiFi STA)
static void hTimeSync(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    if (!irrigationModule->gwSyncNtpNow()) {
        sendJson(res, "{\"ok\":false,\"reason\":\"sem WiFi\"}", 409);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Supressão meteorológica (Task 12)
// ---------------------------------------------------------------------------

// GET /api/gateway/weather — status completo (config + cache + regras)
static void hWeatherGet(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) { res->setStatusCode(404); return; }
    WeatherStatusCtx c = {};
    c.cfg      = &irrigationModule->gwWeatherConfig();
    c.rules    = &irrigationModule->gwWeatherRules();
    c.cache    = &irrigationModule->gwWeatherCache();
    c.nowEpoch = irrigationModule->gwLocalSecs();
    c.staUp    = irrigationModule->gwStaConnected();
    c.location = irrigationModule->gwNodeLabel();
    sendBuilt(res, [&](char *b, size_t cap) { return buildWeatherStatus(c, b, cap); });
}

// POST /api/gateway/weather/config — habilita/desabilita + coordenadas
static void hWeatherConfigPost(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[256];
    size_t nb = readBody(req, body, sizeof(body));
    WeatherConfigParse p = parseWeatherConfig(body, nb);
    if (!p.ok) {
        sendError(res, p.err);
        return;
    }
    if (!irrigationModule->gwWeatherSetConfig(p.enabled, p.latE7, p.lonE7)) {
        sendError(res, "não foi possível salvar a configuração", 500);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// POST /api/gateway/weather/rule — upsert de regra de supressão
static void hWeatherRulePost(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[1024];
    size_t nb = readBody(req, body, sizeof(body));
    WeatherRuleParse p = parseWeatherRule(body, nb);
    if (!p.ok) {
        char e[128];
        snprintf(e, sizeof(e), "{\"ok\":false,\"errors\":[\"%s\"]}", p.err);
        sendJson(res, e, 400);
        return;
    }
    uint8_t id = irrigationModule->gwWeatherUpsertRule(p.rule);
    if (!id) { sendJson(res, "{\"ok\":false,\"errors\":[\"tabela cheia\"]}", 400); return; }
    char out[64];
    snprintf(out, sizeof(out), "{\"ok\":true,\"id\":%u}", id);
    sendJson(res, out);
}

// POST /api/gateway/weather/rule/delete — remove regra por id
static void hWeatherRuleDelete(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[64];
    size_t nb = readBody(req, body, sizeof(body));
    (void)nb;
    int id = 0;
    const char *p = strstr(body, "\"id\"");
    if (p) id = atoi(p + 4 + strspn(p + 4, "\": "));
    if (id < 1 || id > 255 || !irrigationModule->gwWeatherDeleteRule((uint8_t)id)) {
        sendError(res, "regra inexistente");
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// POST /api/gateway/weather/refresh — dispara poll imediato Open-Meteo
static void hWeatherRefresh(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) { res->setStatusCode(404); return; }
    if (const char *err = irrigationModule->gwWeatherRefresh()) {
        sendError(res, err);
        return;
    }
    sendJson(res, "{\"ok\":true,\"staUp\":true}");
}

// GET /api/gateway/acionamento — grid agregado por nó (UI-Task 1)
static void hAcionamento(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!gwReady()) {
        res->setStatusCode(404);
        return;
    }
    const IrrigationGateway &g = irrigationModule->gwState();
    bool liveActive[IrrigationSettings::MAX_DIGITAL_IN];
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
        liveActive[i] = irrigationModule->gwInputActive(i);

    sendStreamed(res, [&](JsonWriter &w) { // 16 estações com 4 entradas cada passam de 8 KB
        writeAcionamento(w, irrigationModule->gwSelfNode(), irrigationModule->gwNodeLabel(), g.zones, g.remoteButtons,
                         irrigationModule->getSettings(), g.telemetry, liveActive);
    });
}

// POST /api/gateway/acionamento/entrada — upsert de entrada de acionamento
// Body: {node, i, mode, invertido, targetZoneId}
static void hAcionamentoEntradaPost(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[256];
    size_t nb = readBody(req, body, sizeof(body));
    AcionamentoEntradaReq r{};
    ParseResult pr = parseAcionamentoEntrada(body, nb, r);
    if (!pr.ok) {
        char e[256];
        JsonWriter w(e, sizeof(e));
        w.beginObject();
        w.key("ok");
        w.boolean(false);
        w.key("errors");
        w.beginArray();
        for (uint8_t k = 0; k < pr.errorCount && k < 4; k++)
            w.str(pr.errors[k].msg);
        w.endArray();
        w.endObject();
        w.done();
        sendJson(res, e, 400);
        return;
    }
    // Valida targetZoneId != 0 deve existir; 0 e aceito (limpar).
    if (r.targetZoneId != 0 && !irrigationModule->gwState().zones.byId(r.targetZoneId)) {
        sendJson(res, "{\"ok\":false,\"errors\":[\"zona inexistente\"]}", 400);
        return;
    }
    if (!irrigationModule->gwApplyAcionamentoEntrada(r.node, r.i, r.mode, r.invertido, r.targetZoneId)) {
        sendJson(res,
                 "{\"ok\":false,\"errors\":[\"não salvo: tabela de botões cheia (8), estação desconhecida ou que ainda "
                 "não enviou a configuração dela\"]}",
                 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// POST /api/gateway/acionamento/entrada/delete — remove entrada de acionamento
// Body: {node, i}
static void hAcionamentoEntradaDelete(HTTPRequest *req, HTTPResponse *res)
{
    if (!gwReady()) { res->setStatusCode(404); return; }
    char body[64];
    size_t nb = readBody(req, body, sizeof(body));
    uint32_t node = 0;
    uint8_t idx = 0;
    ParseResult pr = parseAcionamentoEntradaDelete(body, nb, node, idx);
    if (!pr.ok) {
        sendJson(res, "{\"ok\":false,\"errors\":[\"body invalido\"]}", 400);
        return;
    }
    if (!irrigationModule->gwApplyAcionamentoEntradaDelete(node, idx)) {
        sendJson(res, "{\"ok\":false,\"errors\":[\"estacao nao configurada ou node desconhecido\"]}", 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Registro
// ---------------------------------------------------------------------------

void registerIrrigationHandlers(HTTPServer *server)
{
    server->registerNode(new ResourceNode("/api/gateway/overview", "GET", &hOverview));
    server->registerNode(new ResourceNode("/api/gateway/alerts", "GET", &hAlerts));
    server->registerNode(new ResourceNode("/api/gateway/stations", "GET", &hStations));
    server->registerNode(new ResourceNode("/api/gateway/stations/config", "POST", &hStationsConfig));
    server->registerNode(new ResourceNode("/api/gateway/stations/delete", "POST", &hStationsDelete));
    server->registerNode(new ResourceNode("/api/gateway/stations/pulse", "POST", &hStationsPulse));
    server->registerNode(new ResourceNode("/api/gateway/zones", "GET", &hZonesGet));
    server->registerNode(new ResourceNode("/api/gateway/zones", "POST", &hZonesPost));
    server->registerNode(new ResourceNode("/api/gateway/zones/delete", "POST", &hZonesDelete));
    server->registerNode(new ResourceNode("/api/gateway/programs", "GET", &hProgramsGet));
    server->registerNode(new ResourceNode("/api/gateway/programs", "POST", &hProgramsPost));
    server->registerNode(new ResourceNode("/api/gateway/programs/toggle", "POST", &hProgramsToggle));
    server->registerNode(new ResourceNode("/api/gateway/programs/delete", "POST", &hProgramsDelete));
    server->registerNode(new ResourceNode("/api/gateway/command", "POST", &hCommand));
    // Fase 6b Task 18: intertravamentos, sensores, log de auditoria, manutenção
    server->registerNode(new ResourceNode("/api/gateway/interlocks", "GET", &hInterlocksGet));
    server->registerNode(new ResourceNode("/api/gateway/interlocks", "POST", &hInterlocksPost));
    server->registerNode(new ResourceNode("/api/gateway/interlocks/delete", "POST", &hInterlocksDelete));
    server->registerNode(new ResourceNode("/api/gateway/sensors", "GET", &hSensorsGet));
    server->registerNode(new ResourceNode("/api/gateway/sensors/name", "POST", &hSensorsName));
    server->registerNode(new ResourceNode("/api/gateway/audit", "GET", &hAudit));
    server->registerNode(new ResourceNode("/api/gateway/maint", "POST", &hMaint));
    server->registerNode(new ResourceNode("/api/gateway/system/ble-window", "POST", &hBleWindow));
    // Fase 7b: grupos hidráulicos
    server->registerNode(new ResourceNode("/api/gateway/groups", "GET", &hGroupsGet));
    server->registerNode(new ResourceNode("/api/gateway/groups/status", "GET", &hGroupsStatus));
    server->registerNode(new ResourceNode("/api/gateway/groups", "POST", &hGroupsPost));
    server->registerNode(new ResourceNode("/api/gateway/groups/delete", "POST", &hGroupsDelete));
    server->registerNode(new ResourceNode("/api/gateway/groups/command", "POST", &hGroupsCommand));
    // Fase 8b (Task 7): controle de nível por boia
    server->registerNode(new ResourceNode("/api/gateway/levels", "GET", &hLevelsGet));
    server->registerNode(new ResourceNode("/api/gateway/levels", "POST", &hLevelsPost));
    server->registerNode(new ResourceNode("/api/gateway/levels/delete", "POST", &hLevelsDelete));
    // Modo Remoto (Task 8): estado ao vivo / upsert / delete / comando manual. CI-only.
    server->registerNode(new ResourceNode("/api/gateway/remote", "GET", &hRemote));
    server->registerNode(new ResourceNode("/api/gateway/remote", "POST", &hRemoteUpsert));
    server->registerNode(new ResourceNode("/api/gateway/remote/delete", "POST", &hRemoteDelete));
    server->registerNode(new ResourceNode("/api/gateway/remote/command", "POST", &hRemoteCommand));
    // Sistema restore: importa tabelas de config de um envelope de backup (NÃO toca PSK). CI-only.
    server->registerNode(new ResourceNode("/api/gateway/import", "POST", &hImport));
    // Fase 8b: export §5.5 completo (PSK + tabelas) p/ o cofre do device SERVICO
    server->registerNode(new ResourceNode("/api/gateway/export", "GET", &hExport));
    // Fase 8d: site survey (§8.5)
    server->registerNode(new ResourceNode("/api/gateway/survey", "GET", &hSurvey));
    server->registerNode(new ResourceNode("/api/gateway/survey/clear", "POST", &hSurveyClear));
    // Fase 8b: Horário (relógio do gateway)
    server->registerNode(new ResourceNode("/api/gateway/time", "GET", &hTime));
    server->registerNode(new ResourceNode("/api/gateway/time", "POST", &hTimeSet));
    server->registerNode(new ResourceNode("/api/gateway/timezone", "POST", &hTimezone));
    server->registerNode(new ResourceNode("/api/gateway/time/sync", "POST", &hTimeSync));
    // Supressão meteorológica (Task 12)
    server->registerNode(new ResourceNode("/api/gateway/weather", "GET", &hWeatherGet));
    server->registerNode(new ResourceNode("/api/gateway/weather/config", "POST", &hWeatherConfigPost));
    server->registerNode(new ResourceNode("/api/gateway/weather/rule", "POST", &hWeatherRulePost));
    server->registerNode(new ResourceNode("/api/gateway/weather/rule/delete", "POST", &hWeatherRuleDelete));
    server->registerNode(new ResourceNode("/api/gateway/weather/refresh", "POST", &hWeatherRefresh));
    // UI-Task 1: grid de acionamento agregado por nó
    server->registerNode(new ResourceNode("/api/gateway/acionamento", "GET", &hAcionamento));
    // UI-Task 2: upsert/delete de entrada de acionamento
    server->registerNode(new ResourceNode("/api/gateway/acionamento/entrada", "POST", &hAcionamentoEntradaPost));
    server->registerNode(new ResourceNode("/api/gateway/acionamento/entrada/delete", "POST", &hAcionamentoEntradaDelete));
}

#endif
