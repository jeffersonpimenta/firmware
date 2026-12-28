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

// Importação em heap: as duas listas de ids não cabem folgadas na pilha.
struct ImportPlan {
    IProfileStore &store;
    char oldIds[ServiceVault::MAX_CLIENTS][32];
    size_t nOld = 0;
    char ids[ServiceVault::MAX_CLIENTS][32]; // lista depois de importar
    size_t n = 0;
    uint32_t genericGw = 0; // ver storageId()
    size_t addBytes = 0;    // perfis novos
    size_t swapBytes = 0;   // maior perfil regravado: o antigo só sai depois do rename
    const char *err = nullptr;
    char head[512]; // começo do perfil GENERIC_ID, até "gateway"
    explicit ImportPlan(IProfileStore &s) : store(s) {}
};

static bool hasId(const char (*ids)[32], size_t n, const char *id)
{
    for (size_t i = 0; i < n; i++)
        if (strcmp(ids[i], id) == 0)
            return true;
    return false;
}

static bool planClientCb(void *c, Slice cl)
{
    auto *p = (ImportPlan *)c;
    char id[32];
    if (cl.n > ServiceVault::PROFILE_MAX)
        p->err = "client too large";
    else if (!storageId(cl, p->genericGw, id))
        p->err = "id de cliente ausente ou invalido";
    else {
        const size_t flash = (cl.n / 4096 + 1) * 4096; // blocos do LittleFS
        if (hasId(p->oldIds, p->nOld, id))
            p->swapBytes = flash > p->swapBytes ? flash : p->swapBytes;
        else
            p->addBytes += flash;
        if (!hasId(p->ids, p->n, id)) {
            if (p->n == ServiceVault::MAX_CLIENTS)
                p->err = "too many clients";
            else
                strcpy(p->ids[p->n++], id);
        }
    }
    return !p->err;
}

static bool writeClientCb(void *c, Slice cl)
{
    auto *p = (ImportPlan *)c;
    char id[32];
    if (!storageId(cl, p->genericGw, id) || !p->store.writeProfile(id, cl.p, cl.n))
        p->err = "store write failed";
    return !p->err;
}

static const char *runImport(ImportPlan &p, const char *json, size_t n, bool replace)
{
    p.nOld = p.store.listIds(p.oldIds, ServiceVault::MAX_CLIENTS);
    size_t got = 0;
    if (hasId(p.oldIds, p.nOld, GENERIC_ID) && p.store.readProfile(GENERIC_ID, p.head, sizeof p.head, got)) {
        char gw[16];
        if (jsonStr(Slice{p.head, got}, "gateway", gw, sizeof gw))
            p.genericGw = parseNodeHex(gw);
    }
    if (!replace) {
        memcpy(p.ids, p.oldIds, sizeof p.ids);
        p.n = p.nOld;
    }
    envelopeForEachClient(json, n, &p, planClientCb);
    if (!p.err && p.addBytes + p.swapBytes + 2 * 4096 > p.store.freeBytes()) // +2: índice e diretório
        p.err = "sem espaco na flash; o cofre nao mudou";
    if (p.err)
        return p.err; // nada foi tocado
    envelopeForEachClient(json, n, &p, writeClientCb);
    if (!p.err && !p.store.setIds(p.ids, p.n))
        p.err = "store write failed";
    // Só agora se apaga: os que saíram do cofre ou, se falhou, os novos que não chegaram a entrar.
    const auto *drop = p.err ? p.ids : p.oldIds, *keep = p.err ? p.oldIds : p.ids;
    const size_t nDrop = p.err ? p.n : p.nOld, nKeep = p.err ? p.nOld : p.n;
    for (size_t i = 0; i < nDrop; i++)
        if (!hasId(keep, nKeep, drop[i]))
            p.store.removeProfile(drop[i]);
    return p.err;
}

bool ServiceVault::importEnvelope(const char *json, size_t n, bool replace, char *err, size_t errCap)
{
    if (!validateEnvelope(json, n, err, errCap))
        return false;
    std::unique_ptr<ImportPlan> plan(new (std::nothrow) ImportPlan(store));
    const char *why = plan ? runImport(*plan, json, n, replace) : "no RAM";
    if (why && errCap) {
        strncpy(err, why, errCap - 1);
        err[errCap - 1] = 0;
    }
    return !why;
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
        strcpy(s->light.id, s->ids[i]); // vale o id do cofre; o do backup pode ser GENERIC_ID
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
