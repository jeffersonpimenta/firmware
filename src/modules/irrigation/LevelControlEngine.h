#pragma once
#include "modules/irrigation/LevelControlTable.h"
#include <stddef.h>
#include <stdint.h>

struct LevelInput {
    bool present = false;     // existe snapshot p/ (sensorNode, sensorIdx)
    bool active = false;      // estado digital corrente
    bool fresh = false;       // atMs do heartbeat dentro de staleTimeoutS
    bool waiting = false;     // gateway recém-iniciado: a estação ainda está no prazo do primeiro heartbeat
};

struct LevelIntent {
    uint8_t ruleId = 0;
    uint8_t zoneId = 0;
    enum class Act : uint8_t { NONE, START, RENEW, STOP, STALE_STOP } act = Act::NONE;
    uint16_t durS = 0;        // START/RENEW
};

// Idade máxima da leitura da boia: tolera um heartbeat perdido (dois intervalos + 30 s de jitter cada + 1 min).
// Acima de 1 h às cegas, só se o operador pedir isso no staleTimeoutS.
constexpr uint32_t LEVEL_STALE_AUTO_MAX_MS = 3600000;
inline uint32_t levelStaleMs(uint16_t staleTimeoutS, uint16_t hbMinutes)
{
    uint32_t hbMs = LEVEL_STALE_AUTO_MAX_MS;
    if (hbMinutes < 29) // daí para cima passaria do teto
        hbMs = 2u * (hbMinutes * 60000u + 30000u) + 60000u;
    const uint32_t askedMs = staleTimeoutS * 1000u;
    return askedMs > hbMs ? askedMs : hbMs;
}

// Mudou a boia, a polaridade ou o alvo: o que a regra vinha fazendo já não vale.
inline bool levelRuleRewired(const LevelRule &a, const LevelRule &b)
{
    return a.sensorNode != b.sensorNode || a.sensorIdx != b.sensorIdx || a.ligaQuandoAtivo != b.ligaQuandoAtivo ||
           a.targetZoneId != b.targetZoneId;
}

class LevelControlEngine {
  public:
    static constexpr uint32_t RENEW_INTERVAL_MS = 60000;
    static constexpr uint16_t HOLD_MIN_S = 600;      // descanso mínimo depois de holdOff()
    static constexpr uint16_t OPEN_CEILING_S = 7200; // == HydraulicGroupEngine::PUMP_CEILING_S
    // inputs[i] corresponde a tbl.ruleAt(i). Escreve até maxOut intents (1 por regra). Devolve a contagem.
    size_t evaluate(const LevelControlTable &tbl, const LevelInput *inputs, size_t nInputs, uint32_t nowMs,
                    LevelIntent *out, size_t maxOut);
    // "Fechar tudo": dá as zonas por desligadas agora; só religa após minOffS (no mínimo HOLD_MIN_S).
    void holdOff(uint32_t nowMs);
    // START/RENEW aceito pelo executor. true = primeira vez neste ciclo (a zona passou a ser desta regra).
    bool noteDriven(uint8_t ruleId);
    // Outra regra ligada mantém esta zona aberta: esta desligar não fecha a bomba da outra.
    bool drivenByOther(const LevelControlTable &tbl, uint8_t ruleId, uint8_t zoneId) const;
    // Regra `old` excluída ou trocada em `tbl`: zera o estado dela. true = feche old.targetZoneId, pois foi esta
    // regra que a abriu e nenhuma outra regra ligada a mantém (essa outra continua vigiando a própria boia).
    bool release(const LevelControlTable &tbl, const LevelRule &old, uint32_t nowMs);

  private:
    struct Rt {
        uint8_t id = 0;
        bool on = false;
        bool driven = false; // o executor abriu a zona neste ciclo (só vale com on)
        bool staleAlerted = false;
        bool bootStopped = false;
        bool held = false;
        uint32_t lastOnMs = 0, lastOffMs = 0, lastRenewMs = 0;
    };
    Rt rt[LevelControlTable::MAX];
    Rt &rtFor(uint8_t id);
    bool drives(uint8_t ruleId) const;
};
