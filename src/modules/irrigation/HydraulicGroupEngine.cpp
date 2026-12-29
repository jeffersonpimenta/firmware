#include "HydraulicGroupEngine.h"
#include "mesh/Throttle.h"

namespace
{
// 0 é o sentinela "sem prazo": um prazo que caia nele na volta do millis() vira 1.
uint32_t deadlineAt(uint32_t fromMs, uint32_t durS)
{
    const uint32_t d = fromMs + durS * 1000u;
    return d ? d : 1u;
}

int32_t msLeft(uint32_t deadlineMs, uint32_t nowMs)
{
    return (int32_t)(deadlineMs - nowMs);
}

uint32_t earlier(uint32_t a, uint32_t b)
{
    return (a && msLeft(b, a) < 0) ? b : a;
}
} // namespace

void HydraulicGroupEngine::reset()
{
    for (auto &g : rt) // um por vez: o motor inteiro não deve passar pela stack
        g = GroupRt{};
    aHead = aTail = aCount = 0;
}

HydraulicGroupEngine::GroupRt &HydraulicGroupEngine::rtOf(uint8_t groupId) { return rt[groupId - 1]; }

HydraulicGroupEngine::ZoneRt *HydraulicGroupEngine::findZone(GroupRt &g, uint8_t zoneId)
{
    for (auto &z : g.zones)
        if (z.zoneId == zoneId)
            return &z;
    return nullptr;
}

HydraulicGroupEngine::ZoneRt *HydraulicGroupEngine::ensureZone(GroupRt &g, uint8_t zoneId)
{
    if (ZoneRt *z = findZone(g, zoneId))
        return z;
    for (auto &z : g.zones)
        if (z.zoneId == 0) {
            z = ZoneRt{};
            z.zoneId = zoneId;
            return &z;
        }
    return nullptr;
}

void HydraulicGroupEngine::pushAlert(uint8_t groupId, uint8_t code, uint8_t zoneId)
{
    if (aCount >= 16) { aHead = (aHead + 1) % 16; aCount--; } // ring cheio: descarta o mais antigo
    alertRing[aTail] = {groupId, code, zoneId};
    aTail = (aTail + 1) % 16;
    aCount++;
}

bool HydraulicGroupEngine::takeAlert(GroupAlert &out)
{
    if (aCount == 0)
        return false;
    out = alertRing[aHead];
    aHead = (aHead + 1) % 16;
    aCount--;
    return true;
}

bool HydraulicGroupEngine::resolve(const ZoneTable &zones, uint8_t zoneId, GroupEmit &e) const
{
    const Zone *z = zones.byId(zoneId);
    if (!z)
        return false;
    e.node = z->node;
    e.index = z->index;
    e.tipo = z->tipo;
    e.zoneId = zoneId;
    return true;
}

void HydraulicGroupEngine::dropWish(uint8_t groupId, ZoneRt &z)
{
    clearWish(z);
    pushAlert(groupId, GA_OPEN_FAIL_PUMPOFF, z.zoneId);
}

void HydraulicGroupEngine::clearWish(ZoneRt &z)
{
    z.wanted = z.sent = z.restamp = z.renew = false;
    z.openFails = 0;
}

void HydraulicGroupEngine::dropWishes(uint8_t groupId, GroupRt &g, uint8_t code, uint8_t zoneId)
{
    for (auto &z : g.zones)
        clearWish(z);
    pushAlert(groupId, code, zoneId);
}

void HydraulicGroupEngine::pauseWish(ZoneRt &z, uint32_t nowMs)
{
    const int32_t left = msLeft(z.wishEndMs, nowMs);
    if (left <= 0) {
        clearWish(z);
        return;
    }
    z.wantDurS = (uint16_t)(((uint32_t)left + 999) / 1000);
    z.sent = z.restamp = z.renew = false;
}

void HydraulicGroupEngine::arm(GroupRt &g, const GroupEmit &e, uint32_t nowMs)
{
    PendCmd p;
    p.inUse = true;
    p.node = e.node;
    p.zoneId = e.zoneId;
    p.action = e.action;
    p.durS = e.durationS;
    p.expiresMs = deadlineAt(nowMs, e.durationS);
    g.pend = p;
}

bool HydraulicGroupEngine::alertArg(const GroupAlert &ga, uint32_t &arg)
{
    if (ga.code == GA_NONE || ga.code == GA_PUMP_ON || ga.code == GA_PUMP_OFF)
        return false;
    arg = ga.code | ((uint32_t)ga.zoneId << 8) | ((uint32_t)ga.groupId << 16);
    return true;
}

bool HydraulicGroupEngine::busy(uint8_t groupId) const
{
    const State st = stateOf(groupId);
    return st != State::IDLE && st != State::DEFERRED;
}

bool HydraulicGroupEngine::anyBusy() const
{
    for (uint8_t id = 1; id <= MAX_GROUPS; id++)
        if (busy(id))
            return true;
    return false;
}

bool HydraulicGroupEngine::zoneBusy(const HydraulicGroupTable &tbl, uint8_t zoneId) const
{
    for (size_t i = 0; i < tbl.count(); i++) {
        const HydraulicGroup *cfg = tbl.groupAt(i);
        if (!cfg || !busy(cfg->id))
            continue;
        if (cfg->bombaZoneId == zoneId)
            return true;
        for (uint8_t k = 0; k < cfg->zoneCount && k < 8; k++)
            if (cfg->zoneIds[k] == zoneId)
                return true;
    }
    return false;
}

