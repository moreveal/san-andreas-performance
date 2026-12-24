#include "benchmark_runtime.h"
#include "frame_cost.h"

#include "features.h"

#include <cwchar>

bool TestCosts()
{
    using namespace sap_cost;
    DrawSequence sequence;
    DrawStats stats;
    auto mesh = [&](unsigned resource, unsigned texture, unsigned base, unsigned first) {
        sequence.Material(resource, 0, 4, texture);
        sequence.Draw(stats, 4, base, 0, 12, first, 3);
    };
    mesh(1,2,0,0);
    mesh(1,2,0,9);
    mesh(1,2,1,18);
    mesh(1,3,1,27);
    mesh(2,3,1,36);
    sequence = {};
    mesh(2,3,1,45);
    if (stats.adjacent != 3 || stats.sameTexture != 2 || stats.contiguous != 1) return false;

    auto& state = sap_cost::clock;
    Advance(World, 10);
    Advance(Near, 14);
    Advance(BuildingDraw, 19);
    ++state.calls[BuildingDraw];
    state.draws = stats;
    Advance(Near, 22);
    Boundary(23);
    Accept(99);
    if (state.accepted || state.totalDraws.adjacent) return false;
    Accept(13);
    Boundary(33);
    Accept(10);
    return state.accepted == 2 && state.total[World] == 4 && state.total[Near] == 6 &&
        state.total[BuildingDraw] == 3 && state.total[Service] == 10 &&
        state.totalCalls[BuildingDraw] == 1 && state.totalDraws.adjacent == 3;
}

int wmain(int argc, wchar_t** argv)
{
    if (!TestCosts()) return 11;
    if (argc != 3)
        return 2;
    const bool interrupted = !std::wcscmp(argv[2], L"interrupt");
    const bool replay = !std::wcscmp(argv[2], L"replay");
    if (!interrupted && !replay && std::wcscmp(argv[2], L"complete"))
        return 2;
    if (!SetEnvironmentVariableW(L"SAP_BENCHMARK_MODE", replay ? L"replay" : L"observe") ||
        !SetEnvironmentVariableW(L"SAP_BENCHMARK_WINDOW", L"hidden") ||
        !SetEnvironmentVariableW(L"SAP_BENCHMARK_OUTPUT", argv[1]) ||
        !SetEnvironmentVariableW(L"SAP_BENCHMARK_SECONDS", L"1") ||
        !SetEnvironmentVariableW(L"SAP_BENCHMARK_WARMUP", L"1") ||
        !SetEnvironmentVariableW(L"SAP_BENCHMARK_DETAILED", L"1"))
        return 3;
    // A configured replay can request the initial mode before the private
    // window is ready. It still cannot run input or capture at this point.
    if (sap_benchmark::ReplayConfigured() != replay || sap_benchmark::Probe())
        return 10;
    LARGE_INTEGER hz{};
    if (!QueryPerformanceFrequency(&hz) || hz.QuadPart <= 0)
        return 4;
    sap_profile::owner.store(GetCurrentThreadId());
    sap_profile::Frame prior{};
    prior.width = 1280;
    prior.height = 720;
    prior.on = true;
    prior.value[sap_profile::Service] = hz.QuadPart / 1000;
    prior.event[sap_profile::Trial] = 2;
    prior.nearby = 20;
    prior.distant = 5;
    features::Set(features::Visible, features::Used);
    HWND hidden{};
    if (replay)
    {
        hidden = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
                                 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!hidden)
            return 6;
        sap_benchmark::UpdateGameWindow(hidden, true);
        if (!SapBenchBeginReplayMeasurement())
            return 7;
    }
    auto tick = hz.QuadPart;
    sap_benchmark::FrameBoundary(prior, tick, true, true, prior.width, prior.height);
    const unsigned intervals = replay ? 5 : 3;
    for (unsigned frame = 0; frame < intervals; ++frame)
    {
        sap_benchmark::ShowRaster(true);
        if (replay && frame + 1 == intervals && !SapBenchEndReplayMeasurement())
            return 8;
        tick += hz.QuadPart / 2 + 1;
        const bool running = !(interrupted && frame == 2);
        sap_benchmark::FrameBoundary(prior, tick, running, true, prior.width, prior.height);
    }
    if (hidden)
        DestroyWindow(hidden);
    return GetFileAttributesW(argv[1]) == INVALID_FILE_ATTRIBUTES ? 5 : 0;
}
