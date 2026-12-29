#include "modules/irrigation/IrrigationWebApi.h"
#include "modules/irrigation/HydraulicGroupEngine.h"
#include "modules/irrigation/ServiceBackup.h"
#include "modules/irrigation/WeatherEngine.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

namespace IrrigationWeb
{

void JsonWriter::putc_(char c)
{
    if (_ovf) return;
    if (_len + 1 >= _cap && !flush_()) {
        _ovf = true;
        return;
    } // +1 mantém espaço pro '\0'
    _b[_len++] = c;
    _b[_len] = '\0';
}
bool JsonWriter::flush_()
{
    if (!_sink || _len == 0 || !_sink(_ctx, _b, _len))
        return false;
    _sent += _len;
    _len = 0;
    return true;
}
void JsonWriter::puts_(const char *s) { while (*s) putc_(*s++); }
void JsonWriter::sep_() { if (_needComma) putc_(','); _needComma = false; }

void JsonWriter::beginObject() { sep_(); putc_('{'); }
void JsonWriter::endObject() { putc_('}'); _needComma = true; }
void JsonWriter::beginArray() { sep_(); putc_('['); }
void JsonWriter::endArray() { putc_(']'); _needComma = true; }
void JsonWriter::key(const char *k) { sep_(); putc_('"'); puts_(k); puts_("\":"); _needComma = false; }

// Bytes do caractere UTF-8 em s (terminado em NUL); 0 = sequência inválida ou cortada.
static size_t utf8CharBytes(const char *s)
{
    const uint8_t b = (uint8_t)s[0];
    if (b < 0x80)
        return 1;
    const size_t n = (b >= 0xC2 && b <= 0xDF) ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b >= 0xF0 && b <= 0xF4) ? 4 : 0;
    for (size_t i = 1; i < n; i++)
        if (((uint8_t)s[i] & 0xC0) != 0x80)
            return 0;
    const uint8_t c = n > 2 ? (uint8_t)s[1] : 0;
    if ((b == 0xE0 && c < 0xA0) || (b == 0xED && c > 0x9F) || (b == 0xF0 && c < 0x90) || (b == 0xF4 && c > 0x8F))
        return 0; // forma longa demais, surrogate ou acima de U+10FFFF
    return n;
}

void JsonWriter::str(const char *v)
{
    sep_(); // vírgula entre elementos (no-op após key(), que zera _needComma)
    putc_('"');
    for (const char *p = v; *p; ++p) {
        char c = *p;
        if ((unsigned char)c >= 0x80) { // nome cortado a meio de um acento (versões antigas): sai sem o pedaço
            const size_t n = utf8CharBytes(p);
            for (size_t i = 0; i < n; i++)
                putc_(p[i]);
            if (n)
                p += n - 1;
        } else if (c == '"' || c == '\\') {
            putc_('\\');
            putc_(c);
        } else if (c == '\n') {
            putc_('\\');
            putc_('n');
        } else if ((unsigned char)c < 0x20) { /* controle: descarta */
        } else
            putc_(c);
    }
    putc_('"');
    _needComma = true;
}
void JsonWriter::num(int64_t v)
{
    sep_();
    // Conversão manual: a libc "nano" do ESP32 não formata %lld e imprime "ld"
    // literal, gerando JSON inválido (JSON.parse estoura no browser). Monta o
    // decimal à mão para não depender da config de printf da toolchain.
    char t[24];
    char *p = t + sizeof(t);
    *--p = '\0';
    uint64_t u = (v < 0) ? (uint64_t)(-(v + 1)) + 1ULL : (uint64_t)v; // trata INT64_MIN sem UB
    do {
        *--p = (char)('0' + (int)(u % 10));
        u /= 10;
    } while (u);
    if (v < 0)
        *--p = '-';
    puts_(p);
    _needComma = true;
}
void JsonWriter::boolean(bool v)
{
    sep_();
    puts_(v ? "true" : "false");
    _needComma = true;
}
void JsonWriter::raw(const char *v) { sep_(); puts_(v); _needComma = true; }
size_t JsonWriter::done()
{
    if (_sink && !_ovf && _len > 0 && !flush_())
        _ovf = true;
    return _ovf ? 0 : _sent + _len;
}

SyncState computeSync(uint32_t desiredEpoch, uint32_t reportedEpoch, bool silent)
{
    if (silent) return SyncState::INALCANCAVEL;
    return (desiredEpoch != reportedEpoch) ? SyncState::PENDENTE : SyncState::SINCRONIZADA;
}
const char *syncLabel(SyncState s)
{
    switch (s) {
        case SyncState::SINCRONIZADA: return "sincronizada";
        case SyncState::PENDENTE: return "pendente";
        default: return "inalcancavel";
    }
}

BoardHardware hardwareOf(const IrrigationSettings &cfg)
{
    BoardHardware h;
    for (uint8_t k = 0; k < IrrigationSettings::MAX_VALVES && k < cfg.numValves; k++)
        if (cfg.pinsHbridgeA[k] >= 0)
            h.outputs[h.outputCount++] = {0, k};
    for (uint8_t k = 0; k < IrrigationSettings::MAX_GPO; k++)
        if (cfg.pinsGpo[k] >= 0)
            h.outputs[h.outputCount++] = {1, k};
    for (uint8_t k = 0; k < IrrigationSettings::MAX_DIGITAL_IN; k++)
        if (cfg.pinsDigitalIn[k] >= 0)
            h.inputMask |= (uint8_t)(1u << k);
    for (uint8_t k = 0; k < IrrigationSettings::MAX_SENSORS; k++)
        if (cfg.sensores[k].pino >= 0)
            h.sensorMask |= (uint8_t)(1u << k);
    return h;
}

static void writeHardware(JsonWriter &w, const BoardHardware &h)
{
    w.key("outputs");
    w.beginArray();
    for (uint8_t k = 0; k < h.outputCount && k < BoardHardware::MAX_OUTPUTS; k++) {
        w.beginObject();
        w.keyNum("tipo", h.outputs[k].tipo);
        w.keyNum("index", h.outputs[k].index);
        w.endObject();
    }
    w.endArray();
    w.keyNum("inputMask", h.inputMask);
    w.keyNum("sensorMask", h.sensorMask);
}

size_t buildOverview(const OverviewCtx &ctx, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginObject();
    w.keyBool("hasRtc", ctx.hasRtc);
    w.keyNum("stationCount", ctx.stationCount);
    w.keyNum("running", ctx.running);
    w.keyNum("runningZoneId", ctx.runningZoneId);
    w.keyNum("runningRemainMin", (ctx.runningRemainS + 59) / 60);
    w.keyNum("runningRemainS", ctx.runningRemainS);
    w.keyNum("openCount", ctx.openCount);
    w.keyNum("nowEpoch", (int64_t)ctx.nowEpoch);
    w.keyNum("alertCount", ctx.alertCount);
    w.keyBool("pairingPending", ctx.pairingPending);
    w.keyNum("pairingNodeId", (int64_t)ctx.pairingNodeId);
    w.keyNum("pairingSecondsLeft", ctx.pairingSecondsLeft);
    w.keyNum("selfNode", (int64_t)ctx.selfNode);
    w.keyStr("farmName", ctx.farmName ? ctx.farmName : "");
    w.key("removedUnconfirmed");
    w.beginArray();
    for (uint8_t i = 0; i < ctx.removedCount && i < sizeof(ctx.removedNodes) / sizeof(ctx.removedNodes[0]); i++)
        w.num((int64_t)ctx.removedNodes[i]);
    w.endArray();
    w.key("self");
    w.beginObject();
    writeHardware(w, ctx.self);
    w.endObject();
    w.endObject();
    return w.done();
}

const TzPreset TZ_PRESETS[] = {
    {"America/Sao_Paulo", "<-03>3"},
    {"America/Manaus", "<-04>4"},
    {"America/Rio_Branco", "<-05>5"},
    {"America/Noronha", "<-02>2"},
    {"UTC", "GMT0"},
};
const size_t TZ_PRESETS_COUNT = sizeof(TZ_PRESETS) / sizeof(TZ_PRESETS[0]);

const char *tzLabelFor(const char *posix)
{
    if (posix)
        for (size_t i = 0; i < TZ_PRESETS_COUNT; i++)
            if (strcmp(posix, TZ_PRESETS[i].posix) == 0)
                return TZ_PRESETS[i].label;
    return "Personalizado";
}
bool tzIsValidPreset(const char *posix)
{
    if (!posix) return false;
    for (size_t i = 0; i < TZ_PRESETS_COUNT; i++)
        if (strcmp(posix, TZ_PRESETS[i].posix) == 0)
            return true;
    return false;
}

size_t buildTimeStatus(const TimeStatusCtx &ctx, char *buf, size_t cap)
{
    const char *source = ctx.quality >= 3 ? "ntp" : (ctx.nowEpoch != 0 ? "manual" : "none");
    JsonWriter w(buf, cap);
    w.beginObject();
    w.keyNum("nowEpoch", (int64_t)ctx.nowEpoch);
    w.keyBool("hasRtc", ctx.nowEpoch != 0);
    w.keyStr("source", source);
    w.keyNum("quality", ctx.quality);
    w.keyStr("ntpServer", ctx.ntpServer ? ctx.ntpServer : "");
    w.keyNum("lastSyncS", ctx.lastSyncS);
    w.keyStr("tz", ctx.tz ? ctx.tz : "");
    w.keyStr("tzLabel", tzLabelFor(ctx.tz));
    w.keyBool("staUp", ctx.staUp);
    w.endObject();
    return w.done();
}

ParseResult parseTimeSet(const char *json, size_t len, uint32_t &epochOut)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t epoch = 0;
    if (!rd.getInt("epoch", epoch)) { r.fail("epoch ausente"); return r; }
    if (epoch < 1600000000LL || epoch > 4102444800LL) { r.fail("epoch fora de range"); return r; }
    epochOut = (uint32_t)epoch;
    return r;
}

ParseResult parseTimezone(const char *json, size_t len, char *out, size_t outCap)
{
    ParseResult r;
    JsonReader rd(json, len);
    char tz[40] = {0};
    if (!rd.getStr("tz", tz, sizeof(tz)) || tz[0] == '\0') { r.fail("tz ausente"); return r; }
    if (!tzIsValidPreset(tz)) { r.fail("fuso desconhecido"); return r; }
    strncpy(out, tz, outCap - 1);
    out[outCap - 1] = '\0';
    return r;
}

size_t buildAlerts(const AlertCenter &ac, uint32_t nowMs, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < ac.count(); i++) {
        const Alert &a = ac.at(i);
        if (a.type == AlertType::NONE)
            continue;
        if (a.acked)
            continue;                                      // reconhecido pelo painel, um a um (ackMatch) ou em massa (ackAll)
        uint32_t ageS = (uint32_t)(nowMs - a.atMs) / 1000; // sem sinal: certo também após a volta do millis()
        w.beginObject();
        w.keyNum("type", (int64_t)(int)a.type);
        w.keyNum("node", (int64_t)a.node);
        w.keyNum("arg", (int64_t)a.arg);
        w.keyNum("atMs", (int64_t)a.atMs); // identidade ecoada pelo botão "Reconhecer" (ack por-alerta)
        w.keyNum("ageS", (int64_t)ageS);
        w.endObject();
    }
    w.endArray();
    return w.done();
}

void writeStations(JsonWriter &w, const StationView *views, size_t n)
{
    w.beginArray();
    for (size_t i = 0; i < n; i++) {
        const StationView &v = views[i];
        w.beginObject();
        w.keyNum("node", (int64_t)v.node);
        w.keyStr("name", v.name);
        w.keyStr("sync", syncLabel(v.sync));
        w.keyBool("heard", v.heard);
        w.keyNum("secsSinceHeard", v.secsSinceHeard);
        w.keyNum("vbatCentiV", v.vbatCentiV);
        w.keyNum("vpanelCentiV", v.vpanelCentiV);
        w.keyNum("snrQuarterDb", v.snrQuarterDb);
        w.keyNum("rssiDbm", v.rssiDbm);
        w.keyNum("rebootCount", v.rebootCount);
        w.keyNum("flags", v.flags);
        w.keyNum("lat", v.lat);
        w.keyNum("lon", v.lon);
        w.keyNum("hbMinutes", v.hbMinutes);
        w.keyNum("vbatAvisoCentiV", v.vbatAvisoCentiV);
        w.keyNum("vbatCriticaCentiV", v.vbatCriticaCentiV);
        writeHardware(w, v);
        w.endObject();
    }
    w.endArray();
}
size_t buildStations(const StationView *views, size_t n, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    writeStations(w, views, n);
    return w.done();
}

