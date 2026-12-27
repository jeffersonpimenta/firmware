#include "modules/irrigation/LittleFsProfileStore.h"
#include "FSCommon.h"
#include "SPILock.h"
#include "concurrency/LockGuard.h"
#include "modules/irrigation/ScratchBuffer.h"
#include "modules/irrigation/StagedFile.h"
#include <stdio.h>
#include <string.h>

#ifdef FSCom

static bool fsWrite(const char *path, const void *buf, size_t n)
{
    char tmp[84];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    return stagedFileSave(path, tmp, buf, n);
}

static bool fsRead(const char *path, void *buf, size_t cap, size_t &outN)
{
    char tmp[84];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    outN = stagedFileLoad(path, tmp, buf, cap);
    return outN > 0;
}

static void joinPath(char *dst, size_t cap, const char *base, const char *id, const char *ext)
{
    snprintf(dst, cap, "%s/%s%s", base, id, ext);
}

// Texto do índice montado no próprio array: cada linha cabe nos 32 bytes da sua entrada, sem segundo buffer.
static size_t packIndex(char (*ids)[32], size_t k, const char *skip)
{
    char *out = reinterpret_cast<char *>(ids);
    size_t o = 0;
    for (size_t i = 0; i < k; i++) {
        const char *id = out + i * 32;
        if (skip && strcmp(id, skip) == 0)
            continue;
        size_t len = strlen(id);
        memmove(out + o, id, len);
        out[o + len] = '\n';
        o += len + 1;
    }
    return o;
}

// Últimos `cap` bytes do arquivo; cut = começou no meio. Chamar com o spiLock retido.
static size_t readTailLocked(const char *path, char *dst, size_t cap, bool &cut)
{
    cut = false;
    if (!FSCom.exists(path))
        return 0;
    auto f = FSCom.open(path, FILE_O_READ);
    if (!f)
        return 0;
    size_t sz = f.size();
    if (sz > cap) {
        cut = true;
        f.seek(sz - cap);
    }
    size_t n = f.read((uint8_t *)dst, cap);
    f.close();
    return n <= cap ? n : 0;
}

#endif // FSCom

void LittleFsProfileStore::ensureDir()
{
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    FSCom.mkdir(base_);
#endif
}

size_t LittleFsProfileStore::listIds(char ids[][32], size_t maxIds)
{
#ifdef FSCom
    char idx[64];
    joinPath(idx, sizeof idx, base_, "index", "");
    char buf[MAX_IDS * 32 + 1];
    size_t n = 0;
    if (!fsRead(idx, buf, sizeof buf - 1, n))
        return 0;
    buf[n] = 0;
    size_t count = 0;
    char *line = strtok(buf, "\n");
    while (line && count < maxIds) {
        if (line[0]) {
            strncpy(ids[count], line, 31);
            ids[count][31] = 0;
            count++;
        }
        line = strtok(nullptr, "\n");
    }
    return count;
#else
    (void)ids;
    (void)maxIds;
    return 0;
#endif
}

bool LittleFsProfileStore::readProfile(const char *id, char *buf, size_t cap, size_t &outN)
{
#ifdef FSCom
    char path[80];
    joinPath(path, sizeof path, base_, id, ".json");
    return fsRead(path, buf, cap, outN);
#else
    (void)id;
    (void)buf;
    (void)cap;
    (void)outN;
    return false;
#endif
}

bool LittleFsProfileStore::writeProfile(const char *id, const char *buf, size_t n)
{
#ifdef FSCom
    char path[80];
    joinPath(path, sizeof path, base_, id, ".json");
    if (!fsWrite(path, buf, n))
        return false;
    if (!indexAdd(id)) { // fora do índice o arquivo ficaria órfão na flash
        concurrency::LockGuard g(spiLock);
        FSCom.remove(path);
        return false;
    }
    return true;
#else
    (void)id;
    (void)buf;
    (void)n;
    return false;
#endif
}

bool LittleFsProfileStore::removeProfile(const char *id)
{
#ifdef FSCom
    // Os .tmp saem primeiro: um que sobrasse seria "recuperado" como bom na próxima leitura.
    static const char *const EXTS[] = {".json.tmp", ".seq.tmp", ".json", ".seq"};
    for (const char *ext : EXTS) {
        char path[80];
        joinPath(path, sizeof path, base_, id, ext);
        concurrency::LockGuard g(spiLock);
        if (FSCom.exists(path))
            FSCom.remove(path);
    }
    indexRemove(id);
    return true;
#else
    (void)id;
    return false;
#endif
}

bool LittleFsProfileStore::readSeq(const char *id, uint8_t *buf, size_t cap, size_t &outN)
{
#ifdef FSCom
    char path[80];
    joinPath(path, sizeof path, base_, id, ".seq");
    return fsRead(path, buf, cap, outN);
#else
    (void)id;
    (void)buf;
    (void)cap;
    (void)outN;
    return false;
#endif
}

