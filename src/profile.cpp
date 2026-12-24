#include "world_compat.h"
#include "features.h"
#include "profile.h"
#include "menu.h"
#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <shlobj.h>
#include <numeric>

namespace sap_profile
{
namespace
{
long long frequency, previous, origin;
struct Reads
{
    unsigned long long operations{}, bytes{};
    bool valid{};
};
Reads previousReads;
Reads ReadCounters() noexcept
{
    IO_COUNTERS io{};
    if (!GetProcessIoCounters(GetCurrentProcess(), &io)) return {};
    return {io.ReadOperationCount, io.ReadTransferCount, true};
}
Reads Delta(Reads before, Reads after) noexcept
{
    if (!before.valid || !after.valid || after.operations < before.operations || after.bytes < before.bytes)
        return {};
    return {after.operations-before.operations, after.bytes-before.bytes, true};
}
// Windows CPU accounting is coarse. Use only to classify long stalls.
long long ThreadTime() noexcept
{
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return -1;
    const auto ticks = [](FILETIME t) {
        return (static_cast<long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
    };
    return ticks(kernel) + ticks(user);
}

unsigned randomState = 1729;
wchar_t file[MAX_PATH], fallback[MAX_PATH];
unsigned segment{};
struct Sample
{
    long long ticks, begin, cpu100ns, nativeText, nativeShow;
    Marks marks;
    Reads reads;
    unsigned frame, nearby, lods, paths, objects, attachments, text, hits;
    unsigned resourceRefs, uniqueResources, textureRefs, textureQueries;
    float x, y, z, heading;
    bool detailed, nativeProbe, gainValid;
    unsigned probeStep, usedMask;
    double gainPercent;
    long long attachmentTime;
    long long service, visible, lod, alpha, grass, stencil, textTime, show, wait, process, workerWait;
};
std::atomic<bool> busy{};
struct Window
{
    Frame totals{};
    unsigned char status[features::Count]{};
    long long times[8192];
    Sample rows[8192];
    unsigned run{}, over16{}, over33{}, over50{};
    unsigned frames{}, samples{}, slow{}, stalls{}, dropped{};
    double end{};
    void Add(const Frame& f, Reads reads)
    {
        rows[frames] = {f.ticks, previous, f.cpu100ns, f.value[NativeText], f.value[NativeShow], f.marks, reads,
            f.gameFrame, f.nearby, f.distant, f.paths, f.sortObjects,
            f.attachmentQueries, f.textDraws, f.textReuses,
            f.resourceRefs, f.uniqueResources, f.textureRefs, f.textureQueries, f.camera[0], f.camera[1], f.camera[2], f.heading,
            f.detailed, f.nativeProbe, f.gainValid, f.probeStep, features::frameUses, f.gainPercent, f.value[Attachment],
            f.value[Service], f.value[Visible], f.value[Lod], f.value[Alpha], f.value[Grass],
            f.value[Stencil], f.value[Text], f.value[Show], f.value[Wait], f.value[ShadowProcess], f.value[WorkerWait]};
        times[frames++] = f.ticks;
        totals.disabled = f.disabled;
        run = segment;
        over16 += f.ticks * 100000 > frequency * 1667;
        over33 += f.ticks * 100000 > frequency * 3333;
        over50 += f.ticks * 1000 > frequency * 50;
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
        totals.menu = f.menu;
        if (f.detailed)
        {
            ++samples;
            for (unsigned i = 0; i < SummaryCount; ++i)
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

// Keep frame order separate from the sorted percentile scratch. No disk
// access or number formatting takes place on the render thread.
bool SaveFrames(const wchar_t* summary, const Window& w)
{
    wchar_t path[MAX_PATH]{};
    if (swprintf_s(path, L"%.*ls-frames.csv", int(wcslen(summary) - 4), summary) < 0)
        return false;
    FILE* out{};
    if (_wfopen_s(&out, path, L"a"))
        return false;
    char buffer[32768];
    std::setvbuf(out, buffer, _IOFBF, sizeof(buffer));
    std::fseek(out, 0, SEEK_END);
    if (!std::ftell(out))
        std::fputs("segment,window_end_s,game_frame,frame_ms,on,disabled_mask,width,height,nearby,lods,"
                   "camera_x,camera_y,camera_z,heading,paths,sort_items,attachment_queries,text_calls,text_hits,"
                   "sampled,service_us,visible_us,lod_us,alpha_us,grass_us,stencil_us,text_us,show_us,drain_us,"
                   "resource_refs,unique_resources,texture_refs,texture_queries,shadow_process_us,worker_wait_us,"
                   "process_at_us,stencil_at_us,show_at_us,after_show_us,native_text_us,native_show_us,thread_cpu_ms,process_read_ops,process_read_bytes,"
                   "menu,ab_step,ab_native,ab_percent,attachment_us,used_mask\n", out);
    const auto& t = w.totals;
    for (unsigned i = 0; i < w.frames; ++i)
    {
        const auto& r = w.rows[i];
        std::fprintf(out, "%u,%.6f,%u,%.6f,%d,0x%08X,%u,%u,%u,%u,%.3f,%.3f,%.3f,%.5f,%u,%u,%u,%u,%u,%d",
                     w.run, w.end, r.frame, r.ticks * 1000.0 / frequency, int(t.on), t.disabled, t.width,
                     t.height, r.nearby, r.lods, r.x, r.y, r.z, r.heading, r.paths, r.objects, r.attachments,
                     r.text, r.hits, int(r.detailed));
        const auto us = [](long long v) { return v * 1e6 / frequency; };
        std::fprintf(out, ",%.3f", us(r.service));
        if (r.detailed)
            std::fprintf(out, ",%.3f,%.3f,%.3f,%.3f", us(r.visible), us(r.lod), us(r.alpha), us(r.grass));
        else
            std::fputs(",,,,", out);
        std::fprintf(out, ",%.3f,%.3f,%.3f,%.3f,%u,%u,%u,%u,%.3f,%.3f",
                     us(r.stencil), us(r.textTime), us(r.show), us(r.wait), r.resourceRefs,
                     r.uniqueResources, r.textureRefs, r.textureQueries, us(r.process), us(r.workerWait));
        const auto writeMark = [&](long long mark, bool remaining = false) {
            std::fputc(',', out);
            if (mark >= r.begin && mark <= r.begin + r.ticks)
                std::fprintf(out, "%.3f", us(remaining ? r.begin + r.ticks - mark : mark - r.begin));
        };
        writeMark(r.marks.process);
        writeMark(r.marks.stencil);
        writeMark(r.marks.show);
        writeMark(r.marks.shown, true);
        std::fprintf(out, ",%.3f,%.3f,", us(r.nativeText), us(r.nativeShow));
        if (r.cpu100ns >= 0) std::fprintf(out, "%.4f", r.cpu100ns / 10000.0);
        if (r.reads.valid) std::fprintf(out, ",%llu,%llu", r.reads.operations, r.reads.bytes);
        else std::fputs(",,", out);
        std::fprintf(out, ",%d,%u,%d,", int(t.menu), r.probeStep, int(r.nativeProbe));
        if (r.gainValid) std::fprintf(out, "%.3f", r.gainPercent);
        std::fprintf(out, ",%.3f,0x%08X\n", us(r.attachmentTime), r.usedMask);
    }
    const bool ok = !std::ferror(out);
    return std::fclose(out) == 0 && ok;
}

DWORD WINAPI Save(void* arg)
{
    auto& w = *static_cast<Window*>(arg);
    const auto& t = w.totals;
    std::sort(w.times, w.times + w.frames);
    const auto percentile = [&](unsigned p) { return w.times[(w.frames*p-1)/100] * 1000.0 / frequency; };
    const double seconds = double(t.ticks) / frequency;
    FILE* out = nullptr;
    const bool useTemp = !file[0] || _wfopen_s(&out, file, L"a") != 0;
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
                       "skip_state,stock_total,capture_total,matched_total,normal_total,early_total,no_recorder,reset_pending,callbacks_busy,route_lost,segment,disabled_mask,low_1_fps,over16_67,over33_33,over50,sap_install_ms,install_to_service_ms,service_to_capture_ms,menu,disabled_features\n", out);
        }
        std::fprintf(out, "%.3f,%d,%u,%u,%u,%.6f,%.2f,%.4f,%.4f,%.4f,%.4f,%u,%u,%.2f,%.2f,%u,%u",
                     w.end, int(t.on), t.width, t.height, w.frames, seconds, w.frames/seconds,
                     percentile(50), percentile(95), percentile(99), percentile(100), w.slow, w.stalls,
                     double(t.nearby)/w.frames, double(t.distant)/w.frames, w.samples, w.dropped);
        for (unsigned i = 0; i < SummaryCount; ++i)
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
        const unsigned slowest = (w.frames + 99) / 100;
        const auto tail = std::accumulate(w.times + w.frames - slowest, w.times + w.frames, 0LL);
        std::fprintf(out, ",%u,0x%08X,", w.run, t.disabled);
        if (w.frames >= 100)
            std::fprintf(out, "%.2f", double(frequency) * slowest / tail);
        std::fprintf(out, ",%u,%u,%u,", w.over16, w.over33, w.over50);
        const auto duration = [&](long long from, long long to) {
            if (from && to >= from) std::fprintf(out, "%.3f", (to-from)*1000.0/frequency);
            std::fputc(',', out);
        };
        duration(installBegin, installEnd);
        duration(installEnd, firstService);
        duration(firstService, origin);
        std::fprintf(out, "%d,", int(t.menu));
        for (unsigned i = 0; i < features::Count; ++i)
            if (t.disabled & (1u << i))
                std::fprintf(out, "%s ", features::keys[i]);
        std::fputc('\n', out);
        const bool ok = !std::ferror(out);
        const bool saved = std::fclose(out) == 0 && ok && SaveFrames(useTemp ? fallback : file, w);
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

bool Init()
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
    wchar_t directory[MAX_PATH]{};
    constexpr wchar_t suffix[] = L"\\GTA San Andreas User Files\\SAP";
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, directory)) &&
        wcslen(directory) + std::size(suffix) + wcslen(leaf) + 10 < MAX_PATH)
    {
        wcscat_s(directory, suffix);
        const auto result = SHCreateDirectoryExW(nullptr, directory, nullptr);
        if (result == ERROR_SUCCESS || result == ERROR_ALREADY_EXISTS)
            swprintf_s(file, L"%ls\\%ls", directory, leaf);
    }
    const auto temp = GetTempPathW(MAX_PATH, fallback);
    if (temp && temp + wcslen(leaf) + 10 < MAX_PATH)
        wcscat_s(fallback, leaf);
    else
        fallback[0] = 0;
    if (!file[0] && !fallback[0])
        return false;
    // A queued writer can outlive an ASI loader's last reference.
    HMODULE pinned{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                              reinterpret_cast<LPCWSTR>(&windows), &pinned) != FALSE;
}
} // namespace

