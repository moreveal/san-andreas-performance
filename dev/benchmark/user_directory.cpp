#include "user_directory.h"
#include "boot_marker.h"
#include "world_packets/device_route.h"

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <cwchar>

namespace
{
// InitUserDirectories and the three buffers are identified in gta-reversed
// FileMgr.cpp. Fingerprints are from the selected on-disk GTA 1.0 US image.
constexpr std::uintptr_t kImageBase = 0x400000;
constexpr std::uintptr_t kInit = 0x744FB0;
constexpr std::uintptr_t kInitThunk = 0x406807;
constexpr std::uintptr_t kTracks = 0xC92168;
constexpr std::uintptr_t kGallery = 0xC92268;
constexpr std::uintptr_t kUser = 0xC92368;
constexpr std::size_t kPathSize = 256;
bool redirected{};

bool Matches(std::uintptr_t address, std::size_t length, std::uint64_t expected) noexcept
{
    const auto* code = reinterpret_cast<const unsigned char*>(address);
    if (world_packets::device_route::Region(code, length, true) != reinterpret_cast<void*>(kImageBase))
        return false;
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t i = 0; i < length; ++i)
        hash = (hash ^ code[i]) * 1099511628211ull;
    return hash == expected;
}

bool EmptyNativeDirectory(std::uintptr_t address) noexcept
{
    const auto* bytes = reinterpret_cast<const char*>(address);
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(bytes, &info, sizeof(info)) != sizeof(info) ||
        world_packets::device_route::CheckedRegion(info, bytes, kPathSize, false) != reinterpret_cast<void*>(kImageBase) ||
        (info.Protect != PAGE_READWRITE && info.Protect != PAGE_WRITECOPY &&
         info.Protect != PAGE_EXECUTE_READWRITE && info.Protect != PAGE_EXECUTE_WRITECOPY))
        return false;
    return bytes[0] == '\0';
}

bool PlainDirectory(const wchar_t* path) noexcept
{
    const auto attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool PlainParents(wchar_t* path) noexcept
{
    // All components must be real local directories, not junctions/symlinks.
    for (wchar_t* separator = path + 3; *separator; ++separator)
    {
        if (*separator == L'\\')
        {
            *separator = 0;
            const bool valid = PlainDirectory(path);
            *separator = L'\\';
            if (!valid)
                return false;
        }
    }
    return PlainDirectory(path);
}

bool ConvertPath(const wchar_t* path, char (&output)[kPathSize]) noexcept
{
    // Original GTA uses narrow Win32 APIs. Refuse paths that cannot be
    // represented identically without relying on process codepage changes.
    const auto length = std::wcslen(path);
    if (!length || length >= kPathSize)
        return false;
    for (std::size_t i = 0; i < length; ++i)
    {
        if (path[i] < 32 || path[i] > 126)
            return false;
        output[i] = static_cast<char>(path[i]);
    }
    output[length] = 0;
    return true;
}

bool CreateChild(const wchar_t* path, const wchar_t* name, char (&output)[kPathSize]) noexcept
{
    wchar_t child[MAX_PATH]{};
    if (swprintf_s(child, L"%ls\\%ls", path, name) < 0 || !ConvertPath(child, output))
        return false;
    if (!CreateDirectoryW(child, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    return PlainDirectory(child);
}

char* __cdecl RedirectedDirectory() noexcept
{
    return reinterpret_cast<char*>(kUser);
}
}

namespace sap_benchmark
{
bool PrepareUserDirectory() noexcept
{
    wchar_t requested[MAX_PATH]{};
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_USER_DIR", requested, MAX_PATH);
    if (!length && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        return true;
    if (!length || length >= MAX_PATH || requested[1] != L':' || requested[2] != L'\\')
    {
        BootMarker("user_directory_invalid_path");
        return false;
    }
    wchar_t path[MAX_PATH]{}, executable[MAX_PATH]{};
    const auto normalized = GetFullPathNameW(requested, MAX_PATH, path, nullptr);
    const auto executableLength = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!normalized || normalized >= MAX_PATH || !executableLength || executableLength >= MAX_PATH)
    {
        BootMarker("user_directory_invalid_path");
        return false;
    }
    auto* filename = std::wcsrchr(executable, L'\\');
    if (!filename || _wcsicmp(filename + 1, L"gta_sa.exe"))
    {
        BootMarker("user_directory_invalid_executable");
        return false;
    }
    *filename = 0;
    const auto fixtureLength = std::wcslen(executable);
    wchar_t marker[MAX_PATH]{};
    if (swprintf_s(marker, L"%ls\\.sapbench-fixture.json", executable) < 0)
    {
        BootMarker("user_directory_not_fixture_child");
        return false;
    }
    const auto markerAttributes = GetFileAttributesW(marker);
    if (_wcsnicmp(executable, path, fixtureLength) || path[fixtureLength] != L'\\' ||
        !path[fixtureLength + 1] || std::wcschr(path + fixtureLength + 1, L'\\') || !PlainParents(path) ||
        markerAttributes == INVALID_FILE_ATTRIBUTES || (markerAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
    {
        BootMarker("user_directory_not_fixture_child");
        return false;
    }
    if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != kImageBase)
    {
        BootMarker("user_directory_native_image_failed");
        return false;
    }
    if (!Matches(kInit, 0x1F1, 0x8F7D5172EF67639Bull) || !Matches(kInitThunk, 0x17, 0xE9548D60ED535540ull))
    {
        BootMarker("user_directory_native_code_failed");
        return false;
    }
    if (!EmptyNativeDirectory(kUser) || !EmptyNativeDirectory(kGallery) || !EmptyNativeDirectory(kTracks))
    {
        BootMarker("user_directory_native_buffers_failed");
        return false;
    }
    char user[kPathSize]{}, gallery[kPathSize]{}, tracks[kPathSize]{};
    if (!ConvertPath(path, user) || !CreateChild(path, L"Gallery", gallery) || !CreateChild(path, L"User Tracks", tracks))
    {
        BootMarker("user_directory_create_failed");
        return false;
    }
    auto* const entry = reinterpret_cast<unsigned char*>(kInit);
    DWORD protection{};
    if (!VirtualProtect(entry, 5, PAGE_EXECUTE_READWRITE, &protection))
    {
        BootMarker("user_directory_hook_failed");
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(kUser), user, sizeof(user));
    std::memcpy(reinterpret_cast<void*>(kGallery), gallery, sizeof(gallery));
    std::memcpy(reinterpret_cast<void*>(kTracks), tracks, sizeof(tracks));
    const auto relative = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&RedirectedDirectory) - kInit - 5);
    entry[0] = 0xE9;
    std::memcpy(entry + 1, &relative, sizeof(relative));
    const bool flushed = FlushInstructionCache(GetCurrentProcess(), entry, 5) != FALSE;
    DWORD old{};
    const bool restored = VirtualProtect(entry, 5, protection, &old) != FALSE;
    if (!flushed || !restored)
    {
        BootMarker("user_directory_hook_failed");
        return false;
    }
    redirected = true;
    BootMarker("user_directory_redirected");
    return true;
}

bool UserDirectoryRedirected() noexcept { return redirected; }
}

extern "C" __declspec(dllexport) BOOL __cdecl SapBenchUserDirectorySupported() noexcept
{
    return TRUE;
}
