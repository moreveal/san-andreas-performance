#include "features.h"
#include "stencil_render.h"
#include "performance_mode.h"
#include "world_packets/device_route.h"

#include <initializer_list>

namespace stencil
{
namespace
{
using performance::enabled;
using world_packets::device_route::Regions;

constexpr std::uintptr_t entryPoint = 0x70BB1A;
// Both the stock and expanded loops branch to this instruction repeatedly.
constexpr unsigned resumeSearch = 0x70BB20;
constexpr unsigned entryLength = resumeSearch - entryPoint;
constexpr unsigned updateShadow = 0x70BC49;
constexpr unsigned allocateShadow = 0x70BB71;
constexpr unsigned exhausted = 0x70BA6F;
constexpr std::uint32_t foundBit = 0x80000000u;
constexpr std::uint32_t full = 0x7FFFFFFFu;
constexpr std::uint32_t unknownPool = 0xFFFFFFFFu;
constexpr unsigned stockCapacity = 48;

struct StaticShadowSlot
{
    std::uint32_t id;
    std::uint32_t polygons;
    std::byte fields[56];
};
static_assert(sizeof(StaticShadowSlot) == 64);

const StaticShadowSlot* slots = nullptr;
const unsigned* dynamicCapacity = nullptr;
unsigned initialCapacity = stockCapacity;

template <class T>
T Read(std::uintptr_t address) noexcept
{
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
    return value;
}

bool Code(Regions& memory, std::uintptr_t address, std::initializer_list<int> pattern) noexcept
{
    const auto* bytes = reinterpret_cast<const unsigned char*>(address);
    if (!memory.Find(bytes, pattern.size(), true))
        return false;
    for (const int byte : pattern)
    {
        if (byte >= 0 && *bytes != byte)
            return false;
        ++bytes;
    }
    return true;
}

std::uintptr_t JumpTarget(Regions& memory, std::uintptr_t address) noexcept
{
    return Code(memory, address, {0xE9, -1, -1, -1, -1}) ? address + 5 + Read<std::uint32_t>(address + 1) : 0;
}

bool IndirectJump(Regions& memory, std::uintptr_t ip, std::uintptr_t target) noexcept
{
    if (!Code(memory, ip, {0xFF, 0x25, -1, -1, -1, -1}))
        return false;
    const auto slot = Read<std::uintptr_t>(ip + 2);
    return memory.Find(reinterpret_cast<const void*>(slot), sizeof(slot)) && Read<std::uintptr_t>(slot) == target;
}

const unsigned* ExpandedCapacity(Regions& memory) noexcept
{
    const auto nextUsed = JumpTarget(memory, 0x70BB3C);
    const auto nextFree = JumpTarget(memory, 0x70BB60);
    const auto freeResult = JumpTarget(memory, 0x70BB67);
    const auto usedResult = JumpTarget(memory, updateShadow);
    if (!Code(memory, nextUsed, {0x47, 0x3B, 0x3D, -1, -1, -1, -1}) ||
        !Code(memory, nextFree, {0x47, 0x3B, 0x3D, -1, -1, -1, -1}) ||
        !Code(memory, freeResult, {0x3B, 0x3D, -1, -1, -1, -1, 0x74, 0x06}) ||
        !Code(memory, usedResult, {0x3B, 0x3D, -1, -1, -1, -1, 0x7D, 0x06}))
        return nullptr;
    const auto capacity = Read<const unsigned*>(nextUsed + 3);
    if (Read<const unsigned*>(nextFree + 3) != capacity || Read<const unsigned*>(freeResult + 2) != capacity ||
        Read<const unsigned*>(usedResult + 2) != capacity || !memory.Find(capacity, sizeof(*capacity)) ||
        !IndirectJump(memory, nextUsed + 7, 0x70BB41) || !IndirectJump(memory, nextFree + 7, 0x70BB65) ||
        !IndirectJump(memory, freeResult + 8, allocateShadow) || !IndirectJump(memory, freeResult + 14, exhausted) ||
        !IndirectJump(memory, usedResult + 8, 0x70BC53) || !IndirectJump(memory, usedResult + 14, 0x70BB43))
        return nullptr;
    return capacity;
}

bool LocatePool() noexcept
{
    Regions memory;
    if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000 ||
        !Code(memory, entryPoint, {0x8B, 0x5C, 0x24, 0x14, 0x33, 0xFF}) ||
        !Code(memory, resumeSearch + 3, {0xC1, 0xE0, 0x06, 0x3B, 0x98, -1,   -1,   -1,   -1,   0x75, 0x0E, 0x8B, 0x88,
                                         -1,   -1,   -1,   -1,   0x85, 0xC9, 0x0F, 0x85, 0x0D, 0x01, 0x00, 0x00}) ||
        !Code(memory, 0x70BB53, {0xC1, 0xE1, 0x06, 0x8B, 0x81, -1, -1, -1, -1, 0x85, 0xC0, 0x74, 0x07}) ||
        !Code(memory, allocateShadow, {0x8A, 0x54, 0x24, 0x18, 0x8B, 0x44, 0x24, 0x1C, 0x66, 0x8B, 0x4C, 0x24, 0x34}) ||
        !Code(memory, exhausted, {0x5F, 0x5E, 0x5D, 0xB0, 0x01, 0x5B, 0xC3}))
        return false;

