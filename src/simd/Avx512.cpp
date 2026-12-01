// AVX-512 (F/DQ/BW/VL) kernels (16 lanes, mask registers). Compiled with /arch:AVX512 or
// -mavx512f/-mavx512dq/-mavx512bw/-mavx512vl for this translation unit only.

#include "SimdGeneric.h"
#include "../core/Prelude.h"

#include <immintrin.h>

namespace cynebyr::simd {
namespace {

struct Avx512V {
    using F = __m512;
    using M = __mmask16;
    static constexpr u32 lanes() noexcept { return 16; }
    static F load(const f32* p) noexcept { return _mm512_loadu_ps(p); }
    static void store(f32* p, F v) noexcept { _mm512_storeu_ps(p, v); }
    static F set1(f32 v) noexcept { return _mm512_set1_ps(v); }
    static F zero() noexcept { return _mm512_setzero_ps(); }
    static F add(F a, F b) noexcept { return _mm512_add_ps(a, b); }
    static F sub(F a, F b) noexcept { return _mm512_sub_ps(a, b); }
    static F mul(F a, F b) noexcept { return _mm512_mul_ps(a, b); }
    static F div(F a, F b) noexcept { return _mm512_div_ps(a, b); }
    static F sqrt(F a) noexcept { return _mm512_sqrt_ps(a); }
    static M cmplt(F a, F b) noexcept { return _mm512_cmp_ps_mask(a, b, _CMP_LT_OQ); }
    static M cmpge(F a, F b) noexcept { return _mm512_cmp_ps_mask(a, b, _CMP_GE_OQ); }
    static M mand(M a, M b) noexcept { return static_cast<M>(a & b); }
    static F select(M m, F a, F b) noexcept { return _mm512_mask_blend_ps(m, b, a); }
    static F vmin(F a, F b) noexcept { return _mm512_min_ps(a, b); }
    static F vmax(F a, F b) noexcept { return _mm512_max_ps(a, b); }
    static f32 reduceMin(F a) noexcept { return _mm512_reduce_min_ps(a); }
    static f32 reduceMax(F a) noexcept { return _mm512_reduce_max_ps(a); }
    // ---- curl noise support ----
    using I = __m512i;
    static F neg(F a) noexcept {
        return _mm512_castsi512_ps(_mm512_xor_si512(_mm512_castps_si512(a), _mm512_set1_epi32(static_cast<int>(0x80000000u))));
    }
    static F floor(F a) noexcept { return _mm512_roundscale_ps(a, _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC); }
    static I set1i(u32 v) noexcept { return _mm512_set1_epi32(static_cast<int>(v)); }
    static I ftoi(F a) noexcept { return _mm512_cvttps_epi32(a); }
    static F itof(I a) noexcept { return _mm512_cvtepi32_ps(a); }
    static I iadd(I a, I b) noexcept { return _mm512_add_epi32(a, b); }
    static I imul(I a, I b) noexcept { return _mm512_mullo_epi32(a, b); }
    static I ixor(I a, I b) noexcept { return _mm512_xor_si512(a, b); }
    static I isrl(I a, u32 n) noexcept { return _mm512_srl_epi32(a, _mm_cvtsi32_si128(static_cast<int>(n))); }
    static I isrlv(I a, I n) noexcept { return _mm512_srlv_epi32(a, n); }
    static void orFlags(u32* f, M m, u32 bit) noexcept {
        const __m512i cur = _mm512_loadu_si512(f);
        _mm512_storeu_si512(f, _mm512_mask_or_epi32(cur, m, cur, _mm512_set1_epi32(static_cast<int>(bit))));
    }
};

} // namespace

const Kernels& avx512Kernels() noexcept {
    static const Kernels k = Generic<Avx512V>::table(SimdLevel::Avx512);
    return k;
}

} // namespace cynebyr::simd
