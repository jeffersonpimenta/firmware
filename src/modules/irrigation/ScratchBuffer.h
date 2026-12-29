#pragma once
#if defined(ARCH_ESP32)
#include <sdkconfig.h> // o modelo do chip, que decide a classe de memória abaixo
#endif
#include "memory/MemClass.h"
#include <stddef.h>

// Buffer grande único, compartilhado pelos handlers HTTP e leitores de log em vez de um `static` para cada.
// Só na thread do loop. Se já estiver em uso, data() devolve nullptr: quem pede responde com erro.
class ScratchBuffer
{
  public:
#if MESHTASTIC_MEM_CLASS >= MEM_CLASS_LARGE
    static constexpr size_t SIZE = 16385; // 16 KB + NUL: o backup com todas as tabelas cheias; fica na PSRAM
#else
    static constexpr size_t SIZE = 8193; // 8 KB + NUL
#endif

    ScratchBuffer();
    ~ScratchBuffer();
    ScratchBuffer(const ScratchBuffer &) = delete;
    ScratchBuffer &operator=(const ScratchBuffer &) = delete;

    char *data() const { return buf; }
    static constexpr size_t size() { return SIZE; }

  private:
    char *buf;
};
