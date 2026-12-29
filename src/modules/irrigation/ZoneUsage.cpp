#include "modules/irrigation/ZoneUsage.h"
#include "modules/irrigation/IrrigationProtocol.h" // crc32
#include <initializer_list>
#include <string.h>

int ZoneUsage::slot(uint8_t id) const
{
    for (size_t i = 0; i < ZoneTable::MAX; i++)
        if (use[i].id == id)
            return (int)i;
    return -1;
}

const ZoneUse *ZoneUsage::byId(uint8_t id) const
{
    const int i = id ? slot(id) : -1;
    return i < 0 ? nullptr : &use[i];
}

void ZoneUsage::rollTo(uint32_t today)
{
    const uint32_t gone = today > day ? today - day : 0; // relógio corrigido para trás: segue no mesmo dia
    day = today;
    if (!gone)
        return;
    const uint8_t n = gone < ZoneUse::DAYS ? (uint8_t)gone : ZoneUse::DAYS;
    for (ZoneUse &u : use) {
        memmove(u.days + n, u.days, (ZoneUse::DAYS - n) * sizeof(u.days[0]));
        memset(u.days, 0, n * sizeof(u.days[0]));
    }
}

void ZoneUsage::tick(const ZoneTable &zones, const ZoneLive *live, uint32_t nowMs, uint32_t localSecs)
{
    if (localSecs && localSecs / 86400u != day)
        rollTo(localSecs / 86400u);
    const uint32_t passed = started ? nowMs - lastMs : 0;
    lastMs = nowMs;
    for (size_t z = 0; z < ZoneTable::MAX; z++) {
        const Zone *zone = zones.zoneAt(z);
        if (!zone || !zone->id)
            continue;
        int i = slot(zone->id);
        if (i < 0) {
            if (!live[z].open || (i = slot(0)) < 0)
                continue;
            use[i] = ZoneUse{};
            use[i].id = zone->id;
            restMs[i] = 0;
            open[i] = false;
        }
        ZoneUse &u = use[i];
        if (open[i]) { // o intervalo que acaba agora foi com ela aberta
            const uint32_t ms = passed + restMs[i], s = ms / 1000u;
            restMs[i] = (uint16_t)(ms % 1000u);
            u.totalS += s;
            u.partS += s;
            if (localSecs)
                u.days[0] += s;
            changed |= s != 0;
        }
        if (live[z].open && !open[i] && started) { // já aberta no primeiro tick é a mesma partida de antes do reinício
            u.starts++;
            u.partStarts++;
            changed = true;
        }
        urgent |= open[i] && !live[z].open;
        open[i] = live[z].open;
    }
    started = true;
}

bool ZoneUsage::reset(uint8_t id, uint32_t localSecs)
{
    const int i = id ? slot(id) : -1;
    if (i < 0)
        return false;
    use[i].partS = use[i].partStarts = 0;
    use[i].sinceSecs = localSecs;
    changed = true;
    return true;
}

void ZoneUsage::forget(uint8_t id)
{
    const int i = id ? slot(id) : -1;
    if (i < 0)
        return;
    use[i] = ZoneUse{};
    open[i] = false;
    changed = urgent = true;
}

void ZoneUsage::keepOnly(const ZoneTable &zones)
{
    for (const ZoneUse &u : use)
        if (u.id && !zones.byId(u.id))
            forget(u.id);
}

bool ZoneUsage::saveDue(uint32_t nowMs) const
{
    return changed && (uint32_t)(nowMs - savedMs) >= (urgent ? CLOSED_SAVE_MS : OPEN_SAVE_MS);
}

void ZoneUsage::saved(uint32_t nowMs)
{
    savedMs = nowMs;
    changed = urgent = false;
}

size_t ZoneUsage::serialize(uint8_t *buf, size_t cap) const
{
    if (cap < SERIALIZED_MAX)
        return 0;
    size_t o = 0;
    const auto put = [&](uint32_t v) {
        memcpy(buf + o, &v, 4);
        o += 4;
    };
    put(MAGIC);
    uint8_t &count = buf[o++];
    count = 0;
    put(day);
    for (const ZoneUse &u : use) {
        if (!u.id)
            continue;
        count++;
        buf[o++] = u.id;
        for (uint32_t v : {u.totalS, u.starts, u.partS, u.partStarts, u.sinceSecs})
            put(v);
        for (uint32_t v : u.days)
            put(v);
    }
    put(IrrigationProto::crc32(buf, o));
    return o;
}

bool ZoneUsage::deserialize(const uint8_t *buf, size_t n)
{
    *this = ZoneUsage{};
    size_t o = 0;
    const auto get = [&]() {
        uint32_t v;
        memcpy(&v, buf + o, 4);
        o += 4;
        return v;
    };
    if (n < 13 || get() != MAGIC)
        return false;
    const uint8_t count = buf[o++];
    if (count > ZoneTable::MAX || n != 13 + count * ENTRY)
        return false;
    uint32_t crc;
    memcpy(&crc, buf + n - 4, 4);
    if (crc != IrrigationProto::crc32(buf, n - 4))
        return false;
    day = get();
    for (uint8_t i = 0; i < count; i++) {
        ZoneUse &u = use[i];
        u.id = buf[o++];
        for (uint32_t *v : {&u.totalS, &u.starts, &u.partS, &u.partStarts, &u.sinceSecs})
            *v = get();
        for (uint32_t &v : u.days)
            v = get();
    }
    return true;
}
