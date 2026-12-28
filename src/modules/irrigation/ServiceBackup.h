#pragma once
#include <cstddef>
#include <cstdint>

namespace IrrigationService {

size_t base64Encode(const uint8_t *in, size_t n, char *out, size_t cap);
int base64Decode(const char *in, size_t n, uint8_t *out, size_t cap);

// ── Structural JSON scanner (brace/bracket/string-aware; slices point into source) ──
struct Slice {
    const char *p = nullptr;
    size_t n = 0;
};
// Value slice for a top-level key in an object. false = absent.
bool jsonMember(const char *obj, size_t n, const char *key, Slice &out);
// false = truncated: an object, array or string is still open at the end.
bool jsonComplete(const char *json, size_t n);
// Iterate array elements; cb returns false to stop early.
bool jsonForEachArray(Slice arr, void *ctx, bool (*cb)(void *, Slice elem));
// Iterate object members (dynamic keys); cb(ctx, keyWithoutQuotes, valueSlice).
bool jsonForEachMember(Slice obj, void *ctx, bool (*cb)(void *, Slice key, Slice val));
// Scalar getters on an object slice.
bool jsonStr(Slice obj, const char *key, char *out, size_t cap);
bool jsonInt(Slice obj, const char *key, int64_t &out);

// ── Multi-client envelope ───────────────────────────────────────────────────
// Iterate the clients[] array of an envelope; cb returns false to stop early.
bool envelopeForEachClient(const char *json, size_t n, void *ctx, bool (*cb)(void *, Slice client));
// fmt=="irrig-vault", version==1, each client has id + gateway + canal.psk_b64 (valid base64).
bool validateEnvelope(const char *json, size_t n, char *err, size_t errCap);

// ── Light profile (operational fields kept in RAM; §11.2 parse-light) ────────
struct LightStation {
    uint32_t node = 0;
    char name[24] = {0};
    int32_t lat = 0, lon = 0;
};
struct LightProfile {
    char id[32] = {0};
    char nome[32] = {0};
    char canalNome[13] = {0}; // Meshtastic channel name ≤ 12 + NUL
    char pskB64[48] = {0};
    uint8_t preset = 0; // ModemPreset enum value
    uint32_t gateway = 0;
    LightStation estacoes[16];
    uint8_t estacaoCount = 0;
};
constexpr uint8_t PRESET_UNKNOWN = 0xFF; // nome que este firmware não conhece: a troca de rede é recusada
uint8_t presetFromString(const char *s); // "LONG_FAST"→0…; PRESET_UNKNOWN se não existe
const char *presetToString(uint8_t p);   // "UNKNOWN" se não existe
uint32_t parseNodeHex(const char *s); // "!a1b2c3d4"→0xa1b2c3d4; leading '!' optional
bool extractLight(Slice client, LightProfile &out);

// Id do cliente no cofre. Backups antigos trazem todos GENERIC_ID, e uma fazenda sobrescrevia a outra.
constexpr const char *GENERIC_ID = "gateway";
void farmId(uint32_t gateway, char out[32]); // "gw-a1b2c3d4"
// Id sob o qual guardar `client`: o escrito pelo operador, ou o da fazenda. `genericGw` = gateway do perfil que
// já está no cofre com GENERIC_ID (0 = nenhum): a mesma fazenda continua a atualizar esse perfil.
bool storageId(Slice client, uint32_t genericGw, char out[32]);

// ── §5.5 client backup assembly (glue builds sub-arrays via IrrigationWeb::build*) ──
struct BackupSource {
    const char *id = "";
    const char *nome = "";
    const char *canalNome = "";
    const char *pskB64 = "";
    uint8_t preset = 0;
    uint32_t gateway = 0;
    const char *estacoesJson = "[]";      // "[{no,nome,lat,lon}]"
    const char *snapshotEpochJson = "{}"; // "{\"!e5f6a7b8\":17}"
    const char *zonasJson = "[]";
    const char *programasJson = "[]";
    const char *intertravamentosJson = "[]";
    const char *gruposJson = "[]";
    const char *sensorNamesJson = nullptr;   // "[{node,sensor,nome}]"; nullptr omits the section
    const char *weatherRulesJson = nullptr;  // "[{id,nome,...}]"; nullptr omits the section
    const char *weatherConfigJson = nullptr; // "[{enabled,lat,lon}]"; nullptr omits the section
    const char *inputsJson = nullptr;        // "[{node,modos,invertidas}]"; nullptr omits the section
    const char *niveisJson = nullptr;        // "[{...}]" ou nullptr/omitido → "[]"
    const char *remoteButtonsJson = nullptr; // "[{id,enabled,targetZoneId,triggers:[…]}]" ou nullptr → "[]"
    const char *seqJson = ""; // "" to omit
};
size_t buildClientBackup(const BackupSource &s, char *buf, size_t cap);

// Decide what the vault removes when importing. replace=false → merge (nothing removed;
// incoming ids overwrite). replace=true → existing ids absent from incoming are removed.
bool planMerge(const char *const *existingIds, size_t nExisting, const char *const *incomingIds,
               size_t nIncoming, bool replace, void *ctx, void (*removeCb)(void *, const char *id));

} // namespace IrrigationService
