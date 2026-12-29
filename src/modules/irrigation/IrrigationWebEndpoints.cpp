#include "modules/irrigation/IrrigationWebEndpoints.h"
#if !MESHTASTIC_EXCLUDE_WEBSERVER

#include "gps/RTC.h"
#include "modules/irrigation/ApiExchange.h"
#include "modules/irrigation/IrrigationEndpointHelpers.h" // sendJson/sendParseErrors/readBody
#include "modules/irrigation/IrrigationModule.h"
#include "modules/irrigation/IrrigationSettings.h" // migrateIrrigationSettings (hStations lê o blob)
#include "modules/irrigation/IrrigationWebApi.h"
#include "modules/irrigation/PortalApi.h"

#include <Arduino.h> // millis()
#include <cstdlib>   // atoi
#include <memory>
#include <new>    // std::nothrow
#include <string.h>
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
template <class Build> static void sendBuilt(ApiExchange &x, Build build)
{
    ScratchBuffer sb;
    if (!scratchOk(sb, x))
        return;
    if (!build(sb.data(), sb.size())) {
        x.status(500);
        return;
    }
    sendJson(x, sb.data());
}

// Para o que pode passar do buffer partilhado: write(JsonWriter &) sai em blocos, à medida que é gerado.
template <class Write> static void sendStreamed(ApiExchange &x, Write write)
{
    char chunk[512];
    x.status(200);
    x.header("Content-Type", "application/json");
    x.header("Cache-Control", "no-store");
    JsonWriter w(
        chunk, sizeof(chunk),
        [](void *ctx, const char *data, size_t n) { return static_cast<ApiExchange *>(ctx)->write(data, n); }, &x);
    write(w);
    w.done();
}

// {"errors":["msg"]}
static void sendError(ApiExchange &x, const char *msg, int status = 400)
{
    char out[192];
    JsonWriter w(out, sizeof(out));
    w.beginObject();
    w.key("errors");
    w.beginArray();
    w.str(msg[0] ? msg : "erro");
    w.endArray();
    w.endObject();
    sendJson(x, w.done() ? out : "{\"errors\":[\"erro\"]}", status);
}

static void sendZones(ApiExchange &x)
{
    ZoneLive live[ZoneTable::MAX];
    irrigationModule->gwFillZonesLive(live);
    sendBuilt(x, [&](char *b, size_t cap) { return buildZones(irrigationModule->gwState().zones, live, b, cap); });
}

static void sendPrograms(ApiExchange &x)
{
    sendBuilt(x, [](char *b, size_t cap) { return buildPrograms(irrigationModule->gwState().scheduler, b, cap); });
}

static void sendInterlocks(ApiExchange &x)
{
    sendBuilt(x, [](char *b, size_t cap) { return buildInterlocks(irrigationModule->gwState().interlocks, b, cap); });
}

static void sendGroups(ApiExchange &x)
{
    sendBuilt(x, [](char *b, size_t cap) { return buildGroups(irrigationModule->gwState().groups, b, cap); });
}

static void sendLevels(ApiExchange &x)
{
    sendBuilt(x, [](char *b, size_t cap) { return buildLevelControls(irrigationModule->gwState().levels, b, cap); });
}

static void sendRemote(ApiExchange &x)
{
    sendBuilt(x, [](char *b, size_t cap) { return irrigationModule->remoteBuildStatus(b, cap); });
}

// ---------------------------------------------------------------------------
// GET handlers
// ---------------------------------------------------------------------------

static void hAlerts(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    sendBuilt(x, [](char *b, size_t cap) { return irrigationModule->gwBuildAlerts(b, cap); });
}

static void hOverview(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    OverviewCtx c = {};
    irrigationModule->gwFillOverview(c);
    char buf[1120];
    if (!buildOverview(c, buf, sizeof(buf))) {
        x.status(500);
        return;
    }
    sendJson(x, buf);
}

static void hStations(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    const IrrigationGateway &g = irrigationModule->gwState();
    const uint32_t nowMs = millis();

    std::unique_ptr<StationView[]> views(new (std::nothrow) StationView[StationRegistry::MAX]); // ~1,1 KB: fora da stack
    if (!views) {
        x.status(503);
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
            static_cast<BoardHardware &>(v) = hardwareOf(cfg);
        }
    }

    sendStreamed(x, [&](JsonWriter &w) { writeStations(w, views.get(), n); }); // 16 estações passam de 8 KB
}

