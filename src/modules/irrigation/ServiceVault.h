#pragma once
#include "modules/irrigation/IProfileStore.h"
#include "modules/irrigation/ScratchBuffer.h"
#include "modules/irrigation/ServiceBackup.h"
#include <cstddef>

// Destino de uma saída em pedaços; false = parar (cliente desligou, buffer cheio).
using ChunkSink = bool (*)(void *ctx, const char *data, size_t n);

// SERVICO client vault (§11.2). Owns nothing but the store; all persistence via IProfileStore.
class ServiceVault {
  public:
    static constexpr size_t MAX_CLIENTS = 16;
    static constexpr size_t PROFILE_MAX = ScratchBuffer::SIZE - 1; // cabe o maior cliente de gwBuildBackup

    explicit ServiceVault(IProfileStore &s) : store(s) {}
    // Validate + merge an envelope into the vault. replace=true removes the other clients, only after the new
    // ones are saved. On failure the list of clients stays as it was.
    bool importEnvelope(const char *json, size_t n, bool replace, char *err, size_t errCap);
    // Light metadata for every stored client. → count.
    // LightProfile tem ~712 B: não usar com array na pilha do loop (8 KB); ali serve o forEachClient.
    size_t listClients(IrrigationService::LightProfile *out, size_t maxN);
    // Visita um cliente por vez; cb devolve false para parar. → visitados. *ok=false se faltou RAM.
    size_t forEachClient(void *ctx, bool (*cb)(void *ctx, const IrrigationService::LightProfile &), bool *ok = nullptr);
    bool select(const char *id); // sets active if id exists
    bool activeId(char *out, size_t cap);

    // Anti-replay counters per (client, node), persisted in the separate .seq blob (§11.2).
    uint32_t seqFor(const char *id, uint32_t node); // 0 if unknown
    bool hasSeq(const char *id, uint32_t node);
    void setSeq(const char *id, uint32_t node, uint32_t seq);

    // Compose the multi-client envelope from stored profiles. → bytes written (0 on overflow).
    size_t exportEnvelope(char *buf, size_t cap);
    // Mesmo envelope em pedaços (até PROFILE_MAX cada). false = sink parou, faltou RAM (nada foi enviado)
    // ou há perfil maior que PROFILE_MAX: o que já saiu está incompleto.
    bool exportEnvelope(void *ctx, ChunkSink sink);

    // Store subjacente (8c: writer do servico.jsonl via ServiceController::logService).
    IProfileStore &getStore() { return store; }

  private:
    IProfileStore &store;
};
