#pragma once
#include <cstddef>
#include <cstdint>

// §8.5 site survey: beacon-mode state machine. Pure, no hardware.
// A node in beacon mode emits PING_SURVEY (kind=2) every intervalS seconds
// until timeoutS elapses. tick() tells the caller when to emit.
class SurveyBeacon
{
  public:
    void start(uint32_t nowMs, uint16_t intervalS, uint16_t timeoutS, int32_t latE7v, int32_t lonE7v, bool hasCoordV)
    {
        on = true;
        intervalMs = (uint32_t)intervalS * 1000;
        startMs = nowMs;
        timeoutMs = (uint32_t)timeoutS * 1000;
        nextEmitAfterMs = 0; // primeiro beacon imediato
        lat = latE7v;
        lon = lonE7v;
        coord = hasCoordV;
    }
    void stop() { on = false; }
    bool active(uint32_t nowMs) const { return on && (uint32_t)(nowMs - startMs) < timeoutMs; }
    // true no máximo 1×/intervalo enquanto ativo; avança o cronograma; auto-para no timeout.
    bool tick(uint32_t nowMs)
    {
        if (!on)
            return false;
        const uint32_t elapsed = nowMs - startMs; // sem sinal: vale também na virada do millis()
        if (elapsed >= timeoutMs) {
            on = false;
            return false;
        }
        if (elapsed < nextEmitAfterMs)
            return false;
        nextEmitAfterMs += intervalMs ? intervalMs : 1000;
        return true;
    }
    int32_t latE7() const { return lat; }
    int32_t lonE7() const { return lon; }
    bool hasCoord() const { return coord; }

  private:
    bool on = false;
    uint32_t startMs = 0, timeoutMs = 0, nextEmitAfterMs = 0, intervalMs = 0; // prazos relativos a startMs
    int32_t lat = 0, lon = 0;
    bool coord = false;
};
