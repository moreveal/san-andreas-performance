#include "features.h"
#include "prelight.h"
#include "performance_mode.h"

#include <emmintrin.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace prelight
{
namespace
{
using performance::enabled;

const unsigned kNativeBody = 0x5D68EB;
const unsigned kNativeTail = 0x5D6BFC;
const unsigned kNativeUnlock = 0x5D6CF6;
std::array<std::byte, 0x4BB> nativeBlendRoutine{};
std::array<std::byte, 0x75> nativeIntegerConversion{};
bool installed = false;
std::atomic<bool> compatible{false};

struct Endpoints
{
    const unsigned char* srcA;
    const unsigned char* srcB;
    unsigned char* out;
    unsigned bytes;
};

bool PartiallyOverlaps(const void* a, const void* b, unsigned bytes) noexcept
{
    const auto first = reinterpret_cast<std::uintptr_t>(a);
    const auto second = reinterpret_cast<std::uintptr_t>(b);
    if (first == second)
        return false;
    return (first < second ? second - first : first - second) < bytes;
}

template <bool Single>
struct Weights;
template <>
struct Weights<true>
{
    __m128 a, b;
};
template <>
struct Weights<false>
{
    __m128d a, b;
};

template <bool Single>
__m128i Mix4(__m128i a, __m128i b, Weights<Single> w) noexcept
{
    if constexpr (Single)
    {
        const auto sum = _mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(a), w.a), _mm_mul_ps(_mm_cvtepi32_ps(b), w.b));
        return _mm_cvttps_epi32(sum);
    }
    else
    {
        const auto pair = [&](__m128i x, __m128i y) {
            return _mm_cvttpd_epi32(
                _mm_add_pd(_mm_mul_pd(_mm_cvtepi32_pd(x), w.a), _mm_mul_pd(_mm_cvtepi32_pd(y), w.b)));
        };
        return _mm_unpacklo_epi64(pair(a, b), pair(_mm_srli_si128(a, 8), _mm_srli_si128(b, 8)));
    }
}

template <bool Single>
void Blend(const Endpoints& data, Weights<Single> weights) noexcept
{
    const auto zero = _mm_setzero_si128();
    const auto blend16 = [&](__m128i x, __m128i y) {
        const auto lo = Mix4(_mm_unpacklo_epi16(x, zero), _mm_unpacklo_epi16(y, zero), weights);
        const auto hi = Mix4(_mm_unpackhi_epi16(x, zero), _mm_unpackhi_epi16(y, zero), weights);
        return _mm_packs_epi32(lo, hi);
    };
    unsigned i = 0;
    for (; i + 16 <= data.bytes; i += 16)
    {
        const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data.srcA + i));
        const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data.srcB + i));
        const auto lo = blend16(_mm_unpacklo_epi8(a, zero), _mm_unpacklo_epi8(b, zero));
        const auto hi = blend16(_mm_unpackhi_epi8(a, zero), _mm_unpackhi_epi8(b, zero));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(data.out + i), _mm_packus_epi16(lo, hi));
    }
    for (; i < data.bytes; i += 4)
    {
        unsigned a, b;
        std::memcpy(&a, data.srcA + i, 4);
        std::memcpy(&b, data.srcB + i, 4);
        const auto x = _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(a), zero), zero);
        const auto y = _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(b), zero), zero);
        const auto m = _mm_packus_epi16(_mm_packs_epi32(Mix4(x, y, weights), zero), zero);
        const auto result = _mm_cvtsi128_si32(m);
        std::memcpy(data.out + i, &result, 4);
    }
}

bool __cdecl TryBlend(unsigned char* out, const unsigned char* a, const unsigned char* b, unsigned vertices,
                      float alpha, float inverse) noexcept
{
    if (!features::Allowed(features::Prelight) || !compatible.load(std::memory_order_relaxed) || !vertices || vertices > 65536 || !out || !a || !b)
        return false;
    const unsigned bytes = vertices * 4;
    if (PartiallyOverlaps(out, a, bytes) || PartiallyOverlaps(out, b, bytes))
        return false;
    std::uint32_t alphaBits, inverseBits;
    std::memcpy(&alphaBits, &alpha, sizeof(alphaBits));
    std::memcpy(&inverseBits, &inverse, sizeof(inverseBits));

    unsigned short control;
    __asm { fnstcw word ptr [control] }
    if ((control & 0x3F) != 0x3F) return false;
    const unsigned precision = control & 0x300;
    if (precision == 0x100)
        return false;
    constexpr std::uint32_t one = 0x3F800000, minimumWeight = 0x37800000;
    if ((alphaBits == 0 && inverseBits == one) || (inverseBits == 0 && alphaBits == one))
    {
        const auto* source = alphaBits == 0 ? b : a;
        if (source != out)
            std::memcpy(out, source, bytes);
        return true;
    }
    if (alphaBits < minimumWeight || alphaBits > one || inverseBits < minimumWeight || inverseBits > one)
        return false;

    // Both weights are binary32 values emitted by the native x87 prologue.
    // Inputs at least 2^-16, multiplied by a byte, and their sum fit in
    // 49 significand bits. Binary64 preserves them in 53/64-bit x87 modes.
    // For 24-bit mode, match the x87 rounding at each multiply and add.
    const auto oldSse = _mm_getcsr();
    if (precision == 0)
    {
        const unsigned mode = (control & 0xc00) << 3;
        _mm_setcsr((oldSse & ~0x6000u) | mode | 0x1f80u);
        Blend<true>({a, b, out, bytes}, {_mm_set1_ps(alpha), _mm_set1_ps(inverse)});
    }
    else
    {
        _mm_setcsr(oldSse | 0x1f80u);
        Blend<false>({a, b, out, bytes}, {_mm_set1_pd(alpha), _mm_set1_pd(inverse)});
    }
    features::UsedOnce(features::Prelight);
    _mm_setcsr(oldSse);
    return true;
}

} // namespace

void Initialize() noexcept
{
    std::memcpy(nativeBlendRoutine.data(), reinterpret_cast<const void*>(0x5D6850), nativeBlendRoutine.size());
    std::memcpy(nativeIntegerConversion.data(), reinterpret_cast<const void*>(0x821B40),
                nativeIntegerConversion.size());
    installed = true;
    compatible.store(true, std::memory_order_relaxed);
}

void Validate() noexcept
{
    if (!installed)
        return;
    compatible.store(std::memcmp(nativeBlendRoutine.data(), reinterpret_cast<const void*>(0x5D6850),
                                 nativeBlendRoutine.size()) == 0 &&
                         std::memcmp(nativeIntegerConversion.data(), reinterpret_cast<const void*>(0x821B40),
                                     nativeIntegerConversion.size()) == 0,
                     std::memory_order_relaxed);
}

// RenderWare has already locked the geometry and evaluated both x87 weights.
// Both paths continue through the original geometry unlock.
__declspec(naked) void BlendHook()
{
    __asm {
        cmp dword ptr [enabled], 0
        je stock
        push dword ptr [esp+3Ch]
        push dword ptr [esp+44h]
        push ebx
        push edi
        push dword ptr [esp+20h]
        push esi
        call TryBlend
        add esp,24
        test al,al
        jnz done
    stock:
        cmp ebx,4
        jl tail
        jmp dword ptr [kNativeBody]
    tail:
        jmp dword ptr [kNativeTail]
    done:
        jmp dword ptr [kNativeUnlock]
    }
}
} // namespace prelight
