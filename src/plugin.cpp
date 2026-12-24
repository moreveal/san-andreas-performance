#include "features.h"
#include "rw_cpu.h"
#include "menu.h"
#include "profile.h"
#ifdef SAP_BENCHMARK
#include "benchmark_runtime.h"
#include "samp_inputs.h"
#include "native_tape.h"
#include "boot_marker.h"
#include "frame_cost.h"
#include "checkpoints.h"
#include "offline_transport.h"
#include "user_directory.h"
#include "record_config.h"
#include "game_window.h"
#include "game_start.h"
#endif
#include <windows.h>
#include <xmmintrin.h>
#ifdef SAP_PROFILE
#include <d3d9.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>

#include "alpha_order.h"
#include "audio_runtime.h"
#include "collision.h"
#include "grass.h"
#include "ped_scan.h"
#include "performance_mode.h"
#include "frame_tuning.h"
#include "prelight.h"
#include "presentation.h"
#include "samp_text.h"
#include "samp_objects.h"
#include "settings.h"
#include "stencil.h"
#include "stencil_render.h"
#include "stencil_worker.h"
#include "weather_emission.h"
#include "world_layer.h"
#include "world_packets/device_route.h"
#include "world_scan.h"

namespace
{
using performance::enabled;
using stencil::Edge;
using stencil::EdgeIndex;
using stencil::ShadowObject;
using stencil::Vec3;

static_assert(sizeof(void*) == 4 && sizeof(Edge) == 4 && sizeof(Vec3) == 12);

constexpr unsigned kCaptureEdges = 8192;
constexpr unsigned kWorldVertices = 2048;
constexpr unsigned kSideVertices = 16384;
constexpr unsigned kBatchSize = 8;
constexpr unsigned kMinFaces = 256;

struct Job
{
    std::array<Edge, kCaptureEdges> recorded;
    std::array<Edge, kCaptureEdges> visible;
    std::array<Vec3, kWorldVertices> world;
    std::array<Vec3, kSideVertices> sides;
    EdgeIndex index;
    PTP_WORK work = nullptr;
    std::atomic<bool> claimed{false};
    unsigned records = 0;
    unsigned worldCount = 0;
    unsigned room = 0;
    unsigned finished = 0;
    Vec3 extrusion{};
    unsigned mxcsr = 0;
    ShadowObject* destination = nullptr;
    Vec3* vertices = nullptr;
    unsigned capCount = 0;
    bool wholeVolume = false;
    stencil::VolumeWorker volume;
};

struct Capture
{
    Job& job;
    Edge* list = nullptr;
    std::uint16_t* count = nullptr;
    bool aborted = false;
};

using Process = bool(__cdecl*)(void* camera);
using BuildObject = bool(__cdecl*)(ShadowObject*, void* camera);

std::uintptr_t imageBase = 0;
HMODULE pluginModule = nullptr;
constexpr auto kObjectRva = 0x310310;
constexpr auto kProcessRva = 0x311D90;
constexpr auto kEdgeRva = 0x30FA70;
constexpr std::uintptr_t kModelLookupRva = 0x135300;
constexpr auto kWorldScratchRva = 0x86A178;
constexpr auto kSunRva = 0x4D5244;
std::uintptr_t nativeEdge = 0;
std::uintptr_t spriteInitTarget = 0;
HMODULE audioModule = nullptr;
bool edgeCompatible = false;

template <std::size_t Size>
struct CodeSnapshot
{
    void Capture(std::uintptr_t rva) noexcept
    {
        std::memcpy(bytes.data(), reinterpret_cast<const void*>(imageBase + rva), Size);
    }

    bool Matches(std::uintptr_t rva) const noexcept
    {
        return std::memcmp(bytes.data(), reinterpret_cast<const void*>(imageBase + rva), Size) == 0;
    }

