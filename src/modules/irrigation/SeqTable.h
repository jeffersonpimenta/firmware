#pragma once
#include <stddef.h>
#include <stdint.h>

// Anti-replay (spec §4.2): last_seq por remetente. Quem usa grava entries() a cada comando aceito: só em RAM, um
// comando gravado no ar voltaria a valer depois de um reinício.
class SeqTable
{
  public:
    static constexpr size_t MAX_PEERS = 24; // 16 estações + serviço/portais, com folga

    // true = seq nova (aceita e registrada); false = replay/antiga (descartar).
    bool checkAndUpdate(uint32_t sender, uint32_t seq);
    // 0 se o remetente é desconhecido.
    uint32_t lastSeq(uint32_t sender) const;
    // Novo pareamento autorizado: o contador do gateway pode ter recomeçado.
    void restart(uint32_t sender, uint32_t seq);

    struct Entry {
        uint32_t node = 0;
        uint32_t seq = 0;
    };
    Entry (&entries())[MAX_PEERS] { return table; }

  private:
    Entry table[MAX_PEERS];
};
