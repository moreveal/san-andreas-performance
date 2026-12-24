#include "profile.h"
#include "features.h"
#include "menu.h"
#include <shlobj.h>
#include <cstdio>
#include <cstring>
#include <cwchar>

int main()
{
    using namespace sap_profile;
    Begin(nullptr, true, true, 1920, 1080, 32, 4, 1);
    if (owner.load() || current.recording) return 3;
    installBegin = installEnd = firstService = Now();
    sap_menu::recording = true;
    features::Set(features::Assets,features::Used);
    sap_menu::open = true;
    // A real worker writes two disjoint windows. The transition interval
    // and the background interval must not contribute to either row.
    for (int i = 0; i <= 256; ++i)
    {
        Begin(nullptr, true, true, 1920, 1080, 32, 4, 1);
        if (!current.detailed)
        {
            {
                SAP_TIME(WorkerWait);
                SAP_TIME(Visible);
                const auto tick = Now();
                while (Now() == tick) YieldProcessor();
            }
            if (!current.value[WorkerWait] || current.value[Visible]) return 8;
        }
        {
            SAP_TIME(ShadowProcess);
            SAP_TIME(Stencil);
            SAP_TIME(Show);
            SAP_TIME(NativeShow);
            SAP_TIME(NativeText);
            const auto tick = Now();
            while (Now() == tick) YieldProcessor();
        }
        if (!current.marks.process || current.marks.stencil < current.marks.process ||
            current.marks.show < current.marks.stencil || current.marks.shown <= current.marks.show ||
            !current.value[NativeShow] || !current.value[NativeText]) return 9;
        current.gameFrame = i;
        if (i == 0) features::UsedOnce(features::Attach);
        current.probeStep = 12;
        current.nativeProbe = true;
        current.gainValid = true;
        current.gainPercent = -4.25;
        current.resourceRefs = 10;
        current.uniqueResources = 3;
        current.textureRefs = 8;
        current.textureQueries = 2;
        current.camera[0] = 123.5f;
        SAP_EVENT(Trial);
        SAP_COUNT(Ranges);
        SAP_COUNT(Early);
        const auto start = Now();
        while (Now() == start) YieldProcessor();
    }
    Begin(nullptr, false, true, 1920, 1080, 32, 4, 0);
    Sleep(200);
    sap_menu::open = false;
    features::Toggle(features::Text);
    for (int i = 0; i <= 256; ++i)
    {
        Begin(nullptr, true, false, 1280, 720, 16, 5, 0);
        const auto start = Now();
        while (Now() == start) YieldProcessor();
    }
    // A long foreground stall must not vanish at the old five-second cutoff.
    Sleep(5050);
    Begin(nullptr, true, false, 1280, 720, 16, 5, 0);
    sap_menu::recording = false;
    Begin(nullptr, true, false, 1280, 720, 16, 5, 0);
    if (current.recording) return 4;
    wchar_t path[MAX_PATH], pattern[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, path)))
        return 1;
    wcscat_s(path, L"\\GTA San Andreas User Files\\SAP\\");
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
                  strstr(second, ",0,1280,720,257,") && strstr(first, ",32.00,4.00,") &&
                  strstr(second, ",16.00,5.00,") && strstr(first, ",100.00,") &&
                  strstr(first, ",1.0000,0.0000,0.0000,1.0000,");
        fclose(file);
        if (!ok || !strstr(header, "disabled_mask,low_1_fps") || !strstr(second, "text ")) continue;
        wchar_t frames[MAX_PATH];
        swprintf_s(frames, L"%.*ls-frames.csv", int(wcslen(csv)-4), csv);
        if (_wfopen_s(&file, frames, L"r")) continue;
        unsigned lines = 0;
        while (fgets(first, sizeof first, file))
        {
            unsigned columns = 1;
            for (const char* c = first; *c; ++c) columns += *c == ',';
            if (columns != 50) return 7;
            if (lines == 1 && !strstr(first, ",0x02000000")) return 14;
            if (lines == 2 && strstr(first, ",0x02000000")) return 15;
            if (lines == 1 && !strstr(first, ",1,12,1,-4.250,")) return 12;
            if (lines == 257 && !strstr(first, ",0,0,0,,")) return 13;
            if (!lines && !strstr(first, "after_show_us,native_text_us,native_show_us,thread_cpu_ms,process_read_ops,process_read_bytes")) return 10;
            if (lines == 513)
            {
                double ms{};
                if (sscanf_s(first, "%*u,%*f,%*u,%lf", &ms) != 1 || ms < 5000) return 11;
            }
            if (lines == 1 && (!strstr(first, ",123.500,") || !strstr(first, ",10,3,8,2"))) return 5;
            if (lines == 257 && !strstr(first, ",0x01000000,")) return 6;
            ++lines;
        }
        fclose(file);
        if (lines == 514)
        {
            DeleteFileW(csv);
            DeleteFileW(frames);
            return 0;
        }
    }
    return 2;
}
