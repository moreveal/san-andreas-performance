#include "performance_mode.h"

#include <windows.h>
#include <cstdint>
#include <cstring>

#include "audio_runtime.h"
#include "presentation.h"

namespace performance
{
alignas(4) volatile long enabled = 1;

void PollShortcut() noexcept
{
    static bool wasDown = false;
    static bool toggleRequested = false;
    const bool down = GetAsyncKeyState(VK_F11) < 0;
    const bool pressed = down && !wasDown;
    wasDown = down;
    if (pressed && GetAsyncKeyState(VK_CONTROL) < 0)
    {
        DWORD pid = 0;
        const HWND foreground = GetForegroundWindow();
        if (foreground && GetWindowThreadProcessId(foreground, &pid) && pid == GetCurrentProcessId())
            toggleRequested = !toggleRequested;
    }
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
} // namespace performance