void HydraulicGroupEngine::forget(uint8_t groupId)
{
    if (groupId >= 1 && groupId <= MAX_GROUPS)
        rtOf(groupId) = GroupRt{};
}

void HydraulicGroupEngine::keepMembers(const HydraulicGroup &cfg)
{
    if (cfg.id == 0 || cfg.id > MAX_GROUPS)
        return;
    for (auto &z : rtOf(cfg.id).zones) {
        bool member = false;
        for (uint8_t k = 0; k < cfg.zoneCount && k < 8; k++)
            member |= (cfg.zoneIds[k] == z.zoneId);
        if (!member)
            z = ZoneRt{};
    }
}

uint16_t HydraulicGroupEngine::pumpDur(uint16_t zoneDurS) const
{
    uint32_t d = (uint32_t)zoneDurS + PUMP_MARGIN_S;
    return (uint16_t)(d > PUMP_CEILING_S ? PUMP_CEILING_S : d);
}

uint16_t HydraulicGroupEngine::openSecs(const HydraulicGroup &cfg, uint16_t wantS)
{
    uint32_t d = (uint32_t)wantS + cfg.overlapS + CMD_BUDGET_MS / 1000;
    // Com bomba, a válvula sobrevive também ao timer local dela: sem o gateway, a bomba para primeiro.
    d += cfg.bombaZoneId ? (uint32_t)PUMP_MARGIN_S + cfg.startAfterOpenS + cfg.stopBeforeCloseS : WISH_GRACE_MS / 1000;
    return (uint16_t)(d > PUMP_CEILING_S ? PUMP_CEILING_S : d);
}

uint32_t HydraulicGroupEngine::stopLeadMs(const HydraulicGroup &cfg)
{
    // Um comando já em voo, o desligar da bomba e a drenagem.
    return cfg.bombaZoneId ? cfg.stopBeforeCloseS * 1000u + 2 * CMD_BUDGET_MS : 0;
}

size_t HydraulicGroupEngine::coveredCount(const GroupRt &g, const HydraulicGroup &cfg, uint32_t nowMs, const ZoneRt *except)
{
    size_t c = 0;
    for (const auto &z : g.zones)
        if (z.zoneId && z.confirmed && !z.closeFailed && z.localExpiresMs && &z != except &&
            !Throttle::deadlinePassedAt(nowMs, z.localExpiresMs - stopLeadMs(cfg)))
            c++;
    return c;
}

uint16_t HydraulicGroupEngine::pumpSecs(const GroupRt &g, const HydraulicGroup &cfg, uint32_t nowMs) const
{
    size_t wantedOpen = 0;
    for (const auto &z : g.zones)
        wantedOpen += (z.zoneId && z.confirmed && z.wanted);
    // A que está de saída só conta se faltar para o mínimo.
    auto counts = [&](const ZoneRt &z) { return z.zoneId && z.confirmed && (z.wanted || wantedOpen < cfg.minOpen); };
    uint16_t maxDur = 0;
    int32_t limitS = 0; // resto do timer da válvula cuja saída deixa menos de minOpen abertas
    for (const auto &z : g.zones) {
        if (!counts(z))
            continue;
        if (z.wantDurS > maxDur)
            maxDur = z.wantDurS;
        if (!z.localExpiresMs)
            continue;
        const int32_t left = msLeft(z.localExpiresMs, nowMs);
        uint8_t atLeast = 0;
        for (const auto &o : g.zones)
            if (counts(o) && o.localExpiresMs && msLeft(o.localExpiresMs, nowMs) >= left)
                atLeast++;
        if (atLeast >= cfg.minOpen && left / 1000 > limitS)
            limitS = left / 1000;
    }
    limitS -= (int32_t)cfg.stopBeforeCloseS + (int32_t)(CMD_BUDGET_MS / 1000); // o LIGAR pode chegar num reenvio
    if (limitS <= 0)
        return 0;
    const uint16_t d = pumpDur(maxDur ? maxDur : 600u);
    return limitS < (int32_t)d ? (uint16_t)limitS : d;
}

size_t HydraulicGroupEngine::confirmedCount(const GroupRt &g) const
{
    size_t c = 0;
    for (const auto &z : g.zones)
        if (z.zoneId && z.confirmed)
            c++;
    return c;
}

void HydraulicGroupEngine::setDesired(uint8_t groupId, uint8_t zoneId, bool open, uint16_t durationS)
{
    if (groupId == 0 || groupId > MAX_GROUPS)
        return;
    if (open && durationS == 0)
        return; // a estação recusa abrir sem timer: não há o que pedir
    GroupRt &g = rtOf(groupId);
    ZoneRt *z = ensureZone(g, zoneId);
    if (!z)
        return;
    if (!open) {
        clearWish(*z);
        return;
    }
    g.noBridge = false;
    if (!z->wanted) {
        clearWish(*z);
        z->wanted = true;
    } else if (z->sent) {
        if (!z->renew)
            z->openFails = 0;
        z->restamp = z->renew = true;
    }
    z->wantDurS = durationS > PUMP_CEILING_S ? PUMP_CEILING_S : durationS;
}

