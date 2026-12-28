#include "GatewayTables.h"
#include "modules/irrigation/IrrigationSettings.h"
#include <string.h>

static_assert(sizeof(IrrigationSettings) <= sizeof(((StationEntry *)nullptr)->blob),
              "IrrigationSettings excede StationEntry::blob — a adoção de config falharia em silêncio; "
              "aumente blob[] e bumpe a versão");

namespace
{
// serialização compartilhada: magic(4)+ver(1)+count(1)+entries
size_t writeHeader(uint8_t *buf, size_t cap, uint32_t magic, uint8_t count, size_t entrySize)
{
    size_t need = 6 + (size_t)count * entrySize;
    if (cap < need)
        return 0;
    memcpy(buf, &magic, 4);
    buf[4] = 1;
    buf[5] = count;
    return need;
}
bool checkHeader(const uint8_t *buf, size_t n, uint32_t magic, size_t entrySize, uint8_t maxCount, uint8_t &countOut)
{
    if (n < 6)
        return false;
    uint32_t m;
    memcpy(&m, buf, 4);
    if (m != magic || buf[4] != 1)
        return false;
    countOut = buf[5];
    return countOut <= maxCount && n == 6 + (size_t)countOut * entrySize;
}
} // namespace

size_t utf8Fit(const char *s, size_t n, size_t max)
{
    if (n <= max)
        return n;
    while (max > 0 && ((uint8_t)s[max] & 0xC0) == 0x80) // s[max] continua o caractere anterior: recua até o início dele
        max--;
    return max;
}

// ---- ZoneTable ----
// v3 (Task 7): fonteInput/fonteEnabled removidos (absorvidos pela Fonte de Acionamento).
// Layout por entrada: id(1)+name(16)+node(4)+tipo(1)+index(1)+maxMin(2)+padraoMin(2) = 27.
static constexpr size_t ZONE_ENTRY = 27;
static_assert(ZONE_ENTRY == 27, "ZONE_ENTRY deve casar com o layout serializado v3 (IZN3)");

bool ZoneTable::upsert(const Zone &z)
{
    if (z.id == 0)
        return false;
    for (auto &s : zones)
        if (s.id == z.id) {
            s = z;
            return true;
        }
    for (auto &s : zones)
        if (s.id == 0) {
            s = z;
            return true;
        }
    return false;
}

bool ZoneTable::removeById(uint8_t id)
{
    for (auto &s : zones)
        if (s.id == id && id != 0) {
            s = Zone{};
            return true;
        }
    return false;
}

const Zone *ZoneTable::byId(uint8_t id) const
{
    if (id == 0)
        return nullptr;
    for (auto &s : zones)
        if (s.id == id)
            return &s;
    return nullptr;
}

size_t ZoneTable::count() const
{
    size_t c = 0;
    for (auto &s : zones)
        if (s.id != 0)
            c++;
    return c;
}

const Zone *ZoneTable::zoneAt(size_t index) const
{
    size_t seen = 0;
    for (size_t i = 0; i < MAX; i++) {
        if (zones[i].id == 0)
            continue;
        if (seen == index)
            return &zones[i];
        seen++;
    }
    return nullptr;
}

size_t ZoneTable::serialize(uint8_t *buf, size_t cap) const
{
    uint8_t cnt = (uint8_t)count();
    size_t need = writeHeader(buf, cap, MAGIC, cnt, ZONE_ENTRY);
    if (!need)
        return 0;
    size_t off = 6;
    for (auto &z : zones) {
        if (z.id == 0)
            continue;
        buf[off] = z.id;
        memcpy(buf + off + 1, z.name, 16);
        memcpy(buf + off + 17, &z.node, 4);
        buf[off + 21] = z.tipo;
        buf[off + 22] = z.index;
        memcpy(buf + off + 23, &z.maxMin, 2);
        memcpy(buf + off + 25, &z.padraoMin, 2); // 25 + 2 = 27 = ZONE_ENTRY
        off += ZONE_ENTRY;
    }
    return need;
}

bool ZoneTable::deserialize(const uint8_t *buf, size_t n)
{
    for (auto &s : zones)
        s = Zone{};
    uint8_t cnt;
    if (!checkHeader(buf, n, MAGIC, ZONE_ENTRY, MAX, cnt))
        return false;
    size_t off = 6;
    for (uint8_t i = 0; i < cnt; i++, off += ZONE_ENTRY) {
        Zone z;
        z.id = buf[off];
        memcpy(z.name, buf + off + 1, 16);
        z.name[15] = '\0';
        memcpy(&z.node, buf + off + 17, 4);
        z.tipo = buf[off + 21];
        z.index = buf[off + 22];
        memcpy(&z.maxMin, buf + off + 23, 2);
        memcpy(&z.padraoMin, buf + off + 25, 2);
        zones[i] = z;
    }
    return true;
}

// ---- StationRegistry ----
// node(4)+name(16)+desiredEpoch(4)+blob(212)+retries(1)+silencioAlertaMin(2)+lat(4)+lon(4)
static constexpr size_t STATION_ENTRY = StationRegistry::SERIALIZED_ENTRY; // 247
static_assert(STATION_ENTRY == 247, "STATION_ENTRY deve casar com o layout serializado (blob v9 = 212)");

