#include "world_compat.h"
#include "audio_runtime.h"
#include <array>

int main()
{
    constexpr std::uintptr_t imports[]{1, 23, 45};
    unsigned char factory[]{0x8B, 0x44, 0x24, 0x0C, 0x55, 0x56};
    if (!audio_compat::NativeFactory(imports, 3, 23, factory) ||
        audio_compat::NativeFactory(imports, 3, 42, factory)) return 51;
    factory[0] = 0xE9;
    if (audio_compat::NativeFactory(imports, 3, 23, factory)) return 52;
    using namespace world_compat;
    static_assert(Choose(false, false) == Mode::Stock);
    static_assert(Choose(false, true) == Mode::Stock);
    static_assert(Choose(true, false) == Mode::VerifiedCommands);
    static_assert(Choose(true, true) == Mode::Full);

    constexpr std::uint8_t prefix[]{0x8B,0x44,0x24,0x08,0x56};
    std::uint8_t entry[]{0xE9,0x20,0,0,0,0x90,0xC3};
    std::uint64_t expected = 14695981039346656037ull;
    for (unsigned i=0; i<sizeof(entry); ++i)
        expected = (expected ^ (i<5 ? prefix[i] : entry[i])) * 1099511628211ull;
    if (PriorJump(entry, sizeof(entry), prefix, expected) != reinterpret_cast<std::uintptr_t>(entry)+37) return 5;
    // A prior jump may chain. A later rewrite must suspend reuse without
    // changing the foreign bytes. Returning the observer restores eligibility.
    const auto observer = reinterpret_cast<std::uintptr_t>(entry)+37;
    if (!ObserverIntact(entry, observer)) return 11;
    for (unsigned byte=0; byte<5; ++byte)
    {
        const auto saved = entry[byte];
        for (unsigned value=0; value<256; ++value)
        {
            entry[byte] = static_cast<std::uint8_t>(value);
            if (ObserverIntact(entry, observer) != (value == saved) || entry[byte] != value) return 12;
        }
        entry[byte] = saved;
        if (!ObserverIntact(entry, observer)) return 13;
    }
    for (unsigned byte = 5; byte < sizeof(entry); ++byte)
    {
        const auto saved = entry[byte];
        for (unsigned value = 0; value < 256; ++value)
        {
            entry[byte] = static_cast<std::uint8_t>(value);
            if (bool(PriorJump(entry, sizeof(entry), prefix, expected)) != (value == saved)) return 9;
        }
        entry[byte] = saved;
    }
    for (int delta = -4096; delta <= 4096; ++delta)
    {
        std::memcpy(entry + 1, &delta, sizeof(delta));
        const auto offset = delta + 5;
        const auto target = offset >= 0 && unsigned(offset) < sizeof(entry)
                                ? 0 : reinterpret_cast<std::uintptr_t>(entry) + offset;
        if (PriorJump(entry, sizeof(entry), prefix, expected) != target) return 10;
    }
    entry[1] = 0x20;
    entry[2] = entry[3] = entry[4] = 0;
    entry[5] ^= 1;
    if (PriorJump(entry, sizeof(entry), prefix, expected)) return 6;
    entry[5] ^= 1;
    entry[1] = 0;
    if (PriorJump(entry, sizeof(entry), prefix, expected)) return 7;
    entry[0] = 0xE8;
    if (PriorJump(entry, sizeof(entry), prefix, expected)) return 8;
    MEMORY_BASIC_INFORMATION page{};
    auto* image = GetModuleHandleW(nullptr);
    page.AllocationBase = page.BaseAddress = image;
    const auto start = reinterpret_cast<std::uintptr_t>(image);
    page.RegionSize = 4096;
    page.State = MEM_COMMIT;
    for (DWORD access : {PAGE_EXECUTE_READ, PAGE_EXECUTE_READWRITE, PAGE_EXECUTE_WRITECOPY})
    {
        page.Protect = access;
        if (!ReadableImage(page, start + 4091, 5, image, true) ||
            ReadableImage(page, start + 4091, 6, image, true) ||
            ReadableImage(page, start - 1, 1, image, true) ||
            ReadableImage(page, start, 1, nullptr, true))
            return 1;
    }
    for (DWORD access : {PAGE_NOACCESS, PAGE_EXECUTE_READ | PAGE_GUARD, PAGE_READONLY, PAGE_EXECUTE})
    {
        page.Protect = access;
        if (ReadableImage(page, start, 5, image, true)) return 2;
    }
#ifdef SAP_PROFILE
    Report r;
    std::array<unsigned char, 5> reference{0xE9};
    const auto displacement = reinterpret_cast<std::uintptr_t>(&DescribeDestination) -
                              reinterpret_cast<std::uintptr_t>(reference.data()) - 5;
    std::memcpy(reference.data() + 1, &displacement, 4);
    DescribeDestination(reference.data(), 4, r);
    if (std::strcmp(r.destination, "unknown")) return 3;
    DescribeDestination(reference.data(), 5, r);
    if (std::strcmp(r.destination, "compat_tests.exe")) return 4;
#endif
    return 0;
}
