#pragma once
#include "concurrency/Lock.h"
#include "modules/irrigation/FlashAuditRing.h"
#include "modules/irrigation/StagedFile.h"
#include <atomic>
#include <stddef.h>
#include <stdint.h>

// Tira do loop as gravações em flash: copia os dados para uma fila e uma task de baixa prioridade grava.
// Por arquivo só interessa a versão mais nova. Sem task (nativo, ou sem RAM para criá-la) grava na hora.
class FlashWriter
{
  public:
    using SaveFn = bool (*)(const char *path, const char *tmp, const void *buf, size_t n);
    enum class Step : uint8_t { IDLE, DONE, FAILED };
    static constexpr size_t SLOTS = 16; // um por arquivo persistido, com folga
    static constexpr uint8_t MAX_ATTEMPTS = 3;

    explicit FlashWriter(SaveFn save = stagedFileSave) : saveFn(save) {}
    void attachRing(FlashAuditRing *r) { ring = r; }
    bool start(); // cria a task; false = continua gravando na hora
    void setQueued(bool on) { queued = on; }

    // `path` e `tmp` precisam ser estáticos. true = na fila (ou gravado, se não houver task).
    bool save(const char *path, const char *tmp, const void *buf, size_t n);
    void requestRingFlush();

    Step step(); // executa uma gravação pendente
    // Grava tudo já, na thread de quem chama. Usar antes de reiniciar, dormir ou entrar em OTA.
    bool drain();
    // Reset de fábrica: a partir daqui nada mais é gravado até reiniciar.
    void close();

    size_t pendingBytes() const;
    uint32_t lostWrites() const { return lost; }

  private:
    struct Job {
        const char *path = nullptr; // nullptr = livre
        const char *tmp = nullptr;
        uint8_t *data = nullptr;
        size_t n = 0;
        uint32_t order = 0;
        uint8_t attempts = 0;
    };
    SaveFn saveFn;
    FlashAuditRing *ring = nullptr;
    Job jobs[SLOTS];
    uint32_t nextOrder = 0;
    std::atomic<bool> queued{false};
    std::atomic<bool> ringRequested{false};
    std::atomic<bool> closed{false};
    std::atomic<uint32_t> lost{0};
    mutable concurrency::Lock queueLock; // só RAM: nunca retido durante uma gravação
    concurrency::Lock writeLock;         // um único gravador por vez (task ou drain)
    void *task = nullptr;

    bool enqueue(const char *path, const char *tmp, const void *buf, size_t n);
    Job *find(const char *path);
    void wake();
    static void taskMain(void *self);
};
