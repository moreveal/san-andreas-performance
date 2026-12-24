#include "features.h"
#include "menu.h"
#include "profile.h"
#include "presentation.h"
#include "world_assets.h"
#ifdef SAP_PROFILE
#include "world_packets.h"
#endif
#include "world_packets/buffer_capture.h"
#ifdef SAP_BENCHMARK
#include "benchmark_runtime.h"
#include "snapshot.h"
#include "boot_marker.h"
#include "frame_cost.h"
#include "user_directory.h"
#include "game_window.h"
#endif

#include "performance_mode.h"
#include "world_packets/device_route.h"

#include <d3d9.h>
#include <intrin.h>
#include <kthook/kthook.hpp>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>

namespace presentation
{
namespace
{
namespace route = world_packets::device_route;

constexpr std::uintptr_t kDevice = 0xC97C28;
constexpr std::uintptr_t kParameters = 0xC9C040;
constexpr std::uintptr_t kCreateDeviceFlags = 0x7F676B;
constexpr std::uintptr_t kShowRaster = 0x7F99B0;
constexpr std::uintptr_t kShutdown = 0x53C900;
constexpr std::uintptr_t kRestart = 0x53C550;
constexpr unsigned kPresent = 17;
constexpr unsigned kWarmupFrames = 180;

using PresentCall = HRESULT(WINAPI*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
using ShowHook = kthook::kthook_simple<BOOL(__cdecl*)(void*, int, char)>;
using LifecycleHook = kthook::kthook_simple<void(__cdecl*)()>;

template <class T>
T& Game(std::uintptr_t address) noexcept
{
    return *reinterpret_cast<T*>(address);
}

HMODULE SystemD3D9() noexcept
{
    const auto dll = GetModuleHandleW(L"d3d9.dll");
    if (!dll)
        return nullptr;
    wchar_t modulePath[MAX_PATH]{}, windowsPath[MAX_PATH]{};
    const auto moduleLength = GetModuleFileNameW(dll, modulePath, MAX_PATH);
    const auto windowsLength = GetWindowsDirectoryW(windowsPath, MAX_PATH);
    if (!moduleLength || moduleLength >= MAX_PATH || !windowsLength || windowsLength >= MAX_PATH ||
        _wcsnicmp(modulePath, windowsPath, windowsLength))
        return nullptr;
    const auto filePath = modulePath + windowsLength;
    return !_wcsicmp(filePath, L"\\System32\\d3d9.dll") || !_wcsicmp(filePath, L"\\SysWOW64\\d3d9.dll") ? dll : nullptr;
}

struct PresentQueue
{
    HANDLE command{}, finished{}, thread{};
    IDirect3DDevice9* device{};
    IDirect3DDevice9* gameDevice{};
    void** table{};
    HWND window{};
    std::atomic<DWORD> owner{};
    PresentCall native{};
    std::atomic<IDirect3DDevice9*> requested{nullptr};
    std::atomic<HRESULT> result{D3D_OK};
    bool pending = false;
    bool waiting = false;
    bool showing = false;
    bool lossReported = true;
    unsigned warmup = kWarmupFrames;
};

PresentQueue queue;
route::Route path;
HMODULE backendModule = nullptr;
std::uintptr_t backendStart = 0;
std::size_t backendSize = 0;
std::atomic<DWORD> creationThread{0};
bool driverHooked = false;
bool showInstalled = false;
std::array<void*, route::kDeviceMethods> original{};

DWORD WINAPI SubmitFrames(void*) noexcept
{
    while (WaitForSingleObject(queue.command, INFINITE) == WAIT_OBJECT_0)
    {
        auto* device = queue.requested.load(std::memory_order_acquire);
        const auto result = queue.native(device, nullptr, nullptr, nullptr, nullptr);
        queue.result.store(result, std::memory_order_release);
        SetEvent(queue.finished);
    }
    return 0;
}

void Drain() noexcept
{
    if (!queue.pending || queue.waiting)
        return;
    SAP_TIME(Wait);
    SAP_COUNT(WaitCalls);
    queue.waiting = true;
    for (;;)
    {
        const auto ready = MsgWaitForMultipleObjectsEx(1, &queue.finished, INFINITE, QS_SENDMESSAGE, 0);
        if (ready == WAIT_OBJECT_0)
            break;
        if (ready != WAIT_OBJECT_0 + 1)
        {
            WaitForSingleObject(queue.finished, INFINITE);
            break;
        }
        MSG message{};
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
    queue.pending = false;
    queue.waiting = false;
    const auto result = queue.result.load(std::memory_order_acquire);
    queue.lossReported = SUCCEEDED(result);
    if (FAILED(result))
        queue.warmup = kWarmupFrames;
}

bool Foreground() noexcept
{
#ifdef SAP_BENCHMARK
    if (sap_benchmark::Probe())
        return queue.window && !IsIconic(queue.window);
#endif
    DWORD owner{};
    GetWindowThreadProcessId(GetForegroundWindow(), &owner);
    return owner == GetCurrentProcessId() && queue.window && !IsIconic(queue.window);
}

HRESULT WINAPI Present(IDirect3DDevice9* device, const RECT* source, const RECT* destination, HWND window,
                       const RGNDATA* dirty) noexcept
{
    if (GetCurrentThreadId() != queue.owner.load(std::memory_order_relaxed) || device != queue.device)
        return queue.native(device, source, destination, window, dirty);
    Drain();
    if (!queue.lossReported)
    {
        queue.lossReported = true;
        return queue.result.load(std::memory_order_acquire);
    }
    if (!queue.showing || !performance::IsEnabled() || source || destination || window || dirty || queue.waiting ||
        !Foreground() || queue.warmup)
    {
        const auto result = queue.native(device, source, destination, window, dirty);
        if (queue.warmup)
            queue.warmup = SUCCEEDED(result) ? queue.warmup - 1 : kWarmupFrames;
        return result;
    }

    ResetEvent(queue.finished);
    queue.requested.store(device, std::memory_order_release);
    queue.pending = true;
    if (!SetEvent(queue.command))
    {
        queue.pending = false;
        return queue.native(device, source, destination, window, dirty);
    }
#ifdef SAP_BENCHMARK
    if (features::Get(features::Present) != features::Used)
        sap_benchmark::BootMarker("present_queued");
#endif
    features::UsedOnce(features::Present);
    return D3D_OK;
}

template <unsigned Slot, class Result, class... Args>
Result WINAPI Barrier(IDirect3DDevice9* device, Args... args)
{
    const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const bool driverCall = caller - backendStart < backendSize;
    const bool onRenderThread = GetCurrentThreadId() == queue.owner.load(std::memory_order_relaxed);
    // Native methods also use the table internally with the device lock held.
    const bool externalCall = onRenderThread && device == queue.device && !driverCall;
    if (externalCall)
    {
        Drain();
        if constexpr (Slot == 16)
        {
            queue.warmup = kWarmupFrames;
            queue.lossReported = true;
        }
    }
    using Call = Result(WINAPI*)(IDirect3DDevice9*, Args...);
    const auto result = reinterpret_cast<Call>(original[Slot])(device, args...);
    if constexpr (Slot == 16 || Slot == 2)
    {
        // Recheck the actual swap chain after Reset. The new mode may be fullscreen
        // or may have replaced the output window even though the device survived.
        if (externalCall && device == queue.device && (Slot == 16 || !result))
        {
            queue.device = nullptr;
            queue.window = nullptr;
        }
    }
    return result;
}

struct SlotHook
{
    unsigned index;
    void* hook;
};

template <unsigned Index, auto Hook>
SlotHook Replaces() noexcept
{
    return {Index, reinterpret_cast<void*>(Hook)};
}

const std::array barriers{
    Replaces<2, &Barrier<2, ULONG>>(),
    Replaces<3, &Barrier<3, HRESULT>>(),
    Replaces<16, &Barrier<16, HRESULT, D3DPRESENT_PARAMETERS*>>(),
    Replaces<18, &Barrier<18, HRESULT, UINT, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9**>>(),
    Replaces<30, &Barrier<30, HRESULT, IDirect3DSurface9*, const RECT*, IDirect3DSurface9*, const POINT*>>(),
    Replaces<32, &Barrier<32, HRESULT, IDirect3DSurface9*, IDirect3DSurface9*>>(),
    Replaces<33, &Barrier<33, HRESULT, UINT, IDirect3DSurface9*>>(),
    Replaces<34, &Barrier<34, HRESULT, IDirect3DSurface9*, const RECT*, IDirect3DSurface9*, const RECT*,
                          D3DTEXTUREFILTERTYPE>>(),
    Replaces<35, &Barrier<35, HRESULT, IDirect3DSurface9*, const RECT*, D3DCOLOR>>(),
    Replaces<37, &Barrier<37, HRESULT, DWORD, IDirect3DSurface9*>>(),
    Replaces<41, &Barrier<41, HRESULT>>(),
    Replaces<43, &Barrier<43, HRESULT, DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD>>(),
};

bool BarriersIntact(void** table) noexcept
{
    // A later resource observer can wrap our barrier. Verify both links.
    return table && std::all_of(barriers.begin(), barriers.end(), [table](const SlotHook& slot) {
        return table[slot.index] == slot.hook ||
               world_layer::assets::ChainsDeviceHook(table + slot.index, slot.hook);
    });
}

bool InstallBarriers(void** table, HMODULE driver) noexcept
{
    if (BarriersIntact(table))
        return true;
    route::Regions memory;
    for (const auto& slot : barriers)
    {
        const auto* current = table[slot.index];
        if (current != slot.hook &&
            (memory.Find(current, 1, true) != driver || (original[slot.index] && current != original[slot.index])))
            return false;
    }

    DWORD protection{};
    if (!VirtualProtect(table, route::kDeviceMethods * sizeof(void*), PAGE_READWRITE, &protection))
        return false;
    for (const auto& slot : barriers)
    {
        auto** address = table + slot.index;
        if (*address != slot.hook)
        {
            original[slot.index] = *address;
            InterlockedExchangePointer(address, slot.hook);
        }
    }
    DWORD unused{};
    VirtualProtect(table, route::kDeviceMethods * sizeof(void*), protection, &unused);
    return true;
}

bool HookPresent(std::uintptr_t entry) noexcept
{
    // The Windows hotpatch prologue lets an in-flight native call finish
    // while a single aligned write publishes the new route for later calls.
    constexpr unsigned char padding[]{0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x8B, 0xFF};
    auto* jump = reinterpret_cast<unsigned char*>(entry - 5);
    if ((entry & 1) || route::Region(jump, sizeof(padding), true) != backendModule ||
        std::memcmp(jump, padding, sizeof(padding)))
        return false;
    DWORD protection{};
    if (!VirtualProtect(jump, sizeof(padding), PAGE_EXECUTE_READWRITE, &protection))
        return false;
    queue.native = reinterpret_cast<PresentCall>(entry + 2);
    jump[0] = 0xE9;
    const auto displacement = reinterpret_cast<std::uintptr_t>(&Present) - entry;
    std::memcpy(jump + 1, &displacement, sizeof(displacement));
    FlushInstructionCache(GetCurrentProcess(), jump, 5);
    InterlockedExchange16(reinterpret_cast<volatile SHORT*>(entry), static_cast<SHORT>(0xF9EB));
    FlushInstructionCache(GetCurrentProcess(), jump, sizeof(padding));
    DWORD unused{};
    VirtualProtect(jump, sizeof(padding), protection, &unused);
    return true;
}

bool StartQueue() noexcept
{
    queue.command = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    queue.finished = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    if (queue.command && queue.finished)
        queue.thread = CreateThread(nullptr, 0, &SubmitFrames, nullptr, 0, nullptr);
    if (queue.thread)
        return true;
    if (queue.command)
        CloseHandle(queue.command);
    if (queue.finished)
        CloseHandle(queue.finished);
    queue.command = queue.finished = nullptr;
    return false;
}

bool ReadWindow(IDirect3DDevice9& device, HWND& window) noexcept
{
    D3DDEVICE_CREATION_PARAMETERS creation{};
    if (FAILED(device.GetCreationParameters(&creation)) || !(creation.BehaviorFlags & D3DCREATE_MULTITHREADED))
        return false;
    IDirect3DSwapChain9* chain = nullptr;
    if (FAILED(device.GetSwapChain(0, &chain)) || !chain)
        return false;
    D3DPRESENT_PARAMETERS settings{};
    const auto result = chain->GetPresentParameters(&settings);
    chain->Release();
    if (FAILED(result) || !settings.Windowed || settings.SwapEffect != D3DSWAPEFFECT_DISCARD)
        return false;
    window = settings.hDeviceWindow ? settings.hDeviceWindow : creation.hFocusWindow;
    DWORD windowProcess{};
    GetWindowThreadProcessId(window, &windowProcess);
    return window && windowProcess == GetCurrentProcessId();
}

void BindDevice(IDirect3DDevice9* game) noexcept
{
    if (!backendModule || !game)
        return;
    auto* device = path.Resolve(game);
    route::Regions regions;
    auto** table = route::Methods(device, &regions);
    if (!table || regions.Find(table[kPresent], 1, true) != backendModule || !path.CallbacksIdle(regions))
        return;
    HWND window{};
    if (!ReadWindow(*device, window))
        return;
    if (!InstallBarriers(table, backendModule))
        return;
    if (!queue.thread && !StartQueue())
        return;
    if (!driverHooked)
        driverHooked = HookPresent(reinterpret_cast<std::uintptr_t>(table[kPresent]));
    if (!driverHooked)
        return;
    queue.device = device;
    features::Set(features::Present);
    queue.gameDevice = game;
    queue.table = table;
    queue.window = window;
    queue.warmup = kWarmupFrames;
    queue.owner.store(GetCurrentThreadId(), std::memory_order_relaxed);
}

#ifdef SAP_BENCHMARK
// Check immediately before presentation. Querying the backbuffer at the next
// frame boundary would drain an outstanding native Present and skew timings.
bool ReplaySurfaceMatches(IDirect3DDevice9* device, const D3DPRESENT_PARAMETERS& settings) noexcept
{
    IDirect3DSurface9* surface = nullptr;
    if (!device || FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &surface)) || !surface)
        return false;
    D3DSURFACE_DESC desc{};
    const auto described = surface->GetDesc(&desc);
    surface->Release();
    IDirect3DSwapChain9* chain = nullptr;
    if (FAILED(described) || FAILED(device->GetSwapChain(0, &chain)) || !chain)
        return false;
    D3DPRESENT_PARAMETERS actual{};
    const auto parameters = chain->GetPresentParameters(&actual);
    chain->Release();
    D3DVIEWPORT9 viewport{};
    const auto view = device->GetViewport(&viewport);
    D3DMATRIX matrices[2]{};
    static_assert(sizeof(matrices) == sizeof(sap_benchmark::cameraMatrices));
    if (FAILED(device->GetTransform(D3DTS_VIEW, matrices)) ||
        FAILED(device->GetTransform(D3DTS_PROJECTION, matrices + 1)))
        return false;
    std::memcpy(sap_benchmark::cameraMatrices, matrices, sizeof(matrices));
    return SUCCEEDED(parameters) && SUCCEEDED(view) &&
           !viewport.X && !viewport.Y && viewport.Width == desc.Width && viewport.Height == desc.Height &&
           desc.Width == sap_benchmark::replayWidth && desc.Height == sap_benchmark::replayHeight &&
           settings.BackBufferWidth == desc.Width && settings.BackBufferHeight == desc.Height &&
           desc.Format == D3DFMT_A8R8G8B8 && desc.MultiSampleType == D3DMULTISAMPLE_NONE &&
           actual.Windowed && actual.SwapEffect == D3DSWAPEFFECT_DISCARD && actual.BackBufferCount == 1 &&
           actual.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE;
}
#endif

BOOL ShowRaster(const ShowHook& hook, void* raster, int display, char flags) noexcept
{
    SAP_TIME(Show);
    SAP_COUNT(ShowCalls);
    if (GetCurrentThreadId() != creationThread.load(std::memory_order_relaxed))
        return hook.get_trampoline()(raster, display, flags);
    auto* device = Game<IDirect3DDevice9*>(kDevice);
    const auto& settings = Game<D3DPRESENT_PARAMETERS>(kParameters);
    if (queue.device)
    {
        route::Regions regions;
        if (device != queue.gameDevice || !settings.Windowed || !path.CallbacksIdle(regions) ||
            !route::BackendTableIntact(queue.device, queue.table, regions) || !BarriersIntact(queue.table))
        {
            Drain();
            queue.device = nullptr;
        }
    }
    // The opt-in recorder owns Present and three of the queue barriers.
    // Never let both installers compete for a repopulated device table.
#ifdef SAP_PROFILE
    const bool reserved = world_packets::Bound();
#else
    constexpr bool reserved = false;
#endif
    if (!queue.device && !reserved)
    {
        static unsigned retry = 0;
        if (retry)
            --retry;
        else
        {
            BindDevice(device);
            retry = queue.device ? 0 : kWarmupFrames;
        }
    }
    if (sap_menu::open)
    {
        Drain();
        sap_menu::Draw(device);
    }
#ifdef SAP_BENCHMARK
    const bool comparable = !sap_benchmark::ReplayConfigured() || ReplaySurfaceMatches(device, settings);
    static const bool rasterObserved = [] { sap_benchmark::BootMarker("show_raster"); return true; }();
    (void)rasterObserved;
    // GPU readback changes timings, so it is only available in a separate
    // diagnostic invocation with the benchmark observation mode inactive.
    if ((!sap_benchmark::Active() || sap_benchmark::ValidationOnly()) &&
        sap_benchmark::WantsSnapshot(Game<unsigned>(0xB7CB4C)))
    {
        Drain();
        sap_benchmark::CaptureSnapshot(device);
    }
#endif
#ifdef SAP_BENCHMARK
    if (sap_benchmark::Detailed()) sap_cost::Mark(sap_cost::Present);
#endif
    const auto showing = queue.showing;
    queue.showing = true;
    const bool nested = world_layer::assets::presenting;
    world_layer::assets::presenting = true;
    const auto result = hook.get_trampoline()(raster, display, flags);
    world_layer::assets::presenting = nested;
    queue.showing = showing;
#ifdef SAP_BENCHMARK
    if (sap_benchmark::Detailed()) sap_cost::Mark(sap_cost::Between);
#endif
    if (result && !showing)
        sap_menu::GameFrameShown();
#ifdef SAP_BENCHMARK
    sap_benchmark::ShowRaster(comparable && result != FALSE);
#endif
    return result;
}

void DrainBeforeShutdown(const LifecycleHook& hook)
{
    if (GetCurrentThreadId() == queue.owner.load(std::memory_order_relaxed))
    {
        Drain();
        queue.warmup = kWarmupFrames;
    }
    hook.get_trampoline()();
}

#ifdef SAP_BENCHMARK
using BenchmarkRasterInitHook = kthook::kthook_simple<bool(__cdecl*)()>;
HWND benchmarkWindow{};

bool ResizeFixtureClient(HWND window, LONG width, LONG height) noexcept
{
    RECT client{}, outer{};
    if (!GetClientRect(window, &client) || !GetWindowRect(window, &outer))
        return false;
    const LONG deltaX = width - (client.right - client.left);
    const LONG deltaY = height - (client.bottom - client.top);
    if (!deltaX && !deltaY)
        return true;
    if (!SetWindowPos(window, nullptr, 0, 0, outer.right - outer.left + deltaX, outer.bottom - outer.top + deltaY,
                      SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE) ||
        !GetClientRect(window, &client))
        return false;
    if (client.right - client.left == width && client.bottom - client.top == height)
        return true;
    // A work-area clamp may prevent a decorated full-sized window from
    // matching the native camera raster. This is a private fixture window.
    const auto style = static_cast<DWORD>(GetWindowLongW(window, GWL_STYLE));
    SetLastError(ERROR_SUCCESS);
    if (!SetWindowLongW(window, GWL_STYLE, static_cast<LONG>((style & ~(WS_CAPTION | WS_THICKFRAME)) | WS_POPUP)) &&
        GetLastError() != ERROR_SUCCESS)
        return false;
    return SetWindowPos(window, nullptr, 0, 0, width, height,
                        SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE | SWP_FRAMECHANGED) &&
           GetClientRect(window, &client) && client.right - client.left == width && client.bottom - client.top == height;
}

// Only the isolated replay uses this shot. Apply after game processing and
// before visibility, so culling, mirrors and the world use the same camera.
void InstallReplayCamera()
{
    char input[256]{};
    const auto size = GetEnvironmentVariableA("SAP_BENCHMARK_CAMERA", input, sizeof(input));
    if (!size || size >= sizeof(input))
        return;
    struct Vector { float x, y, z; };
    static Vector eye{}, forward{}, right{}, up{};
    Vector target{};
    if (sscanf_s(input, "%f %f %f %f %f %f", &eye.x, &eye.y, &eye.z, &target.x, &target.y, &target.z) != 6)
        return;
    const auto dx = target.x - eye.x, dy = target.y - eye.y, dz = target.z - eye.z;
    const auto xy = std::hypot(dx, dy), distance = std::hypot(xy, dz);
    if (!std::isfinite(distance) || xy < 0.01f || distance < 1.f)
        return;
    forward = {dx / distance, dy / distance, dz / distance};
    // RenderWare stores the camera's right axis with the opposite
    // handedness to the D3D view. Its orthonormalization derives at from right and up.
    right = {-dy / xy, dx / xy, 0.f};
    up = {-right.y * forward.z, right.x * forward.z, xy / distance};

    constexpr std::uintptr_t afterProcess = 0x53E986;
    constexpr unsigned char body[]{0xB9, 0x90, 0xBC, 0xB6, 0x00, 0xE8};
    constexpr unsigned char copy[]{0x83, 0xEC, 0x14, 0x56, 0x57, 0x8B, 0xF9};
    constexpr unsigned char derive[]{0x6A, 0xFF, 0x68, 0x78, 0xC7, 0x83, 0x00};
    if (std::memcmp(reinterpret_cast<void*>(afterProcess), body, sizeof(body)) ||
        std::memcmp(reinterpret_cast<void*>(0x50AFA0), copy, sizeof(copy)) ||
        std::memcmp(reinterpret_cast<void*>(0x5150E0), derive, sizeof(derive)))
        return;
    auto hook = std::make_unique<kthook::kthook_naked>(afterProcess, [](const kthook::kthook_naked&) {
        constexpr std::uintptr_t camera = 0xB6F028;
        if (!sap_benchmark::MeasuringReplay() || !Game<void*>(camera + 0x954))
            return;
        Game<Vector>(camera + 0x974) = right;
        Game<Vector>(camera + 0x984) = forward;
        Game<Vector>(camera + 0x994) = up;
        Game<Vector>(camera + 0x9A4) = eye;
        auto* self = reinterpret_cast<void*>(camera);
        reinterpret_cast<void(__thiscall*)(void*, bool)>(0x50AFA0)(self, true);
        reinterpret_cast<void(__thiscall*)(void*, bool, bool)>(0x5150E0)(self, false, false);
        static const bool applied = [] { sap_benchmark::BootMarker("fixed_camera_applied"); return true; }();
        (void)applied;
    }, false);
    if (hook->install())
        hook.release();
}

// Select the mode before psSelectDevice queries it. CameraSize later reads
// this same RenderWare mode and can otherwise undo a backbuffer-only resize.
void InstallReplayMode()
{
    if (!sap_benchmark::ReplayConfigured() || !sap_benchmark::UserDirectoryRedirected())
        return;
    InstallReplayCamera();
    constexpr std::uintptr_t select = 0x7462C5;
    constexpr unsigned char body[]{0x8B, 0x15, 0x20, 0x62, 0x8D, 0x00, 0x52, 0x8D, 0x44, 0x24, 0x18, 0x50, 0xE8};
    if (std::memcmp(reinterpret_cast<void*>(select), body, sizeof(body)))
        return;
    auto hook = std::make_unique<kthook::kthook_naked>(select, [](const kthook::kthook_naked&) {
        struct Mode { int width, height, depth, flags, refresh, format; };
        const int count = reinterpret_cast<int(__cdecl*)()>(0x7F2CC0)();
        const auto info = reinterpret_cast<Mode*(__cdecl*)(Mode*, int)>(0x7F2CF0);
        for (int i = 0; i < count && count <= 4096; ++i)
        {
            Mode mode{};
            if (info(&mode, i) && mode.width == sap_benchmark::replayWidth &&
                mode.height == sap_benchmark::replayHeight && mode.depth == 32 && (mode.flags & 1))
            {
                Game<int>(0x8D6220) = i;
                sap_benchmark::BootMarker("replay_renderware_mode_selected");
                return;
            }
        }
        sap_benchmark::BootMarker("replay_renderware_mode_missing");
    }, false);
    if (hook->install())
        hook.release();
}

void InstallBenchmarkRasterDiagnostic()
{
    constexpr std::uintptr_t init = 0x5BD600;
    constexpr unsigned char body[] = {0x83, 0xEC, 0x18, 0x53, 0x56, 0x57, 0xE8};
    if (!sap_benchmark::UserDirectoryRedirected() ||
        route::Region(reinterpret_cast<void*>(init), sizeof(body), true) != GetModuleHandleW(nullptr) ||
        std::memcmp(reinterpret_cast<void*>(init), body, sizeof(body)))
        return;
    auto callback = [](const BenchmarkRasterInitHook& hook) {
        char marker[128]{};
        std::snprintf(marker, sizeof(marker), "native_raster_init_dimensions_%lu_%lu",
                      Game<DWORD>(0xC17044), Game<DWORD>(0xC17048));
        sap_benchmark::BootMarker(marker);
        const auto device = Game<IDirect3DDevice9*>(kDevice);
        const auto& params = Game<D3DPRESENT_PARAMETERS>(kParameters);
        RECT client{};
        const auto window = params.hDeviceWindow ? params.hDeviceWindow : Game<HWND>(0x8E2428);
        if (window && window == benchmarkWindow && params.Windowed)
        {
            DWORD owner{}, foreground{};
            GetWindowThreadProcessId(window, &owner);
            GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
            if (owner == GetCurrentProcessId() && foreground != GetCurrentProcessId() &&
                ResizeFixtureClient(window, static_cast<LONG>(Game<DWORD>(0xC17044)),
                                    static_cast<LONG>(Game<DWORD>(0xC17048))))
                sap_benchmark::BootMarker("fixture_raster_client_sized");
        }
        GetClientRect(window, &client);
        std::snprintf(marker, sizeof(marker), "native_raster_client_dimensions_%ld_%ld",
                      client.right - client.left, client.bottom - client.top);
        sap_benchmark::BootMarker(marker);
        if (device)
        {
            IDirect3DSurface9* target{};
            D3DSURFACE_DESC description{};
            const auto back = device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &target);
            if (SUCCEEDED(back) && target)
            {
                target->GetDesc(&description);
                target->Release();
            }
            std::snprintf(marker, sizeof(marker), "native_raster_backbuffer_%08lX_%u_%u_%u",
                          static_cast<unsigned long>(back), description.Width, description.Height, description.Format);
            sap_benchmark::BootMarker(marker);
        }
        const auto result = hook.get_trampoline()();
        sap_benchmark::BootMarker(result ? "native_raster_init_ok" : "native_raster_init_failed");
        return result;
    };
    auto hook = std::make_unique<BenchmarkRasterInitHook>(init, callback, false);
    if (hook->install())
        hook.release();
}

void ConfigureBenchmarkWindow(D3DPRESENT_PARAMETERS& settings) noexcept
{
    wchar_t mode[16]{}, desktopName[128]{}, inputName[128]{};
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_MODE", mode, static_cast<DWORD>(std::size(mode)));
    if (!length || length >= std::size(mode) || !sap_benchmark::UserDirectoryRedirected())
        return;
    bool hidden = !std::wcscmp(mode, L"probe-hidden");
    if (std::wcscmp(mode, L"probe") && !hidden)
    {
        wchar_t windowMode[16]{};
        const auto count = GetEnvironmentVariableW(L"SAP_BENCHMARK_WINDOW", windowMode,
                                                     static_cast<DWORD>(std::size(windowMode)));
        if (std::wcscmp(mode, L"replay") || !count || count >= std::size(windowMode))
            return;
        hidden = !std::wcscmp(windowMode, L"hidden");
        if (!hidden && std::wcscmp(windowMode, L"private"))
            return;
    }
    if (!hidden)
    {
        const auto desktop = GetThreadDesktop(GetCurrentThreadId());
        if (!desktop || !GetUserObjectInformationW(desktop, UOI_NAME, desktopName, sizeof(desktopName), nullptr) ||
            std::wcsncmp(desktopName, L"SAPBench-", 9))
            return;
        const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
        if (!input)
            return;
        const bool separate = GetUserObjectInformationW(input, UOI_NAME, inputName, sizeof(inputName), nullptr) &&
                              _wcsicmp(desktopName, inputName);
        CloseDesktop(input);
        if (!separate)
            return;
    }
    else if (!sap_benchmark::HiddenGameWindowPrepared())
        return;
    const auto window = settings.hDeviceWindow ? settings.hDeviceWindow : Game<HWND>(0x8E2428);
    DWORD owner{}, foreground{};
    GetWindowThreadProcessId(window, &owner);
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
    if (!window || (hidden && IsWindowVisible(window)) || IsIconic(window) || owner != GetCurrentProcessId() ||
        foreground == GetCurrentProcessId())
        return;
    if (!std::wcscmp(mode, L"replay"))
    {
        settings.BackBufferWidth = Game<DWORD>(0xC17044) = sap_benchmark::replayWidth;
        settings.BackBufferHeight = Game<DWORD>(0xC17048) = sap_benchmark::replayHeight;
        settings.BackBufferFormat = D3DFMT_A8R8G8B8;
        settings.BackBufferCount = 1;
        settings.MultiSampleType = D3DMULTISAMPLE_NONE;
        settings.MultiSampleQuality = 0;
        settings.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        if (settings.Windowed && ResizeFixtureClient(window, settings.BackBufferWidth, settings.BackBufferHeight))
            benchmarkWindow = window;
    }
    if (!settings.Windowed)
    {
        // The private desktop cannot change the active display mode. Keep
        // the game's D3D9 device creation and backbuffer dimensions.
        RECT client{0, 0, static_cast<LONG>(settings.BackBufferWidth), static_cast<LONG>(settings.BackBufferHeight)};
        const auto style = static_cast<DWORD>(GetWindowLongW(window, GWL_STYLE));
        const auto extended = static_cast<DWORD>(GetWindowLongW(window, GWL_EXSTYLE));
        if (!AdjustWindowRectEx(&client, style, GetMenu(window) != nullptr, extended) ||
            !SetWindowPos(window, nullptr, 0, 0, client.right - client.left, client.bottom - client.top,
                          SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE))
        {
            sap_benchmark::BootMarker("private_window_resize_failed");
            return;
        }
        settings.Windowed = TRUE;
        settings.FullScreen_RefreshRateInHz = 0;
        benchmarkWindow = window;
        if (settings.BackBufferFormat == D3DFMT_A2R10G10B10)
        {
            // The selected installation's actual 32-bit GTA mode uses
            // A8R8G8B8. The fresh private Windows desktop may advertise a
            // 10-bit display format when no saved video settings exist.
            settings.BackBufferFormat = D3DFMT_A8R8G8B8;
            sap_benchmark::BootMarker("fixture_32bit_backbuffer_requested");
        }
        sap_benchmark::BootMarker(hidden ? "hidden_windowed_device_requested" : "private_windowed_device_requested");
    }
}
#endif

void SetCreateFlags(const kthook::kthook_naked& hook)
{
    auto& settings = Game<D3DPRESENT_PARAMETERS>(kParameters);
#ifdef SAP_BENCHMARK
    ConfigureBenchmarkWindow(settings);
    if (sap_benchmark::instrumentationOnly)
        return;
#endif
    if (!settings.Windowed || settings.SwapEffect != D3DSWAPEFFECT_DISCARD)
        return;
    backendModule = SystemD3D9();
    if (!backendModule)
        return;
    if (!showInstalled)
    {
        constexpr unsigned char show[] = {0xA1, 0x54, 0x7C, 0xC9, 0x00, 0x85, 0xC0, 0x74, 0x18};
        constexpr unsigned char shutdown[] = {0x56, 0x57, 0xB9, 0x40, 0x42, 0xBB, 0x00};
        constexpr unsigned char restart[] = {0x56, 0x57, 0x6A, 0x00, 0xE8};
        MODULEINFO info{};
        if (std::memcmp(reinterpret_cast<const void*>(kShowRaster), show, sizeof(show)) ||
            std::memcmp(reinterpret_cast<const void*>(kShutdown), shutdown, sizeof(shutdown)) ||
            std::memcmp(reinterpret_cast<const void*>(kRestart), restart, sizeof(restart)) ||
            !K32GetModuleInformation(GetCurrentProcess(), backendModule, &info, sizeof(info)))
            return;
        backendStart = reinterpret_cast<std::uintptr_t>(info.lpBaseOfDll);
        backendSize = info.SizeOfImage;
        try
        {
            auto present = std::make_unique<ShowHook>(kShowRaster, &ShowRaster, false);
            auto shutdownHook = std::make_unique<LifecycleHook>(kShutdown, &DrainBeforeShutdown, false);
            auto restartHook = std::make_unique<LifecycleHook>(kRestart, &DrainBeforeShutdown, false);
            if (!shutdownHook->install() || !restartHook->install() || !present->install())
                return;
            restartHook.release();
            shutdownHook.release();
            present.release();
            showInstalled = true;
        }
        catch (...)
        {
            return;
        }
    }
    creationThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    hook.get_context().eax |= D3DCREATE_MULTITHREADED;
}
} // namespace

