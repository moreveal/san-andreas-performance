#pragma once

#include <cstdint>

namespace sap_cost
{
// Diagnostic filter only. Never use these counts as authorization to merge.
// No game pointers are dereferenced, serialized or retained beyond a frame.
struct DrawStats
{
    std::uint64_t adjacent{}, sameTexture{}, contiguous{};
    void Add(const DrawStats& other) noexcept
    {
        adjacent += other.adjacent;
        sameTexture += other.sameTexture;
        contiguous += other.contiguous;
    }
};

struct DrawSequence
{
    unsigned entry{}, texture{}, flags{}, base{};
    std::uint64_t nextIndex{};
    bool indexed{}, same{}, textured{};

    void Material(unsigned resource, unsigned, unsigned mode, unsigned image) noexcept
    {
        same = indexed && resource == entry;
        textured = same && mode == flags && image == texture;
        entry = resource;
        texture = image;
        flags = mode;
        indexed = false;
    }

    void Draw(DrawStats& stats, unsigned primitive, unsigned vertexBase, unsigned, unsigned,
              unsigned firstIndex, unsigned triangles) noexcept
    {
        constexpr unsigned triangleList = 4;
        if (same) ++stats.adjacent;
        if (textured)
        {
            ++stats.sameTexture;
            if (primitive == triangleList && vertexBase == base && firstIndex == nextIndex)
                ++stats.contiguous;
        }
        indexed = primitive == triangleList;
        nextIndex = firstIndex + 3ull * triangles;
        base = vertexBase;
        same = textured = false;
    }
};
}