void HydraulicGroupEngine::skipBridge(uint8_t groupId)
{
    if (groupId == 0 || groupId > MAX_GROUPS)
        return;
    GroupRt &g = rtOf(groupId);
    for (const auto &z : g.zones)
        if (z.zoneId && z.wanted)
            return;
    g.noBridge = true;
}

void HydraulicGroupEngine::stopNow(uint8_t groupId)
{
    if (groupId == 0 || groupId > MAX_GROUPS)
        return;
    for (auto &z : rtOf(groupId).zones)
        clearWish(z);
    skipBridge(groupId);
}

void HydraulicGroupEngine::setPumpBlocked(uint8_t groupId, bool blocked)
{
    if (groupId >= 1 && groupId <= MAX_GROUPS)
        rtOf(groupId).pumpBlocked = blocked;
}

void HydraulicGroupEngine::limitOpen(uint32_t node, uint8_t zoneId, uint16_t maxS)
{
    for (auto &g : rt) {
        PendCmd &p = g.pend;
        if (!p.inUse || p.node != node || p.zoneId != zoneId || p.action != 1 || p.durS <= maxS)
            continue;
        p.expiresMs = deadlineAt(p.expiresMs - p.durS * 1000u, maxS);
        p.durS = maxS;
        if (ZoneRt *z = findZone(g, zoneId))
            z->renew = false; // o teto é da estação: só um novo pedido renova
        return;
    }
}

// INVARIANTE: o glue deve chamar noteSent() no mesmo ciclo do emit (antes de qualquer
// onAck do próximo pump de mensagens). Se o ACK chegasse antes de noteSent, o pend.seq
// ficaria 0 e o onAck não casaria. O glue síncrono do gwTick garante essa ordem.
void HydraulicGroupEngine::noteSent(uint32_t node, uint8_t zoneId, uint8_t action, uint32_t seq)
{
    for (auto &g : rt)
        if (g.pend.inUse && g.pend.node == node && g.pend.zoneId == zoneId && g.pend.action == action) {
            g.pend.resent = g.pend.seq != 0;
            g.pend.seq = seq;
            return;
        }
}

void HydraulicGroupEngine::onAck(uint32_t node, uint32_t ackedSeq)
{
    for (size_t i = 0; i < MAX_GROUPS; i++) {
        GroupRt &g = rt[i];
        if (!g.pend.inUse || g.pend.node != node || g.pend.seq != ackedSeq)
            continue;
        uint8_t za = g.pend.zoneId, ac = g.pend.action;
        const uint32_t expiresMs = g.pend.expiresMs;
        g.pend.inUse = false;
        // Marca confirmação da zona (a bomba não tem ZoneRt: findZone devolve nullptr e o
        // avanço de estado vem só do switch — PUMP_WAIT_ACK/PUMP_OFF_WAIT).
        if (ZoneRt *z = findZone(g, za)) {
            z->confirmed = (ac == 1);
            z->closeFailed = false;
            z->localExpiresMs = (ac == 1) ? expiresMs : 0; // fechada segue desejada se foi pedida de novo nesse meio-tempo
            if (ac == 1)
                z->openFails = 0;
        } else if (ac == 1) {
            g.pumpExpiresMs = g.pumpOffByMs = expiresMs;
        }
        // Avança o estado que aguardava este ACK. O timer da espera seguinte (START_WAIT,
        // X_OVERLAP, DRAIN) já foi ancorado em waitStartMs no instante do emit; NÃO resetar aqui.
        switch (g.state) {
        case State::OPENING:
            g.state = State::START_WAIT;
            break;
        case State::PUMP_WAIT_ACK:
            g.pump = true;
            g.state = State::RUNNING;
            g.reachedRunning = true; // RUNNING estabelecido com bomba on: habilita reconcile (§8.13)
            break;
        case State::X_OPEN_WAIT:
            g.state = State::X_OVERLAP;
            break;
        case State::X_CLOSE_WAIT:
            g.state = State::RUNNING;
            if (g.nextZone)
                g.curZone = g.nextZone;
            g.nextZone = 0;
            g.closeFailStreak = 0; // fechamento bem-sucedido: zera streak
            g.pumpNeedsRenew = true; // transição completou: renovar timer local da bomba (§4.2)
            break;
        case State::PUMP_OFF_WAIT:
            g.pump = false;
            g.drainRestamp = g.pend.resent;
            g.state = State::DRAIN;
            break;
        case State::CLOSE_LAST_WAIT:
            g.state = State::DRAIN; // o tick fecha as demais abertas antes de ir a IDLE
            for (const auto &z : g.zones)
                if (z.zoneId && z.confirmed && !z.wanted)
                    return;
            g.state = State::IDLE;
            g.curZone = 0;
            g.reachedRunning = false; // ciclo encerrado
            break;
        default:
            break;
        }
        return;
    }
}

// NACK: a estação REJEITOU o comando (safe mode, bateria baixa, rate limit). É uma FALHA,
// não um sucesso — encaminha para o mesmo tratamento de onCmdFailed. Localiza o pend por
// (node, seq), captura zoneId/action e delega a onCmdFailed(node, zoneId, action), que
// re-encontra o mesmo pend (casa por node+zoneId+action) e o limpa. A dupla-busca é segura:
// entre onNack e onCmdFailed nada mais mexe no pend.
void HydraulicGroupEngine::onNack(uint32_t node, uint32_t ackedSeq)
{
    for (size_t i = 0; i < MAX_GROUPS; i++) {
        GroupRt &g = rt[i];
        if (!g.pend.inUse || g.pend.node != node || g.pend.seq != ackedSeq)
            continue;
        uint8_t zoneId = g.pend.zoneId, action = g.pend.action;
        onCmdFailed(node, zoneId, action);
        return;
    }
}

