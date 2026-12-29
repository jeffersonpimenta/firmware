#pragma once
#include <stddef.h>
#include <stdint.h>
#include "modules/irrigation/GatewayTables.h"        // ZoneTable
#include "modules/irrigation/HydraulicGroupTable.h"

struct GroupEmit {
    uint32_t node = 0;
    uint8_t  index = 0;     // índice da saída na estação
    uint8_t  tipo = 0;      // 0 valvula, 1 gpo
    uint8_t  zoneId = 0;
    uint8_t  action = 0;    // 1 abrir, 0 fechar
    uint16_t durationS = 0;
};

class HydraulicGroupEngine {
  public:
    static constexpr size_t MAX_GROUPS = HydraulicGroupTable::MAX; // 8
    static constexpr size_t MAX_ZONES = 8;
    static constexpr uint16_t PUMP_MARGIN_S = 120;
    static constexpr uint16_t PUMP_CEILING_S = 7200; // estação clampa em 120 min
    static constexpr uint8_t MAX_STARTS_HOUR = 8;    // = startRing
    static constexpr uint32_t START_WINDOW_MS = 3600000u; // janela de max_partidas_hora
    static constexpr uint32_t CMD_BUDGET_MS = 25000;      // pior caso de um comando: 3 envios a 8 s + folga de tick
    static constexpr uint32_t WISH_GRACE_MS = 5000;       // o cronograma fecha a etapa antes de o pedido vencer
    static constexpr uint32_t OPEN_RETRY_MS = 10000;      // entre tentativas de abrir recusadas na hora
    static constexpr uint8_t MAX_OPEN_FAILS = 3;          // depois disso desiste da zona, com alerta

    enum class State : uint8_t {
        IDLE, OPENING, START_WAIT, PUMP_WAIT_ACK, RUNNING,
        X_OPEN_WAIT, X_OVERLAP, X_CLOSE_WAIT,
        PUMP_OFF_WAIT, DRAIN, CLOSE_LAST_WAIT, DEFERRED
    };

    enum AlertCode : uint8_t {
        GA_NONE = 0, GA_PUMP_ON, GA_PUMP_OFF,
        GA_OPEN_FAIL_RENEW, GA_OPEN_FAIL_PUMPOFF,
        GA_CLOSE_FAIL, GA_ORDERED_SHUTDOWN,
        GA_DEFER_RATE, GA_DEFER_MINOPEN, GA_REBOOT_RECONCILE
    };
    struct GroupAlert { uint8_t groupId = 0; uint8_t code = 0; uint8_t zoneId = 0; };

    void reset();
    void setDesired(uint8_t groupId, uint8_t zoneId, bool open, uint16_t durationS);
    size_t tick(const HydraulicGroupTable &tbl, const ZoneTable &zones, uint32_t nowMs,
                GroupEmit *out, size_t cap);
    void noteSent(uint32_t node, uint8_t zoneId, uint8_t action, uint32_t seq);
    void onAck(uint32_t node, uint32_t ackedSeq);
    void onNack(uint32_t node, uint32_t ackedSeq);
    void onCmdFailed(uint32_t node, uint8_t zoneId, uint8_t action);
    void observeActual(uint8_t groupId, uint8_t zoneId, bool open);
    void observePump(uint8_t groupId, bool on); // heartbeat da estação da bomba; antes do tick(), como observeActual
    // Sem pedidos restantes, a bomba para já, sem a ponte de funcionamento_min. Vale até o próximo pedido.
    void skipBridge(uint8_t groupId);
    void stopNow(uint8_t groupId); // desiste de todas as zonas e para já, na ordem segura
    // Intertravamento na zona da bomba: não parte nem renova; ligada, para e drena. Informar antes de cada tick().
    void setPumpBlocked(uint8_t groupId, bool blocked);
    // Teto de abertura da própria estação para o ABRIR recém-emitido: a válvula fecha antes do que foi pedido.
    void limitOpen(uint32_t node, uint8_t zoneId, uint16_t maxS);

    // Ciclo em curso (bomba ou válvulas em movimento). DEFERRED não conta: nada aberto, só um desejo à espera.
    bool busy(uint8_t groupId) const;
    bool anyBusy() const;
    // true = zoneId é membro ou bomba de um grupo com ciclo em curso.
    bool zoneBusy(const HydraulicGroupTable &tbl, uint8_t zoneId) const;
    void forget(uint8_t groupId);                // grupo excluído: o id pode ser reutilizado
    void keepMembers(const HydraulicGroup &cfg); // grupo editado: esquece as zonas que saíram
    bool takeAlert(GroupAlert &out);

    // Observabilidade p/ testes.
    State stateOf(uint8_t groupId) const;
    bool pumpOn(uint8_t groupId) const;
    bool wants(uint8_t groupId, uint8_t zoneId) const; // há pedido de abrir em curso para a zona
    // Quanto falta do que foi pedido, sem as folgas dos timers; zoneId 0 = a bomba. 0 = já encerrando.
    uint32_t wishLeftS(uint8_t groupId, uint8_t zoneId, uint32_t nowMs) const;
    uint8_t currentZone(uint8_t groupId) const;        // rt.curZone; 0 = nenhuma / groupId inválido
    uint8_t openConfirmedCount(uint8_t groupId) const; // zonas-membro confirmadas abertas

    // Alerta do painel: arg = code | zoneId << 8 | groupId << 16. false = só informativo (bomba ligou/desligou).
    static bool alertArg(const GroupAlert &ga, uint32_t &arg);

