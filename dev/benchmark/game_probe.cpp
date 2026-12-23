#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <userenv.h>
#include <tlhelp32.h>
#include "game_audio_mute.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
namespace fs = std::filesystem;

struct Handle
{
    HANDLE value{};
    ~Handle() { if (value) CloseHandle(value); }
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

bool OtherGameRunning(DWORD ownProcess = 0) noexcept
{
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snapshot.value == INVALID_HANDLE_VALUE)
    {
        snapshot.value = nullptr;
        return true;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot.value, &entry))
        return true;
    do
    {
        if (entry.th32ProcessID != ownProcess && !_wcsicmp(entry.szExeFile, L"gta_sa.exe"))
            return true;
    } while (Process32NextW(snapshot.value, &entry));
    return GetLastError() != ERROR_NO_MORE_FILES;
}

struct Container
{
    wchar_t name[80]{};
    PSID sid{};
    LPWSTR sidString{}, profilePath{};
    bool created{};

    bool Create()
    {
        swprintf_s(name, L"SAPBench-Game-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
        const auto result = CreateAppContainerProfile(name, L"SAP isolated game probe", L"Temporary offline GTA environment",
                                                       nullptr, 0, &sid);
        if (FAILED(result))
        {
            std::fprintf(stderr, "CreateAppContainerProfile: 0x%08lX\n", static_cast<unsigned long>(result));
            return false;
        }
        created = true;
        return ConvertSidToStringSidW(sid, &sidString) &&
               SUCCEEDED(GetAppContainerFolderPath(sidString, &profilePath));
    }

    ~Container()
    {
        if (profilePath)
            CoTaskMemFree(profilePath);
        if (sidString)
            LocalFree(sidString);
        if (sid)
            FreeSid(sid);
        if (created)
        {
            const auto result = DeleteAppContainerProfile(name);
            if (FAILED(result))
                std::fprintf(stderr, "DeleteAppContainerProfile: 0x%08lX\n", static_cast<unsigned long>(result));
        }
    }
};

bool GrantReadAccess(const fs::path& fixture, PSID sid)
{
    PACL original{}, changed{};
    PSECURITY_DESCRIPTOR descriptor{};
    const auto get = GetNamedSecurityInfoW(const_cast<LPWSTR>(fixture.c_str()), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION, nullptr, nullptr, &original, nullptr, &descriptor);
    if (get != ERROR_SUCCESS)
        return false;
    EXPLICIT_ACCESSW access{};
    // The staged game data is read-only to the isolated process. Its logs
    // and temporary settings belong to its own disposable profile.
    access.grfAccessPermissions = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
    access.grfAccessMode = GRANT_ACCESS;
    access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_UNKNOWN;
    access.Trustee.ptstrName = static_cast<LPWSTR>(sid);
    const auto update = SetEntriesInAclW(1, &access, original, &changed);
    DWORD result = update;
    if (update == ERROR_SUCCESS)
        result = SetNamedSecurityInfoW(const_cast<LPWSTR>(fixture.c_str()), SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION, nullptr, nullptr, changed, nullptr);
    if (changed)
        LocalFree(changed);
    LocalFree(descriptor);
    if (result != ERROR_SUCCESS)
        std::fprintf(stderr, "Fixture ACL: %lu\n", result);
    return result == ERROR_SUCCESS;
}

HDESK PrivateDesktop(const wchar_t* name, const wchar_t* additionalSid, bool lowIntegrity)
{
    constexpr DWORD access = DESKTOP_CREATEWINDOW | DESKTOP_CREATEMENU | DESKTOP_READOBJECTS |
        DESKTOP_WRITEOBJECTS | DESKTOP_ENUMERATE | DESKTOP_HOOKCONTROL;
    if (!additionalSid && !lowIntegrity)
        return CreateDesktopW(name, nullptr, nullptr, 0, access, nullptr);
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value))
        return nullptr;
    DWORD size{};
    GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> data(size);
    LPWSTR userSid{};
    if (!GetTokenInformation(token.value, TokenUser, data.data(), size, &size) ||
        !ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(data.data())->User.Sid, &userSid))
        return nullptr;
    std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;" + std::wstring(userSid) + L")";
    if (additionalSid)
        sddl += L"(A;;0x200C7;;;" + std::wstring(additionalSid) + L")";
    sddl += L"S:(ML;;NW;;;LW)";
    LocalFree(userSid);
    PSECURITY_DESCRIPTOR descriptor{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
        return nullptr;
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    const auto desktop = CreateDesktopW(name, nullptr, nullptr, 0, access, &security);
    LocalFree(descriptor);
    return desktop;
}

