#include <windows.h>
#include <xmmintrin.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <cwchar>
#include <new>

#include "alpha_order.h"
#include "audio_runtime.h"
#include "collision.h"
#include "ped_scan.h"
#include "performance_mode.h"
#include "stencil.h"
#include "stencil_render.h"

namespace
{
using stencil::Edge;
using stencil::EdgeIndex;
using stencil::ShadowObject;
using stencil::Vec3;
using performance::enabled;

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
    unsigned records = 0;
    unsigned worldCount = 0;
    unsigned room = 0;
    unsigned finished = 0;
    Vec3 extrusion{};
    unsigned mxcsr = 0;
    ShadowObject* destination = nullptr;
    Vec3* vertices = nullptr;
    unsigned capCount = 0;
};

struct Capture
{
    Job& job;
    Edge* list = nullptr;
    std::uint16_t* count = nullptr;
    bool aborted = false;
};

using Process = bool (__cdecl*)(void* camera);
using BuildObject = bool (__cdecl*)(ShadowObject*, void* camera);

std::uintptr_t imageBase = 0;
HMODULE pluginModule = nullptr;
constexpr auto kObjectRva = 0x310310;
constexpr auto kProcessRva = 0x311D90;
constexpr auto kWorldScratchRva = 0x86A178;
constexpr auto kSunRva = 0x4D5244;
constexpr auto kSpriteInitRva = 0x327350;
std::uintptr_t nativeEdge = 0;

struct Batch
{
    std::array<Job, kBatchSize> jobs;
    TP_CALLBACK_ENVIRON environment;
    PTP_POOL pool = nullptr;
    unsigned count = 0;
};

thread_local Capture* capture = nullptr;
thread_local Batch* frame = nullptr;
thread_local EdgeIndex mainIndex;
thread_local const Edge* lastList = nullptr;
thread_local const std::uint16_t* lastCount = nullptr;
thread_local unsigned expectedCount = 0;
INIT_ONCE workerSetup = INIT_ONCE_STATIC_INIT;
Batch* workerBatch = nullptr;
SRWLOCK batchLock = SRWLOCK_INIT;

bool WorkerSitesStillMatch() noexcept;

void Run(Job& job) noexcept
{
    job.index.Reset();
    std::uint16_t edges = 0;
    for (unsigned i = 0; i < job.records; ++i)
        job.index.Toggle(job.visible.data(), edges, job.recorded[i]);

    const auto mxcsr = _mm_getcsr();
    _mm_setcsr(job.mxcsr);
    job.finished = stencil::BuildSides(job.visible.data(), edges, job.world.data(),
                                       job.extrusion, job.sides.data(), job.room);
    _mm_setcsr(mxcsr);
}

void CALLBACK WorkCallback(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept
{
    Run(*static_cast<Job*>(context));
}

BOOL CALLBACK ConfigureWorkers(PINIT_ONCE, void*, void**) noexcept
{
    wchar_t config[MAX_PATH];
    const DWORD length = GetModuleFileNameW(pluginModule, config, MAX_PATH);
    if (length < 4 || length >= MAX_PATH)
        return TRUE;
    std::wmemcpy(config + length - 4, L".ini", 5);
    constexpr auto missing = static_cast<UINT>(-1);
    auto workers = GetPrivateProfileIntW(L"Shadows", L"WorkerThreads", -1, config);
    if (workers == missing)
    {
        constexpr wchar_t legacy[] = L"StencilShadowFix.ini";
        auto* directory = std::wcsrchr(config, L'\\');
        if (directory && directory + 1 - config + std::size(legacy) <= MAX_PATH)
        {
            std::wmemcpy(directory + 1, legacy, std::size(legacy));
            workers = GetPrivateProfileIntW(L"Shadows", L"WorkerThreads", 0, config);
        }
    }
    if (workers != 1 || !WorkerSitesStillMatch())
        return TRUE;

    auto* batch = new (std::nothrow) Batch;
    if (!batch)
        return TRUE;
    batch->pool = CreateThreadpool(nullptr);
    if (batch->pool)
    {
        InitializeThreadpoolEnvironment(&batch->environment);
        SetThreadpoolThreadMaximum(batch->pool, 3);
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
                delete batch;
                return TRUE;
            }
        }
        workerBatch = batch;
    }
    else
        delete batch;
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
            if (state.list == list && state.count == count && *count == 0 &&
                a < kWorldVertices && b < kWorldVertices && job.records < job.recorded.size())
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
        mainIndex.Reset();
        lastList = list;
        lastCount = count;
        expectedCount = 0;
    }
    if (lastList != list || lastCount != count || expectedCount != *count)
        return stencil::ToggleLinear(list, *count, edge);

    const auto slot = mainIndex.Toggle(list, *count, edge);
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
    if (!frame || frame->count >= frame->jobs.size() || object->type != 1 ||
        object->faces < kMinFaces || !object->vertices || camera == nullptr)
        return original(object, camera);

    const auto* world = *reinterpret_cast<const Vec3* const*>(imageBase + kWorldScratchRva);
    if (!world)
        return original(object, camera);

    auto& job = frame->jobs[frame->count];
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
    if (frame->count++ != 0)
        SubmitThreadpoolWork(job.work);
    return result;
}

