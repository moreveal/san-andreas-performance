#include "world_compat.h"
#ifdef SAP_BENCHMARK
#include "boot_marker.h"
#endif
#include "menu.h"
#include "world_assets.h"
#include "world_packets/buffer_capture.h"
#include "world_packets/device_route.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <type_traits>

#include <kthook/kthook.hpp>

namespace world_layer::assets
{
thread_local bool excludePacketOutput = false;
thread_local void (*beforeResourceWrite)() noexcept = nullptr;

world_buffer::Mirror& SourceBuffers()
{
    static world_buffer::Mirror mirror;
    return mirror;
}

namespace
{
std::atomic<world_buffer::Mirror*> capturedBuffers{nullptr};

enum WriteKind : unsigned
{
    Geometry = 1,
    Raster = 2,
    Palette = 4,
    Conversion = 8,
    FirstGpuWrite = 32
};

struct ResourceWatch
{
    static constexpr unsigned slots = 8192;
    std::array<const void*, slots> watched{};
    std::uint64_t changes = 0;
    bool armed = false;

    std::uint64_t Version() const noexcept
    {
        return changes + 1;
    }

    bool Find(const void* resource, bool insert) noexcept
    {
        if (!resource)
            return false;
        auto hash = reinterpret_cast<std::uintptr_t>(resource) >> 3;
        hash ^= hash >> 16;
        hash *= 0x7FEB352Du;
        hash ^= hash >> 15;
        for (unsigned offset = 0; offset < slots; ++offset)
        {
            auto& slot = watched[(hash + offset) & (slots - 1)];
            if (slot == resource)
                return true;
            if (!slot)
            {
                if (insert)
                    slot = resource;
                return insert;
            }
        }
        return false;
    }
};

// Render passes register resources independently. Open writes also include
// writes begun before a resource was watched.
struct Tracker
{
    struct Write
    {
        const void* resource;
        const void* handle;
        unsigned kind;
        unsigned depth;
    };

    SRWLOCK lock = SRWLOCK_INIT;
    std::array<ResourceWatch, static_cast<unsigned>(Pass::Grass) + 1> passes{};
    std::array<Write, 512> writes{};
    unsigned writeCount = 0;
    bool overflow = false;

    void MarkChanged(const void* resource) noexcept
    {
        for (auto& pass : passes)
            if (pass.armed && pass.Find(resource, false))
                ++pass.changes;
    }

    void Begin(const void* resource, unsigned kind, const void* handle = nullptr) noexcept
    {
        if (!resource)
            return;
        if (beforeResourceWrite)
            beforeResourceWrite();
        if (!handle)
            handle = resource;
        AcquireSRWLockExclusive(&lock);
        MarkChanged(resource);
        auto* end = writes.data() + writeCount;
        auto* found = std::find_if(writes.data(), end, [=](auto& entry) {
            return entry.resource == resource && entry.handle == handle && entry.kind == kind;
        });
        if (found == end)
        {
            if (writeCount < writes.size())
                writes[writeCount++] = {resource, handle, kind, 1};
            else
                overflow = true;
        }
        else if (kind != Geometry)
        {
            ++found->depth;
        }
        ReleaseSRWLockExclusive(&lock);
    }