    std::array<std::uint8_t, Size> bytes;
};

CodeSnapshot<0x6B> edgeCode;
constexpr auto kReferencePruneRva = 0x171A90;
constexpr auto kReferenceRegisterRva = 0x171B70;
constexpr auto kPedClearCallRva = 0x1FFA4E;
constexpr auto kPedRegisterLoopRva = 0x1FFDAC;
CodeSnapshot<0x3E> referencePruneCode;
CodeSnapshot<0x142> referenceRegisterCode;
CodeSnapshot<5> pedClearCallCode;
CodeSnapshot<0x39> pedRegisterLoopCode;
bool pedPruneCompatible = false;
constexpr auto kScanResetRva = 0x163470;
constexpr auto kScanResetBodyRva = kScanResetRva + 5;
constexpr auto kScanResetThunkRva = 0x8258;
CodeSnapshot<0x89> scanResetBody;
CodeSnapshot<10> scanResetThunk;
bool scanResetUsesThunk = false;

struct VolumeRoutine
{
    std::uintptr_t rva;
    std::size_t size;
    std::uint64_t hash;
};

constexpr VolumeRoutine kVolumeRoutines[] = {
    {0x19B920, 0xCE, 0x828BD558AFEEE747ull}, {0x19C890, 0x7C, 0x05882882B4E99D90ull},
    {0x00F640, 0x5B, 0x8B7B245EDA0290A1ull}, {0x19ACD0, 0x16, 0x4FD151109FFF69CAull},
    {0x40D440, 0x9A, 0x6BAE93F9F6F61A83ull}, {0x40D570, 0x89, 0xAAB6A98D44226050ull},
    {0x14EEF0, 0x4F, 0xDA996405DFFFC5C2ull}, {0x19B8B0, 0x6C, 0xBD4AE228055E3639ull},
    {0x3F18A0, 0xF, 0xD5901E7F71ABF4CFull},  {0x3EDD60, 0x26, 0xAD26B17F6E98C78Aull}};

constexpr std::size_t VolumeRoutineBytes() noexcept
{
    std::size_t total = 0;
    for (const auto& routine : kVolumeRoutines)
        total += routine.size;
    return total;
}

struct Batch
{
    std::array<Job, kBatchSize> jobs;
    TP_CALLBACK_ENVIRON environment;
    PTP_POOL pool = nullptr;
    unsigned count = 0;
    bool wholeVolumes = false;
    bool cacheableLight = false;
    unsigned observedLight = 0;
    std::array<Vec3, 4> lastSun{};
    stencil::VolumeCache volumeCache;
    CodeSnapshot<0x7D4> objectCode;
    CodeSnapshot<0x118> processCode;
    CodeSnapshot<0x82A> buildingCode;
    CodeSnapshot<0x31> modelLookupCode;
    std::array<std::uint8_t, VolumeRoutineBytes()> volumeCode;
};

thread_local Capture* capture = nullptr;
thread_local Batch* frame = nullptr;
thread_local std::unique_ptr<EdgeIndex> mainIndex;
thread_local const Edge* lastList = nullptr;
thread_local const std::uint16_t* lastCount = nullptr;
thread_local unsigned expectedCount = 0;
INIT_ONCE workerSetup = INIT_ONCE_STATIC_INIT;
Batch* workerBatch = nullptr;
SRWLOCK batchLock = SRWLOCK_INIT;

bool WorkerSitesStillMatch() noexcept;
bool NativeVolumeKernelMatches() noexcept;
bool WorkerCodeUnchanged(Batch& batch) noexcept;

void ValidateShadowEdges() noexcept
{
    if (nativeEdge)
        edgeCompatible = edgeCode.Matches(kEdgeRva);
}

bool VolumeMathIsSupported() noexcept
{
    const auto engine = *reinterpret_cast<const std::uintptr_t*>(0xC97B24);
    const auto vectors = *reinterpret_cast<const unsigned*>(0xC97934);
    return engine && vectors <= 0x10000 && *reinterpret_cast<const std::uintptr_t*>(engine + vectors + 8) == 0x80D570 &&
           *reinterpret_cast<const std::uint32_t*>(0x858B34) == 0x42700000 && // extrusion length
           *reinterpret_cast<const std::uint32_t*>(0x858B50) == 0 &&          // facing threshold
           *reinterpret_cast<const std::uint32_t*>(0x858B88) == 0x3C000000;   // vertex scale
}

void Run(Job& job) noexcept
{
    if (job.wholeVolume)
    {
        job.volume.Build();
        return;
    }

    job.index.Reset();
    std::uint16_t edges = 0;
    for (unsigned i = 0; i < job.records; ++i)
        job.index.Toggle(job.visible.data(), edges, job.recorded[i]);

    const auto mxcsr = _mm_getcsr();
    _mm_setcsr(job.mxcsr);
    job.finished =
        stencil::BuildSides(job.visible.data(), edges, job.world.data(), job.extrusion, job.sides.data(), job.room);
    _mm_setcsr(mxcsr);
}

void CALLBACK WorkCallback(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept
{
    auto& job = *static_cast<Job*>(context);
    if (!job.claimed.exchange(true, std::memory_order_acq_rel))
        Run(job);
}

void SubmitShadowJob(Batch& batch, Job& job) noexcept
{
    if (batch.count++ != 0)
    {
        job.claimed.store(false, std::memory_order_release);
        features::UsedOnce(features::Workers);
        SubmitThreadpoolWork(job.work);
    }
}

BOOL CALLBACK ConfigureWorkers(PINIT_ONCE, void*, void**) noexcept
{
    const auto setting = settings::Read(pluginModule, L"Shadows", L"WorkerThreads", L"StencilShadowFix.ini");
    if ((setting != 1 && setting != settings::unspecified) || !WorkerSitesStillMatch())
        return TRUE;

    DWORD_PTR affinity = 0;
    DWORD_PTR systemAffinity = 0;
    unsigned workerCount = 3;
    if (GetProcessAffinityMask(GetCurrentProcess(), &affinity, &systemAffinity) && affinity)
    {
        unsigned available = 0;
        while (affinity && available < workerCount + 1)
        {
            affinity &= affinity - 1;
            ++available;
        }
        workerCount = available - 1;
    }
    if (!workerCount)
        return TRUE;

    auto batch = std::unique_ptr<Batch>(new (std::nothrow) Batch);
    if (!batch)
        return TRUE;
    if (NativeVolumeKernelMatches())
    {
        batch->wholeVolumes = std::all_of(batch->jobs.begin(), batch->jobs.end(), [](auto& job) {
            return job.volume.Initialize(job.recorded.data(), job.world.data(), job.sides.data(), kSideVertices);
        });
    }
    batch->objectCode.Capture(kObjectRva);
    batch->processCode.Capture(kProcessRva);
    if (batch->wholeVolumes)
    {
        batch->buildingCode.Capture(0x30FAE0);
        batch->modelLookupCode.Capture(kModelLookupRva);
        auto* saved = batch->volumeCode.data();
        for (const auto& routine : kVolumeRoutines)
        {
            std::memcpy(saved, reinterpret_cast<const void*>(imageBase + routine.rva), routine.size);
            saved += routine.size;
        }
    }
    batch->pool = CreateThreadpool(nullptr);
    if (!batch->pool)
        return TRUE;

    InitializeThreadpoolEnvironment(&batch->environment);
    SetThreadpoolThreadMaximum(batch->pool, workerCount);
    SetThreadpoolCallbackPool(&batch->environment, batch->pool);
    for (auto& job : batch->jobs)
    {
        job.work = CreateThreadpoolWork(WorkCallback, &job, &batch->environment);
        if (!job.work)
        {
            for (auto& previous : batch->jobs)
                if (previous.work)
                    CloseThreadpoolWork(previous.work);
            CloseThreadpool(batch->pool);
            DestroyThreadpoolEnvironment(&batch->environment);
            return TRUE;
        }
    }
    workerBatch = batch.release();
    return TRUE;
}

void AbortCapture(Capture& state) noexcept
{
    if (state.list)
    {
        for (unsigned i = 0; i < state.job.records; ++i)
            stencil::ToggleLinear(state.list, *state.count, state.job.recorded[i]);
    }
    state.aborted = true;
}

unsigned __cdecl Toggle(Edge* list, std::uint16_t* count, unsigned a, unsigned b) noexcept
{
    const Edge edge{static_cast<std::uint16_t>(a), static_cast<std::uint16_t>(b)};
    if (capture)
    {
        auto& state = *capture;
        if (!state.aborted)
        {
            auto& job = state.job;
            if (!state.list)
            {
                state.list = list;
                state.count = count;
            }
            if (state.list == list && state.count == count && *count == 0 && a < kWorldVertices && b < kWorldVertices &&
                job.records < job.recorded.size())
            {
                job.recorded[job.records++] = edge;
                const auto vertex = (a > b ? a : b) + 1;
                if (job.worldCount < vertex)
                    job.worldCount = vertex;
                return 0; // All six call sites discard EAX.
            }
            AbortCapture(state);
        }
        return stencil::ToggleLinear(list, *count, edge);
    }

    if (*count == 0)
    {
        if (!mainIndex)
            mainIndex.reset(new (std::nothrow) EdgeIndex);
        if (mainIndex)
            mainIndex->Reset();
        lastList = list;
        lastCount = count;
        expectedCount = 0;
    }
    if (!mainIndex || lastList != list || lastCount != count || expectedCount != *count)
        return stencil::ToggleLinear(list, *count, edge);

    features::UsedOnce(features::Edges);
    const auto slot = mainIndex->Toggle(list, *count, edge);
    expectedCount = *count;
    return slot;
}

__declspec(naked) void EdgeHook()
{
    // Original ABI is ECX = edges, EDX = count, DI = A, [ESP+4] = B.
    // The next edge call can reuse ECX and EDX without reloading them.
    __asm
    {
        cmp dword ptr [enabled], 0
        je original
        cmp byte ptr [edgeCompatible], 0
        je original
        movzx eax, word ptr [esp+4]
        push ecx
        push edx
        push eax
        movzx eax, di
        push eax
        push edx
        push ecx
        call Toggle
        add esp, 16
        pop edx
        pop ecx
        ret
    original:
        jmp dword ptr [nativeEdge]
    }
}

bool HasParallelVolumes(const ShadowObject* object) noexcept
{
    // The game rebuilds one of four groups of static objects each frame.
    // Only count upcoming objects that belong to this call's group.
    unsigned position = 0;
    unsigned count = 0;
    unsigned faces = 0;
    for (; object; object = object->next)
    {
        if (object->type != 1 || (position++ & 3) != 0 || !stencil::VolumeWorker::CanStage(*object, kSideVertices))
            continue;
        ++count;
        faces += object->faces;
        if (count >= 2 && faces >= 1024)
            return true;
    }
    return false;
}

bool __cdecl ObjectHook(ShadowObject* object, void* camera) noexcept
{
    const auto original = reinterpret_cast<BuildObject>(imageBase + kObjectRva);
    if (capture)
    {
        auto* outer = capture;
        if (!outer->aborted)
            AbortCapture(*outer);
        capture = nullptr;
        const auto result = original(object, camera);
        capture = outer;
        return result;
    }
    if (!frame || object->type != 1 || !object->vertices || !camera)
        return original(object, camera);

    if (frame->wholeVolumes)
    {
        if (object->faces < 32 || object->capacity > kSideVertices)
            return original(object, camera);
        const auto canQueue = frame->count < frame->jobs.size() &&
                              stencil::VolumeWorker::CanStage(*object, kSideVertices) &&
                              (frame->count != 0 || HasParallelVolumes(object));
        if (!frame->cacheableLight && !canQueue)
            return original(object, camera);

        const auto sun = *reinterpret_cast<const Vec3*>(imageBase + kSunRva);
        stencil::VolumeInput input;
        if (!stencil::VolumeWorker::Describe(*object, sun, input))
            return original(object, camera);
        if (frame->cacheableLight && frame->volumeCache.Restore(*object, input))
            return true;

        if (canQueue)
        {
            auto& job = frame->jobs[frame->count];
            if (job.volume.Stage(*object, input))
            {
                job.wholeVolume = true;
                job.destination = object;
                SubmitShadowJob(*frame, job);
                return true;
            }
        }

        const auto result = original(object, camera);
        if (result && frame->cacheableLight)
            frame->volumeCache.Remember(*object, input);
        return result;
    }

    if (frame->count >= frame->jobs.size() || object->faces < kMinFaces)
        return original(object, camera);
    const auto* world = *reinterpret_cast<const Vec3* const*>(imageBase + kWorldScratchRva);
    if (!world)
        return original(object, camera);

    auto& job = frame->jobs[frame->count];
    job.wholeVolume = false;
    job.records = 0;
    job.worldCount = 0;
    Capture recorded{job};
    capture = &recorded;
    const auto result = original(object, camera);
    capture = nullptr;
    if (!result || recorded.aborted || job.records == 0 || object->count >= object->capacity)
        return result;

    const auto sun = *reinterpret_cast<const Vec3*>(imageBase + kSunRva);
    job.extrusion = {sun.x * 60.f, sun.y * 60.f, sun.z * 60.f};
    const unsigned room = object->capacity - object->count;
    if (room > job.sides.size() && job.records > job.sides.size() / 6)
    {
        // Handle larger buffers synchronously without truncating their output.
        job.index.Reset();
        std::uint16_t edges = 0;
        for (unsigned i = 0; i < job.records; ++i)
            job.index.Toggle(job.visible.data(), edges, job.recorded[i]);
        object->count += stencil::BuildSides(job.visible.data(), edges, world, job.extrusion,
                                             object->vertices + object->count, room);
        return result;
    }

    // Workers only read the snapshot and write private edge and vertex buffers.
    std::memcpy(job.world.data(), world, job.worldCount * sizeof(Vec3));
    job.room = room;
    job.mxcsr = _mm_getcsr();
    job.destination = object;
    job.vertices = object->vertices;
    job.capCount = object->count;
    // Overlap side generation with the remaining stock cap work.
    SubmitShadowJob(*frame, job);
    return result;
}

bool __cdecl ProcessHook(void* camera) noexcept
{
    const auto original = reinterpret_cast<Process>(imageBase + kProcessRva);
    ValidateShadowEdges();
    if (!performance::IsEnabled() || !performance::InForeground() || !edgeCompatible || frame)
        return original(camera);

    InitOnceExecuteOnce(&workerSetup, ConfigureWorkers, nullptr, nullptr);
    if (!workerBatch || !TryAcquireSRWLockExclusive(&batchLock))
        return original(camera);

    // The stock side pass uses x87, while the worker uses SSE2 for float sums.
    unsigned short controlWord = 0;
    __asm { fnstcw controlWord }
    if (((controlWord & 0x0C00u) << 3) != (_mm_getcsr() & 0x6000u))
    {
        ReleaseSRWLockExclusive(&batchLock);
        return original(camera);
    }

    auto& batch = *workerBatch;
    if (!WorkerCodeUnchanged(batch))
    {
        batch.observedLight = 0;
        ReleaseSRWLockExclusive(&batchLock);
        return original(camera);
    }
    if (batch.wholeVolumes)
    {
        const auto group = *reinterpret_cast<const unsigned char*>(0xC6A898) & 3u;
        const auto sun = *reinterpret_cast<const Vec3*>(imageBase + kSunRva);
        const auto bit = 1u << group;
        batch.cacheableLight =
            (batch.observedLight & bit) != 0 && std::memcmp(&batch.lastSun[group], &sun, sizeof(Vec3)) == 0;
        batch.lastSun[group] = sun;
        batch.observedLight |= bit;
    }
    batch.count = 0;
    frame = &batch;
    const auto result = original(camera);
    frame = nullptr;
    if (batch.count == 0)
    {
        ReleaseSRWLockExclusive(&batchLock);
        return result;
    }

    Run(batch.jobs[0]);
    // Workers take the oldest queued jobs. Finish the remaining jobs from the
    // other end so delayed dispatch cannot hold up the frame.
    for (unsigned i = batch.count; --i != 0;)
    {
        auto& job = batch.jobs[i];
        if (!job.claimed.exchange(true, std::memory_order_acq_rel))
            Run(job);
    }
    for (unsigned i = 1; i < batch.count; ++i)
        WaitForThreadpoolWorkCallbacks(batch.jobs[i].work, TRUE);

    for (unsigned i = 0; i < batch.count; ++i)
    {
        auto& job = batch.jobs[i];
        auto& output = *job.destination;
        if (job.wholeVolume)
        {
            if (job.volume.Commit(output) && batch.cacheableLight)
                batch.volumeCache.Remember(output, job.volume.Input());
            continue;
        }
        if (output.vertices == job.vertices && output.count == job.capCount && output.capacity >= output.count &&
            job.finished <= output.capacity - output.count)
        {
            std::memcpy(output.vertices + output.count, job.sides.data(), job.finished * sizeof(Vec3));
            output.count += job.finished;
        }
    }
    ReleaseSRWLockExclusive(&batchLock);
    return result;
}

struct CallSite
{
    std::uintptr_t rva;
    std::array<std::uint8_t, 8> signature;
};

constexpr std::array<CallSite, 6> kEdgeCalls{{{0x30FEFC, {0xE8, 0x6F, 0xFB, 0xFF, 0xFF, 0x8B, 0x4C, 0x24}},
                                              {0x30FF10, {0xE8, 0x5B, 0xFB, 0xFF, 0xFF, 0x8B, 0x54, 0x24}},
                                              {0x30FF22, {0xE8, 0x49, 0xFB, 0xFF, 0xFF, 0x8B, 0x46, 0x0C}},
                                              {0x3106D6, {0xE8, 0x95, 0xF3, 0xFF, 0xFF, 0x8B, 0x4C, 0x24}},
                                              {0x3106EA, {0xE8, 0x81, 0xF3, 0xFF, 0xFF, 0x8B, 0x54, 0x24}},
                                              {0x3106FC, {0xE8, 0x6F, 0xF3, 0xFF, 0xFF, 0x8B, 0x46, 0x0C}}}};
constexpr CallSite kObjectCall{0x311E41, {0xE8, 0xCA, 0xE4, 0xFF, 0xFF, 0x83, 0xC4, 0x08}};
constexpr CallSite kProcessCall{0x13C1AB, {0xE8, 0xE0, 0x5B, 0x1D, 0x00, 0xA0, 0x88, 0x30}};
constexpr CallSite kRenderVolumesCall{0x3114D8, {0xE8, 0x73, 0xF8, 0xFF, 0xFF, 0x8B, 0x15, 0x24}};
constexpr CallSite kTouchBoundCall{0x1344CF, {0xE8, 0x1C, 0xF0, 0xFF, 0xFF, 0x0F, 0xBF, 0x4E}};
// Idle initializes sprites before simulation. SA-MP replaces the later call
// to CGame::Process, so the shortcut runs at the earlier, shared call site.
constexpr std::uintptr_t kSpriteInitCall = 0x13E96D;

void InstallSampObjectOrder() noexcept;
bool NativePlacementMatches() noexcept;

#ifdef SAP_BENCHMARK
volatile long preRenderObserved = 0;
#endif
#ifdef SAP_BENCHMARK
void ObserveFrameCosts();
#endif
void __cdecl ServiceFrame() noexcept
{
    static const bool menuReady = (sap_menu::Configure(pluginModule), presentation::InstallMenu());
    sap_menu::ready = menuReady;
#ifdef SAP_BENCHMARK
    static const bool bootFrame = [] { sap_benchmark::BootMarker("service_frame"); ObserveFrameCosts(); return true; }();
    (void)bootFrame;
    // Use the ordinary menu transition before measurement. Keep the same
    // ASI and hook installation for both sides of a master-switch screen.
    static const bool startDisabled = sap_benchmark::ReplayConfigured() &&
        settings::Read(pluginModule, L"Benchmark", L"StartDisabled") == 1;
    static bool requested = false;
    if (startDisabled && !requested && performance::IsEnabled())
    {
        sap_menu::toggleRequested = true;
        requested = true;
        sap_benchmark::BootMarker("requested_master_off");
    }
    if (preRenderObserved)
    {
        static const bool observed = [] { sap_benchmark::BootMarker("static_prerender_used"); return true; }();
        (void)observed;
    }
    const auto* benchmarkParams = reinterpret_cast<const D3DPRESENT_PARAMETERS*>(0xC9C040);
    sap_benchmark::UpdateGameWindow(benchmarkParams->hDeviceWindow, benchmarkParams->Windowed != FALSE);
    if (sap_benchmark::CaptureNativeFrame())
        sap_benchmark::CaptureCheckpoint();
    sap_benchmark::CaptureGameInputs(*reinterpret_cast<const unsigned*>(0xB7CB4C),
                                     *reinterpret_cast<const float*>(0xB7CB5C));
#endif
    performance::BeginFrame();
#ifdef SAP_PROFILE
    static HMODULE profileModule = audioModule;
    const auto* params = reinterpret_cast<const D3DPRESENT_PARAMETERS*>(0xC9C040);
    sap_profile::Begin(profileModule, performance::InForeground() && !sap_menu::open, performance::IsEnabled(),
                       params->BackBufferWidth, params->BackBufferHeight, *reinterpret_cast<int*>(0xB76844),
                       *reinterpret_cast<int*>(0xB76840), 0);
    SAP_TIME(Service);
#endif
    if (audioModule && performance::InForeground())
    {
        StartAudioRuntime(audioModule);
        audioModule = nullptr;
    }
    world_layer::ServiceFrame();
    frame_tuning::BeginFrame();
    static const bool shadowSlotsInitialized = [] {
        stencil::InstallStaticShadowSlots();
        return true;
    }();
    (void)shadowSlotsInitialized;
    world_scan::InitializeOnFrame();
    ValidateShadowEdges();
    prelight::Validate();
    collision::ValidateContactPreparation();
    if (collision::placementTrigCompatible && !NativePlacementMatches())
    {
        collision::placementTrigCompatible = 0;
        features::Set(features::Placement, features::Unavailable);
    }
    samp::InstallTextCache();
    InstallSampObjectOrder();
}

__declspec(naked) void SpriteInitHook()
{
    // Keep the caller's registers, flags and original return address intact
    // for the game or the ASI that already intercepted this call.
    __asm {
        pushfd
        pushad
        call ServiceFrame
        popad
        popfd
        jmp dword ptr [spriteInitTarget]
    }
}

std::uintptr_t ExecutableAllocation(std::uintptr_t address, std::size_t length) noexcept
{
    MEMORY_BASIC_INFORMATION region{};
    if (!address || VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) != sizeof(region) ||
        region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD) != 0)
        return 0;
    const auto mode = region.Protect & 0xFF;
    if ((mode != PAGE_EXECUTE_READ && mode != PAGE_EXECUTE_READWRITE && mode != PAGE_EXECUTE_WRITECOPY) ||
        length > region.RegionSize - (address - reinterpret_cast<std::uintptr_t>(region.BaseAddress)))
        return 0;
    return reinterpret_cast<std::uintptr_t>(region.AllocationBase);
}