// Casamento por (node, zoneId, action) e não por seq: uma zona-membro pertence a
// no máximo UM grupo (HydraulicGroupTable::valid rejeita compartilhamento), então
// (node, zoneId) identifica um único pend de válvula. Compartilhar a mesma zona de
// BOMBA entre grupos é misconfig não suportada. seq não é exposto pelo CommandTracker
// no caminho FAILED, por isso não é usado aqui (onAck usa seq porque o tem).
void HydraulicGroupEngine::onCmdFailed(uint32_t node, uint8_t zoneId, uint8_t action)
{
    for (size_t i = 0; i < MAX_GROUPS; i++) {
        GroupRt &g = rt[i];
        uint8_t groupId = (uint8_t)(i + 1);
        if (!g.pend.inUse || g.pend.node != node || g.pend.zoneId != zoneId || g.pend.action != action)
            continue;
        g.pend.inUse = false;
        ZoneRt *z = findZone(g, zoneId);
        if (action == 1 && !z) {                         // bomba
            const uint32_t expiresMs = g.pend.expiresMs; // sem ACK, vale o antigo ou o novo
            if (!g.pump || msLeft(expiresMs, g.pumpOffByMs) > 0)
                g.pumpOffByMs = expiresMs;
            g.pumpExpiresMs = g.pump ? earlier(g.pumpExpiresMs, expiresMs) : expiresMs;
            g.openFailZone = zoneId;
            g.openFailPending = true;
            g.state = State::RUNNING;
        } else if (action == 1) {
            z->localExpiresMs = earlier(z->localExpiresMs, g.pend.expiresMs); // sem ACK, a estação pode tê-lo acatado
            if (g.state == State::RUNNING) {                                  // renovação de uma válvula já aberta
                if (z->wanted && z->sent) {
                    z->renew = ++z->openFails < MAX_OPEN_FAILS;
                    pushAlert(groupId, GA_OPEN_FAIL_RENEW, zoneId);
                }
                return;
            }
            const bool opening = g.state == State::OPENING;
            if (z->wanted) {
                z->sent = false; // não abriu: a duração não correu
                if (!opening) {
                    g.openFailZone = zoneId;
                    g.openFailPending = true;
                }
                if (++z->openFails >= MAX_OPEN_FAILS)
                    dropWish(groupId, *z);
            }
            g.nextZone = 0;
            g.state = opening ? State::START_WAIT : State::RUNNING; // sem bomba ligada, a partida ainda está por fazer
        } else {                                                    // action == 0: fechar falhou
            if (z)
                z->closeFailed = true;
            else
                g.pump = true; // sem resposta, conta como ligada até o timer dela vencer
            pushAlert(groupId, GA_CLOSE_FAIL, zoneId);
            g.closeFailStreak++;
            // Válvula extra aberta = pressão menor = seguro: NÃO desligar a bomba.
            // Limpa o estado de transição pendente e retorna a RUNNING.
            g.curZone = g.nextZone ? g.nextZone : g.curZone;
            g.nextZone = 0;
            g.state = State::RUNNING;
        }
        return;
    }
}
void HydraulicGroupEngine::observeActual(uint8_t groupId, uint8_t zoneId, bool open)
{
    if (groupId == 0 || groupId > MAX_GROUPS)
        return;
    GroupRt &g = rtOf(groupId);
    ZoneRt *z = findZone(g, zoneId);
    if (!z)
        return;
    z->confirmed = open;
    z->closeFailed = false; // o relato vale mais que a dúvida
    if (!open)
        z->localExpiresMs = 0;
    g.reconcileCheck = true; // tick decide se o actual-set caiu abaixo de minOpen
}

void HydraulicGroupEngine::observePump(uint8_t groupId, bool on)
{
    if (groupId == 0 || groupId > MAX_GROUPS)
        return;
    GroupRt &g = rtOf(groupId);
    if (on || !g.pump || (g.pend.inUse && !findZone(g, g.pend.zoneId)))
        return;     // com comando da bomba no ar, quem decide é a resposta dele
    g.pump = false; // desligou sem o motor mandar (estação reiniciou): o tick drena e recomeça pelo IDLE
    pushAlert(groupId, GA_REBOOT_RECONCILE, g.curZone);
}

HydraulicGroupEngine::State HydraulicGroupEngine::stateOf(uint8_t groupId) const
{
    if (groupId == 0 || groupId > MAX_GROUPS)
        return State::IDLE;
    return rt[groupId - 1].state;
}
bool HydraulicGroupEngine::pumpOn(uint8_t groupId) const
{
    if (groupId == 0 || groupId > MAX_GROUPS)
        return false;
    return rt[groupId - 1].pump;
}

bool HydraulicGroupEngine::wants(uint8_t groupId, uint8_t zoneId) const
{
    if (groupId < 1 || groupId > MAX_GROUPS || zoneId == 0)
        return false;
    for (const auto &z : rt[groupId - 1].zones)
        if (z.zoneId == zoneId)
            return z.wanted;
    return false;
}

