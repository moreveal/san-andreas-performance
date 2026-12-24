#pragma once
#include "boot_marker.h"
#include "draw_sequence.h"
#include <windows.h>
#include <array>
#include <cstdio>

namespace sap_cost
{
enum Phase { Service, Process, Audio, List, PreRender, Setup, Scene, Roads, AfterRoads, World, AfterWorld, Water, Fading, Shadows, AfterShadows,
             Effects, Hud, Present, Between, ShadowCopy, ShadowPack, ShadowDraw, Near, Distant, AlphaOpaque, AlphaAtomic, AlphaClump,
             Building, BuildingDraw, AlphaBuilding, AlphaDraw, Count };
inline constexpr const char* labels[] = {"service", "process", "audio_camera", "list", "prerender", "setup",
    "scene_start", "roads", "after_roads", "world", "after_world", "water", "fading", "shadows", "after_shadows", "effects", "hud", "present", "between", "shadow_copy", "shadow_pack", "shadow_draw",
    "near", "distant", "alpha_opaque", "alpha_atomic", "alpha_clump", "building", "building_draw",
    "alpha_building", "alpha_draw"};
static_assert(std::size(labels) == Count);
inline thread_local struct Clock
{
    long long previous{};
    Phase active = Service;
    std::array<long long, Count> ticks{}, prior{}, total{};
    std::array<unsigned long long, Count> calls{}, priorCalls{}, totalCalls{};
    DrawSequence sequence{};
    DrawStats draws{}, priorDraws{}, totalDraws{};
    unsigned accepted{};
} clock;

inline void Advance(Phase phase, long long now) noexcept
{
    if (clock.previous) clock.ticks[clock.active] += now - clock.previous;
    clock.previous = now;
    clock.active = phase;
}

inline void Mark(Phase phase) noexcept
{
    LARGE_INTEGER tick;
    QueryPerformanceCounter(&tick);
    Advance(phase, tick.QuadPart);
}

inline void Boundary(long long now) noexcept
{
    Advance(Service, now);
    clock.sequence = {};
    clock.priorDraws = clock.draws;
    clock.draws = {};
    clock.priorCalls = clock.calls;
    clock.calls.fill(0);
    clock.prior = clock.ticks;
    clock.ticks.fill(0);
}

inline void Accept(long long elapsed) noexcept
{
    long long sum = 0;
    for (auto v : clock.prior) sum += v;
    if (sum != elapsed) return;
    ++clock.accepted;
    clock.totalDraws.Add(clock.priorDraws);
    for (unsigned i = 0; i < Count; ++i) clock.totalCalls[i] += clock.priorCalls[i];
    for (unsigned i = 0; i < Count; ++i) clock.total[i] += clock.prior[i];
}

inline void Report(long long frequency) noexcept
{
    if (!clock.accepted || !frequency) return;
    char line[160];
    if (clock.totalCalls[Building] || clock.totalCalls[AlphaBuilding])
    {
        const auto& d = clock.totalDraws;
        sprintf_s(line, "draw_neighbors entry=%llu texture=%llu contiguous=%llu frames=%u",
                  d.adjacent, d.sameTexture, d.contiguous, clock.accepted);
        sap_benchmark::BootMarker(line);
    }
    for (unsigned i = 0; i < Count; ++i)
    {
        sprintf_s(line, "cost %s %.3f us frames=%u calls=%llu", labels[i],
                  clock.total[i] * 1e6 / frequency / clock.accepted, clock.accepted, clock.totalCalls[i]);
        sap_benchmark::BootMarker(line);
    }
}
}
