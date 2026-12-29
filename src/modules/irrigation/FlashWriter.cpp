#include "modules/irrigation/FlashWriter.h"
#include "DebugConfiguration.h"
#include "concurrency/LockGuard.h"
#include "configuration.h"
#include <stdlib.h>
#include <string.h>

#if defined(ARCH_ESP32)
static constexpr uint32_t TASK_STACK = 4096;
// Core 0, a mais baixa acima da idle: em 0, o handshake TLS da previsão a deixaria parada segurando o spiLock.
static constexpr UBaseType_t TASK_PRIORITY = 1;
static constexpr uint32_t RETRY_DELAY_MS = 1000;
#endif

bool FlashWriter::start()
{
#if defined(ARCH_ESP32)
    if (task)
        return true;
    TaskHandle_t h = nullptr;
    if (xTaskCreatePinnedToCore(taskMain, "irrigFlash", TASK_STACK, this, TASK_PRIORITY, &h, 0) != pdPASS) {
        LOG_ERROR("Irrigation: no RAM for flash task, saving inline");
        return false;
    }
    task = h;
    queued = true;
    return true;
#else
    return false;
#endif
}

void FlashWriter::taskMain(void *self)
{
#if defined(ARCH_ESP32)
    FlashWriter *w = static_cast<FlashWriter *>(self);
    for (;;) {
        Step s = w->step();
        if (s == Step::IDLE)
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        else if (s == Step::FAILED)
            vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
    }
#else
    (void)self;
#endif
}

void FlashWriter::wake()
{
#if defined(ARCH_ESP32)
    if (task)
        xTaskNotifyGive((TaskHandle_t)task);
#endif
}

FlashWriter::Job *FlashWriter::find(const char *path)
{
    for (Job &j : jobs)
        if (j.path && strcmp(j.path, path) == 0)
            return &j;
    return nullptr;
}

bool FlashWriter::enqueue(const char *path, const char *tmp, const void *buf, size_t n)
{
    concurrency::LockGuard g(&queueLock);
    Job *j = find(path);
    if (!j) {
        for (Job &k : jobs)
            if (!k.path) {
                j = &k;
                break;
            }
        if (!j)
            return false;
    }
    if (!j->path || j->n != n) {
        uint8_t *copy = (uint8_t *)malloc(n);
        if (!copy)
            return false;
        free(j->data);
        j->data = copy;
        j->n = n;
    }
    if (!j->path)
        j->order = nextOrder++;
    j->path = path;
    j->tmp = tmp;
    j->attempts = 0;
    memcpy(j->data, buf, n);
    return true;
}

bool FlashWriter::save(const char *path, const char *tmp, const void *buf, size_t n)
{
    if (n == 0 || closed)
        return false;
    if (queued) {
        if (enqueue(path, tmp, buf, n)) {
            wake();
            return true;
        }
        LOG_WARN("Irrigation: flash queue full, saving %s inline", path);
        drain(); // uma versão antiga na fila não pode sobrescrever esta
    }
    concurrency::LockGuard g(&writeLock);
    if (closed) // close() pode ter chegado durante a espera
        return false;
    if (saveFn(path, tmp, buf, n))
        return true;
    lost++;
    return false;
}

void FlashWriter::requestRingFlush()
{
    ringRequested = true;
    if (queued)
        wake();
    else
        step();
}

FlashWriter::Step FlashWriter::step()
{
    concurrency::LockGuard w(&writeLock);
    if (closed)
        return Step::IDLE;
    if (ringRequested.exchange(false) && ring)
        return ring->flush() ? Step::DONE : Step::FAILED;

    Job job;
    {
        concurrency::LockGuard g(&queueLock);
        Job *first = nullptr;
        for (Job &j : jobs)
            if (j.path && (!first || (int32_t)(j.order - first->order) < 0))
                first = &j;
        if (!first)
            return Step::IDLE;
        job = *first;
        *first = Job();
    }
    if (saveFn(job.path, job.tmp, job.data, job.n)) {
        free(job.data);
        return Step::DONE;
    }

    job.attempts++;
    concurrency::LockGuard g(&queueLock);
    if (!find(job.path)) { // senão chegou versão mais nova: esta já não interessa
        if (job.attempts < MAX_ATTEMPTS) {
            for (Job &j : jobs)
                if (!j.path) {
                    j = job;
                    return Step::FAILED;
                }
        }
        lost++;
        LOG_ERROR("Irrigation: could not save %s", job.path);
    }
    free(job.data);
    return Step::FAILED;
}

bool FlashWriter::drain()
{
    if (closed)
        return true;
    const uint32_t before = lost;
    bool ok = true;
    if (ring) {
        concurrency::LockGuard w(&writeLock);
        ringRequested = false;
        ok = ring->flush();
    }
    while (step() != Step::IDLE)
        ;
    return ok && lost == before;
}

void FlashWriter::close()
{
    concurrency::LockGuard w(&writeLock); // espera a gravação em curso
    closed = true;
    concurrency::LockGuard g(&queueLock);
    for (Job &j : jobs) {
        free(j.data);
        j = Job();
    }
}

size_t FlashWriter::pendingBytes() const
{
    concurrency::LockGuard g(&queueLock);
    size_t total = 0;
    for (const Job &j : jobs)
        total += j.path ? j.n : 0;
    return total;
}
