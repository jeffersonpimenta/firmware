#pragma once
#include <stdint.h>

// Bobinas da ponte H. Implementação GPIO fica no módulo; testes usam mock.
class IValveCoils
{
  public:
    virtual ~IValveCoils() = default;
    virtual void drive(uint8_t valve, bool open, bool on) = 0;
};

// Sequencia pulsos latching sem bloquear: uma bobina por vez, com pausa entre pulsos. Quem usa chama
// step() quando request() devolve true e de novo após cada intervalo devolvido, até receber 0.
class ValvePulseQueue
{
  public:
    static constexpr uint8_t MAX = 8;
    static constexpr uint16_t GAP_MS = 20;

    explicit ValvePulseQueue(IValveCoils &coils) : coils(coils) {}
    void setPulseMs(uint16_t ms) { pulseMs = ms ? ms : 1; }
    // Um pedido novo substitui o que ainda espera na mesma válvula. true = fila estava parada.
    bool request(uint8_t valve, bool open);
    uint32_t step(); // ms até a próxima chamada; 0 = parado
    bool busy() const { return state != State::IDLE; }

  private:
    enum class State : uint8_t { IDLE, READY, PULSE, GAP };
    enum class Want : uint8_t { NONE, CLOSE, OPEN };
    IValveCoils &coils;
    State state = State::IDLE;
    Want want[MAX] = {Want::NONE};
    uint8_t curValve = 0;
    bool curOpen = false;
    uint16_t pulseMs = 60;

    bool startNext(Want w);
};
