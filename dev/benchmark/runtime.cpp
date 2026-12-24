#include "benchmark_runtime.h"
#ifndef SAP_BENCHMARK_TEST
#include "boot_marker.h"
#include "frame_cost.h"
#endif

#include "features.h"
#ifndef SAP_BENCHMARK_TEST
#include "native_tape.h"
#endif

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <iterator>
#include <vector>

namespace sap_benchmark
{
namespace
{
enum class Mode : unsigned { None, Observe, Probe, HiddenProbe, ReplayPrivate, ReplayHidden };
enum class Completion : unsigned { Complete, FocusLost, RenderFailed, LimitReached, ModeChanged, ClientLoaded, WindowState,
                                   ReplayBoundary };
enum class Measurement : unsigned char { Waiting, Measuring, Ending };
constexpr unsigned maxFrames = 250000;

bool ReplayMode(Mode mode) noexcept { return mode == Mode::ReplayPrivate || mode == Mode::ReplayHidden; }
bool PrivateMode(Mode mode) noexcept { return mode == Mode::Probe || mode == Mode::ReplayPrivate; }
bool HiddenMode(Mode mode) noexcept { return mode == Mode::HiddenProbe || mode == Mode::ReplayHidden; }
bool ReplayAuthorized() noexcept
{
#ifdef SAP_BENCHMARK_TEST
    // Test only the collector state machine, independently of GTA.
    return true;
#else
    return SapBenchReplayAllowed() != FALSE;
#endif
}

struct Options
{
    Mode mode = Mode::None;
    wchar_t output[MAX_PATH]{};
    unsigned duration = 10;
    unsigned warmup = 180;
    bool detailed = false;
    bool validationOnly = false;
};

unsigned ReadNumber(const wchar_t* name, unsigned fallback, unsigned minimum, unsigned maximum) noexcept
{
    wchar_t value[32]{};
    const auto length = GetEnvironmentVariableW(name, value, static_cast<DWORD>(std::size(value)));
    if (!length || length >= std::size(value))
        return fallback;
    wchar_t* end{};
    const auto number = std::wcstoul(value, &end, 10);
    return *end == 0 && number >= minimum && number <= maximum ? number : fallback;
}

bool PrivateDesktop() noexcept
{
    wchar_t name[128]{}, inputName[128]{};
    const auto desktop = GetThreadDesktop(GetCurrentThreadId());
    if (!desktop || !GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), nullptr) ||
        std::wcsncmp(name, L"SAPBench-", 9) != 0)
        return false;
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input)
        return false;
    const bool different = GetUserObjectInformationW(input, UOI_NAME, inputName, sizeof(inputName), nullptr) &&
                           _wcsicmp(name, inputName) != 0;
    CloseDesktop(input);
    return different;
}

Options ReadOptions() noexcept
{
    Options result;
    wchar_t mode[32]{};
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_MODE", mode, static_cast<DWORD>(std::size(mode)));
    if (!length || length >= std::size(mode))
        return result;
    const auto path = GetEnvironmentVariableW(L"SAP_BENCHMARK_OUTPUT", result.output,
                                              static_cast<DWORD>(std::size(result.output)));
    result.validationOnly = !std::wcscmp(mode, L"replay") &&
        ReadNumber(L"SAP_BENCHMARK_VALIDATION", 0, 0, 1) != 0;
    if ((!path && !result.validationOnly) || path >= std::size(result.output) - 5)
        return result;
    if (!std::wcscmp(mode, L"observe"))
        result.mode = Mode::Observe;
    else if (!std::wcscmp(mode, L"probe") && PrivateDesktop())
        result.mode = Mode::Probe;
    else if (!std::wcscmp(mode, L"probe-hidden"))
        result.mode = Mode::HiddenProbe;
    else if (!std::wcscmp(mode, L"replay"))
    {
        wchar_t window[16]{};
        const auto count = GetEnvironmentVariableW(L"SAP_BENCHMARK_WINDOW", window,
                                                    static_cast<DWORD>(std::size(window)));
        if (count && count < std::size(window))
        {
            if (!std::wcscmp(window, L"private") && PrivateDesktop())
                result.mode = Mode::ReplayPrivate;
            else if (!std::wcscmp(window, L"hidden"))
                result.mode = Mode::ReplayHidden;
        }
    }
    result.duration = ReadNumber(L"SAP_BENCHMARK_SECONDS", ReplayMode(result.mode) ? 600u : 10u, 1, 600);
    // The recorded startup preamble warms the real game's caches. An extra
    // fixed frame-count warmup is optional and applied identically to A/B.
    result.warmup = ReadNumber(L"SAP_BENCHMARK_WARMUP", ReplayMode(result.mode) ? 0u : 180u, 0, 100000);
    result.detailed = ReadNumber(L"SAP_BENCHMARK_DETAILED", 0, 0, 1) != 0;
    return result;
}

