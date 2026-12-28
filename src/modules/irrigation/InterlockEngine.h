#pragma once
#include <stddef.h>
#include <stdint.h>
#include "modules/irrigation/IrrigationSettings.h"  // IrrigationSettings::LocalInterlock
#include "modules/irrigation/IrrigationProtocol.h"  // IrrigationProto::SensorReading

enum InterlockCond : uint8_t { COND_ATIVO = 0, COND_INATIVO = 1, COND_MENOR_QUE = 2, COND_MAIOR_QUE = 3 };
enum InterlockAcao : uint8_t { ACAO_BLOQUEAR_ABERTURA = 0, ACAO_FECHAR_E_BLOQUEAR = 1 };
enum InterlockTipo : uint8_t { IL_SENSOR = 0, IL_SIMULTANEIDADE = 1 };

// Avalia a condição de uma regra sobre uma leitura, com histerese latched.
// `active`/`valueCenti` vêm do sensor (digital usa active; analógico usa valueCenti).
// `latched` é o estado retido pelo chamador (entra e sai por referência).
// Retorna o novo estado de disparo (true = condição satisfeita agora).
// Nota: `histCenti` é ignorado para COND_ATIVO/COND_INATIVO (condições digitais) —
// histerese só se aplica às condições analógicas COND_MENOR_QUE/COND_MAIOR_QUE.
bool evalCondition(uint8_t condicao, bool active, int32_t valueCenti,
                   int32_t thresholdCenti, uint16_t histCenti, bool &latched);

constexpr size_t INTERLOCK_MAX = 16; // = InterlockTable::MAX (travado por static_assert no .cpp)

// Forward decls: InterlockTable.h inclui este header (enums), então NÃO incluímos
// InterlockTable.h aqui — evita include circular. Definição completa só no .cpp.
class InterlockTable;
class ZoneTable;
struct InterlockRule;

// Snapshot de uma leitura de sensor de uma estação.
struct SensorSnapshot {
    uint32_t node = 0;
    uint8_t sensorIdx = 0;
    bool present = false;   // false = estação não reportou esse sensor
    bool active = false;    // digital
    int32_t valueCenti = 0; // analógico
    bool stale = false;     // reportou, mas a leitura venceu: a regra dispara (falha fechada)
};

// Prazo de validade de uma leitura: o alerta de silêncio da estação, mas nunca menos que 3 heartbeats.
inline uint32_t sensorStaleAfterMs(uint16_t silencioMin, uint16_t hbMin)
{
    uint32_t hb3 = 3u * hbMin;
    return (hb3 > silencioMin ? hb3 : silencioMin) * 60000u;
}

struct ZoneVerdict {
    bool bloqueada = false;   // novo ciclo proibido (qualquer ação ativa)
    bool deveFechar = false;  // fechar_e_bloquear ativo
    uint8_t ruleId = 0;       // regra que disparou (0 = nenhuma)
};

class InterlockEngine {
  public:
    // `snaps`/`nSnaps`: leituras correntes. Atualiza latch interno e devolve
    // o cap efetivo de simultaneidade (0 = sem limite). Chamar 1×/tick.
    uint8_t evaluate(const InterlockTable &tbl, const SensorSnapshot *snaps, size_t nSnaps);
    // Veredito p/ uma zona, após evaluate().
    ZoneVerdict zoneVerdict(uint8_t zoneId) const;
    // Abrir a zona seria em vão: ela ou a bomba do seu grupo está bloqueada. pumpZoneId 0 = sem bomba.
    bool openBlocked(uint8_t zoneId, uint8_t pumpZoneId) const
    {
        return zoneVerdict(zoneId).bloqueada || (pumpZoneId != 0 && zoneVerdict(pumpZoneId).bloqueada);
    }
    // Veredito p/ uma saída física (pulso, portal). zoneId = zona que a usa (a bloqueada, se houver); 0 = nenhuma,
    // e aí só valem as regras de "todas as zonas".
    ZoneVerdict outputVerdict(const ZoneTable &zones, uint32_t node, uint8_t tipo, uint8_t index, uint8_t &zoneId) const;

    // Regra nova ou com outro disparo no slot: esquece o disparo retido da anterior. Chamar após o upsert.
    void rearm(const InterlockTable &tbl, uint8_t ruleId);

  private:
    bool latched[INTERLOCK_MAX] = {false};
    bool fired[INTERLOCK_MAX] = {false};       // resultado do último evaluate por índice de regra ocupada
    const InterlockTable *lastTbl = nullptr;
    static const SensorSnapshot *findSnap(const SensorSnapshot *s, size_t n, uint32_t node, uint8_t idx);
    static bool ruleCoversZone(const InterlockRule &r, uint8_t zoneId);
};

// true = mesma leitura e mesmo limiar: o disparo retido por uma vale para a outra.
bool sameInterlockTrigger(const InterlockRule &a, const InterlockRule &b);

struct LocalReplicaOut {
    uint8_t fecharValvMask = 0;   // válvulas a fechar+bloquear
    uint8_t bloquearValvMask = 0; // válvulas com abertura bloqueada
    uint8_t fecharGpoMask = 0;    // GPOs a fechar+bloquear
    uint8_t bloquearGpoMask = 0;  // GPOs com abertura bloqueada
};

// Avalia as regras locais. `readings`/`nReadings`: leituras do SensorSampler local
// (id = sensorIdx). `latched`: array de estado retido pelo chamador (>= nRules). Puro.
LocalReplicaOut evalLocalInterlocks(const IrrigationSettings::LocalInterlock *rules, size_t nRules,
                                    const IrrigationProto::SensorReading *readings, size_t nReadings,
                                    bool *latched);

// Config nova na estação: cada regra leva o disparo da regra antiga de mesmo disparo, onde quer que estivesse; sem uma
// igual começa desarmada. Os três arrays têm MAX_LOCAL_INTERLOCKS posições.
void carryLocalLatches(const IrrigationSettings::LocalInterlock *before, const IrrigationSettings::LocalInterlock *after,
                       bool *latched);
