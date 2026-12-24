#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace render_cache
{
// Group identical resource pointers before publishing the watch. Keep the
// existing half-full limit and never publish a partially tracked range.
struct ResourceSet
{
    static constexpr unsigned slots = 8192;
    std::array<const void*, slots> watched{};
    unsigned size{};

    void Clear() noexcept
    {
        watched.fill(nullptr);
        size = 0;
    }

    bool Find(const void* resource, bool insert) noexcept
    {
        if (!resource)
            return false;
        auto hash = reinterpret_cast<std::uintptr_t>(resource) >> 3;
        hash ^= hash >> 16;
        hash *= 0x7FEB352Du;
        hash ^= hash >> 15;
        for (unsigned offset = 0; offset < slots; ++offset)
        {
            auto& slot = watched[(hash + offset) & (slots - 1)];
            if (slot == resource)
                return true;
            if (!slot)
            {
                if (!insert || size == slots / 2)
                    return false;
                slot = resource;
                ++size;
                return true;
            }
        }
        return false;
    }
};

// A texture's usage is immutable. Forget all successes at the end of one
// synchronous span selection, before callbacks can release or replace it.
struct TextureChecks
{
    std::array<const void*, 128> recent{};

    template<class Check>
    bool Accept(const void* texture, Check check) noexcept
    {
        if (!texture)
            return true;
        const auto key = reinterpret_cast<std::uintptr_t>(texture) >> 4;
        auto& slot = recent[(key ^ (key >> 8)) % recent.size()];
        if (slot == texture)
            return true;
        if (!check())
            return false;
        slot = texture;
        return true;
    }
};

// Only the bucket is selected by hash. Callers must still compare the
// complete key, including text bytes, font, flags and rectangle.
template<unsigned Capacity>
struct TextBuckets
{
    static constexpr unsigned ways = 4;
    static_assert(Capacity >= ways && Capacity % ways == 0);
    std::array<unsigned char, Capacity / ways> next{};

    template<class Occupied, class Matches>
    unsigned Lookup(std::size_t hash, Occupied occupied, Matches matches, bool& found) noexcept
    {
        const auto bucket = hash % next.size();
        const unsigned base = static_cast<unsigned>(bucket) * ways;
        unsigned vacant = Capacity;
        for (unsigned j = 0; j < ways; ++j)
        {
            const unsigned i = base + j;
            if (!occupied(i))
            {
                if (vacant == Capacity) vacant = i;
            }
            else if (matches(i))
            {
                found = true;
                return i;
            }
        }
        found = false;
        if (vacant != Capacity) return vacant;
        auto& cursor = next[bucket];
        const unsigned victim = base + cursor;
        cursor = static_cast<unsigned char>((cursor + 1) % ways);
        return victim;
    }
};
}
