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
