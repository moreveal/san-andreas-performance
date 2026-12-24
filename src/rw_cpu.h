#pragma once
#include <emmintrin.h>
#include <intrin.h>
#include <cstdint>
#include <cstring>

namespace rw_cpu
{
// Only the three coordinates in each row belong to the copy. The fourth
// word contains destination flags or padding owned by the active pipeline.
inline void CopyBasis(void* dest, const void* src) noexcept
{
    const auto xyz = _mm_set_epi32(0, -1, -1, -1);
    auto* out = static_cast<__m128i*>(dest);
    auto* in = static_cast<const __m128i*>(src);
    for (unsigned row = 0; row < 4; ++row)
    {
        const auto v = _mm_loadu_si128(in + row);
        const auto w = _mm_loadu_si128(out + row);
        _mm_storeu_si128(out + row, _mm_or_si128(_mm_and_si128(xyz, v), _mm_andnot_si128(xyz, w)));
    }
}

// RwMatrix is four XYZ rows with non-coordinate words. Keep D3D's
// fourth column intact and compare exact bits, including signed zeros.
inline bool PrepareWorld(void* scratch, void* cached, const void* src, bool identity) noexcept
{
    CopyBasis(scratch, src);
    const auto* in = static_cast<const __m128i*>(scratch);
    auto* out = static_cast<__m128i*>(cached);
    auto diff = _mm_setzero_si128();
    for (unsigned row = 0; row < 4; ++row)
        diff = _mm_or_si128(diff, _mm_xor_si128(_mm_loadu_si128(in + row), _mm_loadu_si128(out + row)));
    if (!identity && _mm_movemask_epi8(_mm_cmpeq_epi8(diff, _mm_setzero_si128())) == 0xffff)
        return false;
    for (unsigned row = 0; row < 4; ++row)
        _mm_storeu_si128(out + row, _mm_loadu_si128(in + row));
    return true;
}

struct Node { int id; int data[3]; };
static_assert(sizeof(Node) == 16);

// No stale bone cache when a skin is replaced in-place. Preserve first match.
inline int FindNode(const Node* nodes, int count, int id) noexcept
{
    if (count <= 0) return -1;
    if (nodes[0].id == id) return 0;
    const auto needle = _mm_set1_epi32(id);
    int i = 1;
    for (; i <= count - 4; i += 4)
    {
        const auto ids = _mm_set_epi32(nodes[i+3].id, nodes[i+2].id, nodes[i+1].id, nodes[i].id);
        const auto hits = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(ids, needle)));
        unsigned long first;
        if (_BitScanForward(&first, hits))
            return i + static_cast<int>(first);
    }
    for (; i < count; ++i)
        if (nodes[i].id == id) return i;
    return -1;
}
}
