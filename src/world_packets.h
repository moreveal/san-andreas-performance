#pragma once

#include "world_assets.h"
#include <d3d9.h>
#include <windows.h>

namespace world_packets
{
struct ReplayInputs;
using ReadReplayInputs = bool (*)(const void* const*, unsigned, world_layer::assets::Pass, ReplayInputs&);
#ifdef SAP_PROFILE
bool Install(HMODULE module, world_layer::assets::ResetObserver resetLayers) noexcept;
bool Recording() noexcept;
bool Bound() noexcept;
bool Retire(IDirect3DDevice9* device, bool shared) noexcept;
bool Available(IDirect3DDevice9* device, device_route::Regions& memory) noexcept;
void BeginFrame(unsigned frame) noexcept;
void ReleaseCache() noexcept;
// True after the cached draws have started. The caller still updates resource usage.
bool BeginRange(const void* const* entities, unsigned count, world_layer::assets::Pass pass,
                ReadReplayInputs readInputs) noexcept;
void EndRange() noexcept;
#else
// Public builds never install a command observer or allocate a replay cache.
inline bool Install(HMODULE, world_layer::assets::ResetObserver) noexcept { return false; }
inline bool Recording() noexcept { return false; }
inline bool Bound() noexcept { return false; }
inline bool Available(IDirect3DDevice9*, device_route::Regions&) noexcept { return false; }
inline void BeginFrame(unsigned) noexcept {}
inline void ReleaseCache() noexcept {}
inline bool BeginRange(const void* const*, unsigned, world_layer::assets::Pass, ReadReplayInputs) noexcept
{
    return false;
}
inline void EndRange() noexcept {}
#endif
} // namespace world_packets
