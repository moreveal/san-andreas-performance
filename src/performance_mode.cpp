#include "performance_mode.h"

#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>

#include "audio_runtime.h"
#include "presentation.h"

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
    static bool toggleRequested = false;
    const bool down = GetAsyncKeyState(VK_F11) < 0;
    const bool pressed = down && !wasDown;
    wasDown = down;
    if (pressed && InForeground() && GetAsyncKeyState(VK_CONTROL) < 0)
        toggleRequested = !toggleRequested;
    if (!toggleRequested || !presentation::PrepareModeChange())
        return;

    toggleRequested = false;
    const bool active = !IsEnabled();
    InterlockedExchange(&enabled, active ? 1 : 0);
    SetAudioPerformanceMode(active);

    using AddMessage = void(__cdecl*)(const char*, unsigned, unsigned short, bool);
    constexpr std::uintptr_t address = 0x69F1E0;
    constexpr unsigned char prologue[]{0x81, 0xEC, 0x20, 0x03, 0x00, 0x00, 0x56, 0x8B};
    if (std::memcmp(reinterpret_cast<const void*>(address), prologue, sizeof(prologue)) == 0)
    {
        const char* message = active ? "~g~San Andreas Performance ON" : "~r~San Andreas Performance OFF";
        reinterpret_cast<AddMessage>(address)(message, 1700, 0, false);
    }
}
} // namespace

bool InForeground() noexcept
{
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
    PollShortcut();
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
