#include "StationMonitor.h"

// ============================================================================
// AlertCenter implementation
// ============================================================================

void AlertCenter::push(const Alert &a)
{
    ring[writeIdx] = a;
    writeIdx = (writeIdx + 1) % MAX;
    if (numAlerts < MAX) {
        numAlerts++;
    }
}

bool AlertCenter::pushUnique(const Alert &a)
{
    for (size_t i = 0; i < numAlerts; i++) {
        const Alert &b = at(i);
        if (!b.acked && b.type == a.type && b.node == a.node && b.arg == a.arg)
            return false;
    }
    push(a);
    return true;
}

size_t AlertCenter::count() const
{
    return numAlerts;
}

const Alert &AlertCenter::at(size_t i) const
{
    // Index 0 = most recent
    // Most recent is at (writeIdx - 1) mod MAX
    size_t actualIdx = (writeIdx + MAX - 1 - i) % MAX;
    return ring[actualIdx];
}

bool AlertCenter::ackMatch(uint32_t node, AlertType type, uint32_t arg, uint32_t atMs)
{
    bool matched = false;
    for (size_t i = 0; i < numAlerts; i++) {
        size_t idx = (writeIdx + MAX - 1 - i) % MAX; // mesma projeção lógica de at()
        Alert &a = ring[idx];
        if (a.type == type && a.node == node && a.arg == arg && a.atMs == atMs) {
            a.acked = true;
            matched = true;
        }
    }
    return matched;
}

void AlertCenter::ackAll()
{
    for (Alert &a : ring)
        a.acked = true; // push() sobrescreve o slot inteiro: alerta novo volta a nascer pendente
}

size_t AlertCenter::unackedCount() const
{
    size_t n = 0;
    for (size_t i = 0; i < numAlerts; i++) {
        const Alert &a = at(i);
        if (a.type == AlertType::NONE || a.acked)
            continue;
        n++;
    }
    return n;
}

// ============================================================================
// StationMonitor implementation
// ============================================================================

StationMonitor::StationState *StationMonitor::findOrCreate(uint32_t node, uint32_t nowMs, bool registered)
{
    // Try to find existing
    for (size_t i = 0; i < MAX; i++) {
        if (stations[i].node == node) {
            return &stations[i];
        }
    }

    // Slot livre; senão o menos ouvido, com os nós avulsos saindo antes dos registrados.
    StationState *slot = nullptr;
    for (auto &s : stations) {
        if (s.node == 0) {
            slot = &s;
            break;
        }
        if (s.registered && !registered)
            continue;
        const bool older = slot && (uint32_t)(nowMs - s.lastHeardMs) > (uint32_t)(nowMs - slot->lastHeardMs);
        if (!slot || (slot->registered && !s.registered) || (slot->registered == s.registered && older))
            slot = &s;
    }
    if (!slot)
        return nullptr; // só há registrados e o novo é avulso

    *slot = StationState{};
    slot->node = node;
    slot->lastHeardMs = nowMs;
    return slot;
}

void StationMonitor::remove(uint32_t node)
{
    if (node == 0)
        return;
    if (StationState *s = findMutable(node))
        *s = StationState{};
}

const StationMonitor::StationState *StationMonitor::find(uint32_t node) const
{
    for (size_t i = 0; i < MAX; i++) {
        if (stations[i].node == node) {
            return &stations[i];
        }
    }
    return nullptr;
}

StationMonitor::StationState *StationMonitor::findMutable(uint32_t node)
{
    for (size_t i = 0; i < MAX; i++) {
        if (stations[i].node == node) {
            return &stations[i];
        }
    }
    return nullptr;
}

uint8_t StationMonitor::calculateLevel(uint16_t vbatCentiV, uint16_t avisoCv, uint16_t criticoCv)
{
    // Hibernação fica sempre abaixo do crítico, também para quem o baixou (bateria de tensão menor).
    const uint16_t belowCv = criticoCv > CRITICO_CV - HIBER_CV ? criticoCv - (CRITICO_CV - HIBER_CV) : 0;
    const uint16_t hiberCv = belowCv < HIBER_CV ? belowCv : HIBER_CV;
    // Calculate level based on simple thresholds
    if (vbatCentiV < hiberCv) {
        return 3; // hibernacao
    } else if (vbatCentiV < criticoCv) {
        return 2; // critico
    } else if (vbatCentiV < avisoCv) {
        return 1; // aviso
    }
    return 0; // normal
}

