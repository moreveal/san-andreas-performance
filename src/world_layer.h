#pragma once
#include <windows.h>

struct IDirect3DDevice9;

namespace world_layer
{
bool Install(HMODULE module) noexcept;
bool EnsureLayerObservers(IDirect3DDevice9* device) noexcept;
void ServiceFrame() noexcept;
}
