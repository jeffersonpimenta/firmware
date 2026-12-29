#pragma once
#include "modules/irrigation/IrrigationWebApi.h"
#include <stddef.h>
#include <stdint.h>

// O resumo publicado em gw/resumo: a tela inicial do app sem nenhum pedido.
struct MqttSummary {
    static constexpr size_t MAX_BYTES = 6144;
    enum Table : uint8_t { ZONAS, PROG, GRUPOS, EST, REGRAS, TABLES };
    struct ZoneItem {
        uint8_t id = 0;
        bool open = false;
        uint32_t remainS = 0;
    };
    struct StationItem {
        uint32_t node = 0;
        bool heard = false;
        uint32_t secs = 0; // desde o último contato
        uint16_t vbatCentiV = 0;
    };

    const char *session = "";
    uint32_t n = 0;
    uint32_t nowEpoch = 0;
    IrrigationWeb::OverviewCtx overview;
    ZoneItem zones[ZoneTable::MAX];
    uint8_t zoneCount = 0;
    StationItem stations[StationRegistry::MAX];
    uint8_t stationCount = 0;
    uint16_t rev[TABLES] = {0};

    size_t build(char *buf, size_t cap) const; // 0 = não coube
    uint32_t fingerprint() const;              // ignora o que corre sozinho: hora, tempo restante, último contato
};

// Quando publicar: mudança, no máximo 1 vez a cada 2 s; e a cada 60 s de qualquer jeito.
class MqttSummarySchedule
{
  public:
    static constexpr uint32_t MIN_GAP_MS = 2000;
    static constexpr uint32_t IDLE_MS = 60000;
    static constexpr uint32_t JUMP_S = 5; // tempo restante fora do previsto: a zona foi renovada ou encurtada

    void reset() { sent = false; } // nova conexão: publica já
    bool gapOver(uint32_t nowMs) const { return !sent || (uint32_t)(nowMs - atMs) >= MIN_GAP_MS; }
    bool due(const MqttSummary &s, uint32_t nowMs) const;
    void published(const MqttSummary &s, uint32_t nowMs);

  private:
    bool sent = false;
    uint32_t atMs = 0;
    uint32_t print = 0;
    uint32_t remainS[ZoneTable::MAX] = {0};
};
