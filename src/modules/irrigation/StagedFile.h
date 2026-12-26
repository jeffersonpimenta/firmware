#pragma once
#include <stddef.h>
#include <stdint.h>

// Gravação em duas etapas: escreve `tmp` e renomeia por cima de `path`. O rename do LittleFS substitui o
// destino de forma atômica, então nunca há um instante sem arquivo válido.
bool stagedFileSave(const char *path, const char *tmp, const void *buf, size_t n);

// Lê até `cap` bytes; 0 = ausente. Se só `tmp` existir (sobra de firmware que removia antes), recupera-o.
size_t stagedFileLoad(const char *path, const char *tmp, void *buf, size_t cap);
