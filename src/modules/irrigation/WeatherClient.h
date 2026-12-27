#pragma once
#include "modules/irrigation/WeatherConfig.h"
#include "modules/irrigation/WeatherForecast.h"
#include "modules/irrigation/WeatherPollSchedule.h"
#include <atomic>
#include <stdint.h>

// Cliente de rede da Open-Meteo. A consulta corre numa task própria (DNS + TLS levam segundos) e o
// resultado é recolhido por tick(). No nativo vira no-op.
class WeatherClient
{
  public:
    // Chamar ~1×/s. Inicia as consultas agendadas e recolhe a que terminou. true = `out` atualizado.
    bool tick(const WeatherConfig &cfg, uint32_t nowLocalSecs, bool staUp, WeatherCache &out);
    // Inicia uma consulta já (botão "Atualizar"). true = em curso; o resultado chega por tick().
    bool startPoll(const WeatherConfig &cfg);
    // A config mudou: consulta no próximo tick. newPlace = o resultado em curso é do local antigo, descarta-o.
    void requestPoll(bool newPlace);

  private:
    enum class State : uint8_t { IDLE, RUNNING, DONE };
    WeatherPollSchedule schedule;
    // A task só toca em path/result/error enquanto RUNNING; o loop, só fora disso.
    std::atomic<State> state{State::IDLE};
    char path[400] = {0};
    WeatherCache result;
    const char *error = nullptr; // nullptr = sucesso
    bool discard = false;        // só o loop: ignorar a consulta em curso

    static void taskMain(void *self);
    void fetch();
};