bool __cdecl ProcessHook(void* camera) noexcept
{
    const auto original = reinterpret_cast<Process>(imageBase + kProcessRva);
    if (!performance::IsEnabled() || frame)
        return original(camera);

    InitOnceExecuteOnce(&workerSetup, ConfigureWorkers, nullptr, nullptr);
    if (!workerBatch || !TryAcquireSRWLockExclusive(&batchLock))
        return original(camera);

    // The stock side pass uses x87, while the worker uses SSE2 for float sums.
    unsigned short controlWord = 0;
    __asm fnstcw controlWord
    if (((controlWord & 0x0C00u) << 3) != (_mm_getcsr() & 0x6000u))
    {
        ReleaseSRWLockExclusive(&batchLock);
        return original(camera);
    }

    auto& batch = *workerBatch;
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
    for (unsigned i = 1; i < batch.count; ++i)
        WaitForThreadpoolWorkCallbacks(batch.jobs[i].work, FALSE);

    for (unsigned i = 0; i < batch.count; ++i)
    {
        auto& job = batch.jobs[i];
        auto& output = *job.destination;
        if (output.vertices == job.vertices && output.count == job.capCount &&
            output.capacity >= output.count && job.finished <= output.capacity - output.count)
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

constexpr std::array<CallSite, 6> kEdgeCalls{{
    {0x30FEFC, {0xE8,0x6F,0xFB,0xFF,0xFF,0x8B,0x4C,0x24}},
    {0x30FF10, {0xE8,0x5B,0xFB,0xFF,0xFF,0x8B,0x54,0x24}},
    {0x30FF22, {0xE8,0x49,0xFB,0xFF,0xFF,0x8B,0x46,0x0C}},
    {0x3106D6, {0xE8,0x95,0xF3,0xFF,0xFF,0x8B,0x4C,0x24}},
    {0x3106EA, {0xE8,0x81,0xF3,0xFF,0xFF,0x8B,0x54,0x24}},
    {0x3106FC, {0xE8,0x6F,0xF3,0xFF,0xFF,0x8B,0x46,0x0C}}
}};
constexpr CallSite kObjectCall{0x311E41, {0xE8,0xCA,0xE4,0xFF,0xFF,0x83,0xC4,0x08}};
constexpr CallSite kProcessCall{0x13C1AB, {0xE8,0xE0,0x5B,0x1D,0x00,0xA0,0x88,0x30}};
constexpr CallSite kRenderVolumesCall{0x3114D8, {0xE8,0x73,0xF8,0xFF,0xFF,0x8B,0x15,0x24}};
constexpr CallSite kTouchBoundCall{0x1344CF, {0xE8,0x1C,0xF0,0xFF,0xFF,0x0F,0xBF,0x4E}};
// Idle initializes sprites before simulation. SA-MP replaces the later call
// to CGame::Process, so the shortcut runs at the earlier, shared call site.
constexpr CallSite kSpriteInitCall{0x13E96D, {0xE8,0xDE,0x89,0x1E,0x00,0xE8,0x89,0xAE}};

void __cdecl SpriteInitHook() noexcept
{
    performance::PollShortcut();
    reinterpret_cast<void (__cdecl*)()>(imageBase + kSpriteInitRva)();
}

bool ReadableImageCode(std::uintptr_t rva, std::size_t length) noexcept
{
    const auto address = imageBase + rva;
    MEMORY_BASIC_INFORMATION region{};
    if (VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) != sizeof(region) ||
        reinterpret_cast<std::uintptr_t>(region.AllocationBase) != imageBase ||
        region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD) != 0)
        return false;
    const auto mode = region.Protect & 0xFF;
    return (mode == PAGE_EXECUTE_READ || mode == PAGE_EXECUTE_READWRITE || mode == PAGE_EXECUTE_WRITECOPY) &&
           length <= region.RegionSize - (address - reinterpret_cast<std::uintptr_t>(region.BaseAddress));
}

