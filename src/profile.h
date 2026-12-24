#pragma once

#ifdef SAP_PROFILE
#include <windows.h>
#include <atomic>

namespace sap_profile
{
enum Metric { Service, Visible, Lod, Alpha, Grass, Stencil, Text, Show, Wait, Prepare, Validate, State, Select,
              Ranges, Capture, Replay, Early, Played, TextCalls, TextHits, ShowCalls, WaitCalls,
              SummaryCount, ShadowProcess = SummaryCount, WorkerWait, NativeText, NativeShow, Attachment, Count };
enum Event { Trial, SizeSkip, DeviceSkip, LoopSkip, ContractSkip, PipelineSkip, SceneSkip, ObjectSkip,
             MaterialSkip, Eligible, ShortRun, Accepted, BeginJob, StateSkip, Stock, CaptureJob, Matched, Normal, Fast, NoRecorder, ResetPending, CallbacksBusy, RouteLost, Events };
// Absolute QPC marks on the frame owner. A missing hook leaves its mark unset.
struct Marks
{
    long long process{}, stencil{}, show{}, shown{};
};
struct Frame
{
    unsigned event[Events]{};
    long long value[Count]{};
    long long ticks{};
    Marks marks{};
    long long cpu100ns{-1};
    unsigned width{}, height{}, nearby{}, distant{}, paths{};
    unsigned disabled{}, gameFrame{}, sortObjects{}, attachmentQueries{}, textDraws{}, textReuses{};
    unsigned resourceRefs{}, uniqueResources{}, textureRefs{}, textureQueries{};
    float camera[3]{}, heading{};
    bool on{}, detailed{}, recording{}, menu{}, nativeProbe{}, gainValid{};
    unsigned probeStep{};
    double gainPercent{};
};
inline Frame current;
// Monotonic startup landmarks only. Do not initialize file I/O in DllMain.
inline long long installBegin{}, installEnd{}, firstService{};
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
    explicit Timer(Metric m) noexcept : metric(m), start(0)
    {
        if (owner.load(std::memory_order_relaxed) != GetCurrentThreadId()) return;
        const bool continuous = m == Service || m == Show || m == Wait || m == Stencil ||
                                m == ShadowProcess || m == WorkerWait || m == Text || m == NativeText || m == NativeShow || m == Attachment;
        if (current.detailed || (continuous && current.recording)) start = Now();
        if (!start) return;
        auto& marks = current.marks;
        if (m == ShadowProcess && !marks.process) marks.process = start;
        if (m == Stencil && !marks.stencil) marks.stencil = start;
        if (m == Show && !marks.show) marks.show = start;
    }
    ~Timer()
    {
        if (!start) return;
        const auto end = Now();
        current.value[metric] += end - start;
        if (metric == Show) current.marks.shown = end;
    }
};
void Begin(HMODULE module, bool focused, bool on, unsigned width, unsigned height, int nearCount, int farCount,
           unsigned paths) noexcept;
}
#define SAP_TRACE_ADD(field, amount) do { if (sap_profile::current.recording && sap_profile::owner.load(std::memory_order_relaxed) == GetCurrentThreadId()) sap_profile::current.field += (amount); } while (0)
#define SAP_EVENT(name) do { ++sap_profile::current.event[sap_profile::name]; } while (0)
#define SAP_TIME(name) sap_profile::Timer timer##name(sap_profile::name)
#define SAP_COUNT(name) do { if (sap_profile::Active()) ++sap_profile::current.value[sap_profile::name]; } while (0)
#else
#define SAP_TRACE_ADD(field, amount) ((void)0)
#define SAP_EVENT(name) ((void)0)
#define SAP_TIME(name) ((void)0)
#define SAP_COUNT(name) ((void)0)
#endif
