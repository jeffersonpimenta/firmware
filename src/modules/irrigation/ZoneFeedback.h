#pragma once
#include "modules/irrigation/GatewayTables.h" // ZoneTable::MAX
#include <stdint.h>

// Liga o LED de confirmação ao ACK (ou falha) da zona que o botão local acionou.
class ZoneFeedback
{
  public:
    static constexpr uint32_t WINDOW_MS = 60000; // cobre reenvios e a sequência de bomba

    void arm(uint8_t zoneId, uint32_t nowMs)
    {
        zone = zoneId;
        sinceMs = nowMs;
    }
    void clear() { zone = 0; }
    // true = a resposta é da zona esperada e chegou a tempo (consome a espera).
    bool resolve(uint8_t zoneId, uint32_t nowMs)
    {
        if (zone == 0 || zoneId != zone)
            return false;
        zone = 0;
        return (uint32_t)(nowMs - sinceMs) < WINDOW_MS;
    }

  private:
    uint8_t zone = 0; // 0 = nada pendente
    uint32_t sinceMs = 0;
};

struct ZoneLive {
    bool open = false;
    uint32_t remainS = 0; // 0 = fechada ou prazo desconhecido
};

// Quando cada zona REMOTA fecha sozinha, contado a partir do ABRIR que a estação confirmou. Só RAM.
class ZoneTimers
{
  public:
    // Tolerância entre o prazo daqui e o relógio da estação antes de crer num "aberta" posterior ao prazo.
    static constexpr uint32_t GRACE_MS = 15000;

    // ABRIR (ou renovação) confirmado: sentMs = envio do comando que a estação acatou.
    void start(uint8_t zoneId, uint32_t sentMs, uint32_t durationS)
    {
        Slot *s = find(zoneId);
        if (!s)
            s = find(0);
        if (!s || zoneId == 0)
            return;
        *s = Slot{zoneId, false, sentMs + durationS * 1000u};
    }
    void clear(uint8_t zoneId)
    {
        if (Slot *s = zoneId ? find(zoneId) : nullptr)
            *s = Slot{};
    }
    void clearAll()
    {
        for (auto &s : slots)
            s = Slot{};
    }
    // Chamar a cada tick: marca os prazos vencidos antes que a volta do millis() os faça parecer futuros.
    void tick(uint32_t nowMs)
    {
        for (auto &s : slots)
            if (s.zoneId && (int32_t)(nowMs - s.endMs) >= 0)
                s.expired = true;
    }
    // Estado relatado pela estação. Aberta bem depois do prazo = reaberta por outra via: prazo desconhecido.
    void observe(uint8_t zoneId, bool open, uint32_t nowMs)
    {
        const Slot *s = zoneId ? find(zoneId) : nullptr;
        if (s && (!open || (expired(zoneId, nowMs) && (uint32_t)(nowMs - s->endMs) >= GRACE_MS)))
            clear(zoneId);
    }
    bool expired(uint8_t zoneId, uint32_t nowMs) const
    {
        const Slot *s = zoneId ? find(zoneId) : nullptr;
        return s && (s->expired || (int32_t)(nowMs - s->endMs) >= 0);
    }
    // A estação fecha no prazo sem avisar: vencido, a zona conta como fechada até o próximo relato.
    ZoneLive live(uint8_t zoneId, bool reportedOpen, uint32_t nowMs) const
    {
        if (!reportedOpen || expired(zoneId, nowMs))
            return {};
        const Slot *s = zoneId ? find(zoneId) : nullptr;
        return {true, s ? (s->endMs - nowMs + 999) / 1000 : 0};
    }

  private:
    struct Slot {
        uint8_t zoneId = 0; // 0 = livre
        bool expired = false;
        uint32_t endMs = 0;
        Slot() = default;
        Slot(uint8_t id, bool exp, uint32_t end) : zoneId(id), expired(exp), endMs(end) {}
    };
    Slot *find(uint8_t zoneId)
    {
        for (auto &s : slots)
            if (s.zoneId == zoneId)
                return &s;
        return nullptr;
    }
    const Slot *find(uint8_t zoneId) const { return const_cast<ZoneTimers *>(this)->find(zoneId); }
    Slot slots[ZoneTable::MAX];
};
