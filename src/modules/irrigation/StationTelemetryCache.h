#pragma once
#include "modules/irrigation/IrrigationProtocol.h" // SensorReading, HB_MAX_SENSORS
#include <cstddef>
#include <cstdint>

struct StationTelemetry {
    uint32_t node = 0; // 0 = slot vazio
    uint16_t vbatCentiV = 0;
    uint16_t vpanelCentiV = 0;
    int8_t snrQuarterDb = 0;
    int16_t rssiDbm = 0;
    uint16_t rebootCount = 0;
    uint8_t flags = 0;
    uint32_t configEpoch = 0;
    uint32_t atMs = 0;
    // Fase 6b: bloco de sensores do heartbeat (alimenta o InterlockEngine).
    uint8_t sensorCount = 0;
    IrrigationProto::SensorReading sensors[IrrigationProto::HB_MAX_SENSORS] = {};
    bool tamper = false; // HB_FLAG_TAMPER extraído
    // Modo Remoto (Task 6): estado real das saídas reportado pelo nó (HB + ACK).
    // Alimenta gwZoneIsOpen para zonas remotas.
    uint8_t valveStates = 0; // bit i = válvula i aberta
    uint8_t gpoStates = 0;   // bit i = GPO i ligado
    // Mensagem (HB ou ACK) de onde saíram os dois bitmaps acima. stateSeq 0 = nenhuma até agora.
    uint32_t stateSeq = 0;
    uint32_t stateAtMs = 0;
    // Task 8: config de entrada relatada pela estação (alimenta o GET /acionamento da UI).
    // digitalInMode[i] é o InputMode carregado como uint8_t; inputCount=0 => estação não relatou.
    uint8_t inputCount = 0;
    uint8_t digitalInActiveLow = 0; // bitmask: bit i = entrada i ativo-baixo
    uint8_t digitalInMode[IrrigationProto::HB_MAX_INPUTS] = {};
    uint8_t inputKnown = 0, inputActive = 0; // bit i = entrada i, só as em modo REPORT
};

// Copia para `out` o estado das saídas trazido pela mensagem `seq`. Um ACK (prioritário) pode ultrapassar um
// heartbeat já na fila da estação: o que chega por último é mais antigo, e vale o estado de `prev`.
inline void applyOutputStates(StationTelemetry &out, const StationTelemetry *prev, uint8_t valveStates, uint8_t gpoStates,
                              uint32_t seq, uint32_t nowMs)
{
    static constexpr uint32_t REORDER_SEQS = 16; // recuo maior = contador da estação recomeçou
    static constexpr uint32_t REORDER_MS = 60000;
    if (prev && prev->stateSeq != 0 && prev->stateSeq > seq && prev->stateSeq - seq <= REORDER_SEQS &&
        (uint32_t)(nowMs - prev->stateAtMs) < REORDER_MS) {
        out.valveStates = prev->valveStates;
        out.gpoStates = prev->gpoStates;
        out.stateSeq = prev->stateSeq;
        out.stateAtMs = prev->stateAtMs;
        return;
    }
    out.valveStates = valveStates;
    out.gpoStates = gpoStates;
    out.stateSeq = seq;
    out.stateAtMs = nowMs;
}

// Último heartbeat por estação (só RAM; não persiste — reconstrói ao ouvir de novo).
class StationTelemetryCache
{
  public:
    static constexpr size_t MAX = 16;
    void update(const StationTelemetry &t); // upsert por node
    const StationTelemetry *byNode(uint32_t node) const;
    const StationTelemetry *entryAt(size_t i) const { return i < MAX ? &entries[i] : nullptr; }

  private:
    StationTelemetry entries[MAX] = {};
};
