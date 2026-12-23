#pragma once

#include "world_assets.h"
#include <d3d9.h>
#include <windows.h>

namespace world_packets
{
struct ReplayInputs;
using ReadReplayInputs = bool (*)(const void* const*, unsigned, world_layer::assets::Pass, ReplayInputs&);
bool Install(HMODULE module, world_layer::assets::ResetObserver resetLayers) noexcept;
bool Recording() noexcept;
bool Available(IDirect3DDevice9* device, device_route::Regions& memory) noexcept;
void BeginFrame(unsigned frame) noexcept;
void ReleaseCache() noexcept;
// True after the cached draws have started. The caller still updates resource usage.
bool BeginRange(const void* const* entities, unsigned count, world_layer::assets::Pass pass,
                ReadReplayInputs readInputs) noexcept;
void EndRange() noexcept;
} // namespace world_packets
