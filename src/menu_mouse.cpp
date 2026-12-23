#include "menu_mouse.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace menu_mouse
{
namespace
{
constexpr USHORT desktop = 1, mouse = 2;
HWND receiver{};
HHOOK observer{};
std::atomic<bool> listening{};
SRWLOCK motionLock = SRWLOCK_INIT;
LONG dx{}, dy{};
bool relative{};
Position pointer;
bool initialized{};

void Record(HRAWINPUT handle) noexcept
{
    RAWINPUT raw{};
    UINT bytes = sizeof(raw);
    if (!listening.load(std::memory_order_relaxed) ||
        GetRawInputData(handle, RID_INPUT, &raw, &bytes, sizeof(RAWINPUTHEADER)) == UINT(-1) ||
        raw.header.dwType != RIM_TYPEMOUSE || (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
        return;
    const auto& m = raw.data.mouse;
    if (!m.lLastX && !m.lLastY)
        return;
    AcquireSRWLockExclusive(&motionLock);
    dx += std::clamp(m.lLastX, -32768L, 32767L);
    dy += std::clamp(m.lLastY, -32768L, 32767L);
    relative = true;
    ReleaseSRWLockExclusive(&motionLock);
}

// Only observe removed mouse messages on the game's existing input thread.
// Never consume messages or replace another mod's Raw Input registration.
LRESULT CALLBACK Observe(int code, WPARAM action, LPARAM value)
{
    if (code == HC_ACTION && action == PM_REMOVE)
    {
        const auto* msg = reinterpret_cast<const MSG*>(value);
        if (msg->message == WM_INPUT && GET_RAWINPUT_CODE_WPARAM(msg->wParam) == RIM_INPUT)
            Record(reinterpret_cast<HRAWINPUT>(msg->lParam));
    }
    return CallNextHookEx(nullptr, code, action, value);
}

LRESULT CALLBACK Receive(HWND window, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_INPUT && GET_RAWINPUT_CODE_WPARAM(w) == RIM_INPUT)
        Record(reinterpret_cast<HRAWINPUT>(l));
    return DefWindowProcW(window, msg, w, l);
}

enum class Registration { None, Existing, Unknown };
Registration FindMouse(HWND& target)
{
    RAWINPUTDEVICE devices[64]{};
    UINT count = 64;
    const auto n = GetRegisteredRawInputDevices(devices, &count, sizeof(RAWINPUTDEVICE));
    if (n == UINT(-1))
        return Registration::Unknown;
    for (UINT i = 0; i < n; ++i)
    {
        const auto& d = devices[i];
        if (d.usUsagePage == desktop && (d.usUsage == mouse || d.usUsage == 0))
        {
            target = d.hwndTarget;
            return Registration::Existing;
        }
    }
    return Registration::None;
}
} // namespace

bool Start() noexcept
{
    Stop();
    initialized = false;
    AcquireSRWLockExclusive(&motionLock);
    dx = dy = 0;
    relative = false;
    ReleaseSRWLockExclusive(&motionLock);
    HWND target{};
    const auto registration = FindMouse(target);
    if (registration == Registration::Unknown)
        return false;
    if (registration == Registration::Existing)
    {
        DWORD process{};
        const DWORD thread = GetWindowThreadProcessId(target ? target : GetForegroundWindow(), &process);
        if (!thread || process != GetCurrentProcessId())
            return false;
        observer = SetWindowsHookExW(WH_GETMESSAGE, Observe, nullptr, thread);
        if (!observer)
            return false;
    }
    else
    {
        WNDCLASSW cls{};
        cls.lpfnWndProc = Receive;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"SanAndreasPerformance.MenuMouse";
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;
        receiver = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
        if (!receiver)
            return false;
        const RAWINPUTDEVICE device{desktop, mouse, 0, receiver};
        if (FindMouse(target) != Registration::None || !RegisterRawInputDevices(&device, 1, sizeof(device)))
        {
            DestroyWindow(receiver);
            receiver = nullptr;
            return false;
        }
    }
    listening.store(true);
    return true;
}

void Stop() noexcept
{
    listening.store(false);
    if (observer)
    {
        UnhookWindowsHookEx(observer);
        observer = nullptr;
    }
    if (receiver)
    {
        HWND target{};
        if (FindMouse(target) == Registration::Existing && target == receiver)
        {
            const RAWINPUTDEVICE remove{desktop, mouse, RIDEV_REMOVE, nullptr};
            RegisterRawInputDevices(&remove, 1, sizeof(remove));
        }
        DestroyWindow(receiver);
        receiver = nullptr;
    }
}

void Position::Advance(float mx, float my, float width, float height, float clientWidth, float clientHeight) noexcept
{
    if (width < 1 || height < 1 || clientWidth < 1 || clientHeight < 1)
        return;
    // One raw count per client pixel, with no camera speed, inversion or frame-time factor.
    x = std::clamp(x + mx * width / clientWidth, 0.f, width - 1);
    y = std::clamp(y + my * height / clientHeight, 0.f, height - 1);
}

Position Read(float width, float height, bool& drawCursor) noexcept
{
    const HWND window = GetForegroundWindow();
    RECT r{};
    if (!GetClientRect(window, &r) || r.right < 1 || r.bottom < 1)
        return pointer;
    const float cw = static_cast<float>(r.right), ch = static_cast<float>(r.bottom);
    CURSORINFO ci{sizeof(ci)};
    const bool visible = GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING);
    drawCursor = !visible;
    AcquireSRWLockExclusive(&motionLock);
    const LONG mx = dx, my = dy;
    const bool hasMotion = relative;
    dx = dy = 0;
    ReleaseSRWLockExclusive(&motionLock);
    if (!initialized)
    {
        pointer = {width / 2, height / 2};
        initialized = true;
    }
    if (visible || !hasMotion)
    {
        POINT p{};
        if (GetCursorPos(&p) && ScreenToClient(window, &p))
            pointer = {p.x * width / cw, p.y * height / ch};
    }
    else
        pointer.Advance(static_cast<float>(mx), static_cast<float>(my), width, height, cw, ch);
    return pointer;
}
} // namespace menu_mouse
