#pragma once

#ifdef SAP_PROFILE
#include <windows.h>
#include <atomic>

namespace sap_profile
{
enum Metric { Service, Visible, Lod, Alpha, Grass, Stencil, Text, Show, Wait, Prepare, Validate, State, Select,
              Ranges, Capture, Replay, Early, Played, TextCalls, TextHits, ShowCalls, WaitCalls, Count };
enum Event { Trial, SizeSkip, DeviceSkip, LoopSkip, ContractSkip, PipelineSkip, SceneSkip, ObjectSkip,
             MaterialSkip, Eligible, ShortRun, Accepted, BeginJob, StateSkip, Stock, CaptureJob, Matched, Normal, Fast, NoRecorder, ResetPending, CallbacksBusy, RouteLost, Events };
#ifdef SAP_BENCHMARK
struct RigidCounters
{
    unsigned plays{}, draws{}, batches{}, candidates{}, hardware{}, compact{};
    unsigned long long savedBytes{};
    void Add(const RigidCounters& r) noexcept
    {
        plays += r.plays;
        draws += r.draws;
        batches += r.batches;
        candidates += r.candidates;
        hardware += r.hardware;
        compact += r.compact;
        savedBytes += r.savedBytes;
    }
};
#endif
struct Frame
{
#ifdef SAP_BENCHMARK
    RigidCounters rigid;
#endif
    unsigned event[Events]{};
    long long value[Count]{};
    long long ticks{};
    unsigned width{}, height{}, nearby{}, distant{}, paths{};
    bool on{}, detailed{};
};
inline Frame current;
inline std::atomic<DWORD> owner{};
inline long long Now() noexcept
{
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
inline bool Active() noexcept
{
    return owner.load(std::memory_order_relaxed) == GetCurrentThreadId() && current.detailed;
}
struct Timer
{
    Metric metric;
    long long start;
    explicit Timer(Metric m) noexcept : metric(m), start(Active() ? Now() : 0) {}
    ~Timer() { if (start) current.value[metric] += Now() - start; }
};
void Begin(HMODULE module, bool focused, bool on, unsigned width, unsigned height, int nearCount, int farCount,
           unsigned paths) noexcept;
}
#define SAP_EVENT(name) do { ++sap_profile::current.event[sap_profile::name]; } while (0)
#define SAP_TIME(name) sap_profile::Timer timer##name(sap_profile::name)
#define SAP_COUNT(name) do { if (sap_profile::Active()) ++sap_profile::current.value[sap_profile::name]; } while (0)
#else
#define SAP_EVENT(name) ((void)0)
#define SAP_TIME(name) ((void)0)
#define SAP_COUNT(name) ((void)0)
#endif