bool StationRegistry::upsert(const StationEntry &e)
{
    if (e.node == 0)
        return false;
    for (auto &s : stations)
        if (s.node == e.node) {
            s = e;
            return true;
        }
    for (auto &s : stations)
        if (s.node == 0) {
            s = e;
            return true;
        }
    return false;
}

bool StationRegistry::registerPaired(uint32_t node, const char *name, size_t nameLen)
{
    StationEntry e;
    e.node = node;
    const StationEntry *old = byNode(node);
    if (old && old->name[0])
        memcpy(e.name, old->name, sizeof(e.name));
    else
        memcpy(e.name, name, utf8Fit(name, nameLen, sizeof(e.name) - 1));
    return upsert(e);
}

bool StationRegistry::removeByNode(uint32_t node)
{
    for (auto &s : stations)
        if (s.node == node && node != 0) {
            s = StationEntry{};
            return true;
        }
    return false;
}

const StationEntry *StationRegistry::byNode(uint32_t node) const
{
    if (node == 0)
        return nullptr;
    for (auto &s : stations)
        if (s.node == node)
            return &s;
    return nullptr;
}

StationEntry *StationRegistry::mutableByNode(uint32_t node)
{
    if (node == 0)
        return nullptr;
    for (auto &s : stations)
        if (s.node == node)
            return &s;
    return nullptr;
}

size_t StationRegistry::count() const
{
    size_t c = 0;
    for (auto &s : stations)
        if (s.node != 0)
            c++;
    return c;
}

const StationEntry *StationRegistry::nodeAt(size_t index) const
{
    size_t seen = 0;
    for (size_t i = 0; i < MAX; i++) {
        if (stations[i].node == 0)
            continue;
        if (seen == index)
            return &stations[i];
        seen++;
    }
    return nullptr;
}

void StationRegistry::adoptConfig(uint32_t node, const uint8_t *blobData, size_t blobLen, uint32_t epoch)
{
    if (!blobData || blobLen == 0) return;
    auto *e = mutableByNode(node);
    if (!e)
        return; // no-op se nó ausente
    if (epoch == 0)
        epoch = 1; // estação nunca configurada: aqui 0 significa "sem config", e a reconciliação leva a 1 até ela
    // regra do maior epoch (§5.4): estritamente maior; mesmo epoch = já adotado, ignora
    if (epoch > e->desiredEpoch) {
        // Migra o blob recebido (v4=128B, v5=176B, v6=180B ou v7=184B) para v7 canônico antes de armazenar.
        // Se a migração falhar (magic/versão/tamanho inválido), não adopta e deixa entrada intacta.
        IrrigationSettings tmp;
        if (!migrateIrrigationSettings(blobData, blobLen, tmp))
            return;
        memcpy(e->blob, &tmp, sizeof(tmp));
        e->desiredEpoch = epoch;
        e->lat = tmp.latE7 / 100; // o formulário do painel devolve estes valores: sem isto gravaria 0,0 por cima
        e->lon = tmp.lonE7 / 100;
    }
}

size_t StationRegistry::serialize(uint8_t *buf, size_t cap) const
{
    uint8_t cnt = (uint8_t)count();
    size_t need = writeHeader(buf, cap, MAGIC, cnt, STATION_ENTRY);
    if (!need)
        return 0;
    size_t off = 6;
    for (auto &e : stations) {
        if (e.node == 0)
            continue;
        memcpy(buf + off, &e.node, 4);
        memcpy(buf + off + 4, e.name, 16);
        memcpy(buf + off + 20, &e.desiredEpoch, 4);
        memcpy(buf + off + 24, e.blob, sizeof(e.blob)); // 212 bytes (v9)
        buf[off + 236] = e.retries;                     // 24 + 212
        memcpy(buf + off + 237, &e.silencioAlertaMin, 2);
        memcpy(buf + off + 239, &e.lat, 4);
        memcpy(buf + off + 243, &e.lon, 4); // 243 + 4 = 247 = STATION_ENTRY
        off += STATION_ENTRY;
    }
    return need;
}

bool StationRegistry::deserialize(const uint8_t *buf, size_t n)
{
    for (auto &s : stations)
        s = StationEntry{};
    uint8_t cnt;
    if (!checkHeader(buf, n, MAGIC, STATION_ENTRY, MAX, cnt))
        return false;
    size_t off = 6;
    for (uint8_t i = 0; i < cnt; i++, off += STATION_ENTRY) {
        StationEntry e;
        memcpy(&e.node, buf + off, 4);
        memcpy(e.name, buf + off + 4, 16);
        e.name[15] = '\0';
        memcpy(&e.desiredEpoch, buf + off + 20, 4);
        memcpy(e.blob, buf + off + 24, sizeof(e.blob)); // 212 bytes (v9)
        e.retries = buf[off + 236];                     // 24 + 212
        memcpy(&e.silencioAlertaMin, buf + off + 237, 2);
        memcpy(&e.lat, buf + off + 239, 4);
        memcpy(&e.lon, buf + off + 243, 4);
        stations[i] = e;
    }
    return true;
}