bool InputDesktopDifferent(const wchar_t* privateName)
{
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input)
        return false;
    wchar_t inputName[128]{};
    const bool different = GetUserObjectInformationW(input, UOI_NAME, inputName, sizeof(inputName), nullptr) &&
                           _wcsicmp(privateName, inputName) != 0;
    CloseDesktop(input);
    return different;
}

bool CreateLowToken(Handle& token)
{
    Handle source;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT,
                          &source.value) ||
        !CreateRestrictedToken(source.value, DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr,
                               0, nullptr, &token.value))
        return false;
    PSID sid{};
    if (!ConvertStringSidToSidW(L"S-1-16-4096", &sid))
        return false;
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Sid = sid;
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    const bool success = SetTokenInformation(token.value, TokenIntegrityLevel, &label,
                                             sizeof(label) + GetLengthSid(sid)) != FALSE;
    LocalFree(sid);
    return success;
}

bool LowIntegrity(HANDLE process)
{
    Handle token;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token.value))
        return false;
    DWORD size{};
    GetTokenInformation(token.value, TokenIntegrityLevel, nullptr, 0, &size);
    std::vector<unsigned char> data(size);
    if (!GetTokenInformation(token.value, TokenIntegrityLevel, data.data(), size, &size))
        return false;
    const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(data.data())->Label.Sid;
    return *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1) == SECURITY_MANDATORY_LOW_RID;
}

bool CreateLowDirectory(const fs::path& directory)
{
    PSECURITY_DESCRIPTOR descriptor{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"S:(ML;OICI;NW;;;LW)", SDDL_REVISION_1,
                                                               &descriptor, nullptr))
        return false;
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    const bool success = CreateDirectoryW(directory.c_str(), &security) != FALSE;
    LocalFree(descriptor);
    return success;
}

bool RestrictedToken(HANDLE process)
{
    Handle token;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token.value))
        return false;
    DWORD size{}, app{};
    alignas(TOKEN_GROUPS) std::array<unsigned char, 512> capabilities{};
    return GetTokenInformation(token.value, TokenIsAppContainer, &app, sizeof(app), &size) && app &&
           GetTokenInformation(token.value, TokenCapabilities, capabilities.data(),
                               static_cast<DWORD>(capabilities.size()), &size) &&
           reinterpret_cast<const TOKEN_GROUPS*>(capabilities.data())->GroupCount == 0;
}

struct WindowCount
{
    DWORD pid;
    unsigned own{}, visible{};
    bool describe{};
};
BOOL CALLBACK DescribeChild(HWND window, LPARAM)
{
    wchar_t text[256]{};
    DWORD_PTR length{};
    if (SendMessageTimeoutW(window, WM_GETTEXT, std::size(text), reinterpret_cast<LPARAM>(text),
                            SMTO_ABORTIFHUNG, 50, &length) && length)
        std::fwprintf(stderr, L"  %ls\n", text);
    return TRUE;
}
BOOL CALLBACK CountWindows(HWND window, LPARAM parameter)
{
    auto& count = *reinterpret_cast<WindowCount*>(parameter);
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    if (pid == count.pid)
    {
        ++count.own;
        count.visible += IsWindowVisible(window) != FALSE;
        if (count.describe && IsWindowVisible(window))
        {
            wchar_t name[128]{}, title[256]{};
            GetClassNameW(window, name, static_cast<int>(std::size(name)));
            GetWindowTextW(window, title, static_cast<int>(std::size(title)));
            std::fwprintf(stderr, L"Visible private window %ls: %ls\n", name, title);
            EnumChildWindows(window, DescribeChild, 0);
        }
    }
    return TRUE;
}

