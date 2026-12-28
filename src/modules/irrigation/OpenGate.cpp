#include "modules/irrigation/OpenGate.h"

size_t OpenGate::openCount() const {
    size_t c = 0;
    for (uint8_t z : open) if (z) c++;
    return c;
}
bool OpenGate::markOpen(uint8_t zoneId) {
    for (uint8_t z : open) if (z == zoneId) return true; // já aberta
    for (uint8_t &z : open) if (!z) { z = zoneId; return true; }
    return false; // sem slot (não deveria: MAX_OPEN = ZoneTable::MAX)
}
bool OpenGate::isQueued(uint8_t zoneId) const {
    for (size_t i = 0; i < qSize; i++) if (queue[(qHead + i) % MAX_QUEUE].zoneId == zoneId) return true;
    return false;
}
bool OpenGate::isOpen(uint8_t zoneId) const {
    for (uint8_t z : open) if (z == zoneId) return true;
    return false;
}
OpenGate::Decision OpenGate::request(uint8_t zoneId, uint16_t durationS) {
    for (uint8_t z : open) if (z == zoneId) return Decision::ADMIT; // renovação idempotente
    if (hasCapacity()) { markOpen(zoneId); return Decision::ADMIT; }
    if (!isQueued(zoneId) && qSize < MAX_QUEUE) {
        queue[qTail] = { zoneId, durationS }; qTail = (qTail + 1) % MAX_QUEUE; qSize++;
    }
    return Decision::HOLD;
}
void OpenGate::release(uint8_t zoneId) {
    for (uint8_t &z : open) if (z == zoneId) { z = 0; return; }
}
void OpenGate::cancel(uint8_t zoneId)
{
    release(zoneId);
    for (size_t n = qSize; n > 0; n--) { // uma volta completa na fila mantém a ordem dos demais
        const Pending p = queue[qHead];
        qHead = (qHead + 1) % MAX_QUEUE;
        qSize--;
        if (p.zoneId == zoneId)
            continue;
        queue[qTail] = p;
        qTail = (qTail + 1) % MAX_QUEUE;
        qSize++;
    }
}
void OpenGate::sync(const uint8_t *zoneIds, size_t n)
{
    for (size_t i = 0; i < MAX_OPEN; i++)
        open[i] = i < n ? zoneIds[i] : 0;
}
OpenGate::Pending OpenGate::nextAdmittable() {
    if (qSize == 0 || !hasCapacity()) return {};
    Pending p = queue[qHead]; qHead = (qHead + 1) % MAX_QUEUE; qSize--;
    return p; // glue chama request(p.zoneId, p.durationS) em seguida p/ registrar a abertura
}
void OpenGate::dropQueued()
{
    qHead = qTail = qSize = 0;
}

bool CloseQueue::push(uint8_t zoneId, bool radio, uint8_t pumpZoneId, uint16_t drainS)
{
    if (has(zoneId))
        return true;
    if (zoneId == 0 || count >= MAX)
        return false;
    Item &it = items[count++];
    it.zoneId = zoneId;
    it.radio = radio;
    it.pumpZoneId = pumpZoneId;
    it.drainS = pumpZoneId ? drainS : 0; // sem bomba a esperar, fecha já
    it.sinceMs = 0;
    return true;
}
void CloseQueue::cancel(uint8_t zoneId)
{
    for (size_t i = 0; i < count; i++)
        if (items[i].zoneId == zoneId) {
            removeAt(i);
            return;
        }
}
bool CloseQueue::has(uint8_t zoneId) const
{
    for (size_t i = 0; i < count; i++)
        if (items[i].zoneId == zoneId)
            return true;
    return false;
}
void CloseQueue::removeAt(size_t i)
{
    for (; i + 1 < count; i++)
        items[i] = items[i + 1];
    count--;
}