  private:
    struct ZoneRt {
        uint8_t zoneId = 0; // 0 = slot livre
        // Bitfields: são 64 slots sempre na RAM. Sem inicializador (C++17): crie sempre com {}.
        bool wanted : 1;
        bool sent : 1;         // ABRIR deste pedido já saiu: wishEndMs vale
        bool restamp : 1;      // reaberta já aberta: o prazo recomeça no próximo tick
        bool renew : 1;        // pode reenviar ABRIR para renovar o timer da estação
        bool confirmed : 1;    // aberta confirmada
        bool closeFailed : 1;  // FECHAR sem resposta: pode já estar fechada
        uint8_t openFails : 2; // até MAX_OPEN_FAILS
        uint16_t wantDurS = 0; // duração pedida; se a válvula caiu, o que faltava
        uint32_t wishEndMs = 0;
        uint32_t openMs = 0;         // último ABRIR do pedido
        uint32_t localExpiresMs = 0; // o mais cedo que o timer da estação fecha (0 = fechada ou desconhecido)
    };
    static_assert(sizeof(ZoneRt) == 16 && MAX_OPEN_FAILS <= 3, "ZoneRt: tamanho e openFails:2");
    struct PendCmd {                 // um comando emitido aguardando ACK
        bool inUse = false;
        bool resent = false; // já é um reenvio
        uint32_t node = 0, seq = 0;
        uint8_t zoneId = 0, action = 0;
        uint16_t durS = 0;
        uint32_t expiresMs = 0; // timer local que o ACK confirma
    };
    struct GroupRt {
        State state = State::IDLE;
        bool pump = false;
        bool pumpBlocked = false;   // intertravamento ativo na zona da bomba
        bool noBridge = false;      // ver skipBridge()
        uint32_t pumpExpiresMs = 0; // o mais cedo que o timer local da bomba a desliga (vale com pump)
        uint32_t pumpOffByMs = 0;   // o mais tarde
        uint8_t curZone = 0;
        uint8_t nextZone = 0;
        uint32_t waitStartMs = 0;
        uint32_t lastStartMs = 0;    // última partida da bomba (bridging)
        uint32_t startRing[MAX_STARTS_HOUR] = {0}; // timestamps de partida (max_partidas_hora)
        uint8_t  startCount = 0;     // partidas na janela corrente
        uint8_t  closeFailStreak = 0; // falhas consecutivas de fechamento
        bool pumpNeedsRenew = false; // transição completou: renovar timer local da bomba (§4.2)
        bool openFailPending = false; // abrir-próxima falhou: o próximo tick decide renovar/desligar bomba
        bool reconcileCheck = false;  // observeActual sinalizou: tick verifica se actual-set caiu < minOpen
        bool drainRestamp = false;    // DESLIGAR confirmado só num reenvio: a drenagem conta a partir daí
        bool reachedRunning = false; // grupo já estabeleceu RUNNING com a bomba ligada (gate p/ reconcile)
        uint8_t openFailZone = 0;    // zona cuja abertura falhou (p/ alerta)
        PendCmd pend;                // 1 comando pendente por grupo (sequencial)
        ZoneRt zones[MAX_ZONES] = {};
    };

    GroupRt rt[MAX_GROUPS] = {};
    GroupAlert alertRing[16];
    size_t aHead = 0, aTail = 0, aCount = 0;

    GroupRt &rtOf(uint8_t groupId);            // groupId 1..8 -> rt[groupId-1]
    ZoneRt *findZone(GroupRt &g, uint8_t zoneId);
    ZoneRt *ensureZone(GroupRt &g, uint8_t zoneId);
    void pushAlert(uint8_t groupId, uint8_t code, uint8_t zoneId);
    // Preenche node/index/tipo a partir da ZoneTable; retorna false se zona ausente.
    bool resolve(const ZoneTable &zones, uint8_t zoneId, GroupEmit &e) const;
    // Config aponta para zona inexistente: desiste de abri-la, em vez de esperar para sempre.
    void dropWish(uint8_t groupId, ZoneRt &z);
    static void clearWish(ZoneRt &z);
    void dropWishes(uint8_t groupId, GroupRt &g, uint8_t code, uint8_t zoneId); // todas, com um só alerta
    static void pauseWish(ZoneRt &z, uint32_t nowMs);                           // guarda o que falta para quando reabrir
    static void arm(GroupRt &g, const GroupEmit &e, uint32_t nowMs);
    uint16_t pumpDur(uint16_t zoneDurS) const;
    static uint16_t openSecs(const HydraulicGroup &cfg, uint16_t wantS); // pedido + folga para a bomba parar antes
    static uint32_t stopLeadMs(const HydraulicGroup &cfg);               // antecedência da parada sobre o timer da válvula
    // Válvulas que seguem abertas por tempo bastante para uma parada ordenada da bomba.
    static size_t coveredCount(const GroupRt &g, const HydraulicGroup &cfg, uint32_t nowMs, const ZoneRt *except = nullptr);
    uint16_t pumpSecs(const GroupRt &g, const HydraulicGroup &cfg, uint32_t nowMs) const; // 0 = sem válvulas para isso
    size_t confirmedCount(const GroupRt &g) const;
    uint8_t pruneStarts(GroupRt &g, uint32_t nowMs) const; // remove partidas > 1h, devolve count
    void registerStart(GroupRt &g, uint32_t nowMs);        // prune + append + lastStartMs
};