size_t buildZones(const ZoneTable &zones, const ZoneLive *live, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < zones.count(); i++) {
        const Zone *z = zones.zoneAt(i);
        if (!z) break;
        w.beginObject();
        w.keyNum("id", z->id);
        w.keyStr("name", z->name);
        w.keyNum("node", (int64_t)z->node);
        w.keyNum("tipo", z->tipo);
        w.keyNum("index", z->index);
        w.keyNum("maxMin", z->maxMin);
        w.keyNum("padraoMin", z->padraoMin);
        if (live) {
            w.keyBool("aberta", live[i].open);
            w.keyNum("restanteS", live[i].remainS);
        }
        w.endObject();
    }
    w.endArray();
    return w.done();
}

size_t buildPrograms(const ProgramScheduler &sched, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < sched.count(); i++) {
        const Program *p = sched.programAt(i);
        if (!p) break;
        w.beginObject();
        w.keyNum("id", p->id);
        w.keyBool("enabled", p->enabled);
        w.keyNum("daysMask", p->daysMask);
        w.keyNum("startMinute", p->startMinute);
        w.key("steps");
        w.beginArray();
        for (uint8_t s = 0; s < p->stepCount && s < 8; s++) {
            w.beginObject();
            w.keyNum("zoneId", p->steps[s].zoneId);
            w.keyNum("durationMin", p->steps[s].durationMin);
            w.endObject();
        }
        w.endArray();
        w.endObject();
    }
    w.endArray();
    return w.done();
}

void ParseResult::fail(const char *m)
{
    ok = false;
    if (errorCount < 4) {
        snprintf(errors[errorCount].msg, sizeof(errors[errorCount].msg), "%s", m);
        errorCount++;
    }
}

// Busca "key" no nível superior. Estratégia simples: procura a substring "\"key\""
// seguida de ':' e devolve o 1º char não-espaço do valor. Suficiente para objetos
// planos gerados pelo próprio painel (não é um parser JSON completo — nomes de chave
// não contêm os caracteres especiais que iludiriam a busca).
const char *JsonReader::findValue(const char *key) const
{
    char pat[40];
    int pn = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (pn <= 0) return nullptr;
    size_t patLen = (size_t)pn;
    const char *end = _j + _len;
    // Busca limitada a [_j, _j+_len): compara pat sem passar de end (não usa strstr,
    // que varreria até o NUL ignorando _len).
    for (const char *p = _j; p + patLen <= end; ++p) {
        if (memcmp(p, pat, patLen) != 0) continue;
        const char *q = p + patLen;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q < end && *q == ':') {
            q++;
            while (q < end && (*q == ' ' || *q == '\t')) q++;
            if (q < end) return q; // 1º char do valor, ainda dentro dos limites
        }
        // pat casou mas não formava "chave": pula ao próximo char após o pat.
        p = q - 1; // -1 compensa o ++p do laço
    }
    return nullptr;
}

bool JsonReader::getInt(const char *key, int64_t &out) const
{
    const char *v = findValue(key);
    if (!v) return false;
    const char *end = _j + _len;
    // Copia o token numérico (sinal opcional + dígitos) que cabe em [v, end) para um
    // buffer local NUL-terminado; strtoll não pode ultrapassar _len.
    char tok[24];
    size_t i = 0;
    const char *p = v;
    if (p < end && (*p == '+' || *p == '-') && i + 1 < sizeof(tok)) tok[i++] = *p++;
    bool anyDigit = false;
    while (p < end && *p >= '0' && *p <= '9' && i + 1 < sizeof(tok)) {
        tok[i++] = *p++;
        anyDigit = true;
    }
    if (!anyDigit) return false;
    tok[i] = '\0';
    char *tend = nullptr;
    long long n = strtoll(tok, &tend, 10);
    if (tend == tok) return false;
    out = (int64_t)n;
    return true;
}

bool JsonReader::getBool(const char *key, bool &out) const
{
    const char *v = findValue(key);
    if (!v) return false;
    const char *end = _j + _len;
    if ((size_t)(end - v) >= 4 && memcmp(v, "true", 4) == 0) { out = true; return true; }
    if ((size_t)(end - v) >= 5 && memcmp(v, "false", 5) == 0) { out = false; return true; }
    return false;
}

bool JsonReader::getStr(const char *key, char *out, size_t cap) const
{
    const char *v = findValue(key);
    const char *end = _j + _len;
    if (!v || v >= end || *v != '"' || cap == 0) return false;
    v++; // pula a aspa de abertura
    size_t i = 0;
    while (v < end && *v != '"' && i + 1 < cap) {
        if (*v == '\\' && v + 1 < end) v++; // escape simples: copia o próximo literal
        out[i++] = *v++;
    }
    out[i] = '\0';
    return (v < end && *v == '"'); // só ok se fechou a string dentro dos limites
}

bool JsonReader::getText(const char *key, char *out, size_t cap) const
{
    const char *v = findValue(key);
    const char *end = _j + _len;
    if (!v || v >= end || *v != '"' || cap == 0)
        return false;
    v++; // pula a aspa de abertura
    size_t i = 0;
    bool full = false;
    while (v < end && *v != '"') {
        if (*v == '\\' && v + 1 < end)
            v++; // escape simples, como em getStr
        if (!full && i + 1 >= cap) {
            full = true;
            if (((unsigned char)*v & 0xC0) == 0x80) { // 1º byte de fora continua um caractere: tira-o inteiro
                while (i > 0 && ((unsigned char)out[i - 1] & 0xC0) == 0x80)
                    i--;
                if (i > 0)
                    i--;
            }
        }
        if (!full)
            out[i++] = *v;
        v++;
    }
    out[i] = '\0';
    return v < end; // só ok se a string fechou
}

ParseResult parseZoneUpsert(const char *json, size_t len, Zone &out)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0, node = 0, tipo = 0, index = 0, maxMin = 0, padraoMin = 0;
    char name[16] = {0};
    if (!rd.getInt("id", id) || id < 1 || id > 255) r.fail("id invalido (1..255)");
    if (!rd.getText("name", name, sizeof(name)) || name[0] == '\0')
        r.fail("nome vazio/ausente");
    if (!rd.getInt("node", node) || node == 0) r.fail("node ausente/zero");
    if (!rd.getInt("tipo", tipo) || (tipo != 0 && tipo != 1)) r.fail("tipo deve ser 0 ou 1");
    if (!rd.getInt("index", index) || index < 0 || index > 7) r.fail("index fora de 0..7");
    if (!rd.getInt("maxMin", maxMin) || maxMin < 1 || maxMin > 120) r.fail("maxMin fora de 1..120");
    if (!rd.getInt("padraoMin", padraoMin) || padraoMin < 1 || padraoMin > maxMin) r.fail("padraoMin fora de 1..maxMin");
    if (!r.ok) return r;
    out = Zone{};
    out.id = (uint8_t)id;
    snprintf(out.name, sizeof(out.name), "%s", name);
    out.node = (uint32_t)node;
    out.tipo = (uint8_t)tipo;
    out.index = (uint8_t)index;
    out.maxMin = (uint16_t)maxMin;
    out.padraoMin = (uint16_t)padraoMin;
    return r;
}

ParseResult parseZoneDelete(const char *json, size_t len, uint8_t &outId)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0;
    if (!rd.getInt("id", id) || id < 1 || id > 255) { r.fail("id invalido (1..255)"); return r; }
    outId = (uint8_t)id;
    return r;
}

ParseResult parseProgramUpsert(const char *json, size_t len, Program &out)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0, days = 0, start = 0;
    bool enabled = true;
    if (!rd.getInt("id", id) || id < 1 || id > 255) r.fail("id invalido (1..255)");
    if (!rd.getInt("daysMask", days) || days < 0 || days > 127) r.fail("daysMask fora de 0..127");
    if (!rd.getInt("startMinute", start) || start < 0 || start > 1439) r.fail("startMinute fora de 0..1439");
    rd.getBool("enabled", enabled); // opcional

    // Localiza o array "steps".
    const char *sp = strstr(json, "\"steps\"");
    const char *arr = sp ? strchr(sp, '[') : nullptr;
    const char *arrEnd = arr ? strchr(arr, ']') : nullptr;
    if (!arr || !arrEnd) r.fail("steps ausente");
    Program p = Program{};
    uint8_t count = 0;
    if (arr && arrEnd) {
        const char *o = arr;
        while ((o = strchr(o, '{')) != nullptr && o < arrEnd) {
            const char *oEnd = strchr(o, '}');
            if (!oEnd || oEnd > arrEnd) break;
            if (count >= 8) { r.fail("mais de 8 etapas"); break; }
            JsonReader sr(o, (size_t)(oEnd - o + 1));
            int64_t zoneId = 0, dur = 0;
            if (!sr.getInt("zoneId", zoneId) || zoneId < 1 || zoneId > 255) { r.fail("zoneId de etapa invalido"); break; }
            if (!sr.getInt("durationMin", dur) || dur < 1 || dur > 120) { r.fail("durationMin de etapa fora de 1..120"); break; }
            p.steps[count].zoneId = (uint8_t)zoneId;
            p.steps[count].durationMin = (uint16_t)dur;
            count++;
            o = oEnd + 1;
        }
    }
    if (count == 0) r.fail("programa sem etapas");
    if (!r.ok) return r;
    p.id = (uint8_t)id;
    p.enabled = enabled;
    p.daysMask = (uint8_t)days;
    p.startMinute = (uint16_t)start;
    p.stepCount = count;
    out = p;
    return r;
}

ParseResult parseProgramToggle(const char *json, size_t len, uint8_t &outId, bool &outEnabled)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0;
    bool en = false;
    if (!rd.getInt("id", id) || id < 1 || id > 255) r.fail("id invalido (1..255)");
    if (!rd.getBool("enabled", en)) r.fail("enabled ausente");
    if (!r.ok) return r;
    outId = (uint8_t)id;
    outEnabled = en;
    return r;
}

ParseResult parseProgramDelete(const char *json, size_t len, uint8_t &outId)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0;
    if (!rd.getInt("id", id) || id < 1 || id > 255) { r.fail("id invalido (1..255)"); return r; }
    outId = (uint8_t)id;
    return r;
}

ParseResult parseCommand(const char *json, size_t len, WebCommand &out)
{
    ParseResult r;
    JsonReader rd(json, len);
    char kind[20] = {0};
    if (!rd.getStr("kind", kind, sizeof(kind))) { r.fail("kind ausente"); return r; }
    WebCommand c = WebCommand{};
    int64_t zoneId = 0, dur = 0, node = 0, atype = 0, arg = 0, atMs = 0;
    rd.getInt("zoneId", zoneId);
    rd.getInt("durationS", dur);
    rd.getInt("node", node);
    rd.getInt("type", atype);  // ACK_ALERT: identidade do alerta (ausente ⇒ 0)
    rd.getInt("arg", arg);
    rd.getInt("atMs", atMs);
    c.zoneId = (uint8_t)zoneId;
    c.node = (uint32_t)node;
    c.alertType = (uint8_t)atype;
    c.arg = (uint32_t)arg;
    c.atMs = (uint32_t)atMs;
    if (strcmp(kind, "pulse") == 0) {
        if (zoneId < 1 || zoneId > 255) r.fail("zoneId invalido");
        c.kind = CmdKind::PULSE_TEST;
        c.durationS = 10; // §7.1: teste de pulso abre 10 s
    } else if (strcmp(kind, "open") == 0) {
        if (zoneId < 1 || zoneId > 255) r.fail("zoneId invalido");
        if (dur < 1 || dur > 7200) r.fail("durationS fora de 1..7200");
        c.kind = CmdKind::OPEN;
        c.durationS = (uint16_t)dur;
    } else if (strcmp(kind, "close") == 0) {
        if (zoneId < 1 || zoneId > 255) r.fail("zoneId invalido");
        c.kind = CmdKind::CLOSE;
    } else if (strcmp(kind, "ack") == 0) {
        c.kind = CmdKind::ACK_ALERT; // node/zoneId identificam o alerta
    } else if (strcmp(kind, "approve_pairing") == 0) {
        c.kind = CmdKind::APPROVE_PAIRING;
    } else if (strcmp(kind, "close_all") == 0) {
        c.kind = CmdKind::CLOSE_ALL;
    } else {
        r.fail("kind desconhecido");
    }
    if (!r.ok) return r;
    out = c;
    return r;
}

