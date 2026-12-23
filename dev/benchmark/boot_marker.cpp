#include "boot_marker.h"

#include <windows.h>
#include <cstring>

namespace sap_benchmark
{
void BootMarker(const char* stage) noexcept
{
    wchar_t path[MAX_PATH]{};
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_BOOT_LOG", path, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return;
    const auto file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    DWORD written{};
    WriteFile(file, stage, static_cast<DWORD>(std::strlen(stage)), &written, nullptr);
    WriteFile(file, "\n", 1, &written, nullptr);
    CloseHandle(file);
}
}
