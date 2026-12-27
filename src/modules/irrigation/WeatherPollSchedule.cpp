#include "WeatherPollSchedule.h"

bool WeatherPollSchedule::due(uint32_t nowLocalSecs, uint32_t nowMs, uint8_t hourA, uint8_t hourB)
{
    uint32_t key = nowLocalSecs / 3600; // hora absoluta: muda a cada ocorrência
    uint32_t hour = key % 24;
    if (key != lastKey) {
        lastKey = key;
        if (hour == hourA || hour == hourB)
            pending = true;
    }
    return pending && (waitMs == 0 || (uint32_t)(nowMs - failedAtMs) >= waitMs);
}

void WeatherPollSchedule::request()
{
    pending = true;
    waitMs = 0;
}

void WeatherPollSchedule::onResult(bool ok, uint32_t nowMs)
{
    if (ok) {
        pending = false;
        waitMs = 0;
        return;
    }
    pending = true;
    failedAtMs = nowMs;
    waitMs = waitMs == 0 ? RETRY_MIN_MS : waitMs * 2;
    if (waitMs > RETRY_MAX_MS)
        waitMs = RETRY_MAX_MS;
}
