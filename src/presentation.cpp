#include "features.h"
#include "menu.h"
#include "profile.h"
#include "presentation.h"
#include "world_assets.h"
#ifdef SAP_PROFILE
#include "world_packets.h"
#endif
#include "world_packets/buffer_capture.h"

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
    if (!queue.showing || !performance::IsEnabled() || !features::Allowed(features::Present) || source || destination || window || dirty || queue.waiting ||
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
    const auto showing = queue.showing;
    queue.showing = true;
    const bool nested = world_layer::assets::presenting;
    world_layer::assets::presenting = true;
    BOOL result;
    {
        SAP_TIME(NativeShow);
        result = hook.get_trampoline()(raster, display, flags);
    }
    world_layer::assets::presenting = nested;
    queue.showing = showing;
    if (result && !showing)
        sap_menu::GameFrameShown();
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


void SetCreateFlags(const kthook::kthook_naked& hook)
{
    auto& settings = Game<D3DPRESENT_PARAMETERS>(kParameters);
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
    }
    catch (...)
    {
    }
}

} // namespace presentation