    void End(const void* resource, unsigned kind, bool destroy = false, const void* handle = nullptr) noexcept
    {
        if (!resource)
            return;
        if (destroy && beforeResourceWrite)
            beforeResourceWrite();
        if (!handle)
            handle = resource;
        AcquireSRWLockExclusive(&lock);
        // An earlier observer may call its own lock trampoline directly.
        // An unmatched geometry unlock still invalidates dependent spans.
        bool changed = destroy || kind == Geometry;
        for (unsigned i = 0; i < writeCount;)
        {
            if (writes[i].resource == resource && (destroy || (writes[i].kind == kind && writes[i].handle == handle)))
            {
                changed = true;
                if (destroy || --writes[i].depth == 0)
                    writes[i] = writes[--writeCount];
                else
                    ++i;
            }
            else
                ++i;
        }
        if (changed || kind >= FirstGpuWrite)
            MarkChanged(resource);
        ReleaseSRWLockExclusive(&lock);
    }
};

Tracker tracker;

using PointerCall = void*(__cdecl*)(void*);
using GeometryLockCall = void*(__cdecl*)(void*, int);
using RasterLockCall = void*(__cdecl*)(void*, int, int);
using RasterPaletteCall = void*(__cdecl*)(void*, int);
using RasterConvertCall = void*(__cdecl*)(void*, void*);
using GeometryDestroyCall = void(__cdecl*)(void*);
using FreeEntryCall = int(__cdecl*)(void*);

GeometryLockCall nativeGeometryLock = nullptr;
PointerCall nativeGeometryUnlock = nullptr;
GeometryDestroyCall nativeGeometryDestroy = nullptr;
RasterLockCall nativeRasterLock = nullptr;
PointerCall nativeRasterUnlock = nullptr;
RasterPaletteCall nativePaletteLock = nullptr;
PointerCall nativePaletteUnlock = nullptr;
RasterConvertCall nativeRasterConvert = nullptr;
PointerCall nativeRasterDestroy = nullptr;
FreeEntryCall nativeFreeEntry = nullptr;

const void* RasterRoot(const void* raster) noexcept
{
    if (!raster)
        return nullptr;
    const auto* parent = *static_cast<const void* const*>(raster);
    return parent ? parent : raster;
}

void* __cdecl LockGeometry(void* geometry, int mode) noexcept
{
    if (mode)
        tracker.Begin(geometry, Geometry);
    const auto result = nativeGeometryLock(geometry, mode);
    if (mode && !result)
        tracker.End(geometry, Geometry);
    return result;
}

void* __cdecl UnlockGeometry(void* geometry) noexcept
{
    const auto result = nativeGeometryUnlock(geometry);
    tracker.End(geometry, Geometry);
    return result;
}

void __cdecl DestroyGeometry(void* geometry) noexcept
{
    tracker.End(geometry, 0, true);
    nativeGeometryDestroy(geometry);
}

void* __cdecl LockRaster(void* raster, int level, int mode) noexcept
{
    const auto* root = RasterRoot(raster);
    const auto writing = (mode & 1) != 0;
    if (writing)
        tracker.Begin(root, Raster, raster);
    const auto result = nativeRasterLock(raster, level, mode);
    if (writing && !result)
        tracker.End(root, Raster, false, raster);
    return result;
}

void* __cdecl UnlockRaster(void* raster) noexcept
{
    const auto* root = RasterRoot(raster);
    const auto result = nativeRasterUnlock(raster);
    tracker.End(root, Raster, false, raster);
    return result;
}

void* __cdecl LockPalette(void* raster, int mode) noexcept
{
    const auto* root = RasterRoot(raster);
    const auto writing = (mode & 1) != 0;
    if (writing)
        tracker.Begin(root, Palette, raster);
    const auto result = nativePaletteLock(raster, mode);
    if (writing && !result)
        tracker.End(root, Palette, false, raster);
    return result;
}

void* __cdecl UnlockPalette(void* raster) noexcept
{
    const auto* root = RasterRoot(raster);
    const auto result = nativePaletteUnlock(raster);
    tracker.End(root, Palette, false, raster);
    return result;
}

void* __cdecl ConvertRaster(void* raster, void* image) noexcept
{
    const auto* root = RasterRoot(raster);
    tracker.Begin(root, Conversion);
    const auto result = nativeRasterConvert(raster, image);
    tracker.End(root, Conversion);
    return result;
}

void __cdecl ObserveRasterDestroy(void* raster) noexcept
{
    tracker.End(RasterRoot(raster), 0, true);
}

__declspec(naked) void DestroyRaster()
{
    __asm {
        pushfd
        pushad
        push esi
        call ObserveRasterDestroy
        add esp, 4
        popad
        popfd
        jmp dword ptr [nativeRasterDestroy]
    }
}

int __cdecl FreeEntry(void* entry) noexcept
{
    tracker.End(entry, 0, true);
    return nativeFreeEntry(entry);
}

struct Hook
{
    std::uintptr_t entry;
    unsigned stolen;
    unsigned size;
    std::uint64_t hash;
    const void* replacement;
    void** continuation;
    DWORD protection = 0;
};

template <class Function, class Replacement>
Hook MakeHook(std::uintptr_t entry, unsigned stolen, unsigned size, std::uint64_t hash, Function& original,
              Replacement replacement) noexcept
{
    return {entry, stolen, size, hash, reinterpret_cast<const void*>(replacement), reinterpret_cast<void**>(&original)};
}

auto hooks = std::array{MakeHook(0x74C7D0, 5, 0x2C, 0x117789D11F34CF29ull, nativeGeometryLock, &LockGeometry),
                        MakeHook(0x74C800, 8, 0x253, 0x1951D3EBC90EA0C1ull, nativeGeometryUnlock, &UnlockGeometry),
                        MakeHook(0x74CCC0, 5, 0xA5, 0x56D63040DD06AA3Eull, nativeGeometryDestroy, &DestroyGeometry),
                        MakeHook(0x7FB2D0, 8, 0x36, 0xB480D33AE1FCAF33ull, nativeRasterLock, &LockRaster),
                        MakeHook(0x7FAEC0, 5, 0x1C, 0xAFC57143EDFC99A5ull, nativeRasterUnlock, &UnlockRaster),
                        MakeHook(0x7FB0E0, 8, 0x28, 0xA2C448286EC7BD4Aull, nativePaletteLock, &LockPalette),
                        MakeHook(0x7FAFF0, 5, 0x24, 0x2BDB888515CF8C8Eull, nativePaletteUnlock, &UnlockPalette),
                        MakeHook(0x804290, 5, 0x30, 0x7D9446C2C9B29DD3ull, nativeRasterConvert, &ConvertRaster),
                        MakeHook(0x7FB026, 5, 0x38, 0x82D7CF174519B6D2ull, nativeRasterDestroy, &DestroyRaster),
                        MakeHook(0x807DE0, 5, 0x6A, 0x42E9612B25D65515ull, nativeFreeEntry, &FreeEntry)};

bool installed = false;

std::uintptr_t priorLock = 0;

bool ChainGeometryLock(const Hook& hook) noexcept
{
    constexpr std::uint8_t prefix[]{0x8B, 0x44, 0x24, 0x08, 0x56};
    const auto target = world_compat::PriorJump(reinterpret_cast<const std::uint8_t*>(hook.entry), hook.size,
                                                prefix, hook.hash);
    MEMORY_BASIC_INFORMATION page{}, self{};
    if (!target || VirtualQuery(reinterpret_cast<void*>(target), &page, sizeof(page)) != sizeof(page) ||
        page.Type != MEM_IMAGE || page.AllocationBase == GetModuleHandleW(nullptr) ||
        !world_compat::ReadableImage(page, target, 6, page.AllocationBase, true) ||
        VirtualQuery(hook.replacement, &self, sizeof(self)) != sizeof(self) ||
        page.AllocationBase == self.AllocationBase)
        return false;
    const auto* code = reinterpret_cast<const unsigned char*>(target);
    // Reject further relays. Their ultimate owner and lifetime are unknown.
    if (*code == 0xE9 || *code == 0xEB || *code == 0xFF || *code == 0xCC || *code == 0xC3)
        return false;
    priorLock = target;
    return true;
}

bool Stock(const Hook& hook, unsigned index) noexcept
{
    MEMORY_BASIC_INFORMATION region{};
    const auto* code = reinterpret_cast<const std::uint8_t*>(hook.entry);
    const bool readable = VirtualQuery(code, &region, sizeof(region)) == sizeof(region) &&
                          world_compat::ReadableImage(region, hook.entry, hook.size, reinterpret_cast<void*>(0x400000), true);
    if (readable)
    {
        std::uint64_t hash = 14695981039346656037ull;
        for (unsigned i = 0; i < hook.size; ++i)
            hash = (hash ^ code[i]) * 1099511628211ull;
        if (hash == hook.hash)
            return true;
        if (index == 0 && hook.stolen == 5 && ChainGeometryLock(hook))
            return true;
    }
#ifdef SAP_PROFILE
    auto& report = world_compat::report;
    report.mismatches |= 1u << index;
    if (!sap_menu::region)
    {
        report.reason = readable ? "code_changed" : "page_incompatible";
        report.protection = region.Protect;
        if (readable) world_compat::DescribeDestination(code, hook.size, report);
    }
#else
    (void)index;
#endif
    if (!sap_menu::region)
        sap_menu::region = static_cast<unsigned>(hook.entry);
    return false;
}

bool RasterEntryIntact(world_packets::device_route::Regions& memory) noexcept
{
    constexpr unsigned char native[]{0x56, 0x8b, 0x74, 0x24, 0x08, 0x56};
    const auto* entry = reinterpret_cast<const void*>(0x7FB020);
    const auto* game = reinterpret_cast<const void*>(0x400000);
    if (memory.Find(entry, sizeof(native), true) != game)
        return false;
    if (std::memcmp(entry, native, sizeof(native)) == 0)
        return true;

    // The R3 license-plate filter reproduces the six-byte prologue when it
    // allows a raster to be freed. Observe the common continuation.
    constexpr unsigned char dispatch[]{0xff, 0x25, 0x21, 0xc7, 0x59, 0x00};
    const auto* slot = reinterpret_cast<const std::uintptr_t*>(0x59C721);
    if (std::memcmp(entry, dispatch, sizeof(dispatch)) || memory.Find(slot, sizeof(*slot)) != game)
        return false;
    std::uintptr_t target = 0;
    std::memcpy(&target, slot, sizeof(target));
    const auto* samp = reinterpret_cast<const unsigned char*>(GetModuleHandleW(L"samp.dll"));
    return samp && target == reinterpret_cast<std::uintptr_t>(samp + 0xA3D20) &&
           memory.Find(samp + 0xA3D20, 1, true) == samp &&
           memory.Find(samp + 0x151424, sizeof(std::uintptr_t)) == samp &&
           *reinterpret_cast<const std::uintptr_t*>(samp + 0x151424) == 0x7FB026;
}

void Jump(std::uint8_t* code, std::uintptr_t target) noexcept
{
    code[0] = 0xE9;
    const auto relative = target - (reinterpret_cast<std::uintptr_t>(code) + 5);
    std::memcpy(code + 1, &relative, sizeof(relative));
}
} // namespace

bool InstallHooks() noexcept
{
    if (installed)
        return HooksIntact();
    world_packets::device_route::Regions regions;
    priorLock = 0;
    bool compatible = RasterEntryIntact(regions);
    if (!compatible)
    {
        sap_menu::region = 0x7FB020;
#ifdef SAP_PROFILE
        world_compat::report.reason = "raster_entry";
        world_compat::report.mismatches = 1u << hooks.size();
#endif
    }
    for (unsigned i = 0; i < hooks.size(); ++i)
        if (!Stock(hooks[i], i))
            compatible = false;
    if (!compatible)
        return false;
#ifdef SAP_PROFILE
    world_compat::report.reason = "observer_install_failed";
#endif

    // RenderWare can re-enter these hooks through resource callbacks. Use
    // kthook's relocator with direct jumps so each call keeps its own return
    // address on the stack. The x86 cdecl relay stores it in the hook object.
    constexpr std::size_t capacity = 4096;
    const auto release = [](void* allocation) { VirtualFree(allocation, 0, MEM_RELEASE); };
    std::unique_ptr<void, decltype(release)> code(
        VirtualAlloc(nullptr, capacity, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE), release);
    if (!code)
        return false;

    // Keep executable memory separate from the process heap.
    std::array<void*, hooks.size()> continuations{};
    try
    {
        const auto trampolines = std::make_unique<Xbyak::CodeGenerator>(capacity, code.get());
        for (std::size_t i = 0; i < hooks.size(); ++i)
        {
            const auto& hook = hooks[i];
            continuations[i] = const_cast<std::uint8_t*>(trampolines->getCurr());
            if (kthook::detail::detect_hook_size(hook.entry) != hook.stolen ||
                !kthook::detail::create_trampoline(hook.entry, trampolines))
                return false;
        }
    }
    catch (...)
    {
        return false;
    }
    DWORD unused = 0;
    if (!VirtualProtect(code.get(), capacity, PAGE_EXECUTE_READ, &unused) ||
        !FlushInstructionCache(GetCurrentProcess(), code.get(), capacity))
        return false;

    // All target pages must be writable before the first change. Simultaneous
    // calls are excluded by the early startup path while installing.
    unsigned ready = 0;
    for (; ready < hooks.size(); ++ready)
    {
        auto& hook = hooks[ready];
        if (!VirtualProtect(reinterpret_cast<void*>(hook.entry), hook.stolen, PAGE_EXECUTE_READWRITE, &hook.protection))
            break;
    }

    // kthook relocates E9 to the previous destination. Acquire a module
    // reference only after validation, immediately before committing the set.
    HMODULE previousOwner{};
    constexpr std::uint8_t prefix[]{0x8B, 0x44, 0x24, 0x08, 0x56};
    const auto& lock = hooks.front();
    const bool chainReady = !priorLock ||
        (world_compat::PriorJump(reinterpret_cast<const std::uint8_t*>(lock.entry), lock.size, prefix, lock.hash) ==
             priorLock && ready == hooks.size() &&
         GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(priorLock),
                            &previousOwner));
    if (ready == hooks.size() && chainReady)
    {
        for (unsigned i = 0; i < hooks.size(); ++i)
        {
            const auto& hook = hooks[i];
            *hook.continuation = continuations[i];
            auto* entry = reinterpret_cast<std::uint8_t*>(hook.entry);
            Jump(entry, reinterpret_cast<std::uintptr_t>(hook.replacement));
            std::memset(entry + 5, 0x90, hook.stolen - 5);
            FlushInstructionCache(GetCurrentProcess(), entry, hook.stolen);
        }
        // The ASI is pinned. Native callers keep these continuations until exit.
        code.release();
        installed = true;
        sap_menu::chainReady = priorLock != 0;
#ifdef SAP_PROFILE
        world_compat::report.reason = priorLock ? "chained_geometry_lock" : "none";
#endif
    }

