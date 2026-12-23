#include "runtime_inventory.h"
#include "boot_marker.h"

#include <windows.h>
#include <tlhelp32.h>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>

namespace
{
HANDLE output = INVALID_HANDLE_VALUE;
bool started{}, finished{};
SRWLOCK lock = SRWLOCK_INIT;

bool OpenOutput() noexcept
{
    wchar_t path[MAX_PATH]{};
    auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_RUNTIME_INVENTORY", path, MAX_PATH);
    if (!length)
    {
        wchar_t checkpoint[MAX_PATH]{};
        length = GetEnvironmentVariableW(L"SAP_BENCHMARK_CHECKPOINTS", checkpoint, MAX_PATH);
        if (!length || length >= MAX_PATH || swprintf_s(path, L"%ls.runtime.jsonl", checkpoint) < 0)
            return false;
        length = static_cast<DWORD>(std::wcslen(path));
    }
    if (length >= MAX_PATH || length < 3 || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/'))
        return false;
    output = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    return output != INVALID_HANDLE_VALUE;
}

std::string Utf8(const wchar_t* text)
{
    const auto length = static_cast<int>(std::wcslen(text));
    if (!length)
        return {};
    const auto count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, length, nullptr, 0, nullptr, nullptr);
    if (!count)
        return {};
    std::string result(static_cast<std::size_t>(count), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, length, result.data(), count, nullptr, nullptr) != count)
        return {};
    return result;
}

void Quote(std::string& result, const wchar_t* text)
{
    result += '"';
    for (const unsigned char byte : Utf8(text))
    {
        if (byte == '\\' || byte == '"')
            result += '\\';
        if (byte < 0x20)
        {
            constexpr char digits[] = "0123456789abcdef";
            result += "\\u00";
            result += digits[byte >> 4];
            result += digits[byte & 15];
        }
        else
        {
            result += static_cast<char>(byte);
        }
    }
    result += '"';
}

const wchar_t* Relative(const wchar_t* path, const wchar_t* root) noexcept
{
    const auto size = std::wcslen(root);
    return size && !_wcsnicmp(path, root, size) && (path[size] == L'\\' || path[size] == L'/') ? path + size + 1 : nullptr;
}

bool IsRendererCandidate(const wchar_t* name) noexcept
{
    return !_wcsicmp(name, L"d3d9.dll") || !_wcsicmp(name, L"dxgi.dll") ||
           !_wcsicmp(name, L"vulkan-1.dll");
}

std::uint64_t ExternalPathKey(const wchar_t* path) noexcept
{
    wchar_t normalized[MAX_PATH]{};
    if (wcscpy_s(normalized, path))
        return 0;
    CharLowerBuffW(normalized, static_cast<DWORD>(std::wcslen(normalized)));
    std::uint64_t hash = 14695981039346656037ull;
    for (const wchar_t* item = normalized; *item; ++item)
        hash = (hash ^ static_cast<std::uint16_t>(*item)) * 1099511628211ull;
    return hash;
}

