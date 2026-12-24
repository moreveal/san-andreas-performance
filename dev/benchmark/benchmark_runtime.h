#pragma once

#include "profile.h"

namespace sap_benchmark
{
// All calls belong to the game/render thread. A private build behaves like
// SAP_PROFILE unless the benchmark environment is explicitly configured.
bool ReplayConfigured() noexcept;
bool MeasuringReplay() noexcept;
inline unsigned char cameraMatrices[128]{};
inline bool instrumentationOnly = false;
inline constexpr unsigned replayWidth = 2560, replayHeight = 1440;
bool Active() noexcept;
bool Probe() noexcept;
bool Detailed() noexcept;
bool ValidationOnly() noexcept;
void UpdateGameWindow(HWND gameWindow, bool windowed) noexcept;
void FrameBoundary(const sap_profile::Frame& previous, long long now,
                   bool running, bool enabled, unsigned width, unsigned height) noexcept;
void ShowRaster(bool submitted) noexcept;
}

#if defined(SAP_BENCHMARK) || defined(SAP_BENCHMARK_TEST)
extern "C" __declspec(dllexport) BOOL __cdecl SapBenchBeginReplayMeasurement() noexcept;
extern "C" __declspec(dllexport) BOOL __cdecl SapBenchEndReplayMeasurement() noexcept;
#endif
