#include "features.h"
#include "samp_objects.h"
#include "performance_mode.h"

#include <windows.h>
#include <array>
#include <cstring>
#include <intrin.h>
#include <memory>

#include <kthook/kthook.hpp>

namespace samp_objects
{
namespace
{
constexpr std::array<unsigned char, kAttachmentPrologueSize> nativeEntry{0x8B, 0x81, 0x3A, 0x2F, 0x00, 0x00};
constexpr unsigned kMaxPlayers = 1004;
constexpr unsigned kRemoteSlots = 4;
constexpr unsigned kRemoteActive = 0xFB4;
constexpr unsigned kLocalPlayer = 0x2F3A;
constexpr unsigned kAttachmentActive = 0x4C;
constexpr unsigned kAttachmentObjects = 0x27C;
constexpr unsigned kObjectEntity = 0x40;
using Lookup = const void*(__thiscall*)(const void*, const void*);
using LookupHook = kthook::kthook_simple<Lookup>;

std::uintptr_t patchedEntry = 0;
std::array<unsigned char, kAttachmentPrologueSize> installedEntry;

template <class T>
T Read(const void* object, unsigned offset) noexcept
{
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(object) + offset, sizeof(value));
    return value;
}

__forceinline const void* FindOnActor(const void* actor, const void* entity) noexcept
{
    const auto* flags = reinterpret_cast<const __m128i*>(static_cast<const unsigned char*>(actor) + kAttachmentActive);
    const auto zero = _mm_setzero_si128();
    const auto inactive = _mm_packs_epi32(_mm_cmpeq_epi32(_mm_loadu_si128(flags), zero),
                                          _mm_cmpeq_epi32(_mm_loadu_si128(flags + 1), zero));
    const auto bytes = static_cast<unsigned>(_mm_movemask_epi8(inactive));
    unsigned mask = ~bytes & 0x5555;
    if (Read<unsigned>(actor, kAttachmentActive + 8 * 4))
        mask |= 1u << 16;
    if (Read<unsigned>(actor, kAttachmentActive + 9 * 4))
        mask |= 1u << 18;
    while (mask)
    {
        unsigned long slot;
        _BitScanForward(&slot, mask);
        mask &= mask - 1;
        const auto* object = Read<const void*>(actor, kAttachmentObjects + (slot / 2) * 4);
        if (object && Read<const void*>(object, kObjectEntity) == entity)
            return object;
    }
    return nullptr;
}

const void* FindAttachment(const LookupHook& hook, const void* pool, const void* entity) noexcept
{
    if (!performance::IsEnabled())
        return hook.get_trampoline()(pool, entity);

    // Preserve native precedence while reading every candidate from the live pools.
    if (const auto* local = Read<const void*>(pool, kLocalPlayer))
        if (const auto* actor = Read<const void*>(local, 0))
            if (const auto* match = FindOnActor(actor, entity))
                return match;

    const auto last = Read<int>(pool, 0);
    if (last >= static_cast<int>(kMaxPlayers))
        return hook.get_trampoline()(pool, entity);
    if (last < 0)
        return nullptr;

    features::UsedOnce(features::Attach);
    const auto one = _mm_set1_epi32(1);
    const unsigned count = static_cast<unsigned>(last) + 1;
    const auto* active = reinterpret_cast<const __m128i*>(static_cast<const unsigned char*>(pool) + kRemoteActive);
    for (unsigned first = 0; first < count; first += 8)
    {
        unsigned mask = 0;
        if (first + 8 <= count)
        {
            const auto a = _mm_cmpeq_epi32(_mm_loadu_si128(active + first / 4), one);
            const auto b = _mm_cmpeq_epi32(_mm_loadu_si128(active + first / 4 + 1), one);
            mask = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(a))) |
                   (static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(b))) << 4);
        }
        else
            for (unsigned id = first; id < count; ++id)
                mask |= static_cast<unsigned>(Read<unsigned>(pool, kRemoteActive + 4 * id) == 1) << (id - first);
        while (mask)
        {
            unsigned long slot;
            _BitScanForward(&slot, mask);
            mask &= mask - 1;
            const auto* player = Read<const void*>(pool, kRemoteSlots + (first + slot) * 4);
            const auto* data = player ? Read<const void*>(player, 0) : nullptr;
            if (!data)
                return hook.get_trampoline()(pool, entity);
            if (const auto* actor = Read<const void*>(data, 0))
                if (const auto* match = FindOnActor(actor, entity))
                    return match;
        }
    }
    return nullptr;
}
} // namespace

void InstallAttachmentLookup(std::uintptr_t address) noexcept
{
    const auto* code = reinterpret_cast<const unsigned char*>(address);
    if (patchedEntry || std::memcmp(code, nativeEntry.data(), nativeEntry.size()))
        return;

    std::unique_ptr<LookupHook> hook;
    try
    {
        hook = std::make_unique<LookupHook>(address, &FindAttachment, false);
        if (!hook->install() && code[0] != 0xE9)
            return;
    }
    catch (...)
    {
        return;
    }

    std::memcpy(installedEntry.data(), code, installedEntry.size());
    FlushInstructionCache(GetCurrentProcess(), code, installedEntry.size());
    patchedEntry = address;
    features::Set(features::Attach);
    // The ASI is pinned and both the entry jump and its trampoline live until exit.
    hook.release();
}

bool AttachmentLookupIntact(std::uintptr_t address) noexcept
{
    const auto* code = reinterpret_cast<const void*>(address);
    return !std::memcmp(code, nativeEntry.data(), nativeEntry.size()) ||
           (address == patchedEntry && !std::memcmp(code, installedEntry.data(), installedEntry.size()));
}
} // namespace samp_objects