    // Two sites can share one executable page. Restore in reverse order.
    while (ready > 0)
    {
        const auto& hook = hooks[--ready];
        VirtualProtect(reinterpret_cast<void*>(hook.entry), hook.stolen, hook.protection, &unused);
    }
    return installed;
}

bool FullObservation() noexcept
{
    return installed;
}

bool HooksIntact() noexcept
{
    world_packets::device_route::Regions memory;
    return HooksIntact(memory);
}

bool HooksIntact(world_packets::device_route::Regions& memory) noexcept
{
    if (!installed || !RasterEntryIntact(memory))
        return false;
    for (const auto& hook : hooks)
    {
        const auto* entry = reinterpret_cast<const std::uint8_t*>(hook.entry);
        if (!world_compat::ObserverIntact(entry, reinterpret_cast<std::uintptr_t>(hook.replacement)))
            return false;
    }
    return true;
}

bool Watch(Pass pass, const void* const* resources, std::size_t count) noexcept
{
    if (count > ResourceWatch::slots / 2)
        return false;

    AcquireSRWLockExclusive(&tracker.lock);
    auto& watch = tracker.passes[static_cast<unsigned>(pass)];
    watch.watched = {};
    watch.armed = count != 0;
    for (std::size_t i = 0; i < count; ++i)
        watch.Find(resources[i], true);
    ++watch.changes;
    ReleaseSRWLockExclusive(&tracker.lock);
    return true;
}

