#pragma once
#include "modules/irrigation/FlashAuditRing.h"

// Um arquivo por segmento ("<base>NN"), sempre aberto em modo append. Sem FSCom, comporta-se como vazio.
class LittleFsSegmentStore : public IAuditSegmentStore
{
  public:
    LittleFsSegmentStore(const char *base, size_t segments) : base(base), numSegments(segments) {}
    size_t segments() const override { return numSegments; }
    size_t size(size_t seg) const override;
    bool read(size_t seg, size_t off, void *dst, size_t n) const override;
    bool append(size_t seg, const void *src, size_t n) override;
    bool reset(size_t seg) override;

  private:
    const char *base;
    size_t numSegments;
    void pathOf(size_t seg, char *out, size_t cap) const;
};