bool ReadableImageCode(std::uintptr_t rva, std::size_t length, std::uintptr_t base = imageBase) noexcept
{
    const auto address = base + rva;
    return base && address >= base && ExecutableAllocation(address, length) == base;
}

bool Matches(const CallSite& site) noexcept
{
    return ReadableImageCode(site.rva, site.signature.size()) &&
           std::memcmp(reinterpret_cast<const void*>(imageBase + site.rva), site.signature.data(),
                       site.signature.size()) == 0;
}

template <std::size_t N>
bool MatchesFunction(std::uintptr_t rva, std::size_t size, std::uint64_t expected,
                     const std::array<std::uintptr_t, N>& operands, std::uintptr_t base = imageBase) noexcept
{
    if (!ReadableImageCode(rva, size, base))
        return false;
    const auto* code = reinterpret_cast<const std::uint8_t*>(base + rva);
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t i = 0; i < size; ++i)
    {
        auto value = code[i];
        for (const auto start : operands)
            if (rva + i >= start && rva + i < start + 4)
                value = 0;
        hash = (hash ^ value) * 1099511628211ull;
    }
    return hash == expected;
}

enum : unsigned
{
    kSampSortMinimum = 24
};

bool __cdecl SortSampObjects(const std::uint32_t* distances, void** objects, unsigned count) noexcept
{
    constexpr unsigned maxObjects = 1000;
    if (count < kSampSortMinimum || count > maxObjects)
        return false;

    std::array<std::uint64_t, maxObjects> keys;
    bool ordered = true;
    std::uint64_t previous = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        auto bits = distances[i];
        if (bits == 0x80000000u)
            bits = 0; // The native comparator considers both zeros equal.
        if (bits >= 0x7F800000u || (bits && bits < 0x00800000u))
            return false; // Keep native x87 handling for unusual distances.
        const auto descending = 0xFFFFFFFFu - bits;
        const auto key = (static_cast<std::uint64_t>(descending) << 32) | i;
        ordered &= previous <= key;
        previous = key;
        keys[i] = key;
    }
    if (!ordered)
    {
        // Include the original order in the key to keep all depth ties stable.
        features::UsedOnce(features::Objects);
        std::sort(keys.begin(), keys.begin() + count);
        std::array<void*, maxObjects> unsorted;
        std::copy_n(objects, count, unsorted.begin());
        for (unsigned i = 0; i < count; ++i)
            objects[i] = unsorted[static_cast<unsigned>(keys[i])];
    }
    return true;
}

std::uintptr_t sampNativeObjectSort = 0;
std::uintptr_t sampDrawSortedObjects = 0;

__declspec(naked) void SampObjectOrderHook()
{
    __asm {
        cmp dword ptr [enabled], 0
        je native
        cmp ebp, kSampSortMinimum
        jl native
        lea eax, [esp + 0FB0h] // Object array after the native collection pass.
        lea ecx, [esp + 10h] // Corresponding distances rounded to float.
        push ebp
        push eax
        push ecx
        call SortSampObjects
        add esp, 12
        test al, al
        jz native
        jmp dword ptr [sampDrawSortedObjects]
    native:
        lea eax, [ebp - 1]
        test eax, eax
        jmp dword ptr [sampNativeObjectSort]
    }
}

