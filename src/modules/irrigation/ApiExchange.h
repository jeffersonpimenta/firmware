#pragma once
#include "modules/irrigation/IrrigationWebApi.h" // JsonWriter, ParseResult
#include "modules/irrigation/ScratchBuffer.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Um pedido à API do gateway e a sua resposta, venham do servidor web ou do MQTT. Os handlers só conhecem isto.
class ApiExchange
{
  public:
    virtual ~ApiExchange() = default;
    // Corpo inteiro, terminado em NUL. 0 = vazio, maior que cap-1 ou incompleto; bodyLeft() distingue.
    virtual size_t readBody(char *buf, size_t cap) = 0;
    virtual size_t bodyLeft() const = 0;
    virtual bool query(const char *name, char *out, size_t cap) = 0; // false = ausente ou não coube

    virtual void status(int code) = 0;
    virtual void header(const char *name, const char *value) = 0;
    virtual bool write(const char *data, size_t n) = 0; // false = não há mais a quem ou onde escrever
};

// Pedido do MQTT: corpo já na memória, resposta montada num bloco do chamador.
class BufferExchange : public ApiExchange
{
  public:
    BufferExchange(const char *body, size_t bodyLen, const char *query, char *out, size_t cap)
        : body(body), left(bodyLen), q(query), out(out), cap(cap)
    {
    }
    size_t readBody(char *buf, size_t bufCap) override
    {
        if (!bufCap)
            return 0;
        buf[0] = '\0';
        if (!left || left >= bufCap)
            return 0;
        const size_t n = left;
        memcpy(buf, body, n);
        buf[n] = '\0';
        left = 0;
        return n;
    }
    size_t bodyLeft() const override { return left; }
    bool query(const char *name, char *val, size_t valCap) override
    {
        const size_t nn = strlen(name);
        for (const char *p = q; *p;) {
            const size_t len = strcspn(p, "&");
            if (len > nn && p[nn] == '=' && !memcmp(p, name, nn)) {
                if (len - nn - 1 >= valCap)
                    return false;
                memcpy(val, p + nn + 1, len - nn - 1);
                val[len - nn - 1] = '\0';
                return true;
            }
            p += len + (p[len] == '&');
        }
        return false;
    }
    void status(int c) override { code = c; }
    void header(const char *, const char *) override {}
    bool write(const char *data, size_t n) override
    {
        if (tooBig || n > cap - len) {
            tooBig = true;
            return false;
        }
        memcpy(out + len, data, n);
        len += n;
        return true;
    }

    int code = 200;
    size_t len = 0;
    bool tooBig = false; // a resposta não coube: o que está em `out` não serve

  private:
    const char *body;
    size_t left;
    const char *q;
    char *out;
    size_t cap;
};

namespace IrrigationWeb
{
inline void sendJson(ApiExchange &x, const char *body, int status = 200)
{
    x.status(status);
    x.header("Content-Type", "application/json");
    x.header("Cache-Control", "no-store"); // estado dinâmico: nunca cachear
    x.write(body, strlen(body));
}

inline void sendParseErrors(ApiExchange &x, const ParseResult &pr)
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
    sendJson(x, w.done() ? err : "{\"errors\":[\"erro\"]}", 400);
}

// Depois de readBody(): se sobrou corpo por ler, responde 413 (não cabia em cap) ou 400 (incompleto).
inline bool bodyOk(ApiExchange &x, size_t cap)
{
    const size_t left = x.bodyLeft();
    if (left == 0)
        return true;
    if (left >= cap)
        sendJson(x, "{\"ok\":false,\"errors\":[\"corpo grande demais\"]}", 413);
    else
        sendJson(x, "{\"ok\":false,\"errors\":[\"corpo incompleto\"]}", 400);
    return false;
}

inline bool scratchOk(const ScratchBuffer &sb, ApiExchange &x)
{
    if (sb.data())
        return true;
    x.status(503);
    return false;
}
} // namespace IrrigationWeb