    const auto address = Read<std::uintptr_t>(0x70BB28);
    if (Read<std::uintptr_t>(0x70BB30) != address + 4 || Read<std::uintptr_t>(0x70BB58) != address + 4 ||
        !Code(memory, 0x70BBC9, {0x89, 0x9E, -1, -1, -1, -1}) || Read<std::uintptr_t>(0x70BBCB) != address)
        return false;

    if (Code(memory, resumeSearch, {0x0F, 0xBF, 0xC7}))
    {
        if (address != 0xC4A030 || !Code(memory, 0x70BB3C, {0x47, 0x66, 0x83, 0xFF, 0x30, 0x7C, 0xDD}) ||
            !Code(memory, 0x70BB60, {0x47, 0x66, 0x83, 0xFF, 0x30, 0x7C, 0xE9}) ||
            !Code(memory, 0x70BB67, {0x66, 0x83, 0xFF, 0x30, 0x0F, 0x84, 0xFE, 0xFE, 0xFF, 0xFF}) ||
            !Code(memory, updateShadow, {0x66, 0x83, 0xFF, 0x30, 0x0F, 0x8D, 0xF0, 0xFE, 0xFF, 0xFF}))
            return false;
    }
    else
    {
        if (!Code(memory, resumeSearch, {0x90, 0x8B, 0xC7}) || !Code(memory, 0x70BB50, {0x90, 0x8B, 0xCF}) ||
            !(dynamicCapacity = ExpandedCapacity(memory)))
            return false;
        initialCapacity = *dynamicCapacity;
    }
    slots = reinterpret_cast<const StaticShadowSlot*>(address);
    return initialCapacity > 0 && initialCapacity <= 16384 &&
           memory.Find(slots, initialCapacity * sizeof(StaticShadowSlot));
}

std::uint32_t __cdecl FindStaticShadowSlot(std::uint32_t id) noexcept
{
    if (!features::Allowed(features::StaticSlots))
        return unknownPool;
    const auto address = reinterpret_cast<std::uintptr_t>(slots);
    if (Read<std::uintptr_t>(0x70BB28) != address || Read<std::uintptr_t>(0x70BB30) != address + 4 ||
        (dynamicCapacity ? *dynamicCapacity != initialCapacity : Read<std::uint8_t>(0x70BB40) != stockCapacity))
        return unknownPool;

    features::UsedOnce(features::StaticSlots);
    unsigned freeSlot = initialCapacity;
    for (unsigned i = 0; i < initialCapacity; ++i)
    {
        const auto& slot = slots[i];
        if (slot.id == id && slot.polygons)
            return i | foundBit;
        if (freeSlot == initialCapacity && !slot.polygons)
            freeSlot = i;
    }
    return freeSlot == initialCapacity ? full : freeSlot;
}

__declspec(naked) void StaticShadowSlotsHook()
{
    __asm
    {
        mov ebx, [esp+14h]
        xor edi, edi
        cmp dword ptr [enabled], 0
        je stock
        push ebx
        call FindStaticShadowSlot
        add esp, 4
        cmp eax, -1
        je stock
        cmp eax, 0x7FFFFFFF
        je unavailable
        mov edi, eax
        and edi, 0x7FFFFFFF
        test eax, eax
        js existing
        jmp dword ptr [allocateShadow]
    existing:
        jmp dword ptr [updateShadow]
    unavailable:
        jmp dword ptr [exhausted]
    stock:
        jmp dword ptr [resumeSearch]
    }
}
} // namespace

void InstallStaticShadowSlots() noexcept
{
    if (!LocatePool())
        return;
    auto* entry = reinterpret_cast<std::byte*>(entryPoint);
    DWORD protection{};
    if (!VirtualProtect(entry, entryLength, PAGE_EXECUTE_READWRITE, &protection))
        return;
    entry[0] = std::byte{0xE9};
    const auto displacement = reinterpret_cast<std::uintptr_t>(&StaticShadowSlotsHook) - (entryPoint + 5);
    std::memcpy(entry + 1, &displacement, sizeof(displacement));
    entry[5] = std::byte{0x90};
    DWORD ignored{};
    VirtualProtect(entry, entryLength, protection, &ignored);
    FlushInstructionCache(GetCurrentProcess(), entry, entryLength);
    features::Set(features::StaticSlots);
}
} // namespace stencil