namespace
{
bool Pending(ResourceWatch& watch) noexcept
{
    if (tracker.overflow)
        return true;
    for (unsigned i = 0; i < tracker.writeCount; ++i)
        if (watch.armed && watch.Find(tracker.writes[i].resource, false))
            return true;
    return false;
}
} // namespace

Revision Current(Pass pass) noexcept
{
    AcquireSRWLockShared(&tracker.lock);
    auto& watch = tracker.passes[static_cast<unsigned>(pass)];
    const Revision result{watch.Version(), Pending(watch)};
    ReleaseSRWLockShared(&tracker.lock);
    return result;
}

CacheLease::CacheLease(Pass pass, std::uint64_t version) noexcept
{
    AcquireSRWLockShared(&tracker.lock);
    auto& watch = tracker.passes[static_cast<unsigned>(pass)];
    acquired_ = watch.Version() == version && !Pending(watch);
    if (!acquired_)
        ReleaseSRWLockShared(&tracker.lock);
}

CacheLease::~CacheLease()
{
    if (acquired_)
        ReleaseSRWLockShared(&tracker.lock);
}

namespace
{
enum GpuChange : unsigned
{
    GpuUpload = FirstGpuWrite,
    SurfaceWrite,
    SurfaceDc,
    VertexWrite,
    IndexWrite,
    TextureMip = 256
};

template <class Interface>
void** Methods(Interface* object) noexcept
{
    return object ? *reinterpret_cast<void***>(object) : nullptr;
}

struct DeviceHook
{
    void** slot = nullptr;
    void* detour = nullptr;
    void** original = nullptr;
    DWORD protection = 0;
};

template <class Function, class Replacement>
DeviceHook DeviceEntry(void** table, unsigned index, Function& original, Replacement replacement) noexcept
{
    return {table + index, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&original)};
}

IDirect3DDevice9* observedDevice = nullptr;
std::atomic<bool> resetReady{true};
void* resetContext = nullptr;
ResetObserver resetObserver = nullptr;