void InstallSampObjectOrder() noexcept
{
    static bool checked = false;
    if (checked)
        return;
    const auto client = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"samp.dll"));
    if (!client)
        return;
    checked = true;
    if (MatchesFunction(samp_objects::kAttachmentLookup, 0xCE, 0x95F32B5B064BB824ull, std::array<std::uintptr_t, 0>{},
                        client))
        samp_objects::InstallAttachmentLookup(client + samp_objects::kAttachmentLookup);

    // CObjectPool::DrawLast has the same local arrays in these revisions.
    // The original code collects and draws the objects around the sort.
    struct ClientLayout
    {
        std::uintptr_t drawLast;
        std::uint64_t hash;
    };
    constexpr ClientLayout layouts[] = {
        {0xF720, 0x2839250DEA4A8102ull},  // 0.3.7 R1
        {0x12880, 0x6F1ED3A98FC6AB20ull}, // 0.3.7 R3
        {0x12BD0, 0x586ACE4557157FE9ull}  // 0.3.7 R5
    };
    std::uintptr_t drawLast = 0;
    for (const auto& layout : layouts)
    {
        if (MatchesFunction(layout.drawLast, 0x20D, layout.hash, std::array<std::uintptr_t, 0>{}, client))
        {
            drawLast = layout.drawLast;
            break;
        }
    }
    if (!drawLast)
        return;

    auto* code = reinterpret_cast<std::uint8_t*>(client + drawLast + 0x7E);
    DWORD protection = 0;
    if (!VirtualProtect(code, 5, PAGE_EXECUTE_READWRITE, &protection))
        return;
    sampNativeObjectSort = reinterpret_cast<std::uintptr_t>(code + 5);
    sampDrawSortedObjects = client + drawLast + 0x1E8;
    const auto displacement = reinterpret_cast<std::uintptr_t>(&SampObjectOrderHook) - sampNativeObjectSort;
    code[0] = 0xE9;
    std::memcpy(code + 1, &displacement, sizeof(displacement));
    DWORD unused = 0;
    VirtualProtect(code, 5, protection, &unused);
    FlushInstructionCache(GetCurrentProcess(), code, 5);
    features::Set(features::Objects);
}

std::uintptr_t CallTarget(std::uintptr_t rva, std::uintptr_t base) noexcept
{
    if (!ReadableImageCode(rva, 5, base))
        return 0;
    const auto address = base + rva;
    const auto* code = reinterpret_cast<const std::uint8_t*>(address);
    if (code[0] != 0xE8)
        return 0;
    std::uint32_t offset = 0;
    std::memcpy(&offset, code + 1, sizeof(offset));
    return address + 5 + offset;
}

template <class Hook>
bool PointsTo(const CallSite& site, Hook hook) noexcept
{
    return CallTarget(site.rva, imageBase) == reinterpret_cast<std::uintptr_t>(hook);
}

bool ShadowProcessMatches() noexcept
{
    constexpr auto object = std::array{kObjectCall.rva + 1};
    // Some shadow mods lift the quality gate and skip the vehicle pass.
    if (MatchesFunction(kProcessRva, 0x118, 0xE86051C2BA0287D8ull, object) ||
        MatchesFunction(kProcessRva, 0x118, 0x9E62D0CE04A81223ull, object))
        return true;

    // SilentPatch replaces per-frame allocations with persistent scratch.
    // Process still runs on the frame thread, including that allocator.
    constexpr std::uintptr_t allocate = 0x311DD5;
    if (!ExecutableAllocation(CallTarget(allocate, imageBase), 1))
        return false;
    constexpr auto patched = std::array{kObjectCall.rva + 1, allocate + 1};
    return MatchesFunction(kProcessRva, 0x118, 0xE9392ABD180FBB8Dull, patched) ||
           MatchesFunction(kProcessRva, 0x118, 0x4A9E6CC5CD96740Aull, patched);
}

bool CollisionModelLookupMatches() noexcept
{
    if (MatchesFunction(kModelLookupRva, 0x31, 0x12506B1030B75E31ull, std::array<std::uintptr_t, 0>{}))
        return true;

    // VehFuncs resolves the live model on the frame thread. The copied
    // kernel replaces this call and reads only the staged collision model.
    const auto target = CallTarget(kModelLookupRva, imageBase);
    const auto module = ExecutableAllocation(target, 0x18);
    const auto entry = target - module;
    if (!MatchesFunction(kModelLookupRva, 0x31, 0x60626722E7BF085Aull, std::array{kModelLookupRva + 1}) ||
        !MatchesFunction(entry, 0x18, 0x8AB268F7CA75992Bull, std::array{entry + 9}, module))
        return false;
    const auto body = CallTarget(entry + 8, module) - module;
    return MatchesFunction(body, 0x83, 0xAE9CDC69FDFD2995ull, std::array{body + 0x3B}, module);
}

bool WorkerSitesStillMatch() noexcept
{
    for (const auto& site : kEdgeCalls)
        if (!PointsTo(site, &EdgeHook))
            return false;
    return PointsTo(kObjectCall, &ObjectHook) && PointsTo(kProcessCall, &ProcessHook) &&
           MatchesFunction(kObjectRva, 0x7D4, 0x07EB37A52295D844ull,
                           std::array{kEdgeCalls[3].rva + 1, kEdgeCalls[4].rva + 1, kEdgeCalls[5].rva + 1}) &&
           ShadowProcessMatches();
}

bool NativeVolumeKernelMatches() noexcept
{
    if (imageBase != 0x400000 || !VolumeMathIsSupported() || !CollisionModelLookupMatches())
        return false;

    for (const auto& routine : kVolumeRoutines)
        if (!MatchesFunction(routine.rva, routine.size, routine.hash, std::array<std::uintptr_t, 0>{}))
            return false;
    return MatchesFunction(0x30FAE0, 0x82A, 0x7024930DC5FAF0CFull,
                           std::array{kEdgeCalls[0].rva + 1, kEdgeCalls[1].rva + 1, kEdgeCalls[2].rva + 1});
}

bool WorkerCodeUnchanged(Batch& batch) noexcept
{
    if (!batch.objectCode.Matches(kObjectRva))
        return false;
    if (!batch.processCode.Matches(kProcessRva))
    {
        // Recognize the supported scratch allocator even when it is applied
        // after the first shadow pass.
        if (!ShadowProcessMatches())
            return false;
        batch.processCode.Capture(kProcessRva);
    }
    if (!batch.wholeVolumes)
        return true;
    if (!batch.buildingCode.Matches(0x30FAE0) || !batch.modelLookupCode.Matches(kModelLookupRva) ||
        !VolumeMathIsSupported())
        return false;

    const auto* saved = batch.volumeCode.data();
    for (const auto& routine : kVolumeRoutines)
    {
        if (std::memcmp(saved, reinterpret_cast<const void*>(imageBase + routine.rva), routine.size) != 0)
            return false;
        saved += routine.size;
    }
    return true;
}

class WritableCode
{
  public:
    WritableCode(std::uintptr_t start, std::size_t length) noexcept
        : code_(reinterpret_cast<void*>(imageBase + start)), size_(length),
          writable_(VirtualProtect(code_, size_, PAGE_EXECUTE_READWRITE, &old_) != FALSE)
    {
    }

    ~WritableCode()
    {
        if (writable_)
        {
            DWORD unused = 0;
            VirtualProtect(code_, size_, old_, &unused);
            FlushInstructionCache(GetCurrentProcess(), code_, size_);
        }
    }

    explicit operator bool() const noexcept
    {
        return writable_;
    }

  private:
    void* code_;
    std::size_t size_;
    DWORD old_ = 0;
    bool writable_;
};

template <class Hook>
void RedirectCall(std::uintptr_t rva, Hook hook) noexcept
{
    const auto address = imageBase + rva;
    const std::uint32_t relative = reinterpret_cast<std::uintptr_t>(hook) - (address + 5);
    std::memcpy(reinterpret_cast<void*>(address + 1), &relative, sizeof(relative));
}

void RedirectJump(std::uintptr_t rva, void (*hook)(), std::size_t size) noexcept
{
    auto* code = reinterpret_cast<std::uint8_t*>(imageBase + rva);
    const std::uint32_t relative = reinterpret_cast<std::uintptr_t>(hook) - (imageBase + rva + 5);
    code[0] = 0xE9;
    std::memcpy(code + 1, &relative, sizeof(relative));
    std::memset(code + 5, 0x90, size - 5);
}

bool NativeStencilRenderMatches() noexcept
{
    constexpr std::array<std::uintptr_t, 0> raw{};
    return imageBase == 0x400000 && MatchesFunction(0x3113B0, 0x329, 0x6A4BE286413BD3EDull, raw) &&
           MatchesFunction(0x310D50, 0x40A, 0x5BEA2D16F8AF6DE8ull, raw) &&
           MatchesFunction(0x310CC0, 0x8D, 0xF429A52F5380B20Bull, raw) &&
           MatchesFunction(0x3FC200, 0xC3, 0xE3C78BD7390CF61Cull, raw) &&
           MatchesFunction(0x3EF450, 0xC4, 0x21A43290FB5F32EAull, raw) &&
           MatchesFunction(0x3EF520, 0x2F, 0xBE8B8F299F906F63ull, raw) &&
           MatchesFunction(0x3EF6B0, 0x13F, 0x0DBCAB39AA947897ull, raw) &&
           MatchesFunction(0x40E270, 0x6D4, 0xE0AA5BCAF7384AD8ull, raw) &&
           MatchesFunction(0x40E970, 0x12, 0x534EE7230A47F919ull, raw);
}

bool NativeVolumeRasterMatches() noexcept
{
    constexpr std::array<std::uintptr_t, 0> raw{};
    // The submission callback is either empty or increments the Im3D counter.
    const bool callbackMatches =
        MatchesFunction(0x141330, 1, 0xAF647E4C8602FFD2ull, raw) ||
        (MatchesFunction(0x141330, 7, 0xD8C14023A7761A6Cull, raw) &&
         MatchesFunction(0x09B56, 11, 0x278BB81E8475D631ull, raw));
    return callbackMatches && MatchesFunction(0x3FE420, 0x5D5, 0x0C28994E95727C6Cull, raw) &&
           MatchesFunction(0x3FD810, 0x205, 0x70C0212A95908A43ull, raw) &&
           MatchesFunction(0x3FE0A0, 0xEB, 0xC3A8DD042342F026ull, raw) &&
           MatchesFunction(0x3FDCD0, 0x177, 0xF1AFA971C427D6F8ull, raw) &&
           MatchesFunction(0x3FC340, 0x5A, 0x337F4B1138807123ull, raw);
}