// Use the same RenderWare boundary on other routes and fullscreen without enabling
// the system-D3D9 presentation queue or changing creation flags.
bool InstallMenu() noexcept
{
    if (showInstalled)
        return true;
    constexpr unsigned char show[] = {0xA1, 0x54, 0x7C, 0xC9, 0x00, 0x85, 0xC0, 0x74, 0x18};
    if (route::Region(reinterpret_cast<void*>(kShowRaster), sizeof(show), true) != GetModuleHandleW(nullptr) ||
        std::memcmp(reinterpret_cast<void*>(kShowRaster), show, sizeof(show)))
        return false;
    try
    {
        auto present = std::make_unique<ShowHook>(kShowRaster, &ShowRaster, false);
        if (!present->install())
            return false;
        present.release();
        backendModule = nullptr;
        showInstalled = true;
        creationThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
        return true;
    }
    catch (...) { return false; }
}

#ifdef SAP_PROFILE
bool YieldToRecorder(void** table) noexcept
{
    if (!queue.table)
        return true;
    if (table != queue.table || queue.showing || queue.waiting ||
        GetCurrentThreadId() != queue.owner.load(std::memory_order_relaxed))
        return false;
    Drain();
    if (!queue.lossReported)
        return false;
    for (const auto& barrier : barriers)
        if (table[barrier.index] != barrier.hook && table[barrier.index] != original[barrier.index])
            return false;
    DWORD previous{}, unused{};
    constexpr auto bytes = route::kDeviceMethods * sizeof(void*);
    if (!VirtualProtect(table, bytes, PAGE_READWRITE, &previous))
        return false;
    queue.device = nullptr;
    for (const auto& barrier : barriers)
        InterlockedCompareExchangePointer(table + barrier.index, original[barrier.index], barrier.hook);
    VirtualProtect(table, bytes, previous, &unused);
    queue.table = nullptr;
    features::Set(features::Present, features::Waiting);
    return true;
}
#endif