const Options& Config() noexcept
{
    static const Options options = ReadOptions();
    return options;
}

// Fixed-width little endian schema. No addresses, text or network data.
// The header is written only after completion, with the exact record count.
#pragma pack(push, 1)
struct Header
{
    char magic[8] = {'S','A','P','B','E','N','C','H'};
    unsigned version = 1;
    unsigned recordSize{};
    unsigned count{};
    unsigned mode{};
    unsigned completion{};
    unsigned detailed{};
    long long frequency{};
    unsigned warmup{};
    unsigned rendered{};
};
struct Record
{
    long long ticks{};
    unsigned width{}, height{}, enabled{}, nearby{}, distant{}, paths{};
    unsigned successfulShows{}, failedShows{};
    long long metrics[sap_profile::Count]{};
    unsigned events[sap_profile::Events]{};
    unsigned char states[features::Count]{};
    unsigned char camera[128]{};
};
#pragma pack(pop)
static_assert(sizeof(Header) == 48);
static_assert(sizeof(Record) == 468, "Update the trace version and CLI when the frame layout changes.");
static_assert(sizeof(unsigned) == 4 && sizeof(long long) == 8);

struct Capture
{
    std::vector<Record> frames;
#if defined(SAP_BENCHMARK) && !defined(SAP_BENCHMARK_TEST)
    sap_profile::RigidCounters rigid;
#endif
    long long frequency{}, previous{}, elapsed{};
    unsigned warmup{}, shows{}, failed{}, rendered{};
    bool started{};
    std::atomic<bool> done{};
    std::atomic<Measurement> measurement{Measurement::Waiting};
    bool reserved{};

    bool BeginMeasurement() noexcept
    {
        if (done || !ReplayMode(Config().mode) || !ReplayAuthorized() ||
            measurement.load() != Measurement::Waiting)
            return false;
        previous = 0;
        measurement.store(Measurement::Measuring);
#ifndef SAP_BENCHMARK_TEST
        BootMarker("replay_measurement_begin");
#endif
        return true;
    }

    bool EndMeasurement() noexcept
    {
        if (done || !ReplayMode(Config().mode) || measurement.load() != Measurement::Measuring)
            return false;
        measurement.store(Measurement::Ending);
#ifndef SAP_BENCHMARK_TEST
        BootMarker("replay_measurement_end");
#endif
        return true;
    }