using ResetCall = HRESULT(WINAPI*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using LockTextureCall = HRESULT(WINAPI*)(IDirect3DTexture9*, UINT, D3DLOCKED_RECT*, const RECT*, DWORD);
using UnlockTextureCall = HRESULT(WINAPI*)(IDirect3DTexture9*, UINT);
using MipsCall = void(WINAPI*)(IDirect3DTexture9*);
using DirtyCall = HRESULT(WINAPI*)(IDirect3DTexture9*, const RECT*);
using LockSurfaceCall = HRESULT(WINAPI*)(IDirect3DSurface9*, D3DLOCKED_RECT*, const RECT*, DWORD);
using UnlockSurfaceCall = HRESULT(WINAPI*)(IDirect3DSurface9*);
using GetDcCall = HRESULT(WINAPI*)(IDirect3DSurface9*, HDC*);
using ReleaseDcCall = HRESULT(WINAPI*)(IDirect3DSurface9*, HDC);
using UploadTextureCall = HRESULT(WINAPI*)(IDirect3DDevice9*, IDirect3DBaseTexture9*, IDirect3DBaseTexture9*);
using UploadSurfaceCall = HRESULT(WINAPI*)(IDirect3DDevice9*, IDirect3DSurface9*, const RECT*, IDirect3DSurface9*,
                                           const POINT*);
using CopySurfaceCall = HRESULT(WINAPI*)(IDirect3DDevice9*, IDirect3DSurface9*, IDirect3DSurface9*);
using StretchCall = HRESULT(WINAPI*)(IDirect3DDevice9*, IDirect3DSurface9*, const RECT*, IDirect3DSurface9*,
                                     const RECT*, D3DTEXTUREFILTERTYPE);
using FillCall = HRESULT(WINAPI*)(IDirect3DDevice9*, IDirect3DSurface9*, const RECT*, D3DCOLOR);
template <class Buffer>
using LockBufferCall = HRESULT(WINAPI*)(Buffer*, UINT, UINT, void**, DWORD);
template <class Buffer>
using UnlockBufferCall = HRESULT(WINAPI*)(Buffer*);

ResetCall nativeReset = nullptr;
LockTextureCall nativeLockTexture = nullptr;
UnlockTextureCall nativeUnlockTexture = nullptr;
MipsCall nativeMips = nullptr;
DirtyCall nativeDirty = nullptr;
LockSurfaceCall nativeLockSurface = nullptr;
UnlockSurfaceCall nativeUnlockSurface = nullptr;
GetDcCall nativeGetDc = nullptr;
ReleaseDcCall nativeReleaseDc = nullptr;
UploadTextureCall nativeUploadTexture = nullptr;
UploadSurfaceCall nativeUploadSurface = nullptr;
CopySurfaceCall nativeCopySurface = nullptr;
StretchCall nativeStretch = nullptr;
FillCall nativeFill = nullptr;
LockBufferCall<IDirect3DVertexBuffer9> nativeLockVertex = nullptr;
UnlockBufferCall<IDirect3DVertexBuffer9> nativeUnlockVertex = nullptr;
LockBufferCall<IDirect3DIndexBuffer9> nativeLockIndex = nullptr;
UnlockBufferCall<IDirect3DIndexBuffer9> nativeUnlockIndex = nullptr;

using CreateVertexCall = HRESULT(WINAPI*)(IDirect3DDevice9*, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9**,
                                          HANDLE*);
using CreateIndexCall = HRESULT(WINAPI*)(IDirect3DDevice9*, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9**,
                                         HANDLE*);
using ReleaseVertexCall = ULONG(WINAPI*)(IDirect3DVertexBuffer9*);
using ReleaseIndexCall = ULONG(WINAPI*)(IDirect3DIndexBuffer9*);

CreateVertexCall nativeCreateVertex = nullptr;
CreateIndexCall nativeCreateIndex = nullptr;
ReleaseVertexCall nativeReleaseVertex = nullptr;
ReleaseVertexCall nativeReleaseDynamic = nullptr;
LockBufferCall<IDirect3DVertexBuffer9> nativeLockDynamic = nullptr;
UnlockBufferCall<IDirect3DVertexBuffer9> nativeUnlockDynamic = nullptr;
ReleaseIndexCall nativeReleaseIndex = nullptr;

HRESULT WINAPI CreateVertex(IDirect3DDevice9* device, UINT length, DWORD usage, DWORD fvf, D3DPOOL pool,
                            IDirect3DVertexBuffer9** buffer, HANDLE* shared) noexcept
{
    const auto status = nativeCreateVertex(device, length, usage, fvf, pool, buffer, shared);
    auto* mirror = capturedBuffers.load(std::memory_order_acquire);
    // RenderWare can allocate declaration-based world streams from dynamic
    // pools. DISCARD, lock revisions and coverage checks still apply.
    const bool allowDynamic = !fvf && !presenting;
    if (mirror && (!(usage & D3DUSAGE_DYNAMIC) || allowDynamic) && !excludePacketOutput && SUCCEEDED(status) &&
        device == observedDevice && !shared && buffer && *buffer)
        mirror->Create(*buffer, length, pool == D3DPOOL_MANAGED, (usage & D3DUSAGE_DYNAMIC) != 0);
    return status;
}
HRESULT WINAPI CreateIndex(IDirect3DDevice9* device, UINT length, DWORD usage, D3DFORMAT format, D3DPOOL pool,
                           IDirect3DIndexBuffer9** buffer, HANDLE* shared) noexcept
{
    const auto status = nativeCreateIndex(device, length, usage, format, pool, buffer, shared);
    auto* mirror = capturedBuffers.load(std::memory_order_acquire);
    if (mirror && !(usage & D3DUSAGE_DYNAMIC) && !excludePacketOutput && SUCCEEDED(status) &&
        device == observedDevice && !shared && buffer && *buffer)
        mirror->Create(*buffer, length, pool == D3DPOOL_MANAGED);
    return status;
}
template <ReleaseVertexCall& Release>
ULONG WINAPI ReleaseVertex(IDirect3DVertexBuffer9* buffer) noexcept
{
    auto* mirror = capturedBuffers.load(std::memory_order_acquire);
    const auto lifetime = mirror ? mirror->Lifetime(buffer) : 0;
    const auto references = Release(buffer);
    if (!references && lifetime)
        mirror->Destroy(buffer, lifetime);
    return references;
}
ULONG WINAPI ReleaseIndex(IDirect3DIndexBuffer9* buffer) noexcept
{
    auto* mirror = capturedBuffers.load(std::memory_order_acquire);
    const auto lifetime = mirror ? mirror->Lifetime(buffer) : 0;
    const auto references = nativeReleaseIndex(buffer);
    if (!references && lifetime)
        mirror->Destroy(buffer, lifetime);
    return references;
}

std::array<DeviceHook, 25> gpuHooks{};
unsigned installedGpuHooks = 0;
bool gpuInstalled = false;
std::atomic<bool> missedBufferCreation{false};

struct SurfaceOwner
{
    explicit SurfaceOwner(IDirect3DSurface9* surface) noexcept
    {
        if (surface && SUCCEEDED(surface->GetContainer(IID_IDirect3DTexture9, reinterpret_cast<void**>(&texture))))
            return;
        texture = nullptr;
    }
    ~SurfaceOwner()
    {
        if (texture)
            texture->Release();
    }
    IDirect3DTexture9* texture = nullptr;
};

struct Change
{
    explicit Change(const void* value) noexcept : address(value)
    {
        tracker.Begin(address, GpuUpload);
    }
    ~Change()
    {
        tracker.End(address, GpuUpload);
    }
    const void* address;
};

HRESULT WINAPI ResetDevice(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* config) noexcept
{
    if (beforeResourceWrite)
        beforeResourceWrite();
    if (device == observedDevice)
    {
        resetReady.store(false);
        AcquireSRWLockExclusive(&tracker.lock);
        for (auto& pass : tracker.passes)
            ++pass.changes;
        ReleaseSRWLockExclusive(&tracker.lock);
        resetObserver(resetContext);
        if (auto* mirror = capturedBuffers.load(std::memory_order_acquire))
            mirror->DeviceReset();
    }
    const HRESULT result = nativeReset(device, config);
    if (device == observedDevice)
        resetReady.store(SUCCEEDED(result));
    return result;
}

HRESULT WINAPI LockTexture(IDirect3DTexture9* texture, UINT level, D3DLOCKED_RECT* locked, const RECT* region,
                           DWORD flags) noexcept
{
    const auto writing = (flags & D3DLOCK_READONLY) == 0;
    if (writing)
        tracker.Begin(texture, TextureMip + level);
    const auto result = nativeLockTexture(texture, level, locked, region, flags);
    if (writing && FAILED(result))
        tracker.End(texture, TextureMip + level);
    return result;
}

HRESULT WINAPI UnlockTexture(IDirect3DTexture9* texture, UINT level) noexcept
{
    const auto result = nativeUnlockTexture(texture, level);
    if (SUCCEEDED(result))
        tracker.End(texture, TextureMip + level);
    return result;
}

void WINAPI GenerateMips(IDirect3DTexture9* texture) noexcept
{
    Change change(texture);
    nativeMips(texture);
}

HRESULT WINAPI DirtyTexture(IDirect3DTexture9* texture, const RECT* rect) noexcept
{
    Change change(texture);
    return nativeDirty(texture, rect);
}

HRESULT WINAPI LockSurface(IDirect3DSurface9* surface, D3DLOCKED_RECT* locked, const RECT* region, DWORD flags) noexcept
{
    if (flags & D3DLOCK_READONLY)
        return nativeLockSurface(surface, locked, region, flags);
    SurfaceOwner owner(surface);
    tracker.Begin(owner.texture, SurfaceWrite, surface);
    const auto result = nativeLockSurface(surface, locked, region, flags);
    if (FAILED(result))
        tracker.End(owner.texture, SurfaceWrite, false, surface);
    return result;
}

HRESULT WINAPI UnlockSurface(IDirect3DSurface9* surface) noexcept
{
    SurfaceOwner owner(surface);
    const auto result = nativeUnlockSurface(surface);
    if (SUCCEEDED(result))
        tracker.End(owner.texture, SurfaceWrite, false, surface);
    return result;
}

HRESULT WINAPI GetSurfaceDc(IDirect3DSurface9* surface, HDC* dc) noexcept
{
    SurfaceOwner owner(surface);
    tracker.Begin(owner.texture, SurfaceDc, surface);
    const auto result = nativeGetDc(surface, dc);
    if (FAILED(result))
        tracker.End(owner.texture, SurfaceDc, false, surface);
    return result;
}

HRESULT WINAPI ReleaseSurfaceDc(IDirect3DSurface9* surface, HDC dc) noexcept
{
    SurfaceOwner owner(surface);
    const auto result = nativeReleaseDc(surface, dc);
    if (SUCCEEDED(result))
        tracker.End(owner.texture, SurfaceDc, false, surface);
    return result;
}

HRESULT WINAPI UploadTexture(IDirect3DDevice9* device, IDirect3DBaseTexture9* source,
                             IDirect3DBaseTexture9* destination) noexcept
{
    Change change(destination);
    return nativeUploadTexture(device, source, destination);
}

HRESULT WINAPI UploadSurface(IDirect3DDevice9* device, IDirect3DSurface9* source, const RECT* rect,
                             IDirect3DSurface9* destination, const POINT* point) noexcept
{
    SurfaceOwner owner(destination);
    Change change(owner.texture);
    return nativeUploadSurface(device, source, rect, destination, point);
}

HRESULT WINAPI CopySurface(IDirect3DDevice9* device, IDirect3DSurface9* source, IDirect3DSurface9* destination) noexcept
{
    SurfaceOwner owner(destination);
    Change change(owner.texture);
    return nativeCopySurface(device, source, destination);
}

HRESULT WINAPI StretchSurface(IDirect3DDevice9* device, IDirect3DSurface9* source, const RECT* sourceRect,
                              IDirect3DSurface9* destination, const RECT* destRect,
                              D3DTEXTUREFILTERTYPE filter) noexcept
{
    SurfaceOwner owner(destination);
    Change change(owner.texture);
    return nativeStretch(device, source, sourceRect, destination, destRect, filter);
}

HRESULT WINAPI FillSurface(IDirect3DDevice9* device, IDirect3DSurface9* destination, const RECT* rect,
                           D3DCOLOR color) noexcept
{
    SurfaceOwner owner(destination);
    Change change(owner.texture);
    return nativeFill(device, destination, rect, color);
}

// A buffer may have been allocated before the first eligible
// range. Only actual writes establish coverage. Never lock it for readback.
template <class Buffer>
void ObserveFirstWrite(Buffer* buffer, world_buffer::Mirror& mirror) noexcept
{
    using Desc = std::conditional_t<std::is_same_v<Buffer, IDirect3DVertexBuffer9>,
                                    D3DVERTEXBUFFER_DESC, D3DINDEXBUFFER_DESC>;
    Desc desc{};
    if (FAILED(buffer->GetDesc(&desc)))
        return;
    const bool dynamic = (desc.Usage & D3DUSAGE_DYNAMIC) != 0;
    bool supported = desc.Pool == D3DPOOL_MANAGED && !dynamic;
    if constexpr (std::is_same_v<Buffer, IDirect3DVertexBuffer9>)
        supported |= desc.Pool == D3DPOOL_DEFAULT && dynamic && !desc.FVF;
    if (!supported)
        return;
    IDirect3DDevice9* device = nullptr;
    if (FAILED(buffer->GetDevice(&device)) || !device)
        return;
    const bool observed = device == observedDevice;
    device->Release();
    if (observed)
        mirror.Create(buffer, desc.Size, !dynamic, dynamic);
}

template <class Buffer, unsigned Kind, LockBufferCall<Buffer>& Native>
HRESULT WINAPI LockBuffer(Buffer* buffer, UINT offset, UINT size, void** data, DWORD flags) noexcept
{
    const auto writing = (flags & D3DLOCK_READONLY) == 0;
    if (writing)
        tracker.Begin(buffer, Kind);
    auto* mirror = capturedBuffers.load(std::memory_order_acquire);
    auto capture = mirror ? mirror->BeginLock(buffer, offset, size, !writing, (flags & D3DLOCK_DISCARD) != 0) : 0;
    // Avoid probing intentionally untracked uploads when creation has
    // remained under observation. A dispatch rebuild can leave a gap
    // before the next range has a chance to restore the creation slots.
    if (mirror && !capture && writing && !presenting && !excludePacketOutput &&
        (missedBufferCreation.load(std::memory_order_relaxed) ||
         *gpuHooks[18].slot != gpuHooks[18].detour || *gpuHooks[19].slot != gpuHooks[19].detour))
    {
        ObserveFirstWrite(buffer, *mirror);
        capture = mirror->BeginLock(buffer, offset, size, false, (flags & D3DLOCK_DISCARD) != 0);
    }
    const auto result = Native(buffer, offset, size, data, flags);
    if (capture)
    {
        // Writes during presentation belong to overlays or post processing.
        // Observe the mutation but never read back their mapped upload memory.
        const bool available = !presenting && SUCCEEDED(result) && data;
        mirror->CompleteLock(buffer, capture, SUCCEEDED(result), available ? *data : nullptr);
#ifdef SAP_BENCHMARK
        if (presenting && writing)
        {
            static const bool noted = [] { sap_benchmark::BootMarker("presentation_lock_invalidated"); return true; }();
            (void)noted;
        }
#endif
    }
    if (writing && FAILED(result))
        tracker.End(buffer, Kind);
    return result;
}

template <class Buffer, unsigned Kind, UnlockBufferCall<Buffer>& Native>
HRESULT WINAPI UnlockBuffer(Buffer* buffer) noexcept
{
    auto* mirror = capturedBuffers.load(std::memory_order_acquire);
    const auto capture = mirror ? mirror->CopyBeforeUnlock(buffer) : 0;
    const auto result = Native(buffer);
    if (capture)
        mirror->CompleteUnlock(buffer, capture, SUCCEEDED(result));
    if (SUCCEEDED(result))
        tracker.End(buffer, Kind);
    return result;
}
} // namespace

