#pragma once
#include "modules/irrigation/GatewayTables.h" // ZoneTable
#include "modules/irrigation/ZoneFeedback.h"  // ZoneLive
#include <stddef.h>
#include <stdint.h>

struct ZoneUse {
    static constexpr uint8_t DAYS = 7;
    uint8_t id = 0;       // 0 = livre
    uint32_t totalS = 0;  // desde a instalação
    uint32_t starts = 0;
    uint32_t partS = 0;   // desde o último Zerar
    uint32_t partStarts = 0;
    uint32_t sinceSecs = 0;     // hora local do último Zerar; 0 = nunca
    uint32_t days[DAYS] = {0};  // days[0] = hoje, em segundos
};

// Horas de cada zona aberta: o tempo comandado, não o medido.
class ZoneUsage
{
  public:
    static constexpr uint32_t CLOSED_SAVE_MS = 60u * 1000u;    // depois de fechar, no máximo uma gravação por minuto
    static constexpr uint32_t OPEN_SAVE_MS = 15u * 60u * 1000u; // com algo aberto: o que um corte de energia pode levar
    static constexpr size_t ENTRY = 1 + 5 * 4 + ZoneUse::DAYS * 4;
    static constexpr size_t SERIALIZED_MAX = 4 + 1 + 4 + ZoneTable::MAX * ENTRY + 4;

    // live[i] é a zona zones.zoneAt(i). localSecs 0 = sem relógio: só os totais contam.
    void tick(const ZoneTable &zones, const ZoneLive *live, uint32_t nowMs, uint32_t localSecs);
    const ZoneUse *byId(uint8_t id) const;     // nullptr = nunca abriu
    bool reset(uint8_t id, uint32_t localSecs); // zera só a parcial
    void forget(uint8_t id);                    // zona excluída
    void keepOnly(const ZoneTable &zones);      // depois de restaurar um backup

    bool saveDue(uint32_t nowMs) const;
    bool dirty() const { return changed; }
    void saved(uint32_t nowMs);
    size_t serialize(uint8_t *buf, size_t cap) const; // 0 = não coube
    bool deserialize(const uint8_t *buf, size_t n);   // false = vazia

  private:
    static constexpr uint32_t MAGIC = 0x31555A49; // "IZU1"
    ZoneUse use[ZoneTable::MAX];
    uint16_t restMs[ZoneTable::MAX] = {0}; // fração de segundo ainda não somada
    bool open[ZoneTable::MAX] = {false};
    uint32_t day = 0; // dia local de days[0]
    uint32_t lastMs = 0, savedMs = 0;
    bool started = false, changed = false, urgent = false;
    int slot(uint8_t id) const;
    void rollTo(uint32_t today);
};
