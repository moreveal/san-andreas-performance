#include "menu.h"
#include "performance_mode.h"

#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>

#include "audio_runtime.h"
#include "presentation.h"
#ifdef SAP_BENCHMARK
#include "benchmark_runtime.h"
#endif

namespace performance
{
alignas(4) volatile long enabled = 1;

namespace
{
std::atomic<bool> focused{false};
bool cacheHeadroom = true;

void CheckCacheHeadroom() noexcept
{
    static ULONGLONG nextCheck = 0;
    const auto now = GetTickCount64();
    if (now < nextCheck)
        return;
    nextCheck = now + 1000;
    MEMORYSTATUSEX memory{sizeof(memory)};
    if (GlobalMemoryStatusEx(&memory))
    {
        // Require extra headroom before rebuilding caches that we just released.
        const auto minimum = (cacheHeadroom ? 256ull : 384ull) * 1024 * 1024;
        cacheHeadroom = memory.ullAvailPhys >= minimum && memory.ullAvailVirtual >= minimum;
    }
}

void PollShortcut() noexcept
{
    static bool wasDown = false;
    const bool down = GetAsyncKeyState(VK_F12) < 0;
    if (!InForeground())
        sap_menu::open = false;
    else if (sap_menu::ready && down && !wasDown && GetAsyncKeyState(VK_CONTROL) < 0)
        sap_menu::open = !sap_menu::open;
    wasDown = down;
}

void ApplyModeRequest() noexcept
{
    if (sap_menu::toggleRequested && presentation::PrepareModeChange())
    {
        sap_menu::toggleRequested = false;
        const bool active = !IsEnabled();
        InterlockedExchange(&enabled, active ? 1 : 0);
        SetAudioPerformanceMode(active);
    }
}
} // namespace

bool InForeground() noexcept
{
#ifdef SAP_BENCHMARK
    // The development probe runs on a private desktop. Calculate the same
    // workload without changing the actual foreground window.
    if (sap_benchmark::Probe())
        return true;
#endif
    return focused.load(std::memory_order_relaxed);
}

bool HasCacheHeadroom() noexcept
{
    return cacheHeadroom;
}

void BeginFrame() noexcept
{
    static HWND lastWindow = nullptr;
    const auto window = GetForegroundWindow();
    if (window != lastWindow)
    {
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        focused.store(owner == GetCurrentProcessId(), std::memory_order_relaxed);
        lastWindow = window;
    }
#ifdef SAP_BENCHMARK
    if (!sap_benchmark::Probe())
#endif
    {
        PollShortcut();
        ApplyModeRequest();
        sap_menu::PollInput();
    }
#ifdef SAP_BENCHMARK
    else if (sap_benchmark::ReplayConfigured())
        ApplyModeRequest();
#endif
    CheckCacheHeadroom();

    using Clock = std::chrono::steady_clock;
    static Clock::time_point previous;
    if (InForeground() || !IsEnabled())
    {
        previous = {};
        return;
    }
    // Some window mods keep Idle running at full speed after Alt+Tab.
    constexpr auto frame = std::chrono::microseconds(16667);
    const auto now = Clock::now();
    const auto remaining = previous + frame - now;
    if (remaining > Clock::duration::zero())
        Sleep(static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count()));
    previous = Clock::now();
}
} // namespace performance
