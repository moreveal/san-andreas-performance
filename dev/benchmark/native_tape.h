#pragma once

#include <windows.h>

namespace sap_benchmark
{
void InstallNativeCapture() noexcept;
bool CaptureNativeFrame() noexcept;
bool NativeInputRecordingActive() noexcept;
}

#pragma pack(push, 1)
struct SapBenchInputStamp
{
    unsigned sequence;
    unsigned gameFrame;
    long long ticks;
};
#pragma pack(pop)

// Private, stable C ABI for the MoonLoader event adapter. No game memory
// addresses or process pointers pass through the journal.
extern "C" __declspec(dllexport) BOOL __cdecl SapBenchStamp(SapBenchInputStamp* stamp) noexcept;
extern "C" __declspec(dllexport) BOOL __cdecl SapBenchBeginCaptureMeasurement() noexcept;
extern "C" __declspec(dllexport) BOOL __cdecl SapBenchFinishNativeCapture() noexcept;
using SapBenchReplayPump = BOOL(__cdecl*)(unsigned firstSequence, unsigned lastSequence);
extern "C" __declspec(dllexport) BOOL __cdecl SapBenchReplayAllowed() noexcept;
extern "C" __declspec(dllexport) BOOL __cdecl SapBenchSetReplayPump(SapBenchReplayPump pump) noexcept;
