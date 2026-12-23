#pragma once
#include <atomic>
#include <array>

namespace features
{
// Installation is separate from an observed fast path. Never infer usage from a setting.
enum Id : unsigned
{
    Assets, Visible, Lod, Alpha, Packets, Replay, Early, Prelight,
    Edges, Workers, Stencil, Opaque, Packed, StaticSlots, Grass, Rain,
    Collision, Refine, Contacts, Bounds, Ray, Placement, Scan, Ped,
    Text, Attach, Objects, AlphaSort, PedRefs, Audio, Present, Mouse,
    Count
};
enum State : unsigned char { Missing, Installed, Used, Disabled, Waiting, Blocked, External, Unavailable };
inline std::atomic<unsigned char> states[Count]{};
inline void Set(Id id, State value = Installed) noexcept
{
    states[id].store(value, std::memory_order_relaxed);
}
inline State Get(Id id) noexcept
{
    return static_cast<State>(states[id].load(std::memory_order_relaxed));
}
inline void UsedOnce(Id id) noexcept
{
    if (Get(id) != Used)
        Set(id, Used);
}
#ifdef SAP_PROFILE
inline constexpr const char* keys[] = {
    "assets","visible","lod","alpha","packets","replay","early","prelight",
    "edges","workers","stencil","opaque","packed","static_slots","grass","rain",
    "collision","refine","contacts","bounds","ray","placement","scan","ped",
    "text","attachments","objects","alpha_order","ped_refs","audio","present","mouse"
};
inline constexpr const char* labels[] = {"missing","installed","used","disabled","waiting","blocked","external","unavailable"};
static_assert(sizeof(keys) / sizeof(*keys) == Count);
#endif
}
