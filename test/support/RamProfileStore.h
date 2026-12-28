#pragma once
#include "modules/irrigation/IProfileStore.h"
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// In-RAM IProfileStore for native tests (no FSCom).
class RamProfileStore : public IProfileStore {
  public:
    size_t listIds(char ids[][32], size_t maxIds) override
    {
        size_t i = 0;
        for (auto &id : listed) {
            if (i >= maxIds)
                break;
            strncpy(ids[i], id.c_str(), 31);
            ids[i][31] = 0;
            i++;
        }
        return i;
    }
    bool readProfile(const char *id, char *buf, size_t cap, size_t &outN) override
    {
        auto it = profiles.find(id);
        if (it == profiles.end())
            return false;
        outN = it->second.size() < cap ? it->second.size() : cap; // truncates at cap, like the LittleFS store
        memcpy(buf, it->second.data(), outN);
        return true;
    }
    bool writeProfile(const char *id, const char *buf, size_t n) override
    {
        if (writesLeft == 0)
            return false;
        writesLeft--;
        profiles[id] = std::string(buf, n);
        return true;
    }
    bool setIds(const char (*ids)[32], size_t n) override
    {
        if (writesLeft == 0)
            return false;
        writesLeft--;
        listed.assign(ids, ids + n);
        return true;
    }
    bool removeProfile(const char *id) override
    {
        removedBeforeCommit |= std::find(listed.begin(), listed.end(), id) != listed.end();
        seqs.erase(id);
        return profiles.erase(id) > 0;
    }
    size_t freeBytes() override { return freeFlash; }
    size_t files() const { return profiles.size(); }

    int writesLeft = -1; // writes that still succeed; -1 = no limit
    size_t freeFlash = 1024 * 1024;
    bool removedBeforeCommit = false; // a client that was still listed lost its data
    bool readSeq(const char *id, uint8_t *buf, size_t cap, size_t &outN) override
    {
        auto it = seqs.find(id);
        if (it == seqs.end() || it->second.size() > cap)
            return false;
        memcpy(buf, it->second.data(), it->second.size());
        outN = it->second.size();
        return true;
    }
    bool writeSeq(const char *id, const uint8_t *buf, size_t n) override
    {
        seqs[id] = std::string((const char *)buf, n);
        return true;
    }
    bool getActive(char *out, size_t cap) override
    {
        if (active.empty() || active.size() >= cap)
            return false;
        strcpy(out, active.c_str());
        return true;
    }
    bool setActive(const char *id) override
    {
        active = id;
        return true;
    }
    bool appendLog(const char *line) override
    {
        logLines.emplace_back(line);
        return true;
    }
    IrrigationWeb::IServiceLogReader &logReader() override { return reader_; }

  private:
    std::map<std::string, std::string> profiles, seqs;
    std::vector<std::string> listed;
    std::string active;
    std::vector<std::string> logLines;
    struct RamReader : IrrigationWeb::IServiceLogReader {
        RamProfileStore *s;
        RamReader(RamProfileStore *o) : s(o) {}
        void forEachLine(size_t maxLines, void *ctx, void (*cb)(void *, const char *)) override
        {
            size_t total = s->logLines.size();
            size_t start = (total > maxLines) ? total - maxLines : 0;
            for (size_t i = start; i < total; i++)
                cb(ctx, s->logLines[i].c_str());
        }
    } reader_{this};
};
