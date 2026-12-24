#include "world_compat.h"
#include "features.h"
#include "profile.h"
#include "menu.h"
#ifdef SAP_BENCHMARK
#include "benchmark_runtime.h"
#include "frame_tuning.h"
#include "boot_marker.h"
#include "frame_cost.h"
#include "native_tape.h"
#endif
#include <algorithm>
#include <cstdio>
#include <cwchar>

namespace sap_profile
{
namespace
{
long long frequency, previous, origin;
unsigned randomState = 1729;
wchar_t file[MAX_PATH], fallback[MAX_PATH];
std::atomic<bool> busy{};
struct Window
{
    Frame totals{};
    unsigned char status[features::Count]{};
    long long times[8192];
    unsigned frames{}, samples{}, slow{}, stalls{}, dropped{};
    double end{};
    void Add(const Frame& f)
    {
        times[frames++] = f.ticks;
        for (unsigned i = 0; i < Events; ++i)
            totals.event[i] += f.event[i];
        totals.ticks += f.ticks;
        slow += f.ticks * 1000 > 8 * frequency;
        stalls += f.ticks * 1000 > 33 * frequency;
        totals.nearby += f.nearby;
        totals.distant += f.distant;
        totals.width = f.width;
        totals.height = f.height;
        totals.on = f.on;
        if (f.detailed)
        {
            ++samples;
            for (unsigned i = 0; i < Count; ++i)
                totals.value[i] += f.value[i];
        }
    }
};
Window windows[2];
unsigned slot;
unsigned passFrames[2][9];
constexpr char header[] =
    "end_s,on,width,height,frames,seconds,fps,p50_ms,p95_ms,p99_ms,max_ms,over8,over33,nearby,lods,samples,dropped,"
    "service_us,visible_hook_us,lod_hook_us,alpha_hook_us,grass_us,stencil_hook_us,text_us,show_us,drain_us,"
    "prepare_us,validate_us,state_us,select_us,ranges,captures,replay_candidates,early_started,normal_started,"
    "text_calls,text_hits,show_calls,drain_calls,world_pct,lod_pct,alpha_pct,grass_pct,stencil_pct,"
    "world_early_pct,lod_early_pct,alpha_early_pct,packed_pct,world_install,contract_address,packet_install";

DWORD WINAPI Save(void* arg)
{
    auto& w = *static_cast<Window*>(arg);
    const auto& t = w.totals;
    std::sort(w.times, w.times + w.frames);
    const auto percentile = [&](unsigned p) { return w.times[(w.frames*p-1)/100] * 1000.0 / frequency; };
    const double seconds = double(t.ticks) / frequency;
    FILE* out = nullptr;
    const bool useTemp = _wfopen_s(&out, file, L"a") != 0;
    if (useTemp && fallback[0])
        _wfopen_s(&out, fallback, L"a");
    if (out)
    {
        std::fseek(out, 0, SEEK_END);
        if (!std::ftell(out))
        {
            std::fputs(header, out);
            for (const auto* key : features::keys)
                std::fprintf(out, ",status_%s", key);
            std::fputs(",asset_reason,asset_destination,asset_mask,asset_page,"
                       "trials,skip_size,skip_device,skip_loop,skip_contract,skip_pipeline,skip_scene,"
                       "skip_object,skip_material,eligible_objects,short_runs,accepted_runs,begin_total,"
                       "skip_state,stock_total,capture_total,matched_total,normal_total,early_total,no_recorder,reset_pending,callbacks_busy,route_lost\n", out);
        }
        std::fprintf(out, "%.3f,%d,%u,%u,%u,%.6f,%.2f,%.4f,%.4f,%.4f,%.4f,%u,%u,%.2f,%.2f,%u,%u",
                     w.end, int(t.on), t.width, t.height, w.frames, seconds, w.frames/seconds,
                     percentile(50), percentile(95), percentile(99), percentile(100), w.slow, w.stalls,
                     double(t.nearby)/w.frames, double(t.distant)/w.frames, w.samples, w.dropped);
        for (unsigned i = 0; i < Count; ++i)
            if (w.samples)
                std::fprintf(out, ",%.4f", double(t.value[i])/w.samples * (i < Ranges ? 1e6/frequency : 1.0));
            else
                std::fputc(',', out);
        for (auto count : passFrames[&w - windows])
            std::fprintf(out, ",%.2f", 100.0 * count / w.frames);
        std::fprintf(out, ",%s,%X,%d", sap_menu::world, sap_menu::region, int(sap_menu::packets));
        for (auto value : w.status)
            std::fprintf(out, ",%s", features::labels[value]);
        const auto& report = world_compat::report;
        std::fprintf(out, ",%s,%s,%X,%lX", report.reason, report.destination,
                     report.mismatches, report.protection);
        for (auto value : t.event)
            std::fprintf(out, ",%u", value);
        std::fputc('\n', out);
        const bool ok = !std::ferror(out);
        const bool saved = std::fclose(out) == 0 && ok;
        sap_menu::logging.store(saved ? (useTemp ? 2 : 1) : -1);
    }
    else
    {
        sap_menu::logging.store(-1);
    }
    busy.store(false, std::memory_order_release);
    return 0;
}

void Publish(long long now)
{
    auto& w = windows[slot];
    if (!w.frames)
        return;
    if (!busy.exchange(true, std::memory_order_acq_rel))
    {
        w.end = double(now - origin)/frequency;
        for (unsigned i = 0; i < features::Count; ++i)
            w.status[i] = features::states[i].load(std::memory_order_relaxed);
        if (QueueUserWorkItem(Save, &w, WT_EXECUTEDEFAULT))
        {
            slot ^= 1;
            return;
        }
        busy.store(false, std::memory_order_release);
    }
    w.dropped += w.frames;
}

bool Init(HMODULE module)
{
    LARGE_INTEGER hz{};
    if (!QueryPerformanceFrequency(&hz) || !hz.QuadPart)
        return false;
    frequency = hz.QuadPart;
    wchar_t leaf[80];
    SYSTEMTIME time{};
    GetLocalTime(&time);
    swprintf_s(leaf, L"SAP-%04u%02u%02u-%02u%02u%02u-%lu.csv", time.wYear, time.wMonth, time.wDay,
               time.wHour, time.wMinute, time.wSecond, GetCurrentProcessId());
    WideCharToMultiByte(CP_UTF8, 0, leaf, -1, sap_menu::filename, 80, nullptr, nullptr);
    const auto length = GetModuleFileNameW(module, file, MAX_PATH);
    auto* slash = length && length < MAX_PATH ? std::wcsrchr(file, L'\\') : nullptr;
    const auto temp = GetTempPathW(MAX_PATH, fallback);
    if (temp && temp + wcslen(leaf) < MAX_PATH)
        wcscat_s(fallback, leaf);
    else
        fallback[0] = 0;
    if (slash && slash - file + 1 + wcslen(leaf) < MAX_PATH)
    {
        slash[1] = 0;
        wcscat_s(file, leaf);
    }
    else if (fallback[0])
        wcscpy_s(file, fallback);
    else
        return false;
    // A queued writer can outlive an ASI loader's last reference.
    HMODULE pinned{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                              reinterpret_cast<LPCWSTR>(&windows), &pinned) != FALSE;
}
} // namespace

void Begin(HMODULE module, bool focused, bool on, unsigned width, unsigned height, int nearCount, int farCount,
           unsigned paths) noexcept
{
#ifdef SAP_BENCHMARK
    if (sap_benchmark::Active())
    {
        if (!owner.load())
            owner.store(GetCurrentThreadId());
        if (owner.load() != GetCurrentThreadId())
            return;
        const auto now = Now();
        if (frame_tuning::probePackets == 3)
        {
            static unsigned n;
            static long long last;
            static Frame totals;
            if (!last) last = now;
            for (unsigned i = 0; i < Count; ++i) totals.value[i] += current.value[i];
            for (unsigned i = 0; i < Events; ++i) totals.event[i] += current.event[i];
            if (++n % 40 == 0)
            {
                LARGE_INTEGER hz{};
                QueryPerformanceFrequency(&hz);
                const double ms = 1000.0 / (40 * hz.QuadPart);
                char line[256];
                sprintf_s(line, "phase=%u frame=%u ms=%.2f visible=%.2f lod=%.2f prep=%.2f state=%.2f show=%.2f normal=%u early=%u",
                          frame_tuning::probePhase, n, (now-last)*ms, totals.value[Visible]*ms, totals.value[Lod]*ms,
                          totals.value[Prepare]*ms, totals.value[State]*ms, totals.value[Show]*ms, totals.event[Normal], totals.event[Fast]);
                sap_benchmark::BootMarker(line);
                totals = {};
                last = now;
                frame_tuning::probePhase = (frame_tuning::probePhase+1)%4;
            }
        }
        if (sap_benchmark::Detailed()) sap_cost::Boundary(now);
        sap_benchmark::FrameBoundary(current, now, focused, on, width, height);
        current = {};
        current.on = on;
        current.width = width;
        current.height = height;
        current.nearby = nearCount >= 0 && nearCount <= 65535 ? nearCount : 0;
        current.distant = farCount >= 0 && farCount <= 65535 ? farCount : 0;
        current.paths = paths;
        current.detailed = focused && (sap_benchmark::Detailed() || frame_tuning::probePackets == 3);
        return;
    }
    if (sap_benchmark::NativeInputRecordingActive())
    {
        current = {};
        current.on = on;
        return;
    }
#endif
    static const bool ready = Init(module);
    if (!ready)
    {
        sap_menu::logging.store(-1);
        return;
    }
    if (!owner.load())
        owner.store(GetCurrentThreadId());
    if (owner.load() != GetCurrentThreadId())
        return;
    const auto now = Now();
    if (!origin)
        origin = now;
    const bool running = focused;
    const bool changed = !running || current.on != on || width != current.width || height != current.height;
    auto& w = windows[slot];
    if (previous && !changed && now > previous && now - previous < frequency * 5)
    {
        current.ticks = now - previous;
        w.Add(current);
        for (unsigned i = 0; i < 9; ++i)
            passFrames[slot][i] += (current.paths >> i) & 1;
    }
    if (w.frames && (changed || w.totals.ticks >= frequency || w.frames == 8192 || now - previous >= frequency * 5))
    {
        Publish(now);
        auto& next = windows[slot];
        next.totals = {};
        next.frames = next.samples = next.slow = next.stalls = 0;
        if (&next != &w)
            next.dropped = 0;
        for (auto& count : passFrames[slot])
            count = 0;
    }
    previous = running ? now : 0;
    current = {};
    current.on = on;
    current.width = width;
    current.height = height;
    current.paths = paths;
    current.nearby = nearCount >= 0 && nearCount <= 65535 ? nearCount : 0;
    current.distant = farCount >= 0 && farCount <= 65535 ? farCount : 0;
    randomState = randomState * 1664525u + 1013904223u;
    current.detailed = running && (randomState >> 29) == 0;
}
} // namespace sap_profile
