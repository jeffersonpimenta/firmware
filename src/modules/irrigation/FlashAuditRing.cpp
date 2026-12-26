#include "modules/irrigation/FlashAuditRing.h"
#include "concurrency/LockGuard.h"
#include <stdio.h>
#include <string.h>

void FlashAuditRing::begin()
{
    concurrency::LockGuard g(&lock);
    pendingCount = 0;
    cacheLen = 0;
    gen = 0;
    cur = 0;
    curSealed = false;
    for (size_t s = 0; s < segCount(); s++) {
        counts[s] = 0;
        size_t bytes = store.size(s);
        if (bytes == 0)
            continue;
        uint32_t hdr[2];
        if (bytes < SEG_HEADER || !store.read(s, 0, hdr, SEG_HEADER) || hdr[0] != MAGIC || hdr[1] == 0) {
            store.reset(s);
            continue;
        }
        size_t body = bytes - SEG_HEADER;
        size_t n = body / REC;
        counts[s] = (uint16_t)(n > perSeg ? perSeg : n);
        if (hdr[1] > gen) {
            gen = hdr[1];
            cur = s;
            curSealed = (body % REC) != 0; // queda de energia no meio de um registro
        }
    }
}

bool FlashAuditRing::openNextSegment()
{
    if (segCount() == 0)
        return false;
    size_t next = gen ? (cur + 1) % segCount() : 0;
    {
        concurrency::LockGuard g(&lock);
        counts[next] = 0; // leitores deixam de o procurar antes de ele sumir
        cacheLen = 0;
    }
    uint32_t hdr[2] = {MAGIC, gen + 1};
    if (!store.reset(next) || !store.append(next, hdr, SEG_HEADER))
        return false;
    concurrency::LockGuard g(&lock);
    cur = next;
    gen++;
    curSealed = false;
    return true;
}

void FlashAuditRing::append(const AuditRecord &r, uint32_t nowMs)
{
    concurrency::LockGuard g(&lock);
    if (pendingCount == PENDING_MAX) { // flash parada ou lenta: perde o mais antigo que não está sendo gravado
        pendingCount--;
        memmove(&pending[inFlight], &pending[inFlight + 1], (pendingCount - inFlight) * sizeof(AuditRecord));
    }
    if (pendingCount == 0)
        pendingSinceMs = nowMs;
    pending[pendingCount++] = r;
}

bool FlashAuditRing::takeDue(uint32_t nowMs)
{
    concurrency::LockGuard g(&lock);
    if (pendingCount == 0 || (pendingCount < BATCH && (uint32_t)(nowMs - pendingSinceMs) < FLUSH_MS))
        return false;
    pendingSinceMs = nowMs; // se a gravação falhar, volta a tentar daqui a FLUSH_MS
    return true;
}

bool FlashAuditRing::flush()
{
    for (;;) {
        AuditRecord batch[BATCH];
        size_t n;
        {
            concurrency::LockGuard g(&lock);
            if (pendingCount == 0)
                return true;
        }
        if ((gen == 0 || curSealed || counts[cur] >= perSeg) && !openNextSegment())
            return false;
        {
            concurrency::LockGuard g(&lock);
            size_t room = perSeg - counts[cur];
            n = pendingCount < room ? pendingCount : room;
            if (n > BATCH)
                n = BATCH;
            memcpy(batch, pending, n * REC);
            inFlight = n;
        }
        bool ok = store.append(cur, batch, n * REC);
        concurrency::LockGuard g(&lock);
        inFlight = 0;
        if (!ok) {
            curSealed = true; // escrita parcial possível: continua no próximo segmento
            return false;
        }
        counts[cur] = (uint16_t)(counts[cur] + n);
        cacheLen = 0;
        pendingCount -= n;
        memmove(&pending[0], &pending[n], pendingCount * sizeof(AuditRecord));
    }
}

size_t FlashAuditRing::count() const
{
    concurrency::LockGuard g(&lock);
    size_t n = pendingCount;
    for (size_t s = 0; s < segCount(); s++)
        n += counts[s];
    return n;
}

bool FlashAuditRing::at(size_t i, AuditRecord &out) const
{
    concurrency::LockGuard g(&lock);
    if (i < pendingCount) {
        out = pending[pendingCount - 1 - i];
        return true;
    }
    i -= pendingCount;
    size_t s = cur;
    for (size_t k = 0; k < segCount(); k++) {
        if (i < counts[s]) {
            size_t idx = counts[s] - 1 - i;
            if (!cacheLen || cacheSeg != s || idx < cacheFirst || idx >= cacheFirst + cacheLen) {
                size_t first = idx + 1 > BATCH ? idx + 1 - BATCH : 0; // leitura é do mais novo para o mais antigo
                cacheLen = 0;
                if (!store.read(s, SEG_HEADER + first * REC, cache, (idx + 1 - first) * REC))
                    return false;
                cacheSeg = s;
                cacheFirst = first;
                cacheLen = idx + 1 - first;
            }
            out = cache[idx - cacheFirst];
            return true;
        }
        i -= counts[s];
        s = (s + segCount() - 1) % segCount();
    }
    return false;
}

void FlashAuditRing::clear()
{
    concurrency::LockGuard g(&lock);
    for (size_t s = 0; s < segCount(); s++) {
        store.reset(s);
        counts[s] = 0;
    }
    pendingCount = 0;
    cacheLen = 0;
    gen = 0;
    cur = 0;
    curSealed = false;
}

size_t FlashAuditRing::toCsv(char *buf, size_t cap, size_t maxRecords) const
{
    // cap < ~cabeçalho: devolve 0 (sem CSV parcial). Chamador usa buffer heap folgado.
    if (cap < 48)
        return 0;
    size_t o = 0;
    int w = snprintf(buf + o, cap - o, "ts,origem,acao,alvo,resultado,node,seq\n");
    if (w < 0 || (size_t)w >= cap - o)
        return o;
    o += w;
    size_t lim = count() < maxRecords ? count() : maxRecords;
    for (size_t i = 0; i < lim; i++) {
        AuditRecord r;
        if (!at(i, r))
            break;
        char line[96];
        int lw = snprintf(line, sizeof(line), "%u,%u,%u,%u,%u,%08x,%u\n", (unsigned)r.tsSecs, r.origin, r.action, r.target,
                          r.result, (unsigned)r.node, (unsigned)r.seq);
        if (lw < 0 || o + (size_t)lw >= cap)
            break; // trunca no que couber inteiro
        memcpy(buf + o, line, lw);
        o += lw;
    }
    return o;
}
size_t FlashAuditRing::toJson(char *buf, size_t cap, size_t maxRecords) const
{
    size_t o = 0;
    if (cap < 2)
        return 0;
    buf[o++] = '[';
    size_t lim = count() < maxRecords ? count() : maxRecords;
    for (size_t i = 0; i < lim; i++) {
        AuditRecord r;
        if (!at(i, r))
            break;
        char item[128];
        int lw = snprintf(
            item, sizeof(item), "%s{\"ts\":%u,\"origem\":%u,\"acao\":%u,\"alvo\":%u,\"resultado\":%u,\"node\":%u,\"seq\":%u}",
            i ? "," : "", (unsigned)r.tsSecs, r.origin, r.action, r.target, r.result, (unsigned)r.node, (unsigned)r.seq);
        if (lw < 0 || o + (size_t)lw + 1 >= cap)
            break; // +1 p/ o ']'
        memcpy(buf + o, item, lw);
        o += lw;
    }
    buf[o++] = ']';
    return o;
}