bool FixtureGuardsAvailable(const fs::path& asi, bool hidden)
{
    const auto module = LoadLibraryExW(asi.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!module)
        return false;
    const bool directory = GetProcAddress(module, "SapBenchUserDirectorySupported") ||
                           GetProcAddress(module, "_SapBenchUserDirectorySupported");
    const bool windows = !hidden || GetProcAddress(module, "SapBenchHiddenWindowSupported") ||
                         GetProcAddress(module, "_SapBenchHiddenWindowSupported");
    FreeLibrary(module);
    return directory && windows;
}

bool HasBootMarker(const fs::path& log, const char* marker)
{
    std::ifstream file(log);
    std::string line;
    while (std::getline(file, line))
        if (line == marker)
            return true;
    return false;
}

fs::path EnvironmentPath(const wchar_t* name)
{
    wchar_t path[MAX_PATH]{};
    const auto length = GetEnvironmentVariableW(name, path, MAX_PATH);
    return length && length < MAX_PATH ? fs::path(path) : fs::path();
}

enum class ReplayStatus { Pending, Complete, Failed };
ReplayStatus ReadReplayStatus(const fs::path& path)
{
    if (path.empty() || !fs::exists(path))
        return ReplayStatus::Pending;
    std::ifstream file(path);
    const std::string contents((std::istreambuf_iterator<char>(file)), {});
    if (contents.empty() || contents.find('}') == std::string::npos)
        return ReplayStatus::Pending;
    const bool complete = contents.find("\"reason\":\"complete\"") != std::string::npos ||
                          contents.find("\"reason\":\"native_complete\"") != std::string::npos;
    const bool isolated = contents.find("\"network_transport_blocked\":true") != std::string::npos &&
                          contents.find("\"server_connection_observed\":false") != std::string::npos;
    return complete && isolated ? ReplayStatus::Complete : ReplayStatus::Failed;
}