void AddModule(std::string& result, const MODULEENTRY32W& module, const wchar_t* root,
               const wchar_t* windows, HMODULE sap, const void* rendererOwner)
{
    result += "{\"name\":";
    Quote(result, module.szModule);
    const auto* path = Relative(module.szExePath, root);
    const char* location = "game";
    if (!path)
    {
        path = Relative(module.szExePath, windows);
        location = "windows";
    }
    if (!path)
    {
        path = module.szModule;
        location = "external";
    }
    result += ",\"location\":\"";
    result += location;
    result += "\",\"path\":";
    Quote(result, path);
    if (!std::strcmp(location, "external"))
        result += ",\"external_path_key\":\"" + std::to_string(ExternalPathKey(module.szExePath)) + '"';
    result += ",\"sap_module\":";
    result += module.hModule == sap ? "true" : "false";
    result += ",\"renderer_candidate\":";
    result += IsRendererCandidate(module.szModule) ? "true" : "false";
    result += ",\"renderer_code_owner\":";
    result += rendererOwner && rendererOwner == module.hModule ? "true" : "false";
    result += ",\"image_size\":" + std::to_string(module.modBaseSize);
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (GetFileAttributesExW(module.szExePath, GetFileExInfoStandard, &attributes))
    {
        const auto size = (static_cast<std::uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
        const auto changed = (static_cast<std::uint64_t>(attributes.ftLastWriteTime.dwHighDateTime) << 32) |
                             attributes.ftLastWriteTime.dwLowDateTime;
        result += ",\"file_size\":" + std::to_string(size);
        result += ",\"last_write_filetime\":\"" + std::to_string(changed) + '"';
    }
    else
    {
        result += ",\"file_size\":null,\"last_write_filetime\":null";
    }
    result += '}';
}

bool Record(sap_benchmark::InventoryStage stage, const void* rendererCode)
{
    wchar_t game[MAX_PATH]{}, windows[MAX_PATH]{};
    const auto gameLength = GetModuleFileNameW(nullptr, game, MAX_PATH);
    const auto windowsLength = GetWindowsDirectoryW(windows, MAX_PATH);
    if (!gameLength || gameLength >= MAX_PATH || !windowsLength || windowsLength >= MAX_PATH)
        return false;
    auto* filename = std::wcsrchr(game, L'\\');
    if (!filename)
        return false;
    *filename = 0;
    HMODULE sap{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&sap_benchmark::CaptureRuntimeInventory), &sap))
        return false;
    MEMORY_BASIC_INFORMATION rendererInfo{};
    const auto* rendererOwner = rendererCode &&
        VirtualQuery(rendererCode, &rendererInfo, sizeof(rendererInfo)) == sizeof(rendererInfo) &&
        rendererInfo.Type == MEM_IMAGE ? rendererInfo.AllocationBase : nullptr;
    HANDLE snapshot = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 3; ++attempt)
    {
        snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
        if (snapshot != INVALID_HANDLE_VALUE || GetLastError() != ERROR_BAD_LENGTH)
            break;
    }
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;
    std::string result;
    bool complete = false, sapSeen = false, rendererSeen = false;
    unsigned count{};
    try
    {
        result.reserve(32768);
        result = "{\"kind\":\"loaded_module_inventory\",\"schema_version\":1,\"stage\":\"";
        result += stage == sap_benchmark::InventoryStage::GameplayBegin ? "gameplay_begin" : "completion";
        result += "\",\"modules\":[";
        MODULEENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (Module32FirstW(snapshot, &entry))
        {
            do
            {
                if (count++)
                    result += ',';
                AddModule(result, entry, game, windows, sap, rendererOwner);
                sapSeen |= entry.hModule == sap;
                rendererSeen |= rendererOwner && entry.hModule == rendererOwner;
                entry.dwSize = sizeof(entry);
            } while (Module32NextW(snapshot, &entry));
            complete = GetLastError() == ERROR_NO_MORE_FILES;
        }
        result += "],\"module_count\":" + std::to_string(count);
        result += ",\"complete\":";
        result += complete ? "true" : "false";
        result += ",\"sap_module_seen\":";
        result += sapSeen ? "true" : "false";
        result += ",\"renderer_code_owner_seen\":";
        result += rendererSeen ? "true" : "false";
        result += "}\n";
    }
    catch (...)
    {
        CloseHandle(snapshot);
        return false;
    }
    CloseHandle(snapshot);
    DWORD written{};
    const bool saved = WriteFile(output, result.data(), static_cast<DWORD>(result.size()), &written, nullptr) &&
                       written == result.size() && FlushFileBuffers(output);
    return saved && complete && sapSeen;
}
}

namespace sap_benchmark
{
void CaptureRuntimeInventory(InventoryStage stage, const void* rendererCode) noexcept
{
    AcquireSRWLockExclusive(&lock);
    if (stage == InventoryStage::GameplayBegin && !started && !finished)
    {
        started = true;
        if (!OpenOutput() || !Record(stage, rendererCode))
            BootMarker("runtime_inventory_begin_failed");
        else
            BootMarker("runtime_inventory_begin_written");
    }
    else if (stage == InventoryStage::Completion && started && !finished)
    {
        finished = true;
        if (output == INVALID_HANDLE_VALUE || !Record(stage, rendererCode))
            BootMarker("runtime_inventory_completion_failed");
        else
            BootMarker("runtime_inventory_completion_written");
        if (output != INVALID_HANDLE_VALUE)
        {
            CloseHandle(output);
            output = INVALID_HANDLE_VALUE;
        }
    }
    ReleaseSRWLockExclusive(&lock);
}
}
