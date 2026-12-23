#include "features.h"
#include "collision.h"
#include "performance_mode.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace collision
{
volatile long placementTrigCompatible = 0;

namespace
{
using performance::enabled;
using Position = std::array<std::uint32_t, 3>;
using SimplePlacement = std::array<std::uint32_t, 4>;

struct Placeable
{
    const void* vtable;
    SimplePlacement placement;
    const void* matrix;
};

static_assert(offsetof(Placeable, placement) == 4 && offsetof(Placeable, matrix) == 0x14);

struct BoundEntry
{
    const void* entity = nullptr;
    SimplePlacement placement{};
    Position local{};
    Position world{};
    unsigned short control = 0;
};

constexpr unsigned kEntries = 1024;
thread_local std::array<BoundEntry, kEntries> bounds;

struct TrigPair
{
    unsigned char cosine[10], sine[10];
    std::uint32_t heading;
    unsigned short control;
};

static_assert(offsetof(TrigPair, sine) == 10);
thread_local std::array<TrigPair, 1024> trigonometry;
const std::uintptr_t nativePlacement = 0x54ECE0;
const std::uintptr_t applyPlacement = 0x54ECF6;

const TrigPair* __fastcall FindTrig(std::uint32_t heading) noexcept
{
    const auto magnitude = heading & 0x7FFFFFFFu;
    if (magnitude < 0x00800000u || magnitude >= 0x45800000u)
        return nullptr;
    unsigned short control = 0;
    __asm { fnstcw control }
    if ((control & 0x3F) != 0x3F) return nullptr;

    const auto index = ((heading ^ (heading >> 18)) * 2654435761u) >> 22;
    auto* pair = &trigonometry[index];
    if (pair->heading != heading || pair->control != control)
    {
        // Save the native x87 results at their full precision. A float or
        // double cache can change positions at the frustum or collision edge.
        __asm {
            mov eax, pair
            fld dword ptr [heading]
            fcos
            fstp tbyte ptr [eax]
            fld dword ptr [heading]
            fsin
            fstp tbyte ptr [eax+10]
        }
        pair->heading = heading;
        pair->control = control;
    }
    features::UsedOnce(features::Placement);
    return pair;
}

bool Finite(std::uint32_t bits) noexcept
{
    return (bits & 0x7F800000u) != 0x7F800000u;
}
} // namespace

__declspec(naked) void TransformPlacement()
{
    __asm {
        cmp dword ptr [enabled], 0
        je original
        cmp dword ptr [placementTrigCompatible], 0
        je original
        mov eax, [esp+8]
        mov ecx, [eax+0Ch]
        test ecx, 7FFFFFFFh
        jnz cached
        fld1
        fld dword ptr [eax+0Ch]
        jmp apply

    cached:
        call FindTrig
        test eax, eax
        jz original
        fld tbyte ptr [eax]
        fld tbyte ptr [eax+10]
        mov eax, [esp+8]

    apply:
        mov ecx, [esp+0Ch]
        mov edx, [esp+4]
        jmp dword ptr [applyPlacement]

    original:
        jmp dword ptr [nativePlacement]
    }
}

void __fastcall ReuseBoundCentre(const void* entity, void*, void* world, const void* local) noexcept
{
    using Transform = void(__thiscall*)(const void*, void*, const void*);
    const auto transform = reinterpret_cast<Transform>(0x5334F0);
    if (!performance::IsEnabled())
    {
        transform(entity, world, local);
        return;
    }
    const auto& place = *static_cast<const Placeable*>(entity);

    unsigned short control = 0;
    __asm { fnstcw control }
    if (place.matrix || (control & 0x3F) != 0x3F)
    {
        transform(entity, world, local);
        return;
    }

    const auto address = reinterpret_cast<std::uintptr_t>(entity);
    auto& entry = bounds[((address >> 4) ^ (address >> 14)) % kEntries];
    if (entry.entity == entity && entry.control == control &&
        std::memcmp(entry.placement.data(), place.placement.data(), sizeof(SimplePlacement)) == 0 &&
        std::memcmp(entry.local.data(), local, sizeof(Position)) == 0)
    {
        features::UsedOnce(features::Bounds);
        std::memcpy(world, entry.world.data(), sizeof(Position));
        return;
    }

    const auto placement = place.placement;
    Position offset;
    std::memcpy(offset.data(), local, sizeof(Position));
    transform(entity, world, local);

    // Ordinary placements use small finite headings. Keep exceptional trig
    // inputs on the native path, even when the stored bytes repeat.
    if ((placement[3] & 0x7FFFFFFFu) > 0x47800000u)
        return;
    for (const auto bits : placement)
        if (!Finite(bits))
            return;
    for (const auto bits : offset)
        if (!Finite(bits))
            return;

    Position result;
    std::memcpy(result.data(), world, sizeof(Position));
    for (const auto bits : result)
        if (!Finite(bits))
            return;

    // The same entity address can later represent another streamed object.
    // Only the exact transform inputs are reusable. Radius, collision masks
    // and pair resolution are still read and applied by the stock routines.
    entry = {entity, placement, offset, result, control};
}
} // namespace collision