// ── Fase 9 — parsers de estação ───────────────────────────────────────────────

ParseResult parseStationConfig(const char *json, size_t len, StationConfigReq &out)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t node = 0, hb = -1, aviso = -1, critica = -1, latE7 = 0, lonE7 = 0;
    out = StationConfigReq{};
    if (!rd.getInt("node", node) || node == 0) r.fail("node ausente/zero");
    out.hasName = rd.getText("name", out.name, sizeof(out.name));
    // Qualquer campo de config exige o conjunto; sem nenhum, é só uma troca de nome.
    int64_t any = 0;
    out.hasConfig = !out.hasName || rd.getInt("hbMinutes", any) || rd.getInt("vbatAvisoCentiV", any) ||
                    rd.getInt("vbatCriticaCentiV", any) || rd.getInt("latE7", any) || rd.getInt("lonE7", any);
    if (!out.hasConfig) {
        out.node = (uint32_t)node;
        return r;
    }
    if (!rd.getInt("hbMinutes", hb) || hb < 1 || hb > 1440) r.fail("hbMinutes fora de 1..1440");
    if (!rd.getInt("vbatAvisoCentiV", aviso) || aviso < 800 || aviso > 1500) r.fail("vbatAvisoCentiV fora de 800..1500");
    if (!rd.getInt("vbatCriticaCentiV", critica) || critica < 800 || critica > 1500)
        r.fail("vbatCriticaCentiV fora de 800..1500");
    if (r.ok && !(aviso > critica)) r.fail("aviso deve ser maior que critica");
    rd.getInt("latE7", latE7); // coords opcionais (0 = sem coordenada)
    rd.getInt("lonE7", lonE7);
    if (latE7 < -900000000 || latE7 > 900000000) r.fail("latE7 fora de faixa");
    if (lonE7 < -1800000000 || lonE7 > 1800000000) r.fail("lonE7 fora de faixa");
    if (!r.ok) return r;
    out.node = (uint32_t)node;
    out.hbMinutes = (uint16_t)hb;
    out.vbatAvisoCentiV = (uint16_t)aviso;
    out.vbatCriticaCentiV = (uint16_t)critica;
    out.latE7 = (int32_t)latE7;
    out.lonE7 = (int32_t)lonE7;
    return r;
}

ParseResult parseStationDelete(const char *json, size_t len, uint32_t &outNode)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t node = 0;
    if (!rd.getInt("node", node) || node == 0) r.fail("node ausente/zero");
    if (!r.ok) return r;
    outNode = (uint32_t)node;
    return r;
}

ParseResult parseStationPulse(const char *json, size_t len, StationPulseReq &out)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t node = 0, tipo = 0, index = -1, dur = 10;
    if (!rd.getInt("node", node) || node == 0) r.fail("node ausente/zero");
    if (!rd.getInt("tipo", tipo) || tipo < 0 || tipo > 1) r.fail("tipo fora de 0..1");
    if (!rd.getInt("index", index) || index < 0 || index > 7) r.fail("index fora de 0..7");
    rd.getInt("durationS", dur);
    if (dur < 1 || dur > 120) dur = 10; // teste de pulso: default/teto seguro
    if (!r.ok) return r;
    out.node = (uint32_t)node;
    out.tipo = (uint8_t)tipo;
    out.index = (uint8_t)index;
    out.durationS = (uint16_t)dur;
    return r;
}

// ── Fase 6b — buildInterlocks ─────────────────────────────────────────────────

size_t buildInterlocks(const InterlockTable &tbl, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < tbl.count(); i++) {
        const InterlockRule *r = tbl.ruleAt(i);
        if (!r) break;
        w.beginObject();
        w.keyNum("id", r->id);
        w.keyNum("tipo", r->tipo);
        w.keyNum("node", (int64_t)(uint32_t)r->node); // uint32 → emite sem sinal
        w.keyNum("sensor", r->sensorIdx);
        w.keyNum("condicao", r->condicao);
        w.keyNum("valor", r->valorCenti);
        w.keyNum("histerese", r->histereseCenti);
        w.keyNum("acao", r->acao);
        // array de zonas: emite apenas os ids não-zero
        w.key("zonas");
        w.beginArray();
        for (uint8_t z = 0; z < 8 && r->zoneIds[z] != 0; z++) {
            w.num(r->zoneIds[z]);
        }
        w.endArray();
        w.keyBool("todas", r->todas);
        w.keyStr("mensagem", r->mensagem);
        w.keyNum("maxAbertas", r->maxAbertas);
        w.endObject();
    }
    w.endArray();
    return w.done();
}

// ── Fase 6b — parseInterlockUpsert ──────────────────────────────────────────

ParseResult parseInterlockUpsert(const char *json, size_t len, InterlockRule &out)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0, tipo = 0, node = 0, sensor = 0, cond = 0;
    int64_t valor = 0, hist = 0, acao = 0, maxAb = 0;
    bool todas = false;
    char mensagem[24] = {0};

    if (!rd.getInt("id", id) || id < 1 || id > 255) r.fail("id invalido (1..255)");
    rd.getInt("tipo", tipo);
    rd.getInt("node", node);
    rd.getInt("sensor", sensor);
    rd.getInt("condicao", cond);
    rd.getInt("valor", valor);
    rd.getInt("histerese", hist);
    rd.getInt("acao", acao);
    rd.getBool("todas", todas);
    rd.getInt("maxAbertas", maxAb);
    rd.getText("mensagem", mensagem, sizeof(mensagem));

    // Lê array "zonas" replicando a técnica de parseProgramUpsert.
    const char *sp = strstr(json, "\"zonas\"");
    const char *arr = sp ? strchr(sp, '[') : nullptr;
    const char *arrEnd = arr ? strchr(arr, ']') : nullptr;
    uint8_t zoneIds[8] = {0};
    uint8_t zCount = 0;
    if (arr && arrEnd) {
        const char *o = arr + 1; // pula '['
        while (o < arrEnd) {
            // avança até dígito
            while (o < arrEnd && (*o < '0' || *o > '9')) o++;
            if (o >= arrEnd) break;
            JsonReader sr(o - 1, (size_t)(arrEnd - o + 2)); // slice contendo o número
            // lê número diretamente via strtoll-like: o aponta pro dígito
            int64_t zid = 0;
            const char *p2 = o;
            bool anyD = false;
            char tok[8]; size_t ti = 0;
            while (p2 < arrEnd && *p2 >= '0' && *p2 <= '9' && ti + 1 < sizeof(tok)) {
                tok[ti++] = *p2++;
                anyD = true;
            }
            if (anyD) {
                tok[ti] = '\0';
                char *tend = nullptr;
                zid = strtoll(tok, &tend, 10);
                if (tend != tok && zid > 0 && zCount < 8) {
                    zoneIds[zCount++] = (uint8_t)zid;
                }
            }
            o = p2;
            // avança até próxima vírgula ou fim
            while (o < arrEnd && *o != ',') o++;
            if (o < arrEnd) o++; // pula ','
        }
    }

    if (!r.ok) return r;

    out = InterlockRule{};
    out.id = (uint8_t)id;
    out.tipo = (uint8_t)tipo;
    out.node = (uint32_t)node;
    out.sensorIdx = (uint8_t)sensor;
    out.condicao = (uint8_t)cond;
    out.valorCenti = (int32_t)valor;
    out.histereseCenti = (uint16_t)hist;
    out.acao = (uint8_t)acao;
    out.todas = todas;
    out.maxAbertas = (uint8_t)maxAb;
    snprintf(out.mensagem, sizeof(out.mensagem), "%s", mensagem);
    for (uint8_t z = 0; z < 8; z++) out.zoneIds[z] = (z < zCount) ? zoneIds[z] : 0;
    return r;
}

// ── Fase 6b — parseInterlockDelete ──────────────────────────────────────────

ParseResult parseInterlockDelete(const char *json, size_t len, uint8_t &outId)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0;
    if (!rd.getInt("id", id) || id < 1 || id > 255) { r.fail("id invalido (1..255)"); return r; }
    outId = (uint8_t)id;
    return r;
}

// ── Fase 6b — buildSensorsGateway ────────────────────────────────────────────

size_t buildSensorsGateway(const GwStationSensors *views, size_t n, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < n; i++) {
        const GwStationSensors &st = views[i];
        w.beginObject();
        w.keyNum("node", (int64_t)(uint32_t)st.node);
        w.keyStr("nome", st.stationName ? st.stationName : "");
        w.keyBool("tamper", st.tamper);
        w.key("sensores");
        w.beginArray();
        for (uint8_t k = 0; k < st.count && k < IrrigationProto::HB_MAX_SENSORS; k++) {
            const GwSensorItem &it = st.itens[k];
            w.beginObject();
            w.keyNum("idx", it.idx);
            w.keyNum("tipo", it.tipo);
            w.keyNum("valor", it.valueCenti);
            w.keyStr("nome", it.name ? it.name : "");
            w.endObject();
        }
        w.endArray();
        w.endObject();
    }
    w.endArray();
    return w.done();
}

// ── Fase 6b — parseMaintWindow ────────────────────────────────────────────────

ParseResult parseMaintWindow(const char *json, size_t len, uint32_t &outNode, uint16_t &outMinutes)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t node = 0, minutes = -1;
    if (!rd.getInt("node", node) || node == 0) r.fail("node ausente/zero");
    if (!rd.getInt("minutes", minutes) || minutes < 0 || minutes > 1440) r.fail("minutes fora de 0..1440");
    if (!r.ok) return r;
    outNode = (uint32_t)node;
    outMinutes = (uint16_t)minutes;
    return r;
}

// ── Fase 6b — parseSensorName ─────────────────────────────────────────────────

ParseResult parseSensorName(const char *json, size_t len,
                            uint32_t &outNode, uint8_t &outIdx,
                            char *outName, size_t nameCap)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t node = 0, sensor = 0;
    char nome[16] = {0}; // = SensorName::name
    if (!rd.getInt("node", node) || node == 0) r.fail("node ausente/zero");
    if (!rd.getInt("sensor", sensor) || sensor < 0 || sensor > 3) r.fail("sensor fora de 0..3");
    if (!rd.getText("nome", nome, nameCap < sizeof(nome) ? nameCap : sizeof(nome)))
        r.fail("nome ausente");
    if (!r.ok) return r;
    outNode = (uint32_t)node;
    outIdx = (uint8_t)sensor;
    memcpy(outName, nome, strlen(nome) + 1);
    return r;
}

// ── Fase 7b — grupos hidráulicos: parsers ────────────────────────────────────

