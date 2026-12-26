#pragma once
#include <stdint.h>

// Tensão crítica sustentada: hora de fechar tudo enquanto ainda há energia para o pulso das latching.
class BatteryCutoff
{
  public:
    static constexpr uint32_t HOLD_MS = 60000; // ignora a queda de um pulso de válvula ou de um TX
    static constexpr uint16_t HYST_CV = 20;    // 0,2 V para liberar

    // true enquanto as saídas devem ficar fechadas. vbat == 0 = sem leitura: não dispara nem libera.
    bool update(uint16_t vbatCentiV, uint16_t criticalCentiV, uint32_t nowMs)
    {
        if (tripped) {
            if (vbatCentiV >= criticalCentiV + HYST_CV)
                tripped = low = false;
            return tripped;
        }
        if (vbatCentiV == 0 || vbatCentiV >= criticalCentiV) {
            low = false;
            return false;
        }
        if (!low) {
            low = true;
            sinceMs = nowMs;
        }
        tripped = (uint32_t)(nowMs - sinceMs) >= HOLD_MS;
        return tripped;
    }

  private:
    bool low = false;
    bool tripped = false;
    uint32_t sinceMs = 0;
};