bool NativeCollisionMatches() noexcept
{
    if (imageBase != 0x400000)
        return false;

    struct Region
    {
        std::uintptr_t address;
        std::size_t size;
        std::uint64_t hash;
    };
    constexpr Region regions[] = {
        {0x418AF6, 0x1A8, 0x6A8C7EFD598DDBA1ull}, {0x419A5E, 0x58, 0x8D68B80A7825F4D6ull},
        {0x4165B0, 6, 0x32E030688F9F120Aull},     {0x401487, 11, 0xC222AEEA31706F75ull},
        {0x4165B6, 0x5EA, 0xA6E75C2F79E40C6Dull}, {0x4120C0, 0x6B, 0x9E7A053E1B1F7786ull},
        {0x4082C0, 0x21, 0x280B6C925631C0C9ull},  {0x40FE60, 0x25, 0x2CCAF4228C86286Aull},
        {0x59C730, 0x5B, 0x75C355126B7D0461ull},
    };
    for (const auto& region : regions)
        if (!MatchesFunction(region.address - imageBase, region.size, region.hash, std::array<std::uintptr_t, 0>{}))
            return false;
    return true;
}

bool NativeContactMatches() noexcept
{
    constexpr auto raw = std::array<std::uintptr_t, 0>{};
    return MatchesFunction(0x19B70, 0x14E, 0xC0A5393D425C6E6Dull, raw) &&
           MatchesFunction(0x16BA0, 0x8CF, 0x13FBA4855E97EB18ull, raw);
}

bool NativeRayMatches() noexcept
{
    constexpr std::array<std::uintptr_t, 0> raw{};
    return imageBase == 0x400000 && MatchesFunction(0x17950, 0x29B, 0x2E75CB6CB16EFC17ull, raw) &&
           MatchesFunction(0x140F0, 0x6E8, 0x54C36B326FD4DD28ull, raw) &&
           MatchesFunction(0x15E6B0, 0x20, 0x99DFD4D4B37D7B3Cull, raw) &&
           MatchesFunction(0x15E6D0, 0x20, 0x0D7CDF22B23B26C9ull, raw);
}

bool NativePlacementMatches() noexcept
{
    return imageBase == 0x400000 &&
           MatchesFunction(0x14ECE0, 0x40, 0xEFDAEF46AD0BFB09ull, std::array<std::uintptr_t, 0>{});
}

bool NativeTouchBoundsMatch() noexcept
{
    constexpr std::array<std::uintptr_t, 0> raw{};
    return imageBase == 0x400000 && MatchesFunction(0x1344B0, 0x8A, 0x57C0C981DDA4B1B3ull, raw) &&
           MatchesFunction(0x00122A, 0x0C, 0x48FCCE683B23FE11ull, raw) &&
           // The cache only handles placements without a matrix. Keep that
           // branch exact and let the live transform handle the matrix path.
           MatchesFunction(0x1334F0, 0x0A, 0xFA3C3105D8C381CAull, raw) &&
           MatchesFunction(0x13353F, 0x1C, 0xAF43E3CB1B4260A4ull, raw) && NativePlacementMatches();
}

void InstallRayScan() noexcept
{
    constexpr auto entry = 0x17AF8;
    WritableCode code(entry, 8);
    if (code)
    {
        RedirectJump(entry, &collision::StartRayScan, 8);
        features::Set(features::Ray);
    }
}

void InstallWorldScanReset() noexcept
{
    constexpr std::array<std::uintptr_t, 0> raw{};
    if (imageBase != 0x400000 || !MatchesFunction(kScanResetBodyRva, 0x89, 0x6083511F3B04E9F7ull, raw))
        return;
    scanResetUsesThunk = MatchesFunction(kScanResetRva, 5, 0x5327E18ADCE7F6ABull, raw) &&
                         MatchesFunction(kScanResetThunkRva, 10, 0xE98BA2CFD47DEDDAull, raw);
    if (!scanResetUsesThunk && !MatchesFunction(kScanResetRva, 5, 0x7CE0F78E1E620283ull, raw))
        return;
    WritableCode code(kScanResetRva, 5);
    if (!code)
        return;
    scanResetBody.Capture(kScanResetBodyRva);
    if (scanResetUsesThunk)
        scanResetThunk.Capture(kScanResetThunkRva);
    RedirectJump(kScanResetRva, &world_scan::ResetHook, 5);
    world_scan::ArmReset(scanResetUsesThunk);
    features::Set(features::Scan);
}

void InstallPedScan() noexcept
{
    constexpr auto initialize = 0x1FFC39;
    constexpr auto denseSector = 0x1FFCD0;
    constexpr auto rankSearch = 0x1FFD4E;
    struct SectorLimit
    {
        std::uintptr_t first;
        void (*hook)();
        std::size_t size;
    };
    constexpr SectorLimit floors[] = {{0x1FFAF0, &crowd::MinSectorX, 5},
                                      {0x1FFB4D, &crowd::MinSectorY, 6},
                                      {0x1FFBA7, &crowd::MaxSectorX, 7},
                                      {0x1FFC05, &crowd::MaxSectorY, 7}};
    WritableCode code(floors[0].first, rankSearch + 5 - floors[0].first);
    if (!code)
        return;

    // Each clamp has already computed the integer sector in eax. Keep the
    // native clamp and skip the duplicate floor and conversion on its fallthrough.
    for (const auto& floor : floors)
        RedirectJump(floor.first, floor.hook, floor.size);
    RedirectJump(initialize, &crowd::InitializeDistanceScan, 6);
    RedirectJump(denseSector, &crowd::ScanDenseSector, 9);
    RedirectJump(rankSearch, &crowd::FindNearestSlot, 5);
    features::Set(features::Ped);

    constexpr std::array<std::uintptr_t, 0> raw{};
    if (!MatchesFunction(0x1FF9D0, 0x42, 0xA731C0E820FDBD86ull, raw) ||
        !MatchesFunction(0x171A00, 0x3B, 0xBC4C22DF2A35903Aull, raw) ||
        !MatchesFunction(kReferenceRegisterRva, 0x142, 0x511F22D86959FBD6ull, raw))
        return;

    constexpr CallSite registerRank{0x1FFDBE, {0xE8, 0xAD, 0x1D, 0xF7, 0xFF, 0x83, 0xC6, 0x04}};
    constexpr CallSite registerClosest{0x1FFDD8, {0xE8, 0x93, 0x1D, 0xF7, 0xFF, 0x5F, 0x5B, 0x83}};
    constexpr CallSite clearScanner{kPedClearCallRva, {0xE8, 0x7D, 0xFF, 0xFF, 0xFF, 0x6A, 0xFF, 0xE8}};
    WritableCode referenceCalls(registerRank.rva, registerClosest.rva + 5 - registerRank.rva);
    if (referenceCalls)
    {
        bool clearedByHook = false;
        if (MatchesFunction(0x1719B0, 0x2C, 0xC4C81153D088FE07ull, raw))
        {
            WritableCode clearCall(clearScanner.rva, 5);
            if (clearCall)
            {
                RedirectCall(clearScanner.rva, &crowd::ClearScannedReferences);
                clearedByHook = true;
            }
        }
        RedirectCall(registerRank.rva, &crowd::RegisterScannedPed);
        RedirectCall(registerClosest.rva, &crowd::RegisterScannedPed);
        if (clearedByHook && MatchesFunction(kReferencePruneRva, 0x3E, 0x96CDE37A3AE533F9ull, raw))
        {
            referencePruneCode.Capture(kReferencePruneRva);
            referenceRegisterCode.Capture(kReferenceRegisterRva);
            pedClearCallCode.Capture(kPedClearCallRva);
            pedRegisterLoopCode.Capture(kPedRegisterLoopRva);
            pedPruneCompatible = true;
            features::Set(features::PedRefs);
        }
    }
}

void InstallPrelight() noexcept
{
    constexpr std::array<std::uintptr_t, 0> raw{};
    if (!MatchesFunction(0x1D6850, 0x4BB, 0x1D7CF0D37BDC1346ull, raw) ||
        !MatchesFunction(0x421B40, 0x75, 0x401DFA8FFC792418ull, raw))
        return;
    WritableCode blend(0x1D68E5, 6);
    if (blend)
    {
        RedirectJump(0x1D68E5, &prelight::BlendHook, 6);
        prelight::Initialize();
        features::Set(features::Prelight);
    }
}

void InstallPlacementTrigonometry() noexcept
{
    if (!NativePlacementMatches())
        return;
    constexpr CallSite calls[]{{0x13354D, {0xE8, 0x8E, 0xB7, 0x01, 0x00, 0x83, 0xC4, 0x0C}},
                               {0x1335B2, {0xE8, 0x29, 0xB7, 0x01, 0x00, 0x8B, 0x44, 0x24}}};
    for (const auto& call : calls)
    {
        if (!Matches(call))
            continue;
        WritableCode code(call.rva, 5);
        if (!code)
            continue;
        RedirectCall(call.rva, &collision::TransformPlacement);
        collision::placementTrigCompatible = 1;
        features::Set(features::Placement);
    }
}

bool NativeRainEmitterMatches() noexcept
{
    constexpr unsigned char particleEntry[]{0x83, 0xEC, 0x08, 0x56, 0x57};
    constexpr auto particleRva = 0xAA440;
    return ReadableImageCode(particleRva, sizeof(particleEntry), imageBase) &&
           !std::memcmp(reinterpret_cast<const void*>(imageBase + particleRva), particleEntry, sizeof(particleEntry)) &&
           MatchesFunction(0x32A9A0, 0x5D0, 0x0BD45B674C1EFC0Full, std::array<std::uintptr_t, 0>{});
}

