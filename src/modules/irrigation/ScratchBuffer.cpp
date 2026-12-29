#include "modules/irrigation/ScratchBuffer.h"

static bool inUse = false;

#if MESHTASTIC_MEM_CLASS >= MEM_CLASS_LARGE
#include <stdlib.h>
// Alocado no primeiro uso e nunca devolvido: blocos deste tamanho vão para a PSRAM, um array estático não.
static char *storageBuf()
{
    static char *p = nullptr;
    if (!p)
        p = (char *)malloc(ScratchBuffer::SIZE);
    return p;
}
#else
static char *storageBuf()
{
    static char storage[ScratchBuffer::SIZE];
    return storage;
}
#endif

ScratchBuffer::ScratchBuffer() : buf(inUse ? nullptr : storageBuf())
{
    if (buf)
        inUse = true;
}

ScratchBuffer::~ScratchBuffer()
{
    if (buf)
        inUse = false;
}
