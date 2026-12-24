#pragma once
#include <array>
#include <utility>
#include <cstdint>

namespace samp_objects
{
constexpr unsigned maxObjects = 1000;

constexpr bool UseRadix(unsigned count, unsigned breaks) noexcept
{
    // Comparison sort wins for nearly ordered lists.
    return count >= 128 && breaks >= count / 8;
}

// Sort only the distance half. Stable passes preserve the input index on ties.
inline void SortDense(std::uint64_t* keys, unsigned count) noexcept
{
    std::array<std::uint64_t, maxObjects> scratch;
    auto* src = keys;
    auto* dst = scratch.data();
    for (unsigned shift = 32; shift < 64; shift += 8)
    {
        unsigned offsets[256]{};
        const auto digit = [shift](std::uint64_t key) {
            return static_cast<unsigned char>(key >> shift);
        };
        for (unsigned i = 0; i < count; ++i)
            ++offsets[digit(src[i])];
        unsigned next = 0;
        for (auto& offset : offsets)
        {
            const unsigned size = offset;
            offset = next;
            next += size;
        }
        for (unsigned i = 0; i < count; ++i)
            dst[offsets[digit(src[i])]++] = src[i];
        std::swap(src, dst);
    }
}
}
