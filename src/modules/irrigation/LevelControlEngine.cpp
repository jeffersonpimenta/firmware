#include "modules/irrigation/LevelControlEngine.h"

LevelControlEngine::Rt &LevelControlEngine::rtFor(uint8_t id)
{
    for (auto &s : rt)
        if (s.id == id)
            return s;
    for (auto &s : rt)
        if (s.id == 0) {
            s = Rt{};
            s.id = id;
            return s;
        }
    return rt[0]; // não deve acontecer (rt dimensionado = tabela)
}

size_t LevelControlEngine::evaluate(const LevelControlTable &tbl, const LevelInput *inputs, size_t nInputs,
                                    uint32_t nowMs, LevelIntent *out, size_t maxOut)
{
    size_t no = 0;
    for (size_t i = 0; i < tbl.count() && i < nInputs; i++) {
        const LevelRule *r = tbl.ruleAt(i);
        if (!r)
            break;
        Rt &s = rtFor(r->id);
        const LevelInput &in = inputs[i];

        // --- Boia muda/ausente: fail-safe desliga + alerta 1×/episódio ---
        if (!in.present || !in.fresh) {
            if (s.on || !s.staleAlerted) {
                if (no < maxOut)
                    out[no++] = LevelIntent{r->id, r->targetZoneId, LevelIntent::Act::STALE_STOP, 0};
                s.on = false;
                s.lastOffMs = nowMs;
                s.staleAlerted = true;
            }
            continue;
        }
        s.staleAlerted = false;

        bool wantOn = (in.active == r->ligaQuandoAtivo);

        if (!s.on) {
            const uint32_t offS = (s.held && r->minOffS < HOLD_MIN_S) ? HOLD_MIN_S : r->minOffS;
            if (wantOn && (uint32_t)(nowMs - s.lastOffMs) >= offS * 1000u) {
                if (no < maxOut)
                    out[no++] = LevelIntent{r->id, r->targetZoneId, LevelIntent::Act::START, OPEN_CEILING_S};
                s.on = true;
                s.driven = false;
                s.held = false;
                s.lastOnMs = nowMs;
                s.lastRenewMs = nowMs;
            }
        } else {
            if (!wantOn && (uint32_t)(nowMs - s.lastOnMs) >= (uint32_t)r->minOnS * 1000u) {
                if (no < maxOut)
                    out[no++] = LevelIntent{r->id, r->targetZoneId, LevelIntent::Act::STOP, 0};
                s.on = false;
                s.lastOffMs = nowMs;
            } else if (wantOn && (uint32_t)(nowMs - s.lastRenewMs) >= RENEW_INTERVAL_MS) {
                if (no < maxOut)
                    out[no++] = LevelIntent{r->id, r->targetZoneId, LevelIntent::Act::RENEW, OPEN_CEILING_S};
                s.lastRenewMs = nowMs;
            }
        }
    }
    return no;
}

bool LevelControlEngine::drives(uint8_t ruleId) const
{
    for (const auto &s : rt)
        if (s.id == ruleId)
            return s.on && s.driven;
    return false;
}

bool LevelControlEngine::noteDriven(uint8_t ruleId)
{
    for (auto &s : rt)
        if (ruleId != 0 && s.id == ruleId && s.on && !s.driven) {
            s.driven = true;
            return true;
        }
    return false;
}

bool LevelControlEngine::release(const LevelControlTable &tbl, const LevelRule &old, uint32_t nowMs)
{
    bool close = old.id != 0 && drives(old.id);
    for (size_t i = 0; i < tbl.count(); i++) {
        const LevelRule *r = tbl.ruleAt(i);
        if (r->id != old.id && r->targetZoneId == old.targetZoneId && drives(r->id))
            close = false;
    }
    for (auto &s : rt) {
        if (old.id == 0 || s.id != old.id)
            continue;
        if (!tbl.byId(old.id)) {
            s = Rt{};
        } else {
            if (s.on)
                s.lastOffMs = nowMs; // minOffS também vale entre a regra antiga e a nova
            s.on = false;
            s.staleAlerted = false;
        }
    }
    return close;
}

void LevelControlEngine::holdOff(uint32_t nowMs)
{
    for (auto &s : rt) {
        s.on = false;
        s.held = true;
        s.lastOffMs = nowMs;
    }
}
