#pragma once
#include <stdint.h>

// Saída de nível (relé/MOSFET). Implementação GPIO fica no módulo; testes usam mock.
class IGpoDriver
{
  public:
    virtual ~IGpoDriver() = default;
    virtual void set(uint8_t index, bool on) = 0;
};

class GpoController
{
  public:
    static constexpr uint8_t MAX_GPO = 2;

    static constexpr uint16_t REMOTE_MAX_ON_S = 120 * 60; // teto quando o rádio liga sem duração

    enum class Result : uint8_t { OK, INVALID_ID, BLOCKED };

    GpoController(IGpoDriver &driver, uint8_t numGpos);

    // action: 1 = ligar, 0 = desligar. durationS==0 ao ligar = biestável (§8.11).
    Result command(uint8_t id, uint8_t action, uint16_t durationS, uint32_t nowMs);
    void tick(uint32_t nowMs); // desliga temporizados expirados
    void allOff();             // modo seguro / factory reset
    bool isOn(uint8_t id) const { return id < numGpos && slots[id].on; }
    uint32_t remainingS(uint8_t id, uint32_t nowMs) const; // até desligar sozinho; 0 = desligado ou biestável
    uint8_t states() const;
    void setBlocked(uint8_t mask) { blocked = mask; } // intertravamento local: impede ligar e renovar
    void setNumGpos(uint8_t n); // reconfig runtime: encolher desliga as removidas

  private:
    struct Slot {
        bool on = false;
        uint32_t offAtMs = 0; // 0 = biestável (sentinela)
    };
    IGpoDriver &driver;
    uint8_t numGpos;
    uint8_t blocked = 0;
    Slot slots[MAX_GPO];
};

// Biestável só pelo portal local, com confirmação. Pelo rádio, ligar sem duração recebe o teto compilado.
inline uint16_t remoteGpoDuration(uint8_t action, uint16_t durationS)
{
    return (action && durationS == 0) ? GpoController::REMOTE_MAX_ON_S : durationS;
}
