#pragma once
#include "modules/irrigation/IProfileStore.h"

// IProfileStore over FSCom (LittleFS). Layout under a base dir (default "/clientes"):
//   <base>/index        newline-separated client ids
//   <base>/<id>.json    client backup (opaque, streamed)
//   <base>/<id>.seq     packed anti-replay counters
//   <base>/active       active client id
// Writes use staging + rename (atomic, §11.2). Without FSCom every method is a no-op
// returning false/0 - native builds compile it away exactly like LittleFsSegmentStore.
class LittleFsProfileStore : public IProfileStore {
  public:
    static constexpr size_t MAX_IDS = 16;
    static constexpr size_t LOG_MAX = 32768; // servico.jsonl vira .old aqui: no máximo ~64 KB de log na flash

    explicit LittleFsProfileStore(const char *base = "/clientes") : base_(base) {}
    void ensureDir(); // best-effort mkdir(base); call once at init

    size_t listIds(char ids[][32], size_t maxIds) override;
    bool readProfile(const char *id, char *buf, size_t cap, size_t &outN) override;
    bool writeProfile(const char *id, const char *buf, size_t n) override;
    bool removeProfile(const char *id) override;
    bool readSeq(const char *id, uint8_t *buf, size_t cap, size_t &outN) override;
    bool writeSeq(const char *id, const uint8_t *buf, size_t n) override;
    bool getActive(char *out, size_t cap) override;
    bool setActive(const char *id) override;
    bool appendLog(const char *line) override;
    IrrigationWeb::IServiceLogReader &logReader() override { return logReader_; }

  private:
    const char *base_;
    bool indexAdd(const char *id); // false = índice cheio ou não gravou
    void indexRemove(const char *id);
    struct LogReader : IrrigationWeb::IServiceLogReader {
        LittleFsProfileStore *s;
        LogReader(LittleFsProfileStore *o) : s(o) {}
        void forEachLine(size_t maxLines, void *ctx, void (*cb)(void *, const char *)) override;
    } logReader_{this};
};
