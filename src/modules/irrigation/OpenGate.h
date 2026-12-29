#pragma once
#include "modules/irrigation/GatewayTables.h" // ZoneTable
#include <stddef.h>
#include <stdint.h>

// Contagem global de saídas abertas + fila FIFO de aberturas pendentes. sync() a acerta com o estado real, para
// valer qualquer origem; só o cronograma usa a fila, as aberturas manuais são recusadas (admits() == false).
// A fila carrega {zoneId, durationS} para o glue reabrir com a duração do passo
// que enfileirou. Não sabe de intertravamentos: o glue combina o veredito do
// InterlockEngine (zona bloqueada) com a decisão de capacidade daqui.
class OpenGate {
  public:
    static constexpr size_t MAX_OPEN = 24; // = ZoneTable::MAX
    static constexpr size_t MAX_QUEUE = 24;
    enum class Decision : uint8_t { ADMIT, HOLD };
    struct Pending { uint8_t zoneId = 0; uint16_t durationS = 0; }; // zoneId 0 = nada

    void setCap(uint8_t cap) { capOpen = cap; } // 0 = sem limite
    Decision request(uint8_t zoneId, uint16_t durationS); // registra abertura; enfileira se cheia
    void release(uint8_t zoneId);      // zona fechou
    void cancel(uint8_t zoneId);       // release + desiste da abertura em espera, se houver
    void sync(const uint8_t *zoneIds, size_t n); // o que está aberto ou abrindo agora; não mexe na fila
    bool admits(uint8_t zoneId) const { return isOpen(zoneId) || hasCapacity(); } // não registra nem enfileira
    Pending nextAdmittable();          // {0,0} = nada a admitir agora; senão desenfileira 1
    size_t openCount() const;
    void dropQueued(); // desiste das aberturas em espera
    bool isQueued(uint8_t zoneId) const;
    bool isOpen(uint8_t zoneId) const; // (zoneId != 0) true se a zona está registrada como aberta

  private:
    uint8_t open[MAX_OPEN] = {0};
    Pending queue[MAX_QUEUE] = {};
    size_t qHead = 0, qTail = 0, qSize = 0;
    uint8_t capOpen = 0;
    bool hasCapacity() const { return capOpen == 0 || openCount() < capOpen; }
    bool markOpen(uint8_t zoneId);
};

// Zonas a contar em sync(): cada saída física uma vez só, mesmo que duas zonas a usem. counts(zona) -> bool.
template <class Counts> size_t collectOpenOutputs(const ZoneTable &zones, uint8_t (&ids)[ZoneTable::MAX], Counts counts)
{
    size_t n = 0;
    for (size_t i = 0; i < zones.count(); i++) {
        const Zone *z = zones.zoneAt(i);
        bool seen = false;
        for (size_t k = 0; k < n && !seen; k++) {
            const Zone *o = zones.byId(ids[k]);
            seen = o->node == z->node && o->tipo == z->tipo && o->index == z->index;
        }
        if (!seen && counts(*z))
            ids[n++] = z->id;
    }
    return n;
}

// Fechamentos do "fechar tudo", espaçados para não encher a fila de TX (16) nem o canal.
class CloseQueue
{
  public:
    static constexpr size_t MAX = 24; // = ZoneTable::MAX
    static constexpr uint32_t SPACING_MS = 2000;
    static constexpr size_t MAX_IN_FLIGHT = 4; // comandos sem ACK no ar; acima disso, espera
    enum class Pump : uint8_t { OFF, WAIT, FAILED };

    // radio = precisa de espaçamento. pumpZoneId != 0: só fecha drainS segundos depois de a bomba parar.
    bool push(uint8_t zoneId, bool radio, uint8_t pumpZoneId = 0, uint16_t drainS = 0);
    void cancel(uint8_t zoneId); // reaberta de propósito
    bool has(uint8_t zoneId) const;
    size_t size() const { return count; }

