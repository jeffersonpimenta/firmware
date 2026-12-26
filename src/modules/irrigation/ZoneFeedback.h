#pragma once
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
