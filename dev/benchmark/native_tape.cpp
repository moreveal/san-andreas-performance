#include "native_tape.h"
#include "checkpoints.h"
#include "offline_transport.h"
#include "boot_marker.h"
#include "runtime_inventory.h"
#include "world_packets/device_route.h"

#include <kthook/kthook.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>

namespace
{
// The supported GTA 1.0 US controller and timer contracts are described by
// Plugin-SDK. Record only the processed local controller and mouse states,
// never arbitrary Windows keyboard text.
constexpr std::uintptr_t kPad = 0xB73458;
constexpr std::uintptr_t kMouse = 0xB73418;
constexpr std::uintptr_t kTimeFrame = 0xB7CB4C;
constexpr std::uintptr_t kTimeSkip = 0xB7CB89;
constexpr std::uintptr_t kUpdatePads = 0x541DD0;
constexpr std::uintptr_t kGetPad = 0x53FB70;
constexpr unsigned limit = 1000000;

enum class Kind : unsigned { Frame = 1, Control };
enum class Completion : unsigned { Complete, HookMissing, DifferentThread, FileError, Capacity, Empty };

#pragma pack(push, 1)
struct Clock
{
    // Contiguous native values: frame counter, FPS, old/nonclipped/current
    // step, slow motion scale, time scale, and millisecond clock history.
    unsigned frame;
    float fps, oldStep, nonclippedStep, step, slowScale, scale;
    unsigned previousNonclipped, previous3, previous2, previous1, previous,
             pauseMilliseconds, nonclippedMilliseconds, milliseconds;
    unsigned char slowMotion, skipProcess, codePause, userPause;
};
struct Control
{
    short currentPad[24], previousPad[24];
    unsigned char currentMouse[20], previousMouse[20];
};
struct FramePayload
{
    Clock clock;
    short padAtFrame[24];
    unsigned char mouseAtFrame[20];
    unsigned backupValid;
};
struct Record
{
    SapBenchInputStamp stamp{};
    unsigned kind{};
    unsigned char value[sizeof(Control)]{};
};
struct Header
{
    char magic[8] = {'S','A','P','C','T','R','L','1'};
    unsigned version = 1;
    unsigned recordSize = sizeof(Record);
    unsigned count{};
    unsigned completion{};
    long long frequency{};
    unsigned frames{}, controls{};
};
#pragma pack(pop)
static_assert(sizeof(SapBenchInputStamp) == 16);
static_assert(sizeof(Clock) == 64);
static_assert(sizeof(Control) == 136);
static_assert(sizeof(FramePayload) == 136);
static_assert(sizeof(Record) == 156);
static_assert(sizeof(Header) == 40);

using PadHook = kthook::kthook_simple<void(__cdecl*)()>;

FILE* file{};
wchar_t destination[MAX_PATH]{}, partial[MAX_PATH]{};
std::array<char, 256 * 1024> buffer{};
Header header;
unsigned nextSequence{};
unsigned smokeFrames{};
std::atomic<DWORD> owner{};
std::atomic<bool> active{}, wrongThread{};
long long origin{};
bool installed{}, padHookInstalled{}, backupAvailable{}, closed{}, gameplayStarted{};

void ApplyControlRecord(const Record& record) noexcept
{
    Control control{};
    std::memcpy(&control, record.value, sizeof(control));
    std::memcpy(reinterpret_cast<void*>(kPad), control.currentPad, sizeof(control.currentPad));
    std::memcpy(reinterpret_cast<void*>(kPad + sizeof(control.currentPad)), control.previousPad, sizeof(control.previousPad));
    std::memcpy(reinterpret_cast<void*>(kMouse), control.currentMouse, sizeof(control.currentMouse));
    std::memcpy(reinterpret_cast<void*>(kMouse + sizeof(control.currentMouse)), control.previousMouse, sizeof(control.previousMouse));
}

const void* ObservedRendererCode() noexcept
{
    namespace route = world_packets::device_route;
    const auto deviceSlot = reinterpret_cast<IDirect3DDevice9**>(0xC97C28);
    if (route::Region(deviceSlot, sizeof(*deviceSlot)) != GetModuleHandleW(nullptr))
        return nullptr;
    const auto table = route::Methods(*deviceSlot);
    return table && route::Region(table[0], 1, true) ? table[0] : nullptr;
}

struct Playback
{
    const Header* tape{};
    const Record* records{};
    unsigned position{}, lastSequence{};
    unsigned coalescedControls{}, repeatedPolls{};
    const Record* lastControl{};
    DWORD thread{};
    SapBenchReplayPump pump{};
    bool active{}, isolated{}, pumping{}, diagnostic{}, alignControls{};
    wchar_t status[MAX_PATH]{};

