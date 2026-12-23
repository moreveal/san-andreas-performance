#include "game_window.h"
#include "boot_marker.h"
#include "user_directory.h"
#include "world_packets/device_route.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <cwchar>

namespace sap_benchmark
{
namespace
{
bool OwnWindow(HWND window) noexcept
{
    DWORD process{};
    return window && GetWindowThreadProcessId(window, &process) &&
           process == GetCurrentProcessId();
}

BOOL CALLBACK NoExistingWindow(HWND window, LPARAM) noexcept
{
    return !OwnWindow(window);
}

HWND WINAPI CreateHiddenWindow(DWORD extended, LPCSTR name, LPCSTR title, DWORD style,
                               int x, int y, int width, int height, HWND parent, HMENU menu,
                               HINSTANCE instance, LPVOID parameters) noexcept
{
    if (parent && !OwnWindow(parent))
        return nullptr;
    if (!(style & WS_CHILD))
    {
        style &= ~WS_VISIBLE;
        extended |= WS_EX_NOACTIVATE;
    }
    return CreateWindowExA(extended, name, title, style, x, y, width, height,
                           parent, menu, instance, parameters);
}

BOOL WINAPI KeepWindowHidden(HWND window, int) noexcept
{
    return OwnWindow(window) ? ShowWindow(window, SW_HIDE) : FALSE;
}

BOOL WINAPI PositionHiddenWindow(HWND window, HWND, int x, int y, int cx, int cy, UINT flags) noexcept
{
    if (!OwnWindow(window))
        return FALSE;
    flags &= ~SWP_SHOWWINDOW;
    flags |= SWP_HIDEWINDOW | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER;
    return SetWindowPos(window, nullptr, x, y, cx, cy, flags);
}

// The fixture must not change the active desktop's focus or input state.
BOOL WINAPI DenyForeground(HWND) noexcept { return FALSE; }
HWND WINAPI DenyFocus(HWND) noexcept { return nullptr; }
HWND WINAPI DenyCapture(HWND) noexcept { return nullptr; }
BOOL WINAPI DenyClip(const RECT*) noexcept { return FALSE; }
BOOL WINAPI DenyCursorPosition(int, int) noexcept { return FALSE; }

struct Slot
{
    const char* name;
    void* replacement;
    void** cell{};
    void* original{};
};

std::array<Slot, 8> slots{{
    {"CreateWindowExA", reinterpret_cast<void*>(&CreateHiddenWindow)},
    {"ShowWindow", reinterpret_cast<void*>(&KeepWindowHidden)},
    {"SetWindowPos", reinterpret_cast<void*>(&PositionHiddenWindow)},
    {"SetForegroundWindow", reinterpret_cast<void*>(&DenyForeground)},
    {"SetFocus", reinterpret_cast<void*>(&DenyFocus)},
    {"SetCapture", reinterpret_cast<void*>(&DenyCapture)},
    {"ClipCursor", reinterpret_cast<void*>(&DenyClip)},
    {"SetCursorPos", reinterpret_cast<void*>(&DenyCursorPosition)},
}};
bool prepared{};

const unsigned char* image{};
std::size_t imageSize{};

template<class T>
const T* ImageData(std::uint32_t rva) noexcept
{
    if (!rva || rva >= imageSize || sizeof(T) > imageSize - rva)
        return nullptr;
    const auto* address = reinterpret_cast<const T*>(image + rva);
    return world_packets::device_route::Region(address, sizeof(T)) == image ? address : nullptr;
}

bool ImageName(std::uint32_t rva, const char* expected) noexcept
{
    const auto size = std::strlen(expected) + 1;
    if (!rva || rva >= imageSize || size > imageSize - rva)
        return false;
    const auto* address = reinterpret_cast<const char*>(image + rva);
    return world_packets::device_route::Region(address, size) == image &&
           _strnicmp(address, expected, size) == 0;
}

bool FindGameImports() noexcept
{
    image = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (image != reinterpret_cast<const unsigned char*>(0x400000))
        return false;
    if (world_packets::device_route::Region(image, sizeof(IMAGE_DOS_HEADER)) != image)
        return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < sizeof(*dos) || dos->e_lfanew > 0x10000)
        return false;
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS32*>(image + dos->e_lfanew);
    if (world_packets::device_route::Region(pe, sizeof(*pe)) != image ||
        pe->Signature != IMAGE_NT_SIGNATURE || pe->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        pe->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
        pe->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT)
        return false;
    imageSize = pe->OptionalHeader.SizeOfImage;
    const auto directory = pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!directory.VirtualAddress || directory.VirtualAddress >= imageSize ||
        directory.Size > imageSize - directory.VirtualAddress)
        return false;
    const auto user32 = GetModuleHandleW(L"user32.dll");
    if (!user32)
        return false;