ParseResult parseGroupUpsert(const char *json, size_t len, HydraulicGroup &out)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = -1, bomba = 0, minOpen = 1, maxOpen = 1, transicao = 0;
    int64_t overlap = 10, startAfter = 5, stopBefore = 8, minRun = 5, maxStarts = 6;
    char nome[16] = {0};

    if (!rd.getInt("id", id) || id < 0 || id > (int64_t)HydraulicGroupTable::MAX)
        r.fail("id invalido (0..8)");
    rd.getText("nome", nome, sizeof(nome));
    rd.getInt("bombaZoneId", bomba);
    rd.getInt("minOpen", minOpen);
    rd.getInt("maxOpen", maxOpen);
    rd.getInt("transicao", transicao);
    rd.getInt("overlapS", overlap);
    rd.getInt("startAfterOpenS", startAfter);
    rd.getInt("stopBeforeCloseS", stopBefore);
    rd.getInt("minRunMin", minRun);
    rd.getInt("maxStartsHour", maxStarts);

    // array "zonas" — mesma técnica de parseInterlockUpsert
    const char *sp = strstr(json, "\"zonas\"");
    const char *arr = sp ? strchr(sp, '[') : nullptr;
    const char *arrEnd = arr ? strchr(arr, ']') : nullptr;
    uint8_t zoneIds[8] = {0};
    uint8_t zCount = 0;
    if (arr && arrEnd) {
        const char *o = arr + 1;
        while (o < arrEnd) {
            while (o < arrEnd && (*o < '0' || *o > '9')) o++;
            if (o >= arrEnd) break;
            char tok[8]; size_t ti = 0; const char *p2 = o; bool anyD = false;
            while (p2 < arrEnd && *p2 >= '0' && *p2 <= '9' && ti + 1 < sizeof(tok)) {
                tok[ti++] = *p2++; anyD = true;
            }
            if (anyD) {
                tok[ti] = '\0';
                char *tend = nullptr;
                int64_t zid = strtoll(tok, &tend, 10);
                if (tend != tok && zid > 0 && zCount < 8) zoneIds[zCount++] = (uint8_t)zid;
            }
            o = p2;
            while (o < arrEnd && *o != ',') o++;
            if (o < arrEnd) o++;
        }
    }

    if (zCount < 1) r.fail("grupo sem zonas");
    if (minOpen < 1) r.fail("minOpen >= 1");
    if (maxOpen != 0 && maxOpen < minOpen) r.fail("maxOpen < minOpen");
    if (zCount >= 1 && minOpen > zCount) r.fail("minOpen > numero de zonas");
    if (transicao != 0 && transicao != 1) r.fail("transicao invalida");

    if (!r.ok) return r;

    out = HydraulicGroup{};
    out.id = (uint8_t)id;
    snprintf(out.name, sizeof(out.name), "%s", nome);
    out.bombaZoneId = (uint8_t)bomba;
    for (uint8_t z = 0; z < 8; z++) out.zoneIds[z] = (z < zCount) ? zoneIds[z] : 0;
    out.zoneCount = zCount;
    out.minOpen = (uint8_t)minOpen;
    out.maxOpen = (uint8_t)maxOpen;
    out.transicao = (uint8_t)transicao;
    out.overlapS = (uint16_t)overlap;
    out.startAfterOpenS = (uint16_t)startAfter;
    out.stopBeforeCloseS = (uint16_t)stopBefore;
    out.minRunMin = (uint16_t)minRun;
    out.maxStartsHour = (uint8_t)maxStarts;
    return r;
}

ParseResult parseGroupDelete(const char *json, size_t len, uint8_t &outId)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0;
    if (!rd.getInt("id", id) || id < 1 || id > (int64_t)HydraulicGroupTable::MAX) {
        r.fail("id invalido (1..8)");
        return r;
    }
    outId = (uint8_t)id;
    return r;
}

ParseResult parseGroupCommand(const char *json, size_t len, uint8_t &outId, bool &outOpen, uint16_t &outDurationS)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0, dur = 0;
    char acao[8] = {0};
    if (!rd.getInt("id", id) || id < 1 || id > (int64_t)HydraulicGroupTable::MAX)
        r.fail("id invalido (1..8)");
    if (!rd.getStr("acao", acao, sizeof(acao)))
        r.fail("acao ausente");
    rd.getInt("durationS", dur);

    bool open;
    if (strcmp(acao, "abrir") == 0)
        open = true;
    else if (strcmp(acao, "fechar") == 0)
        open = false;
    else {
        if (r.ok) r.fail("acao invalida (abrir|fechar)");
        return r;
    }
    if (!r.ok) return r;
    outId = (uint8_t)id;
    outOpen = open;
    outDurationS = (dur > 0 && dur <= 0xFFFF) ? (uint16_t)dur : 0;
    return r;
}

// ── Fase 7b — validateGroupZones ─────────────────────────────────────────────

bool validateGroupZones(const HydraulicGroup &g, const ZoneTable &zones, char *err, size_t errCap)
{
    for (uint8_t i = 0; i < g.zoneCount && i < 8; i++) {
        uint8_t zid = g.zoneIds[i];
        const Zone *z = zones.byId(zid);
        if (!z) {
            snprintf(err, errCap, "zona %u inexistente", zid);
            return false;
        }
        if (g.bombaZoneId != 0 && zid == g.bombaZoneId) {
            snprintf(err, errCap, "bomba %u nao pode ser membro", zid);
            return false;
        }
    }
    if (g.bombaZoneId != 0 && !zones.byId(g.bombaZoneId)) {
        snprintf(err, errCap, "bomba %u inexistente", g.bombaZoneId);
        return false;
    }
    return true;
}

bool validateGroupRules(const HydraulicGroup &g, const HydraulicGroupTable &groups, const LevelControlTable &levels, char *err,
                        size_t errCap)
{
    constexpr uint16_t MAX_DELAY_S = 600;
    for (uint8_t i = 0; i < g.zoneCount && i < 8; i++)
        for (size_t k = 0; k < groups.count(); k++)
            if (groups.groupAt(k)->id != g.id && groups.groupAt(k)->bombaZoneId == g.zoneIds[i]) {
                snprintf(err, errCap, "zona %u é a bomba de outro grupo", g.zoneIds[i]);
                return false;
            }
    if (g.overlapS > MAX_DELAY_S || g.startAfterOpenS > MAX_DELAY_S || g.stopBeforeCloseS > MAX_DELAY_S) {
        snprintf(err, errCap, "tempos da bomba e da troca: até %u s", MAX_DELAY_S);
        return false;
    }
    if (g.bombaZoneId == 0)
        return true;
    if (g.transicao == 1) {
        snprintf(err, errCap, "com bomba, use abrir a próxima antes de fechar");
        return false;
    }
    if (g.maxStartsHour > HydraulicGroupEngine::MAX_STARTS_HOUR) {
        snprintf(err, errCap, "partidas por hora: até %u", HydraulicGroupEngine::MAX_STARTS_HOUR);
        return false;
    }
    if (groups.byZone(g.bombaZoneId)) {
        snprintf(err, errCap, "bomba %u é zona de um grupo", g.bombaZoneId);
        return false;
    }
    for (size_t k = 0; k < groups.count(); k++)
        if (groups.groupAt(k)->id != g.id && groups.groupAt(k)->bombaZoneId == g.bombaZoneId) {
            snprintf(err, errCap, "bomba %u já é de outro grupo", g.bombaZoneId);
            return false;
        }
    for (size_t k = 0; k < levels.count(); k++)
        if (levels.ruleAt(k)->targetZoneId == g.bombaZoneId) {
            snprintf(err, errCap, "bomba %u é usada no controle de nível", g.bombaZoneId);
            return false;
        }
    return true;
}

bool zoneInUse(uint8_t zoneId, const HydraulicGroupTable &groups, const LevelControlTable &levels, const ProgramScheduler &sched,
               const RemoteButtonTable &remotes, char *where, size_t cap)
{
    const HydraulicGroup *g = groups.byZone(zoneId);
    if (!g)
        g = groups.byPumpZone(zoneId);
    if (g) {
        snprintf(where, cap, "no grupo %s", g->name[0] ? g->name : "hidráulico");
        return true;
    }
    for (size_t i = 0; i < levels.count(); i++)
        if (levels.ruleAt(i) && levels.ruleAt(i)->targetZoneId == zoneId) {
            snprintf(where, cap, "no controle de nível");
            return true;
        }
    for (size_t i = 0; i < sched.count(); i++) {
        const Program *p = sched.programAt(i);
        for (uint8_t k = 0; p && k < p->stepCount && k < 8; k++)
            if (p->steps[k].zoneId == zoneId) {
                snprintf(where, cap, "no programa %u", p->id);
                return true;
            }
    }
    for (size_t i = 0; i < remotes.count(); i++)
        if (remotes.assocAt(i) && remotes.assocAt(i)->targetZoneId == zoneId) {
            snprintf(where, cap, "numa entrada de acionamento");
            return true;
        }
    return false;
}

bool zoneIsOnlyTarget(uint8_t zoneId, const InterlockTable &interlocks, const WeatherRuleTable &weather, char *where, size_t cap)
{
    for (size_t i = 0; i < interlocks.count(); i++) {
        const InterlockRule *r = interlocks.ruleAt(i);
        if (!r || r->tipo != IL_SENSOR || r->todas || r->zoneIds[0] == 0)
            continue;
        bool only = true;
        for (uint8_t z : r->zoneIds)
            only &= (z == 0 || z == zoneId);
        if (only) {
            snprintf(where, cap, "do intertravamento %s", r->mensagem[0] ? r->mensagem : "sem mensagem");
            return true;
        }
    }
    for (size_t i = 0; i < weather.count(); i++) {
        const WeatherRule *r = weather.ruleAt(i);
        if (!r || !r->coversZone(zoneId))
            continue;
        bool only = true;
        for (uint8_t z : r->zonaIds)
            only &= (z == 0 || z == zoneId);
        for (uint8_t g : r->grupoIds)
            only &= (g == 0);
        if (only) {
            snprintf(where, cap, "da regra de clima %s", r->nome);
            return true;
        }
    }
    return false;
}

// ── Fase 7b — groupStateLabel / buildGroups / buildGroupsStatus ───────────────

const char *groupStateLabel(uint8_t state)
{
    switch (state) {
    case 0: return "ocioso";              // IDLE
    case 1: return "abrindo";             // OPENING
    case 2: return "aguardando_partida";  // START_WAIT
    case 3: return "partindo_bomba";      // PUMP_WAIT_ACK
    case 4: return "rodando";             // RUNNING
    case 5:                               // X_OPEN_WAIT
    case 6:                               // X_OVERLAP
    case 7: return "transicao";           // X_CLOSE_WAIT
    case 8: return "parando_bomba";       // PUMP_OFF_WAIT
    case 9: return "drenando";            // DRAIN
    case 10: return "fechando";           // CLOSE_LAST_WAIT
    case 11: return "adiado";             // DEFERRED
    default: return "desconhecido";
    }
}

size_t buildGroups(const HydraulicGroupTable &tbl, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < tbl.count(); i++) {
        const HydraulicGroup *g = tbl.groupAt(i);
        if (!g) break;
        w.beginObject();
        w.keyNum("id", g->id);
        w.keyStr("nome", g->name);
        w.keyNum("bombaZoneId", g->bombaZoneId);
        w.key("zonas");
        w.beginArray();
        for (uint8_t z = 0; z < g->zoneCount && z < 8; z++) w.num(g->zoneIds[z]);
        w.endArray();
        w.keyNum("minOpen", g->minOpen);
        w.keyNum("maxOpen", g->maxOpen);
        w.keyNum("transicao", g->transicao);
        w.keyNum("overlapS", g->overlapS);
        w.keyNum("startAfterOpenS", g->startAfterOpenS);
        w.keyNum("stopBeforeCloseS", g->stopBeforeCloseS);
        w.keyNum("minRunMin", g->minRunMin);
        w.keyNum("maxStartsHour", g->maxStartsHour);
        w.endObject();
    }
    w.endArray();
    return w.done();
}

size_t buildGroupsStatus(const GroupStatusView *views, size_t n, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < n; i++) {
        const GroupStatusView &v = views[i];
        w.beginObject();
        w.keyNum("id", v.id);
        w.keyStr("nome", v.name ? v.name : "");
        w.keyStr("estado", groupStateLabel(v.state));
        w.keyBool("bomba", v.pump);
        w.keyNum("zonaCorrente", v.curZone);
        w.keyNum("abertas", v.openCount);
        w.endObject();
    }
    w.endArray();
    return w.done();
}

// ── Fase 8b — controle de nível (boia) ───────────────────────────────────────

