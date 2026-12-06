#include "collision.h"

#include <windows.h>
#include <emmintrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace collision
{
namespace
{
enum : unsigned
{
    kMinimumFaces = 96,
    kParallelFaces = 256,
    kMaximumFaces = 4096,
    kChunkFaces = 64,
    kGameHitLimit = 599,
};

struct Sphere
{
    float center[3];
    float radius;
};

struct Bounds
{
    float min[3], max[3];
};

struct FaceGroup
{
    Bounds bounds;
    std::int16_t first, last;
};

struct Vertex
{
    std::int16_t x, y, z;
};

struct Triangle
{
    std::uint16_t a, b, c;
    std::uint8_t material, light;
};

struct Plane
{
    std::int16_t x, y, z, distance;
    std::uint8_t orientation, padding;
};

struct Model
{
    std::int16_t spheres, boxes, triangles;
    std::uint8_t lines, flags;
    const void* sphereData;
    const void* boxData;
    const void* lineData;
    const Vertex* vertices;
    const Triangle* faces;
    const Plane* planes;
};

static_assert(sizeof(Vertex) == 6 && sizeof(Triangle) == 8 && sizeof(Plane) == 10);
static_assert(sizeof(Sphere) == 16 && sizeof(FaceGroup) == 28);
static_assert(offsetof(Model, flags) == 7 && offsetof(Model, vertices) == 0x14 &&
              offsetof(Model, faces) == 0x18 && offsetof(Model, planes) == 0x1C);

using SphereTriangle = bool (__cdecl*)(const Sphere*, const Vertex*, const Triangle*, const Plane*);
using SphereBox = bool (__cdecl*)(const Sphere*, const Bounds*);

struct Scan
{
    Sphere sphere;
    const Vertex* vertices;
    const Triangle* triangles;
    const Plane* planes;
    unsigned count;
    bool indexed;
    float paddedRadius;
    std::array<std::uint16_t, kMaximumFaces> indices;
    std::array<std::uint8_t, kMaximumFaces> hits;
};

struct Work
{
    using Test = void (*)(void*, unsigned, unsigned) noexcept;
    void* data;
    Test test;
    unsigned count, chunk;
    unsigned mxcsr;
    unsigned short x87;
    std::atomic<unsigned> next{0};
};

struct Pool
{
    PTP_POOL pool;
    std::array<PTP_WORK, 2> work;
    std::atomic<Work*> current;
};

INIT_ONCE initPool = INIT_ONCE_STATIC_INIT;
SRWLOCK poolLock = SRWLOCK_INIT;
Pool pool{};

bool NativeBytes(std::uintptr_t address, const char* code, std::size_t length) noexcept
{
    return std::memcmp(reinterpret_cast<const void*>(address), code, length) == 0;
}

bool UsesOriginalPlaneScales() noexcept
{
    return NativeBytes(0x858BFC, "\x00\x00\x80\x39", 4) &&
           NativeBytes(0x858B88, "\x00\x00\x00\x3C", 4);
}

float PaddedRadius(const Sphere& sphere) noexcept
{
    // An int16 normal scaled by 1/4096 has magnitude at most 8 per axis.
    // Leave room for rounding in both dot products, including the game's
    // single-precision x87 mode. Borderline faces go to the original test.
    const auto sum = std::abs(sphere.center[0]) + std::abs(sphere.center[1]) + std::abs(sphere.center[2]);
    const auto error = (8.f * sum + 256.f + sphere.radius) * 0x1p-17f;
    const auto radius = sphere.radius + error;
    return std::isfinite(radius) && sphere.radius >= 0.f ? radius : -1.f;
}

__m128 UnpackPlane(const Plane& plane) noexcept
{
    const auto packed = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&plane));
    return _mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(packed, packed), 16));
}

