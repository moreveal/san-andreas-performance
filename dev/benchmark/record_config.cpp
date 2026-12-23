#include "record_config.h"
#include "boot_marker.h"

#include <windows.h>
#include <cwchar>

namespace sap_benchmark
{
namespace
{
bool ReadOutput(const wchar_t* config, const wchar_t* key, wchar_t (&value)[MAX_PATH]) noexcept
{
    const auto length = GetPrivateProfileStringW(L"Recording", key, L"", value, MAX_PATH, config);
    if (!length || length >= MAX_PATH - 6 || value[1] != L':' ||
        (value[2] != L'/' && value[2] != static_cast<wchar_t>(92)))
        return false;
    return GetFileAttributesW(value) == INVALID_FILE_ATTRIBUTES;
}
}

void LoadLiveRecordConfig() noexcept
{
    if (GetEnvironmentVariableW(L"SAP_BENCHMARK_NATIVE_TAPE", nullptr, 0) ||
        GetEnvironmentVariableW(L"SAP_BENCHMARK_REPLAY_NATIVE_TAPE", nullptr, 0) ||
        GetEnvironmentVariableW(L"SAP_BENCHMARK_TRUSTED_OFFLINE", nullptr, 0))
        return;
    wchar_t config[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, config, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return;
    auto* leaf = std::wcsrchr(config, static_cast<wchar_t>(92));
    if (!leaf || _wcsicmp(leaf + 1, L"gta_sa.exe"))
        return;
    ++leaf;
    if (wcscpy_s(leaf, static_cast<std::size_t>(config + MAX_PATH - leaf), L"SAPBenchRecord.ini") ||
        GetFileAttributesW(config) == INVALID_FILE_ATTRIBUTES)
        return;
    wchar_t native[MAX_PATH]{}, semantic[MAX_PATH]{}, checkpoints[MAX_PATH]{};
    if (!ReadOutput(config, L"NativeTape", native) || !ReadOutput(config, L"SemanticTape", semantic) ||
        !ReadOutput(config, L"Checkpoints", checkpoints) || !_wcsicmp(native, semantic) ||
        !_wcsicmp(native, checkpoints) || !_wcsicmp(semantic, checkpoints))
    {
        BootMarker("record_config_invalid_or_used");
        return;
    }
    const auto duration = GetPrivateProfileIntW(L"Recording", L"Seconds", 600, config);
    if (duration < 1 || duration > 600)
        return;
    wchar_t seconds[16]{};
    swprintf_s(seconds, L"%lu", static_cast<unsigned long>(duration));
    SetEnvironmentVariableW(L"SAP_BENCHMARK_NATIVE_TAPE", native);
    SetEnvironmentVariableW(L"SAP_BENCHMARK_SEMANTIC_TAPE", semantic);
    SetEnvironmentVariableW(L"SAP_BENCHMARK_CHECKPOINTS", checkpoints);
    SetEnvironmentVariableW(L"SAP_BENCHMARK_SECONDS", seconds);
    wchar_t bootLog[MAX_PATH]{};
    if (swprintf_s(bootLog, L"%ls.boot.log", native) >= 0)
        SetEnvironmentVariableW(L"SAP_BENCHMARK_BOOT_LOG", bootLog);
    BootMarker("live_record_configuration");
}
}