void __cdecl EmitRainAtStockRate() noexcept
{
    constexpr auto native = 0x72A9A0;
    static weather::EmissionClock emission;
    static bool ownsTiming = true;
    if (!performance::IsEnabled() || !ownsTiming)
        emission.Reset();
    else
    {
        const auto step = *reinterpret_cast<const float*>(0xB7CB5C);
        features::UsedOnce(features::Rain);
        if (!emission.Advance(step))
            return;
        // A mod can patch the emitter during delayed startup. Let that
        // implementation control its own cadence once the body changes.
        ownsTiming = NativeRainEmitterMatches();
    }
    reinterpret_cast<void(__cdecl*)()>(native)();
}

void InstallWeatherEmission() noexcept
{
    constexpr CallSite update{0x32C7C0, {0xE8, 0xDB, 0xE1, 0xFF, 0xFF, 0x6A, 0xFF, 0x32}};
    if (settings::Read(pluginModule, L"Weather", L"EmitAtStockRate") == 0)
    {
        features::Set(features::Rain, features::Disabled);
        return;
    }
    if (!Matches(update) ||
        !NativeRainEmitterMatches())
        return;

    WritableCode code(update.rva, 5);
    if (code)
    {
        RedirectCall(update.rva, &EmitRainAtStockRate);
        features::Set(features::Rain);
    }
}

struct GrassCode
{
    std::uintptr_t rva;
    unsigned size;
    std::uint64_t fingerprint;
};

constexpr GrassCode kGrassCode[]{
    {0x1DBAE0, 0x349, 0xE8B97C62ECEE9477ull},                                          // Plant render pass
    {0x1DAD00, 0x38B, 0x566CBF280E3B0795ull},                                          // Grass triangles
    {0x1DB0C0, 0x80, 0xBFFF34770C54C19Full},                                           // Plant buffer flush
    {0x1DAC10, 0x25, 0x014775B4034FA1E9ull},                                           // Grass materials
    {0x34C790, 0x3E, 0x024C2F2D87678163ull},  {0x3491C0, 0x2F, 0x8EC7654B4B786CE8ull}, // Default atomic render
    {0x3575F0, 0x297, 0x286EFF38F9FFB4B7ull}, {0x356DF0, 0x586, 0x228DE8567DEC8439ull},
    {0x3F0990, 0x1F, 0x4622BEB3E5827105ull},  {0x3FA520, 0x140, 0x9ED82584F6D7D1AEull},
    {0x3FAD30, 0x52, 0x14E944DC1F8F9755ull},  {0x3FC200, 0xC3, 0xE3C78BD7390CF61Cull}, // D3D9 render state cache
    {0x3FC2D0, 0x43, 0x3D7608E28E90AB3Bull},  {0x3FC340, 0x5A, 0x337F4B1138807123ull},
    {0x421B11, 0xD, 0xA7A66A3B26805BBFull}, // CRT random state
    {0x421B1E, 0x22, 0x896D06408D7442B2ull},  {0x427B3D, 0x18, 0xA90B5A1206B4BF06ull},
};

constexpr auto kGrassCodeSize = [] {
    unsigned size = 0;
    for (const auto& region : kGrassCode)
        size += region.size;
    return size;
}();
std::array<std::uint8_t, kGrassCodeSize> grassCode{};
bool grassInstalled = false;

bool ValidateGrass() noexcept
{
    if (!grassInstalled)
        return false;
    world_packets::device_route::Regions memory;
    const auto* expected = grassCode.data();
    for (const auto& region : kGrassCode)
    {
        const auto* code = reinterpret_cast<const void*>(imageBase + region.rva);
        if (memory.Find(code, region.size, true) != reinterpret_cast<const void*>(imageBase) ||
            std::memcmp(expected, code, region.size))
        {
            grassInstalled = false;
            features::Set(features::Grass, features::Unavailable);
            return false;
        }
        expected += region.size;
    }
    return true;
}

const std::uintptr_t grassBladeContinuation = 0x5DB042;
void __cdecl RenderGrass() noexcept
{
    grass::Render(&ValidateGrass);
}
void __cdecl RenderGrassBlade(void* atomic) noexcept
{
    grass::DrawBlade(atomic);
}

__declspec(naked) void GrassBladeHook()
{
    __asm {
        push ebx
        call RenderGrassBlade
        add esp, 14h
        jmp dword ptr [grassBladeContinuation]
    }
}

void InstallGrass() noexcept
{
    constexpr CallSite render{0x13E103, {0xE8, 0xD8, 0xD9, 0x09, 0x00, 0x8B, 0x0D, 0x24}};
    constexpr std::uintptr_t drawTriangles = 0x1DB10F;
    constexpr std::uintptr_t setMaterials = 0x1DAED2;
    constexpr std::uintptr_t drawBlade = 0x1DB03B;
    constexpr std::uintptr_t randomCalls[]{0x1DAEF0, 0x1DAF07, 0x1DAF8B, 0x1DAF90,
                                           0x1DAF95, 0x1DAFB3, 0x1DAFE0, 0x1DB007};
    if (!Matches(render) || !std::all_of(std::begin(kGrassCode), std::end(kGrassCode), [](const auto& region) {
            return MatchesFunction(region.rva, region.size, region.fingerprint, std::array<std::uintptr_t, 0>{});
        }))
        return;

    WritableCode plantPass(render.rva, 5);
    WritableCode drawCall(drawTriangles, 5);
    WritableCode leaf(setMaterials, drawBlade + 7 - setMaterials);
    if (!plantPass || !drawCall || !leaf)
        return;
    RedirectCall(render.rva, &RenderGrass);
    RedirectCall(drawTriangles, &grass::DrawTriangles);
    RedirectCall(setMaterials, &grass::SetMaterials);
    RedirectJump(drawBlade, &GrassBladeHook, 7);
    for (const auto site : randomCalls)
        RedirectCall(site, &grass::NextRandom);
    auto* snapshot = grassCode.data();
    for (const auto& region : kGrassCode)
    {
        std::memcpy(snapshot, reinterpret_cast<const void*>(imageBase + region.rva), region.size);
        snapshot += region.size;
    }
    grassInstalled = true;
    features::Set(features::Grass);
}

void InstallContactPreparation() noexcept
{
    constexpr std::array<std::uintptr_t, 0> raw{};
    if (!MatchesFunction(0x16BA0, 0x8CF, 0x13FBA4855E97EB18ull, raw) ||
        !MatchesFunction(0x11590, 0x46, 0xA97C3B345B2D56D1ull, raw) ||
        !MatchesFunction(0x19C730, 0x5B, 0x75C355126B7D0461ull, raw))
        return;

    WritableCode lookup(0x16C66, 7);
    WritableCode record(0x16DD3, 6);
    if (lookup && record)
    {
        RedirectJump(0x16C66, &collision::LookupPreparedContact, 7);
        RedirectJump(0x16DD3, &collision::RememberPreparedContact, 6);
        features::Set(features::Contacts);
        collision::InitializeContactPreparation();
    }
}

void InstallCollision() noexcept
{
    constexpr auto forward = 0x18B15;
    // The reverse scan branches back to 0x19A68. Redirect its entry test
    // instead of overwriting instructions inside the native loop.
    constexpr auto reverse = 0x19A5E;
    WritableCode forwardCode(forward, 10);
    WritableCode reverseCode(reverse, 8);
    if (!forwardCode || !reverseCode)
        return;

    // Keep both original loops available for small batches and fallbacks.
    RedirectJump(forward, &collision::ScanForward, 10);
    RedirectJump(reverse, &collision::ScanReverse, 8);
    features::Set(features::Collision);
    if (NativeContactMatches())
    {
        constexpr auto refine = 0x19BC0;
        WritableCode refineCode(refine, 0x68);
        if (refineCode)
        {
            RedirectJump(refine, &collision::RefineReverseContacts, 6);
            features::Set(features::Refine);
            // Read the selected face list at [esp+14h] and its length at
            // [esp+3Ch]. Both frame slots are unused by the native loop.
            const std::uint8_t selectedFace[] = {0x8B, 0x44, 0x24, 0x14, 0x8B, 0x04, 0xB8};
            std::memcpy(reinterpret_cast<void*>(imageBase + 0x19BE0), selectedFace, sizeof(selectedFace));
            *reinterpret_cast<std::uint8_t*>(imageBase + 0x19C27) = 0x3C;
        }
    }
}

// Suppress the game's mouse actions only while the menu owns input.
// Its cursor is driven independently by Windows, never by CPad deltas.
void __fastcall MenuMouse(void* pad, void*) noexcept
{
    reinterpret_cast<void(__thiscall*)(void*)>(0x53F3C0)(pad);
    if (!sap_menu::open || !performance::InForeground())
        return;
    struct MouseState { unsigned char buttons[8]; float wheel, x, y; };
    static_assert(sizeof(MouseState) == 20);
    auto& state = *reinterpret_cast<MouseState*>(0xB73418);
    features::UsedOnce(features::Mouse);
    state = {};
}

void InstallMouse() noexcept
{
    constexpr auto site = 0x141DD7;
    if (imageBase != 0x400000 || CallTarget(site, imageBase) != 0x53F3C0)
        return;
    WritableCode code(site, 5);
    if (code && CallTarget(site, imageBase) == 0x53F3C0)
    {
        RedirectCall(site, &MenuMouse);
        features::Set(features::Mouse);
    }
}

#ifdef SAP_BENCHMARK
// Only observe direct calls in the private 1.0 US detail run. Preserve
// existing external destinations. Each marker transfers to its target with
// the caller's stack, registers, flags and return address unchanged.
#define SAP_STAGE(Name, Target) \
    static unsigned destination##Name = Target; \
    void __cdecl Mark##Name() noexcept { sap_cost::Mark(sap_cost::Name); } \
    __declspec(naked) void Enter##Name() { \
        __asm pushfd \
        __asm pushad \
        __asm call Mark##Name \
        __asm popad \
        __asm popfd \
        __asm jmp dword ptr [destination##Name] \
    }
