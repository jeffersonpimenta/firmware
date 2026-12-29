#include "modules/irrigation/MqttPolicy.h"
#include "modules/irrigation/IrrigationWebApi.h" // parseCommand
#include <ctype.h>
#include <stdio.h>
#include <string.h>

namespace MqttPolicy
{
namespace
{
constexpr uint8_t MAX_DEPTH = 12;

bool isHex(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return false;
    return true;
}

struct Scanner {
    const char *p, *end;

    void space()
    {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            p++;
    }
    bool eat(char c)
    {
        space();
        if (p >= end || *p != c)
            return false;
        p++;
        return true;
    }
    // Deixa em [s, s+n) o texto entre aspas, ainda com os escapes.
    bool string(const char *&s, size_t &n)
    {
        if (!eat('"'))
            return false;
        s = p;
        while (p < end && *p != '"') {
            if ((unsigned char)*p < 0x20 || (*p == '\\' && !escape()))
                return false;
            p++;
        }
        if (p >= end)
            return false;
        n = (size_t)(p - s);
        p++;
        return true;
    }
    // Com p na barra: deixa p no último caractere do escape.
    bool escape()
    {
        if (++p >= end)
            return false;
        if (*p != 'u')
            return *p && strchr("\"\\/bfnrt", *p);
        for (uint8_t i = 0; i < 4; i++)
            if (++p >= end || !isxdigit((unsigned char)*p))
                return false;
        return true;
    }
    bool digits()
    {
        const char *s = p;
        while (p < end && *p >= '0' && *p <= '9')
            p++;
        return p > s;
    }
    bool word(const char *w)
    {
        const size_t n = strlen(w);
        if ((size_t)(end - p) < n || memcmp(p, w, n))
            return false;
        p += n;
        return true;
    }
    bool scalar()
    {
        if (word("true") || word("false") || word("null"))
            return true;
        if (*p == '-')
            p++;
        const char *s = p;
        if (!digits() || (*s == '0' && p - s > 1))
            return false;
        if (p < end && *p == '.') {
            p++;
            if (!digits())
                return false;
        }
        if (p < end && (*p == 'e' || *p == 'E')) {
            p++;
            if (p < end && (*p == '+' || *p == '-'))
                p++;
            return digits();
        }
        return true;
    }
    bool value(uint8_t depth)
    {
        space();
        if (p >= end || depth > MAX_DEPTH)
            return false;
        const char *s;
        size_t n;
        if (*p == '"')
            return string(s, n);
        if (*p != '{' && *p != '[')
            return scalar();
        const bool object = *p == '{';
        const char close = object ? '}' : ']';
        p++;
        if (eat(close))
            return true;
        do {
            if (object && !(string(s, n) && eat(':')))
                return false;
            if (!value(depth + 1))
                return false;
        } while (eat(','));
        return eat(close);
    }
};

// Cópia de um texto simples (sem escapes). false = não coube ou tem escape.
bool copyPlain(const char *s, size_t n, char *out, size_t cap)
{
    if (n >= cap || memchr(s, '\\', n))
        return false;
    memcpy(out, s, n);
    out[n] = '\0';
    return true;
}

bool copyNumber(const char *s, size_t n, uint32_t &out)
{
    if (!n || n > 10)
        return false;
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return false;
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    out = (uint32_t)v;
    return v <= UINT32_MAX;
}

const char *const GETS[] = {"overview", "zones",       "programs", "groups", "groups/status", "stations", "sensors", "interlocks",
                            "levels",   "acionamento", "remote",   "alerts", "audit",         "weather",  "time",    "survey",
                            "usage"};
const char *const POSTS[] = {"command",
                             "groups/command",
                             "remote/command",
                             "stations/pulse",
                             "zones",
                             "zones/delete",
                             "programs",
                             "programs/toggle",
                             "programs/delete",
                             "groups",
                             "groups/delete",
                             "levels",
                             "levels/delete",
                             "interlocks",
                             "interlocks/delete",
                             "acionamento/entrada",
                             "acionamento/entrada/delete",
                             "remote",
                             "remote/delete",
                             "sensors/name",
                             "weather/config",
                             "weather/rule",
                             "weather/rule/delete",
                             "weather/refresh",
                             "timezone",
                             "usage/reset"};

template <size_t N> bool listed(const char *const (&list)[N], const char *route)
{
    for (const char *r : list)
        if (strcmp(r, route) == 0)
            return true;
    return false;
}
} // namespace

bool parse(const char *json, size_t len, Request &out)
{
    out = Request{};
    if (len > MESSAGE_MAX || memchr(json, '\0', len))
        return false;
    Scanner sc{json, json + len};
    if (!sc.eat('{'))
        return false;
    enum : uint8_t { V = 1, ID = 2, S = 4, T = 8, M = 16, R = 32, B = 64 };
    uint8_t got = 0;
    do {
        const char *k, *v;
        size_t kn;
        if (!sc.string(k, kn) || !sc.eat(':'))
            return false;
        sc.space();
        v = sc.p;
        if (!sc.value(1))
            return false;
        size_t vn = (size_t)(sc.p - v);
        const bool text = vn >= 2 && v[0] == '"';
        const char *s = text ? v + 1 : v;
        const size_t sn = text ? vn - 2 : vn;
        uint8_t bit = 0;
        bool ok = true;
        uint32_t num = 0;
        if (kn == 1 && *k == 'v') {
            bit = V;
            ok = !text && copyNumber(s, sn, num);
            out.version = num > 1000 ? 1000 : (int)num;
        } else if (kn == 2 && !memcmp(k, "id", 2)) {
            bit = ID;
            ok = text && sn == 8 && isHex(s, 8) && copyPlain(s, sn, out.id, sizeof(out.id));
        } else if (kn == 1 && *k == 's') {
            bit = S;
            ok = text && copyPlain(s, sn, out.session, sizeof(out.session));
        } else if (kn == 1 && *k == 't') {
            bit = T;
            ok = !text && copyNumber(s, sn, out.t);
            out.hasTime = ok;
        } else if (kn == 1 && *k == 'm') {
            bit = M;
            out.post = sn == 4 && !memcmp(s, "POST", 4);
            ok = text && (out.post || (sn == 3 && !memcmp(s, "GET", 3)));
        } else if (kn == 1 && *k == 'r') {
            bit = R;
            char full[sizeof(out.route) + sizeof(out.query)];
            ok = text && sn > 1 && *s == '/' && copyPlain(s + 1, sn - 1, full, sizeof(full));
            if (ok) {
                char *q = strchr(full, '?');
                if (q)
                    *q++ = '\0';
                ok = strlen(full) < sizeof(out.route) && (!q || strlen(q) < sizeof(out.query));
                if (ok) {
                    strcpy(out.route, full);
                    strcpy(out.query, q ? q : "");
                }
            }
        } else if (kn == 1 && *k == 'b') {
            bit = B;
            ok = vn <= BODY_MAX && *v == '{';
            out.body = v;
            out.bodyLen = vn;
        }
        if (!ok || (bit & got))
            return false;
        got |= bit;
    } while (sc.eat(','));
    if (!sc.eat('}'))
        return false;
    sc.space();
    constexpr uint8_t NEEDED = V | ID | M | R;
    return sc.p == sc.end && (got & NEEDED) == NEEDED;
}

bool clientOfTopic(const char *topic, size_t len, const char *user, char (&cid)[17])
{
    char head[48];
    const int hn = snprintf(head, sizeof(head), "fazenda/%s/app/", user);
    static const char TAIL[] = "/pedido";
    if (hn <= 0 || (size_t)hn >= sizeof(head) || len != (size_t)hn + 16 + sizeof(TAIL) - 1)
        return false;
    if (memcmp(topic, head, hn) || memcmp(topic + hn + 16, TAIL, sizeof(TAIL) - 1) || !isHex(topic + hn, 16))
        return false;
    memcpy(cid, topic + hn, 16);
    cid[16] = '\0';
    return true;
}

bool allowed(const Request &r)
{
    if (!r.post)
        return listed(GETS, r.route);
    if (!listed(POSTS, r.route))
        return false;
    if (strcmp(r.route, "command") == 0) {
        // Mesma leitura que o handler fará, para os dois nunca discordarem do que é o comando.
        IrrigationWeb::WebCommand c;
        IrrigationWeb::parseCommand(r.body, r.bodyLen, c);
        // Sem dizer a placa, a janela entregaria a chave da rede a quem chamasse primeiro.
        return c.kind != IrrigationWeb::CmdKind::APPROVE_PAIRING || c.node != 0;
    }
    return true;
}

Gate::Seen *Gate::find(const char *cid, const char *id)
{
    for (auto &s : seen)
        if (s.id[0] && !strcmp(s.id, id) && !strcmp(s.cid, cid))
            return &s;
    return nullptr;
}

Verdict Gate::admit(const Request &r, const char *cid, const char *session, uint32_t nowEpoch, uint32_t nowMs, uint8_t waiting)
{
    Verdict v;
    if (r.version != 1) {
        v.status = 400;
        return v;
    }
    if (!allowed(r)) {
        v.status = 403;
        return v;
    }
    if (!session[0] || strcmp(r.session, session) != 0) {
        v.status = 409;
        return v;
    }
    if (r.post) {
        const uint32_t off = r.t > nowEpoch ? r.t - nowEpoch : nowEpoch - r.t;
        if (nowEpoch && (!r.hasTime || off > CLOCK_TOLERANCE_S)) {
            v.status = 408;
            return v;
        }
        if (const Seen *s = find(cid, r.id)) {
            v.duplicate = true;
            v.silent = s->status == 0;
            v.status = s->status ? s->status : 200;
            return v;
        }
    }
    if (waiting >= QUEUE || (stampCount == PER_SECOND && (uint32_t)(nowMs - stamps[stampNext]) < 1000)) {
        v.status = 429;
        return v;
    }
    stamps[stampNext] = nowMs;
    stampNext = (uint8_t)((stampNext + 1) % PER_SECOND);
    if (stampCount < PER_SECOND)
        stampCount++;
    if (r.post) {
        Seen &s = seen[next];
        next = (uint8_t)((next + 1) % REMEMBERED);
        s = Seen{};
        snprintf(s.cid, sizeof(s.cid), "%s", cid);
        snprintf(s.id, sizeof(s.id), "%s", r.id);
    }
    return v;
}

void Gate::finished(const Request &r, const char *cid, int status)
{
    if (r.post)
        if (Seen *s = find(cid, r.id))
            s->status = (int16_t)status;
}

size_t writeHead(char *buf, size_t cap, const char *id, int status, bool duplicate, bool withBody)
{
    const int n = snprintf(buf, cap, "{\"v\":1,\"id\":\"%s\",\"st\":%d%s%s", id, status, duplicate ? ",\"dup\":true" : "",
                           withBody ? ",\"b\":" : "");
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
} // namespace MqttPolicy
