#include "IrrigationSettings.h"
#include "DebugConfiguration.h"
#include "modules/irrigation/StagedFile.h"
#include <string.h>

static const char *SETTINGS_PATH = "/prefs/irrigation.dat";
static const char *SETTINGS_TMP = "/prefs/irrigation.tmp";

bool migrateIrrigationSettings(const uint8_t *raw, size_t n, IrrigationSettings &out)
{
    // Greenfield v9: aceita apenas blob com magic IRR2 e tamanho exato.
    // Blobs IRR1 (v1..v8) sao rejeitados — caller usa defaults.
    if (n < 6)
        return false;
    uint32_t magic;
    memcpy(&magic, raw, 4);
    if (magic != IrrigationSettings::MAGIC)
        return false;
    if (n != sizeof(IrrigationSettings))
        return false;
    memcpy(&out, raw, sizeof(out));
    return true;
}

bool loadIrrigationSettings(IrrigationSettings &s)
{
    uint8_t raw[sizeof(IrrigationSettings)];
    size_t n = stagedFileLoad(SETTINGS_PATH, SETTINGS_TMP, raw, sizeof(raw));
    if (n == 0)
        return false;
    IrrigationSettings tmp;
    if (!migrateIrrigationSettings(raw, n, tmp)) {
        LOG_WARN("Irrigation settings invalid or legacy magic (len=%u), using defaults", (unsigned)n);
        return false;
    }
    s = tmp;
    return true;
}

bool saveIrrigationSettings(const IrrigationSettings &s)
{
    return stagedFileSave(SETTINGS_PATH, SETTINGS_TMP, &s, sizeof(s));
}

IrrigationSettings factoryResetSettings(const IrrigationSettings &cur)
{
    IrrigationSettings def;
    def.role = IRRIGATION_ROLE_UNSET;
    def.numValves = cur.numValves;
    memcpy(def.pinsHbridgeA, cur.pinsHbridgeA, sizeof(def.pinsHbridgeA));
    memcpy(def.pinsHbridgeB, cur.pinsHbridgeB, sizeof(def.pinsHbridgeB));
    memcpy(def.pinsDigitalIn, cur.pinsDigitalIn, sizeof(def.pinsDigitalIn));
    def.digitalInActiveLow = cur.digitalInActiveLow;
    def.pinBtn = cur.pinBtn;
    def.pinLed = cur.pinLed;
    memcpy(def.pinsGpo, cur.pinsGpo, sizeof(def.pinsGpo));
    def.pinTamper = cur.pinTamper;
    def.hwFlags = cur.hwFlags;
    memcpy(def.pinsRemoteLed, cur.pinsRemoteLed, sizeof(def.pinsRemoteLed));
    for (uint8_t i = 0; i < IrrigationSettings::MAX_SENSORS; i++) {
        def.sensores[i].pino = cur.sensores[i].pino;
        def.sensores[i].tipo = cur.sensores[i].tipo;
        def.sensores[i].flags = cur.sensores[i].flags;
    }
    return def;
}

bool loadBootSettings(IrrigationSettings &s, bool &wasReset)
{
    wasReset = false;
    if (!loadIrrigationSettings(s))
        return false;
    if (s.role != IRRIGATION_ROLE_UNSET)
        return true;
    wasReset = true;
    s.role = (uint8_t)IrrigationRole::ESTACAO;
    return false;
}