    void Finish(Completion reason) noexcept
    {
        done = true;
#ifndef SAP_BENCHMARK_TEST
        if (Config().detailed) sap_cost::Report(frequency);
        if (rigid.plays)
        {
            char line[192];
            sprintf_s(line, "rigid plays=%u draws=%u batches=%u",
                      rigid.plays, rigid.draws, rigid.batches);
            BootMarker(line);
        }
#endif
#ifndef SAP_BENCHMARK_TEST
        if (ReplayMode(Config().mode))
        {
            constexpr const char* results[] = {"replay_measurement_complete", "replay_measurement_focus_lost",
                "replay_measurement_render_failed", "replay_measurement_limit", "replay_measurement_mode_changed",
                "replay_measurement_client_loaded", "replay_measurement_window_state", "replay_measurement_boundary_failed"};
            BootMarker(results[static_cast<unsigned>(reason)]);
        }
#endif
        if (Config().validationOnly)
            return;
        if (!frequency)
        {
            LARGE_INTEGER value{};
            if (!QueryPerformanceFrequency(&value) || value.QuadPart <= 0)
                return;
            frequency = value.QuadPart;
        }
        const auto& config = Config();
        Header header;
        header.version = 3;
        header.recordSize = sizeof(Record);
        header.count = static_cast<unsigned>(frames.size());
        header.mode = static_cast<unsigned>(config.mode);
        header.completion = static_cast<unsigned>(reason);
        header.detailed = config.detailed;
        header.frequency = frequency;
        header.warmup = warmup;
        header.rendered = rendered;
        wchar_t temporary[MAX_PATH]{};
        if (swprintf_s(temporary, L"%ls.tmp", config.output) < 0)
            return;
        FILE* file{};
        if (_wfopen_s(&file, temporary, L"wbx"))
            return;
        const bool written = std::fwrite(&header, sizeof(header), 1, file) == 1 &&
                             std::fwrite(frames.data(), sizeof(Record), frames.size(), file) == frames.size();
        if (std::fclose(file) == 0 && written)
            MoveFileExW(temporary, config.output, MOVEFILE_WRITE_THROUGH);
    }

    void Frame(const sap_profile::Frame& prior, long long now, bool running, bool enabled,
               unsigned width, unsigned height) noexcept
    {
        if (done)
            return;
        const auto& config = Config();
        const bool replay = ReplayMode(config.mode);
        const auto phase = measurement.load(std::memory_order_relaxed);
        if (config.validationOnly)
        {
            previous = 0;
            shows = failed = 0;
            return;
        }
        if (replay && phase == Measurement::Waiting)
        {
            previous = 0;
            shows = failed = 0;
            return;
        }
        if (replay && phase == Measurement::Measuring && !ReplayAuthorized())
        {
            Finish(Completion::ReplayBoundary);
            return;
        }
        if ((config.mode == Mode::Probe || config.mode == Mode::HiddenProbe) &&
            (GetModuleHandleW(L"samp.dll") || GetModuleHandleW(L"omp-client.dll")))
        {
            Finish(Completion::ClientLoaded);
            return;
        }
        if ((PrivateMode(config.mode) || HiddenMode(config.mode)) && !Probe())
            running = false;
        if (!running)
        {
            if (started || replay)
                Finish(Completion::FocusLost);
            previous = 0;
            warmup = shows = failed = 0;
            return;
        }
        if (!previous)
        {
            if (replay && phase == Measurement::Ending)
            {
                Finish(Completion::ReplayBoundary);
                return;
            }
            LARGE_INTEGER value{};
            if (!frequency && (!QueryPerformanceFrequency(&value) || value.QuadPart <= 0))
                return;
            if (!frequency)
                frequency = value.QuadPart;
            if (!reserved)
            {
                try
                {
                    frames.reserve((std::min)(maxFrames, config.duration * 1000u));
                    reserved = true;
                }
                catch (...)
                {
                    Finish(Completion::LimitReached);
                    return;
                }
            }
            previous = now;
            shows = failed = 0;
            return;
        }
        const auto ticks = now - previous;
        previous = now;
        if (ticks <= 0 || !width || !height || !shows || failed || width != prior.width ||
            height != prior.height || enabled != prior.on)
        {
            if (started || replay)
                Finish(failed || !shows ? Completion::RenderFailed : Completion::ModeChanged);
            warmup = shows = failed = 0;
            return;
        }
        if (warmup < config.warmup)
        {
            ++warmup;
            shows = failed = 0;
            if (replay && phase == Measurement::Ending)
                Finish(Completion::ReplayBoundary);
            return;
        }
        started = true;
        Record record;
        std::copy(std::begin(cameraMatrices), std::end(cameraMatrices), record.camera);
        record.ticks = ticks;
        record.width = width;
        record.height = height;
        record.enabled = enabled;
        record.nearby = prior.nearby;
        record.distant = prior.distant;
        record.paths = prior.paths;
        record.successfulShows = shows;
        record.failedShows = failed;
        std::copy(std::begin(prior.value), std::end(prior.value), record.metrics);
        std::copy(std::begin(prior.event), std::end(prior.event), record.events);
        for (unsigned i = 0; i < features::Count; ++i)
            record.states[i] = features::states[i].load(std::memory_order_relaxed);
        if (frames.size() == frames.capacity() || frames.size() >= maxFrames)
        {
            Finish(Completion::LimitReached);
            return;
        }
        try { frames.push_back(record); }
        catch (...) { Finish(Completion::LimitReached); return; }
#ifndef SAP_BENCHMARK_TEST
        rigid.Add(prior.rigid);
        if (config.detailed) sap_cost::Accept(ticks);
#endif
        elapsed += ticks;
        rendered += shows;
        shows = failed = 0;
        if ((replay && phase == Measurement::Ending) || (!replay && elapsed >= frequency * config.duration))
            Finish(Completion::Complete);
    }
};