void StopBufferCapture() noexcept
{
    if (auto* mirror = capturedBuffers.exchange(nullptr, std::memory_order_acq_rel))
        mirror->Reset();
}

namespace
{
template <class T>
struct ReleaseCom
{
    void operator()(T* object) const noexcept
    {
        object->Release();
    }
};
template <class T>
using Com = std::unique_ptr<T, ReleaseCom<T>>;
}

bool EnsureDevice(IDirect3DDevice9* device, ResetObserver beforeReset, bool captureBuffers) noexcept
{
    if (!device)
        return false;
    if (gpuInstalled)
        return DeviceHooksIntact(device) && (!captureBuffers || capturedBuffers.load(std::memory_order_acquire));

    // Grass can be the first consumer, before any retained world span exists.
    IDirect3DTexture9* texture = nullptr;
    if (FAILED(device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture, nullptr)))
        return false;
    const Com<IDirect3DTexture9> keepTexture(texture);
    IDirect3DVertexBuffer9* vertex = nullptr;
    if (FAILED(device->CreateVertexBuffer(128, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vertex, nullptr)))
        return false;
    const Com<IDirect3DVertexBuffer9> keepVertex(vertex);
    IDirect3DIndexBuffer9* index = nullptr;
    if (FAILED(device->CreateIndexBuffer(16, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &index, nullptr)))
        return false;
    const Com<IDirect3DIndexBuffer9> keepIndex(index);

    return InstallDevice(device, texture, vertex, index, nullptr, beforeReset, captureBuffers);
}