template<typename Index, typename Accept>
void ForPlaneCandidates(const Sphere& sphere, const Plane* planes, unsigned count,
                        float paddedRadius, Index indexAt, Accept accept) noexcept
{
    unsigned i = 0;
    const auto x = _mm_set1_ps(sphere.center[0] * (1.f / 4096));
    const auto y = _mm_set1_ps(sphere.center[1] * (1.f / 4096));
    const auto z = _mm_set1_ps(sphere.center[2] * (1.f / 4096));
    const auto distance = _mm_set1_ps(1.f / 128);
    const auto limit = _mm_set1_ps(paddedRadius);
    const auto sign = _mm_set1_ps(-0.f);

    for (; paddedRadius >= 0.f && i + 4 <= count; i += 4)
    {
        const unsigned indices[] = {indexAt(i), indexAt(i + 1), indexAt(i + 2), indexAt(i + 3)};
        auto nx = UnpackPlane(planes[indices[0]]);
        auto ny = UnpackPlane(planes[indices[1]]);
        auto nz = UnpackPlane(planes[indices[2]]);
        auto d  = UnpackPlane(planes[indices[3]]);
        _MM_TRANSPOSE4_PS(nx, ny, nz, d);
        const auto dot = _mm_add_ps(_mm_add_ps(_mm_mul_ps(nx, x), _mm_mul_ps(nz, z)), _mm_mul_ps(ny, y));
        const auto normalDistance = _mm_andnot_ps(sign, _mm_sub_ps(dot, _mm_mul_ps(d, distance)));
        auto candidates = static_cast<unsigned>(_mm_movemask_ps(_mm_cmpnlt_ps(limit, normalDistance)));
        while (candidates)
        {
            unsigned long lane;
            _BitScanForward(&lane, candidates);
            accept(i + lane, indices[lane]);
            candidates &= candidates - 1;
        }
    }
    for (; i < count; ++i)
        accept(i, indexAt(i));
}

template<bool Indexed>
void FilterPlanes(Scan& scan) noexcept
{
    unsigned kept = 0;
    ForPlaneCandidates(scan.sphere, scan.planes, scan.count, scan.paddedRadius,
        [&](unsigned i) { return Indexed ? scan.indices[i] : i; },
        [&](unsigned, unsigned index) { scan.indices[kept++] = static_cast<std::uint16_t>(index); });
    scan.count = kept;
    scan.indexed = true;
}

template<bool Indexed>
void TestRange(Scan& scan, unsigned first, unsigned end) noexcept
{
    const auto test = reinterpret_cast<SphereTriangle>(0x4165B0);
    for (auto i = first; i < end; ++i)
    {
        const auto index = Indexed ? scan.indices[i] : i;
        scan.hits[i] = test(&scan.sphere, scan.vertices, scan.triangles + index, scan.planes + index);
    }
}

void TestRange(Scan& scan, unsigned first, unsigned end) noexcept
{
    if (scan.indexed)
        TestRange<true>(scan, first, end);
    else
        TestRange<false>(scan, first, end);
}

void TestFaces(void* data, unsigned first, unsigned end) noexcept
{
    TestRange(*static_cast<Scan*>(data), first, end);
}

void Run(Work& work) noexcept
{
    for (;;)
    {
        const auto first = work.next.fetch_add(work.chunk, std::memory_order_relaxed);
        if (first >= work.count)
            return;

        work.test(work.data, first, (std::min)(first + work.chunk, work.count));
    }
}

