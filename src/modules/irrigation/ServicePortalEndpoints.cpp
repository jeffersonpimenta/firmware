#include "modules/irrigation/ServicePortalEndpoints.h"
#if !MESHTASTIC_EXCLUDE_WEBSERVER

#include "FSCommon.h"
#include "SPILock.h"
#include "concurrency/LockGuard.h"
#include "modules/irrigation/IrrigationEndpointHelpers.h" // sendJson/sendParseErrors/readBody
#include "modules/irrigation/IrrigationModule.h"
#include "modules/irrigation/ServicePortalApi.h"

#include <Arduino.h>
#include <cstdio>  // snprintf (mensagem de erro do import)
#include <cstdlib> // malloc/free (buffers grandes vão no heap, não na pilha da task HTTP)
#include <cstring>

#undef str
#include <HTTPServer.hpp> // tipo completo p/ server->registerNode() (ResourceNode.hpp só faz fwd-decl)
#include <ResourceNode.hpp>

using namespace httpsserver;
using namespace IrrigationWeb;

// Todo handler responde 404 fora do role SERVICO (§11.8).
static bool svcGuard(HTTPResponse *res)
{
    if (!irrigationModule || !irrigationModule->svcIsService()) {
        res->setStatusCode(404);
        return false;
    }
    return true;
}

// ── Aba Clientes ─────────────────────────────────────────────────────────────

static void hSvcClients(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!svcGuard(res))
        return;
    char *buf = (char *)malloc(2560);
    if (!buf) {
        res->setStatusCode(500);
        return;
    }
    size_t n = irrigationModule->svcPortalListClients(buf, 2560);
    if (!n) {
        free(buf);
        res->setStatusCode(500);
        return;
    }
    sendJson(res, buf);
    free(buf);
}

static void hSvcSelect(HTTPRequest *req, HTTPResponse *res)
{
    if (!svcGuard(res))
        return;
    char body[64];
    size_t nb = readBody(req, body, sizeof body);
    char id[32] = {0};
    ParseResult pr = parseSelect(body, nb, id, sizeof id);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    if (!irrigationModule->svcPortalSelect(id)) {
        sendJson(res, "{\"errors\":[\"cliente inexistente ou PSK invalida\"]}", 400);
        return;
    }
    sendJson(res, "{\"ok\":true,\"rebooting\":true}", 202); // re-tune + reboot em 3 s
}

// ── Aba Rede — varredura ─────────────────────────────────────────────────────

static void hSvcScanStart(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!svcGuard(res))
        return;
    irrigationModule->svcPortalStartScan();
    sendJson(res, "{\"ok\":true}");
}

static void hSvcScanGet(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!svcGuard(res))
        return;
    ScratchBuffer sb;
    if (!scratchOk(sb, res))
        return;
    if (!irrigationModule->svcPortalScanResults(sb.data(), sb.size())) {
        res->setStatusCode(500);
        return;
    }
    sendJson(res, sb.data());
}

// ── Aba Rede — leitura/escrita de config ─────────────────────────────────────

static void hSvcConfigRead(HTTPRequest *req, HTTPResponse *res) // POST {node}
{
    if (!svcGuard(res))
        return;
    char body[64];
    size_t nb = readBody(req, body, sizeof body);
    char nodeStr[16] = {0};
    JsonReader rd(body, nb);
    if (!rd.getStr("node", nodeStr, sizeof nodeStr)) {
        sendJson(res, "{\"errors\":[\"node ausente\"]}", 400);
        return;
    }
    uint32_t node = IrrigationService::parseNodeHex(nodeStr);
    if (!node) {
        sendJson(res, "{\"errors\":[\"node invalido\"]}", 400);
        return;
    }
    // 1ª chamada dispara GET_CONFIG; o cliente faz poll até o reply chegar (§11.6).
    if (!irrigationModule->svcPortalConfigReady(node)) {
        irrigationModule->svcPortalReadConfig(node);
        sendJson(res, "{\"pending\":true}", 202);
        return;
    }
    ScratchBuffer sb;
    if (!scratchOk(sb, res))
        return;
    if (!irrigationModule->svcPortalGetReadConfig(sb.data(), sb.size())) {
        res->setStatusCode(500);
        return;
    }
    sendJson(res, sb.data());
}

