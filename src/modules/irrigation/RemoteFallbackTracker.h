#pragma once
#include <stdint.h>
#include "IrrigationSettings.h" // MAX_DIGITAL_IN

// Rastreia, por entrada-botão, um gatilho pendente que vira comando direto (P2P
// fallback) se o gateway não responder (ACK/NACK do gatilho) dentro de windowMs. Puro.
class RemoteFallbackTracker {
  public:
    static constexpr uint8_t NONE = 0xFF;
    explicit RemoteFallbackTracker(uint32_t windowMs) : window(windowMs) {}
    void setWindow(uint32_t windowMs) { window = windowMs; }

    // seq = gatilho enviado ao gateway; 0 = nada foi enviado (sem reenvio nem resposta a esperar).
    void arm(uint8_t idx, uint32_t nowMs, uint32_t seq = 0)
    {
        if (idx >= IrrigationSettings::MAX_DIGITAL_IN)
            return;
        slots[idx].armed = true;
        slots[idx].noDirect = false;
        slots[idx].dueMs = nowMs + window;
        slots[idx].resendMs = nowMs + window / 2;
        slots[idx].resend = seq != 0;
        slots[idx].seq = seq;
    }
    // Resposta do gateway ao gatilho `seq`: desarma e devolve a entrada. NONE = não é o acionamento em espera.
    uint8_t answer(uint32_t seq)
    {
        for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
            if (seq != 0 && slots[i].armed && slots[i].seq == seq) {
                slots[i].armed = false;
                return i;
            }
        return NONE;
    }
    // Entrada sem resposta na metade do prazo: repetir o gatilho UMA vez, com o mesmo `seq`. NONE = nenhuma.
    uint8_t takeResend(uint32_t nowMs, uint32_t &seq)
    {
        for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++)
            if (slots[i].armed && slots[i].resend && (int32_t)(nowMs - slots[i].resendMs) >= 0) {
                slots[i].resend = false;
                seq = slots[i].seq;
                return i;
            }
        return NONE;
    }
    // O gateway está vivo (REMOTE_LED): nenhum comando direto sai, mas a resposta ao gatilho segue esperada.
    void cancelDirect()
    {
        for (auto &s : slots)
            s.noDirect = true;
    }
    // Preenche out[] com índices expirados (dispara 1×), limpando-os. Retorna a contagem.
    size_t takeExpired(uint32_t nowMs, uint8_t *out, size_t cap)
    {
        size_t k = 0;
        for (uint8_t i = 0; i < IrrigationSettings::MAX_DIGITAL_IN; i++) {
            if (slots[i].armed && (int32_t)(nowMs - slots[i].dueMs) >= 0) {
                slots[i].armed = false;
                if (!slots[i].noDirect && k < cap)
                    out[k++] = i;
            }
        }
        return k;
    }

  private:
    struct Slot {
        bool armed = false;
        bool resend = false;
        bool noDirect = false; // vencido o prazo, só desarma
        uint32_t dueMs = 0;
        uint32_t resendMs = 0;
        uint32_t seq = 0;
    };
    uint32_t window;
    Slot slots[IrrigationSettings::MAX_DIGITAL_IN];
};

// Gateway: respostas dadas há pouco. Um gatilho repetido (mesmo seq) recebe a mesma resposta, sem acionar de novo.
class RemoteAnswerCache
{
  public:
    static constexpr size_t MAX = 8;
    static constexpr uint32_t KEEP_MS = 30000; // cobre o reenvio; replay antigo continua sem resposta

    void put(uint32_t node, uint32_t seq, uint8_t reason, uint32_t nowMs)
    {
        Entry &e = entries[next];
        next = (next + 1) % MAX;
        e.node = node;
        e.seq = seq;
        e.reason = reason;
        e.atMs = nowMs;
    }
    bool find(uint32_t node, uint32_t seq, uint32_t nowMs, uint8_t &reason) const
    {
        for (const auto &e : entries)
            if (node != 0 && e.node == node && e.seq == seq && (uint32_t)(nowMs - e.atMs) < KEEP_MS) {
                reason = e.reason;
                return true;
            }
        return false;
    }

  private:
    struct Entry {
        uint32_t node = 0; // 0 = vazio
        uint32_t seq = 0;
        uint32_t atMs = 0;
        uint8_t reason = 0; // NackReason
    };
    Entry entries[MAX];
    size_t next = 0;
};