bool LittleFsProfileStore::writeSeq(const char *id, const uint8_t *buf, size_t n)
{
#ifdef FSCom
    char path[80];
    joinPath(path, sizeof path, base_, id, ".seq");
    return fsWrite(path, buf, n);
#else
    (void)id;
    (void)buf;
    (void)n;
    return false;
#endif
}

bool LittleFsProfileStore::getActive(char *out, size_t cap)
{
#ifdef FSCom
    char path[80];
    joinPath(path, sizeof path, base_, "active", "");
    size_t n = 0;
    if (!fsRead(path, out, cap - 1, n) || n == 0)
        return false;
    out[n] = 0;
    return true;
#else
    (void)out;
    (void)cap;
    return false;
#endif
}

bool LittleFsProfileStore::setActive(const char *id)
{
#ifdef FSCom
    char path[80];
    joinPath(path, sizeof path, base_, "active", "");
    return fsWrite(path, id, strlen(id));
#else
    (void)id;
    return false;
#endif
}

bool LittleFsProfileStore::appendLog(const char *line)
{
#ifdef FSCom
    char path[80];
    snprintf(path, sizeof path, "%s/servico.jsonl", base_);
    concurrency::LockGuard g(spiLock);
    auto f = FSCom.open(path, "a");
    if (!f)
        return false;
    f.write((const uint8_t *)line, strlen(line));
    f.write((const uint8_t *)"\n", 1);
    size_t sz = f.size(); // pode ainda não contar esta linha
    f.close();
    if (sz >= LOG_MAX) {
        char old[84];
        snprintf(old, sizeof old, "%s.old", path);
        // rename direto: renameFile() pegaria o spiLock de novo. Log gigante de firmware antigo é descartado.
        if (sz > 2 * LOG_MAX || !FSCom.rename(path, old))
            FSCom.remove(path);
    }
    return true;
#else
    (void)line;
    return false;
#endif
}

void LittleFsProfileStore::LogReader::forEachLine(size_t maxLines, void *ctx, void (*cb)(void *, const char *))
{
#ifdef FSCom
    char path[80];
    snprintf(path, sizeof path, "%s/servico.jsonl", s->base_);
    char old[84];
    snprintf(old, sizeof old, "%s.old", path);
    ScratchBuffer scratch;
    char *buf = scratch.data();
    if (!buf)
        return;
    const size_t CAP = ScratchBuffer::SIZE - 1;
    size_t n;
    bool cut;
    {
        concurrency::LockGuard g(spiLock);
        n = readTailLocked(path, buf, CAP, cut);
        if (n < CAP) { // logo após a rotação o atual é curto: completa com o fim do .old
            size_t room = CAP - n;
            memmove(buf + room, buf, n);
            size_t m = readTailLocked(old, buf, room, cut);
            memmove(buf + m, buf + room, n);
            n += m;
        }
    }
    buf[n] = 0;
    char *p = buf;
    if (cut) { // descarta 1ª linha parcial
        char *nl = strchr(p, '\n');
        if (nl)
            p = nl + 1;
    }
    const size_t MAX_LINES = 128;
    char *lines[MAX_LINES]; // circular: linhas a mais tiram as mais antigas, não as recentes
    size_t cnt = 0;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (!nl) {
            lines[cnt++ % MAX_LINES] = p;
            break;
        }
        *nl = 0;
        if (*p)
            lines[cnt++ % MAX_LINES] = p;
        p = nl + 1;
    }
    if (maxLines > MAX_LINES)
        maxLines = MAX_LINES;
    size_t start = (cnt > maxLines) ? cnt - maxLines : 0;
    for (size_t i = start; i < cnt; i++)
        cb(ctx, lines[i % MAX_LINES]);
#else
    (void)maxLines;
    (void)ctx;
    (void)cb;
#endif
}

bool LittleFsProfileStore::indexAdd(const char *id)
{
#ifdef FSCom
    char ids[MAX_IDS][32];
    size_t k = listIds(ids, MAX_IDS);
    for (size_t i = 0; i < k; i++)
        if (strcmp(ids[i], id) == 0)
            return true; // already present
    if (k == MAX_IDS)
        return false;
    strncpy(ids[k], id, 31);
    ids[k][31] = 0;
    char idx[64];
    joinPath(idx, sizeof idx, base_, "index", "");
    size_t n = packIndex(ids, k + 1, nullptr);
    return fsWrite(idx, ids, n);
#else
    (void)id;
    return false;
#endif
}

void LittleFsProfileStore::indexRemove(const char *id)
{
#ifdef FSCom
    char ids[MAX_IDS][32];
    size_t k = listIds(ids, MAX_IDS);
    char idx[64];
    joinPath(idx, sizeof idx, base_, "index", "");
    size_t n = packIndex(ids, k, id);
    fsWrite(idx, ids, n);
#else
    (void)id;
#endif
}
