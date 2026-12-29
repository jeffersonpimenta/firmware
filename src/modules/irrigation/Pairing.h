#pragma once
#include "modules/irrigation/IrrigationProtocol.h"
#include <stdint.h>

// Máquinas de estado do pareamento (spec §6). Puras: quem envia rádio é o módulo.
class StationPairing
{
  public:
    enum class State : uint8_t { IDLE, WINDOW, COMMITTED };
    static constexpr uint32_t WINDOW_MS = 2 * 60 * 1000, ANNOUNCE_INTERVAL_MS = 10 * 1000;

    void openWindow(uint32_t nowMs);
    void tick(uint32_t nowMs);
    bool announceDue(uint32_t nowMs);
    bool onGrant(const IrrigationProto::PairGrant &g, uint32_t nowMs);
    void reset(); // retorna ao IDLE sem power-cycle (ex: commit falhou, reabre janela)
    State state() const { return st; }
    const IrrigationProto::PairGrant &grant() const { return granted; }

  private:
    State st = State::IDLE;
    uint32_t windowStartMs = 0;
    uint32_t lastAnnounceMs = 0;
    bool announced = false;
    IrrigationProto::PairGrant granted = {};
};

class GatewayPairing
{
  public:
    static constexpr uint32_t WINDOW_MS = 2 * 60 * 1000, REGRANT_COOLDOWN_MS = 5 * 1000;

    // onlyNode != 0: a chave só vai para essa placa. 0 = para quem chamar (botão do gateway).
    void openWindow(uint32_t nowMs, uint32_t onlyNode = 0);
    void tick(uint32_t nowMs);
    bool windowOpen() const { return open; }
    bool approveAnnounce(uint32_t nodeId, uint32_t nowMs);

    // §6: announce chegando com a janela FECHADA não é concedido, mas é registrado como
    // "pendente" para o painel mostrar "nó novo detectado". O usuário aprova (openWindow) e o
    // nó — que reanuncia a cada 10 s enquanto a janela dele está aberta — é concedido.
    static constexpr uint32_t PENDING_TTL_MS = 2 * 60 * 1000; // vida do pendente (= janela do nó)
    // true = pedido novo; false = o mesmo nó repetindo o anúncio.
    bool notePending(uint32_t nodeId, uint32_t nowMs)
    {
        if (nodeId == 0)
            return false;
        const bool fresh = !hasPending(nowMs) || pendingNodeId != nodeId;
        pendingNodeId = nodeId;
        pendingAtMs = nowMs;
        return fresh;
    }
    void clearPending() { pendingNodeId = 0; }
    bool hasPending(uint32_t nowMs) const { return pendingNodeId != 0 && (nowMs - pendingAtMs) < PENDING_TTL_MS; }
    uint32_t pendingNode() const { return pendingNodeId; }
    uint16_t pendingSecondsLeft(uint32_t nowMs) const
    {
        if (!hasPending(nowMs))
            return 0;
        return (uint16_t)((PENDING_TTL_MS - (nowMs - pendingAtMs)) / 1000);
    }

  private:
    bool open = false;
    uint32_t only = 0;
    uint32_t windowStartMs = 0;
    uint32_t pendingNodeId = 0;
    uint32_t pendingAtMs = 0;
    struct Recent {
        uint32_t node = 0;
        uint32_t atMs = 0;
    };
    Recent recent[8];
};

// Gateway: estações removidas que ainda não confirmaram que se apagaram. O pedido é repetido até a confirmação.
class FarmLeaveTracker
{
  public:
    static constexpr size_t MAX = 16;
    static constexpr size_t SERIALIZED_MAX = 6 + MAX * 4;
    static constexpr uint32_t FIRST_RETRY_MS = 30 * 1000, MAX_RETRY_MS = 60 * 60 * 1000;

    void add(uint32_t node); // pedido devido já; lista cheia: descarta a mais antiga
    bool remove(uint32_t node);
    bool contains(uint32_t node) const;
    size_t count() const { return n; }
    uint32_t nodeAt(size_t i) const { return i < n ? slots[i].node : 0; }
    uint32_t takeDue(uint32_t nowMs); // nó a quem pedir agora (e agenda a próxima vez); 0 = nenhum

    size_t serialize(uint8_t *buf, size_t cap) const; // bytes gravados; 0 = buffer pequeno
    bool deserialize(const uint8_t *buf, size_t len);

  private:
    static constexpr uint32_t MAGIC = 0x314C5249; // "IRL1"
    struct Slot {
        uint32_t node = 0;
        uint32_t sentMs = 0;
        uint32_t waitMs = 0; // 0 = nunca pedido neste boot
    };
    Slot slots[MAX];
    size_t n = 0;
};

// Estação: só se apaga se o gateway devolver o número sorteado aqui. Assim um pedido gravado do ar e repetido depois
// de um novo pareamento não apaga nada.
class FarmLeaveChallenge
{
  public:
    static constexpr uint32_t VALID_MS = 2 * 60 * 1000;

    uint32_t issue(uint32_t random, uint32_t nowMs); // pedido repetido dentro do prazo recebe o mesmo número
    bool confirm(uint32_t value, uint32_t nowMs);    // vale uma vez

  private:
    uint32_t nonce = 0; // 0 = nenhum em aberto
    uint32_t issuedMs = 0;
};
