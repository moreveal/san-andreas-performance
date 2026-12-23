#pragma once
#include "stencil.h"
#include <cstring>
#include <vector>

namespace stencil
{
// Cache only CPU topology. Index reuse requires every repeated vertex to
// still have identical bits. Positions come from this frame, including on hits.
class ShadowTopology
{
    std::vector<std::uint16_t> indices_;
    unsigned distinct_ = 0;
    static bool Equal(const Vec3& a, const Vec3& b) noexcept
    {
        return !std::memcmp(&a, &b, sizeof(a));
    }

  public:
    static constexpr unsigned limit = 65532;
    unsigned Compact(const Vec3* input, unsigned count, Vec3* output)
    {
        if (!count || count > limit || count % 3)
            return 0;
        if (indices_.size() == count)
        {
            unsigned next = 0;
            for (unsigned i = 0; i < count; ++i)
            {
                const auto index = indices_[i];
                if (index == next)
                    output[next++] = input[i];
                else if (!Equal(output[index], input[i]))
                    return Build(input, count, output);
            }
            return next;
        }
        return Build(input, count, output);
    }

    const std::uint16_t* Indices() const noexcept { return indices_.data(); }

  private:
    unsigned Build(const Vec3* input, unsigned count, Vec3* output)
    {
        // Direct mapped. Hash collisions only miss opportunities to share.
        std::array<std::uint16_t, 4096> slots{};
        indices_.resize(count);
        distinct_ = 0;
        for (unsigned i = 0; i < count; ++i)
        {
            std::uint32_t xyz[3];
            static_assert(sizeof(xyz) == sizeof(Vec3));
            std::memcpy(xyz, input + i, sizeof(xyz));
            const auto hash = xyz[0]*2654435761u + xyz[1]*2246822519u + xyz[2]*3266489917u;
            auto& slot = slots[hash >> 20];
            if (!slot || !Equal(output[slot-1], input[i]))
            {
                output[distinct_++] = input[i];
                slot = static_cast<std::uint16_t>(distinct_);
            }
            indices_[i] = static_cast<std::uint16_t>(slot-1);
        }
        return distinct_;
    }
};
} // namespace stencil