size_t buildLevelControls(const LevelControlTable &tbl, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < tbl.count(); i++) {
        const LevelRule *r = tbl.ruleAt(i);
        if (!r)
            break;
        w.beginObject();
        w.keyNum("id", r->id);
        w.keyNum("sensorNode", r->sensorNode);
        w.keyNum("sensorIdx", r->sensorIdx);
        w.keyBool("ligaQuandoAtivo", r->ligaQuandoAtivo);
        w.keyNum("targetZoneId", r->targetZoneId);
        w.keyNum("minOnS", r->minOnS);
        w.keyNum("minOffS", r->minOffS);
        w.keyNum("staleTimeoutS", r->staleTimeoutS);
        w.keyStr("mensagem", r->mensagem);
        w.endObject();
    }
    w.endArray();
    return w.done();
}

size_t buildUsage(const ZoneTable &zones, const ZoneUsage &usage, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < ZoneTable::MAX; i++) {
        const Zone *z = zones.zoneAt(i);
        if (!z || !z->id)
            continue;
        const ZoneUse *known = usage.byId(z->id);
        const ZoneUse u = known ? *known : ZoneUse{};
        w.beginObject();
        w.keyNum("id", z->id);
        w.keyNum("totalS", u.totalS);
        w.keyNum("partidas", u.starts);
        w.keyNum("parcialS", u.partS);
        w.keyNum("parcialPartidas", u.partStarts);
        w.keyNum("desde", u.sinceSecs);
        w.key("dias");
        w.beginArray();
        for (uint32_t d : u.days)
            w.num(d);
        w.endArray();
        w.endObject();
    }
    w.endArray();
    return w.done();
}

ParseResult parseLevelUpsert(const char *json, size_t len, LevelRule &out)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = -1, node = 0, sidx = 0, target = 0;
    int64_t minOn = 30, minOff = 30, stale = 90;
    bool liga = true;
    char msg[24] = {0};

    if (!rd.getInt("id", id) || id < 0 || id > (int64_t)LevelControlTable::MAX)
        r.fail("id invalido (0..4)");
    rd.getInt("sensorNode", node);
    rd.getInt("sensorIdx", sidx);
    rd.getBool("ligaQuandoAtivo", liga); // aceita true/false JSON
    rd.getInt("targetZoneId", target);
    rd.getInt("minOnS", minOn);
    rd.getInt("minOffS", minOff);
    rd.getInt("staleTimeoutS", stale);
    rd.getText("mensagem", msg, sizeof(msg));

    if (sidx < 0 || sidx >= LEVEL_SOURCES)
        r.fail("sensorIdx invalido (0..7)");
    if (node == 0)
        r.fail("sensorNode ausente");
    if (target < 1 || target > 255)
        r.fail("targetZoneId ausente");
    if (!r.ok)
        return r;

    out = LevelRule{};
    out.id = (uint8_t)id;
    out.sensorNode = (uint32_t)node;
    out.sensorIdx = (uint8_t)sidx;
    out.ligaQuandoAtivo = liga;
    out.targetZoneId = (uint8_t)target;
    out.minOnS = (uint16_t)(minOn < 0 ? 0 : minOn);
    out.minOffS = (uint16_t)(minOff < 0 ? 0 : minOff);
    out.staleTimeoutS = (uint16_t)(stale <= 0 ? 90 : stale);
    snprintf(out.mensagem, sizeof(out.mensagem), "%s", msg);
    return r;
}

ParseResult parseLevelDelete(const char *json, size_t len, uint8_t &outId)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t id = 0;
    if (!rd.getInt("id", id) || id < 1 || id > (int64_t)LevelControlTable::MAX) {
        r.fail("id invalido (1..4)");
        return r;
    }
    outId = (uint8_t)id;
    return r;
}

// ── Fase 8d — site survey (§8.5) ─────────────────────────────────────────────

size_t buildSurvey(const SurveyPoint *pts, size_t n, uint32_t nowS, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < n; i++) {
        const SurveyPoint &p = pts[i];
        w.beginObject();
        w.keyNum("no", p.node);
        w.keyNum("role", p.role);
        w.keyNum("vbat", p.vbatCentiV);
        w.keyNum("fw", p.fwVersion);
        w.keyNum("lat", p.latE7);
        w.keyNum("lon", p.lonE7);
        w.keyBool("coord", p.hasCoord);
        w.keyNum("snr", p.snrQuarterDb);
        w.keyNum("rssi", p.rssiDbm);
        w.keyNum("idadeS", (int64_t)(nowS >= p.uptimeS ? nowS - p.uptimeS : 0));
        w.endObject();
    }
    w.endArray();
    return w.done();
}

ParseResult parseSurveyStart(const char *json, size_t len, SurveyStartReq &out)
{
    ParseResult pr;
    JsonReader rd(json, len);
    int64_t v = 0;
    if (rd.getInt("intervalS", v))
        out.intervalS = (uint16_t)(v < 1 ? 1 : (v > 3600 ? 3600 : v));
    if (rd.getInt("timeoutS", v))
        out.timeoutS = (uint16_t)(v < 1 ? 1 : (v > 3600 ? 3600 : v));
    int64_t lat = 0, lon = 0;
    bool hasLat = rd.getInt("lat", lat), hasLon = rd.getInt("lon", lon);
    if (hasLat && hasLon) {
        out.latE7 = (int32_t)lat;
        out.lonE7 = (int32_t)lon;
        out.hasCoord = true;
    }
    return pr;
}

// ── Sistema restore — import de tabelas de configuração (§5.5) ───────────────

namespace {

using IrrigationService::Slice;

// Copia o slice do elemento p/ buffer NUL-terminado (os parsers legados usam strstr/strchr
// sem respeitar o comprimento; sem isto podem ler além do elemento). Retorna false se não couber.
static bool sliceToBuf(Slice e, char *buf, size_t cap)
{
    if (e.n >= cap) return false;
    memcpy(buf, e.p, e.n);
    buf[e.n] = '\0';
    return true;
}

const char *const SECTION_KEYS[SEC_COUNT] = {"zonas",         "programas",     "intertravamentos", "grupos", "niveis",
                                             "remoteButtons", "nomesSensores", "regrasClima",      "clima",  "entradas"};

// Um addXxx por tabela: lê o elemento e o insere. false = inválido, id repetido ou tabela cheia.
bool addZone(ConfigTables &t, const char *e, size_t n)
{
    Zone z;
    return parseZoneUpsert(e, n, z).ok && !t.zones.byId(z.id) && t.zones.upsert(z);
}
bool addProgram(ConfigTables &t, const char *e, size_t n)
{
    Program p;
    if (!parseProgramUpsert(e, n, p).ok)
        return false;
    for (size_t i = 0; i < t.programs.count(); i++)
        if (t.programs.programAt(i)->id == p.id)
            return false;
    return t.programs.upsert(p);
}
bool addInterlock(ConfigTables &t, const char *e, size_t n)
{
    InterlockRule r;
    return parseInterlockUpsert(e, n, r).ok && !t.interlocks.byId(r.id) && t.interlocks.upsert(r);
}
bool addGroup(ConfigTables &t, const char *e, size_t n)
{
    HydraulicGroup g;
    return parseGroupUpsert(e, n, g).ok && !t.groups.byId(g.id) && t.groups.upsert(g);
}
bool addLevel(ConfigTables &t, const char *e, size_t n)
{
    LevelRule r;
    return parseLevelUpsert(e, n, r).ok && !t.levels.byId(r.id) && t.levels.upsert(r);
}
bool addRemote(ConfigTables &t, const char *e, size_t n)
{
    RemoteUpsertReq u;
    if (!parseRemoteUpsert(e, n, u) || !validateRemoteTriggers(u) || t.remotes.byId(u.id))
        return false;
    RemoteAssoc a;
    a.id = u.id;
    a.enabled = u.enabled;
    a.targetZoneId = u.targetZoneId;
    for (size_t i = 0; i < RemoteAssoc::MAX_TRIGGERS; i++)
        a.triggers[i] = u.triggers[i];
    return t.remotes.upsert(a);
}
bool addSensorName(ConfigTables &t, const char *e, size_t n)
{
    uint32_t node = 0;
    uint8_t idx = 0;
    char name[sizeof(SensorName::name)] = {0};
    return parseSensorName(e, n, node, idx, name, sizeof(name)).ok && !t.sensorNames.get(node, idx) &&
           t.sensorNames.set(node, idx, name);
}
bool addWeatherRule(ConfigTables &t, const char *e, size_t n)
{
    WeatherRuleParse p = parseWeatherRule(e, n);
    int64_t id = 0;
    if (!p.ok || !JsonReader(e, n).getInt("id", id) || id < 1 || id > 255 || t.weather.byId((uint8_t)id))
        return false;
    p.rule.id = (uint8_t)id;
    return t.weather.upsert(p.rule);
}

bool addWeatherConfig(ConfigTables &t, const char *e, size_t n)
{
    if (t.weatherCfg.ok)
        return false; // a seção tem um item só
    t.weatherCfg = parseWeatherConfig(e, n);
    return t.weatherCfg.ok;
}
struct InputModesCtx {
    InputConfigEntry &e;
    uint8_t n = 0;
    bool ok = true;
};
bool inputModeCb(void *v, Slice elem)
{
    auto *x = static_cast<InputModesCtx *>(v);
    x->ok =
        x->n < IrrigationSettings::MAX_DIGITAL_IN && elem.n == 1 && *elem.p >= '0' && *elem.p <= '0' + (int)InputMode::REPORT;
    if (x->ok)
        x->e.modes[x->n++] = (uint8_t)(*elem.p - '0');
    return x->ok;
}
bool addInputConfig(ConfigTables &t, const char *e, size_t n)
{
    InputConfigEntry x;
    InputModesCtx m{x};
    const Slice obj{e, n};
    Slice modes;
    int64_t node = 0, low = 0;
    if (!IrrigationService::jsonInt(obj, "node", node) || node < 1 || node > 0xFFFFFFFFLL ||
        !IrrigationService::jsonInt(obj, "invertidas", low) || low < 0 || low >= (1 << IrrigationSettings::MAX_DIGITAL_IN) ||
        !IrrigationService::jsonMember(e, n, "modos", modes) || !IrrigationService::jsonForEachArray(modes, &m, inputModeCb) ||
        !m.ok || m.n != IrrigationSettings::MAX_DIGITAL_IN)
        return false;
    x.node = (uint32_t)node;
    x.activeLow = (uint8_t)low;
    return t.inputs.add(x);
}

struct SectionCtx {
    ConfigTables &t;
    bool (*add)(ConfigTables &, const char *, size_t);
    uint8_t n = 0;
    bool ok = true;
};
bool sectionElemCb(void *v, Slice e)
{
    auto *x = static_cast<SectionCtx *>(v);
    char buf[1024];
    x->ok = sliceToBuf(e, buf, sizeof(buf)) && x->add(x->t, buf, e.n);
    if (x->ok)
        x->n++;
    return x->ok;
}

// Esvazia a tabela da seção. Programas saem um a um: a cópia do agendador guarda o último minuto avaliado, e sem
// ele um programa iniciado há pouco dispararia de novo.
void clearSection(ConfigTables &t, BackupSection s)
{
    switch (s) {
    case SEC_ZONAS:
        while (const Zone *z = t.zones.zoneAt(0))
            t.zones.removeById(z->id);
        break;
    case SEC_PROGRAMAS:
        while (const Program *p = t.programs.programAt(0))
            t.programs.removeById(p->id);
        break;
    case SEC_INTERTRAVAMENTOS:
        while (const InterlockRule *r = t.interlocks.ruleAt(0))
            t.interlocks.removeById(r->id);
        break;
    case SEC_GRUPOS:
        while (const HydraulicGroup *g = t.groups.groupAt(0))
            t.groups.removeById(g->id);
        break;
    case SEC_NIVEIS:
        while (const LevelRule *r = t.levels.ruleAt(0))
            t.levels.removeById(r->id);
        break;
    case SEC_REMOTE_BUTTONS:
        while (const RemoteAssoc *a = t.remotes.assocAt(0))
            t.remotes.removeById(a->id);
        break;
    case SEC_NOMES_SENSORES:
        while (const SensorName *n = t.sensorNames.nameAt(0))
            t.sensorNames.removeNode(n->node);
        break;
    case SEC_REGRAS_CLIMA:
        while (const WeatherRule *r = t.weather.ruleAt(0))
            t.weather.removeById(r->id);
        break;
    case SEC_CLIMA:
        t.weatherCfg = WeatherConfigParse{};
        break;
    case SEC_ENTRADAS:
        t.inputs.n = 0;
        break;
    default:
        break;
    }
}

// Callback de envelopeForEachClient: captura apenas o primeiro client e para.
struct FirstClientCtx { Slice *dst; };
bool firstClientCb(void *c, Slice cl)
{
    auto *ctx = static_cast<FirstClientCtx *>(c);
    *ctx->dst = cl;
    return false; // para após o 1º
}

} // anonymous namespace

