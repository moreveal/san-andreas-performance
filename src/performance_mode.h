#pragma once

namespace performance
{
// Win32 publishes the aligned flag with InterlockedExchange. Native x86 gates
// and C++ hooks only read it.
extern volatile long enabled;
// User choice remains stable during a short menu-only native frame sample.
inline volatile long selected = 1;
inline bool Selected() noexcept { return selected != 0; }

inline bool IsEnabled() noexcept
{
    return enabled != 0;
}

bool InForeground() noexcept;
bool HasCacheHeadroom() noexcept;
void BeginFrame() noexcept;
} // namespace performance
