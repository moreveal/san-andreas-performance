#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace stencil
{
struct Edge
{
    std::uint16_t a, b;
    bool operator==(Edge other) const noexcept
    {
        return a == other.a && b == other.b;
    }
};

inline unsigned ToggleLinear(Edge* edges, std::uint16_t& count, Edge edge) noexcept
{
    const Edge reversed{edge.b, edge.a};
    for (unsigned i = 0; i < count; ++i)
    {
        if (edges[i] == edge || edges[i] == reversed)
        {
            edges[i] = edges[--count];
            return i;
        }
    }
    edges[count] = edge;
    return count++;
}

// The game removes an edge by moving the last slot into its place. Keeping that
// order also preserves the original output when the vertex buffer fills up.
class EdgeIndex
{
  public:
    void Reset() noexcept
    {
        if (++generation_ == 0)
        {
            slots_ = {};
            generation_ = 1;
        }
        full_ = false;
        occupied_ = 0;
    }

    unsigned Toggle(Edge* edges, std::uint16_t& count, Edge edge) noexcept
    {
        if (full_)
            return ToggleLinear(edges, count, edge);

        Slot& slot = Find(edge);
        if (slot.generation != generation_)
        {
            if (occupied_ >= slots_.size() * 3 / 4)
            {
                full_ = true;
                return ToggleLinear(edges, count, edge);
            }
            slot = {Key(edge), generation_, -1};
            ++occupied_;
        }

        if (slot.index < 0)
        {
            slot.index = count;
            edges[count] = edge;
            return count++;
        }

        const unsigned index = static_cast<unsigned>(slot.index);
        const Edge last = edges[--count];
        if (index != count)
        {
            edges[index] = last;
            Find(last).index = static_cast<int>(index);
        }
        slot.index = -1;
        return index;
    }

  private:
    struct Slot
    {
        std::uint32_t key, generation;
        int index;
    };

    static std::uint32_t Key(Edge edge) noexcept
    {
        return edge.a < edge.b ? (std::uint32_t{edge.a} << 16) | edge.b : (std::uint32_t{edge.b} << 16) | edge.a;
    }

    Slot& Find(Edge edge) noexcept
    {
        const auto key = Key(edge);
        auto hash = (key ^ (key >> 16)) * std::uint32_t{0x7FEB352D};
        hash ^= hash >> 15;
        auto i = (key * std::uint32_t{0x9E3779B1} ^ hash) >> 18;
        while (slots_[i].generation == generation_ && slots_[i].key != key)
            i = (i + 1) & (slots_.size() - 1);
        return slots_[i];
    }

    std::array<Slot, 16384> slots_{};
    std::uint32_t generation_ = 0;
    std::size_t occupied_ = 0;
    bool full_ = false;
};

struct Vec3
{
    float x, y, z;
    Vec3 operator+(Vec3 other) const noexcept
    {
        return {x + other.x, y + other.y, z + other.z};
    }
};

inline unsigned BuildSides(const Edge* edges, unsigned edgeCount, const Vec3* world, Vec3 extrude, Vec3* sides,
                           unsigned slots) noexcept
{
    unsigned n = 0;
    for (unsigned i = 0; i < edgeCount && slots - n > 6; ++i)
    {
        const auto a = world[edges[i].a];
        const auto b = world[edges[i].b];
        const auto farA = a + extrude;
        const auto farB = b + extrude;
        sides[n++] = a;
        sides[n++] = b;
        sides[n++] = farA;
        sides[n++] = b;
        sides[n++] = farB;
        sides[n++] = farA;
    }
    return n;
}
} // namespace stencil
