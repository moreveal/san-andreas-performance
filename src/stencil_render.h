#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "stencil.h"

namespace stencil
{
struct ShadowObject
{
    void* owner;
    std::uint16_t faces;
    std::uint8_t type, padding;
    unsigned capacity, count;
    Vec3* vertices;
    ShadowObject* next;
};

static_assert(offsetof(ShadowObject, count) == 0xC && offsetof(ShadowObject, next) == 0x14);

struct ImmediateVertex
{
    Vec3 position;
    Vec3 normal;
    std::uint32_t color;
    float u, v;
};

static_assert(sizeof(ImmediateVertex) == 36 && offsetof(ImmediateVertex, color) == 24);

// The native scratch buffer holds 2048 vertices. Fill complete triangles.
inline constexpr unsigned kSubmitVertices = 2046;

template <class Submit>
void SubmitVolumes(const ShadowObject* volume, ImmediateVertex* scratch, std::uint32_t color, Submit submit,
                   unsigned skip = 0)
{
    unsigned used = 0;
    for (; volume; volume = volume->next)
    {
        const auto* source = volume->vertices;
        const auto count = static_cast<int>(volume->count);
        unsigned remaining = count > 0 ? static_cast<unsigned>(count / 3 * 3) : 0;
        if (skip)
        {
            if (skip >= remaining)
            {
                skip -= remaining;
                continue;
            }
            source += skip;
            remaining -= skip;
            skip = 0;
        }
        while (remaining != 0)
        {
            const auto batch = (std::min)(remaining, kSubmitVertices - used);
            auto* destination = scratch + used;
            for (unsigned i = 0; i < batch; ++i)
            {
                destination[i].position = source[i];
                destination[i].color = color;
            }
            source += batch;
            used += batch;
            remaining -= batch;
            if (used == kSubmitVertices)
            {
                submit(used);
                used = 0;
            }
        }
    }
    if (used != 0)
        submit(used);
}

void EnableOpaqueVolumeFastPath(bool allowPackedVolumes, bool indexed) noexcept;
void InstallStaticShadowSlots() noexcept;
void RenderVolumesHook();
} // namespace stencil
