#include "collision.h"
#include "performance_mode.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace collision
{
namespace
{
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

bool Finite(std::uint32_t bits) noexcept
{
    return (bits & 0x7F800000u) != 0x7F800000u;
}
}

void __fastcall ReuseBoundCentre(const void* entity, void*, void* world, const void* local) noexcept
{
    using Transform = void (__thiscall*)(const void*, void*, const void*);
    const auto transform = reinterpret_cast<Transform>(0x5334F0);
    if (!performance::IsEnabled())
    {
        transform(entity, world, local);
        return;
    }
    const auto& place = *static_cast<const Placeable*>(entity);

    unsigned short control = 0;
    __asm fnstcw control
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
}
