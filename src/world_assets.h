#pragma once

#include "render_cache.h"
#include <cstddef>
#include <cstdint>
#include <d3d9.h>

namespace world_packets::device_route
{
class Regions;
}

namespace world_layer::assets
{
enum class Pass : unsigned
{
    Visible,
    Lod,
    Alpha,
    Grass
};

struct Revision
{
    std::uint64_t content = 0;
    bool pending = false;
};

bool InstallHooks() noexcept;
bool FullObservation() noexcept;
bool HooksIntact() noexcept;
bool HooksIntact(world_packets::device_route::Regions& memory) noexcept;
bool Watch(Pass pass, const void* const* resources, std::size_t count) noexcept;
std::uint64_t PublishWatch(Pass pass, const render_cache::ResourceSet& prepared) noexcept;
Revision Current(Pass pass) noexcept;

class CacheLease
{
  public:
    CacheLease(Pass pass, std::uint64_t version) noexcept;
    ~CacheLease();
    explicit operator bool() const noexcept
    {
        return acquired_;
    }
    CacheLease(const CacheLease&) = delete;
    CacheLease& operator=(const CacheLease&) = delete;

  private:
    bool acquired_ = false;
};

using ResetObserver = void (*)(void*) noexcept;

bool EnsureDevice(IDirect3DDevice9* device, ResetObserver beforeReset, bool captureBuffers) noexcept;
bool InstallDevice(IDirect3DDevice9* device, IDirect3DTexture9* sampleTexture, IDirect3DVertexBuffer9* sampleVertices,
                   IDirect3DIndexBuffer9* sampleIndices, void* context, ResetObserver beforeReset,
                   bool captureBuffers = false) noexcept;
bool ResetReady() noexcept;
bool ChainsDeviceHook(void** slot, void* previous) noexcept;
bool ObservingDevice() noexcept;
bool ReleaseDeviceHooks(IDirect3DDevice9* device, bool shared) noexcept;
bool RestoreDeviceHooks(IDirect3DDevice9* device) noexcept;
bool DeviceHooksIntact(IDirect3DDevice9* device) noexcept;
bool CanWatch(IDirect3DTexture9* texture, IDirect3DVertexBuffer9* vertices, IDirect3DVertexBuffer9* secondStream,
              IDirect3DIndexBuffer9* indices) noexcept;
} // namespace world_layer::assets