// Uma seção mantida refere-se às zonas atuais: se o arquivo mudar a saída da zona, a regra acionaria outra coisa.
static bool zoneStillValid(const ZoneTable &cur, const ZoneTable &next, uint8_t id, bool keptSection)
{
    const Zone *z = next.byId(id), *old = cur.byId(id);
    if (!z || !keptSection)
        return z != nullptr;
    return old && old->node == z->node && old->tipo == z->tipo && old->index == z->index;
}

// Referências cruzadas do conjunto final. Alvos órfãos de intertravamento e clima (versões antigas deixavam o id
// da zona excluída) são retirados; nas outras tabelas a referência inválida recusa o arquivo.
static bool checkReferences(const ZoneTable &cur, ConfigTables &t, uint16_t kept, char *err, size_t errCap)
{
    auto isKept = [&](BackupSection s) { return ((kept >> s) & 1u) != 0; };
    auto valid = [&](BackupSection s, uint8_t zoneId, const char *who, unsigned id) {
        if (zoneStillValid(cur, t.zones, zoneId, isKept(s)))
            return true;
        if (isKept(s))
            snprintf(err, errCap, "o arquivo muda a zona %u, usada %s %u: exclua-o antes", zoneId, who, id);
        else
            snprintf(err, errCap, "zona %u, usada %s %u, não existe", zoneId, who, id);
        return false;
    };
    for (size_t i = 0; i < t.programs.count(); i++) {
        const Program *p = t.programs.programAt(i);
        for (uint8_t k = 0; k < p->stepCount; k++)
            if (!valid(SEC_PROGRAMAS, p->steps[k].zoneId, "no programa", p->id))
                return false;
    }
    for (size_t i = 0; i < t.groups.count(); i++) {
        const HydraulicGroup *g = t.groups.groupAt(i);
        for (uint8_t k = 0; k < g->zoneCount; k++)
            if (!valid(SEC_GRUPOS, g->zoneIds[k], "no grupo", g->id))
                return false;
        if (g->bombaZoneId != 0 && !valid(SEC_GRUPOS, g->bombaZoneId, "no grupo", g->id))
            return false;
        if (!validateGroupZones(*g, t.zones, err, errCap))
            return false;
    }
    for (size_t i = 0; i < t.levels.count(); i++)
        if (!valid(SEC_NIVEIS, t.levels.ruleAt(i)->targetZoneId, "no controle de nível", t.levels.ruleAt(i)->id))
            return false;
    for (size_t i = 0; i < t.remotes.count(); i++)
        if (!valid(SEC_REMOTE_BUTTONS, t.remotes.assocAt(i)->targetZoneId, "no acionamento", t.remotes.assocAt(i)->id))
            return false;

    const ZoneTable &known = isKept(SEC_INTERTRAVAMENTOS) ? cur : t.zones;
    t.interlocks.retainZones([&](uint8_t z) { return known.byId(z) != nullptr; });
    for (size_t i = 0; i < t.interlocks.count(); i++)
        for (uint8_t z : t.interlocks.ruleAt(i)->zoneIds)
            if (z != 0 && !valid(SEC_INTERTRAVAMENTOS, z, "no intertravamento", t.interlocks.ruleAt(i)->id))
                return false;
    t.weather.retainTargets([&](uint8_t z) { return zoneStillValid(cur, t.zones, z, isKept(SEC_REGRAS_CLIMA)); },
                            [&](uint8_t g) { return t.groups.byId(g) != nullptr; });
    return true;
}

bool InputConfigTable::add(const InputConfigEntry &x)
{
    for (uint8_t i = 0; i < n; i++)
        if (e[i].node == x.node)
            return false;
    if (n >= MAX)
        return false;
    e[n++] = x;
    return true;
}

bool importBackupTables(const char *json, size_t len, ConfigTables &t, ImportCounts &out, char *err, size_t errCap)
{
    out = ImportCounts{};
    if (!IrrigationService::jsonComplete(json, len)) {
        snprintf(err, errCap, "arquivo incompleto ou corrompido");
        return false;
    }
    if (!IrrigationService::validateEnvelope(json, len, err, errCap))
        return false;

    // Obtém o primeiro client do envelope.
    Slice client{};
    FirstClientCtx fcc{&client};
    IrrigationService::envelopeForEachClient(json, len, &fcc, firstClientCb);
    Slice config{};
    if (!client.p || !IrrigationService::jsonMember(client.p, client.n, "config", config)) {
        snprintf(err, errCap, "o arquivo não traz a configuração do gateway");
        return false;
    }

    std::unique_ptr<ZoneTable> cur(new (std::nothrow) ZoneTable(t.zones));
    if (!cur) {
        snprintf(err, errCap, "sem memória: tente de novo");
        return false;
    }
    static bool (*const ADD[SEC_COUNT])(ConfigTables &, const char *,
                                        size_t) = {addZone,   addProgram,    addInterlock,   addGroup,         addLevel,
                                                   addRemote, addSensorName, addWeatherRule, addWeatherConfig, addInputConfig};
    for (uint8_t s = 0; s < SEC_COUNT; s++) {
        Slice arr;
        if (!IrrigationService::jsonMember(config.p, config.n, SECTION_KEYS[s], arr)) {
            out.kept |= (uint16_t)(1u << s);
            continue;
        }
        clearSection(t, (BackupSection)s);
        SectionCtx ctx{t, ADD[s]};
        if (!IrrigationService::jsonForEachArray(arr, &ctx, sectionElemCb)) {
            snprintf(err, errCap, "%s: não é uma lista", SECTION_KEYS[s]);
            return false;
        }
        if (!ctx.ok) {
            snprintf(err, errCap, "%s: item %u inválido, repetido ou além do limite", SECTION_KEYS[s], ctx.n + 1u);
            return false;
        }
        out.n[s] = ctx.n;
    }
    if (!checkReferences(*cur, t, out.kept, err, errCap))
        return false;
    if (!((out.kept >> SEC_REGRAS_CLIMA) & 1u))
        out.n[SEC_REGRAS_CLIMA] = (uint8_t)t.weather.count(); // sem as que ficaram sem alvo
    return true;
}

size_t buildImportResult(const ImportCounts &c, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginObject();
    w.keyBool("ok", true);
    for (uint8_t s = 0; s < SEC_COUNT; s++)
        w.keyNum(SECTION_KEYS[s], c.n[s]);
    w.key("mantidos");
    w.beginArray();
    for (uint8_t s = 0; s < SEC_COUNT; s++)
        if ((c.kept >> s) & 1u)
            w.str(SECTION_KEYS[s]);
    w.endArray();
    w.endObject();
    return w.done();
}

size_t buildSensorNames(const SensorNameTable &tbl, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; const SensorName *s = tbl.nameAt(i); i++) {
        w.beginObject();
        w.keyNum("node", (int64_t)s->node);
        w.keyNum("sensor", s->sensorIdx);
        w.keyStr("nome", s->name);
        w.endObject();
    }
    w.endArray();
    return w.done();
}

// ── Supressão meteorológica — builders e parsers (fase 11) ───────────────────

// Serializa um decimal com 1 casa fracionária (ex.: -235 → "-23.5").
// Usado para converter latE7/lonE7 divididos por 1e6 em graus com 1 decimal.
// Nota: para lat/lon já em E7 precisamos dividir por 1e7; mas como JsonWriter
// só emite int64, emitimos a representação textual via raw().
static void fmtE7ToDecimal(char *out, size_t cap, int32_t e7)
{
    // ex.: e7=-235000000 → "-23.5000000"
    // Emitimos com 4 casas (precisão suficiente para UI; task 13 usa o valor).
    // O sinal sai à parte: entre -1 e 0 a parte inteira é 0 e perderia o "-".
    const uint32_t mag = e7 < 0 ? 0u - (uint32_t)e7 : (uint32_t)e7;
    snprintf(out, cap, "%s%u.%07u", e7 < 0 ? "-" : "", (unsigned)(mag / 10000000u), (unsigned)(mag % 10000000u));
}

size_t buildWeatherStatus(const WeatherStatusCtx &ctx, char *buf, size_t cap)
{
    if (!ctx.cfg || !ctx.cache || !ctx.rules) return 0;
    const WeatherCache &c = *ctx.cache;
    const WeatherConfig &cfg = *ctx.cfg;
    bool fresh = WeatherEngine::cacheFresh(c, ctx.nowEpoch, cfg.staleTtlH);

    JsonWriter w(buf, cap);
    w.beginObject();
    w.keyBool("enabled", cfg.enabled != 0);
    // lat/lon: emite como número decimal (raw) para não quebrar JS parseFloat
    { char t[20]; fmtE7ToDecimal(t, sizeof(t), cfg.latE7); w.key("lat"); w.raw(t); }
    { char t[20]; fmtE7ToDecimal(t, sizeof(t), cfg.lonE7); w.key("lon"); w.raw(t); }
    w.keyNum("updatedEpoch", (int64_t)c.fetchEpoch);
    w.keyBool("isMock", c.isMock);
    w.keyBool("staUp", ctx.staUp);
    w.keyStr("location", ctx.location ? ctx.location : "");
    // metrics — espelha card do mockup
    w.key("metrics");
    w.beginObject();
    w.keyNum("chuvaPrevista12hCenti", c.chuvaPrevista12hCenti);
    w.keyNum("probChuva", c.probChuvaPct);
    w.keyNum("chuvaAcum24hCenti", c.chuvaAcum24hCenti);
    w.keyNum("umidadeSolo", c.umidadeSoloPct);
    w.keyNum("tempMinCenti", c.tempMinCenti);
    w.keyNum("tempMaxCenti", c.tempMaxCenti);
    w.keyNum("ventoRajadaCenti", c.ventoRajadaCenti);
    w.keyNum("et0Centi", c.et0Centi);
    w.keyNum("tempAtualCenti", c.tempAtualCenti);
    w.keyNum("umidadeRel", c.umidadeRelPct);
    w.endObject();
    // regras — inclui veredito ao vivo para o badge "Suprimindo"
    bool anySup = false;
    w.key("rules");
    w.beginArray();
    for (size_t i = 0; i < ctx.rules->count(); i++) {
        const WeatherRule *r = ctx.rules->ruleAt(i);
        if (!r) break;
        bool trig = WeatherEngine::ruleTriggered(*r, c, ctx.nowEpoch, cfg.staleTtlH);
        if (trig) anySup = true;
        w.beginObject();
        w.keyNum("id", r->id);
        w.keyStr("nome", r->nome);
        w.keyBool("enabled", r->enabled != 0);
        w.keyNum("limiarMmCenti", r->limiarMmCenti);
        w.keyNum("limiarPct", r->limiarPct);
        w.keyStr("mensagem", r->mensagem);
        w.key("zonaIds");
        w.beginArray();
        for (uint8_t z : r->zonaIds) if (z) w.num(z);
        w.endArray();
        w.key("grupoIds");
        w.beginArray();
        for (uint8_t g : r->grupoIds) if (g) w.num(g);
        w.endArray();
        w.keyBool("triggered", trig);
        w.keyBool("fresh", fresh);
        w.keyNum("chuvaAtualCenti", c.chuvaPrevista12hCenti);
        w.keyNum("probAtual", c.probChuvaPct);
        w.endObject();
    }
    w.endArray();
    w.keyBool("anySuppressed", anySup);
    w.endObject();
    return w.done();
}

