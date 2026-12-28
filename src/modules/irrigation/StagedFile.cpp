#include "modules/irrigation/StagedFile.h"
#include "DebugConfiguration.h"
#include "FSCommon.h"
#include "SPILock.h"
#include "concurrency/LockGuard.h"

#ifdef FSCom
// O rádio usa o mesmo spiLock: grava em pedaços e solta o lock entre eles.
static constexpr size_t CHUNK = 512;

static void letOthersRun()
{
#if defined(ARCH_ESP32)
    vTaskDelay(1); // só soltar o lock não basta: quem o solta volta a pegá-lo antes de quem esperava
#endif
}

static void removeLocked(const char *path)
{
    concurrency::LockGuard g(spiLock);
    FSCom.remove(path);
}
#endif

bool stagedFileSave(const char *path, const char *tmp, const void *buf, size_t n)
{
#ifdef FSCom
    File f = [&] {
        concurrency::LockGuard g(spiLock);
        File opened = FSCom.open(tmp, FILE_O_WRITE);
#if defined(ARCH_ESP32)
        if (opened)
            opened.setBufferSize(CHUNK); // com o buffer padrão tudo seria gravado de uma vez no close()
#endif
        return opened;
    }();
    if (!f)
        return false;
    size_t w = 0;
    while (w < n) {
        letOthersRun();
        size_t len = n - w < CHUNK ? n - w : CHUNK;
        concurrency::LockGuard g(spiLock);
        if (f.write((const uint8_t *)buf + w, len) != len)
            break;
        w += len;
    }
    letOthersRun();
    bool ok = w == n;
    {
        concurrency::LockGuard g(spiLock);
        f.close();
        if (ok) { // flash cheia: o último pedaço pode falhar só no close(), que não avisa
            File check = FSCom.open(tmp, FILE_O_READ);
            ok = check && check.size() == n;
            if (check)
                check.close();
        }
    }
    if (!ok) {
        removeLocked(tmp);
        return false;
    }
    letOthersRun();
    if (!renameFile(tmp, path)) {
        LOG_ERROR("Irrigation rename failed: %s", path);
        removeLocked(tmp);
        return false;
    }
    return true;
#else
    (void)path;
    (void)tmp;
    (void)buf;
    (void)n;
    return false;
#endif
}

size_t stagedFileLoad(const char *path, const char *tmp, void *buf, size_t cap)
{
#ifdef FSCom
    bool haveFile, haveTmp;
    {
        concurrency::LockGuard g(spiLock);
        haveFile = FSCom.exists(path);
        haveTmp = !haveFile && FSCom.exists(tmp);
    }
    if (!haveFile) {
        if (!haveTmp || !renameFile(tmp, path))
            return 0;
        LOG_WARN("Irrigation: recovered %s from staged copy", path);
    }
    concurrency::LockGuard g(spiLock);
    auto f = FSCom.open(path, FILE_O_READ);
    if (!f)
        return 0;
    size_t n = f.read((uint8_t *)buf, cap);
    f.close();
    return n;
#else
    (void)path;
    (void)tmp;
    (void)buf;
    (void)cap;
    return 0;
#endif
}