    void Finish(const char* reason) noexcept
    {
        if (gameplayStarted)
            sap_benchmark::CaptureRuntimeInventory(sap_benchmark::InventoryStage::Completion, ObservedRendererCode());
        const bool transport = sap_benchmark::OfflineTransportIntact();
        const bool networkClean = transport && sap_benchmark::OfflineEndpointsAbsent();
        if (transport && !networkClean && (!std::strcmp(reason, "complete") || !std::strcmp(reason, "native_complete")))
            reason = "unexpected_network_endpoint";
        if ((!std::strcmp(reason, "complete") || !std::strcmp(reason, "native_complete")) &&
            GetEnvironmentVariableW(L"SAP_BENCHMARK_CHECKPOINTS", nullptr, 0) &&
            !sap_benchmark::FinishCheckpoints())
            reason = "functional_checkpoint_failed";
        active = false;
        pump = nullptr;
        if (tape)
            UnmapViewOfFile(tape);
        tape = nullptr;
        records = nullptr;
        FILE* report{};
        if (status[0] && !_wfopen_s(&report, status, L"wx"))
        {
            std::fprintf(report, "{\"kind\":\"native_replay\",\"reason\":\"%s\","
                                 "\"native_records_consumed\":%u,\"last_sequence\":%u,"
                                 "\"network_transport_blocked\":%s,\"server_connection_observed\":%s,"
                                 "\"blocked_network_calls\":%u,\"diagnostic_only\":%s,"
                                 "\"coalesced_control_records\":%u,\"repeated_control_polls\":%u,\"full_replay_validated\":false}\n",
                         reason, position, lastSequence, transport ? "true" : "false",
                         networkClean ? "false" : "null", sap_benchmark::BlockedNetworkCalls(), diagnostic ? "true" : "false",
                         coalescedControls, repeatedPolls);
            std::fclose(report);
        }
    }

