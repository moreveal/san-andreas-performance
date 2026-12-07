#include "stencil_worker.h"

#include <windows.h>
#include <xmmintrin.h>

#include <cstring>
#include <new>

namespace stencil
{
namespace
{
constexpr std::uintptr_t kNativeBuild = 0x710310;
constexpr unsigned kNativeSize = 0x7D4;
constexpr unsigned kMatrixBytes = 64;
constexpr unsigned kCacheBytes = 8 * 1024 * 1024;

// Transforms use the same RenderWare SSE kernel as the single-point path,
// with the matrix held by the caller instead of the shared game scratch slot.
void __cdecl TransformPrivate(Vec3* output, int count, const void* matrix, const Vec3* input) noexcept
{
    using Copy = void(__thiscall*)(const void*, void*);
    using Transform = void(__cdecl*)(Vec3*, const Vec3*, int, const void*);
    alignas(16) std::array<std::byte, 64> rwMatrix{};
    reinterpret_cast<Copy>(0x59B8B0)(matrix, rwMatrix.data());
    if (count > 0)
        reinterpret_cast<Transform>(0x80D440)(output, input, count, rwMatrix.data());
}

void RedirectCall(std::byte* address, std::uintptr_t target) noexcept
{
    const auto operand = target - (reinterpret_cast<std::uintptr_t>(address) + 5);
    std::memcpy(address + 1, &operand, sizeof(operand));
}
} // namespace

VolumeCache::Entry& VolumeCache::Find(const ShadowObject& object) noexcept
{
    const auto address = reinterpret_cast<std::uintptr_t>(&object) >> 2;
    return entries_[(address ^ (address >> 9)) % entries_.size()];
}

bool VolumeCache::Restore(ShadowObject& object, const VolumeInput& input) noexcept
{
    auto& entry = Find(object);
    entry.repeatedLight = entry.object == &object && std::memcmp(&entry.sun, &input.sun, sizeof(Vec3)) == 0;
    if (!entry.repeatedLight)
    {
        entry.object = &object;
        entry.sun = input.sun;
        entry.valid = false;
        return false;
    }
    if (!entry.valid || entry.capacity != object.capacity || entry.x87 != input.x87 ||
        entry.mxcsr != (input.mxcsr & ~0x3Fu) || entry.vertexBytes != input.vertexBytes ||
        entry.triangleBytes != input.triangleBytes)
        return false;

    const auto* matrix = entry.data.get();
    const auto* vertices = matrix + kMatrixBytes;
    const auto* triangles = vertices + input.vertexBytes;
    if (std::memcmp(matrix, input.matrix, kMatrixBytes) != 0 ||
        std::memcmp(vertices, input.vertices, input.vertexBytes) != 0 ||
        std::memcmp(triangles, input.triangles, input.triangleBytes) != 0)
        return false;

    std::memcpy(object.vertices, triangles + input.triangleBytes, entry.count * sizeof(Vec3));
    object.count = entry.count;
    return true;
}

void VolumeCache::Remember(const ShadowObject& object, const VolumeInput& input) noexcept
{
    auto& entry = Find(object);
    if (!entry.repeatedLight || entry.object != &object || object.count > object.capacity)
        return;

    // A changing light can miss every frame. Allocate and copy only once an
    // object has reused its light direction on successive rebuilds.
    const auto bytes = kMatrixBytes + input.vertexBytes + input.triangleBytes + object.count * sizeof(Vec3);
    if (bytes > entry.allocated)
    {
        if (bytes > kCacheBytes - (allocated_ - entry.allocated))
            return;
        std::unique_ptr<std::byte[]> data(new (std::nothrow) std::byte[bytes]);
        if (!data)
            return;
        allocated_ = allocated_ - entry.allocated + bytes;
        entry.allocated = bytes;
        entry.data = std::move(data);
    }

    auto* matrix = entry.data.get();
    auto* vertices = matrix + kMatrixBytes;
    auto* triangles = vertices + input.vertexBytes;
    std::memcpy(matrix, input.matrix, kMatrixBytes);
    std::memcpy(vertices, input.vertices, input.vertexBytes);
    std::memcpy(triangles, input.triangles, input.triangleBytes);
    std::memcpy(triangles + input.triangleBytes, object.vertices, object.count * sizeof(Vec3));
    entry.capacity = object.capacity;
    entry.count = object.count;
    entry.vertexBytes = input.vertexBytes;
    entry.triangleBytes = input.triangleBytes;
    entry.mxcsr = input.mxcsr & ~0x3Fu;
    entry.x87 = input.x87;
    entry.valid = true;
}

VolumeWorker::~VolumeWorker()
{
    if (code_)
        VirtualFree(reinterpret_cast<void*>(code_), 0, MEM_RELEASE);
}

const VolumeWorker::CollisionModel* __fastcall VolumeWorker::ReadModel(const Entity* entity, void*) noexcept
{
    return entity->model;
}

bool VolumeWorker::Initialize(Edge* edges, Vec3* world, Vec3* output, unsigned outputCapacity) noexcept
{
    auto* code = static_cast<std::byte*>(VirtualAlloc(nullptr, kNativeSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!code)
        return false;

    // Reuse the installed executable's volume generator with private inputs
    // and scratch. The installer verifies the exact game code and callees.
    std::memcpy(code, reinterpret_cast<const void*>(kNativeBuild), kNativeSize);
    constexpr std::uintptr_t calls[] = {0x710339, 0x710362, 0x71036E, 0x710399, 0x7103F4, 0x710422,
                                        0x7104BE, 0x7104E9, 0x7106D6, 0x7106EA, 0x7106FC, 0x710AC4};
    for (const auto address : calls)
    {
        auto* instruction = code + (address - kNativeBuild);
        std::int32_t original = 0;
        std::memcpy(&original, instruction + 1, sizeof(original));
        auto target = address + 5 + original;
        if (address == 0x710339)
            target = reinterpret_cast<std::uintptr_t>(&ReadModel);
        if (address == 0x7104E9)
            target = reinterpret_cast<std::uintptr_t>(&TransformPrivate);
        RedirectCall(instruction, target);
    }

    const auto setAddress = [code](std::uintptr_t address, const void* value) {
        std::memcpy(code + (address - kNativeBuild), &value, sizeof(value));
    };
    setAddress(0x7103A0, &sun_.z);
    setAddress(0x7103A5, &sun_.x);
    setAddress(0x7103AB, &sun_.y);
    setAddress(0x71042B, &edgeScratch_);
    setAddress(0x710459, &worldScratch_);
    setAddress(0x710463, &localScratch_);

    DWORD previous = 0;
    if (!VirtualProtect(code, kNativeSize, PAGE_EXECUTE_READ, &previous) ||
        !FlushInstructionCache(GetCurrentProcess(), code, kNativeSize))
    {
        VirtualFree(code, 0, MEM_RELEASE);
        return false;
    }

    code_ = reinterpret_cast<Kernel>(code);
    edgeScratch_ = edges;
    worldScratch_ = world;
    output_ = output;
    outputCapacity_ = outputCapacity;
    return true;
}

bool VolumeWorker::CanStage(const ShadowObject& object, unsigned outputCapacity) noexcept
{
    return object.type == 1 && object.faces >= MinimumFaces && object.faces <= MaxFaces && object.owner &&
           object.vertices && object.capacity > 3 && object.capacity <= outputCapacity;
}

bool VolumeWorker::Describe(const ShadowObject& object, Vec3 sun, VolumeInput& input) noexcept
{
    if (object.type != 1 || object.faces == 0 || object.faces > MaxFaces || !object.owner || !object.vertices)
        return false;

    using GetModel = const CollisionModel*(__thiscall*)(const void*);
    const auto* matrix = *reinterpret_cast<const void* const*>(static_cast<const std::byte*>(object.owner) + 0x14);
    if (!matrix)
        return false; // The stock builder allocates missing entity matrices.
    const auto* model = reinterpret_cast<GetModel>(0x535300)(object.owner);
    const auto* data = model ? model->data : nullptr;
    if (!data || data->faces != object.faces || !data->points || !data->triangles || data->vertices <= 0 ||
        data->vertices > static_cast<int>(MaxVertices))
        return false;

    input.matrix = matrix;
    input.vertices = data->points;
    input.triangles = data->triangles;
    input.vertexBytes = static_cast<unsigned>(data->vertices) * sizeof(Vertex);
    input.triangleBytes = object.faces * sizeof(Triangle);
    input.sun = sun;
    input.mxcsr = _mm_getcsr();
    auto* control = &input.x87;
    __asm {
        mov eax, control
        fnstcw word ptr [eax]
    }
    return (input.x87 & 0x3F) == 0x3F && (input.mxcsr & 0x1F80) == 0x1F80;
}

bool VolumeWorker::Stage(const ShadowObject& object, const VolumeInput& input) noexcept
{
    if (!code_ || !CanStage(object, outputCapacity_))
        return false;

    const auto vertexCount = input.vertexBytes / sizeof(Vertex);
    std::memcpy(vertices_.data(), input.vertices, input.vertexBytes);
    std::memcpy(triangles_.data(), input.triangles, input.triangleBytes);
    for (unsigned i = 0; i < object.faces; ++i)
    {
        const auto& triangle = triangles_[i];
        if (triangle.a >= vertexCount || triangle.b >= vertexCount || triangle.c >= vertexCount)
            return false;
    }
    std::memcpy(matrix_.data(), input.matrix, kMatrixBytes);

    data_.faces = object.faces;
    data_.vertices = vertexCount;
    data_.points = vertices_.data();
    data_.triangles = triangles_.data();
    collision_.data = &data_;
    entity_.matrix = matrix_.data();
    entity_.model = &collision_;
    sun_ = input.sun;
    destination_ = object;
    shadow_ = object;
    shadow_.owner = &entity_;
    shadow_.vertices = output_;
    shadow_.next = nullptr;
    mxcsr_ = input.mxcsr;
    x87_ = input.x87;
    return true;
}

void VolumeWorker::Build() noexcept
{
    const auto savedMxcsr = _mm_getcsr();
    _mm_setcsr(mxcsr_);
    const auto* control = &x87_;
    alignas(4) std::array<std::byte, 28> x87Environment;
    auto* environment = x87Environment.data();
    __asm {
        mov eax, environment
        fnstenv [eax]
        mov eax, control
        fldcw word ptr [eax]
    }
    built_ = code_(&shadow_, nullptr);
    __asm {
        mov eax, environment
        fldenv [eax]
    }
    _mm_setcsr(savedMxcsr);
}

bool VolumeWorker::Commit(ShadowObject& object) const noexcept
{
    if (!built_ || object.type != destination_.type || object.faces != destination_.faces ||
        object.owner != destination_.owner || object.vertices != destination_.vertices ||
        object.capacity != destination_.capacity || object.count != destination_.count ||
        shadow_.count > object.capacity)
        return false;
    std::memcpy(object.vertices, output_, shadow_.count * sizeof(Vec3));
    object.count = shadow_.count;
    return true;
}

VolumeInput VolumeWorker::Input() const noexcept
{
    return {matrix_.data(),
            vertices_.data(),
            triangles_.data(),
            data_.vertices * sizeof(Vertex),
            data_.faces * sizeof(Triangle),
            mxcsr_,
            x87_,
            sun_};
}
} // namespace stencil