bool InstallDevice(IDirect3DDevice9* device, IDirect3DTexture9* sampleTexture, IDirect3DVertexBuffer9* sampleVertices,
                   IDirect3DIndexBuffer9* sampleIndices, void* context, ResetObserver beforeReset,
                   bool captureBuffers) noexcept
{
    if (gpuInstalled)
        return DeviceHooksIntact(device) && (!captureBuffers || capturedBuffers.load(std::memory_order_acquire));
    if (captureBuffers)
    {
        try
        {
            (void)SourceBuffers();
        }
        catch (const std::bad_alloc&)
        {
            return false;
        }
    }
    if (!device || !sampleTexture || !sampleVertices || !sampleIndices || !beforeReset)
        return false;

    // The cached render targets follow the classic D3D9 Reset contract.
    IDirect3DDevice9Ex* extended = nullptr;
    if (SUCCEEDED(device->QueryInterface(IID_IDirect3DDevice9Ex, reinterpret_cast<void**>(&extended))) && extended)
    {
        extended->Release();
        return false;
    }

    IDirect3DSurface9* sampleSurface = nullptr;
    if (FAILED(sampleTexture->GetSurfaceLevel(0, &sampleSurface)) || !sampleSurface)
        return false;

    auto* deviceTable = Methods(device);
    auto* tex = Methods(sampleTexture);
    auto* surface = Methods(sampleSurface);
    // A mesh can mix a dynamic world stream with a managed colour stream.
    // Probe both resource classes and share observers when the tables alias.
    IDirect3DVertexBuffer9* dynamic = nullptr;
    if (captureBuffers && FAILED(device->CreateVertexBuffer(128, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0,
                                                            D3DPOOL_DEFAULT, &dynamic, nullptr)))
        dynamic = nullptr;
    const Com<IDirect3DVertexBuffer9> keepDynamic(dynamic);
    auto* vertex = Methods(sampleVertices);
    auto* index = Methods(sampleIndices);
    sampleSurface->Release();
    gpuHooks = {
        DeviceEntry(deviceTable, 16, nativeReset, &ResetDevice),
        DeviceEntry(deviceTable, 30, nativeUploadSurface, &UploadSurface),
        DeviceEntry(deviceTable, 31, nativeUploadTexture, &UploadTexture),
        DeviceEntry(deviceTable, 32, nativeCopySurface, &CopySurface),
        DeviceEntry(deviceTable, 34, nativeStretch, &StretchSurface),
        DeviceEntry(deviceTable, 35, nativeFill, &FillSurface),
        DeviceEntry(tex, 16, nativeMips, &GenerateMips),
        DeviceEntry(tex, 19, nativeLockTexture, &LockTexture),
        DeviceEntry(tex, 20, nativeUnlockTexture, &UnlockTexture),
        DeviceEntry(tex, 21, nativeDirty, &DirtyTexture),
        DeviceEntry(surface, 13, nativeLockSurface, &LockSurface),
        DeviceEntry(surface, 14, nativeUnlockSurface, &UnlockSurface),
        DeviceEntry(surface, 15, nativeGetDc, &GetSurfaceDc),
        DeviceEntry(surface, 16, nativeReleaseDc, &ReleaseSurfaceDc),
        DeviceEntry(vertex, 11, nativeLockVertex, &LockBuffer<IDirect3DVertexBuffer9, VertexWrite, nativeLockVertex>),
        DeviceEntry(vertex, 12, nativeUnlockVertex,
                    &UnlockBuffer<IDirect3DVertexBuffer9, VertexWrite, nativeUnlockVertex>),
        DeviceEntry(index, 11, nativeLockIndex, &LockBuffer<IDirect3DIndexBuffer9, IndexWrite, nativeLockIndex>),
        DeviceEntry(index, 12, nativeUnlockIndex, &UnlockBuffer<IDirect3DIndexBuffer9, IndexWrite, nativeUnlockIndex>),
        DeviceEntry(deviceTable, 26, nativeCreateVertex, &CreateVertex),
        DeviceEntry(deviceTable, 27, nativeCreateIndex, &CreateIndex),
        DeviceEntry(vertex, 2, nativeReleaseVertex, &ReleaseVertex<nativeReleaseVertex>),
        DeviceEntry(index, 2, nativeReleaseIndex, &ReleaseIndex)};
    unsigned hookCount = captureBuffers ? 22 : 18;
    if (dynamic && Methods(dynamic) != vertex)
    {
        auto** table = Methods(dynamic);
        gpuHooks[hookCount++] = DeviceEntry(table, 11, nativeLockDynamic,
            &LockBuffer<IDirect3DVertexBuffer9, VertexWrite, nativeLockDynamic>);
        gpuHooks[hookCount++] = DeviceEntry(table, 12, nativeUnlockDynamic,
            &UnlockBuffer<IDirect3DVertexBuffer9, VertexWrite, nativeUnlockDynamic>);
        gpuHooks[hookCount++] = DeviceEntry(table, 2, nativeReleaseDynamic, &ReleaseVertex<nativeReleaseDynamic>);
    }
    unsigned ready = 0;
    for (; ready < hookCount; ++ready)
    {
        auto& hook = gpuHooks[ready];
        if (!*hook.slot || !VirtualProtect(hook.slot, sizeof(void*), PAGE_READWRITE, &hook.protection))
            break;
        *hook.original = *hook.slot;
    }
    if (ready == hookCount)
    {
        observedDevice = device;
        resetContext = context;
        resetObserver = beforeReset;
        capturedBuffers.store(captureBuffers ? &SourceBuffers() : nullptr, std::memory_order_release);
        for (unsigned i = 0; i < hookCount; ++i)
            InterlockedExchangePointer(gpuHooks[i].slot, gpuHooks[i].detour);
        installedGpuHooks = hookCount;
        gpuInstalled = true;
    }
    while (ready > 0)
    {
        const auto& hook = gpuHooks[--ready];
        DWORD unused = 0;
        VirtualProtect(hook.slot, sizeof(void*), hook.protection, &unused);
    }
    return gpuInstalled;
}

