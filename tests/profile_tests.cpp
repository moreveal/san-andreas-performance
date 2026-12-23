#include "profile.h"
#include "features.h"
#include <cstdio>
#include <cstring>
#include <cwchar>

int main()
{
    using namespace sap_profile;
    features::Set(features::Assets,features::Used);
    // A real worker writes two disjoint windows. The transition interval
    // and the background interval must not contribute to either row.
    for (int i = 0; i <= 256; ++i)
    {
        Begin(nullptr, true, true, 1920, 1080, 32, 4, 1);
        SAP_EVENT(Trial);
        SAP_COUNT(Ranges);
        SAP_COUNT(Early);
        const auto start = Now();
        while (Now() == start) YieldProcessor();
    }
    Begin(nullptr, false, true, 1920, 1080, 32, 4, 0);
    Sleep(200);
    for (int i = 0; i <= 256; ++i)
    {
        Begin(nullptr, true, false, 1280, 720, 16, 5, 0);
        const auto start = Now();
        while (Now() == start) YieldProcessor();
    }
    Begin(nullptr, true, true, 1280, 720, 16, 5, 0);
    wchar_t path[MAX_PATH], pattern[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH))
        return 1;
    auto* leaf = wcsrchr(path, L'\\') + 1;
    *leaf = 0;
    swprintf_s(pattern, L"%lsSAP-*-%lu.csv", path, GetCurrentProcessId());
    for (int attempt = 0; attempt < 50; ++attempt)
    {
        Sleep(40);
        WIN32_FIND_DATAW data{};
        auto search = FindFirstFileW(pattern, &data);
        if (search == INVALID_HANDLE_VALUE)
            continue;
        FindClose(search);
        wchar_t csv[MAX_PATH];
        swprintf_s(csv, L"%ls%ls", path, data.cFileName);
        FILE* file{};
        if (_wfopen_s(&file, csv, L"r"))
            continue;
        char header[2048], first[2048], second[2048];
        bool ok = fgets(header, sizeof header, file) && fgets(first, sizeof first, file) &&
                  fgets(second, sizeof second, file) && strstr(first, ",1,1920,1080,256,") &&
                  strstr(header, ",trials,skip_size,") && strstr(first, ",256,0,0,0,0,0,0,0,0,") && strstr(header, ",status_assets,status_visible,") && strstr(first,",used,missing,") &&
                  strstr(second, ",0,1280,720,256,") && strstr(first, ",32.00,4.00,") &&
                  strstr(second, ",16.00,5.00,") && strstr(first, ",100.00,") &&
                  strstr(first, ",1.0000,0.0000,0.0000,1.0000,");
        fclose(file);
        if (ok)
            return 0;
    }
    return 2;
}
