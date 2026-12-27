#pragma once
#include <stdint.h>

// Quando consultar a previsão: uma vez após o boot, nas horas configuradas, e de novo após falha com
// espera crescente. Sem rede nem relógio próprios.
class WeatherPollSchedule
{
  public:
    static constexpr uint32_t RETRY_MIN_MS = 60000;
    static constexpr uint32_t RETRY_MAX_MS = 3600000;

    bool due(uint32_t nowLocalSecs, uint32_t nowMs, uint8_t hourA, uint8_t hourB);
    void onResult(bool ok, uint32_t nowMs);
    void request(); // consulta no próximo due(), sem esperar hora marcada nem retentativa

  private:
    bool pending = true; // boot: ainda sem previsão
    uint32_t lastKey = 0;
    uint32_t waitMs = 0; // 0 = sem falha recente
    uint32_t failedAtMs = 0;
};