    bool Prepare(const wchar_t* path) noexcept;
    const Record* Take(Kind kind) noexcept;
};

Playback replay;

bool CapabilityFreeToken() noexcept
{
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    DWORD isContainer{}, size{};
    alignas(TOKEN_GROUPS) std::array<unsigned char, 512> groups{};
    const bool isolated = GetTokenInformation(token, TokenIsAppContainer, &isContainer, sizeof(isContainer), &size) &&
        isContainer && GetTokenInformation(token, TokenCapabilities, groups.data(), static_cast<DWORD>(groups.size()), &size) &&
        reinterpret_cast<const TOKEN_GROUPS*>(groups.data())->GroupCount == 0;
    CloseHandle(token);
    return isolated;
}

bool Playback::Prepare(const wchar_t* path) noexcept
{
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_REPLAY_STATUS", status, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return false;
    isolated = CapabilityFreeToken() || sap_benchmark::OfflineTransportIntact();
    wchar_t diagnosticFlag[4]{};
    diagnostic = isolated && GetEnvironmentVariableW(L"SAP_BENCHMARK_REPLAY_DIAGNOSTIC", diagnosticFlag, 4) == 1 &&
                 diagnosticFlag[0] == L'1';
    wchar_t localWorldFlag[4]{};
    alignControls = isolated && GetEnvironmentVariableW(L"SAP_BENCHMARK_LOCAL_WORLD", localWorldFlag, 4) == 1 &&
                    localWorldFlag[0] == L'1';
    if (!isolated && (GetModuleHandleW(L"samp.dll") || GetModuleHandleW(L"omp-client.dll")))
    {
        Finish("multiplayer_requires_offline_isolation");
        return false;
    }
    const auto input = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (input == INVALID_HANDLE_VALUE)
    {
        Finish("input_open_failed");
        return false;
    }
    LARGE_INTEGER size{};
    const bool sized = GetFileSizeEx(input, &size) && size.QuadPart >= static_cast<long long>(sizeof(Header)) &&
                       size.QuadPart <= sizeof(Header) + static_cast<long long>(limit) * sizeof(Record);
    const auto mapping = sized ? CreateFileMappingW(input, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    if (mapping)
    {
        tape = static_cast<const Header*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
        CloseHandle(mapping);
    }
    CloseHandle(input);
    const char magic[] = "SAPCTRL1";
    if (!tape || std::memcmp(tape->magic, magic, 8) || tape->version != 1 || tape->recordSize != sizeof(Record) ||
        tape->completion != static_cast<unsigned>(Completion::Complete) || !tape->frames || !tape->controls ||
        tape->frequency <= 0 || tape->count > limit ||
        size.QuadPart != sizeof(Header) + static_cast<long long>(tape->count) * sizeof(Record))
    {
        Finish("invalid_native_tape");
        return false;
    }
    records = reinterpret_cast<const Record*>(reinterpret_cast<const unsigned char*>(tape) + sizeof(Header));
    unsigned previous{}, frames{}, controls{};
    long long previousTicks = -1;
    for (unsigned i = 0; i < tape->count; ++i)
    {
        const auto& record = records[i];
        if (record.stamp.sequence <= previous || record.stamp.sequence == 0xffffffffu ||
            record.stamp.ticks < 0 || record.stamp.ticks < previousTicks ||
            (record.kind != static_cast<unsigned>(Kind::Frame) && record.kind != static_cast<unsigned>(Kind::Control)))
        {
            Finish("invalid_native_order");
            return false;
        }
        if (record.kind == static_cast<unsigned>(Kind::Frame))
        {
            ++frames;
            Clock clock{};
            std::memcpy(&clock, record.value, sizeof(clock));
            if (clock.frame != record.stamp.gameFrame || !std::isfinite(clock.step) ||
                !std::isfinite(clock.nonclippedStep) || !std::isfinite(clock.scale) ||
                !std::isfinite(clock.oldStep) || !std::isfinite(clock.slowScale))
            {
                Finish("invalid_native_clock");
                return false;
            }
        }
        else
        {
            Control control{};
            std::memcpy(&control, record.value, sizeof(control));
            for (const auto* mouse : {control.currentMouse, control.previousMouse})
            {
                float movement[3]{};
                std::memcpy(movement, mouse + 8, sizeof(movement));
                if (!std::isfinite(movement[0]) || !std::isfinite(movement[1]) || !std::isfinite(movement[2]))
                {
                    Finish("invalid_native_mouse");
                    return false;
                }
            }
            ++controls;
        }
        previous = record.stamp.sequence;
        previousTicks = record.stamp.ticks;
    }
    if (frames != tape->frames || controls != tape->controls)
    {
        Finish("inconsistent_native_counts");
        return false;
    }
    active = true;
    return true;
}

const Record* Playback::Take(Kind kind) noexcept
{
    if (!active)
        return nullptr;
    const auto current = GetCurrentThreadId();
    if (!thread)
        thread = current;
    if (current != thread || pumping)
    {
        // A reentrant engine call changes the captured input sequence.
        // Defer unmapping until the outer callback returns.
        if (pumping)
            active = false;
        else
            Finish("unexpected_native_thread");
        return nullptr;
    }
    if (isolated && !sap_benchmark::OfflineTransportIntact() && !CapabilityFreeToken())
    {
        Finish("offline_transport_changed");
        return nullptr;
    }
    if (!isolated && (GetModuleHandleW(L"samp.dll") || GetModuleHandleW(L"omp-client.dll")))
    {
        Finish("multiplayer_requires_offline_isolation");
        return nullptr;
    }
    if (position == tape->count)
    {
        if (pump)
        {
            pumping = true;
            const auto accepted = pump(lastSequence + 1, 0xffffffffu);
            pumping = false;
            Finish(accepted && active ? "complete" : "semantic_tail_failed");
        }
        else
            Finish("native_complete");
        return nullptr;
    }
    const auto& record = records[position];
    if (record.kind != static_cast<unsigned>(kind))
    {
        // A live client occasionally polls its controller twice in a frame.
        // The local-world benchmark preserves the latest recorded input and
        // all event boundaries without requiring the same number of polls.
        if (alignControls && kind == Kind::Frame)
        {
            while (active && position < tape->count && records[position].kind == static_cast<unsigned>(Kind::Control))
            {
                const auto* control = Take(Kind::Control);
                if (!control)
                    return nullptr;
                ApplyControlRecord(*control);
                ++coalescedControls;
            }
            return Take(Kind::Frame);
        }
        if (alignControls && kind == Kind::Control && lastControl)
        {
            ++repeatedPolls;
            return lastControl;
        }
        Finish("native_phase_mismatch");
        return nullptr;
    }
    if (record.stamp.sequence != lastSequence + 1)
    {
        if (!pump)
        {
            Finish("missing_semantic_pump");
            return nullptr;
        }
        pumping = true;
        const auto accepted = pump(lastSequence + 1, record.stamp.sequence - 1);
        pumping = false;
        if (!accepted || !active)
        {
            Finish("semantic_pump_failed");
            return nullptr;
        }
    }
    lastSequence = record.stamp.sequence;
    ++position;
    if (kind == Kind::Control)
        lastControl = &record;
    return &record;
}

long long Counter() noexcept
{
    LARGE_INTEGER tick{};
    QueryPerformanceCounter(&tick);
    return tick.QuadPart;
}

bool Finish(Completion reason) noexcept
{
    if (closed)
        return false;
    active.store(false, std::memory_order_release);
    closed = true;
    if (!file)
        return false;
    header.completion = static_cast<unsigned>(reason);
    const bool saved = std::fseek(file, 0, SEEK_SET) == 0 &&
                       std::fwrite(&header, sizeof(header), 1, file) == 1;
    const bool closedFile = std::fclose(file) == 0;
    file = nullptr;
    return saved && closedFile && MoveFileExW(partial, destination, MOVEFILE_WRITE_THROUGH);
}

bool Stamp(SapBenchInputStamp& stamp) noexcept
{
    if (!active.load(std::memory_order_acquire))
        return false;
    const auto thread = GetCurrentThreadId();
    DWORD expected{};
    owner.compare_exchange_strong(expected, thread, std::memory_order_relaxed);
    if (thread != owner.load(std::memory_order_relaxed))
    {
        // No concurrent calls are expected from the game-thread adapters.
        // The script sees failure and the capture cannot be qualified.
        wrongThread.store(true, std::memory_order_relaxed);
        return false;
    }
    if (wrongThread.load(std::memory_order_relaxed))
    {
        Finish(Completion::DifferentThread);
        return false;
    }
    if (nextSequence == 0xffffffffu)
    {
        Finish(Completion::Capacity);
        return false;
    }
    stamp.sequence = ++nextSequence;
    stamp.gameFrame = *reinterpret_cast<const unsigned*>(kTimeFrame);
    stamp.ticks = Counter() - origin;
    return true;
}

void Append(const Record& record) noexcept
{
    if (header.count == limit)
    {
        Finish(Completion::Capacity);
        return;
    }
    if (std::fwrite(&record, sizeof(record), 1, file) != 1)
    {
        Finish(Completion::FileError);
        return;
    }
    ++header.count;
    if (record.kind == static_cast<unsigned>(Kind::Frame))
        ++header.frames;
    else
        ++header.controls;
}

void CaptureControl(const PadHook& hook) noexcept
{
    hook.get_trampoline()();
    // Menus and video playback may call UpdatePads in a tight loop before
    // the original game reaches its first simulation/render frame.
    if (!gameplayStarted)
        return;
    if (replay.active)
    {
        const auto* record = replay.Take(Kind::Control);
        if (!record)
            return;
        ApplyControlRecord(*record);
        return;
    }
    Record record;
    if (!Stamp(record.stamp))
        return;
    record.kind = static_cast<unsigned>(Kind::Control);
    Control control{};
    std::memcpy(control.currentPad, reinterpret_cast<const void*>(kPad), sizeof(control.currentPad));
    std::memcpy(control.previousPad, reinterpret_cast<const void*>(kPad + sizeof(control.currentPad)),
                sizeof(control.previousPad));
    std::memcpy(control.currentMouse, reinterpret_cast<const void*>(kMouse), sizeof(control.currentMouse));
    std::memcpy(control.previousMouse, reinterpret_cast<const void*>(kMouse + sizeof(control.currentMouse)),
                sizeof(control.previousMouse));
    // The eighth mouse byte is native padding, not an input.
    control.currentMouse[7] = 0;
    control.previousMouse[7] = 0;
    std::memcpy(record.value, &control, sizeof(control));
    Append(record);
}
}

namespace sap_benchmark
{
void InstallNativeCapture() noexcept
{
    wchar_t replayPath[MAX_PATH]{};
    const auto replaySize = GetEnvironmentVariableW(L"SAP_BENCHMARK_REPLAY_NATIVE_TAPE", replayPath, MAX_PATH);
    const bool playing = replaySize && replaySize < MAX_PATH;
    const auto size = GetEnvironmentVariableW(L"SAP_BENCHMARK_NATIVE_TAPE", destination, MAX_PATH);
    if (playing && size)
        return;
    if (playing)
    {
        if (!replay.Prepare(replayPath))
            return;
    }
    else
    {
        if (!size || size >= MAX_PATH - 6 || swprintf_s(partial, L"%ls.part", destination) < 0 ||
            _wfopen_s(&file, partial, L"wbx"))
            return;
        if (std::setvbuf(file, buffer.data(), _IOFBF, buffer.size()) ||
            std::fwrite(&header, sizeof(header), 1, file) != 1)
        {
            Finish(Completion::FileError);
            return;
        }
        LARGE_INTEGER frequency{};
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        {
            Finish(Completion::FileError);
            return;
        }
        header.frequency = frequency.QuadPart;
        origin = Counter();
        wchar_t autostart[4]{}, smoke[12]{};
        if (GetEnvironmentVariableW(L"SAP_BENCHMARK_AUTOSTART", autostart, 4) == 1 && autostart[0] == L'1' &&
            !GetModuleHandleW(L"samp.dll") && !GetEnvironmentVariableW(L"SAP_BENCHMARK_CHECKPOINTS", nullptr, 0) &&
            GetEnvironmentVariableW(L"SAP_BENCHMARK_NATIVE_SMOKE_FRAMES", smoke, 12))
        {
            wchar_t* end{};
            const auto requested = std::wcstoul(smoke, &end, 10);
            if (end && !*end && requested && requested <= 100)
                smokeFrames = requested;
        }
    }
    constexpr unsigned char padEntry[] = {0x8B, 0x44, 0x24, 0x04, 0x69, 0xC0, 0x34, 0x01,
                                           0x00, 0x00, 0x05, 0x58, 0x34, 0xB7, 0x00, 0xC3};
    constexpr unsigned char updateEntry[] = {0x56, 0x57, 0xE9, 0x36, 0x1A, 0xEC, 0xFF, 0xE8,
                                              0xE4, 0xD5, 0xFF, 0xFF, 0x6A, 0x00, 0xE8, 0x2D};
    const auto module = GetModuleHandleW(nullptr);
    const auto* get = reinterpret_cast<const void*>(kGetPad);
    const auto* update = reinterpret_cast<const void*>(kUpdatePads);
    backupAvailable = world_packets::device_route::Region(get, sizeof(padEntry), true) == module &&
        !std::memcmp(get, padEntry, sizeof(padEntry)) &&
        world_packets::device_route::Region(reinterpret_cast<void*>(kPad), 48) == module &&
        world_packets::device_route::Region(reinterpret_cast<void*>(kMouse), 20) == module;
    if (!backupAvailable || world_packets::device_route::Region(update, sizeof(updateEntry), true) != module ||
        std::memcmp(update, updateEntry, sizeof(updateEntry)))
    {
        BootMarker("native_pad_contract_missing");
        if (playing)
            replay.Finish("native_pad_contract_missing");
        else
        {
            // Preserve the semantic tape and the independent frame-clock
            // journal even if a foreign input hook prevents this observer.
            // The footer explicitly disqualifies this as complete capture.
            installed = true;
            active.store(true, std::memory_order_release);
            BootMarker("native_frame_recording_only");
        }
        return;
    }
    try
    {
        auto hook = std::make_unique<PadHook>(kUpdatePads, &CaptureControl, false);
        if (!hook->install())
        {
            BootMarker("native_pad_hook_failed");
            if (playing) replay.Finish("native_pad_hook_failed");
            else
            {
                installed = true;
                active.store(true, std::memory_order_release);
                BootMarker("native_frame_recording_only");
            }
            return;
        }
        installed = true;
        padHookInstalled = true;
        if (!playing)
            active.store(true, std::memory_order_release);
        BootMarker(playing ? "native_input_replay_ready" : "native_input_recording_ready");
        hook.release();
    }
    catch (...)
    {
        if (playing) replay.Finish("native_pad_hook_failed");
        else
        {
            installed = true;
            active.store(true, std::memory_order_release);
            BootMarker("native_frame_recording_only");
        }
    }
}

bool CaptureNativeFrame() noexcept
{
    if (replay.active && !replay.pump)
        return false;
    gameplayStarted = true;
    if (replay.active)
    {
        const auto* record = replay.Take(Kind::Frame);
        if (!record)
            return false;
        Clock clock{};
        std::memcpy(&clock, record->value, sizeof(clock));
        std::memcpy(reinterpret_cast<void*>(kTimeFrame), &clock.frame, sizeof(clock.frame));
        // Preserve actual game FPS feedback. Virtualize the simulation
        // timestep and game clock history rather than the wall-clock timer.
        std::memcpy(reinterpret_cast<void*>(kTimeFrame + 8), &clock.oldStep, 52);
        *reinterpret_cast<unsigned char*>(kTimeSkip - 1) = clock.slowMotion;
        *reinterpret_cast<unsigned char*>(kTimeSkip) = clock.skipProcess;
        *reinterpret_cast<unsigned char*>(0xB7CB48) = clock.codePause;
        *reinterpret_cast<unsigned char*>(0xB7CB49) = clock.userPause;
        return true;
    }
    Record record;
    if (!Stamp(record.stamp))
        return false;
    record.kind = static_cast<unsigned>(Kind::Frame);
    FramePayload payload{};
    auto& clock = payload.clock;
    // The 60-byte contiguous native timer block ends just before the flags.
    std::memcpy(&clock, reinterpret_cast<const void*>(kTimeFrame), 60);
    clock.slowMotion = *reinterpret_cast<const unsigned char*>(kTimeSkip - 1);
    clock.skipProcess = *reinterpret_cast<const unsigned char*>(kTimeSkip);
    clock.codePause = *reinterpret_cast<const unsigned char*>(0xB7CB48);
    clock.userPause = *reinterpret_cast<const unsigned char*>(0xB7CB49);
    if (backupAvailable)
    {
        std::memcpy(payload.padAtFrame, reinterpret_cast<const void*>(kPad), sizeof(payload.padAtFrame));
        std::memcpy(payload.mouseAtFrame, reinterpret_cast<const void*>(kMouse), sizeof(payload.mouseAtFrame));
        payload.mouseAtFrame[7] = 0;
        payload.backupValid = 1;
    }
    std::memcpy(record.value, &payload, sizeof(payload));
    Append(record);
    if (smokeFrames && file)
    {
        std::fflush(file);
        if (header.frames >= smokeFrames && header.controls)
            SapBenchFinishNativeCapture();
    }
    return true;
}
bool NativeInputRecordingActive() noexcept { return active.load(std::memory_order_acquire); }
}

extern "C" BOOL __cdecl SapBenchStamp(SapBenchInputStamp* stamp) noexcept
{
    return stamp && Stamp(*stamp) ? TRUE : FALSE;
}

extern "C" BOOL __cdecl SapBenchBeginCaptureMeasurement() noexcept
{
    if (!active.load(std::memory_order_acquire) && !replay.active)
        return FALSE;
    sap_benchmark::CaptureRuntimeInventory(sap_benchmark::InventoryStage::GameplayBegin, ObservedRendererCode());
    return TRUE;
}

extern "C" BOOL __cdecl SapBenchFinishNativeCapture() noexcept
{
    const auto thread = owner.load(std::memory_order_relaxed);
    if (thread && thread != GetCurrentThreadId())
        return FALSE;
    const bool threaded = wrongThread.load(std::memory_order_relaxed);
    if (gameplayStarted)
        sap_benchmark::CaptureRuntimeInventory(sap_benchmark::InventoryStage::Completion, ObservedRendererCode());
    const bool checkpointOk = !GetEnvironmentVariableW(L"SAP_BENCHMARK_CHECKPOINTS", nullptr, 0) ||
                              sap_benchmark::FinishCheckpoints();
    const bool complete = installed && padHookInstalled && header.frames && header.controls && !threaded && checkpointOk;
    return Finish(complete ? Completion::Complete : threaded ? Completion::DifferentThread :
                  !padHookInstalled ? Completion::HookMissing : Completion::Empty) &&
           complete ? TRUE : FALSE;
}

extern "C" BOOL __cdecl SapBenchReplayAllowed() noexcept
{
    return replay.active && replay.isolated &&
           (sap_benchmark::OfflineTransportIntact() || CapabilityFreeToken()) ? TRUE : FALSE;
}

extern "C" BOOL __cdecl SapBenchSetReplayPump(SapBenchReplayPump pump) noexcept
{
    if (pump && (!replay.active || !replay.isolated))
        return FALSE;
    if (replay.pumping || (replay.thread && replay.thread != GetCurrentThreadId()))
        return FALSE;
    if (pump && replay.pump && replay.pump != pump)
        return FALSE;
    if (!pump && replay.active && replay.position)
    {
        replay.Finish("semantic_pump_unregistered");
        return TRUE;
    }
    replay.pump = pump;
    return TRUE;
}