uint32_t HydraulicGroupEngine::wishLeftS(uint8_t groupId, uint8_t zoneId, uint32_t nowMs) const
{
    if (groupId < 1 || groupId > MAX_GROUPS)
        return 0;
    uint32_t most = 0;
    for (const auto &z : rt[groupId - 1].zones) {
        if (!z.zoneId || !z.wanted || (zoneId ? z.zoneId != zoneId : !z.sent))
            continue;
        const int32_t left = z.sent && !z.restamp ? msLeft(z.wishEndMs, nowMs) : (int32_t)(z.wantDurS * 1000u);
        if (left > 0 && ((uint32_t)left + 999) / 1000 > most)
            most = ((uint32_t)left + 999) / 1000;
    }
    return most;
}

uint8_t HydraulicGroupEngine::currentZone(uint8_t groupId) const
{
    if (groupId < 1 || groupId > MAX_GROUPS)
        return 0;
    return rt[groupId - 1].curZone;
}

uint8_t HydraulicGroupEngine::openConfirmedCount(uint8_t groupId) const
{
    if (groupId < 1 || groupId > MAX_GROUPS)
        return 0;
    const GroupRt &g = rt[groupId - 1];
    uint8_t n = 0;
    for (size_t i = 0; i < MAX_ZONES; i++)
        if (g.zones[i].zoneId != 0 && g.zones[i].confirmed)
            n++;
    return n;
}

uint8_t HydraulicGroupEngine::pruneStarts(GroupRt &g, uint32_t nowMs) const
{
    uint8_t w = 0;
    for (uint8_t i = 0; i < g.startCount; i++)
        if ((uint32_t)(nowMs - g.startRing[i]) <= START_WINDOW_MS) // com sinal, > 24,8 dias parecia recente
            g.startRing[w++] = g.startRing[i];
    g.startCount = w;
    return w;
}

void HydraulicGroupEngine::registerStart(GroupRt &g, uint32_t nowMs)
{
    pruneStarts(g, nowMs);
    if (g.startCount < MAX_STARTS_HOUR)
        g.startRing[g.startCount++] = nowMs;
    g.lastStartMs = nowMs;
}