size_t buildWeatherConfig(const WeatherConfig &cfg, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    char t[20];
    w.beginArray();
    w.beginObject();
    // Ligado sem localização (versões antigas deixavam) não consulta nada, e o import recusaria o arquivo por isso.
    w.keyBool("enabled", cfg.enabled && (cfg.latE7 || cfg.lonE7));
    fmtE7ToDecimal(t, sizeof(t), cfg.latE7);
    w.key("lat");
    w.raw(t);
    fmtE7ToDecimal(t, sizeof(t), cfg.lonE7);
    w.key("lon");
    w.raw(t);
    w.endObject();
    w.endArray();
    return w.done();
}

size_t buildInputConfigs(const InputConfigTable &tbl, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (uint8_t i = 0; i < tbl.n; i++) {
        const InputConfigEntry &x = tbl.e[i];
        w.beginObject();
        w.keyNum("node", (int64_t)x.node);
        w.key("modos");
        w.beginArray();
        for (uint8_t m : x.modes)
            w.num(m);
        w.endArray();
        w.keyNum("invertidas", x.activeLow);
        w.endObject();
    }
    w.endArray();
    return w.done();
}

size_t buildWeatherRules(const WeatherRuleTable &tbl, char *buf, size_t cap)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; const WeatherRule *r = tbl.ruleAt(i); i++) {
        char mm[12];
        snprintf(mm, sizeof(mm), "%u.%02u", r->limiarMmCenti / 100u, r->limiarMmCenti % 100u);
        w.beginObject();
        w.keyNum("id", r->id);
        w.keyStr("nome", r->nome);
        w.keyBool("enabled", r->enabled != 0);
        w.key("limiarMm");
        w.raw(mm);
        w.keyNum("limiarPct", r->limiarPct);
        w.keyStr("mensagem", r->mensagem);
        w.key("zonaIds");
        w.beginArray();
        for (uint8_t z : r->zonaIds)
            if (z)
                w.num(z);
        w.endArray();
        w.key("grupoIds");
        w.beginArray();
        for (uint8_t g : r->grupoIds)
            if (g)
                w.num(g);
        w.endArray();
        w.endObject();
    }
    w.endArray();
    return w.done();
}

// Scanner local de número decimal (positivo ou negativo) sem usar strtod.
// Retorna true e define *out (em centi: valor×100 arredondado) se encontrou
// o valor da chave key no JSON plano body[0..n).
// Suporta: inteiros (ex.: 3) e decimais (ex.: 3.5, -23.5000000).
static bool scanDecimalCenti(const char *body, size_t n, const char *key, int32_t &out)
{
    // Reutiliza JsonReader::findValue indiretamente: monta o padrão "key":
    char pat[48];
    int pn = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (pn <= 0) return false;
    size_t patLen = (size_t)pn;
    const char *end = body + n;
    const char *p = body;
    while (p + patLen <= end) {
        if (memcmp(p, pat, patLen) != 0) { p++; continue; }
        const char *q = p + patLen;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q >= end || *q != ':') { p = q; continue; }
        q++;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q >= end) return false;
        // lê sinal
        bool neg = false;
        if (*q == '-') { neg = true; q++; }
        else if (*q == '+') { q++; }
        // parte inteira
        int64_t intPart = 0;
        bool anyDigit = false;
        while (q < end && *q >= '0' && *q <= '9') { intPart = intPart * 10 + (*q - '0'); q++; anyDigit = true; }
        if (!anyDigit) return false;
        // parte fracionária (até 2 dígitos para centi)
        int64_t fracCenti = 0;
        if (q < end && *q == '.') {
            q++;
            int places = 0;
            while (q < end && *q >= '0' && *q <= '9' && places < 2) {
                fracCenti = fracCenti * 10 + (*q - '0');
                q++; places++;
            }
            // se só 1 dígito decimal, multiplicar por 10 (ex.: ".5" → 50 centésimos)
            if (places == 1) fracCenti *= 10;
            // ignorar dígitos extras além da 2ª casa
            while (q < end && *q >= '0' && *q <= '9') q++;
        }
        if (intPart > 655) { // teto do uint16_t de destino
            intPart = 655;
            fracCenti = 35;
        }
        int64_t centi = intPart * 100 + fracCenti;
        out = (int32_t)(neg ? -centi : centi);
        return true;
    }
    return false;
}

// Scanner de número decimal para E7 (para lat/lon).
static bool scanDecimalE7(const char *body, size_t n, const char *key, int32_t &out)
{
    char pat[48];
    int pn = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (pn <= 0) return false;
    size_t patLen = (size_t)pn;
    const char *end = body + n;
    const char *p = body;
    while (p + patLen <= end) {
        if (memcmp(p, pat, patLen) != 0) { p++; continue; }
        const char *q = p + patLen;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q >= end || *q != ':') { p = q; continue; }
        q++;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q >= end) return false;
        bool neg = false;
        if (*q == '-') { neg = true; q++; }
        else if (*q == '+') { q++; }
        int64_t intPart = 0;
        bool anyDigit = false;
        while (q < end && *q >= '0' && *q <= '9') { intPart = intPart * 10 + (*q - '0'); q++; anyDigit = true; }
        if (!anyDigit) return false;
        // parte fracionária (até 7 dígitos para E7)
        int64_t fracE7 = 0;
        int fracPlaces = 0;
        if (q < end && *q == '.') {
            q++;
            while (q < end && *q >= '0' && *q <= '9' && fracPlaces < 7) {
                fracE7 = fracE7 * 10 + (*q - '0');
                q++; fracPlaces++;
            }
            // preenche zeros à direita até 7 casas
            while (fracPlaces < 7) { fracE7 *= 10; fracPlaces++; }
            // ignora dígitos extras
            while (q < end && *q >= '0' && *q <= '9') q++;
        } else {
            fracE7 = 0;
        }
        if (intPart > 200)
            intPart = 200; // fora de qualquer faixa válida: não pode dar a volta no int32
        int64_t e7 = intPart * 10000000LL + fracE7;
        // arredondamento: ½ ULP
        out = (int32_t)(neg ? -e7 : e7);
        return true;
    }
    return false;
}

// Scanner de array de inteiros (uint8). Localiza "key":[ e extrai os números.
// Reutiliza a mesma técnica de parseInterlockUpsert / parseGroupUpsert.
static uint8_t scanUint8Array(const char *body, size_t n, const char *key,
                              uint8_t *out, uint8_t cap)
{
    char keyStr[48];
    snprintf(keyStr, sizeof(keyStr), "\"%s\"", key);
    const char *sp = strstr(body, keyStr);
    if (!sp) return 0;
    // acha '[' após a chave (pode ser "key": [)
    const char *arr = strchr(sp + strlen(keyStr), '[');
    if (!arr || arr >= body + n) return 0;
    const char *arrEnd = strchr(arr, ']');
    if (!arrEnd || arrEnd >= body + n) return 0;
    uint8_t count = 0;
    const char *o = arr + 1;
    while (o < arrEnd && count < cap) {
        while (o < arrEnd && (*o < '0' || *o > '9')) o++;
        if (o >= arrEnd) break;
        char tok[8]; size_t ti = 0; const char *p2 = o; bool anyD = false;
        while (p2 < arrEnd && *p2 >= '0' && *p2 <= '9' && ti + 1 < sizeof(tok)) {
            tok[ti++] = *p2++; anyD = true;
        }
        if (anyD) {
            tok[ti] = '\0';
            char *tend = nullptr;
            long long zid = strtoll(tok, &tend, 10);
            if (tend != tok && zid > 0) out[count++] = (uint8_t)zid;
        }
        o = p2;
        while (o < arrEnd && *o != ',') o++;
        if (o < arrEnd) o++;
    }
    return count;
}

WeatherRuleParse parseWeatherRule(const char *body, size_t n)
{
    WeatherRuleParse result;
    if (!body || n == 0) { result.err = "corpo vazio"; return result; }

    JsonReader rd(body, n);

    // nome (obrigatório, não-vazio)
    char nome[WeatherRule::NOME_LEN] = {0};
    if (!rd.getText("nome", nome, sizeof(nome)) || nome[0] == '\0') {
        result.err = "nome vazio/ausente";
        return result;
    }

    // limiarMm (decimal → centi-mm)
    int32_t limiarMmCenti = 0;
    if (!scanDecimalCenti(body, n, "limiarMm", limiarMmCenti)) {
        result.err = "limiarMm ausente/invalido";
        return result;
    }

    // limiarPct (inteiro)
    int64_t limiarPct = 0;
    rd.getInt("limiarPct", limiarPct);

    // enabled (opcional, default true)
    bool enabled = true;
    rd.getBool("enabled", enabled);

    // mensagem (opcional)
    char mensagem[WeatherRule::MSG_LEN] = {0};
    rd.getText("mensagem", mensagem, sizeof(mensagem));

    // zonaIds e grupoIds (arrays de uint8)
    uint8_t zonaIds[WeatherRule::MAX_ZONE_TARGETS] = {0};
    uint8_t grupoIds[WeatherRule::MAX_GROUP_TARGETS] = {0};
    uint8_t zCount = scanUint8Array(body, n, "zonaIds", zonaIds, WeatherRule::MAX_ZONE_TARGETS);
    uint8_t gCount = scanUint8Array(body, n, "grupoIds", grupoIds, WeatherRule::MAX_GROUP_TARGETS);

    // validação: precisa de ao menos um alvo
    if (zCount == 0 && gCount == 0) {
        result.err = "pelo menos uma zona ou grupo obrigatorio";
        return result;
    }

    // preenche a regra
    WeatherRule &r = result.rule;
    r = WeatherRule{};
    strncpy(r.nome, nome, WeatherRule::NOME_LEN - 1);
    strncpy(r.mensagem, mensagem, WeatherRule::MSG_LEN - 1);
    r.limiarMmCenti = (uint16_t)(limiarMmCenti < 0 ? 0 : limiarMmCenti);
    r.limiarPct = (uint8_t)(limiarPct < 0 ? 0 : (limiarPct > 100 ? 100 : limiarPct));
    r.enabled = enabled ? 1 : 0;
    for (uint8_t i = 0; i < WeatherRule::MAX_ZONE_TARGETS; i++)
        r.zonaIds[i] = i < zCount ? zonaIds[i] : 0;
    for (uint8_t i = 0; i < WeatherRule::MAX_GROUP_TARGETS; i++)
        r.grupoIds[i] = i < gCount ? grupoIds[i] : 0;

    result.ok = true;
    return result;
}

WeatherConfigParse parseWeatherConfig(const char *body, size_t n)
{
    WeatherConfigParse result;
    if (!body || n == 0) { result.err = "corpo vazio"; return result; }

    JsonReader rd(body, n);

    // enabled (bool)
    bool enabled = false;
    bool hasEnabled = rd.getBool("enabled", enabled);
    if (!hasEnabled) {
        // tenta como inteiro (ex.: "enabled":1)
        int64_t en = 0;
        if (rd.getInt("enabled", en)) { enabled = (en != 0); hasEnabled = true; }
    }

    if (!hasEnabled) {
        result.err = "enabled ausente";
        return result;
    }

    // lat e lon (decimais → E7)
    int32_t latE7 = 0, lonE7 = 0;
    bool hasLat = scanDecimalE7(body, n, "lat", latE7);
    bool hasLon = scanDecimalE7(body, n, "lon", lonE7);

    if (!hasLat || !hasLon) {
        result.err = "lat/lon ausentes";
        return result;
    }

    // validação de faixa
    if (latE7 < -900000000 || latE7 > 900000000) {
        result.err = "lat fora de -90..90";
        return result;
    }
    if (lonE7 < -1800000000 || lonE7 > 1800000000) {
        result.err = "lon fora de -180..180";
        return result;
    }
    if (enabled && latE7 == 0 && lonE7 == 0) {
        result.err = "informe a localização";
        return result;
    }

    result.enabled = enabled ? 1 : 0;
    result.latE7 = latE7;
    result.lonE7 = lonE7;
    result.ok = true;
    return result;
}

// ── Modo Remoto — parsers e builders ─────────────────────────────────────────

