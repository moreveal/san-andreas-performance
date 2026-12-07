#pragma once

namespace performance
{
// Win32 publishes the aligned flag with InterlockedExchange. Native x86 gates
// and C++ hooks only read it.
extern volatile long enabled;

inline bool IsEnabled() noexcept
{
    return enabled != 0;
}

void PollShortcut() noexcept;
} // namespace performance
