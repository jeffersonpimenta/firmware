#pragma once
#include "modules/irrigation/IrrigationProtocol.h"
#include <stdint.h>

// Detector de borda de subida com debounce, para botoeiras (entradas digitais).
// raw = nível lógico JÁ com polaridade aplicada (true = pressionado). update() retorna
// true UMA vez por borda de subida confirmada; rearma só após ler estável em baixo.
class RemoteButtonEdge {
  public:
    static constexpr uint32_t DEBOUNCE_MS = 50;
    bool update(bool raw, uint32_t nowMs)
    {
        if (raw != lastRaw) { lastRaw = raw; sinceMs = nowMs; }
        if ((uint32_t)(nowMs - sinceMs) >= DEBOUNCE_MS && raw != stable) {
            stable = raw;
            if (stable) { // borda de subida estável
                if (armed) { armed = false; return true; }
            } else {
                armed = true; // soltou → rearma
            }
        }
        return false;
    }

  private:
    bool stable = false;
    bool lastRaw = false;
    uint32_t sinceMs = 0;
    bool armed = true;
};

// Resolução do toggle: dada a saída atual, devolve a ação (1 = abrir, 0 = fechar).
inline uint8_t remoteToggleAction(bool currentlyOn) { return currentlyOn ? 0u : 1u; }

// Resolução de ação remota explícita.
// action: RT_ACTION_TOGGLE=0, RT_ACTION_OPEN=1, RT_ACTION_CLOSE=2.
// Retorna 1 = abrir, 0 = fechar.
inline uint8_t resolveRemoteAction(uint8_t action, bool isOpen)
{
    if (action == IrrigationProto::RT_ACTION_OPEN)
        return 1u;
    if (action == IrrigationProto::RT_ACTION_CLOSE)
        return 0u;
    return isOpen ? 0u : 1u; // RT_ACTION_TOGGLE: inverte
}

// Resultado de um gatilho com várias zonas: uma recusa basta para não haver OK.
struct RemoteFireResult {
    uint8_t firstZone = 0;
    bool refused = false;
    void add(uint8_t zoneId, bool accepted)
    {
        if (!accepted)
            refused = true;
        else if (firstZone == 0)
            firstZone = zoneId;
    }
    // Zona cuja resposta confirma o acionamento; 0 = falha.
    uint8_t confirmZone() const { return refused ? 0 : firstZone; }
};

// Resposta do gateway a um gatilho. NACK também cancela o fallback da estação: uma recusa não pode ser contornada.
inline uint8_t remoteTriggerReason(bool assigned, bool fired)
{
    if (fired)
        return IrrigationProto::REASON_NONE;
    return assigned ? IrrigationProto::REASON_INTERLOCKED : IrrigationProto::REASON_INVALID_ID;
}

// Rota de fallback P2P compilada pelo gateway para uma entrada-botão.
struct FallbackRoute {
    uint32_t node = 0;   // 0 = sem fallback (zona grupo / alvo fw antigo / zona ausente)
    uint8_t kind = 3;    // 0 = válvula, 1 = GPO, 3 = nenhum
    uint8_t outputId = 0;
};

// zoneTipo: 0 = válvula, 1 = GPO (convenção de Zone.tipo). isGroup = zona multi-nó.
// fwOk = alvo reporta APP_FW_VERSION que entende ACTION_TOGGLE.
inline FallbackRoute compileFallbackRoute(uint32_t zoneNode, uint8_t zoneIndex, uint8_t zoneTipo,
                                          bool isGroup, bool fwOk)
{
    FallbackRoute r;
    if (zoneNode == 0 || isGroup || !fwOk)
        return r; // vazia
    r.node = zoneNode;
    r.kind = (zoneTipo == 1) ? 1u : 0u;
    r.outputId = zoneIndex;
    return r;
}