void Begin(HMODULE, bool focused, bool on, unsigned width, unsigned height, int nearCount, int farCount,
           unsigned paths) noexcept
{
    const bool requested = sap_menu::recording.load(std::memory_order_relaxed);
    if (!requested && !previous)
        return;
    static const bool ready = Init();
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
    const bool running = requested && focused;
    const auto cpu = running ? ThreadTime() : -1;
    const auto reads = running ? ReadCounters() : Reads{};
    const auto disabled = features::disabledMask.load(std::memory_order_relaxed);
    const bool changed = !running || current.menu != sap_menu::open || current.disabled != disabled || current.on != on || width != current.width || height != current.height;
    auto& w = windows[slot];
    if (previous && !changed && now > previous)
    {
        current.ticks = now - previous;
        current.cpu100ns = current.cpu100ns >= 0 && cpu >= current.cpu100ns ? cpu - current.cpu100ns : -1;
        w.Add(current, Delta(previousReads, reads));
        for (unsigned i = 0; i < 9; ++i)
            passFrames[slot][i] += (current.paths >> i) & 1;
    }
    if (w.frames && (changed || w.totals.ticks >= frequency || w.frames == 8192))
    {
        Publish(now);
        auto& next = windows[slot];
        next.totals = {};
        next.over16 = next.over33 = next.over50 = 0;
        next.frames = next.samples = next.slow = next.stalls = 0;
        if (&next != &w)
            next.dropped = 0;
        for (auto& count : passFrames[slot])
            count = 0;
    }
    if (running && (!previous || changed))
        ++segment;
    features::frameUses = 0;
    previousReads = reads;
    previous = running ? now : 0;
    current = {};
    current.cpu100ns = cpu;
    current.on = on;
    current.menu = sap_menu::open;
    current.disabled = disabled;
    current.recording = running;
    current.width = width;
    current.height = height;
    current.paths = paths;
    current.nearby = nearCount >= 0 && nearCount <= 65535 ? nearCount : 0;
    current.distant = farCount >= 0 && farCount <= 65535 ? farCount : 0;
    randomState = randomState * 1664525u + 1013904223u;
    current.detailed = running && (randomState >> 29) == 0;
}
} // namespace sap_profile
