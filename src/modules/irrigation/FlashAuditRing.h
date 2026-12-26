#pragma once
#include "concurrency/Lock.h"
#include "modules/irrigation/AuditLog.h" // AuditRecord
#include <stddef.h>
#include <stdint.h>

// Segmentos somente-append (arquivos no gateway; vetores nos testes).
class IAuditSegmentStore
{
  public:
    virtual ~IAuditSegmentStore() = default;
    virtual size_t segments() const = 0;
    virtual size_t size(size_t seg) const = 0; // 0 = ausente
    virtual bool read(size_t seg, size_t off, void *dst, size_t n) const = 0;
    virtual bool append(size_t seg, const void *src, size_t n) = 0;
    virtual bool reset(size_t seg) = 0; // esvazia o segmento
};

// Segmento = magic(4) + geração(4) + registros de 16 B. A maior geração é o segmento corrente; ao encher,
// o mais antigo é apagado e reutilizado. Nada é reescrito no meio: no LittleFS isso copiaria o resto do arquivo.
class FlashAuditRing
{
  public:
    static constexpr uint32_t MAGIC = 0x49415333; // "IAS3"
    static constexpr size_t SEG_HEADER = 8;
    static constexpr size_t REC = sizeof(AuditRecord); // 16
    static constexpr size_t MAX_SEGMENTS = 16;
    static constexpr size_t BATCH = 16;        // registros por gravação
    static constexpr size_t PENDING_MAX = 48;  // fila em RAM enquanto a flash está ocupada
    static constexpr uint32_t FLUSH_MS = 2000; // idade máxima de um registro só em RAM

    FlashAuditRing(IAuditSegmentStore &store, size_t recordsPerSegment) : store(store), perSeg(recordsPerSegment) {}
    void begin(); // localiza o segmento corrente; descarta segmentos inválidos
    // append() e as leituras são do loop; flush() pode correr noutra task ao mesmo tempo.
    void append(const AuditRecord &r, uint32_t nowMs); // só RAM
    bool takeDue(uint32_t nowMs);                      // true = hora de chamar flush()
    bool flush();
    size_t count() const;
    size_t capacity() const { return segCount() * perSeg; }
    bool at(size_t i, AuditRecord &out) const; // i=0 = mais recente
    void clear();

    // Escreve até `cap` bytes. Retorna bytes escritos (trunca no último registro
    // que couber inteiro). `maxRecords` limita a quantos registros no máximo.
    size_t toCsv(char *buf, size_t cap, size_t maxRecords) const;
    size_t toJson(char *buf, size_t cap, size_t maxRecords) const;

  private:
    IAuditSegmentStore &store;
    size_t perSeg;
    size_t cur = 0;
    uint32_t gen = 0; // geração do segmento corrente; 0 = nenhum aberto
    uint16_t counts[MAX_SEGMENTS] = {0};
    bool curSealed = false; // cauda rasgada: não anexar mais neste segmento
    AuditRecord pending[PENDING_MAX];
    size_t pendingCount = 0;
    size_t inFlight = 0; // primeiros registros de pending[] que flush() está gravando
    uint32_t pendingSinceMs = 0;
    mutable concurrency::Lock lock; // só RAM e leituras: nunca retido durante uma gravação

    // Último bloco lido: /audit percorre centenas de registros e cada read() abre um arquivo.
    mutable AuditRecord cache[BATCH];
    mutable size_t cacheSeg = 0, cacheFirst = 0, cacheLen = 0;

    size_t segCount() const { return store.segments() < MAX_SEGMENTS ? store.segments() : MAX_SEGMENTS; }
    bool openNextSegment();
};
