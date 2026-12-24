#pragma once

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <cwchar>

namespace world_compat
{
// Cross-frame RenderWare reuse requires complete lifetime tracking. Regular
// packet replay runs RenderWare and compares every command and buffer version.
enum class Mode { Stock, VerifiedCommands, Full };
constexpr Mode Choose(bool deviceValid, bool resourcesObserved) noexcept
{
    return !deviceValid ? Mode::Stock : resourcesObserved ? Mode::Full : Mode::VerifiedCommands;
}

inline bool ReadableImage(const MEMORY_BASIC_INFORMATION& page, std::uintptr_t address, std::size_t count,
                          const void* owner, bool executable) noexcept
{
    const auto offset = address - reinterpret_cast<std::uintptr_t>(page.BaseAddress);
    const auto access = page.Protect & 0xffu;
    if (page.State != MEM_COMMIT || page.AllocationBase != owner || (page.Protect & PAGE_GUARD) ||
        offset >= page.RegionSize || count > page.RegionSize - offset)
        return false;
    return access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY ||
           (!executable && (access == PAGE_READONLY || access == PAGE_READWRITE || access == PAGE_WRITECOPY));
}

// Only accept the original direct observer while reusing tracked resources.
// If another ASI changes it later, leave its bytes untouched.
inline bool ObserverIntact(const std::uint8_t* entry, std::uintptr_t observer) noexcept
{
    if (entry[0] != 0xE9) return false;
    std::int32_t displacement{};
    std::memcpy(&displacement, entry + 1, sizeof(displacement));
    return reinterpret_cast<std::uintptr_t>(entry) + 5 + displacement == observer;
}

// For a 5-byte entry detour, prove that all remaining bytes match the
// stock body. This describes a chain candidate, not an arbitrary replacement.
inline std::uintptr_t PriorJump(const std::uint8_t* entry, unsigned size, const std::uint8_t (&prefix)[5],
                                std::uint64_t expected) noexcept
{
    if (!entry || size <= 5 || entry[0] != 0xe9) return 0;
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned i = 0; i < size; ++i)
        hash = (hash ^ (i < 5 ? prefix[i] : entry[i])) * 1099511628211ull;
    if (hash != expected) return 0;
    std::int32_t delta{};
    std::memcpy(&delta, entry+1, 4);
    const auto start = reinterpret_cast<std::uintptr_t>(entry);
    const auto target = start + 5 + delta;
    return target - start < size ? 0 : target;
}

#ifdef SAP_PROFILE
struct Report
{
    const char* reason = "none";
    char destination[MAX_PATH] = "unknown";
    unsigned mismatches{};
    DWORD protection{};
};
inline Report report;

// The destination identifies the current handler, not necessarily the
// installer. Never follow a chain or run code discovered during diagnostics.
inline void DescribeDestination(const unsigned char* entry, unsigned size, Report& result) noexcept
{
    std::uintptr_t target{};
    if (size >= 5 && entry[0] == 0xE9)
    {
        std::uint32_t displacement{};
        std::memcpy(&displacement, entry + 1, 4);
        target = reinterpret_cast<std::uintptr_t>(entry) + 5 + displacement;
    }
    else if (size >= 6 && entry[0] == 0xFF && entry[1] == 0x25)
    {
        std::uint32_t slot{};
        std::memcpy(&slot, entry + 2, 4);
        MEMORY_BASIC_INFORMATION page{};
        if (!VirtualQuery(reinterpret_cast<void*>(slot), &page, sizeof(page)) ||
            page.Type != MEM_IMAGE || !ReadableImage(page, slot, 4, page.AllocationBase, false))
            return;
        std::memcpy(&target, reinterpret_cast<void*>(slot), 4);
    }
    else
        return;
    MEMORY_BASIC_INFORMATION page{};
    if (!VirtualQuery(reinterpret_cast<void*>(target), &page, sizeof(page)) ||
        !ReadableImage(page, target, 1, page.AllocationBase, true))
        return;
    if (page.Type != MEM_IMAGE)
    {
        strcpy_s(result.destination, "unattributed_relay");
        return;
    }
    wchar_t path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(static_cast<HMODULE>(page.AllocationBase), path, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return;
    auto* name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    // Keep only a plain basename safe for CSV readers.
    for (unsigned i = 0; i < MAX_PATH - 1; ++i)
    {
        const wchar_t c = name[i];
        if (!c)
        {
            result.destination[i] = 0;
            break;
        }
        result.destination[i] = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                                (c >= L'0' && c <= L'9') || c == L'.' || (i && (c == L'-' || c == L' ')) ?
                                    static_cast<char>(c) : '_';
    }
}
#endif
} // namespace world_compat
