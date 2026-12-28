#include "modules/irrigation/ServiceController.h"
#include "Arduino.h"                               // millis()
#include "modules/irrigation/IrrigationSettings.h" // localEditEpoch
#include "modules/irrigation/IrrigationWebApi.h"   // JsonWriter
#include <cstring>

using namespace IrrigationService;

RetunePlan channelFromProfile(const LightProfile &p)
{
    RetunePlan r{};
    strncpy(r.name, p.canalNome, 12);
    r.name[12] = 0;
    r.preset = p.preset;
    int m = base64Decode(p.pskB64, strlen(p.pskB64), r.psk, sizeof r.psk);
    if (m < 0 || r.name[0] == 0 || p.preset == PRESET_UNKNOWN) {
        r.ok = false;
        return r;
    }
    r.pskLen = (size_t)m;
    r.ok = true;
    return r;
}

RouteDecision decideConfigRoute(bool gatewayReachable, uint32_t currentEpoch)
{
    if (gatewayReachable)
        return {ConfigRoute::VIA_GATEWAY, 0};
    return {ConfigRoute::DIRECT, localEditEpoch(currentEpoch)};
}

void ScanResults::add(const ScanEntry &x)
{
    for (size_t i = 0; i < n; i++)
        if (e[i].node == x.node) {
            e[i] = x;
            return;
        }
    if (n < MAX)
        e[n++] = x;
}

struct RetuneFind {
    const char *id;
    RetunePlan *out;
    bool found;
};
static bool retuneFindCb(void *ctx, const LightProfile &p)
{
    auto *f = (RetuneFind *)ctx;
    if (strcmp(p.id, f->id) != 0)
        return true;
    *f->out = channelFromProfile(p);
    f->found = true;
    return false;
}

bool ServiceController::planRetune(const char *id, RetunePlan &out)
{
    RetuneFind f{id, &out, false};
    vault.forEachClient(&f, retuneFindCb);
    return f.found && out.ok;
}

uint32_t ServiceController::nextSeq(const char *id, uint32_t node, bool &needResync)
{
    needResync = needsResync(vault.hasSeq(id, node));
    if (needResync)
        return 0;
    uint32_t s = vault.seqFor(id, node) + 1;
    vault.setSeq(id, node, s);
    return s;
}

void ServiceController::onResyncReply(const char *id, uint32_t node, uint32_t lastSeq)
{
    // Store the receiver's last-seen seq; the next nextSeq() then yields
    // resumeSeqFrom(lastSeq) == lastSeq+1, i.e. resume outgoing at lastSeq+1 (§11.5).
    vault.setSeq(id, node, lastSeq);
}

void ServiceController::logService(const char *ev, uint32_t node, uint32_t gwTs)
{
    char line[160];
    IrrigationWeb::JsonWriter w(line, sizeof line);
    w.beginObject();
    w.keyNum("up", (int64_t)(millis() / 1000)); // uptime; device sem RTC
    if (gwTs)
        w.keyNum("ts", (int64_t)gwTs); // timestamp adotado do gateway, se houver
    w.keyStr("ev", ev);
    if (node)
        w.keyNum("node", (int64_t)node);
    w.endObject();
    if (w.done())
        vault.getStore().appendLog(line);
}