Capture capture;
std::atomic<bool> gameWindowQualified{};

BOOL CALLBACK CheckWindow(HWND window, LPARAM parameter) noexcept
{
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(window))
    {
        *reinterpret_cast<bool*>(parameter) = false;
        return FALSE;
    }
    return TRUE;
}
}

bool MeasuringReplay() noexcept
{
    return capture.measurement.load(std::memory_order_relaxed) == Measurement::Measuring;
}

bool ReplayConfigured() noexcept { return ReplayMode(Config().mode); }
bool Active() noexcept { return Config().mode != Mode::None; }
bool ValidationOnly() noexcept { return Config().validationOnly; }
bool Probe() noexcept
{
    const auto mode = Config().mode;
    const bool authorized = !ReplayMode(mode) || ReplayAuthorized() ||
        capture.measurement.load(std::memory_order_relaxed) == Measurement::Ending;
    return (PrivateMode(mode) || HiddenMode(mode)) && gameWindowQualified.load(std::memory_order_relaxed) &&
           !capture.done && authorized;
}
bool Detailed() noexcept { return Config().detailed && !capture.done; }

void UpdateGameWindow(HWND window, bool windowed) noexcept
{
    const auto mode = Config().mode;
    if ((!PrivateMode(mode) && !HiddenMode(mode)) || capture.done)
        return;
    DWORD owner{}, foreground{};
    GetWindowThreadProcessId(window, &owner);
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
    bool qualified = window && windowed && !IsIconic(window) && owner == GetCurrentProcessId() &&
                     foreground != GetCurrentProcessId();
    if (qualified && PrivateMode(mode))
        qualified = PrivateDesktop();
    if (qualified && HiddenMode(mode))
    {
        qualified = !IsWindowVisible(window);
        if (qualified && !EnumWindows(CheckWindow, reinterpret_cast<LPARAM>(&qualified)))
            qualified = false;
    }
    if (!qualified && gameWindowQualified.load(std::memory_order_relaxed))
        capture.Finish(Completion::WindowState);
    gameWindowQualified.store(qualified, std::memory_order_relaxed);
}

void FrameBoundary(const sap_profile::Frame& previous, long long now, bool running, bool enabled,
                   unsigned width, unsigned height) noexcept
{
    capture.Frame(previous, now, running, enabled, width, height);
}

void ShowRaster(bool submitted) noexcept
{
    if (Active() && !capture.done && sap_profile::owner.load(std::memory_order_relaxed) == GetCurrentThreadId())
        ++(submitted ? capture.shows : capture.failed);
}
}

extern "C" BOOL __cdecl SapBenchBeginReplayMeasurement() noexcept
{
    return sap_benchmark::capture.BeginMeasurement() ? TRUE : FALSE;
}

extern "C" BOOL __cdecl SapBenchEndReplayMeasurement() noexcept
{
    return sap_benchmark::capture.EndMeasurement() ? TRUE : FALSE;
}