    bool foundUser = false, terminated = false;
    for (std::uint32_t offset = 0; offset + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= directory.Size;
         offset += sizeof(IMAGE_IMPORT_DESCRIPTOR))
    {
        const auto* descriptor = ImageData<IMAGE_IMPORT_DESCRIPTOR>(directory.VirtualAddress + offset);
        if (!descriptor)
            return false;
        if (!descriptor->Name)
        {
            terminated = true;
            break;
        }
        if (!ImageName(descriptor->Name, "USER32.dll"))
            continue;
        if (foundUser || !descriptor->OriginalFirstThunk || !descriptor->FirstThunk)
            return false;
        foundUser = true;
        bool thunkEnd = false;
        for (std::uint32_t index = 0; index < 512; ++index)
        {
            const auto displacement = index * sizeof(IMAGE_THUNK_DATA32);
            if (descriptor->OriginalFirstThunk >= imageSize ||
                displacement > imageSize - descriptor->OriginalFirstThunk ||
                descriptor->FirstThunk >= imageSize || displacement > imageSize - descriptor->FirstThunk)
                return false;
            const auto* names = ImageData<IMAGE_THUNK_DATA32>(descriptor->OriginalFirstThunk + displacement);
            const auto* cells = ImageData<IMAGE_THUNK_DATA32>(descriptor->FirstThunk + displacement);
            if (!names || !cells)
                return false;
            if (!names->u1.AddressOfData)
            {
                thunkEnd = true;
                break;
            }
            if (IMAGE_SNAP_BY_ORDINAL32(names->u1.Ordinal))
                continue;
            if (names->u1.AddressOfData > imageSize - sizeof(WORD))
                return false;
            const auto nameRva = names->u1.AddressOfData + sizeof(WORD);
            for (auto& slot : slots)
            {
                if (!ImageName(nameRva, slot.name))
                    continue;
                const auto expected = reinterpret_cast<void*>(GetProcAddress(user32, slot.name));
                if (!expected || slot.cell || cells->u1.Function != reinterpret_cast<std::uintptr_t>(expected))
                    return false;
                slot.original = expected;
                slot.cell = reinterpret_cast<void**>(const_cast<DWORD*>(&cells->u1.Function));
            }
        }
        if (!thunkEnd)
            return false;
    }
    if (!foundUser || !terminated)
        return false;
    for (const auto& slot : slots)
        if (!slot.cell)
            return false;
    return true;
}

bool ChangeSlot(const Slot& slot, void* expected, void* replacement) noexcept
{
    DWORD previous{};
    if (!VirtualProtect(slot.cell, sizeof(*slot.cell), PAGE_READWRITE, &previous))
        return false;
    const bool changed = InterlockedCompareExchangePointer(slot.cell, replacement, expected) == expected;
    DWORD unused{};
    const bool restored = VirtualProtect(slot.cell, sizeof(*slot.cell), previous, &unused) != FALSE;
    return changed && restored;
}
} // namespace

bool PrepareHiddenGameWindow() noexcept
{
    wchar_t mode[16]{};
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_WINDOW", mode, 16);
    if (!length || length >= 16 || std::wcscmp(mode, L"hidden"))
        return true;
    if (!UserDirectoryRedirected() || !EnumWindows(&NoExistingWindow, 0))
    {
        BootMarker("hidden_window_fixture_or_existing_window");
        return false;
    }
    if (!FindGameImports())
    {
        BootMarker("hidden_window_import_contract_failed");
        return false;
    }
    for (std::size_t i = 0; i < slots.size(); ++i)
    {
        const auto& slot = slots[i];
        if (!ChangeSlot(slot, slot.original, slot.replacement))
        {
            // Restore only entries still owned by this private fixture.
            for (std::size_t j = 0; j <= i; ++j)
            {
                const auto& installed = slots[j];
                if (*installed.cell == installed.replacement)
                    ChangeSlot(installed, installed.replacement, installed.original);
            }
            BootMarker("hidden_window_import_install_failed");
            return false;
        }
    }
    prepared = true;
    BootMarker("hidden_window_imports_ready");
    return true;
}

bool HiddenGameWindowPrepared() noexcept { return prepared; }
}

extern "C" __declspec(dllexport) BOOL __cdecl SapBenchHiddenWindowSupported() noexcept
{
    return TRUE;
}
