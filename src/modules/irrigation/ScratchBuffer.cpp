#include "modules/irrigation/ScratchBuffer.h"

static char storage[ScratchBuffer::SIZE];
static bool inUse = false;

ScratchBuffer::ScratchBuffer() : buf(inUse ? nullptr : storage)
{
    if (buf)
        inUse = true;
}

ScratchBuffer::~ScratchBuffer()
{
    if (buf)
        inUse = false;
}
