
#pragma once

namespace grass
{
using ValidateRenderCode = bool (*)() noexcept;
void Render(ValidateRenderCode validate) noexcept;
void ReleaseCache() noexcept;
int __cdecl DrawTriangles(const void* plants, int count, void* models) noexcept;
void* __cdecl SetMaterials(void* geometry, void*(__cdecl* callback)(void*, void*), void* data) noexcept;
void __cdecl DrawBlade(void* atomic) noexcept;
int __cdecl NextRandom() noexcept;
} // namespace grass
