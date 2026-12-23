#include "game_start.h"
#include "boot_marker.h"
#include "user_directory.h"
#include "world_packets/device_route.h"

#include <kthook/kthook.hpp>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>

namespace sap_benchmark
{
namespace
{
// GTA 1.0 US menu contracts documented in GTA-reversed MenuManager.cpp,
// MenuManager_Process.cpp and MenuManager_Internal.h; code / field offsets
// additionally checked against the selected executable's native instructions.
constexpr std::uintptr_t kFrontEnd = 0xBA6748;
constexpr std::uintptr_t kProcess = 0x57B440;
constexpr std::uintptr_t kStart = 0x573330;
constexpr std::uintptr_t kMissionPack = 0xB72910;
constexpr std::uintptr_t kIntroSkipBranch = 0x748BB8;
constexpr std::uintptr_t kGameState = 0xC8D4C0;
constexpr unsigned kMenuActive = 0x5C;
constexpr unsigned kLoading = 0x5D;
constexpr unsigned kDontDraw = 0x32;
constexpr unsigned kCurrentScreen = 0x15D;
constexpr unsigned kMainMenuScreen = 34;
using ProcessHook = kthook::kthook_simple<void(__thiscall*)(void*)>;
using StartGame = void(__thiscall*)(void*);

bool Matches(std::uintptr_t address, std::size_t length, std::uint64_t expected) noexcept
{
    const auto* code = reinterpret_cast<const unsigned char*>(address);
    if (world_packets::device_route::Region(code, length, true) != GetModuleHandleW(nullptr))
        return false;
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t i = 0; i < length; ++i)
        hash = (hash ^ code[i]) * 1099511628211ull;
    return hash == expected;
}

bool Standalone() noexcept
{
    return !GetModuleHandleW(L"samp.dll") && !GetModuleHandleW(L"omp-client.dll") &&
           !GetModuleHandleW(L"MoonLoader.asi") && !GetModuleHandleW(L"SAMPFUNCS.asi") &&
           !GetModuleHandleW(L"! loadsamp.asi");
}

bool FixtureMarker() noexcept
{
    wchar_t game[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, game, MAX_PATH);
    auto* filename = std::wcsrchr(game, L'\\');
    if (!length || length >= MAX_PATH || !filename || _wcsicmp(filename + 1, L"gta_sa.exe"))
        return false;
    ++filename;
    if (wcscpy_s(filename, static_cast<std::size_t>(game + MAX_PATH - filename), L".sapbench-fixture.json"))
        return false;
    FILE* file{};
    if (_wfopen_s(&file, game, L"rb"))
        return false;
    char marker[4096]{};
    const auto count = std::fread(marker, 1, sizeof(marker) - 1, file);
    const bool read = std::ferror(file) == 0;
    std::fclose(file);
    return read && count && count < sizeof(marker) - 1 &&
           std::strstr(marker, "\"kind\": \"standalone_boot_fixture\"") != nullptr;
}

void RequestNewGame(const ProcessHook& hook, void* manager) noexcept
{
    hook.get_trampoline()(manager);
    static bool attempted{};
    if (attempted || manager != reinterpret_cast<void*>(kFrontEnd))
        return;
    const auto* state = static_cast<const unsigned char*>(manager);
    if (state[kMenuActive] != 1 || state[kLoading] != 0 || state[kDontDraw] != 0 ||
        state[kCurrentScreen] != kMainMenuScreen)
        return;

    attempted = true;
    if (!Standalone() || *reinterpret_cast<const unsigned char*>(kMissionPack) != 0 ||
        !Matches(kStart, 0xA7, 0xF8CF5ED72C16BF9Dull))
    {
        BootMarker("autostart_game_contract_changed");
        return;
    }
    // Same native transition used by accepting the standard new-game menu
    // action. The original game loop owns loading and world initialization.
    reinterpret_cast<StartGame>(kStart)(manager);
    BootMarker(state[kLoading] == 1 ? "autostart_new_game_requested" : "autostart_request_failed");
}

void RequestIntroSkip(const kthook::kthook_naked& hook) noexcept
{
    const auto state = *reinterpret_cast<const unsigned*>(kGameState);
    if ((state != 2 && state != 4) || !Standalone())
        return;
    DWORD foreground{};
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
    if (foreground == GetCurrentProcessId())
        return;
    // This is the original branch for the last intro-skip control. Let the
    // native WinMain state transition execute as if the intro were skipped.
    hook.get_context().flags->ZF = 0;
    BootMarker(state == 2 ? "autostart_logo_skip_requested" : "autostart_intro_skip_requested");
}
} // namespace

bool PrepareNativeAutoStart() noexcept
{
    wchar_t option[4]{};
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_AUTOSTART", option, 4);
    if (!length || length >= 4 || std::wcscmp(option, L"1"))
        return true;
    if (!UserDirectoryRedirected() || !Standalone() || !FixtureMarker())
    {
        BootMarker("autostart_fixture_failed");
        return false;
    }
    if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000 ||
        !Matches(kProcess, 0x3C, 0x4CAEECA790C77823ull) ||
        !Matches(kStart, 0xA7, 0xF8CF5ED72C16BF9Dull) ||
        !Matches(kIntroSkipBranch, 6, 0x6246FC7F40FC3610ull) ||
        world_packets::device_route::Region(reinterpret_cast<void*>(kFrontEnd), 0x15E) != GetModuleHandleW(nullptr) ||
        world_packets::device_route::Region(reinterpret_cast<void*>(kMissionPack), 1) != GetModuleHandleW(nullptr))
    {
        BootMarker("autostart_native_contract_failed");
        return false;
    }
    try
    {
        auto hook = std::make_unique<ProcessHook>(kProcess, &RequestNewGame, false);
        if (!hook->install())
        {
            BootMarker("autostart_menu_hook_failed");
            return false;
        }
        auto intro = std::make_unique<kthook::kthook_naked>(kIntroSkipBranch, &RequestIntroSkip, false);
        if (!intro->install())
        {
            BootMarker("autostart_intro_hook_failed");
            return false;
        }
        intro.release();
        hook.release();
    }
    catch (...)
    {
        BootMarker("autostart_menu_hook_failed");
        return false;
    }
    BootMarker("autostart_menu_hook_ready");
    return true;
}
}
