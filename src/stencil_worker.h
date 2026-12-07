#pragma once

#include "stencil_render.h"

#include <memory>

namespace stencil
{
struct VolumeInput
{
    const void* matrix = nullptr;
    const void* vertices = nullptr;
    const void* triangles = nullptr;
    unsigned vertexBytes = 0;
    unsigned triangleBytes = 0;
    unsigned mxcsr = 0;
    unsigned short x87 = 0;
    Vec3 sun{};
};

class VolumeCache
{
  public:
    bool Restore(ShadowObject& object, const VolumeInput& input) noexcept;
    void Remember(const ShadowObject& object, const VolumeInput& input) noexcept;

  private:
    struct Entry
    {
        const ShadowObject* object = nullptr;
        Vec3 sun{};
        unsigned capacity = 0;
        unsigned count = 0;
        unsigned vertexBytes = 0;
        unsigned triangleBytes = 0;
        unsigned mxcsr = 0;
        unsigned short x87 = 0;
        bool repeatedLight = false;
        bool valid = false;
        unsigned allocated = 0;
        std::unique_ptr<std::byte[]> data;
    };

    Entry& Find(const ShadowObject& object) noexcept;
    unsigned allocated_ = 0;
    std::array<Entry, 256> entries_{};
};

class VolumeWorker
{
  public:
    static constexpr unsigned MinimumFaces = 256;

    VolumeWorker() = default;
    ~VolumeWorker();
    VolumeWorker(const VolumeWorker&) = delete;
    VolumeWorker& operator=(const VolumeWorker&) = delete;

    bool Initialize(Edge* edges, Vec3* world, Vec3* output, unsigned outputCapacity) noexcept;
    static bool Describe(const ShadowObject& object, Vec3 sun, VolumeInput& input) noexcept;
    bool Stage(const ShadowObject& object, const VolumeInput& input) noexcept;
    void Build() noexcept;
    bool Commit(ShadowObject& object) const noexcept;
    VolumeInput Input() const noexcept;
    static bool CanStage(const ShadowObject& object, unsigned outputCapacity) noexcept;

  private:
    static constexpr unsigned MaxVertices = 2048;
    static constexpr unsigned MaxFaces = 2048;

    struct Vertex
    {
        std::int16_t x, y, z;
    };
    struct Triangle
    {
        std::uint16_t a, b, c, flags;
    };

    struct CollisionData
    {
        std::byte prefix[0x20]{};
        int faces = 0;
        int vertices = 0;
        const Vertex* points = nullptr;
        const Triangle* triangles = nullptr;
    };

    struct CollisionModel
    {
        std::byte prefix[0x2C]{};
        const CollisionData* data = nullptr;
    };

    struct Entity
    {
        std::byte prefix[0x14]{};
        const void* matrix = nullptr;
        const CollisionModel* model = nullptr;
    };

    static_assert(offsetof(Entity, matrix) == 0x14);
    static_assert(offsetof(CollisionData, points) == 0x28);
    static_assert(offsetof(CollisionModel, data) == 0x2C);
    static const CollisionModel* __fastcall ReadModel(const Entity* entity, void*) noexcept;

    using Kernel = bool(__cdecl*)(ShadowObject*, void*);
    Kernel code_ = nullptr;
    unsigned outputCapacity_ = 0;
    unsigned mxcsr_ = 0;
    unsigned short x87_ = 0;
    bool built_ = false;

    std::array<std::byte, 80> matrix_{};
    std::array<Vertex, MaxVertices> vertices_;
    std::array<Triangle, MaxFaces> triangles_;
    std::array<Vec3, MaxVertices> local_;
    Vec3 sun_{};
    CollisionData data_{};
    CollisionModel collision_{};
    Entity entity_{};
    ShadowObject shadow_{};
    ShadowObject destination_{};
    Edge* edgeScratch_ = nullptr;
    Vec3* localScratch_ = local_.data();
    Vec3* worldScratch_ = nullptr;
    Vec3* output_ = nullptr;
};
} // namespace stencil
