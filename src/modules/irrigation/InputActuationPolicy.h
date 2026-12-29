#pragma once
#include <stdint.h>

// OFF (não DISABLED): DISABLED é macro do esp32-hal-gpio.h (modo de interrupção) e colidiria.
enum class InputMode : uint8_t { OFF = 0, FOLLOW, EDGE_BOTH, EDGE_TOGGLE, EDGE_OPEN, EDGE_CLOSE, REPORT };
// REPORT: não aciona nada aqui. O estado vai ao gateway, para uma regra de nível.

// Avaliador puro de UMA entrada digital. Aplica polaridade, debounce (dependente
// do modo), detecção de nível/borda e renovação periódica (FOLLOW). Fonte única de
// acionamento por GPIO. Testável sem GPIO.
class InputActuationPolicy
{
  public:
    enum class Intent : uint8_t { NONE, OPEN, CLOSE, TOGGLE };
    static constexpr uint32_t DEBOUNCE_EDGE_MS = 50;
    static constexpr uint32_t DEBOUNCE_LEVEL_MS = 100;
    static constexpr uint32_t DEBOUNCE_REPORT_MS = 200; // boia balança com a água
    static constexpr uint32_t RENEW_MS = 60000;

    // Cada renovação custa até 4 mensagens no ar. Zona aberta: a cada 1/3 do prazo dela, para tolerar duas perdidas.
    // Pedido ainda não aceito, ou prazo desconhecido (0): a cada RENEW_MS.
    static uint32_t renewInterval(uint32_t durationS, bool accepted)
    {
        if (!accepted || durationS == 0)
            return RENEW_MS;
        const uint32_t ms = durationS * 1000u / 3u;
        return ms < RENEW_MIN_MS ? RENEW_MIN_MS : ms;
    }
    static constexpr uint32_t RENEW_MIN_MS = 20000;

    void configure(InputMode mode, bool activeLow);
    void setRenewInterval(uint32_t ms) { _renewMs = ms; }
    Intent update(bool rawHigh, uint32_t nowMs);
    bool active() const { return _stable; }
    bool known() const { return _baseline; } // já há uma leitura estável desde configure(); não vale para FOLLOW
    InputMode mode() const { return _mode; }

  private:
    // Returns the debounce threshold for the current mode.
    // update() returns NONE immediately for DISABLED, so that path never reads this.
    uint32_t debounceMs() const
    {
        return _mode == InputMode::FOLLOW ? DEBOUNCE_LEVEL_MS : _mode == InputMode::REPORT ? DEBOUNCE_REPORT_MS : DEBOUNCE_EDGE_MS;
    }
    InputMode _mode = InputMode::OFF;
    bool _activeLow = false;
    bool _lastRaw = false; // último "pressed" visto (pós-polaridade)
    uint32_t _sinceMs = 0; // quando o raw mudou
    bool _stable = false;  // pós-debounce
    bool _baseline = false; // já há um nível de referência desde configure()
    bool _armed = true;    // p/ EDGE_TOGGLE/OPEN/CLOSE: rearma ao soltar
    uint32_t _lastRenewMs = 0;
    uint32_t _renewMs = RENEW_MS;
};