static void hSvcConfigWrite(HTTPRequest *req, HTTPResponse *res) // POST {node,route,config}
{
    if (!svcGuard(res))
        return;
    NodeConfigReq cr;
    {
        ScratchBuffer sb; // liberado antes de svcPortalWriteConfig, que grava no log de serviço
        if (!scratchOk(sb, res))
            return;
        size_t nb = readBody(req, sb.data(), sb.size());
        if (!bodyOk(req, res, sb.size()))
            return;
        // node p/ semear os campos geridos do último blob lido (magic/role/boundGateway/epoch),
        // que o editor NÃO edita - sem semente, a escrita zeraria boundGateway/epoch.
        char nodeStr[16] = {0};
        JsonReader(sb.data(), nb).getStr("node", nodeStr, sizeof nodeStr);
        uint32_t node = IrrigationService::parseNodeHex(nodeStr);
        if (!irrigationModule->svcPortalSeedConfig(node, cr.config)) {
            sendJson(res, "{\"errors\":[\"leia a config do no primeiro\"]}", 409);
            return;
        }
        ParseResult pr = parseNodeConfigReq(sb.data(), nb, cr);
        if (!pr.ok) {
            sendParseErrors(res, pr);
            return;
        }
    }
    bool ok = irrigationModule->svcPortalWriteConfig(cr);
    sendJson(res,
             ok ? "{\"ok\":true}" : "{\"errors\":[\"escrita rejeitada (rota via-gateway nao suportada; use direta)\"]}",
             ok ? 200 : 400);
}

static void hSvcAction(HTTPRequest *req, HTTPResponse *res)
{
    if (!svcGuard(res))
        return;
    char body[192];
    size_t nb = readBody(req, body, sizeof body);
    NodeAction a;
    ParseResult pr = parseNodeAction(body, nb, a);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    bool ok = irrigationModule->svcPortalNodeAction(a);
    sendJson(res, ok ? "{\"ok\":true}" : "{\"errors\":[\"acao rejeitada\"]}", ok ? 200 : 400);
}

// ── Aba Log ──────────────────────────────────────────────────────────────────

static void hSvcLog(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!svcGuard(res))
        return;
    const size_t cap = 10240;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        res->setStatusCode(500);
        return;
    }
    size_t n = irrigationModule->svcPortalBuildLog(buf, cap);
    if (!n) {
        free(buf);
        res->setStatusCode(500);
        return;
    }
    sendJson(res, buf);
    free(buf);
}

// ── Import / export (§11.7) ──────────────────────────────────────────────────

static void hSvcExport(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!svcGuard(res))
        return;
    // Cabeçalhos antes do 1º pedaço: depois dele já podem ter seguido.
    res->setStatusCode(200);
    res->setHeader("Content-Type", "application/json");
    res->setHeader("Content-Disposition", "attachment; filename=\"irrig-vault.json\"");
    res->setHeader("Access-Control-Allow-Origin", "*");
    bool ok = irrigationModule->svcPortalExport(
        res, [](void *ctx, const char *data, size_t n) { return writeAll(static_cast<HTTPResponse *>(ctx), data, n); });
    if (ok)
        return;
    LOG_WARN("Irrigation SERVICO: vault export failed");
    // Nunca terminar como download válido: a conexão fecha e, se nada seguiu ainda, o cliente recebe erro.
    res->setHeader("Connection", "close");
    if (!res->isHeaderWritten())
        res->error();
}

