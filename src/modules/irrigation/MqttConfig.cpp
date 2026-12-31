#include "modules/irrigation/MqttConfig.h"
#include "modules/irrigation/IrrigationProtocol.h" // crc32
#include "modules/irrigation/IrrigationWebApi.h"   // JsonReader
#include <SHA256.h>
#include <stdio.h>
#include <string.h>

static const char BAD_HOST[] = "servidor inválido: nome ou IP (ex.: 192.168.0.10), sem https://, porta nem barras";

size_t MqttConfig::serialize(uint8_t *buf, size_t cap) const
{
    if (cap < SERIALIZED)
        return 0;
    memset(buf, 0, SERIALIZED);
    size_t o = 0;
    const uint32_t magic = MAGIC;
    memcpy(buf + o, &magic, 4);
    o += 4;
    buf[o++] = VERSION;
    buf[o++] = enabled ? 1 : 0;
    memcpy(buf + o, &port, 2);
    o += 2;
    memcpy(buf + o, host, sizeof(host));
    o += sizeof(host);
    memcpy(buf + o, user, sizeof(user));
    o += sizeof(user);
    memcpy(buf + o, pass, sizeof(pass));
    o += sizeof(pass);
    const uint32_t crc = IrrigationProto::crc32(buf, o);
    memcpy(buf + o, &crc, 4);
    return o + 4;
}

bool MqttConfig::deserialize(const uint8_t *buf, size_t n)
{
    if (n != SERIALIZED)
        return false;
    uint32_t magic, crc;
    memcpy(&magic, buf, 4);
    memcpy(&crc, buf + n - 4, 4);
    if (magic != MAGIC || buf[4] != VERSION || crc != IrrigationProto::crc32(buf, n - 4))
        return false;
    MqttConfig c;
    c.enabled = buf[5] != 0;
    size_t o = 6;
    memcpy(&c.port, buf + o, 2);
    o += 2;
    memcpy(c.host, buf + o, sizeof(c.host));
    o += sizeof(c.host);
    memcpy(c.user, buf + o, sizeof(c.user));
    o += sizeof(c.user);
    memcpy(c.pass, buf + o, sizeof(c.pass));
    c.host[sizeof(c.host) - 1] = c.user[sizeof(c.user) - 1] = c.pass[sizeof(c.pass) - 1] = '\0';
    *this = c;
    return true;
}

bool MqttConfig::validUser(const char *u)
{
    const size_t n = strlen(u);
    if (n < 3 || n > 32)
        return false;
    for (const char *p = u; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_'))
            return false;
    return true;
}

// Quatro números de 0 a 255, sem zeros à esquerda (há quem os leia como octal).
static bool validIpv4(const char *h)
{
    for (uint8_t part = 0; part < 4; part++) {
        const char *s = h;
        int v = 0;
        while (*h >= '0' && *h <= '9' && h - s < 3)
            v = v * 10 + (*h++ - '0');
        if (h == s || v > 255 || (*s == '0' && h - s > 1) || *h != (part < 3 ? '.' : '\0'))
            return false;
        h++;
    }
    return true;
}

bool MqttConfig::validHost(const char *h)
{
    if (!h[strspn(h, "0123456789.")]) // só algarismos e pontos: nunca é um nome
        return validIpv4(h);
    if (*h == '-')
        return false;
    char before = '.';
    for (const char *p = h; *p; before = *p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' ||
              (*p == '.' && before != '.')))
            return false;
    return before != '.';
}

// A palavra pode ser também o valor de outro campo ("usuario":"senha"): só conta seguida de ':'.
static bool hasKey(const char *json, size_t len, const char *quoted)
{
    const size_t n = strlen(quoted);
    const char *end = json + len;
    for (const char *p = json; (size_t)(end - p) > n; p++) {
        if (memcmp(p, quoted, n) != 0)
            continue;
        const char *q = p + n;
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r'))
            q++;
        if (q < end && *q == ':')
            return true;
    }
    return false;
}

const char *MqttConfig::applyJson(const char *json, size_t len)
{
    IrrigationWeb::JsonReader rd(json, len);
    MqttConfig c = *this;
    int64_t p = 0;
    char newPass[sizeof(pass)] = {0};
    if (!rd.getBool("ativo", c.enabled))
        return "campo ativo ausente";
    if (!rd.getStr("servidor", c.host, sizeof(c.host)))
        return BAD_HOST;
    if (!rd.getStr("usuario", c.user, sizeof(c.user)))
        return "usuário inválido";
    if (!rd.getInt("porta", p) || p < 1 || p > 65535)
        return "porta inválida";
    c.port = (uint16_t)p;
    // Desligado pode ficar em branco; preenchido tem de ser válido.
    if ((c.enabled || c.host[0]) && !validHost(c.host))
        return BAD_HOST;
    if ((c.enabled || c.user[0]) && !validUser(c.user))
        return "usuário inválido: 3 a 32 letras minúsculas, números ou _";
    if (hasKey(json, len, "\"senha\"") && !rd.getStr("senha", newPass, sizeof(newPass)))
        return "senha inválida: até 64 caracteres";
    if (newPass[0])
        memcpy(c.pass, newPass, sizeof(c.pass));
    else if (strcmp(c.host, host) != 0 || strcmp(c.user, user) != 0 || c.port != port)
        memset(c.pass, 0, sizeof(c.pass));
    if (c.enabled && !c.pass[0])
        return "digite a senha";
    *this = c;
    return nullptr;
}

void MqttConfig::clientId(uint32_t node, char (&out)[20]) const
{
    static const char LABEL[] = "irrigacao-mqtt-id";
    uint8_t digest[8];
    SHA256 h;
    h.update(LABEL, sizeof(LABEL));
    h.update(&node, sizeof(node));
    h.update(user, strlen(user) + 1); // com o NUL: separa usuário e senha
    h.update(pass, strlen(pass));
    h.finalize(digest, sizeof(digest));
    memcpy(out, "gw-", 3);
    for (size_t i = 0; i < sizeof(digest); i++)
        snprintf(out + 3 + 2 * i, 3, "%02x", digest[i]);
}
