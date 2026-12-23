#include <windows.h>
#include <d3d9.h>
#include <sddl.h>
#include <userenv.h>
#include "snapshot.h"

#include <array>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
bool OnPrivateDesktop() noexcept
{
    wchar_t current[128]{}, inputName[128]{};
    if (!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME,
                                   current, sizeof(current), nullptr) ||
        std::wcsncmp(current, L"SAPBench-", 9) != 0)
        return false;
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input)
        return false;
    const bool different = GetUserObjectInformationW(input, UOI_NAME, inputName, sizeof(inputName), nullptr) &&
                           _wcsicmp(current, inputName) != 0;
    CloseDesktop(input);
    return different;
}

HRESULT Render(HWND window, IDirect3D9& d3d, const char*& phase, const wchar_t* snapshot) noexcept
{
    D3DPRESENT_PARAMETERS params{};
    params.BackBufferWidth = 128;
    params.BackBufferHeight = 128;
    params.BackBufferFormat = D3DFMT_UNKNOWN;
    params.BackBufferCount = 1;
    params.SwapEffect = D3DSWAPEFFECT_DISCARD;
    params.hDeviceWindow = window;
    params.Windowed = TRUE;
    params.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    IDirect3DDevice9* device{};
    phase = "create_device";
    auto result = d3d.CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                   D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED,
                                   &params, &device);
    if (FAILED(result))
        return result;
    // Read back the actual render target before it is discarded by Present.
    // This verifies the HAL device processed work on this desktop.
    constexpr DWORD color = 0xff316599;
    IDirect3DSurface9* target{};
    IDirect3DSurface9* copy{};
    phase = "clear";
    result = device->Clear(0, nullptr, D3DCLEAR_TARGET, color, 1.0f, 0);
    if (SUCCEEDED(result))
    {
        phase = "get_backbuffer";
        result = device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &target);
    }
    D3DSURFACE_DESC description{};
    if (SUCCEEDED(result))
    {
        phase = "describe_backbuffer";
        result = target->GetDesc(&description);
    }
    if (SUCCEEDED(result))
    {
        phase = "create_readback";
        result = device->CreateOffscreenPlainSurface(description.Width, description.Height, description.Format,
                                                     D3DPOOL_SYSTEMMEM, &copy, nullptr);
    }
    if (SUCCEEDED(result))
    {
        phase = "readback";
        result = device->GetRenderTargetData(target, copy);
    }
    if (SUCCEEDED(result))
    {
        phase = "verify_pixels";
        D3DLOCKED_RECT lock{};
        result = description.Format == D3DFMT_X8R8G8B8 || description.Format == D3DFMT_A8R8G8B8
            ? copy->LockRect(&lock, nullptr, D3DLOCK_READONLY) : E_FAIL;
        if (SUCCEEDED(result))
        {
            const auto actual = *static_cast<const DWORD*>(lock.pBits);
            copy->UnlockRect();
            if ((actual & 0x00ffffff) != (color & 0x00ffffff))
                result = E_FAIL;
        }
    }
    if (SUCCEEDED(result))
    {
        phase = "save_snapshot";
        result = sap_benchmark::WriteBackBuffer(*device, snapshot);
    }
    if (SUCCEEDED(result))
    {
        phase = "present";
        result = device->Present(nullptr, nullptr, nullptr, nullptr);
    }
    if (copy)
        copy->Release();
    if (target)
        target->Release();
    device->Release();
    return result;
}

bool IsNetworkIsolated() noexcept
{
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    DWORD appContainer{}, size{};
    const bool isContainer = GetTokenInformation(token, TokenIsAppContainer, &appContainer, sizeof(appContainer), &size) &&
                             appContainer != 0;
    alignas(TOKEN_GROUPS) std::array<unsigned char, 512> buffer{};
    const bool noCapabilities = GetTokenInformation(token, TokenCapabilities, buffer.data(),
                                                     static_cast<DWORD>(buffer.size()), &size) &&
                                reinterpret_cast<const TOKEN_GROUPS*>(buffer.data())->GroupCount == 0;
    CloseHandle(token);
    return isContainer && noCapabilities;
}

