#include "modules/irrigation/ServiceVault.h"
#include "DebugConfiguration.h"
#include <cstring>
#include <memory>
#include <new>

using namespace IrrigationService;

// Tudo o que é grande para percorrer o cofre, numa só alocação: a pilha do loop tem 8 KB no total.
struct VaultScan {
    char ids[ServiceVault::MAX_CLIENTS][32];
    LightProfile light;
    char text[ServiceVault::PROFILE_MAX + 2]; // +1 p/ detectar excesso, +1 p/ o NUL
};

static std::unique_ptr<VaultScan> newScan()
{
    std::unique_ptr<VaultScan> s(new (std::nothrow) VaultScan);
    if (!s)
        LOG_ERROR("Irrigation SERVICO: no RAM to read vault");
    return s;
}

enum class ProfileRead : uint8_t { FOUND, MISSING, TOO_BIG };
static ProfileRead readText(IProfileStore &store, const char *id, VaultScan &s, size_t &n)
{
    n = 0;
    if (!store.readProfile(id, s.text, ServiceVault::PROFILE_MAX + 1, n))
        return ProfileRead::MISSING;
    if (n > ServiceVault::PROFILE_MAX) { // o store corta em cap: usar isto daria JSON truncado
        LOG_ERROR("Irrigation SERVICO: profile %s too large", id);
        return ProfileRead::TOO_BIG;
    }
    s.text[n] = 0;
    return ProfileRead::FOUND;
}

struct FitCtx {
    size_t count;
    const char *err;
};
static bool fitClientCb(void *c, Slice cl)
{
    auto *f = (FitCtx *)c;
    if (cl.n > ServiceVault::PROFILE_MAX)
        f->err = "client too large";
    else if (++f->count > ServiceVault::MAX_CLIENTS)
        f->err = "too many clients";
    return !f->err;
}

struct ImportCtx {
    IProfileStore *store;
    char err[48];
    bool ok;
};
static bool importClientCb(void *c, Slice cl)
{
    auto *ic = (ImportCtx *)c;
    char id[32];
    if (!jsonStr(cl, "id", id, sizeof id) || id[0] == 0) {
        ic->ok = false;
        strcpy(ic->err, "client missing id");
        return false;
    }
    if (!ic->store->writeProfile(id, cl.p, cl.n)) {
        ic->ok = false;
        strcpy(ic->err, "store write failed");
        return false;
    }
    return true;
}

bool ServiceVault::importEnvelope(const char *json, size_t n, bool replace, char *err, size_t errCap)
{
    if (!validateEnvelope(json, n, err, errCap))
        return false;
    FitCtx fit{0, nullptr};
    envelopeForEachClient(json, n, &fit, fitClientCb);
    if (fit.err) { // antes do replace: recusar não pode custar o cofre atual
        if (errCap) {
            strncpy(err, fit.err, errCap - 1);
            err[errCap - 1] = 0;
        }
        return false;
    }
    if (replace) {
        char ids[MAX_CLIENTS][32];
        size_t k = store.listIds(ids, MAX_CLIENTS);
        for (size_t i = 0; i < k; i++)
            store.removeProfile(ids[i]);
    }
    ImportCtx ic{&store, "", true};
    envelopeForEachClient(json, n, &ic, importClientCb);
    if (!ic.ok && errCap) {
        strncpy(err, ic.err, errCap - 1);
        err[errCap - 1] = 0;
    }
    return ic.ok;
}

size_t ServiceVault::forEachClient(void *ctx, bool (*cb)(void *, const LightProfile &), bool *ok)
{
    std::unique_ptr<VaultScan> s = newScan();
    if (ok)
        *ok = s != nullptr;
    if (!s)
        return 0;
    size_t k = store.listIds(s->ids, MAX_CLIENTS);
    size_t visited = 0;
    for (size_t i = 0; i < k; i++) {
        size_t n;
        if (readText(store, s->ids[i], *s, n) != ProfileRead::FOUND || !extractLight(Slice{s->text, n}, s->light))
            continue;
        visited++;
        if (!cb(ctx, s->light))
            break;
    }
    return visited;
}

struct ListCtx {
    LightProfile *out;
    size_t maxN;
    size_t n;
};
static bool listClientCb(void *c, const LightProfile &p)
{
    auto *l = (ListCtx *)c;
    l->out[l->n++] = p;
    return l->n < l->maxN;
}