SAP_STAGE(Process, 0x53BEE0)
SAP_STAGE(Audio, 0x507750)
SAP_STAGE(List, 0x5556E0)
SAP_STAGE(PreRender, 0x553910)
SAP_STAGE(Setup, 0x563430)
SAP_STAGE(Scene, 0x53DF40)
SAP_STAGE(Roads, 0x553A10)
SAP_STAGE(AfterRoads, 0x6FB630)
SAP_STAGE(World, 0x553AA0)
SAP_STAGE(AfterWorld, 0x59E6A0)
SAP_STAGE(Water, 0x6EF650)
SAP_STAGE(Shadows, 0x707F40)
SAP_STAGE(AfterShadows, 0x5DBAE0)
SAP_STAGE(Fading, 0x5531E0)
SAP_STAGE(Effects, 0x53E170)
SAP_STAGE(Hud, 0x53E230)
#undef SAP_STAGE

// These are cdecl call sites with 32-bit arguments in the US executable.
// Keep child time out of the parent bucket. Timing overhead makes this a
// diagnostic-only workload. Skip sites redirected away from the expected game address.
template<unsigned Target, sap_cost::Phase Bucket, class... Args>
void __cdecl TimeRender(Args... args)
{
    using namespace sap_cost;
    const auto parent = sap_cost::clock.active;
    auto phase = Bucket;
    if (Bucket == Building || Bucket == BuildingDraw)
    {
        if (parent == AlphaOpaque || parent == AlphaAtomic || parent == AlphaClump ||
            parent == Fading || parent == AlphaBuilding)
            phase = Bucket == Building ? AlphaBuilding : AlphaDraw;
        else if (parent != Near && parent != Distant && parent != Building && parent != World)
        {
            reinterpret_cast<void(__cdecl*)(Args...)>(Target)(args...);
            return;
        }
    }
    Mark(phase);
    ++sap_cost::clock.calls[phase];
    auto& sequence = sap_cost::clock.sequence;
    if constexpr (Bucket == Building)
        sequence.Material(args...);
    else if constexpr (Bucket == BuildingDraw)
        sequence.Draw(sap_cost::clock.draws, args...);
    else
        sequence = {};
    reinterpret_cast<void(__cdecl*)(Args...)>(Target)(args...);
    if constexpr (Bucket != Building && Bucket != BuildingDraw)
        sequence = {};
    Mark(parent);
}

void ObserveFrameCosts()
{
    if (!sap_benchmark::Detailed()) return;
    const auto observe = [](unsigned site, unsigned& native, void (*entry)()) {
        const auto rva = site - 0x400000;
        const auto current = CallTarget(rva, imageBase);
        if (!current || !ExecutableAllocation(current, 1) || current == reinterpret_cast<unsigned>(entry)) return;
        if (current != native && ExecutableAllocation(current, 1) == imageBase) return;
        native = current;
        WritableCode code(rva, 5);
        if (code && CallTarget(rva, imageBase) == native)
            RedirectCall(rva, entry);
    };
    const auto detail = [](unsigned site, unsigned target, auto hook) {
        const auto rva = site - 0x400000;
        if (CallTarget(rva, imageBase) != target || ExecutableAllocation(target, 1) != imageBase) return;
        WritableCode code(rva, 5);
        if (code && CallTarget(rva, imageBase) == target)
            RedirectCall(rva, reinterpret_cast<void(*)()>(hook));
    };
    if (settings::Read(pluginModule, L"Benchmark", L"RenderCalls") == 1)
    {
        using U = unsigned;
        detail(0x553C52, 0x553260, &TimeRender<0x553260, sap_cost::Near, U>);
        detail(0x553CB8, 0x553260, &TimeRender<0x553260, sap_cost::Distant, U>);
        detail(0x732C48, 0x553260, &TimeRender<0x553260, sap_cost::AlphaOpaque, U>);
        detail(0x732BD7, 0x732610, &TimeRender<0x732610, sap_cost::AlphaAtomic, U,U,U>);
        detail(0x732BDE, 0x732680, &TimeRender<0x732680, sap_cost::AlphaClump, U,U,U>);
        detail(0x5D66F1, 0x5DA6A0, &TimeRender<0x5DA6A0, sap_cost::Building, U,U,U,U>);
        detail(0x5DA76C, 0x7FA320, &TimeRender<0x7FA320, sap_cost::BuildingDraw, U,U,U,U,U,U>);
    }
    observe(0x53E981, destinationProcess, &EnterProcess);
    observe(0x53E98B, destinationAudio, &EnterAudio);
    observe(0x53E9F9, destinationList, &EnterList);
    observe(0x53E9FE, destinationPreRender, &EnterPreRender);
    observe(0x53EA03, destinationSetup, &EnterSetup);
    observe(0x53EABF, destinationScene, &EnterScene);
    observe(0x53DFD3, destinationRoads, &EnterRoads);
    observe(0x53DFD8, destinationAfterRoads, &EnterAfterRoads);
    observe(0x53DFDD, destinationWorld, &EnterWorld);
    observe(0x53DFE9, destinationAfterWorld, &EnterAfterWorld);
    observe(0x53E004, destinationWater, &EnterWater);
    observe(0x53E0BE, destinationShadows, &EnterShadows);
    observe(0x53E103, destinationAfterShadows, &EnterAfterShadows);
    observe(0x53E019, destinationFading, &EnterFading);
    observe(0x53EAD3, destinationEffects, &EnterEffects);
    observe(0x53EB12, destinationHud, &EnterHud);
}
#endif

// Only skip the no-op branch of the original CEntity::PreRender. Other
// vtables, first visits, effects and special processing take the native body.
// Never replace the renderer list walk or call an unknown model virtual twice.
const std::uintptr_t preRenderBody = 0x535FA6;
__declspec(naked) void StaticPreRender()
{
    __asm {
        cmp dword ptr [enabled], 0
        je stock
        test dword ptr [ecx+1Ch], 200000h
        jnz stock
        movzx eax, word ptr [ecx+22h]
        cmp eax, 20000
        jae stock
        mov edx, dword ptr [eax*4+0A9B0C8h]
        test edx, edx
        jz stock
        cmp byte ptr [edx+0Dh], 0
        jne stock
        test byte ptr [edx+12h], 1
        jz stock
        mov eax, dword ptr [edx]
        cmp dword ptr [eax+4], 04C5560h
        jne stock
        // Model conversion must still be the trivial return-this getter.
        cmp word ptr ds:[04C5560h], 0C18Bh
        jne stock
        cmp byte ptr ds:[04C5562h], 0C3h
        jne stock
#ifdef SAP_BENCHMARK
        mov dword ptr [preRenderObserved], 1
#endif
        movzx eax, word ptr [edx+12h]
        ret
    stock:
        sub esp, 9Ch
        jmp dword ptr [preRenderBody]
    }
}

#ifdef SAP_PROFILE
// Only the non-identity copy/compare block changes. The stock routine
// retains its identity path, actual SetTransform call and HRESULT handling.
const unsigned worldCopyResume = 0x7FA545, worldSubmit = 0x7FA5E7, worldSame = 0x7FA5D2;
bool __fastcall PrepareWorldBasis(const void* src) noexcept
{
#ifdef SAP_BENCHMARK
    static const bool noted = [] { sap_benchmark::BootMarker("world_basis_used"); return true; }();
    (void)noted;
#endif
    return rw_cpu::PrepareWorld(reinterpret_cast<void*>(0x8E24D0), *reinterpret_cast<void**>(0xC98070),
                                src, *reinterpret_cast<const unsigned*>(0xC97C68) != 0);
}

__declspec(naked) void WorldBasis()
{
    __asm {
        cmp dword ptr [enabled], 0
        je stock
        mov ecx, eax
        call PrepareWorldBasis
        test al, al
        jz same
        jmp dword ptr [worldSubmit]
    same:
        jmp dword ptr [worldSame]
    stock:
        mov ecx, [eax]
        mov edi, dword ptr ds:[0C98070h]
        jmp dword ptr [worldCopyResume]
    }
}

#endif

void* __fastcall UpdateBasis(const void* src, void*, void* dest) noexcept
{
    if (performance::IsEnabled())
    {
        rw_cpu::CopyBasis(dest, src);
        if (!sap_menu::matrixUsed.load(std::memory_order_relaxed))
        {
            sap_menu::matrixUsed.store(true, std::memory_order_relaxed);
#ifdef SAP_BENCHMARK
            sap_benchmark::BootMarker("matrix_used");
#endif
        }
    }
    else
        for (unsigned i = 0; i < 4; ++i)
            std::memmove(static_cast<char*>(dest) + 16*i, static_cast<const char*>(src) + 16*i, 12);
    // Keep RenderWare's flag update and any callbacks installed there.
    return reinterpret_cast<void*(__cdecl*)(void*)>(0x7F18A0)(dest);
}

int __cdecl FindBone(const std::byte* hierarchy, int id) noexcept
{
    const auto count = *reinterpret_cast<const int*>(hierarchy + 4);
    const auto* nodes = *reinterpret_cast<const rw_cpu::Node* const*>(hierarchy + 16);
    if (performance::IsEnabled())
    {
        if (!sap_menu::bonesUsed.load(std::memory_order_relaxed))
        {
            sap_menu::bonesUsed.store(true, std::memory_order_relaxed);
#ifdef SAP_BENCHMARK
            sap_benchmark::BootMarker("bones_used");
#endif
        }
        return rw_cpu::FindNode(nodes, count, id);
    }
    for (int i = 0; i < count; ++i)
        if (nodes[i].id == id) return i;
    return -1;
}

