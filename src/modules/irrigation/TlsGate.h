#pragma once
#include <atomic>

// Só um TLS inicial por vez: cada um ocupa dezenas de KB durante o aperto de mão.
namespace TlsGate
{
inline std::atomic<bool> busy{false};
inline bool tryEnter()
{
    return !busy.exchange(true, std::memory_order_acquire);
}
inline void leave()
{
    busy.store(false, std::memory_order_release);
}
} // namespace TlsGate
