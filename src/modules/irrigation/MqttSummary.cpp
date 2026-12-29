#include "modules/irrigation/MqttSummary.h"
#include "modules/irrigation/IrrigationProtocol.h" // crc32
#include <stdio.h>

using IrrigationWeb::JsonWriter;

static constexpr size_t OVERVIEW_BYTES = 1120; // o mesmo de hOverview

size_t MqttSummary::build(char *buf, size_t cap) const
{
    char geral[OVERVIEW_BYTES];
    if (!IrrigationWeb::buildOverview(overview, geral, sizeof(geral)))
        return 0;
    JsonWriter w(buf, cap);
    w.beginObject();
    w.keyNum("v", 1);
    w.keyStr("sessao", session);
    w.keyNum("n", n);
    w.keyNum("hora", nowEpoch);
    w.key("geral");
    w.raw(geral);
    w.key("zonas");
    w.beginArray();
    for (uint8_t i = 0; i < zoneCount; i++) {
        w.beginObject();
        w.keyNum("id", zones[i].id);
        w.keyNum("a", zones[i].open);
        w.keyNum("r", zones[i].remainS);
        w.endObject();
    }
    w.endArray();
    w.key("est");
    w.beginArray();
    for (uint8_t i = 0; i < stationCount; i++) {
        char node[12];
        snprintf(node, sizeof(node), "!%08x", (unsigned)stations[i].node);
        w.beginObject();
        w.keyStr("n", node);
        if (stations[i].heard) // ausente = nunca ouvida desde que o gateway ligou
            w.keyNum("s", stations[i].secs);
        w.keyNum("v", stations[i].vbatCentiV);
        w.endObject();
    }
    w.endArray();
    static const char *const NAMES[TABLES] = {"zonas", "prog", "grupos", "est", "regras"};
    w.key("rev");
    w.beginObject();
    for (uint8_t i = 0; i < TABLES; i++)
        w.keyNum(NAMES[i], rev[i]);
    w.endObject();
    w.endObject();
    return w.done();
}

uint32_t MqttSummary::fingerprint() const
{
    IrrigationWeb::OverviewCtx still = overview;
    still.nowEpoch = still.runningRemainS = 0;
    still.pairingSecondsLeft = 0;
    char geral[OVERVIEW_BYTES];
    size_t len = IrrigationWeb::buildOverview(still, geral, sizeof(geral));
    uint32_t h = IrrigationProto::crc32((const uint8_t *)geral, len);
    const auto mix = [&h](uint32_t v) {
        const uint32_t pair[2] = {h, v};
        h = IrrigationProto::crc32((const uint8_t *)pair, sizeof(pair));
    };
    for (uint8_t i = 0; i < zoneCount; i++)
        mix(zones[i].id * 2u + zones[i].open);
    for (uint8_t i = 0; i < stationCount; i++) {
        mix(stations[i].node);
        mix(stations[i].vbatCentiV * 2u + stations[i].heard);
    }
    for (uint16_t r : rev)
        mix(r);
    return h;
}

bool MqttSummarySchedule::due(const MqttSummary &s, uint32_t nowMs) const
{
    if (!gapOver(nowMs))
        return false;
    const uint32_t ago = nowMs - atMs;
    if (!sent || ago >= IDLE_MS || s.fingerprint() != print)
        return true;
    for (uint8_t i = 0; i < s.zoneCount; i++) {
        const uint32_t expected = remainS[i] > ago / 1000 ? remainS[i] - ago / 1000 : 0;
        const uint32_t got = s.zones[i].remainS;
        if ((got > expected ? got - expected : expected - got) > JUMP_S)
            return true;
    }
    return false;
}

void MqttSummarySchedule::published(const MqttSummary &s, uint32_t nowMs)
{
    sent = true;
    atMs = nowMs;
    print = s.fingerprint();
    for (uint8_t i = 0; i < s.zoneCount; i++)
        remainS[i] = s.zones[i].remainS;
}