bool parseRemoteUpsert(const char *json, size_t n, RemoteUpsertReq &out)
{
    if (!json || n == 0) return false;
    JsonReader rd(json, n);
    int64_t id = -1, target = 0;
    bool enabled = true;

    rd.getInt("id", id);
    rd.getBool("enabled", enabled);
    if (!rd.getInt("targetZoneId", target) || target < 1 || target > 255) return false;

    // Localiza array "triggers" — mesma técnica de parseGroupUpsert/parseProgramUpsert
    const char *sp = strstr(json, "\"triggers\"");
    const char *arr = sp ? strchr(sp, '[') : nullptr;
    const char *arrEnd = arr ? strchr(arr, ']') : nullptr;
    if (!arr || !arrEnd) return false;

    RemoteUpsertReq req{};
    req.id = (uint8_t)(id < 0 ? 0 : id);
    req.enabled = enabled ? 1 : 0;
    req.targetZoneId = (uint8_t)target;
    uint8_t count = 0;

    const char *o = arr;
    while ((o = strchr(o, '{')) != nullptr && o < arrEnd) {
        const char *oEnd = strchr(o, '}');
        if (!oEnd || oEnd > arrEnd) break;
        if (count >= 4) break; // guard: at most 4 triggers
        JsonReader sr(o, (size_t)(oEnd - o + 1));
        int64_t node = 0, inputIdx = -1, ledSlot = 255;
        if (!sr.getInt("node", node) || node == 0) { o = oEnd + 1; continue; }
        if (!sr.getInt("inputIdx", inputIdx)) { o = oEnd + 1; continue; }
        sr.getInt("ledSlot", ledSlot); // opcional; default 255
        req.triggers[count].node = (uint32_t)node;
        req.triggers[count].inputIdx = (uint8_t)inputIdx;
        req.triggers[count].ledSlot = (uint8_t)(ledSlot < 0 || ledSlot > 255 ? 255 : ledSlot);
        count++;
        o = oEnd + 1;
    }

    if (count == 0) return false;
    req.triggerCount = count;
    out = req;
    return true;
}

bool parseRemoteDelete(const char *json, size_t n, uint8_t &idOut)
{
    if (!json || n == 0) return false;
    JsonReader rd(json, n);
    int64_t id = 0;
    if (!rd.getInt("id", id) || id < 1 || id > 255) return false;
    idOut = (uint8_t)id;
    return true;
}

bool parseRemoteCommand(const char *json, size_t n, uint8_t &targetZoneIdOut)
{
    if (!json || n == 0) return false;
    JsonReader rd(json, n);
    int64_t zid = 0;
    if (!rd.getInt("targetZoneId", zid) || zid < 1 || zid > 255) return false;
    targetZoneIdOut = (uint8_t)zid;
    return true;
}

bool validateRemoteTriggers(const RemoteUpsertReq &u)
{
    if (u.targetZoneId == 0) return false;
    if (u.triggerCount < 1) return false;
    for (uint8_t i = 0; i < u.triggerCount && i < 4; i++) {
        if (u.triggers[i].inputIdx >= 4) return false;
        uint8_t ls = u.triggers[i].ledSlot;
        if (ls != 0 && ls != 1 && ls != 255) return false;
    }
    // O(n²) sobre ≤4: sem nó duplicado
    for (uint8_t i = 0; i < u.triggerCount && i < 4; i++) {
        for (uint8_t j = (uint8_t)(i + 1); j < u.triggerCount && j < 4; j++) {
            if (u.triggers[i].node == u.triggers[j].node) return false;
        }
    }
    return true;
}

size_t buildRemote(char *buf, size_t cap, const RemoteButtonTable &t, const ZoneTable &zones)
{
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < t.count(); i++) {
        const RemoteAssoc *a = t.assocAt(i);
        if (!a) break;
        const Zone *z = zones.byId(a->targetZoneId);
        w.beginObject();
        w.keyNum("id", a->id);
        w.keyBool("enabled", a->enabled != 0);
        w.keyNum("targetZoneId", a->targetZoneId);
        w.keyStr("zoneName", z ? z->name : "");
        w.key("triggers");
        w.beginArray();
        for (uint8_t k = 0; k < RemoteAssoc::MAX_TRIGGERS; k++) {
            const RemoteTriggerRef &tr = a->triggers[k];
            if (tr.node == 0) continue;
            w.beginObject();
            w.keyNum("node", (int64_t)(uint32_t)tr.node);
            w.keyNum("inputIdx", tr.inputIdx);
            w.keyNum("ledSlot", tr.ledSlot);
            w.endObject();
        }
        w.endArray();
        w.endObject();
    }
    w.endArray();
    return w.done();
}

size_t buildRemoteStatus(char *buf, size_t cap, const RemoteButtonTable &t, const ZoneTable &zones,
                         const bool *zoneOpenById)
{
    bool seen[256] = {false};
    JsonWriter w(buf, cap);
    w.beginArray();
    for (size_t i = 0; i < t.count(); i++) {
        const RemoteAssoc *a = t.assocAt(i);
        if (!a) break;
        uint8_t zid = a->targetZoneId;
        if (zid == 0 || seen[zid]) continue;
        seen[zid] = true;
        const Zone *z = zones.byId(zid);
        bool on = zoneOpenById ? zoneOpenById[zid] : false;
        w.beginObject();
        w.keyNum("targetZoneId", zid);
        w.keyStr("name", z ? z->name : "");
        w.keyBool("on", on);
        // Triggers combinados de todas as associações que apontam para esta saída
        w.key("triggers");
        w.beginArray();
        for (size_t j = 0; j < t.count(); j++) {
            const RemoteAssoc *b = t.assocAt(j);
            if (!b || b->targetZoneId != zid) continue;
            for (uint8_t k = 0; k < RemoteAssoc::MAX_TRIGGERS; k++) {
                const RemoteTriggerRef &tr = b->triggers[k];
                if (tr.node == 0) continue;
                w.beginObject();
                w.keyNum("node", (int64_t)(uint32_t)tr.node);
                w.keyNum("inputIdx", tr.inputIdx);
                w.keyNum("ledSlot", tr.ledSlot);
                w.endObject();
            }
        }
        w.endArray();
        w.endObject();
    }
    w.endArray();
    return w.done();
}

// ── UI-Task 2 — upsert/delete de entrada de acionamento ──────────────────────

ParseResult parseAcionamentoEntrada(const char *json, size_t len, AcionamentoEntradaReq &out)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t node = 0, idx = -1, mode = -1, targetZoneId = 0;
    bool invertido = false;
    if (!rd.getInt("node", node) || node == 0) r.fail("node ausente/zero");
    if (!rd.getInt("i", idx) || idx < 0 || idx > 3) r.fail("i fora de 0..3");
    if (!rd.getInt("mode", mode) || mode < 0 || mode > 5) r.fail("mode fora de 0..5");
    rd.getBool("invertido", invertido);
    rd.getInt("targetZoneId", targetZoneId);
    if (targetZoneId < 0 || targetZoneId > 255) r.fail("targetZoneId invalido");
    if (!r.ok) return r;
    out.node = (uint32_t)node;
    out.i = (uint8_t)idx;
    out.mode = (uint8_t)mode;
    out.invertido = invertido;
    out.targetZoneId = (uint8_t)targetZoneId;
    return r;
}

ParseResult parseAcionamentoEntradaDelete(const char *json, size_t len, uint32_t &outNode, uint8_t &outI)
{
    ParseResult r;
    JsonReader rd(json, len);
    int64_t node = 0, idx = -1;
    if (!rd.getInt("node", node) || node == 0) r.fail("node ausente/zero");
    if (!rd.getInt("i", idx) || idx < 0 || idx > 3) r.fail("i fora de 0..3");
    if (!r.ok) return r;
    outNode = (uint32_t)node;
    outI = (uint8_t)idx;
    return r;
}

// ── UI-Task 1 — grid de acionamento (fonte de acionamento por nó) ─────────────

// Emite o array "inputs" de um nó, a partir de inputCount entradas com os modos/polaridade
// fornecidos. liveActive != nullptr => usa para o nó local; nullptr => usa false (estações).
static void emitInputsArray(JsonWriter &w, uint32_t node, uint8_t inputCount, const uint8_t *modes,
                            uint8_t activeLowMask, const bool *liveActive, uint8_t known, uint8_t reported,
                            const RemoteButtonTable &remoteButtons, const ZoneTable &zones)
{
    const RemoteAssoc *found[RemoteButtonTable::MAX];
    w.key("inputs");
    w.beginArray();
    for (uint8_t i = 0; i < inputCount && i < IrrigationSettings::MAX_DIGITAL_IN; i++) {
        uint8_t mode = modes[i];
        bool invertido = (activeLowMask >> i) & 1;
        const bool live = liveActive || ((known >> i) & 1);
        bool active = liveActive ? liveActive[i] : live && ((reported >> i) & 1);
        // Zona-alvo: primeira associação cujo gatilho bate (node, i)
        size_t nf = remoteButtons.findByTrigger(node, i, found, RemoteButtonTable::MAX);
        uint8_t targetZoneId = (nf > 0) ? found[0]->targetZoneId : 0;
        const Zone *z = (targetZoneId != 0) ? zones.byId(targetZoneId) : nullptr;
        // driving = entrada habilitada e ativa (pressionada/assertida)
        bool driving = mode != (uint8_t)InputMode::OFF && mode != (uint8_t)InputMode::REPORT && active;
        w.beginObject();
        w.keyNum("i", i);
        w.keyNum("mode", mode);
        w.keyBool("invertido", invertido);
        w.keyBool("live", live); // false = a estação não informa o estado desta entrada
        w.keyBool("active", active);
        w.keyNum("targetZoneId", targetZoneId);
        w.keyStr("zoneName", z ? z->name : "");
        w.keyBool("driving", driving);
        w.endObject();
    }
    w.endArray();
}

size_t buildAcionamento(char *buf, size_t cap, uint32_t selfNode, const char *selfName, const ZoneTable &zones,
                        const RemoteButtonTable &remoteButtons, const IrrigationSettings &settings,
                        const StationRegistry &stations, const StationTelemetryCache &telemetry,
                        const bool liveActive[IrrigationSettings::MAX_DIGITAL_IN])
{
    JsonWriter w(buf, cap);
    writeAcionamento(w, selfNode, selfName, zones, remoteButtons, settings, stations, telemetry, liveActive);
    return w.done();
}

void writeAcionamento(JsonWriter &w, uint32_t selfNode, const char *selfName, const ZoneTable &zones,
                      const RemoteButtonTable &remoteButtons, const IrrigationSettings &settings, const StationRegistry &stations,
                      const StationTelemetryCache &telemetry, const bool liveActive[IrrigationSettings::MAX_DIGITAL_IN])
{
    w.beginObject();
    w.key("nodes");
    w.beginArray();

    // --- Nó local (gateway, isSelf=true) primeiro ---
    {
        uint8_t selfModes[IrrigationSettings::MAX_DIGITAL_IN];
        for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
            selfModes[i] = (uint8_t)settings.digitalInMode[i];
        w.beginObject();
        w.keyNum("node", (int64_t)selfNode);
        w.keyStr("name", selfName ? selfName : "");
        w.keyBool("isSelf", true);
        emitInputsArray(w, selfNode, IrrigationSettings::MAX_DIGITAL_IN, selfModes,
                        settings.digitalInActiveLow, liveActive, 0, 0, remoteButtons, zones);
        w.endObject();
    }

    // --- Estações do cache com inputCount > 0 ---
    for (size_t s = 0; s < StationTelemetryCache::MAX; s++) {
        const StationTelemetry *t = telemetry.entryAt(s);
        if (!t || t->node == 0 || t->inputCount == 0 || !stations.byNode(t->node))
            continue; // sem pareamento aprovado (ou já removida), a placa não é da fazenda
        // Nome da estação não está no StationTelemetryCache; emite "" como placeholder.
        w.beginObject();
        w.keyNum("node", (int64_t)t->node);
        w.keyStr("name", "");
        w.keyBool("isSelf", false);
        emitInputsArray(w, t->node, t->inputCount, t->digitalInMode,
                        t->digitalInActiveLow, nullptr, t->inputKnown, t->inputActive,
                        remoteButtons, zones);
        w.endObject();
    }

    w.endArray();
    w.endObject();
}

} // namespace IrrigationWeb
