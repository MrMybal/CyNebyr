// SSE2 kernels (x86_64 baseline, 4 lanes).

#include "SimdGeneric.h"
#include "../core/Prelude.h"

#include <emmintrin.h>

namespace cynebyr::simd {
namespace {

struct Sse2V {
    using F = __m128;
    using M = __m128;
    static constexpr u32 lanes() noexcept { return 4; }
    static F load(const f32* p) noexcept { return _mm_loadu_ps(p); }
    static void store(f32* p, F v) noexcept { _mm_storeu_ps(p, v); }
    static F set1(f32 v) noexcept { return _mm_set1_ps(v); }
    static F zero() noexcept { return _mm_setzero_ps(); }
    static F add(F a, F b) noexcept { return _mm_add_ps(a, b); }
    static F sub(F a, F b) noexcept { return _mm_sub_ps(a, b); }
    static F mul(F a, F b) noexcept { return _mm_mul_ps(a, b); }
    static F div(F a, F b) noexcept { return _mm_div_ps(a, b); }
    static F sqrt(F a) noexcept { return _mm_sqrt_ps(a); }
    static M cmplt(F a, F b) noexcept { return _mm_cmplt_ps(a, b); }
    static M cmpge(F a, F b) noexcept { return _mm_cmpge_ps(a, b); }
    static M mand(M a, M b) noexcept { return _mm_and_ps(a, b); }
    static F select(M m, F a, F b) noexcept { return _mm_or_ps(_mm_and_ps(m, a), _mm_andnot_ps(m, b)); }
    static F vmin(F a, F b) noexcept { return _mm_min_ps(a, b); }
    static F vmax(F a, F b) noexcept { return _mm_max_ps(a, b); }
    static f32 reduceMin(F a) noexcept {
        alignas(16) f32 t[4];
        _mm_store_ps(t, a);
        f32 r = t[0];
        for (int i = 1; i < 4; ++i) {
            r = t[i] < r ? t[i] : r;
        }
        return r;
    }
    static f32 reduceMax(F a) noexcept {
        alignas(16) f32 t[4];
        _mm_store_ps(t, a);
        f32 r = t[0];
        for (int i = 1; i < 4; ++i) {
            r = t[i] > r ? t[i] : r;
        }
        return r;
    }
    // ---- curl noise support (SSE2 has no floor / mullo / variable shifts: exact emulations) ----
    using I = __m128i;
    static F neg(F a) noexcept { return _mm_xor_ps(a, _mm_set1_ps(-0.0f)); }
    static F floor(F a) noexcept {
        // exact for |a| < 2^31 (truncate, then step down where truncation rounded up)
        const F t = _mm_cvtepi32_ps(_mm_cvttps_epi32(a));
        return _mm_sub_ps(t, _mm_and_ps(_mm_cmpgt_ps(t, a), _mm_set1_ps(1.0f)));
    }
    static I set1i(u32 v) noexcept { return _mm_set1_epi32(static_cast<int>(v)); }
    static I ftoi(F a) noexcept { return _mm_cvttps_epi32(a); }
    static F itof(I a) noexcept { return _mm_cvtepi32_ps(a); }
    static I iadd(I a, I b) noexcept { return _mm_add_epi32(a, b); }
    static I imul(I a, I b) noexcept {
        const __m128i even = _mm_mul_epu32(a, b);
        const __m128i odd = _mm_mul_epu32(_mm_srli_si128(a, 4), _mm_srli_si128(b, 4));
        return _mm_unpacklo_epi32(_mm_shuffle_epi32(even, _MM_SHUFFLE(0, 0, 2, 0)),
                                  _mm_shuffle_epi32(odd, _MM_SHUFFLE(0, 0, 2, 0)));
    }
    static I ixor(I a, I b) noexcept { return _mm_xor_si128(a, b); }
    static I isrl(I a, u32 n) noexcept { return _mm_srl_epi32(a, _mm_cvtsi32_si128(static_cast<int>(n))); }
    static I isrlv(I a, I n) noexcept {
        alignas(16) u32 va[4];
        alignas(16) u32 vn[4];
        _mm_store_si128(reinterpret_cast<__m128i*>(va), a);
        _mm_store_si128(reinterpret_cast<__m128i*>(vn), n);
        for (int i = 0; i < 4; ++i) {
            va[i] >>= vn[i];
        }
        return _mm_load_si128(reinterpret_cast<const __m128i*>(va));
    }
    static void orFlags(u32* f, M m, u32 bit) noexcept {
        __m128i* p = reinterpret_cast<__m128i*>(f);
        const __m128i b = _mm_and_si128(_mm_castps_si128(m), _mm_set1_epi32(static_cast<int>(bit)));
        _mm_storeu_si128(p, _mm_or_si128(_mm_loadu_si128(p), b));
    }
};

} // namespace

const Kernels& sse2Kernels() noexcept {
    static const Kernels k = Generic<Sse2V>::table(SimdLevel::Sse2);
    return k;
}

} // namespace cynebyr::simd