    // Próxima zona a fechar agora (sai da fila); 0 = nenhuma. pumpState(zona da bomba) -> Pump.
    // Bomba que não parou: a válvula fica aberta, para a bomba não trabalhar contra a linha fechada.
    template <class PumpState> uint8_t next(uint32_t nowMs, size_t inFlight, PumpState pumpState)
    {
        const bool radioOk = inFlight < MAX_IN_FLIGHT && (!sentAny || (uint32_t)(nowMs - lastRadioMs) >= SPACING_MS);
        for (size_t i = 0; i < count;) {
            Item &it = items[i];
            if (it.pumpZoneId) {
                const Pump p = pumpState(it.pumpZoneId);
                if (p == Pump::FAILED) {
                    removeAt(i);
                    continue;
                }
                if (p == Pump::OFF) {
                    it.pumpZoneId = 0;
                    it.sinceMs = nowMs;
                }
            }
            if (!it.pumpZoneId && (uint32_t)(nowMs - it.sinceMs) >= it.drainS * 1000u && (radioOk || !it.radio)) {
                const uint8_t zoneId = it.zoneId;
                if (it.radio) {
                    lastRadioMs = nowMs;
                    sentAny = true;
                }
                removeAt(i);
                return zoneId;
            }
            i++;
        }
        return 0;
    }

  private:
    struct Item {
        uint8_t zoneId = 0;
        bool radio = false;
        uint8_t pumpZoneId = 0;
        uint16_t drainS = 0;
        uint32_t sinceMs = 0;
    };
    void removeAt(size_t i);
    Item items[MAX];
    size_t count = 0;
    uint32_t lastRadioMs = 0;
    bool sentAny = false;
};

// Reinício ou reset de fábrica do gateway: fecha tudo antes, com teto de tempo. Só RAM: uma queda de energia
// cancela o pedido e o gateway volta inteiro, ainda com a chave para comandar as estações.
class RestartSequence
{
  public:
    static constexpr uint32_t UNSURE_MS = 30000; // só faltam respostas de quem não consta aberto (3 envios a 8 s)
    static constexpr uint32_t HURRY_MS = 60000;  // a drenagem de um grupo pode ir a 600 s: daqui em diante não se espera
    static constexpr uint32_t LIMIT_MS = 120000; // estação que não responde não impede o reinício
    enum class Goal : uint8_t { NONE, REBOOT, FACTORY_RESET };
    enum class Step : uint8_t { NONE, WAIT, CLOSE_AGAIN, HURRY, FINISH };

    // true = começou agora: quem chama manda fechar tudo. Repetir não reinicia o prazo; o reset prevalece sobre o reboot.
    bool request(Goal g, uint32_t nowMs)
    {
        const bool first = wanted == Goal::NONE && g != Goal::NONE;
        if (first)
            sinceMs = nowMs;
        if (g > wanted) {
            wanted = g;
            finished = false;
        }
        return first;
    }
    bool active() const { return wanted != Goal::NONE; } // até o reboot: nada pode abrir
    Goal goal() const { return wanted; }
    bool hurried() const { return hurry; }

    // open = há saída que consta aberta, ou grupo em ciclo; busy = há fechamento na fila ou sem resposta.
    Step tick(uint32_t nowMs, bool open, bool busy)
    {
        if (!active() || finished)
            return Step::NONE;
        const uint32_t elapsed = nowMs - sinceMs;
        if (elapsed >= LIMIT_MS || (!open && (!busy || elapsed >= UNSURE_MS))) {
            finished = true;
            return Step::FINISH;
        }
        if (!hurry && elapsed >= HURRY_MS) {
            hurry = true;
            return Step::HURRY;
        }
        return busy ? Step::WAIT : Step::CLOSE_AGAIN;
    }

  private:
    Goal wanted = Goal::NONE;
    bool finished = false;
    bool hurry = false;
    uint32_t sinceMs = 0;
};
