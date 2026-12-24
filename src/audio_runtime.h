#pragma once

#include <windows.h>
#include <cstdint>
#include <cstring>

namespace audio_compat
{
// The game must still import the same EAX factory with an intact entry.
// A redirected import or wrapped factory owns the device lifecycle.
inline bool NativeFactory(const std::uintptr_t* imports, unsigned count, std::uintptr_t address,
                          const unsigned char* entry) noexcept
{
    constexpr unsigned char prefix[]{0x8B, 0x44, 0x24, 0x0C, 0x55, 0x56};
    if (!address || !entry || std::memcmp(entry, prefix, sizeof(prefix))) return false;
    for (unsigned i = 0; i < count; ++i)
        if (imports[i] == address) return true;
    return false;
}
}

void StartAudioRuntime(HMODULE module) noexcept;
void SetAudioPerformanceMode(bool enabled) noexcept;