void CALLBACK WorkCallback(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept
{
    unsigned short saved;
    __asm fnstcw saved
    auto& work = *static_cast<Pool*>(context)->current.load(std::memory_order_acquire);
    const auto control = work.x87;
    const auto savedMxcsr = _mm_getcsr();
    _mm_setcsr(work.mxcsr);
    __asm fldcw control
    Run(work);
    _mm_setcsr(savedMxcsr);
    __asm
    {
        fnclex
        fldcw saved
    }
}

BOOL CALLBACK CreatePool(PINIT_ONCE, void*, void**) noexcept
{
    pool.pool = CreateThreadpool(nullptr);
    if (!pool.pool)
        return FALSE;

    SetThreadpoolThreadMaximum(pool.pool, static_cast<DWORD>(pool.work.size()));
    TP_CALLBACK_ENVIRON environment{};
    InitializeThreadpoolEnvironment(&environment);
    SetThreadpoolCallbackPool(&environment, pool.pool);

    for (auto& work : pool.work)
        work = CreateThreadpoolWork(&WorkCallback, &pool, &environment);

    DestroyThreadpoolEnvironment(&environment);
    if (pool.work[0] && pool.work[1])
        return TRUE;

    for (auto& work : pool.work)
    {
        if (work)
            CloseThreadpoolWork(work);
        work = nullptr;
    }
    CloseThreadpool(pool.pool);
    pool.pool = nullptr;
    return FALSE;
}

bool ParallelTest(Work& work, unsigned workers) noexcept
{
    if (!TryAcquireSRWLockExclusive(&poolLock))
        return false;

    if (!InitOnceExecuteOnce(&initPool, &CreatePool, nullptr, nullptr))
    {
        ReleaseSRWLockExclusive(&poolLock);
        return false;
    }

    pool.current.store(&work, std::memory_order_release);
    for (unsigned i = 0; i < workers; ++i)
        SubmitThreadpoolWork(pool.work[i]);

    Run(work);

    for (unsigned i = 0; i < workers; ++i)
        WaitForThreadpoolWorkCallbacks(pool.work[i], TRUE);
    pool.current.store(nullptr, std::memory_order_release);
    ReleaseSRWLockExclusive(&poolLock);
    return true;
}

bool SelectGroups(const Model& model, Scan& scan) noexcept
{
    const auto* faceData = reinterpret_cast<const std::byte*>(model.faces);
    std::int32_t groupCount;
    std::memcpy(&groupCount, faceData - sizeof(groupCount), sizeof(groupCount));
    if (groupCount < 1 || groupCount > model.triangles)
        return false;

    const auto overlaps = reinterpret_cast<SphereBox>(0x4120C0);
    scan.count = 0;
    for (int i = 0; i < groupCount; ++i)
    {
        FaceGroup group;
        std::memcpy(&group, faceData - sizeof(groupCount) - (i + 1) * sizeof(group), sizeof(group));
        if (!overlaps(&scan.sphere, &group.bounds))
            continue;

        if (group.first < 0 || group.last < group.first || group.last >= model.triangles)
            return false;

        const auto length = static_cast<unsigned>(group.last - group.first + 1);
        if (length > kMaximumFaces - scan.count)
            return false;

        for (int index = group.first; index <= group.last; ++index)
            scan.indices[scan.count++] = static_cast<std::uint16_t>(index);
    }
    return true;
}

__declspec(noinline) int ScanModel(const Model& model, const Sphere& sphere,
                                   unsigned* output, bool grouped) noexcept
{
    unsigned short control;
    __asm fnstcw control
    const auto mxcsr = _mm_getcsr();
    if ((control & 0x3F) != 0x3F || (mxcsr & 0x1F80) != 0x1F80 ||
        !model.faces || !model.planes || !model.vertices || model.triangles > kMaximumFaces)
        return -1;

    // Some loaders install their other ASIs after this one. Recheck the
    // entries that a detour would overwrite before calling them on workers.
    if (!NativeBytes(0x4165B0, "\x90\xE9\xD1\xAE\xFE\xFF", 6) ||
        !NativeBytes(0x401487, "\x81\xEC\xC8\x00\x00\x00\xE9", 7) ||
        !NativeBytes(0x4165B6, "\x8B\x84\x24\xD8\x00\x00\x00", 7) ||
        !NativeBytes(0x4082C0, "\xD9\x41\x08\xD9\x41\x04", 6) ||
        !NativeBytes(0x40FE60, "\x8B\x44\x24\x08\xD9\x40\x08", 7) ||
        !NativeBytes(0x59C730, "\x83\xEC\x0C\x8B\x4C\x24\x18", 7) ||
        (grouped && !NativeBytes(0x4120C0, "\x8B\x4C\x24\x04\xD9\x01", 6)))
        return -1;

    Scan scan;
    scan.sphere = sphere;
    scan.vertices = model.vertices;
    scan.triangles = model.faces;
    scan.planes = model.planes;
    scan.count = model.triangles;
    scan.indexed = grouped;

    scan.paddedRadius = UsesOriginalPlaneScales() ? PaddedRadius(sphere) : -1.f;

    if (grouped && !SelectGroups(model, scan))
        return -1;

    if (scan.count < kMinimumFaces)
        return -1;
    if (scan.paddedRadius >= 0.f)
    {
        if (grouped)
            FilterPlanes<true>(scan);
        else
            FilterPlanes<false>(scan);
    }
    Work work{&scan, &TestFaces, scan.count, kChunkFaces, mxcsr, control};
    if (scan.count < kParallelFaces || !ParallelTest(work, scan.count >= 2 * kParallelFaces ? 2 : 1))
        TestRange(scan, 0, scan.count);

    // The grouped legacy loop applies its hit limit inside each group, so
    // let it run unchanged if a grouped result reaches that boundary.
    if (grouped && std::count(scan.hits.begin(), scan.hits.begin() + scan.count, 1) >= kGameHitLimit)
        return -1;

    unsigned count = 0;
    for (unsigned i = 0; i < scan.count && count < kGameHitLimit; ++i)
    {
        if (scan.hits[i])
            output[count++] = scan.indexed ? scan.indices[i] : i;
    }
    return static_cast<int>(count);
}

int __cdecl CollectForward(const Model* model, const Sphere* sphere) noexcept
{
    return ScanModel(*model, *sphere, reinterpret_cast<unsigned*>(0x9666E0), (model->flags & 2) != 0);
}

int __cdecl CollectReverse(const Model* model, const Sphere* sphere) noexcept
{
    return ScanModel(*model, *sphere, reinterpret_cast<unsigned*>(0x965B30), false);
}

struct ContactSphere
{
    Sphere geometry;
    std::uint8_t surface[4];
};

static_assert(sizeof(ContactSphere) == 20);

struct ContactMask
{
    unsigned count;
    std::array<std::uint32_t, (kGameHitLimit + 31) / 32> candidates;
};

struct ContactCache
{
    const std::byte* frame = nullptr;
    const Model* model = nullptr;
    unsigned next = 0;
    std::array<ContactMask, 128> spheres;
    std::array<unsigned, kGameHitLimit> selected;
};

struct ContactWork
{
    const Model& model;
    unsigned faces;
    ContactMask* results;
};

thread_local ContactCache contactCache;

void FilterContactPlanes(void* data, unsigned first, unsigned end) noexcept
{
    const auto& work = *static_cast<ContactWork*>(data);
    const auto* spheres = reinterpret_cast<const ContactSphere*>(0x967340);
    const auto* sphereIds = reinterpret_cast<const unsigned*>(0x967140);
    const auto* triangleIds = reinterpret_cast<const unsigned*>(0x965B30);
    for (auto i = first; i < end; ++i)
    {
        auto& result = work.results[i];
        const auto* sphere = spheres + sphereIds[i];
        result.count = 0;
        result.candidates.fill(0);
        const auto radius = PaddedRadius(sphere->geometry);
        ForPlaneCandidates(sphere->geometry, work.model.planes, work.faces, radius,
            [&](unsigned face) { return triangleIds[face]; },
            [&](unsigned face, unsigned)
            {
                result.candidates[face / 32] |= 1u << (face % 32);
                ++result.count;
            });
    }
}

template<typename T>
T& Local(std::byte* frame, unsigned offset) noexcept
{
    return *reinterpret_cast<T*>(frame + offset);
}

bool CollectContactMasks(const Model& model, unsigned sphereCount, unsigned faceCount,
                         ContactMask* results) noexcept
{
    if (sphereCount < 8 || sphereCount > 128 || faceCount > kGameHitLimit ||
        sphereCount * faceCount < 768 || !model.planes || !UsesOriginalPlaneScales() ||
        !NativeBytes(0x416BA0, "\x81\xEC\x38\x01\x00\x00", 6) ||
        !NativeBytes(0x416C38, "\xD8\x5E\x0C\xDF\xE0\xF6\xC4\x41", 8))
        return false;

    const auto* sphereIds = reinterpret_cast<const unsigned*>(0x967140);
    const auto* triangleIds = reinterpret_cast<const unsigned*>(0x965B30);
    for (unsigned i = 0; i < sphereCount; ++i)
        if (sphereIds[i] >= 128)
            return false;
    for (unsigned i = 0; i < faceCount; ++i)
        if (triangleIds[i] >= static_cast<unsigned>(model.triangles))
            return false;

    unsigned short control;
    __asm fnstcw control
    const auto mxcsr = _mm_getcsr();
    if ((control & 0x3F) != 0x3F || (mxcsr & 0x1F80) != 0x1F80)
        return false;

    ContactWork contacts{model, faceCount, results};
    Work work{&contacts, &FilterContactPlanes, sphereCount, 2, mxcsr, control};
    return ParallelTest(work, 2);
}

void __cdecl PrepareReverseContact(const Model* model, std::byte* frame) noexcept
{
    const auto index = Local<unsigned>(frame, 0x18);
    auto& cache = contactCache;
    if (index == 0)
    {
        cache.frame = nullptr;
        const auto spheres = Local<unsigned>(frame, 0x2C);
        const auto faces = Local<unsigned>(frame, 0x28);
        constexpr unsigned contactLimit = 31;
        const auto used = (std::min)(Local<unsigned>(frame, 0x20), contactLimit);
        const auto remaining = contactLimit - used;
        // The native loop can stop early. Avoid preparing a whole batch when
        // the output is nearly full.
        if (remaining < 8 || 2 * remaining < spheres ||
            !CollectContactMasks(*model, spheres, faces, cache.spheres.data()))
            return;
        cache.frame = frame;
        cache.model = model;
        cache.next = 0;
    }

    if (cache.frame != frame || cache.model != model || cache.next != index || index >= cache.spheres.size())
        return;

    ++cache.next;
    const auto& result = cache.spheres[index];
    if (result.count == Local<unsigned>(frame, 0x28))
        return;

    // The game's contact routine can depend on its calling thread's stack.
    // Keep its calls on the game thread and preserve the candidate order.
    const auto* source = reinterpret_cast<const unsigned*>(0x965B30);
    unsigned count = 0;
    for (unsigned word = 0; word < result.candidates.size(); ++word)
    {
        for (auto bits = result.candidates[word]; bits; bits &= bits - 1)
        {
            unsigned long bit;
            _BitScanForward(&bit, bits);
            cache.selected[count++] = source[word * 32 + bit];
        }
    }
    Local<const unsigned*>(frame, 0x14) = cache.selected.data();
    Local<unsigned>(frame, 0x3C) = count;
}

const std::uintptr_t forwardDone = 0x418C88;
const std::uintptr_t forwardUngrouped = 0x418C3B;
const std::uintptr_t forwardGrouped = 0x418B1F;
const std::uintptr_t reverseDone = 0x419AB0;
const std::uintptr_t reverseOriginal = 0x419A66;
const std::uintptr_t refineOriginal = 0x419BC6;
}