size_t HydraulicGroupEngine::tick(const HydraulicGroupTable &tbl, const ZoneTable &zones, uint32_t nowMs,
                                  GroupEmit *out, size_t cap)
{
    size_t emitted = 0;
    for (size_t i = 0; i < MAX_GROUPS && emitted < cap; i++) {
        GroupRt &g = rt[i];
        uint8_t groupId = (uint8_t)(i + 1);
        const HydraulicGroup *cfg = tbl.byId(groupId);
        if (!cfg)
            continue;
        pruneStarts(g, nowMs); // a cada tick: partida esquecida no ring voltaria a parecer recente após 49,7 dias
        if (g.pend.inUse)
            continue; // aguardando ACK: 1 comando em voo por grupo

        const uint8_t minOpen = cfg->minOpen ? cfg->minOpen : 1;
        const size_t maxOpen = cfg->maxOpen == 0 ? MAX_ZONES : (cfg->maxOpen > minOpen ? cfg->maxOpen : minOpen);
        const bool hasPump = cfg->bombaZoneId != 0;
        const uint32_t leadMs = stopLeadMs(*cfg);
        // Fechar antes de abrir deixaria a bomba contra tudo fechado na troca: só vale em grupo sem bomba.
        const bool closeFirst = cfg->transicao == 1 && !hasPump;
        const uint8_t maxStarts = cfg->maxStartsHour < MAX_STARTS_HOUR ? cfg->maxStartsHour : MAX_STARTS_HOUR;

        if (g.pump && Throttle::deadlinePassedAt(nowMs, g.pumpOffByMs + CMD_BUDGET_MS))
            g.pump = false; // passou do timer dela
        for (auto &z : g.zones) {
            if (!z.zoneId)
                continue;
            // Passou do timer da própria estação: fechou, com ou sem heartbeat.
            if (z.confirmed && z.localExpiresMs && Throttle::deadlinePassedAt(nowMs, z.localExpiresMs + CMD_BUDGET_MS)) {
                z.confirmed = false;
                z.localExpiresMs = 0;
            }
            if (!z.wanted || !z.sent)
                continue; // à espera de abrir: a duração não corre
            if (z.restamp) {
                z.wishEndMs = nowMs + z.wantDurS * 1000u;
                z.restamp = false;
            }
            const bool timeUp = Throttle::deadlinePassedAt(nowMs, z.wishEndMs + WISH_GRACE_MS);
            if (!timeUp && (!z.confirmed || !z.localExpiresMs)) {
                pauseWish(z, nowMs); // fechou sem o motor mandar
                continue;
            }
            // A bomba para antes de a estação fechar a válvula, mesmo que falte tempo do pedido.
            const bool valveEnding = z.localExpiresMs && Throttle::deadlinePassedAt(nowMs, z.localExpiresMs - leadMs);
            if (!timeUp && !valveEnding)
                continue;
            if (!timeUp && hasPump && (z.renew || !g.pump))
                dropWish(groupId, z);
            else
                clearWish(z);
        }

        auto firstToOpen = [&]() -> ZoneRt * {
            for (auto &z : g.zones)
                if (z.zoneId && z.wanted && !(z.confirmed && z.sent))
                    return &z;
            return nullptr;
        };
        auto wantedCount = [&]() -> size_t {
            size_t c = 0;
            for (const auto &z : g.zones)
                c += (z.zoneId && z.wanted);
            return c;
        };
        auto anyWanted = [&]() -> bool { return wantedCount() > 0; };
        auto confirmedNotWanted = [&]() -> ZoneRt * {
            for (auto &z : g.zones)
                if (z.zoneId && z.confirmed && !z.wanted)
                    return &z;
            return nullptr;
        };
        auto retryWait = [&](const ZoneRt &z) -> bool { return z.openFails && (uint32_t)(nowMs - z.openMs) < OPEN_RETRY_MS; };
        // Próxima a abrir sem passar de maxOpen; na troca, uma a mais enquanto há outra por fechar.
        auto nextToOpen = [&]() -> ZoneRt * {
            const size_t n = confirmedCount(g);
            const bool swap = n == maxOpen && !closeFirst && confirmedNotWanted();
            for (auto &z : g.zones)
                if (z.zoneId && z.wanted && !(z.confirmed && z.sent) && !retryWait(z) &&
                    (z.confirmed ? n <= maxOpen : (n < maxOpen || swap)))
                    return &z;
            return nullptr;
        };
        // Aberta que sobra: sem pedido ou, acima de maxOpen, uma pedida de novo que volta a esperar a vez.
        auto surplus = [&](bool retryFailed) -> ZoneRt * {
            for (auto &z : g.zones)
                if (z.zoneId && z.confirmed && !z.wanted && (retryFailed || !z.closeFailed))
                    return &z;
            if (confirmedCount(g) > maxOpen)
                for (auto &z : g.zones)
                    if (z.zoneId && z.confirmed && z.wanted && !z.sent)
                        return &z;
            return nullptr;
        };
        auto deferCode = [&]() -> uint8_t {
            if (!hasPump)
                return GA_NONE;
            if (maxStarts != 0 && pruneStarts(g, nowMs) >= maxStarts)
                return GA_DEFER_RATE;
            return wantedCount() < minOpen ? GA_DEFER_MINOPEN : GA_NONE;
        };

        GroupEmit e;
        auto openValve = [&](const ZoneRt &z, uint16_t wantS) -> bool {
            if (!resolve(zones, z.zoneId, e))
                return false;
            e.action = 1;
            e.durationS = openSecs(*cfg, wantS);
            arm(g, e, nowMs);
            out[emitted++] = e;
            return true;
        };
        auto startWish = [&](ZoneRt &z) -> bool {
            if (!openValve(z, z.wantDurS)) {
                dropWish(groupId, z);
                return false;
            }
            z.sent = true;
            z.restamp = false;
            z.renew = e.durationS == PUMP_CEILING_S; // não coube a folga: renova perto do fim
            z.wishEndMs = nowMs + z.wantDurS * 1000u;
            z.openMs = nowMs;
            g.waitStartMs = nowMs; // âncora de partida_apos_abrir_s e de sobreposicao_s
            return true;
        };
        auto closeValve = [&](const ZoneRt &z) -> bool {
            if (!resolve(zones, z.zoneId, e))
                return false;
            e.action = 0;
            e.durationS = 0;
            arm(g, e, nowMs);
            out[emitted++] = e;
            return true;
        };
        auto stopPump = [&](uint8_t code, uint8_t zoneId) {
            if (!resolve(zones, cfg->bombaZoneId, e))
                return;
            e.action = 0;
            e.durationS = 0;
            arm(g, e, nowMs);
            g.waitStartMs = nowMs; // âncora do DRAIN (parar_antes_de_fechar_s)
            g.state = State::PUMP_OFF_WAIT;
            if (code != GA_NONE)
                pushAlert(groupId, code, zoneId);
            out[emitted++] = e;
        };

        if (hasPump && g.pumpBlocked) {
            if (anyWanted())
                dropWishes(groupId, g, GA_OPEN_FAIL_PUMPOFF, g.pump && g.curZone ? g.curZone : cfg->bombaZoneId);
            if (g.pump && (g.state == State::RUNNING || g.state == State::X_OVERLAP)) {
                stopPump(GA_PUMP_OFF, cfg->bombaZoneId); // sem ponte de funcionamento_min
                continue;
            }
        }

        switch (g.state) {
        case State::IDLE: {
            if (!anyWanted())
                break;
            for (auto &z : g.zones)
                if (z.zoneId && z.wanted && z.sent)
                    pauseWish(z, nowMs); // ficou aberta de um ciclo interrompido: recomeça com o que falta
            ZoneRt *first = firstToOpen();
            if (!first)
                break;
            if (hasPump && !zones.byId(cfg->bombaZoneId)) { // sem bomba: nem abre as válvulas
                dropWish(groupId, *first);
                break;
            }
            // Partidas esgotadas ou zonas de menos: adia, sem deixar válvula aberta sem bomba.
            if (const uint8_t code = deferCode()) {
                for (auto &z : g.zones)
                    if (z.zoneId && z.wanted && z.confirmed && closeValve(z)) {
                        g.state = State::CLOSE_LAST_WAIT;
                        break;
                    }
                if (g.state == State::IDLE) {
                    g.state = State::DEFERRED;
                    pushAlert(groupId, code, 0);
                }
                break;
            }
            if (ZoneRt *w = nextToOpen()) {
                if (startWish(*w)) {
                    g.curZone = w->zoneId;
                    g.state = State::OPENING;
                }
            } else if (ZoneRt *x = surplus(true)) { // já no teto: fecha a que sobra antes de abrir outra
                if (closeValve(*x))
                    g.state = State::CLOSE_LAST_WAIT;
            }
            break;
        }
        case State::START_WAIT: {
            if (!anyWanted()) { // cancelado antes da partida: não liga a bomba só para desligar
                g.waitStartMs = nowMs;
                g.state = State::DRAIN;
                break;
            }
            // Abre min_abertas_com_bomba válvulas ANTES da bomba, uma por vez (cada open re-ancora o timer).
            size_t ready = 0;
            for (const auto &z : g.zones)
                ready += (z.zoneId && z.wanted && z.sent && z.confirmed);
            if (ready < minOpen) {
                if (ZoneRt *w = nextToOpen()) {
                    if (startWish(*w)) {
                        g.curZone = w->zoneId;
                        g.state = State::OPENING;
                    }
                    break;
                }
                ZoneRt *p = firstToOpen();
                if (p && retryWait(*p))
                    break;
                if (hasPump) {
                    if (!p) // as outras falharam ou foram canceladas: não chega ao mínimo
                        dropWishes(groupId, g, GA_DEFER_MINOPEN, 0);
                    g.waitStartMs = nowMs;
                    g.state = State::DRAIN;
                    break;
                }
            }
            // §8.10 simultaneidade: grupo sem bomba vai direto a RUNNING.
            // Não espera startAfterOpenS (não há bomba a proteger) e não emite GPO de bomba.
            if (!hasPump) {
                g.state = State::RUNNING;
                break;
            }
            // Timer ancorado no INSTANTE DO EMIT do open (não no ACK): mede partida_apos_abrir_s
            // desde o envio do comando. Para ACK local rápido é equivalente; NÃO re-ancorar no onAck.
            if (nowMs - g.waitStartMs < (uint32_t)cfg->startAfterOpenS * 1000)
                break;
            const uint16_t secs = pumpSecs(g, *cfg, nowMs);
            if (secs == 0 || !resolve(zones, cfg->bombaZoneId, e)) // 0 na estação seria "ligada pelo teto"
                break;
            e.action = 1;
            e.durationS = secs;
            arm(g, e, nowMs);
            g.state = State::PUMP_WAIT_ACK;
            registerStart(g, nowMs); // registra partida da bomba (max_partidas_hora + bridging)
            pushAlert(groupId, GA_PUMP_ON, cfg->bombaZoneId);
            out[emitted++] = e;
            break;
        }
        case State::RUNNING: {
            if (g.openFailPending && hasPump && g.openFailZone == cfg->bombaZoneId) {
                // A bomba não confirmou a partida ou a renovação: aborta o ciclo com segurança.
                g.openFailPending = false;
                dropWishes(groupId, g, GA_OPEN_FAIL_PUMPOFF, g.openFailZone);
                stopPump(GA_NONE, 0); // sem ACK não quer dizer desligada: só fecha as válvulas depois deste
                break;
            }
            if (hasPump && !g.pump) { // sem bomba não há o que manter: drena, e o IDLE recomeça se houver pedido
                g.openFailPending = false;
                g.waitStartMs = nowMs;
                g.state = State::DRAIN;
                break;
            }
            if (!anyWanted())
                g.openFailPending = false; // parada pedida: não renovar a corrente nem insistir em abrir
            if (g.openFailPending) {
                g.openFailPending = false;
                if (g.pump && coveredCount(g, *cfg, nowMs) < minOpen) { // não dá p/ esperar outra tentativa
                    stopPump(GA_OPEN_FAIL_PUMPOFF, g.openFailZone);
                    break;
                }
                pushAlert(groupId, GA_OPEN_FAIL_RENEW, g.openFailZone);
                // Segura aberta a que ia fechar, só pela folga; o próximo tick retenta a outra.
                ZoneRt *cur = findZone(g, g.curZone);
                if (g.pump && cur && cur->confirmed && !cur->wanted && openValve(*cur, 0)) {
                    g.pumpNeedsRenew = true;
                    break;
                }
            }
            // Ordered shutdown: falhas de fechamento persistentes com maxOpen excedido.
            if (cfg->maxOpen != 0 && g.closeFailStreak > cfg->maxOpen && g.pump) {
                g.closeFailStreak = 0;
                stopPump(GA_ORDERED_SHUTDOWN, 0);
                break;
            }
            // §8.13 reconciliação por heartbeat: observeActual sinalizou mudança de estado.
            // Se o actual-set caiu abaixo de minOpen enquanto a bomba está ligada, faz parada
            // ordenada (GA_REBOOT_RECONCILE) — cobre estação reiniciando com válvula fechada.
            if (g.reconcileCheck) {
                g.reconcileCheck = false;
                if (g.reachedRunning && g.pump && confirmedCount(g) < minOpen) {
                    stopPump(GA_REBOOT_RECONCILE, 0);
                    break;
                }
            }
            // Pedido que passa do timer da estação (reaberta, ou perto do teto): renova antes da hora de parar.
            ZoneRt *late = nullptr;
            for (auto &z : g.zones)
                if (z.zoneId && z.wanted && z.sent && z.confirmed && z.renew &&
                    msLeft(z.wishEndMs + WISH_GRACE_MS, z.localExpiresMs - leadMs) > 0 &&
                    Throttle::deadlinePassedAt(nowMs, z.localExpiresMs - leadMs - 4 * CMD_BUDGET_MS)) {
                    late = &z;
                    break;
                }
            if (late) {
                const int32_t left = msLeft(late->wishEndMs, nowMs);
                if (openValve(*late, left > 0 ? (uint16_t)(((uint32_t)left + 999) / 1000) : 0)) {
                    late->renew = e.durationS == PUMP_CEILING_S;
                    g.pumpNeedsRenew = true;
                    break;
                }
            }
            ZoneRt *waiting = firstToOpen();
            ZoneRt *old = confirmedNotWanted();
            if (waiting && old && closeFirst) { // fechar_antes_de_abrir: fecha a antiga PRIMEIRO
                if (closeValve(*old)) {
                    g.nextZone = waiting->zoneId;
                    g.state = State::X_CLOSE_WAIT; // onAck volta a RUNNING; próximo tick abre a nova
                }
                break;
            }
            if (ZoneRt *w = nextToOpen()) { // nova zona a abrir (transição)
                if (startWish(*w)) {
                    g.nextZone = w->zoneId;
                    g.state = State::X_OPEN_WAIT; // abrir_antes_de_fechar
                }
                break;
            }
            if (!anyWanted()) { // fim: desliga bomba
                if (!g.pump) {
                    g.waitStartMs = nowMs;
                    g.state = State::DRAIN;
                    break;
                }
                // Bridging: até minRunMin mantém a bomba (ponte), mas nunca além das válvulas ou do timer dela
                if (!g.noBridge && cfg->minRunMin != 0 && (uint32_t)(nowMs - g.lastStartMs) < (uint32_t)cfg->minRunMin * 60000u &&
                    coveredCount(g, *cfg, nowMs) >= minOpen && msLeft(g.pumpExpiresMs, nowMs) > (int32_t)CMD_BUDGET_MS)
                    break;
                stopPump(GA_PUMP_OFF, cfg->bombaZoneId);
                break;
            }
            // Fecha a que sobra, se as outras bastam para a bomba.
            ZoneRt *extra = surplus(waiting != nullptr);
            if (extra && (!g.pump || coveredCount(g, *cfg, nowMs, extra) >= minOpen)) {
                if (closeValve(*extra)) {
                    for (const auto &z : g.zones)
                        if (z.zoneId && z.wanted && z.confirmed && &z != extra)
                            g.nextZone = z.zoneId;
                    g.state = State::X_CLOSE_WAIT;
                }
                break;
            }
            if (g.pump && coveredCount(g, *cfg, nowMs) < minOpen) { // vão restar menos de minOpen: encerra o ciclo
                dropWishes(groupId, g, GA_DEFER_MINOPEN, 0);
                stopPump(GA_NONE, 0);
                break;
            }
            // (3) steady: renova a bomba após uma transição, ou se o timer local dela acaba antes das válvulas (§4.2).
            if (g.pump) {
                const uint16_t secs = pumpSecs(g, *cfg, nowMs);
                const int32_t left = msLeft(g.pumpExpiresMs, nowMs);
                const bool ending = left < (int32_t)(2 * CMD_BUDGET_MS) && (int32_t)(secs * 1000) > left + 30000;
                if (secs == 0 || !(g.pumpNeedsRenew || ending) || !resolve(zones, cfg->bombaZoneId, e))
                    break;
                e.action = 1;
                e.durationS = secs;
                arm(g, e, nowMs);
                g.pumpNeedsRenew = false;
                g.state = State::PUMP_WAIT_ACK; // ao ACK: pump segue true, volta a RUNNING (sem novo GA_PUMP_ON)
                out[emitted++] = e;
            }
            break;
        }
        case State::X_OVERLAP: {
            if (nowMs - g.waitStartMs < (uint32_t)cfg->overlapS * 1000 && (!g.pump || coveredCount(g, *cfg, nowMs) >= minOpen))
                break;
            ZoneRt *old = confirmedNotWanted();
            // Nada a fechar, ou a nova caiu e a antiga é quem segura a bomba: volta a RUNNING
            if (!old || (g.pump && coveredCount(g, *cfg, nowMs, old) < minOpen)) {
                g.state = State::RUNNING;
                g.curZone = g.nextZone;
                g.nextZone = 0;
                g.pumpNeedsRenew = true; // transição completou: renovar timer local da bomba (§4.2)
                break;
            }
            if (closeValve(*old))
                g.state = State::X_CLOSE_WAIT;
            break;
        }
        case State::DRAIN: {
            if (g.drainRestamp) {
                g.drainRestamp = false;
                g.waitStartMs = nowMs;
            }
            if (nowMs - g.waitStartMs < (uint32_t)cfg->stopBeforeCloseS * 1000)
                break;
            ZoneRt *last = confirmedNotWanted();
            if (!last) {
                g.state = State::IDLE;
                g.curZone = 0;
                g.reachedRunning = false; // ciclo encerrado
                break;
            }
            if (closeValve(*last))
                g.state = State::CLOSE_LAST_WAIT;
            break;
        }
        case State::DEFERRED:
            // Aguarda partidas ou zonas que faltam; no próximo tick em IDLE reabre as zonas.
            if (!anyWanted() || deferCode() == GA_NONE)
                g.state = State::IDLE;
            break;
        default:
            break;
        }
    }
    return emitted;
}
