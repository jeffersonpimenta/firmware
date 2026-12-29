#include "modules/irrigation/MqttGateway.h"
#if !MESHTASTIC_EXCLUDE_WEBSERVER
#include "configuration.h"
#include "gps/RTC.h"
#include "modules/irrigation/ApiExchange.h"
#include "modules/irrigation/IrrigationModule.h"
#include "modules/irrigation/IrrigationWebEndpoints.h"
#include <stdlib.h>

static constexpr size_t BLOCK = 32768;
static constexpr size_t HEAD_MAX = 96;
static constexpr uint32_t SUMMARY_CHECK_MS = 250; // só para comparar já é preciso montar o /overview

void MqttGateway::configure(const MqttConfig &c)
{
    active = c.enabled;
    link.configure(c, module->gwSelfNode());
}

int32_t MqttGateway::runOnce()
{
    const uint32_t now = millis();
    if ((uint32_t)(now - lastLinkTickMs) >= 1000) {
        lastLinkTickMs = now;
        link.tick(module->gwStaConnected(), module->gwHasRtc());
        const bool low = link.state() == MqttLink::State::LOW_MEMORY;
        if (low && !lowMemorySeen)
            module->auditRemotePaused();
        lowMemorySeen = low;
    }
    if (!active && !count)
        return 1000;

    char s[9];
    link.session(s);
    if (strcmp(s, session) != 0) {
        memcpy(session, s, sizeof(session));
        newSession();
    }
    MqttLink::Message m;
    while (link.receive(m))
        accept(m);
    if (count) {
        Waiting &w = queue[head];
        head = (uint8_t)((head + 1) % MqttPolicy::Gate::QUEUE);
        count--;
        execute(w);
        MqttLink::freeMessage(w.message);
        return 10; // um por passagem: rádio e válvulas correm entre dois pedidos
    }
    if (session[0] && schedule.gapOver(now) && (uint32_t)(now - lastSummaryMs) >= SUMMARY_CHECK_MS) {
        lastSummaryMs = now;
        publishSummary();
    }
    return session[0] ? 50 : 500;
}

void MqttGateway::newSession()
{
    for (; count; count--) { // pedidos da conexão anterior
        MqttLink::freeMessage(queue[head].message);
        head = (uint8_t)((head + 1) % MqttPolicy::Gate::QUEUE);
    }
    gate = MqttPolicy::Gate{}; // os descartados não ficam como "em andamento"; repetição da sessão antiga já leva 409
    schedule.reset();
}

void MqttGateway::accept(MqttLink::Message &m)
{
    MqttPolicy::Request r;
    if (strcmp(m.session, session) != 0 || !MqttPolicy::parse(m.data, m.len, r)) {
        MqttLink::freeMessage(m);
        return;
    }
    const MqttPolicy::Verdict v =
        gate.admit(r, m.cid, session, getValidTime(RTCQualityDevice, false), millis(), count);
    if (v.status) {
        if (!v.silent)
            answerStatus(m.cid, r.id, v.status, v.duplicate);
        MqttLink::freeMessage(m);
        return;
    }
    Waiting &w = queue[(head + count) % MqttPolicy::Gate::QUEUE];
    w.message = m;
    w.request = r; // o corpo aponta para m.data, que passou para a fila
    count++;
}

void MqttGateway::answerStatus(const char *cid, const char *id, int status, bool duplicate)
{
    char buf[HEAD_MAX];
    size_t n = MqttPolicy::writeHead(buf, sizeof(buf) - 1, id, status, duplicate, false);
    buf[n++] = '}';
    link.send(MqttLink::Topic::ANSWER, cid, buf, n);
}

void MqttGateway::execute(Waiting &w)
{
    const MqttPolicy::Request &r = w.request;
    if (!block && !(block = (char *)malloc(BLOCK))) {
        gate.finished(r, w.message.cid, 503);
        answerStatus(w.message.cid, r.id, 503, false);
        return;
    }
    char *body = block + HEAD_MAX;
    BufferExchange x(r.body, r.bodyLen, r.query, body, BLOCK - HEAD_MAX - 1);
    int status;
    {
        IrrigationModule::RemoteScope scope(*module, r);
        status = irrigationApiCall(r.route, r.post, x) ? x.code : 404;
        scope.done(status);
    }
    if (x.tooBig)
        status = 507;
    gate.finished(r, w.message.cid, status);
    // Só JSON cabe em "b": a exportação CSV fica para o painel.
    if (status == 507 || !x.len || (body[0] != '{' && body[0] != '[')) {
        answerStatus(w.message.cid, r.id, status, false);
        return;
    }
    char top[HEAD_MAX];
    const size_t n = MqttPolicy::writeHead(top, sizeof(top), r.id, status, false, true);
    memcpy(body - n, top, n);
    body[x.len] = '}';
    if (!link.send(MqttLink::Topic::ANSWER, w.message.cid, body - n, n + x.len + 1))
        LOG_WARN("MQTT: answer to %s dropped", r.route);
}

void MqttGateway::publishSummary()
{
    summary.session = session;
    module->gwFillSummary(summary);
    const uint32_t now = millis();
    if (!schedule.due(summary, now))
        return;
    summary.n = ++published;
    char *buf = (char *)malloc(MqttSummary::MAX_BYTES);
    if (!buf)
        return;
    const size_t n = summary.build(buf, MqttSummary::MAX_BYTES);
    if (!n)
        LOG_WARN("MQTT: summary does not fit");
    if (!n || link.send(MqttLink::Topic::SUMMARY, "", buf, n))
        schedule.published(summary, now);
    free(buf);
}
#endif