__declspec(naked) void ScanForward()
{
    __asm
    {
        cmp word ptr [ebx+4], kMinimumFaces
        jl original
        pushad
        mov eax, [esp+0xC]
        add eax, 0x58
        push eax
        push ebx
        call CollectForward
        add esp, 8
        test eax, eax
        js restoreOriginal
        mov [esp+8], eax
        mov edx, [esp+0xC]
        mov [edx+0x44], eax
        mov eax, [edx+0x4C]
        mov [esp], eax
        popad
        jmp dword ptr [forwardDone]
    restoreOriginal:
        popad
    original:
        test byte ptr [ebx+7], 2
        jz noGroups
        jmp dword ptr [forwardGrouped]
    noGroups:
        jmp dword ptr [forwardUngrouped]
    }
}

__declspec(naked) void ScanReverse()
{
    __asm
    {
        xor esi, esi
        cmp word ptr [ebp+4], si
        jle done
        cmp word ptr [ebp+4], kMinimumFaces
        jl original
        cmp dword ptr [esp+0x28], 0
        jne original
        pushad
        mov eax, [esp+0xC]
        add eax, 0x78
        push eax
        push ebp
        call CollectReverse
        add esp, 8
        test eax, eax
        js restoreOriginal
        mov edx, [esp+0xC]
        mov [edx+0x28], eax
        popad
    done:
        jmp dword ptr [reverseDone]
    restoreOriginal:
        popad
    original:
        jmp dword ptr [reverseOriginal]
    }
}

__declspec(naked) void RefineReverseContacts()
{
    __asm
    {
        mov eax, [esp+0x28]
        mov [esp+0x3C],eax
        mov dword ptr [esp+0x14],0x965B30
        cmp eax, 6
        jl original
        cmp dword ptr [esp+0x2C], 8
        jl original
        push ecx
        mov ecx, eax
        imul ecx, dword ptr [esp+0x30]
        cmp ecx, 768
        pop ecx
        jl original
        // Leave the original collision routine's stack workspace intact.
        sub esp, 0x300
        pushad
        mov eax, [esp+0xC]
        add eax, 0x300
        push eax
        push ebp
        call PrepareReverseContact
        add esp, 8
        popad
        add esp, 0x300
    original:
        mov eax, [esp+0x3C]
        xor edi, edi
        jmp dword ptr [refineOriginal]
    }
}
}
