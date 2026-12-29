#include "Pairing.h"
#include <string.h>

void StationPairing::openWindow(uint32_t nowMs)
{
    if (st == State::COMMITTED)
        return;
    st = State::WINDOW;
    windowStartMs = nowMs;
    announced = false;
}

void StationPairing::tick(uint32_t nowMs)
{
    if (st == State::WINDOW && (nowMs - windowStartMs) > WINDOW_MS)
        st = State::IDLE;
}

bool StationPairing::announceDue(uint32_t nowMs)
{
    tick(nowMs);
    if (st != State::WINDOW)
        return false;
    if (announced && (nowMs - lastAnnounceMs) < ANNOUNCE_INTERVAL_MS)
        return false;
    announced = true;
    lastAnnounceMs = nowMs;
    return true;
}

bool StationPairing::onGrant(const IrrigationProto::PairGrant &g, uint32_t nowMs)
{
    tick(nowMs);
    if (st != State::WINDOW)
        return false;
    granted = g;
    st = State::COMMITTED;
    return true;
}

void StationPairing::reset()
{
    st = State::IDLE;
    announced = false;
}

void GatewayPairing::openWindow(uint32_t nowMs, uint32_t onlyNode)
{
    open = true;
    only = onlyNode;
    windowStartMs = nowMs;
    for (auto &r : recent)
        r = Recent{};
}

void GatewayPairing::tick(uint32_t nowMs)
{
    if (open && (nowMs - windowStartMs) > WINDOW_MS)
        open = false;
}

bool GatewayPairing::approveAnnounce(uint32_t nodeId, uint32_t nowMs)
{
    if (nodeId == 0)
        return false; // 0 = endereço inválido/broadcast; e colide com slot vazio
    tick(nowMs);
    if (!open || (only && nodeId != only))
        return false;
    for (auto &r : recent) {
        if (r.node == nodeId && (nowMs - r.atMs) < REGRANT_COOLDOWN_MS)
            return false;
    }
    // registra (substitui a entrada mais antiga)
    Recent *slot = &recent[0];
    for (auto &r : recent)
        if (r.atMs < slot->atMs)
            slot = &r;
    slot->node = nodeId;
    slot->atMs = nowMs;
    return true;
}

void FarmLeaveTracker::add(uint32_t node)
{
    if (node == 0)
        return;
    remove(node);
    if (n == MAX)
        remove(slots[0].node);
    slots[n] = Slot{};
    slots[n++].node = node;
}

bool FarmLeaveTracker::remove(uint32_t node)
{
    for (size_t i = 0; i < n; i++) {
        if (slots[i].node != node)
            continue;
        for (n--; i < n; i++) // mantém a ordem: a primeira é sempre a mais antiga
            slots[i] = slots[i + 1];
        return true;
    }
    return false;
}

bool FarmLeaveTracker::contains(uint32_t node) const
{
    for (size_t i = 0; i < n; i++)
        if (slots[i].node == node)
            return true;
    return false;
}

uint32_t FarmLeaveTracker::takeDue(uint32_t nowMs)
{
    for (size_t i = 0; i < n; i++) {
        Slot &s = slots[i];
        if (s.waitMs != 0 && (uint32_t)(nowMs - s.sentMs) < s.waitMs)
            continue;
        s.waitMs = s.waitMs == 0 ? FIRST_RETRY_MS : (s.waitMs >= MAX_RETRY_MS / 2 ? MAX_RETRY_MS : s.waitMs * 2);
        s.sentMs = nowMs;
        return s.node;
    }
    return 0;
}

size_t FarmLeaveTracker::serialize(uint8_t *buf, size_t cap) const
{
    const size_t need = 6 + n * 4;
    if (cap < need)
        return 0;
    const uint32_t magic = MAGIC;
    memcpy(buf, &magic, 4);
    buf[4] = 1; // versão
    buf[5] = (uint8_t)n;
    for (size_t i = 0; i < n; i++)
        memcpy(buf + 6 + i * 4, &slots[i].node, 4);
    return need;
}

bool FarmLeaveTracker::deserialize(const uint8_t *buf, size_t len)
{
    n = 0;
    uint32_t magic;
    if (len < 6)
        return false;
    memcpy(&magic, buf, 4);
    const size_t cnt = buf[5];
    if (magic != MAGIC || buf[4] != 1 || cnt > MAX || len != 6 + cnt * 4)
        return false;
    for (size_t i = 0; i < cnt; i++) {
        uint32_t node;
        memcpy(&node, buf + 6 + i * 4, 4);
        add(node);
    }
    return true;
}

uint32_t FarmLeaveChallenge::issue(uint32_t random, uint32_t nowMs)
{
    if (nonce == 0 || (uint32_t)(nowMs - issuedMs) >= VALID_MS) {
        nonce = random ? random : 1;
        issuedMs = nowMs;
    }
    return nonce;
}

bool FarmLeaveChallenge::confirm(uint32_t value, uint32_t nowMs)
{
    if (nonce == 0 || value != nonce || (uint32_t)(nowMs - issuedMs) >= VALID_MS)
        return false;
    nonce = 0;
    return true;
}