// POST /api/gateway/stations/config — edita nome (só no gateway) e heartbeat/limiares/coords + re-push §5.4
static void hStationsConfig(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[512];
    size_t nb = x.readBody(body, sizeof(body));
    StationConfigReq r;
    ParseResult pr = parseStationConfig(body, nb, r);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    char err[96] = {0};
    if (!irrigationModule->gwApplyStationConfig(r, err, sizeof(err))) {
        sendError(x, err);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// POST /api/gateway/stations/delete — remove estação (trava se há zonas vinculadas)
static void hStationsDelete(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[128];
    size_t nb = x.readBody(body, sizeof(body));
    uint32_t node = 0;
    ParseResult pr = parseStationDelete(body, nb, node);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    int deps = irrigationModule->gwCountZonesForNode(node);
    if (deps > 0) {
        char out[96];
        snprintf(out, sizeof(out), "{\"errors\":[\"%d zona(s) vinculada(s) — mova-as primeiro\"]}", deps);
        sendJson(x, out, 400);
        return;
    }
    if (!irrigationModule->gwRemoveStation(node)) {
        sendJson(x, "{\"errors\":[\"estação inexistente\"]}", 400);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// POST /api/gateway/stations/pulse — teste de pulso por saída física
static void hStationsPulse(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[128];
    size_t nb = x.readBody(body, sizeof(body));
    StationPulseReq r;
    ParseResult pr = parseStationPulse(body, nb, r);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->gwStationPulse(r)) {
        sendJson(x,
                 "{\"errors\":[\"pulso recusado: saída inexistente, intertravamento ativo, limite de saídas abertas "
                 "atingido ou rádio indisponível\"]}",
                 400);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

static void hZonesGet(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    sendZones(x);
}

static void hProgramsGet(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    sendPrograms(x);
}

// ---------------------------------------------------------------------------
// POST handlers (parse -> apply -> responder)
// ---------------------------------------------------------------------------

static void hZonesPost(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[512];
    size_t nb = x.readBody(body, sizeof(body));
    Zone z;
    ParseResult pr = parseZoneUpsert(body, nb, z);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    char err[96] = {0};
    if (!irrigationModule->gwApplyZoneUpsert(z, err, sizeof(err))) {
        sendError(x, err);
        return;
    }
    sendZones(x);
}

static void hZonesDelete(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[256];
    size_t nb = x.readBody(body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseZoneDelete(body, nb, id);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    char err[96] = {0};
    if (!irrigationModule->gwApplyZoneDelete(id, err, sizeof(err))) {
        sendError(x, err);
        return;
    }
    sendZones(x);
}

static void hProgramsPost(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[1024];
    size_t nb = x.readBody(body, sizeof(body));
    Program p;
    ParseResult pr = parseProgramUpsert(body, nb, p);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->gwApplyProgramUpsert(p)) {
        sendJson(x, "{\"errors\":[\"tabela cheia\"]}", 400);
        return;
    }
    sendPrograms(x);
}

static void hProgramsToggle(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[256];
    size_t nb = x.readBody(body, sizeof(body));
    uint8_t id = 0;
    bool enabled = false;
    ParseResult pr = parseProgramToggle(body, nb, id, enabled);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->gwApplyProgramToggle(id, enabled)) {
        sendJson(x, "{\"errors\":[\"programa inexistente\"]}", 400);
        return;
    }
    sendPrograms(x);
}

static void hProgramsDelete(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[256];
    size_t nb = x.readBody(body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseProgramDelete(body, nb, id);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->gwApplyProgramDelete(id)) {
        sendJson(x, "{\"errors\":[\"programa inexistente\"]}", 400);
        return;
    }
    sendPrograms(x);
}

static void hCommand(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[512];
    size_t nb = x.readBody(body, sizeof(body));
    WebCommand cmd;
    ParseResult pr = parseCommand(body, nb, cmd);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (cmd.kind == CmdKind::CLOSE_ALL) {
        uint8_t sent = 0;
        if (!irrigationModule->gwCloseAll(sent, true)) {
            sendJson(x, "{\"errors\":[\"rádio desligado: há zonas remotas que não foram fechadas\"]}", 400);
            return;
        }
        char out[40];
        snprintf(out, sizeof(out), "{\"ok\":true,\"sent\":%u}", sent);
        sendJson(x, out);
        return;
    }
    if (!irrigationModule->gwRunCommand(cmd)) {
        char why[128];
        irrigationModule->gwRefusalText(cmd, why, sizeof(why));
        sendError(x, why);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Fase 6b Task 18: intertravamentos, sensores, log de auditoria, manutenção
// NOTA: estes handlers ficam dentro do mesmo guard MESHTASTIC_EXCLUDE_WEBSERVER
// que os demais endpoints — mas o bloco abaixo só compila em ARCH_ESP32 com
// webserver habilitado (condição idêntica a ContentHandler.cpp). As implementações
// são CI-only e não exercitadas pelo native test suite.
// ---------------------------------------------------------------------------

// GET /api/gateway/interlocks — lista regras de intertravamento
static void hInterlocksGet(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    sendInterlocks(x);
}

// POST /api/gateway/interlocks — upsert de uma regra
static void hInterlocksPost(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[512];
    size_t nb = x.readBody(body, sizeof(body));
    InterlockRule rule;
    ParseResult pr = parseInterlockUpsert(body, nb, rule);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->gwApplyInterlockUpsert(rule)) {
        sendJson(x, "{\"errors\":[\"tabela cheia\"]}", 400);
        return;
    }
    sendInterlocks(x);
}

// POST /api/gateway/interlocks/delete — remove uma regra por id
static void hInterlocksDelete(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[256];
    size_t nb = x.readBody(body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseInterlockDelete(body, nb, id);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->gwApplyInterlockDelete(id)) {
        sendJson(x, "{\"errors\":[\"regra inexistente\"]}", 400);
        return;
    }
    sendInterlocks(x);
}

// GET /api/gateway/sensors — leitura de sensores de todas as estações
static void hSensorsGet(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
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
        const StationEntry *st = t && t->node ? g.stations.byNode(t->node) : nullptr;
        if (!st)
            continue; // sem pareamento aprovado (ou já removida), a placa não é da fazenda

        GwStationSensors &v = views[nViews++];
        v.node = t->node;
        v.tamper = t->tamper;

        v.stationName = st->name;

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

    sendBuilt(x, [&](char *b, size_t cap) { return buildSensorsGateway(views, nViews, b, cap); });
}

// POST /api/gateway/sensors/name — define nome de um sensor de uma estação
static void hSensorsName(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[256];
    size_t nb = x.readBody(body, sizeof(body));
    uint32_t node = 0;
    uint8_t idx = 0;
    char name[sizeof(SensorName::name)];
    ParseResult pr = parseSensorName(body, nb, node, idx, name, sizeof(name));
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->gwApplySensorName(node, idx, name)) {
        sendJson(x, "{\"errors\":[\"tabela de nomes cheia\"]}", 400);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// POST /api/gateway/farm-name — nome da fazenda
static void hFarmName(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[128], name[24];
    size_t nb = x.readBody(body, sizeof(body));
    ParseResult pr = parseOwnName(body, nb, name, sizeof(name));
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->setOwnName(name)) {
        sendError(x, "o nome não foi gravado");
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

static constexpr uint32_t AUDIT_SEND_MS = 8000;
static constexpr size_t AUDIT_LINE_MAX = 128; // o maior registro JSON tem ~105 bytes

// GET /api/gateway/audit — log de auditoria flash do gateway (JSON ou CSV)
// Parâmetros de query: fmt=json|csv  n=<maxRecords> (padrão 500)
static void hAudit(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    // Lê parâmetros de query: fmt e n
    char val[12];
    const bool wantCsv = x.query("fmt", val, sizeof(val)) && strcmp(val, "csv") == 0;
    size_t maxRecords = 500;
    if (x.query("n", val, sizeof(val)) && atoi(val) > 0)
        maxRecords = (size_t)atoi(val);

    x.status(200);
    x.header("Content-Type", wantCsv ? "text/csv" : "application/json");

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
            if (!x.write(chunk, o))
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
    x.write(chunk, o);
}

// POST /api/gateway/system/ble-window — janela BLE sob demanda (5/10/15 min): WiFi off,
// BLE on por N min; device reboota e volta sozinho ao normal. Ver spec 2026-09-27.
static void hBleWindow(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[128];
    size_t nb = x.readBody(body, sizeof(body));
    JsonReader rd(body, nb);
    int64_t minutes = 0;
    if (!rd.getInt("minutes", minutes) || (minutes != 5 && minutes != 10 && minutes != 15)) {
        sendJson(x, "{\"ok\":false,\"errors\":[\"minutes deve ser 5, 10 ou 15\"]}", 400);
        return;
    }
    char out[64];
    snprintf(out, sizeof(out), "{\"ok\":true,\"minutes\":%d}", (int)minutes);
    sendJson(x, out); // responde antes do reboot
    irrigationModule->startBleWindow((uint8_t)minutes);
}

// POST /api/gateway/maint — abre/fecha janela de manutenção de tamper numa estação
static void hMaint(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[256];
    size_t nb = x.readBody(body, sizeof(body));
    uint32_t node = 0;
    uint16_t minutes = 0;
    ParseResult pr = parseMaintWindow(body, nb, node, minutes);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    irrigationModule->gwOpenMaintWindow(node, minutes);
    sendJson(x, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Fase 7b: grupos hidráulicos
// ---------------------------------------------------------------------------

// GET /api/gateway/groups — lista de config dos grupos
static void hGroupsGet(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    sendGroups(x);
}

// GET /api/gateway/groups/status — status ao vivo por grupo
static void hGroupsStatus(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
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
    sendBuilt(x, [&](char *b, size_t cap) { return buildGroupsStatus(views, nv, b, cap); });
}

// POST /api/gateway/groups — upsert (id=0 => servidor aloca)
static void hGroupsPost(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[768];
    size_t nb = x.readBody(body, sizeof(body));
    HydraulicGroup grp;
    ParseResult pr = parseGroupUpsert(body, nb, grp);
    if (!pr.ok) { sendParseErrors(x, pr); return; }
    char err[96] = {0};
    if (!irrigationModule->gwApplyGroupUpsert(grp, err, sizeof(err))) {
        sendError(x, err);
        return;
    }
    sendGroups(x);
}

// POST /api/gateway/groups/delete — remove por id
static void hGroupsDelete(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[128];
    size_t nb = x.readBody(body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseGroupDelete(body, nb, id);
    if (!pr.ok) { sendParseErrors(x, pr); return; }
    char err[96] = {0};
    if (!irrigationModule->gwApplyGroupDelete(id, err, sizeof(err))) {
        sendError(x, err);
        return;
    }
    sendGroups(x);
}

// POST /api/gateway/groups/command — controle manual do grupo
static void hGroupsCommand(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[256];
    size_t nb = x.readBody(body, sizeof(body));
    uint8_t id = 0; bool open = false; uint16_t dur = 0;
    ParseResult pr = parseGroupCommand(body, nb, id, open, dur);
    if (!pr.ok) { sendParseErrors(x, pr); return; }
    if (!irrigationModule->gwRunGroupCommand(id, open, dur)) {
        sendJson(x, "{\"errors\":[\"comando recusado: grupo inexistente ou bloqueado por intertravamento\"]}", 400);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Fase 8b (Task 7): controle de nível por boia
// ---------------------------------------------------------------------------

// GET /api/gateway/usage — horas e partidas de cada zona
static void hUsage(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    sendBuilt(x, [](char *b, size_t cap) {
        return buildUsage(irrigationModule->gwState().zones, irrigationModule->gwState().usage, b, cap);
    });
}

// POST /api/gateway/usage/reset {id} — zera a parcial; o total fica
static void hUsageReset(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[64];
    size_t nb = x.readBody(body, sizeof(body));
    int64_t id = 0;
    if (!JsonReader(body, nb).getInt("id", id) || id < 1 || id > 255 || !irrigationModule->gwResetUsage((uint8_t)id)) {
        sendJson(x, "{\"errors\":[\"zona sem horas contadas\"]}", 400);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// GET /api/gateway/levels — lista de regras de controle de nível
static void hLevelsGet(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    sendLevels(x);
}

// POST /api/gateway/levels — upsert (id=0 => servidor aloca)
static void hLevelsPost(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[512];
    size_t nb = x.readBody(body, sizeof(body));
    LevelRule r;
    ParseResult pr = parseLevelUpsert(body, nb, r);
    if (!pr.ok) { sendParseErrors(x, pr); return; }
    char err[96] = {0};
    if (!irrigationModule->gwApplyLevelUpsert(r, err, sizeof(err))) {
        sendError(x, err);
        return;
    }
    sendLevels(x);
}

// POST /api/gateway/levels/delete — remove por id
static void hLevelsDelete(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[128];
    size_t nb = x.readBody(body, sizeof(body));
    uint8_t id = 0;
    ParseResult pr = parseLevelDelete(body, nb, id);
    if (!pr.ok) { sendParseErrors(x, pr); return; }
    if (!irrigationModule->gwApplyLevelDelete(id)) {
        sendJson(x, "{\"errors\":[\"regra inexistente\"]}", 400);
        return;
    }
    sendLevels(x);
}

// ---------------------------------------------------------------------------
// Modo Remoto (Task 8): 4 endpoints CI-only.
// Gateados por gwReady() (role==GATEWAY verificado internamente pelo módulo).
// ---------------------------------------------------------------------------

// GET /api/gateway/remote — estado ao vivo das saídas remotas (dedup por targetZoneId)
static void hRemote(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    sendRemote(x);
}

// POST /api/gateway/remote — upsert de associação botoeira→saída  {id?,enabled?,targetZoneId,triggers:[...]}
static void hRemoteUpsert(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[512];
    size_t nb = x.readBody(body, sizeof(body));
    if (!irrigationModule->remoteApplyUpsert(body, nb)) {
        sendJson(x, "{\"errors\":[\"requisição inválida ou zona inexistente\"]}", 400);
        return;
    }
    sendRemote(x);
}

// POST /api/gateway/remote/delete — remove associação por id  {id:1..255}
static void hRemoteDelete(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[128];
    size_t nb = x.readBody(body, sizeof(body));
    if (!irrigationModule->remoteApplyDelete(body, nb)) {
        sendJson(x, "{\"errors\":[\"associação inexistente\"]}", 400);
        return;
    }
    sendRemote(x);
}

// POST /api/gateway/remote/command — toggle manual da saída  {targetZoneId:1..255}
static void hRemoteCommand(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[128];
    size_t nb = x.readBody(body, sizeof(body));
    if (!irrigationModule->remoteRunCommand(body, nb)) {
        sendJson(x, "{\"errors\":[\"comando inválido, zona inexistente ou recusada (intertravamento ou limite)\"]}", 400);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// POST /api/gateway/import — substitui as tabelas de config pelas de um envelope de backup (§5.5).
// NÃO toca PSK/canal; NÃO reinicializa; NÃO bumpa epoch das estações. CI-only.
static void hImport(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    ScratchBuffer sb; // mesma capacidade que hExport/gwBuildBackup
    if (!scratchOk(sb, x))
        return;
    size_t nb = x.readBody(sb.data(), sb.size());
    if (!bodyOk(x, sb.size()))
        return;
    char resp[384]; // pior caso de buildImportResult: ~300 bytes
    bool ok = irrigationModule->gwImportTables(sb.data(), nb, resp, sizeof(resp));
    sendJson(x, resp, ok ? 200 : 400);
}

// GET /api/gateway/export — backup §5.5 completo (PSK + tabelas) num envelope
// multi-cliente, para o cofre do device SERVICO (Fase 8b §11.7).
static void hExport(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    ScratchBuffer sb;
    if (!scratchOk(sb, x))
        return;
    size_t n = irrigationModule->gwBuildBackup(sb.data(), sb.size()); // CI-only
    if (!n || n >= sb.size()) {
        x.status(500);
        return;
    }
    x.status(200);
    x.header("Content-Type", "application/json");
    x.header("Content-Disposition", "attachment; filename=\"irrigacao-backup.json\"");
    x.write(sb.data(), n);
}

// GET /api/gateway/survey — pontos de cobertura registrados (§8.5). GATEWAY-only.
static void hSurvey(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    sendBuilt(x, [](char *b, size_t cap) { return irrigationModule->buildSurveyLog(b, cap); }); // CI-only
}

// POST /api/gateway/survey/clear — zera o log de cobertura.
static void hSurveyClear(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    irrigationModule->clearSurveyLog();
    sendJson(x, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Fase 8b: Horário (relógio do gateway)
// ---------------------------------------------------------------------------

// GET /api/gateway/time — estado do relógio do gateway
static void hTime(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char buf[512];
    if (!irrigationModule->gwBuildTimeStatus(buf, sizeof(buf))) {
        x.status(500);
        return;
    }
    sendJson(x, buf);
}

// POST /api/gateway/time — set manual { epoch }
static void hTimeSet(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[128];
    size_t nb = x.readBody(body, sizeof(body));
    uint32_t epoch = 0;
    ParseResult pr = parseTimeSet(body, nb, epoch);
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->gwSetManualTime(epoch)) {
        sendJson(x, "{\"ok\":false,\"reason\":\"epoch inválido\"}", 400);
        return;
    }
    char buf[512];
    irrigationModule->gwBuildTimeStatus(buf, sizeof(buf));
    sendJson(x, buf);
}

// POST /api/gateway/timezone — { tz } (preset POSIX)
static void hTimezone(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    char body[128];
    size_t nb = x.readBody(body, sizeof(body));
    char tz[40] = {0};
    ParseResult pr = parseTimezone(body, nb, tz, sizeof(tz));
    if (!pr.ok) {
        sendParseErrors(x, pr);
        return;
    }
    if (!irrigationModule->gwSetTimezone(tz)) {
        sendJson(x, "{\"ok\":false,\"reason\":\"fuso desconhecido\"}", 400);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// POST /api/gateway/time/sync — dispara NTP agora (só com WiFi STA)
static void hTimeSync(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    if (!irrigationModule->gwSyncNtpNow()) {
        sendJson(x, "{\"ok\":false,\"reason\":\"sem WiFi\"}", 409);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Supressão meteorológica (Task 12)
// ---------------------------------------------------------------------------

// GET /api/gateway/weather — status completo (config + cache + regras)
static void hWeatherGet(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    WeatherStatusCtx c = {};
    c.cfg      = &irrigationModule->gwWeatherConfig();
    c.rules    = &irrigationModule->gwWeatherRules();
    c.cache    = &irrigationModule->gwWeatherCache();
    c.nowEpoch = irrigationModule->gwLocalSecs();
    c.staUp    = irrigationModule->gwStaConnected();
    c.location = irrigationModule->gwFarmName();
    sendBuilt(x, [&](char *b, size_t cap) { return buildWeatherStatus(c, b, cap); });
}

// POST /api/gateway/weather/config — habilita/desabilita + coordenadas
static void hWeatherConfigPost(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[256];
    size_t nb = x.readBody(body, sizeof(body));
    WeatherConfigParse p = parseWeatherConfig(body, nb);
    if (!p.ok) {
        sendError(x, p.err);
        return;
    }
    if (!irrigationModule->gwWeatherSetConfig(p.enabled, p.latE7, p.lonE7)) {
        sendError(x, "não foi possível salvar a configuração", 500);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// POST /api/gateway/weather/rule — upsert de regra de supressão
static void hWeatherRulePost(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[1024];
    size_t nb = x.readBody(body, sizeof(body));
    WeatherRuleParse p = parseWeatherRule(body, nb);
    if (!p.ok) {
        char e[128];
        snprintf(e, sizeof(e), "{\"ok\":false,\"errors\":[\"%s\"]}", p.err);
        sendJson(x, e, 400);
        return;
    }
    uint8_t id = irrigationModule->gwWeatherUpsertRule(p.rule);
    if (!id) { sendJson(x, "{\"ok\":false,\"errors\":[\"tabela cheia\"]}", 400); return; }
    char out[64];
    snprintf(out, sizeof(out), "{\"ok\":true,\"id\":%u}", id);
    sendJson(x, out);
}

// POST /api/gateway/weather/rule/delete — remove regra por id
static void hWeatherRuleDelete(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[64];
    size_t nb = x.readBody(body, sizeof(body));
    (void)nb;
    int id = 0;
    const char *p = strstr(body, "\"id\"");
    if (p) id = atoi(p + 4 + strspn(p + 4, "\": "));
    if (id < 1 || id > 255 || !irrigationModule->gwWeatherDeleteRule((uint8_t)id)) {
        sendError(x, "regra inexistente");
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// POST /api/gateway/weather/refresh — dispara poll imediato Open-Meteo
static void hWeatherRefresh(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    if (const char *err = irrigationModule->gwWeatherRefresh()) {
        sendError(x, err);
        return;
    }
    sendJson(x, "{\"ok\":true,\"staUp\":true}");
}

// GET /api/gateway/acionamento — grid agregado por nó (UI-Task 1)
static void hAcionamento(ApiExchange &x)
{
    if (!gwReady()) {
        x.status(404);
        return;
    }
    const IrrigationGateway &g = irrigationModule->gwState();
    bool liveActive[IrrigationSettings::MAX_DIGITAL_IN];
    for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
        liveActive[i] = irrigationModule->gwInputActive(i);

    sendStreamed(x, [&](JsonWriter &w) { // 16 estações com 4 entradas cada passam de 8 KB
        writeAcionamento(w, irrigationModule->gwSelfNode(), "Gateway", g.zones, g.remoteButtons,
                         irrigationModule->getSettings(), g.stations, g.telemetry, liveActive);
    });
}

// POST /api/gateway/acionamento/entrada — upsert de entrada de acionamento
// Body: {node, i, mode, invertido, targetZoneId}
static void hAcionamentoEntradaPost(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[256];
    size_t nb = x.readBody(body, sizeof(body));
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
        sendJson(x, e, 400);
        return;
    }
    // Valida targetZoneId != 0 deve existir; 0 e aceito (limpar).
    if (r.targetZoneId != 0 && !irrigationModule->gwState().zones.byId(r.targetZoneId)) {
        sendJson(x, "{\"ok\":false,\"errors\":[\"zona inexistente\"]}", 400);
        return;
    }
    if (!irrigationModule->gwApplyAcionamentoEntrada(r.node, r.i, r.mode, r.invertido, r.targetZoneId)) {
        sendJson(x,
                 "{\"ok\":false,\"errors\":[\"não salvo: tabela de botões cheia (8), entrada usada por uma regra de nível, estação desconhecida ou que ainda "
                 "não enviou a configuração dela\"]}",
                 400);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// POST /api/gateway/acionamento/entrada/delete — remove entrada de acionamento
// Body: {node, i}
static void hAcionamentoEntradaDelete(ApiExchange &x)
{
    if (!gwReady()) { x.status(404); return; }
    char body[64];
    size_t nb = x.readBody(body, sizeof(body));
    uint32_t node = 0;
    uint8_t idx = 0;
    ParseResult pr = parseAcionamentoEntradaDelete(body, nb, node, idx);
    if (!pr.ok) {
        sendJson(x, "{\"ok\":false,\"errors\":[\"body invalido\"]}", 400);
        return;
    }
    if (!irrigationModule->gwApplyAcionamentoEntradaDelete(node, idx)) {
        sendJson(x, "{\"ok\":false,\"errors\":[\"estacao nao configurada ou node desconhecido\"]}", 400);
        return;
    }
    sendJson(x, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// Acesso remoto: configuração (só no painel local, nunca pelo próprio MQTT)
// ---------------------------------------------------------------------------

static void hMqttGet(ApiExchange &x)
{
    if (!IRRIGATION_REMOTE || !gwReady()) {
        x.status(404);
        return;
    }
    char buf[384];
    if (!irrigationModule->gwBuildMqttStatus(buf, sizeof(buf))) {
        x.status(500);
        return;
    }
    sendJson(x, buf);
}

static void hMqttPost(ApiExchange &x)
{
    if (!IRRIGATION_REMOTE || !gwReady()) {
        x.status(404);
        return;
    }
    char body[384];
    const size_t nb = x.readBody(body, sizeof(body));
    const char *err = irrigationModule->gwApplyMqtt(body, nb);
    memset(body, 0, sizeof(body)); // tinha a senha
    if (err) {
        sendError(x, err);
        return;
    }
    hMqttGet(x);
}

// ---------------------------------------------------------------------------
// Rotas: a mesma tabela serve o servidor web e o MQTT
// ---------------------------------------------------------------------------

namespace
{
// Pedido do servidor web visto como ApiExchange.
class HttpExchange : public ApiExchange
{
  public:
    HttpExchange(HTTPRequest *req, HTTPResponse *res) : req(req), res(res) {}
    size_t readBody(char *buf, size_t cap) override { return IrrigationWeb::readBody(req, buf, cap); }
    size_t bodyLeft() const override { return req->getContentLength(); }
    bool query(const char *name, char *out, size_t cap) override
    {
        std::string v;
        if (!req->getParams()->getQueryParameter(name, v) || v.size() >= cap)
            return false;
        memcpy(out, v.c_str(), v.size() + 1);
        return true;
    }
    void status(int code) override { res->setStatusCode(code); }
    void header(const char *name, const char *value) override { res->setHeader(name, value); }
    bool write(const char *data, size_t n) override { return writeAll(res, data, n); }

  private:
    HTTPRequest *req;
    HTTPResponse *res;
};

using Handler = void (*)(ApiExchange &);

template <Handler H> void overHttp(HTTPRequest *req, HTTPResponse *res)
{
    HttpExchange x(req, res);
    H(x);
}

struct Route {
    const char *path;
    const char *method;
    Handler handler;
    void (*http)(HTTPRequest *, HTTPResponse *);
};

constexpr char PREFIX[] = "/api/gateway/";
#define ROUTE(path, method, handler) {"/api/gateway/" path, #method, &handler, &overHttp<&handler>}
const Route ROUTES[] = {
    ROUTE("overview", GET, hOverview),
    ROUTE("alerts", GET, hAlerts),
    ROUTE("stations", GET, hStations),
    ROUTE("stations/config", POST, hStationsConfig),
    ROUTE("stations/delete", POST, hStationsDelete),
    ROUTE("stations/pulse", POST, hStationsPulse),
    ROUTE("zones", GET, hZonesGet),
    ROUTE("zones", POST, hZonesPost),
    ROUTE("zones/delete", POST, hZonesDelete),
    ROUTE("programs", GET, hProgramsGet),
    ROUTE("programs", POST, hProgramsPost),
    ROUTE("programs/toggle", POST, hProgramsToggle),
    ROUTE("programs/delete", POST, hProgramsDelete),
    ROUTE("command", POST, hCommand),
    ROUTE("interlocks", GET, hInterlocksGet),
    ROUTE("interlocks", POST, hInterlocksPost),
    ROUTE("interlocks/delete", POST, hInterlocksDelete),
    ROUTE("sensors", GET, hSensorsGet),
    ROUTE("sensors/name", POST, hSensorsName),
    ROUTE("farm-name", POST, hFarmName),
    ROUTE("audit", GET, hAudit),
    ROUTE("maint", POST, hMaint),
    ROUTE("system/ble-window", POST, hBleWindow),
    ROUTE("groups", GET, hGroupsGet),
    ROUTE("groups/status", GET, hGroupsStatus),
    ROUTE("groups", POST, hGroupsPost),
    ROUTE("groups/delete", POST, hGroupsDelete),
    ROUTE("groups/command", POST, hGroupsCommand),
    ROUTE("levels", GET, hLevelsGet),
    ROUTE("usage", GET, hUsage),
    ROUTE("usage/reset", POST, hUsageReset),
    ROUTE("levels", POST, hLevelsPost),
    ROUTE("levels/delete", POST, hLevelsDelete),
    ROUTE("remote", GET, hRemote),
    ROUTE("remote", POST, hRemoteUpsert),
    ROUTE("remote/delete", POST, hRemoteDelete),
    ROUTE("remote/command", POST, hRemoteCommand),
    ROUTE("import", POST, hImport),
    ROUTE("export", GET, hExport),
    ROUTE("survey", GET, hSurvey),
    ROUTE("survey/clear", POST, hSurveyClear),
    ROUTE("time", GET, hTime),
    ROUTE("time", POST, hTimeSet),
    ROUTE("timezone", POST, hTimezone),
    ROUTE("time/sync", POST, hTimeSync),
    ROUTE("weather", GET, hWeatherGet),
    ROUTE("weather/config", POST, hWeatherConfigPost),
    ROUTE("weather/rule", POST, hWeatherRulePost),
    ROUTE("weather/rule/delete", POST, hWeatherRuleDelete),
    ROUTE("weather/refresh", POST, hWeatherRefresh),
    ROUTE("acionamento", GET, hAcionamento),
    ROUTE("acionamento/entrada", POST, hAcionamentoEntradaPost),
    ROUTE("acionamento/entrada/delete", POST, hAcionamentoEntradaDelete),
    ROUTE("mqtt", GET, hMqttGet),
    ROUTE("mqtt", POST, hMqttPost),
};
#undef ROUTE
} // namespace

bool irrigationApiCall(const char *route, bool post, ApiExchange &x)
{
    for (const Route &r : ROUTES)
        if (strcmp(r.path + sizeof(PREFIX) - 1, route) == 0 && (r.method[0] == 'P') == post) {
            r.handler(x);
            return true;
        }
    return false;
}

void registerIrrigationHandlers(HTTPServer *server)
{
    for (const Route &r : ROUTES)
        server->registerNode(new ResourceNode(r.path, r.method, r.http));
}

#endif // !MESHTASTIC_EXCLUDE_WEBSERVER
