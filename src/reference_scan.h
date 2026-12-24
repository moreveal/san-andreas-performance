#pragma once

#include <emmintrin.h>
#include <intrin.h>

namespace crowd
{
// A free pool slot has its sign bit set. GTA visits occupied slots from
// highest to lowest and stops as soon as one entity releases references.
template<class Visit>
bool VisitOccupiedReverse(const unsigned char* flags, unsigned count, Visit visit) noexcept
{
    while (count >= 16)
    {
        count -= 16;
        const auto group = _mm_loadu_si128(reinterpret_cast<const __m128i*>(flags + count));
        unsigned long occupied = static_cast<unsigned long>(~_mm_movemask_epi8(group)) & 0xFFFFu;
        unsigned long index;
        while (_BitScanReverse(&index, occupied))
        {
            if (visit(count + index))
                return true;
            occupied ^= 1ul << index;
        }
    }
    while (count)
    {
        --count;
        if (!(flags[count] & 0x80) && visit(count))
            return true;
    }
    return false;
}
}
