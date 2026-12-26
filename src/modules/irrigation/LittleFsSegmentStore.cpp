#include "modules/irrigation/LittleFsSegmentStore.h"
#include "FSCommon.h"
#include "SPILock.h"
#include "concurrency/LockGuard.h"
#include <stdio.h>

void LittleFsSegmentStore::pathOf(size_t seg, char *out, size_t cap) const
{
    snprintf(out, cap, "%s%02u", base, (unsigned)seg);
}

size_t LittleFsSegmentStore::size(size_t seg) const
{
#ifdef FSCom
    char path[48];
    pathOf(seg, path, sizeof(path));
    concurrency::LockGuard g(spiLock);
    if (!FSCom.exists(path))
        return 0;
    auto f = FSCom.open(path, FILE_O_READ);
    if (!f)
        return 0;
    size_t n = f.size();
    f.close();
    return n;
#else
    (void)seg;
    return 0;
#endif
}

bool LittleFsSegmentStore::read(size_t seg, size_t off, void *dst, size_t n) const
{
#ifdef FSCom
    char path[48];
    pathOf(seg, path, sizeof(path));
    concurrency::LockGuard g(spiLock);
    auto f = FSCom.open(path, FILE_O_READ);
    if (!f)
        return false;
    bool ok = f.seek(off) && f.read((uint8_t *)dst, n) == n;
    f.close();
    return ok;
#else
    (void)seg;
    (void)off;
    (void)dst;
    (void)n;
    return false;
#endif
}

bool LittleFsSegmentStore::append(size_t seg, const void *src, size_t n)
{
#ifdef FSCom
    char path[48];
    pathOf(seg, path, sizeof(path));
    concurrency::LockGuard g(spiLock);
    auto f = FSCom.open(path, "a");
    if (!f)
        return false;
    size_t w = f.write((const uint8_t *)src, n);
    f.close();
    return w == n;
#else
    (void)seg;
    (void)src;
    (void)n;
    return false;
#endif
}

bool LittleFsSegmentStore::reset(size_t seg)
{
#ifdef FSCom
    char path[48];
    pathOf(seg, path, sizeof(path));
    concurrency::LockGuard g(spiLock);
    return !FSCom.exists(path) || FSCom.remove(path);
#else
    (void)seg;
    return false;
#endif
}
