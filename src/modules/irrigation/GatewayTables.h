#pragma once

#include <stddef.h>
#include <stdint.h>

// Quantos bytes de s[0..n) cabem em `max` sem partir um caractere UTF-8.
size_t utf8Fit(const char *s, size_t n, size_t max);

struct Zone {
    uint8_t id = 0;          // 0 = slot vazio
    char name[16] = {0};
    uint32_t node = 0;
    uint8_t tipo = 0;        // 0 = valvula, 1 = gpo
    uint8_t index = 0;       // índice da saída na estação
    uint16_t maxMin = 120;
    uint16_t padraoMin = 20;
};

// Uma zona cujo node é o próprio nó do gateway aciona a saída LOCAL (sem rádio).
// node==0 (slot vazio / broadcast) nunca conta como local.
inline bool isLocalTarget(uint32_t node, uint32_t selfNode)
{
    return node != 0 && node == selfNode;
}

class ZoneTable {
  public:
    static constexpr size_t MAX = 24;
    static constexpr uint32_t MAGIC = 0x495A4E33; // "IZN3" (v3: sem fonteInput/fonteEnabled)
    bool upsert(const Zone &z);          // por id (1..255); false = cheia
    bool removeById(uint8_t id);
    const Zone *byId(uint8_t id) const;  // nullptr = ausente
    const Zone *zoneAt(size_t index) const; // index-ésima zona ocupada; nullptr se >= count()
    size_t count() const;
    size_t serialize(uint8_t *buf, size_t cap) const;
    bool deserialize(const uint8_t *buf, size_t n); // falha => tabela vazia

  private:
    Zone zones[MAX];
};

struct StationEntry {
    uint32_t node = 0;       // 0 = slot vazio
    char name[16] = {0};
    uint32_t desiredEpoch = 0;
    uint8_t blob[212] = {0}; // config v9 desejada (push §5.4)
    uint8_t retries = 3;
    uint16_t silencioAlertaMin = 35;
    int32_t lat = 0, lon = 0; // graus * 1e-5 (WGS84, §8.8)
};

class StationRegistry {
  public:
    static constexpr size_t MAX = 16;
    static constexpr uint32_t MAGIC = 0x49535431; // "IST1"
    // Tamanho serializado por entrada e teto do buffer completo (usado pelo IrrigationModule
    // ao ler/gravar a tabela). node(4)+name(16)+desiredEpoch(4)+blob(212)+retries(1)+
    // silencioAlertaMin(2)+lat(4)+lon(4) = 247.
    static constexpr size_t SERIALIZED_ENTRY = 247;
    static constexpr size_t SERIALIZED_MAX = 6 + MAX * SERIALIZED_ENTRY;
    bool upsert(const StationEntry &e);  // por node; false = cheio
    bool removeByNode(uint32_t node);
    // (Re)pareamento: a estação volta a "sem config", mas mantém o nome já guardado (o operador pode tê-lo mudado).
    bool registerPaired(uint32_t node, const char *name, size_t nameLen); // false = tabela cheia
    const StationEntry *byNode(uint32_t node) const;
    StationEntry *mutableByNode(uint32_t node);
    const StationEntry *nodeAt(size_t index) const; // index-ésima entrada ocupada; nullptr se >= count()
    size_t count() const;
    void adoptConfig(uint32_t node, const uint8_t *blobData, size_t blobLen, uint32_t epoch); // regra do maior epoch; migra p/ v9 canônico
    size_t serialize(uint8_t *buf, size_t cap) const;
    bool deserialize(const uint8_t *buf, size_t n);

  private:
    StationEntry stations[MAX];
};
