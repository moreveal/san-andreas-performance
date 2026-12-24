#pragma once
#include <emmintrin.h>

namespace samp_objects
{
// Signed saturation preserves zero versus nonzero, including negative flags.
// The last load reads only the two remaining slots.
inline unsigned AttachmentMask(const void* active) noexcept
{
    const auto* flags = static_cast<const __m128i*>(active);
    const auto zero = _mm_setzero_si128();
    const auto first = _mm_packs_epi32(_mm_loadu_si128(flags), _mm_loadu_si128(flags + 1));
    const auto last = _mm_packs_epi32(_mm_loadl_epi64(flags + 2), zero);
    const auto bytes = _mm_packs_epi16(first, last);
    return ~static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, zero))) & 0x3FFu;
}
}