bool ResetReady() noexcept
{
    return resetReady.load();
}

bool ChainsDeviceHook(void** slot, void* previous) noexcept
{
    if (!gpuInstalled)
        return false;
    for (unsigned i = 0; i < installedGpuHooks; ++i)
    {
        const auto& hook = gpuHooks[i];
        if (hook.slot == slot)
            return *slot == hook.detour && *hook.original == previous;
    }
    return false;
}

bool ObservingDevice() noexcept
{
    return gpuInstalled;
}

bool ReleaseDeviceHooks(IDirect3DDevice9* device, bool shared) noexcept
{
    if (!gpuInstalled || observedDevice != device || Methods(device) + 16 != gpuHooks[0].slot || !ResetReady())
        return false;
    const unsigned keep = shared ? 18 : 0;
    // Do not unlink an observer nested under someone else's handler.
    for (unsigned i = keep; i < installedGpuHooks; ++i)
    {
        const auto& hook = gpuHooks[i];
        if (*hook.slot != hook.detour && *hook.slot != *hook.original)
        {
#ifdef SAP_BENCHMARK
            static const bool noted = [i] {
                char line[64]{};
                sprintf_s(line, "packet_release_foreign_slot_%u", i);
                sap_benchmark::BootMarker(line);
                return true;
            }();
            (void)noted;
#endif
            return false;
        }
    }
    StopBufferCapture();
    missedBufferCreation.store(false, std::memory_order_relaxed);
    for (unsigned i = installedGpuHooks; i > keep; --i)
    {
        const auto& hook = gpuHooks[i - 1];
        if (*hook.slot == *hook.original)
            continue;
        DWORD previous{}, unused{};
        if (!VirtualProtect(hook.slot, sizeof(void*), PAGE_READWRITE, &previous))
            return false;
        const auto prior = InterlockedCompareExchangePointer(hook.slot, *hook.original, hook.detour);
        VirtualProtect(hook.slot, sizeof(void*), previous, &unused);
        if (prior != hook.detour && prior != *hook.original)
            return false;
    }
    if (!shared)
    {
        // Discard the whole GPU observation epoch, including locks which
        // outlive the pass. Never unlock a game resource on its behalf.
        // RW observations are independent and continue across this gap.
        AcquireSRWLockExclusive(&tracker.lock);
        for (auto& pass : tracker.passes)
        {
            pass.armed = false;
            ++pass.changes;
        }
        auto end = tracker.writes.begin() + tracker.writeCount;
        const auto kept = std::remove_if(tracker.writes.begin(), end,
                                         [](const auto& write) { return write.kind >= GpuUpload; });
        tracker.writeCount = static_cast<unsigned>(kept - tracker.writes.begin());
        ReleaseSRWLockExclusive(&tracker.lock);
    }
    installedGpuHooks = keep;
    gpuInstalled = shared;
    if (!shared)
        observedDevice = nullptr;
    return true;
}

bool RestoreDeviceHooks(IDirect3DDevice9* device) noexcept
{
    if (!gpuInstalled || device != observedDevice || Methods(device) + 16 != gpuHooks[0].slot)
        return false;
    // Device dispatch can be rebuilt between passes. Resource dispatch
    // must remain continuously observed, including buffer releases.
    const auto table = reinterpret_cast<std::uintptr_t>(Methods(device));
    const auto deviceSlot = [table](const DeviceHook& hook) {
        return reinterpret_cast<std::uintptr_t>(hook.slot) - table <
               world_packets::device_route::kDeviceMethods * sizeof(void*);
    };
    for (unsigned i = 0; i < installedGpuHooks; ++i)
    {
        const auto& hook = gpuHooks[i];
        if (*hook.slot != hook.detour && (!deviceSlot(hook) || *hook.slot != *hook.original))
        {
#ifdef SAP_BENCHMARK
            const auto code = world_packets::device_route::Region(*hook.slot, 1, true);
            const auto prior = world_packets::device_route::Region(*hook.original, 1, true);
            char line[80]{};
            sprintf_s(line, "packet_observer_conflict_%u_same_owner_%u", i, unsigned(code == prior));
            sap_benchmark::BootMarker(line);
#endif
            return false;
        }
    }
    if (*gpuHooks[18].slot != gpuHooks[18].detour || *gpuHooks[19].slot != gpuHooks[19].detour)
        missedBufferCreation.store(true, std::memory_order_relaxed);
    AcquireSRWLockExclusive(&tracker.lock);
    for (auto& pass : tracker.passes)
        ++pass.changes;
    ReleaseSRWLockExclusive(&tracker.lock);
    for (unsigned i = 0; i < installedGpuHooks; ++i)
    {
        const auto& hook = gpuHooks[i];
        if (deviceSlot(hook) && *hook.slot != hook.detour &&
            InterlockedCompareExchangePointer(hook.slot, hook.detour, *hook.original) != *hook.original)
            return false;
    }
    return DeviceHooksIntact(device);
}

bool DeviceHooksIntact(IDirect3DDevice9* device) noexcept
{
    return gpuInstalled && device == observedDevice && Methods(device) + 16 == gpuHooks[0].slot &&
           std::all_of(gpuHooks.begin(), gpuHooks.begin() + installedGpuHooks,
                       [](const auto& hook) { return *hook.slot == hook.detour; });
}

bool CanWatch(IDirect3DTexture9* texture, IDirect3DVertexBuffer9* vertices, IDirect3DVertexBuffer9* secondStream,
              IDirect3DIndexBuffer9* indices) noexcept
{
    const auto watched = [](IDirect3DVertexBuffer9* buffer) {
        auto** slot = Methods(buffer) + 11;
        return slot == gpuHooks[14].slot || (installedGpuHooks == gpuHooks.size() && slot == gpuHooks[22].slot);
    };
    return gpuInstalled && vertices && indices && (!texture || Methods(texture) + 19 == gpuHooks[7].slot) &&
           watched(vertices) && (!secondStream || watched(secondStream)) &&
           Methods(indices) + 11 == gpuHooks[16].slot;
}
} // namespace world_layer::assets
