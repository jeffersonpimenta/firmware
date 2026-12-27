#pragma once
#if !MESHTASTIC_EXCLUDE_WEBSERVER

// Helpers HTTP compartilhados pelos TUs de endpoint (IrrigationWebEndpoints,
// IrrigationPortalEndpoints, ServicePortalEndpoints). Antes duplicados idênticos
// nos três .cpp — uma correção de escaping/erro precisava ser aplicada 3×.

#include "UptimeClock.h"
#include "mesh/Throttle.h"
#include "modules/irrigation/IrrigationWebApi.h" // JsonWriter, ParseResult
#include "modules/irrigation/ScratchBuffer.h"

#include <Arduino.h> // byte, size_t
#include <IPAddress.h>

// Mesma sequência de include do esp32_https_server usada por ContentHandler.cpp:
// "#undef str" antes dos headers do servidor (workaround gcc bug 57824).
#undef str
#include <HTTPRequest.hpp>
#include <HTTPResponse.hpp>

namespace IrrigationWeb
{

inline void sendJson(httpsserver::HTTPResponse *res, const char *body, int status = 200)
{
    res->setStatusCode(status);
    res->setHeader("Content-Type", "application/json");
    res->setHeader("Access-Control-Allow-Origin", "*");
    res->setHeader("Cache-Control", "no-store"); // estado dinamico: nunca cachear
    res->print(body);
}

// Responde 400 com {"errors":[...]} a partir de um ParseResult que falhou.
inline void sendParseErrors(httpsserver::HTTPResponse *res, const ParseResult &pr)
{
    char err[256];
    JsonWriter w(err, sizeof(err));
    w.beginObject();
    w.key("errors");
    w.beginArray();
    for (uint8_t i = 0; i < pr.errorCount; i++)
        w.str(pr.errors[i].msg);
    w.endArray();
    w.endObject();
    if (w.done() == 0) {
        // fallback caso o buffer estoure
        sendJson(res, "{\"errors\":[\"erro\"]}", 400);
        return;
    }
    sendJson(res, err, 400);
}

// Os handlers correm no loopTask (rádio, fail-safe das válvulas, watchdog): toda espera por corpo tem teto.
static constexpr uint32_t BODY_IDLE_MS = 2000; // sem chegar nada
static constexpr uint32_t BODY_TOTAL_MS = 5000;

// Lê o que houver do corpo (a lib entrega até 512 B e devolve 0 se o próximo segmento ainda não chegou).
// 0 = fim do corpo, cliente caiu ou prazo esgotado; getContentLength() (bytes que FALTAM) distingue.
inline size_t readSome(httpsserver::HTTPRequest *req, void *buf, size_t cap, uint32_t startMs, uint32_t totalMs = BODY_TOTAL_MS,
                       uint32_t idleMs = BODY_IDLE_MS)
{
    const uint32_t idleStart = Time::getMillis();
    while (req->getContentLength() > 0 && !Throttle::hasElapsed(startMs, totalMs)) {
        size_t n = req->readBytes(reinterpret_cast<byte *>(buf), cap);
        if (n)
            return n;
        // A lib zera o IP quando fecha a conexão por erro.
        if (req->getClientIP() == IPAddress(0, 0, 0, 0) || Throttle::hasElapsed(idleStart, idleMs))
            break;
        delay(2);
    }
    return 0;
}

// Lê o corpo inteiro e termina em NUL. 0 = vazio, sem Content-Length, maior que cap-1 ou incompleto:
// nunca entrega JSON parcial. Quem aceita corpo vazio deve chamar bodyOk() a seguir.
inline size_t readBody(httpsserver::HTTPRequest *req, char *buf, size_t cap)
{
    if (cap == 0)
        return 0;
    buf[0] = '\0';
    const size_t total = req->getContentLength();
    if (total == 0 || total >= cap)
        return 0;
    const uint32_t startMs = Time::getMillis();
    size_t got = 0;
    while (got < total) {
        size_t n = readSome(req, buf + got, total - got, startMs);
        if (!n) {
            buf[0] = '\0';
            return 0;
        }
        got += n;
    }
    buf[got] = '\0';
    return got;
}

// Depois de readBody(): se sobrou corpo por ler, responde 413 (não cabia em cap) ou 400 (incompleto).
inline bool bodyOk(httpsserver::HTTPRequest *req, httpsserver::HTTPResponse *res, size_t cap)
{
    const size_t left = req->getContentLength();
    if (left == 0)
        return true;
    if (left >= cap)
        sendJson(res, "{\"ok\":false,\"errors\":[\"corpo grande demais\"]}", 413);
    else
        sendJson(res, "{\"ok\":false,\"errors\":[\"corpo incompleto\"]}", 400);
    return false;
}

// Buffer partilhado ocupado: responde 503.
inline bool scratchOk(const ScratchBuffer &sb, httpsserver::HTTPResponse *res)
{
    if (sb.data())
        return true;
    res->setStatusCode(503);
    return false;
}

inline bool writeAll(httpsserver::HTTPResponse *res, const char *data, size_t n)
{
    return res->write(reinterpret_cast<const uint8_t *>(data), n) == n;
}

} // namespace IrrigationWeb

#endif