void Install(HMODULE module) noexcept
{
    pluginModule = module;
#ifdef SAP_BENCHMARK
    const auto probeMode = settings::Read(module, L"Benchmark", L"ProbePackets");
    frame_tuning::probePackets = probeMode <= 3 ? probeMode : 0;
    if (frame_tuning::probePackets) sap_benchmark::BootMarker("packet_diagnostic");
#endif
    imageBase = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (!imageBase)
        return;
#ifdef SAP_PROFILE
    if (imageBase == 0x400000 && IsProcessorFeaturePresent(PF_XMMI64_INSTRUCTIONS_AVAILABLE) &&
        settings::Read(module, L"World", L"RenderWareCPU") == 1)
    {
        // Independent, whole-function contracts. Leave foreign jumps and
        // changes inside either routine intact.
        constexpr std::array<std::uintptr_t, 0> none{};
#ifdef SAP_PROFILE
        // This experiment changes the transform contract used by packed shadows.
        if (settings::Read(module, L"World", L"WorldBasisTrial") == 1 &&
            settings::Read(module, L"World", L"PacketRenderer") != 1 &&
            settings::Read(module, L"World", L"Retained") != 1 &&
            MatchesFunction(0x3FA520, 0x140, 0x9ED82584F6D7D1AEull, none))
        {
            WritableCode code(0x3FA53D, 8);
            if (code && MatchesFunction(0x3FA520, 0x140, 0x9ED82584F6D7D1AEull, none))
                RedirectJump(0x3FA53D, &WorldBasis, 8);
        }
#endif
        if (MatchesFunction(0x19AD70, 0x54, 0x7E5186AE950464E6ull, none))
        {
            WritableCode code(0x19AD70, 6);
            if (code && MatchesFunction(0x19AD70, 0x54, 0x7E5186AE950464E6ull, none))
            {
                RedirectJump(0x19AD70, reinterpret_cast<void(*)()>(&UpdateBasis), 6);
                sap_menu::matrixReady = true;
            }
        }
        if (MatchesFunction(0x3C51A0, 0x2D, 0x51FD3E37C89001B1ull, none))
        {
            WritableCode code(0x3C51A0, 5);
            if (code && MatchesFunction(0x3C51A0, 0x2D, 0x51FD3E37C89001B1ull, none))
            {
                RedirectJump(0x3C51A0, reinterpret_cast<void(*)()>(&FindBone), 5);
                sap_menu::bonesReady = true;
            }
        }
    }
    if (imageBase == 0x400000 && settings::Read(module, L"World", L"StaticPreRender") == 1)
    {
        constexpr std::array<std::uintptr_t, 0> none{};
        if (MatchesFunction(0x135FA0, 0xBB, 0x314E396B92DF53B1ull, none) &&
            MatchesFunction(0x136BAA, 11, 0x635A18491F3E88EAull, none) &&
            MatchesFunction(0x0C5560, 3, 0x7B290C1B0B7F4D96ull, none))
        {
            WritableCode code(0x135FA0, 6);
            if (code && MatchesFunction(0x135FA0, 0xBB, 0x314E396B92DF53B1ull, none))
            {
                RedirectJump(0x135FA0, &StaticPreRender, 6);
#ifdef SAP_BENCHMARK
                sap_benchmark::BootMarker("static_prerender_installed");
#endif
            }
        }
    }
#endif
    const bool shadowMatches =
        MatchesFunction(kEdgeRva, edgeCode.bytes.size(), 0xFB207BB4349F146Eull, std::array<std::uintptr_t, 0>{}) &&
        std::all_of(kEdgeCalls.begin(), kEdgeCalls.end(), &Matches);
    const bool collisionMatches = NativeCollisionMatches();
    const bool rayMatches = NativeRayMatches();
    const bool boundsMatch = NativeTouchBoundsMatch();
    const bool renderMatches = NativeStencilRenderMatches();
    constexpr std::array<std::uintptr_t, 0> raw{};
    // Match both init calls and the light-count reset, allowing mods to
    // redirect either call without changing the surrounding Idle code.
    const bool frameMatches =
        imageBase == 0x400000 && MatchesFunction(kSpriteInitCall, 20, 0x489906708B7AA91Aull,
                                                 std::array{kSpriteInitCall + 1, kSpriteInitCall + 6});
    const auto frameTarget = frameMatches ? CallTarget(kSpriteInitCall, imageBase) : 0;
    const bool canHookFrame =
        ExecutableAllocation(frameTarget, 1) != 0 &&
        (frameTarget < imageBase + kSpriteInitCall || frameTarget >= imageBase + kSpriteInitCall + 5);
    const bool pedScanMatches = imageBase == 0x400000 && MatchesFunction(0x1FFA20, 0x435, 0xEC7758ED865DA0E4ull,
                                                                         std::array<std::uintptr_t, 0>{});
    constexpr auto alphaSort = 0x333910;
    const bool alphaMatches = imageBase == 0x400000 &&
                              MatchesFunction(alphaSort, 0x73, 0x47A73673B01452AAull, std::array<std::uintptr_t, 0>{});
    if (!canHookFrame && !shadowMatches && !collisionMatches && !rayMatches && !boundsMatch && !renderMatches &&
        !pedScanMatches && !alphaMatches)
        return;

    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(module), &pinned))
        return;

    if (canHookFrame)
    {
        WritableCode frameCall(kSpriteInitCall, 5);
        if (frameCall)
        {
            spriteInitTarget = frameTarget;
            RedirectCall(kSpriteInitCall, &SpriteInitHook);
            audioModule = module;
#ifdef SAP_BENCHMARK
            sap_benchmark::InstallNativeCapture();

#endif
            InstallMouse();
            InstallPrelight();
            InstallWorldScanReset();
            InstallPlacementTrigonometry();
            InstallWeatherEmission();
            presentation::Install();
            world_layer::Install(module);
            InstallGrass();
        }
    }

    if (collisionMatches)
    {
        InstallCollision();
        InstallContactPreparation();
    }
    if (rayMatches)
        InstallRayScan();
    if (pedScanMatches)
        InstallPedScan();
    if (alphaMatches)
    {
        WritableCode code(alphaSort, 8);
        if (code)
        {
            RedirectJump(alphaSort, &crowd::FindAlphaSlot, 8);
            features::Set(features::AlphaSort);
        }
    }
    if (boundsMatch)
    {
        WritableCode bounds(kTouchBoundCall.rva, 5);
        if (bounds)
        {
            RedirectCall(kTouchBoundCall.rva, &collision::ReuseBoundCentre);
            features::Set(features::Bounds);
        }
    }
    if (renderMatches)
    {
        WritableCode render(kRenderVolumesCall.rva, 5);
        if (render)
        {
            if (NativeVolumeRasterMatches())
                stencil::EnableOpaqueVolumeFastPath(
                    MatchesFunction(0x3FA520, 0x140, 0x9ED82584F6D7D1AEull, raw) &&
                    MatchesFunction(0x3FC2D0, 0x43, 0x3D7608E28E90AB3Bull, raw),
#ifdef SAP_PROFILE
                    settings::Read(pluginModule, L"Shadows", L"IndexedVolumes") == 1);
#else
                    false);
#endif
            RedirectCall(kRenderVolumesCall.rva, &stencil::RenderVolumesHook);
            features::Set(features::Stencil);
        }
    }
    if (!shadowMatches)
        return;

    const bool workerSitesMatch =
        Matches(kProcessCall) && Matches(kObjectCall) &&
        MatchesFunction(kObjectRva, 0x7D4, 0x532ECA30CFAAD650ull, std::array<std::uintptr_t, 0>{}) &&
        ShadowProcessMatches();

    WritableCode edgePage1(kEdgeCalls[0].rva, kEdgeCalls[2].rva + 5 - kEdgeCalls[0].rva);
    WritableCode edgePage2(kEdgeCalls[3].rva, kEdgeCalls[5].rva + 5 - kEdgeCalls[3].rva);
    if (!edgePage1 || !edgePage2)
        return;
    edgeCode.Capture(kEdgeRva);
    edgeCompatible = true;
    features::Set(features::Edges);
    nativeEdge = imageBase + kEdgeRva;
    for (const auto& site : kEdgeCalls)
        RedirectCall(site.rva, &EdgeHook);

    if (workerSitesMatch)
    {
        WritableCode object(kObjectCall.rva, 5);
        WritableCode process(kProcessCall.rva, 5);
        if (object && process)
        {
            RedirectCall(kObjectCall.rva, &ObjectHook);
            RedirectCall(kProcessCall.rva, &ProcessHook);
            features::Set(features::Workers);
        }
    }
}
} // namespace

bool world_scan::NativeResetStillMatches() noexcept
{
    return scanResetBody.Matches(kScanResetBodyRva) &&
           (!scanResetUsesThunk || scanResetThunk.Matches(kScanResetThunkRva));
}

bool crowd::NativePruneStillMatches() noexcept
{
    return pedPruneCompatible && referencePruneCode.Matches(kReferencePruneRva) &&
           referenceRegisterCode.Matches(kReferenceRegisterRva) && pedClearCallCode.Matches(kPedClearCallRva) &&
           pedRegisterLoopCode.Matches(kPedRegisterLoopRva);
}

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
#ifdef SAP_BENCHMARK
        sap_benchmark::BootMarker("asi_loaded");
        sap_benchmark::LoadLiveRecordConfig();
        if (!sap_benchmark::PrepareUserDirectory())
        {
            sap_benchmark::BootMarker("user_directory_failed");
            TerminateProcess(GetCurrentProcess(), 2);
            return FALSE;
        }
        if (!sap_benchmark::PrepareHiddenGameWindow())
        {
            sap_benchmark::BootMarker("hidden_window_failed");
            TerminateProcess(GetCurrentProcess(), 2);
            return FALSE;
        }
        if (!sap_benchmark::PrepareOfflineTransport())
        {
            sap_benchmark::BootMarker("offline_transport_failed");
            // The dev launcher explicitly requests this guard for a fresh
            // replay fixture. Never continue a failed offline run.
            TerminateProcess(GetCurrentProcess(), 2);
            return FALSE;
        }
        if (sap_benchmark::OfflineTransportIntact())
            sap_benchmark::BootMarker("offline_transport_ready");
        if (!sap_benchmark::PrepareNativeAutoStart())
        {
            sap_benchmark::BootMarker("autostart_failed");
            TerminateProcess(GetCurrentProcess(), 2);
            return FALSE;
        }
#endif
        Install(module);
#ifdef SAP_BENCHMARK
        sap_benchmark::BootMarker("asi_install_returned");
#endif
    }
    return TRUE;
}