bool Matches(const CallSite& site) noexcept
{
    return ReadableImageCode(site.rva, site.signature.size()) &&
           std::memcmp(reinterpret_cast<const void*>(imageBase + site.rva),
                       site.signature.data(), site.signature.size()) == 0;
}

template<std::size_t N>
bool MatchesFunction(std::uintptr_t rva, std::size_t size, std::uint64_t expected,
                     const std::array<std::uintptr_t, N>& operands) noexcept
{
    if (!ReadableImageCode(rva, size))
        return false;
    const auto* code = reinterpret_cast<const std::uint8_t*>(imageBase + rva);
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

template<class Hook>
bool PointsTo(const CallSite& site, Hook hook) noexcept
{
    if (!ReadableImageCode(site.rva, site.signature.size()))
        return false;
    const auto address = imageBase + site.rva;
    const auto* code = reinterpret_cast<const std::uint8_t*>(address);
    std::uint32_t offset = 0;
    std::memcpy(&offset, code + 1, sizeof(offset));
    return code[0] == 0xE8 && offset == reinterpret_cast<std::uintptr_t>(hook) - (address + 5);
}

bool WorkerSitesStillMatch() noexcept
{
    for (const auto& site : kEdgeCalls)
        if (!PointsTo(site, &EdgeHook))
            return false;
    return PointsTo(kObjectCall, &ObjectHook) && PointsTo(kProcessCall, &ProcessHook) &&
           MatchesFunction(kObjectRva, 0x7D4, 0x07EB37A52295D844ull,
                           std::array{kEdgeCalls[3].rva + 1, kEdgeCalls[4].rva + 1, kEdgeCalls[5].rva + 1}) &&
           MatchesFunction(kProcessRva, 0x118, 0xE86051C2BA0287D8ull, std::array{kObjectCall.rva + 1});
}

class WritableCode
{
public:
    WritableCode(std::uintptr_t start, std::size_t length) noexcept
        : code_(reinterpret_cast<void*>(imageBase + start)), size_(length),
          writable_(VirtualProtect(code_, size_, PAGE_EXECUTE_READWRITE, &old_) != FALSE) {}

    ~WritableCode()
    {
        if (writable_)
        {
            DWORD unused = 0;
            VirtualProtect(code_, size_, old_, &unused);
            FlushInstructionCache(GetCurrentProcess(), code_, size_);
        }
    }

    explicit operator bool() const noexcept { return writable_; }

private:
    void* code_;
    std::size_t size_;
    DWORD old_ = 0;
    bool writable_;
};

template<class Hook>
void Redirect(const CallSite& site, Hook hook) noexcept
{
    const auto address = imageBase + site.rva;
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
    return imageBase == 0x400000 &&
           MatchesFunction(0x3113B0, 0x329, 0x6A4BE286413BD3EDull, raw) &&
           MatchesFunction(0x310D50, 0x40A, 0x5BEA2D16F8AF6DE8ull, raw) &&
           MatchesFunction(0x310CC0, 0x8D, 0xF429A52F5380B20Bull, raw) &&
           MatchesFunction(0x3FC200, 0xC3, 0xE3C78BD7390CF61Cull, raw) &&
           MatchesFunction(0x3EF450, 0xC4, 0x21A43290FB5F32EAull, raw) &&
           MatchesFunction(0x3EF520, 0x2F, 0xBE8B8F299F906F63ull, raw) &&
           MatchesFunction(0x3EF6B0, 0x13F, 0x0DBCAB39AA947897ull, raw) &&
           MatchesFunction(0x40E270, 0x6D4, 0xE0AA5BCAF7384AD8ull, raw) &&
           MatchesFunction(0x40E970, 0x12, 0x534EE7230A47F919ull, raw);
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
        {0x418AF6, 0x1A8, 0x6A8C7EFD598DDBA1ull},
        {0x419A5E, 0x58,  0x8D68B80A7825F4D6ull},
        {0x4165B0, 6,     0x32E030688F9F120Aull},
        {0x401487, 11,    0xC222AEEA31706F75ull},
        {0x4165B6, 0x5EA, 0xA6E75C2F79E40C6Dull},
        {0x4120C0, 0x6B,  0x9E7A053E1B1F7786ull},
        {0x4082C0, 0x21,  0x280B6C925631C0C9ull},
        {0x40FE60, 0x25,  0x2CCAF4228C86286Aull},
        {0x59C730, 0x5B,  0x75C355126B7D0461ull},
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
    return imageBase == 0x400000 &&
           MatchesFunction(0x17950, 0x29B, 0x2E75CB6CB16EFC17ull, raw) &&
           MatchesFunction(0x140F0, 0x6E8, 0x54C36B326FD4DD28ull, raw) &&
           MatchesFunction(0x15E6B0, 0x20, 0x99DFD4D4B37D7B3Cull, raw) &&
           MatchesFunction(0x15E6D0, 0x20, 0x0D7CDF22B23B26C9ull, raw);
}

bool NativeTouchBoundsMatch() noexcept
{
    constexpr std::array<std::uintptr_t, 0> raw{};
    return imageBase == 0x400000 &&
           MatchesFunction(0x1344B0, 0x8A, 0x57C0C981DDA4B1B3ull, raw) &&
           MatchesFunction(0x00122A, 0x0C, 0x48FCCE683B23FE11ull, raw) &&
           // The cache only handles placements without a matrix. Keep that
           // branch exact and let the live transform handle the matrix path.
           MatchesFunction(0x1334F0, 0x0A, 0xFA3C3105D8C381CAull, raw) &&
           MatchesFunction(0x13353F, 0x1C, 0xAF43E3CB1B4260A4ull, raw) &&
           MatchesFunction(0x14ECE0, 0x40, 0xEFDAEF46AD0BFB09ull, raw);
}

void InstallRayScan() noexcept
{
    constexpr auto entry = 0x17AF8;
    WritableCode code(entry, 8);
    if (code)
        RedirectJump(entry, &collision::StartRayScan, 8);
}

void InstallPedScan() noexcept
{
    constexpr auto initialize = 0x1FFC39;
    constexpr auto denseSector = 0x1FFCD0;
    constexpr auto rankSearch = 0x1FFD4E;
    struct SectorLimit { std::uintptr_t first; void (*hook)(); std::size_t size; };
    constexpr SectorLimit floors[] = {
        {0x1FFAF0, &crowd::MinSectorX, 5},
        {0x1FFB4D, &crowd::MinSectorY, 6},
        {0x1FFBA7, &crowd::MaxSectorX, 7},
        {0x1FFC05, &crowd::MaxSectorY, 7}
    };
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
    if (NativeContactMatches())
    {
        constexpr auto refine = 0x19BC0;
        WritableCode refineCode(refine, 0x68);
        if (refineCode)
        {
            RedirectJump(refine, &collision::RefineReverseContacts, 6);
            // Read the selected face list at [esp+14h] and its length at
            // [esp+3Ch]. Both frame slots are unused by the native loop.
            const std::uint8_t selectedFace[] = {0x8B, 0x44, 0x24, 0x14, 0x8B, 0x04, 0xB8};
            std::memcpy(reinterpret_cast<void*>(imageBase + 0x19BE0), selectedFace, sizeof(selectedFace));
            *reinterpret_cast<std::uint8_t*>(imageBase + 0x19C27) = 0x3C;
        }
    }
}

void Install(HMODULE module) noexcept
{
    pluginModule = module;
    imageBase = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (!imageBase)
        return;
    const bool shadowMatches = std::all_of(kEdgeCalls.begin(), kEdgeCalls.end(), &Matches);
    const bool collisionMatches = NativeCollisionMatches();
    const bool rayMatches = NativeRayMatches();
    const bool boundsMatch = NativeTouchBoundsMatch();
    const bool renderMatches = NativeStencilRenderMatches();
    const bool pedScanMatches = imageBase == 0x400000 &&
        MatchesFunction(0x1FFA20, 0x435, 0xEC7758ED865DA0E4ull, std::array<std::uintptr_t, 0>{});
    constexpr auto alphaSort = 0x333910;
    const bool alphaMatches = imageBase == 0x400000 &&
        MatchesFunction(alphaSort, 0x73, 0x47A73673B01452AAull, std::array<std::uintptr_t, 0>{});
    if (!shadowMatches && !collisionMatches && !rayMatches && !boundsMatch && !renderMatches &&
        !pedScanMatches && !alphaMatches)
        return;

    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(module), &pinned))
        return;

    if (imageBase == 0x400000 && Matches(kSpriteInitCall))
    {
        WritableCode frameCall(kSpriteInitCall.rva, 5);
        if (frameCall)
            Redirect(kSpriteInitCall, &SpriteInitHook);
    }

    if (collisionMatches)
        InstallCollision();
    if (rayMatches)
        InstallRayScan();
    if (pedScanMatches)
        InstallPedScan();
    if (alphaMatches)
    {
        WritableCode code(alphaSort, 8);
        if (code)
            RedirectJump(alphaSort, &crowd::FindAlphaSlot, 8);
    }
    if (boundsMatch)
    {
        WritableCode bounds(kTouchBoundCall.rva, 5);
        if (bounds)
            Redirect(kTouchBoundCall, &collision::ReuseBoundCentre);
    }
    if (renderMatches)
    {
        WritableCode render(kRenderVolumesCall.rva, 5);
        if (render)
            Redirect(kRenderVolumesCall, &stencil::RenderVolumesHook);
    }
    if (!shadowMatches)
        return;

    const bool pristineWorkers = Matches(kProcessCall) && Matches(kObjectCall) &&
        MatchesFunction(kObjectRva, 0x7D4, 0x532ECA30CFAAD650ull, std::array<std::uintptr_t, 0>{}) &&
        MatchesFunction(kProcessRva, 0x118, 0x9382886C0381BF98ull, std::array<std::uintptr_t, 0>{});

    WritableCode edgePage1(kEdgeCalls[0].rva, kEdgeCalls[2].rva + 5 - kEdgeCalls[0].rva);
    WritableCode edgePage2(kEdgeCalls[3].rva, kEdgeCalls[5].rva + 5 - kEdgeCalls[3].rva);
    if (!edgePage1 || !edgePage2)
        return;
    nativeEdge = imageBase + 0x30FA70;
    for (const auto& site : kEdgeCalls)
        Redirect(site, &EdgeHook);

    if (pristineWorkers)
    {
        WritableCode object(kObjectCall.rva, 5);
        WritableCode process(kProcessCall.rva, 5);
        if (object && process)
        {
            Redirect(kObjectCall, &ObjectHook);
            Redirect(kProcessCall, &ProcessHook);
        }
    }
}
}

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        Install(module);
        StartAudioRuntime(module);
    }
    return TRUE;
}