int StationMonitor::onHeartbeat(uint32_t node, uint16_t vbatCentiV, uint16_t rebootCount, uint32_t nowMs, Alert out[3],
                                bool registered, uint16_t avisoCv, uint16_t criticoCv)
{
    if (node == 0) return 0;
    if (avisoCv == 0)
        avisoCv = AVISO_CV;
    if (criticoCv == 0)
        criticoCv = CRITICO_CV;
    StationState *state = findOrCreate(node, nowMs, registered);
    if (!state) {
        return 0; // Cannot create more stations
    }

    int alertCount = 0;
    state->lastHeardMs = nowMs;
    state->registered = registered;

    if (!state->everHeard) {
        state->everHeard = true;
        state->silentFired = false;
        // Initialize level from current reading without firing an alert
        state->level = calculateLevel(vbatCentiV, avisoCv, criticoCv);
    } else {
        // Clear silent fired on heartbeat (back online)
        if (state->silentFired) {
            state->silentFired = false;
            if (alertCount < 3) {
                out[alertCount].type = AlertType::BACK_ONLINE;
                out[alertCount].node = node;
                out[alertCount].arg = 0;
                out[alertCount].atMs = nowMs;
                alertCount++;
            }
        }
    }

    // ========== Battery monitoring ==========
    // Hysteresis logic:
    // Down: immediate transition when crossing level threshold going down
    // Up: only transition when reaching level_threshold + HYST_CV

    // Check if level should go DOWN (immediate) using simple level calculation
    uint8_t simpleLevel = calculateLevel(vbatCentiV, avisoCv, criticoCv);

    if (simpleLevel > state->level) {
        // Battery voltage went below threshold - transition DOWN immediately (level number increases)
        state->level = simpleLevel;
        AlertType levelAlert;
        switch (simpleLevel) {
            case 1:
                levelAlert = AlertType::BATT_AVISO;
                break;
            case 2:
                levelAlert = AlertType::BATT_CRITICO;
                break;
            case 3:
                levelAlert = AlertType::BATT_HIBERNACAO;
                break;
            default:
                levelAlert = AlertType::NONE;
        }
        if (levelAlert != AlertType::NONE && alertCount < 3) {
            out[alertCount].type = levelAlert;
            out[alertCount].node = node;
            out[alertCount].arg = vbatCentiV;
            out[alertCount].atMs = nowMs;
            alertCount++;
        }
    } else {
        // Check for upward recovery with hysteresis
        // Upward recovery requires crossing current_level_threshold + HYST_CV

        if (state->level == 1) {
            // Currently aviso, go normal if >= AVISO+HYST
            if (vbatCentiV >= avisoCv + HYST_CV) {
                state->level = 0;
                if (alertCount < 3) {
                    out[alertCount].type = AlertType::BATT_RECUPEROU;
                    out[alertCount].node = node;
                    out[alertCount].arg = vbatCentiV;
                    out[alertCount].atMs = nowMs;
                    alertCount++;
                }
            }
        } else if (state->level == 2) {
            // Currently critico, check recovery paths
            if (vbatCentiV >= avisoCv + HYST_CV) {
                // Full recovery to normal
                state->level = 0;
                if (alertCount < 3) {
                    out[alertCount].type = AlertType::BATT_RECUPEROU;
                    out[alertCount].node = node;
                    out[alertCount].arg = vbatCentiV;
                    out[alertCount].atMs = nowMs;
                    alertCount++;
                }
            } else if (vbatCentiV >= criticoCv + HYST_CV) {
                // Recover to aviso (no alert on intermediate recovery)
                state->level = 1;
            }
        } else if (state->level == 3) {
            // Currently hibernacao, check recovery paths
            if (vbatCentiV >= avisoCv + HYST_CV) {
                // Full recovery to normal
                state->level = 0;
                if (alertCount < 3) {
                    out[alertCount].type = AlertType::BATT_RECUPEROU;
                    out[alertCount].node = node;
                    out[alertCount].arg = vbatCentiV;
                    out[alertCount].atMs = nowMs;
                    alertCount++;
                }
            } else if (vbatCentiV >= criticoCv + HYST_CV) {
                // Recover to critico (no alert on intermediate recovery)
                state->level = 2;
            }
            // Note: if vbatCentiV >= HIBER_CV + HYST_CV but below CRITICO_CV + HYST_CV, we stay in level 3
        }
    }

    // ========== Reboot monitoring ==========
    uint32_t windowAgeMs = nowMs - state->rebootWindowStartMs;
    if (!state->rebootInitialized || windowAgeMs > 24 * 60 * 60 * 1000u) {
        // Start new window (first ever, or 24-h renewal)
        state->rebootWindowStartMs = nowMs;
        state->rebootBase = rebootCount;
        state->rebootInitialized = true;
        state->anomalyFired = false;
    } else {
        // Check if anomaly
        uint16_t rebootDelta = rebootCount - state->rebootBase;
        if (rebootDelta > REBOOT_LIMIT_24H && !state->anomalyFired) {
            state->anomalyFired = true;
            if (alertCount < 3) {
                out[alertCount].type = AlertType::REBOOT_ANOMALY;
                out[alertCount].node = node;
                out[alertCount].arg = rebootCount;
                out[alertCount].atMs = nowMs;
                alertCount++;
            }
        }
    }

    return alertCount;
}

bool StationMonitor::checkSilence(uint32_t node, uint32_t silencioMs, uint32_t nowMs, Alert &out)
{
    if (node == 0) return false;
    StationState *state = findMutable(node);
    if (!state || !state->everHeard) {
        return false; // Never heard or not found
    }

    uint32_t elapsed = nowMs - state->lastHeardMs;
    if (elapsed > silencioMs && !state->silentFired) {
        state->silentFired = true;
        out.type = AlertType::SILENT;
        out.node = node;
        out.arg = 0;
        out.atMs = nowMs;
        return true;
    }

    return false;
}

uint32_t StationMonitor::lastHeardMs(uint32_t node) const
{
    const StationState *state = find(node);
    if (!state) {
        return 0;
    }
    return state->lastHeardMs;
}