int Child(const wchar_t* backend, const wchar_t* output, bool hidden, bool sandbox = false)
{
    FILE* report{};
    if (_wfopen_s(&report, output, L"wx"))
        return 2;
    HRESULT result = E_ACCESSDENIED;
    const char* phase = sandbox ? "network_token" : "private_desktop";
    const bool privateDesktop = OnPrivateDesktop();
    bool foregroundOwned = false;
    bool visible = false;
    const bool networkIsolated = sandbox && IsNetworkIsolated();
    const std::wstring snapshot = std::wstring(output) + L".bmp";
    if ((privateDesktop || hidden) && (!sandbox || networkIsolated))
    {
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW cls{};
        cls.lpfnWndProc = DefWindowProcW;
        cls.hInstance = instance;
        cls.lpszClassName = L"SAPBenchDesktopProbe";
        const auto window = RegisterClassW(&cls) ? CreateWindowExW(WS_EX_NOACTIVATE, cls.lpszClassName,
            L"SAP GPU probe", WS_OVERLAPPEDWINDOW, 0, 0, 128, 128, nullptr, nullptr, instance, nullptr) : nullptr;
        if (window)
        {
            // This desktop is never switched into the input desktop.
            if (!hidden)
                ShowWindow(window, SW_SHOWNOACTIVATE);
            phase = "load_backend";
            const auto dll = !_wcsicmp(backend, L"native") ? LoadLibraryExW(L"d3d9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)
                : LoadLibraryExW(backend, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (dll)
            {
                using Factory = IDirect3D9*(WINAPI*)(UINT);
                const auto create = reinterpret_cast<Factory>(reinterpret_cast<void*>(GetProcAddress(dll, "Direct3DCreate9")));
                auto* d3d = create ? create(D3D_SDK_VERSION) : nullptr;
                phase = "create_d3d9";
                result = d3d ? Render(window, *d3d, phase, snapshot.c_str()) : E_FAIL;
                if (d3d)
                    d3d->Release();
                FreeLibrary(dll);
            }
            else
                result = HRESULT_FROM_WIN32(GetLastError());
            DWORD foregroundPid{};
            GetWindowThreadProcessId(GetForegroundWindow(), &foregroundPid);
            foregroundOwned = foregroundPid == GetCurrentProcessId();
            visible = IsWindowVisible(window) != FALSE;
            DestroyWindow(window);
        }
        else
        {
            phase = "create_window";
            result = HRESULT_FROM_WIN32(GetLastError());
        }
    }
    const bool stillPrivate = OnPrivateDesktop();
    const bool isolated = hidden ? !visible : privateDesktop && stillPrivate;
    const bool passed = isolated && !foregroundOwned && (!sandbox || networkIsolated) && SUCCEEDED(result);
    std::fprintf(report, "{\"kind\":\"desktop_gpu_probe\",\"passed\":%s,\"private_desktop\":%s,"
                         "\"hidden_window\":%s,\"foreground_owned\":%s,\"no_network_capabilities\":%s,"
                         "\"phase\":\"%s\",\"hresult\":\"0x%08lX\"}\n",
                 passed ? "true" : "false", privateDesktop && stillPrivate ? "true" : "false",
                 hidden && !visible ? "true" : "false", foregroundOwned ? "true" : "false",
                 networkIsolated ? "true" : "false", phase,
                 static_cast<unsigned long>(result));
    std::fclose(report);
    return passed ? 0 : 1;
}

int Parent(const wchar_t* backend, const wchar_t* output, bool hidden)
{
    wchar_t exe[MAX_PATH]{}, report[MAX_PATH]{};
    const auto size = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const auto reportSize = GetFullPathNameW(output, MAX_PATH, report, nullptr);
    if (!size || size >= MAX_PATH || !reportSize || reportSize >= MAX_PATH ||
        GetFileAttributesW(report) != INVALID_FILE_ATTRIBUTES)
        return 2;
    wchar_t name[80]{};
    swprintf_s(name, L"SAPBench-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    const auto desktop = hidden ? nullptr : CreateDesktopW(name, nullptr, nullptr, 0,
        DESKTOP_CREATEWINDOW | DESKTOP_CREATEMENU | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS |
        DESKTOP_ENUMERATE | DESKTOP_HOOKCONTROL, nullptr);
    if (!hidden && !desktop)
    {
        std::fprintf(stderr, "CreateDesktopW failed: %lu\n", GetLastError());
        return 2;
    }
    std::wstring command = L"\"" + std::wstring(exe) + (hidden ? L"\" --hidden-child \"" : L"\" --child \"") +
                           backend + L"\" \"" + report + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpDesktop = hidden ? nullptr : name;
    PROCESS_INFORMATION process{};
    int status = 2;
    if (CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
    {
        const auto wait = WaitForSingleObject(process.hProcess, 30000);
        if (wait == WAIT_OBJECT_0)
        {
            DWORD code{};
            if (GetExitCodeProcess(process.hProcess, &code))
                status = static_cast<int>(code);
        }
        else
        {
            TerminateProcess(process.hProcess, 2);
            WaitForSingleObject(process.hProcess, 5000);
            std::fprintf(stderr, "Private desktop GPU probe timed out\n");
        }
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    else
        std::fprintf(stderr, "CreateProcessW failed: %lu\n", GetLastError());
    if (desktop)
        CloseDesktop(desktop);
    return status;
}

// Test a capability-free AppContainer separately from GTA. The test only
// copies its own executable and the selected local graphics backend.
int Sandboxed(const wchar_t* backend, const wchar_t* output)
{
    namespace fs = std::filesystem;
    wchar_t name[80]{}, exe[MAX_PATH]{};
    swprintf_s(name, L"SAPBench-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    const auto length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return 2;
    PSID sid{};
    const auto created = CreateAppContainerProfile(name, L"SAP private GPU probe", L"Temporary GPU capability test",
                                                    nullptr, 0, &sid);
    if (FAILED(created))
    {
        std::fprintf(stderr, "CreateAppContainerProfile failed: 0x%08lX\n", static_cast<unsigned long>(created));
        return 2;
    }
    int status = 2;
    LPWSTR sidString{}, profilePath{};
    if (ConvertSidToStringSidW(sid, &sidString) && SUCCEEDED(GetAppContainerFolderPath(sidString, &profilePath)))
    {
        try
        {
            const auto directory = fs::path(profilePath) / L"AC" / L"SAPBench";
            fs::create_directories(directory);
            const auto child = directory / L"sapbench_desktop_probe.exe";
            const auto report = directory / L"gpu.json";
            fs::copy_file(exe, child);
            std::wstring childBackend = L"native";
            if (std::wcscmp(backend, L"native"))
            {
                const auto dll = directory / L"d3d9.dll";
                fs::copy_file(backend, dll);
                childBackend = dll.wstring();
            }
            SECURITY_CAPABILITIES capabilities{};
            capabilities.AppContainerSid = sid;
            SIZE_T attributeSize{};
            InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
            std::vector<unsigned char> attributes(attributeSize);
            STARTUPINFOEXW startup{};
            startup.StartupInfo.cb = sizeof(startup);
            startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
            if (InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attributeSize))
            {
                if (UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
                                              &capabilities, sizeof(capabilities), nullptr, nullptr))
                {
                    std::wstring command = L"\"" + child.wstring() + L"\" --sandbox-child \"" + childBackend +
                                           L"\" \"" + report.wstring() + L"\"";
                    PROCESS_INFORMATION process{};
                    if (CreateProcessW(child.c_str(), command.data(), nullptr, nullptr, FALSE,
                                       CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, directory.c_str(),
                                       &startup.StartupInfo, &process))
                    {
                        if (WaitForSingleObject(process.hProcess, 30000) == WAIT_OBJECT_0)
                        {
                            DWORD code{};
                            if (GetExitCodeProcess(process.hProcess, &code))
                                status = static_cast<int>(code);
                        }
                        else
                        {
                            TerminateProcess(process.hProcess, 2);
                            WaitForSingleObject(process.hProcess, 5000);
                        }
                        CloseHandle(process.hThread);
                        CloseHandle(process.hProcess);
                        if (fs::exists(report))
                            fs::copy_file(report, output);
                        const auto image = fs::path(report.wstring() + L".bmp");
                        if (fs::exists(image))
                            fs::copy_file(image, std::wstring(output) + L".bmp");
                    }
                    else
                        std::fprintf(stderr, "AppContainer CreateProcessW failed: %lu\n", GetLastError());
                }
                else
                    std::fprintf(stderr, "UpdateProcThreadAttribute failed: %lu\n", GetLastError());
                DeleteProcThreadAttributeList(startup.lpAttributeList);
            }
            else
                std::fprintf(stderr, "InitializeProcThreadAttributeList failed: %lu\n", GetLastError());
        }
        catch (const std::exception& error)
        {
            std::fprintf(stderr, "AppContainer probe: %s\n", error.what());
            status = 2;
        }
    }
    if (profilePath)
        CoTaskMemFree(profilePath);
    if (sidString)
        LocalFree(sidString);
    FreeSid(sid);
    const auto deleted = DeleteAppContainerProfile(name);
    if (FAILED(deleted))
    {
        std::fprintf(stderr, "DeleteAppContainerProfile failed: 0x%08lX\n", static_cast<unsigned long>(deleted));
        status = 2;
    }
    return status;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc == 4 && !std::wcscmp(argv[1], L"--child"))
        return Child(argv[2], argv[3], false);
    if (argc == 4 && !std::wcscmp(argv[1], L"--hidden-child"))
        return Child(argv[2], argv[3], true);
    if (argc == 4 && !std::wcscmp(argv[1], L"--sandbox-child"))
        return Child(argv[2], argv[3], true, true);
    const bool hidden = argc == 4 && !std::wcscmp(argv[1], L"--hidden");
    const bool sandbox = argc == 4 && !std::wcscmp(argv[1], L"--sandbox");
    if (argc != 3 && !hidden && !sandbox)
    {
        std::fprintf(stderr, "Usage: sapbench_desktop_probe [--hidden|--sandbox] native|absolute-d3d9.dll output.json\n");
        return 2;
    }
    const auto backend = argv[hidden || sandbox ? 2 : 1];
    if (std::wcscmp(backend, L"native") && (std::wcslen(backend) < 3 || backend[1] != L':' || backend[2] != L'\\'))
        return 2;
    if (sandbox)
        return Sandboxed(backend, argv[3]);
    return Parent(backend, argv[hidden ? 3 : 2], hidden);
}