size_t ServiceVault::listClients(LightProfile *out, size_t maxN)
{
    if (maxN == 0)
        return 0;
    ListCtx l{out, maxN, 0};
    return forEachClient(&l, listClientCb);
}

bool ServiceVault::select(const char *id)
{
    char ids[MAX_CLIENTS][32];
    size_t k = store.listIds(ids, MAX_CLIENTS);
    for (size_t i = 0; i < k; i++)
        if (strcmp(ids[i], id) == 0)
            return store.setActive(id);
    return false;
}

bool ServiceVault::activeId(char *out, size_t cap) { return store.getActive(out, cap); }

// packed .seq = N × {uint32 node, uint32 seq} little-endian
static constexpr size_t SEQ_MAX = 64; // 512 B na pilha; um cliente tem no máximo 16 estações
static bool findSeqIdx(const uint8_t *buf, size_t bn, uint32_t node, size_t &idx)
{
    for (size_t i = 0; i + 8 <= bn; i += 8) {
        uint32_t nd;
        memcpy(&nd, buf + i, 4);
        if (nd == node) {
            idx = i;
            return true;
        }
    }
    return false;
}

uint32_t ServiceVault::seqFor(const char *id, uint32_t node)
{
    uint8_t buf[SEQ_MAX * 8];
    size_t bn = 0;
    store.readSeq(id, buf, sizeof buf, bn);
    size_t idx;
    if (!findSeqIdx(buf, bn, node, idx))
        return 0;
    uint32_t s;
    memcpy(&s, buf + idx + 4, 4);
    return s;
}

bool ServiceVault::hasSeq(const char *id, uint32_t node)
{
    uint8_t buf[SEQ_MAX * 8];
    size_t bn = 0;
    store.readSeq(id, buf, sizeof buf, bn);
    size_t idx;
    return findSeqIdx(buf, bn, node, idx);
}

void ServiceVault::setSeq(const char *id, uint32_t node, uint32_t seq)
{
    uint8_t buf[SEQ_MAX * 8];
    size_t bn = 0;
    store.readSeq(id, buf, sizeof buf, bn);
    size_t idx;
    if (findSeqIdx(buf, bn, node, idx)) {
        memcpy(buf + idx + 4, &seq, 4);
    } else {
        if (bn + 8 > sizeof buf) { // cheio: sai o mais antigo, que se recupera com um RESYNC
            memmove(buf, buf + 8, sizeof buf - 8);
            bn = sizeof buf - 8;
        }
        memcpy(buf + bn, &node, 4);
        memcpy(buf + bn + 4, &seq, 4);
        bn += 8;
    }
    store.writeSeq(id, buf, bn);
}

struct BufSink {
    char *buf;
    size_t cap;
    size_t n;
};
static bool bufSinkCb(void *c, const char *data, size_t n)
{
    auto *b = (BufSink *)c;
    if (n >= b->cap - b->n) // sobra sempre 1 p/ o NUL
        return false;
    memcpy(b->buf + b->n, data, n);
    b->n += n;
    b->buf[b->n] = 0;
    return true;
}

size_t ServiceVault::exportEnvelope(char *buf, size_t cap)
{
    if (cap == 0)
        return 0;
    buf[0] = 0;
    BufSink b{buf, cap, 0};
    return exportEnvelope(&b, bufSinkCb) ? b.n : 0;
}

bool ServiceVault::exportEnvelope(void *ctx, ChunkSink sink)
{
    static const char HEAD[] = "{\"fmt\":\"irrig-vault\",\"version\":1,\"clients\":[";
    std::unique_ptr<VaultScan> s = newScan();
    if (!s || !sink(ctx, HEAD, sizeof HEAD - 1))
        return false;
    size_t k = store.listIds(s->ids, MAX_CLIENTS);
    bool first = true;
    for (size_t i = 0; i < k; i++) {
        size_t n;
        ProfileRead r = readText(store, s->ids[i], *s, n);
        if (r == ProfileRead::TOO_BIG)
            return false; // um backup sem este cliente passaria por completo
        if (r == ProfileRead::MISSING)
            continue;
        if (!first && !sink(ctx, ",", 1))
            return false;
        first = false;
        if (!sink(ctx, s->text, n)) // stored client object verbatim (config carried opaque)
            return false;
    }
    return sink(ctx, "]}", 2);
}
