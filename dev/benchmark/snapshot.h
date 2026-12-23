#pragma once

#include <d3d9.h>

namespace sap_benchmark
{
// A validation-only GPU readback, never part of a timed replay.
HRESULT WriteBackBuffer(IDirect3DDevice9& device, const wchar_t* path) noexcept;
bool WantsSnapshot(unsigned gameFrame) noexcept;
void CaptureSnapshot(IDirect3DDevice9* device) noexcept;
}