int Run(const fs::path& fixture, const fs::path& output, unsigned seconds, bool standalone, bool lowIntegrity,
        bool session, bool hidden, bool localWorld)
{
    Handle exclusive(CreateMutexW(nullptr, TRUE, L"Local\\SAPBenchExclusiveReplay"));
    if (!exclusive.value || GetLastError() == ERROR_ALREADY_EXISTS || OtherGameRunning())
    {
        std::fprintf(stderr, "Another GTA or replay process is running. Wait until it exits before replay.\n");
        return 2;
    }
    const auto asi = fixture / (session ? L"! 000 SAPBench.asi" : L"SanAndreasPerformance.asi");
    // Only the freshly staged standalone fixture is in scope. Never change
    // the ACL of an existing game installation or start an online client.
    if (!fs::is_regular_file(fixture / L".sapbench-fixture.json") ||
        !fs::is_regular_file(fixture / L"gta_sa.exe") ||
        !fs::is_regular_file(asi) ||
        fs::exists(fixture / L"omp-client.dll") || fs::exists(output))
        return 2;
    if (session)
    {
        std::ifstream marker(fixture / L".sapbench-fixture.json");
        const std::string contents((std::istreambuf_iterator<char>(marker)), {});
        if (contents.find("\"kind\": \"session_replay_fixture\"") == std::string::npos ||
            !fs::is_regular_file(fixture / L"samp.dll") || !fs::is_directory(fixture / L"moonloader"))
            return 2;
    }
    else if (fs::exists(fixture / L"samp.dll") || fs::exists(fixture / L"moonloader") || fs::exists(fixture / L"scripts"))
        return 2;
    const auto attributes = GetFileAttributesW(fixture.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return 2;
    if (standalone && !lowIntegrity && !FixtureGuardsAvailable(asi, hidden))
    {
        std::fprintf(stderr, "The private ASI does not export the required fixture guards.\n");
        return 2;
    }
    fs::create_directories(output);

    Container container;
    Handle lowToken;
    if (standalone)
    {
        swprintf_s(container.name, L"SAPBench-Game-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
        if (lowIntegrity && !CreateLowToken(lowToken))
        {
            std::fprintf(stderr, "CreateLowToken: %lu\n", GetLastError());
            return 3;
        }
    }
    else if (!container.Create() || !GrantReadAccess(fixture, container.sid))
        return 3;
    const auto data = standalone ? output / L"process-output" : fs::path(container.profilePath) / L"AC" / L"SAPBench";
    if (standalone)
    {
        if (lowIntegrity && !CreateLowDirectory(data))
        {
            std::fprintf(stderr, "CreateLowDirectory: %lu\n", GetLastError());
            return 3;
        }
        const auto temporary = data / L"temp";
        const auto users = fixture / (std::wstring(container.name) + L"-user-files");
        fs::create_directories(temporary);
        if (lowIntegrity ? !CreateLowDirectory(users) : !fs::create_directory(users))
            return 3;
        if (!SetEnvironmentVariableW(L"TEMP", temporary.c_str()) ||
            !SetEnvironmentVariableW(L"TMP", temporary.c_str()) ||
            !SetEnvironmentVariableW(L"DXVK_LOG_PATH", data.c_str()) ||
            !SetEnvironmentVariableW(L"DXVK_STATE_CACHE_PATH", data.c_str()) ||
            !SetEnvironmentVariableW(L"SAP_BENCHMARK_USER_DIR", users.c_str()))
            return 3;
    }
    else
        fs::create_directories(data);
    const auto probe = data / L"game.sapbench";
    const auto log = data / L"boot.log";
    wchar_t captureFlag[4]{};
    const bool captureProbe = session &&
        GetEnvironmentVariableW(L"SAP_BENCHMARK_CAPTURE_PROBE", captureFlag, 4) == 1 && captureFlag[0] == L'1';
    const auto replayStatusPath = session ? EnvironmentPath(L"SAP_BENCHMARK_REPLAY_STATUS") : fs::path();
    wchar_t validationFlag[4]{};
    const bool validationOnly = session && GetEnvironmentVariableW(L"SAP_BENCHMARK_VALIDATION", validationFlag, 4) == 1 &&
                                !std::wcscmp(validationFlag, L"1");
    if (!replayStatusPath.empty() && (!replayStatusPath.is_absolute() || fs::exists(replayStatusPath)))
        return 2;
    if (validationOnly && replayStatusPath.empty())
        return 2;
    if (captureProbe && (validationOnly || !replayStatusPath.empty()))
        return 2;
    if (!SetEnvironmentVariableW(L"SAP_BENCHMARK_MODE", session && !captureProbe ? L"replay" : (hidden ? L"probe-hidden" : L"probe")) ||
        !SetEnvironmentVariableW(L"SAP_BENCHMARK_WINDOW", hidden ? L"hidden" : (session ? L"private" : nullptr)))
        return 3;
    if (!SetEnvironmentVariableW(L"SAP_BENCHMARK_TRUSTED_OFFLINE", session ? L"1" : nullptr) ||
        !SetEnvironmentVariableW(L"SAP_BENCHMARK_LOCAL_WORLD", localWorld ? L"1" : nullptr))
        return 3;
    SetEnvironmentVariableW(L"SAP_BENCHMARK_OUTPUT", probe.c_str());
    SetEnvironmentVariableW(L"SAP_BENCHMARK_BOOT_LOG", log.c_str());
    if (!session)
    {
        SetEnvironmentVariableW(L"SAP_BENCHMARK_SECONDS", L"3");
        SetEnvironmentVariableW(L"SAP_BENCHMARK_WARMUP", L"30");
    }
    if (captureProbe)
    {
        const auto native = data / L"capture-probe.sapctrl";
        const auto semantic = data / L"capture-probe.sapevent";
        const auto checkpoints = data / L"capture-probe.sapchkp";
        if (!SetEnvironmentVariableW(L"SAP_BENCHMARK_NATIVE_TAPE", native.c_str()) ||
            !SetEnvironmentVariableW(L"SAP_BENCHMARK_SEMANTIC_TAPE", semantic.c_str()) ||
            !SetEnvironmentVariableW(L"SAP_BENCHMARK_CHECKPOINTS", checkpoints.c_str()) ||
            !SetEnvironmentVariableW(L"SAP_BENCHMARK_REPLAY_NATIVE_TAPE", nullptr) ||
            !SetEnvironmentVariableW(L"SAP_BENCHMARK_REPLAY_SEMANTIC_TAPE", nullptr) ||
            !SetEnvironmentVariableW(L"SAP_BENCHMARK_SECONDS", L"3"))
            return 3;
    }
    else
    {
        if (session)
            SetEnvironmentVariableW(L"SAP_BENCHMARK_NATIVE_TAPE", nullptr);
        SetEnvironmentVariableW(L"SAP_BENCHMARK_SEMANTIC_TAPE", nullptr);
    }
    SetEnvironmentVariableW(L"SAP_BENCHMARK_SAMP_INPUTS", nullptr);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);

    SECURITY_CAPABILITIES capabilities{};
    capabilities.AppContainerSid = container.sid;
    SIZE_T size{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> attributesBuffer(size);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = standalone ? sizeof(STARTUPINFOW) : sizeof(startup);
    startup.StartupInfo.lpDesktop = hidden ? nullptr : container.name;
    startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = hidden ? SW_HIDE : SW_SHOW;
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributesBuffer.data());
    if (!standalone && !InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size))
        return 3;
    const auto desktop = hidden ? nullptr : PrivateDesktop(container.name, container.sidString, lowIntegrity);
    bool launched = false, tokenVerified = false, timedOut = false, focused = false, jobAssigned = false;
    bool desktopStayedPrivate = desktop && InputDesktopDifferent(container.name);
    bool stayedHidden = hidden;
    bool audioMuteHealthy = false, overlappingGame = false;
    unsigned mutedAudioSessions = 0;
    DWORD exitCode = 0, launchError = 0;
    unsigned maxWindows = 0, maxVisible = 0;
    if ((desktopStayedPrivate || hidden) && (standalone || UpdateProcThreadAttribute(startup.lpAttributeList, 0,
                       PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &capabilities, sizeof(capabilities), nullptr, nullptr)))
    {
        const auto game = fixture / L"gta_sa.exe";
        std::wstring command = L"\"" + game.wstring() + L"\"";
        if (localWorld)
            command += L" -loadsamp -c -h 127.0.0.1 -p 1 -n SAPBenchLocal";
        else if (session)
            command += L" -loadsamp -d";
        PROCESS_INFORMATION information{};
        const bool debug = GetEnvironmentVariableW(L"SAP_BENCHMARK_DEBUG_BOOT", nullptr, 0) != 0;
        const DWORD debugFlag = debug ? DEBUG_ONLY_THIS_PROCESS : 0;
        const auto created = !OtherGameRunning() && (lowIntegrity
            ? CreateProcessAsUserW(lowToken.value, game.c_str(), command.data(), nullptr, nullptr, FALSE,
                           CREATE_SUSPENDED | CREATE_NO_WINDOW | debugFlag, nullptr, fixture.c_str(), &startup.StartupInfo, &information)
            : CreateProcessW(game.c_str(), command.data(), nullptr, nullptr, FALSE,
                           CREATE_SUSPENDED | CREATE_NO_WINDOW | debugFlag | (standalone ? 0 : EXTENDED_STARTUPINFO_PRESENT), nullptr,
                           fixture.c_str(), &startup.StartupInfo, &information));
        if (created)
        {
            launched = true;
            Handle process(information.hProcess), thread(information.hThread);
            sap_benchmark::ProcessAudioMute audioMute(information.dwProcessId);
            audioMuteHealthy = audioMute.Poll();
            auto nextAudioPoll = GetTickCount64();
            Handle job(CreateJobObjectW(nullptr, nullptr));
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            tokenVerified = standalone ? (!lowIntegrity || LowIntegrity(process.value)) : RestrictedToken(process.value);
            jobAssigned = job.value && SetInformationJobObject(job.value, JobObjectExtendedLimitInformation,
                                                                &limits, sizeof(limits)) &&
                          AssignProcessToJobObject(job.value, process.value);
            if (tokenVerified && jobAssigned && audioMuteHealthy && ResumeThread(thread.value) != static_cast<DWORD>(-1))
            {
                const auto deadline = GetTickCount64() + seconds * 1000ull;
                while (WaitForSingleObject(process.value, debug ? 0 : (hidden ? 10 : 100)) == WAIT_TIMEOUT)
                {
                    if (GetTickCount64() >= nextAudioPoll)
                    {
                        if (OtherGameRunning(information.dwProcessId))
                        {
                            overlappingGame = true;
                            break;
                        }
                        audioMuteHealthy = audioMute.Poll();
                        mutedAudioSessions = audioMute.MatchedSessions();
                        nextAudioPoll = GetTickCount64() + 100;
                        if (!audioMuteHealthy)
                            break;
                    }
                    if (debug)
                    {
                        DEBUG_EVENT event{};
                        if (WaitForDebugEvent(&event, 50))
                        {
                            if (event.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT && event.u.CreateProcessInfo.hFile)
                                CloseHandle(event.u.CreateProcessInfo.hFile);
                            if (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT && event.u.LoadDll.hFile)
                            {
                                wchar_t path[MAX_PATH]{};
                                GetFinalPathNameByHandleW(event.u.LoadDll.hFile, path, MAX_PATH, FILE_NAME_OPENED);
                                std::fwprintf(stderr, L"%p %ls\n", event.u.LoadDll.lpBaseOfDll, path);
                                CloseHandle(event.u.LoadDll.hFile);
                            }
                            const bool exception = event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT;
                            if (exception)
                                std::fprintf(stderr, "Debug exception 0x%08lX at %p\n",
                                    event.u.Exception.ExceptionRecord.ExceptionCode, event.u.Exception.ExceptionRecord.ExceptionAddress);
                            if (exception && event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
                            {
                                const auto& fault = event.u.Exception.ExceptionRecord;
                                std::fprintf(stderr, "Exception 0x%08lX at %p, parameter 0x%p\n", fault.ExceptionCode, fault.ExceptionAddress,
                                             reinterpret_cast<void*>(fault.ExceptionInformation[1]));
                                Handle interrupted(OpenThread(THREAD_GET_CONTEXT, FALSE, event.dwThreadId));
                                CONTEXT context{};
                                context.ContextFlags = CONTEXT_FULL;
                                if (interrupted.value && GetThreadContext(interrupted.value, &context))
                                {
                                    std::array<DWORD, 32> stack{};
                                    SIZE_T read{};
                                    ReadProcessMemory(process.value, reinterpret_cast<void*>(context.Esp), stack.data(), sizeof(stack), &read);
                                    std::fprintf(stderr, "ESP=%08lX EBP=%08lX ECX=%08lX stack:", context.Esp, context.Ebp, context.Ecx);
                                    for (size_t i = 0; i < read / sizeof(DWORD); ++i)
                                        std::fprintf(stderr, " %08lX", stack[i]);
                                    std::fprintf(stderr, "\n");
                                    std::fprintf(stderr, "EAX=%08lX EBX=%08lX ESI=%08lX EDI=%08lX\n", context.Eax, context.Ebx, context.Esi, context.Edi);
                                    if (context.Eip == 0x5B6B2F)
                                    {
                                        char model[65]{};
                                        ReadProcessMemory(process.value, reinterpret_cast<void*>(context.Esp + 0xA8),
                                                          model, sizeof(model) - 1, &read);
                                        std::fprintf(stderr, "Vehicle model being loaded: %s\n", model);
                                    }

                                }
                            }
                            ContinueDebugEvent(event.dwProcessId, event.dwThreadId,
                                exception && event.u.Exception.ExceptionRecord.ExceptionCode != EXCEPTION_BREAKPOINT ? DBG_EXCEPTION_NOT_HANDLED : DBG_CONTINUE);
                        }
                    }
                    WindowCount windows{information.dwProcessId};
                    const bool enumerated = hidden
                        ? EnumWindows(CountWindows, reinterpret_cast<LPARAM>(&windows))
                        : EnumDesktopWindows(desktop, CountWindows, reinterpret_cast<LPARAM>(&windows));
                    maxWindows = (std::max)(maxWindows, windows.own);
                    maxVisible = (std::max)(maxVisible, windows.visible);
                    DWORD foreground{};
                    GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
                    focused = foreground == information.dwProcessId;
                    if (hidden)
                        stayedHidden = enumerated && !windows.visible;
                    else
                        desktopStayedPrivate = InputDesktopDifferent(container.name);
                    const auto status = ReadReplayStatus(replayStatusPath);
                    const bool completed = session
                        ? status == ReplayStatus::Complete && (validationOnly || fs::exists(probe))
                        : fs::exists(probe);
                    if (focused || (!desktopStayedPrivate && !stayedHidden) || status == ReplayStatus::Failed || completed)
                        break;
                    if (GetTickCount64() >= deadline)
                    {
                        timedOut = true;
                        if (!hidden)
                        {
                            windows.describe = true;
                            EnumDesktopWindows(desktop, CountWindows, reinterpret_cast<LPARAM>(&windows));
                        }
                        break;
                    }
                }
            }
            if (WaitForSingleObject(process.value, 0) != WAIT_OBJECT_0)
            {
                if (jobAssigned)
                    TerminateJobObject(job.value, 2);
                else
                    TerminateProcess(process.value, 2);
                WaitForSingleObject(process.value, 5000);
            }
            GetExitCodeProcess(process.value, &exitCode);
        }
        else
            launchError = GetLastError();
    }
    else
        launchError = GetLastError();
    if (desktop)
        CloseDesktop(desktop);
    if (!standalone)
        DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (fs::exists(log))
        fs::copy_file(log, output / L"boot.log");
    if (fs::exists(probe))
        fs::copy_file(probe, output / L"game.sapbench");
    FILE* report{};
    if (_wfopen_s(&report, (output / L"boot.json").c_str(), L"wx"))
        return 3;
    const bool measured = fs::exists(output / L"game.sapbench");
    const bool userDirectoryRedirected = standalone && HasBootMarker(output / L"boot.log", "user_directory_redirected");
    const bool offlineTransportReady = session && HasBootMarker(output / L"boot.log", "offline_transport_ready");
    const bool hiddenGuardReady = hidden && HasBootMarker(output / L"boot.log", "hidden_window_imports_ready");
    const bool nativeReplayComplete = session && ReadReplayStatus(replayStatusPath) == ReplayStatus::Complete;
    const auto userDirectory = standalone ? std::wstring(container.name) + L"-user-files" : std::wstring();
    std::fprintf(report, "{\"kind\":\"isolated_gta_boot\",\"standalone_only\":%s,\"session_private\":%s,\"offline_transport_ready\":%s,\"launched\":%s,\"capability_free_token\":%s,"
                         "\"local_world\":%s,\"capture_probe\":%s,"
                         "\"low_integrity_token\":%s,"
                         "\"fixture_user_directory\":\"%ls\","
                         "\"user_directory_redirected\":%s,"
                         "\"hidden_window\":%s,\"hidden_window_guard\":%s,"
                         "\"audio_mute_monitor_healthy\":%s,\"muted_audio_sessions\":%u,"
                         "\"overlapping_game_observed\":%s,"
                         "\"validation_only\":%s,\"native_replay_complete\":%s,"
                         "\"job_assigned\":%s,\"private_desktop\":%s,\"foreground_owned\":%s,"
                         "\"max_windows\":%u,\"visible_private_windows\":%u,\"timed_out\":%s,"
                         "\"exit_code\":%lu,\"launch_error\":%lu,\"trace_written\":%s,\"replay_validated\":false}\n",
        standalone && !session ? "true" : "false", session ? "true" : "false", offlineTransportReady ? "true" : "false",
        launched ? "true" : "false",
        !standalone && tokenVerified ? "true" : "false",
        localWorld ? "true" : "false", captureProbe ? "true" : "false",
        lowIntegrity && tokenVerified ? "true" : "false",
        userDirectory.c_str(),
        userDirectoryRedirected ? "true" : "false",
        stayedHidden ? "true" : "false", hiddenGuardReady ? "true" : "false",
        audioMuteHealthy ? "true" : "false", mutedAudioSessions,
        overlappingGame ? "true" : "false",
        validationOnly ? "true" : "false", nativeReplayComplete ? "true" : "false",
        jobAssigned ? "true" : "false",
        desktopStayedPrivate ? "true" : "false", focused ? "true" : "false", maxWindows, maxVisible,
        timedOut ? "true" : "false", exitCode, launchError, measured ? "true" : "false");
    std::fclose(report);
    const bool completed = session ? nativeReplayComplete && (validationOnly || measured) : measured;
    return launched && tokenVerified && jobAssigned && (desktopStayedPrivate || (stayedHidden && hiddenGuardReady)) &&
           !focused && completed && audioMuteHealthy && !overlappingGame && (!standalone || userDirectoryRedirected) && (!session || offlineTransportReady) ? 0 : 2;
}
}