static void doImport(HTTPRequest *req, HTTPResponse *res, bool replace)
{
    if (!svcGuard(res))
        return;
#ifdef FSCom
    // Stream do corpo POST → arquivo de staging (não segura o envelope inteiro na pilha); valida antes de aplicar.
    const char *staging = "/clientes/import.tmp";
    const size_t total = req->getContentLength();
    if (total == 0) {
        sendJson(res, "{\"errors\":[\"corpo vazio\"]}", 400);
        return;
    }
    if (total > 65536) {
        sendJson(res, "{\"errors\":[\"import >64KB\"]}", 413);
        return;
    }
    spiLock->lock();
    auto f = FSCom.open(staging, FILE_O_WRITE);
    spiLock->unlock();
    if (!f) {
        res->setStatusCode(500);
        return;
    }
    uint8_t chunk[512];
    const uint32_t startMs = Time::getMillis();
    size_t received = 0;
    bool written = true;
    while (written && received < total) {
        size_t r = readSome(req, chunk, sizeof chunk, startMs, 10000); // 64 KB com gravação em flash
        if (r == 0)
            break;
        spiLock->lock();
        written = f.write(chunk, r) == r;
        spiLock->unlock();
        received += r;
    }
    spiLock->lock();
    f.close();
    if (!written || received < total)
        FSCom.remove(staging);
    spiLock->unlock();
    if (!written) {
        sendJson(res, "{\"errors\":[\"falha ao gravar em flash\"]}", 500);
        return;
    }
    if (received < total) {
        sendJson(res, "{\"errors\":[\"envio incompleto\"]}", 400);
        return;
    }
    char *buf = (char *)malloc(total + 1);
    if (!buf) {
        concurrency::LockGuard g(spiLock);
        FSCom.remove(staging);
        res->setStatusCode(500);
        return;
    }
    spiLock->lock();
    auto rf = FSCom.open(staging, FILE_O_READ);
    size_t got = rf ? rf.read((uint8_t *)buf, total) : 0;
    if (rf)
        rf.close();
    buf[got] = 0;
    FSCom.remove(staging);
    spiLock->unlock();
    if (got != total) {
        free(buf);
        res->setStatusCode(500);
        return;
    }
    char err[64] = {0};
    bool ok = irrigationModule->svcPortalImport(buf, got, replace, err, sizeof err);
    free(buf);
    if (!ok) {
        char m[128];
        snprintf(m, sizeof m, "{\"errors\":[\"%s\"]}", err[0] ? err : "import invalido");
        sendJson(res, m, 400);
        return;
    }
    sendJson(res, "{\"ok\":true}");
#else
    (void)req;
    (void)replace;
    res->setStatusCode(500);
#endif
}

static void hSvcImport(HTTPRequest *req, HTTPResponse *res) { doImport(req, res, false); }
static void hSvcImportReplace(HTTPRequest *req, HTTPResponse *res) { doImport(req, res, true); }

// ── Site survey (§8.5) — device SERVICO em modo beacon ───────────────────────

static void hSvcSurveyStart(HTTPRequest *req, HTTPResponse *res)
{
    if (!svcGuard(res))
        return;
    char body[192];
    size_t nb = readBody(req, body, sizeof body);
    if (!bodyOk(req, res, sizeof body)) // corpo vazio é válido (defaults); incompleto não
        return;
    SurveyStartReq r;
    ParseResult pr = parseSurveyStart(body, nb, r);
    if (!pr.ok) {
        sendParseErrors(res, pr);
        return;
    }
    irrigationModule->portalStartSurvey(r);
    sendJson(res, "{\"ok\":true}");
}

static void hSvcSurveyStop(HTTPRequest *req, HTTPResponse *res)
{
    (void)req;
    if (!svcGuard(res))
        return;
    irrigationModule->portalStopSurvey();
    sendJson(res, "{\"ok\":true}");
}

void registerIrrigationServicePortalHandlers(HTTPServer *server)
{
    server->registerNode(new ResourceNode("/api/node/service/clients", "GET", &hSvcClients));
    server->registerNode(new ResourceNode("/api/node/service/select", "POST", &hSvcSelect));
    server->registerNode(new ResourceNode("/api/node/service/scan", "POST", &hSvcScanStart));
    server->registerNode(new ResourceNode("/api/node/service/scan", "GET", &hSvcScanGet));
    server->registerNode(new ResourceNode("/api/node/service/node/config/read", "POST", &hSvcConfigRead));
    server->registerNode(new ResourceNode("/api/node/service/node/config/write", "POST", &hSvcConfigWrite));
    server->registerNode(new ResourceNode("/api/node/service/node/action", "POST", &hSvcAction));
    server->registerNode(new ResourceNode("/api/node/service/log", "GET", &hSvcLog));
    server->registerNode(new ResourceNode("/api/node/service/export", "GET", &hSvcExport));
    server->registerNode(new ResourceNode("/api/node/service/import", "POST", &hSvcImport));
    server->registerNode(new ResourceNode("/api/node/service/import/replace", "POST", &hSvcImportReplace));
    server->registerNode(new ResourceNode("/api/node/service/survey/start", "POST", &hSvcSurveyStart));
    server->registerNode(new ResourceNode("/api/node/service/survey/stop", "POST", &hSvcSurveyStop));
}

#endif