bool PrepareModeChange() noexcept
{
    const auto owner = queue.owner.load(std::memory_order_relaxed);
    if (!owner)
        return true;
    if (owner != GetCurrentThreadId() || queue.showing || queue.waiting)
        return false;
    if (queue.pending && WaitForSingleObject(queue.finished, 0) != WAIT_OBJECT_0)
        return false;
    Drain();
    return true;
}

void Install() noexcept
{
    const auto* game = reinterpret_cast<const void*>(0x400000);
    // Inspect the final arguments just before RenderWare pushes the creation flags.
    // The device is also checked again before threaded presentation is enabled.
    constexpr unsigned char create[]{
        0x68, 0x40, 0xC0, 0xC9, 0x00,                   // push &presentationParameters
        0x50,                                           // push eax (creation flags)
        0xA1, 0x1C, 0x7C, 0xC9, 0x00, 0x8B, 0x11, 0x50,
        0xA1, 0x28, 0x24, 0x8E, 0x00, 0x50,
        0xA1, 0x24, 0x7C, 0xC9, 0x00, 0x50, 0x51,
        0xFF, 0x52, 0x40                                // IDirect3D9::CreateDevice
    };
    const auto* factory = reinterpret_cast<const void*>(kCreateDeviceFlags - 5);
    if (route::Region(factory, sizeof(create), true) != game || std::memcmp(factory, create, sizeof(create)))
        return;
    try
    {
        auto flags = std::make_unique<kthook::kthook_naked>(kCreateDeviceFlags, &SetCreateFlags, false);
        if (flags->install())
            flags.release();
#ifdef SAP_BENCHMARK
        InstallReplayMode();
        InstallBenchmarkRasterDiagnostic();
#endif
    }
    catch (...)
    {
    }
}

} // namespace presentation