int wmain(int argc, wchar_t** argv)
{
    const bool lowIntegrity = argc == 5 && !std::wcscmp(argv[4], L"--standalone-low");
    const bool hiddenLocalWorld = argc == 5 && !std::wcscmp(argv[4], L"--session-local-world-hidden");
    const bool hidden = hiddenLocalWorld || (argc == 5 && (!std::wcscmp(argv[4], L"--standalone-hidden") || !std::wcscmp(argv[4], L"--session-hidden")));
    const bool localWorld = hiddenLocalWorld || (argc == 5 && !std::wcscmp(argv[4], L"--session-local-world"));
    const bool session = localWorld || (argc == 5 && (!std::wcscmp(argv[4], L"--session-private") || !std::wcscmp(argv[4], L"--session-hidden")));
    const bool standalone = lowIntegrity || session || hidden || (argc == 5 && !std::wcscmp(argv[4], L"--standalone-private"));
    if (argc != 4 && !standalone)
    {
        std::fprintf(stderr, "Usage: sapbench_game_probe staged-fixture output-directory timeout-seconds [--standalone-private|--standalone-low|--session-private|--standalone-hidden|--session-hidden|--session-local-world|--session-local-world-hidden]\n");
        return 2;
    }
    wchar_t* end{};
    const auto seconds = std::wcstoul(argv[3], &end, 10);
    if (*end || seconds < 1 || seconds > (session ? 1800u : 120u))
        return 2;
    try { return Run(fs::canonical(argv[1]), fs::absolute(argv[2]), seconds, standalone, lowIntegrity, session, hidden, localWorld); }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "Game probe: %s\n", error.what());
        return 3;
    }
}
