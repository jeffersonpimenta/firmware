#pragma once
#include <stddef.h>
#include <stdint.h>

// Rastreador de comandos aguardando ACK com retry automático (spec §5.1).
// Array fixo de MAX_PENDING slots; timeout de 8 s; unsigned-subtraction para rollover-safety.
class CommandTracker
{
  public:
    static constexpr size_t MAX_PENDING = 24; // = ZoneTable::MAX: todas as zonas podem fechar juntas
    static constexpr uint32_t ACK_TIMEOUT_MS = 8000;

    struct Retry {
        enum class What : uint8_t { NONE, RESEND, FAILED } what = What::NONE;
        uint32_t node = 0;
        uint8_t zoneId = 0;
        uint8_t action = 0;      // 0 fechar, 1 abrir
        uint16_t durationS = 0;
        uint8_t attemptsLeft = 0;
        uint8_t index = 0; // saída na estação
        uint8_t tipo = 0;  // 0 = válvula, 1 = GPO
        uint8_t origin = 0; // AuditOrigin de quem pediu, para o registro da falha
    };

    // Registra comando em espera. Retorna false se fila está cheia. Substitui a pendência da mesma
    // saída: reenviar um ABRIR antigo depois de um FECHAR reabriria a válvula.
    bool track(uint32_t seq, uint32_t node, uint8_t zoneId, uint8_t action, uint16_t durationS, uint8_t attempts, uint32_t nowMs,
               uint8_t index, uint8_t tipo, uint8_t origin = 0);

    // Pendência em aberto para uma saída (a que track() substituiria).
    bool pendingFor(uint32_t node, uint8_t index, uint8_t tipo, uint8_t &zoneIdOut, uint8_t &actionOut) const;

    // Confirma recebimento do ACK. Retorna true se encontrou e removeu a pendência.
    bool onAck(uint32_t node, uint32_t ackedSeq);

    // Lê zoneId e action de um slot pendente sem removê-lo. Retorna false se não encontrou.
    bool peekZone(uint32_t node, uint32_t seq, uint8_t &zoneIdOut, uint8_t &actionOut) const;

    // Dados de um comando em espera e quando saiu (o último reenvio). false = não encontrado.
    bool peekSent(uint32_t node, uint32_t seq, Retry &out, uint32_t &sentAtMs) const;

    // Desiste de reenviar um ABRIR ainda sem ACK desta saída.
    void dropOpen(uint32_t node, uint8_t index, uint8_t tipo);

    size_t pendingCount() const;

    // Registra reenvio após timeout (chamado após glue reenvia com novo seq).
    // Retorna false se não há slot livre (a perda silenciosa esconderia um comando de segurança).
    bool retrack(uint32_t newSeq, const Retry &r, uint32_t nowMs);

    // Verifica timeout (nowMs - sentAt >= 8000): retorna 1 por chamada.
    // RESEND: removeu slot e devolve attemptsLeft-1 (glue chama retrack com novo seq).
    // FAILED: removeu slot e esgotou attempts (glue alerta).
    // NONE: sem timeout.
    Retry poll(uint32_t nowMs);

  private:
    struct Slot {
        bool inUse = false;
        uint32_t seq = 0;
        uint32_t node = 0;
        uint32_t sentAtMs = 0;
        uint8_t zoneId = 0;
        uint8_t action = 0;
        uint8_t attemptsLeft = 0;
        uint16_t durationS = 0;
        uint8_t index = 0;
        uint8_t tipo = 0;
        uint8_t origin = 0;
    };
    Slot slots[MAX_PENDING];
};
