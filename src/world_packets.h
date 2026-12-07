#pragma once

#include "world_assets.h"
#include <d3d9.h>
#include <windows.h>

namespace world_packets
{
bool Install(HMODULE module, world_layer::assets::ResetObserver resetLayers) noexcept;
bool Available(IDirect3DDevice9* device, device_route::Regions& memory) noexcept;
void BeginFrame(unsigned frame) noexcept;
void BeginRange(const void* const* entities, unsigned count, world_layer::assets::Pass pass,
                bool allowBuild = true) noexcept;
void EndRange() noexcept;
} // namespace world_packets
