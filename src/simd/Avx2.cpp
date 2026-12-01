// AVX2 kernels (8 lanes). Compiled with /arch:AVX2 or -mavx2 for this translation unit only;
// selected at runtime after CPUID + XGETBV checks (never -march=native).

#include "SimdGeneric.h"
#include "../core/Prelude.h"

#include <immintrin.h>

namespace cynebyr::simd {
namespace {

struct Avx2V {
    using F = __m256;
    using M = __m256;
    static constexpr u32 lanes() noexcept { return 8; }
    static F load(const f32* p) noexcept { return _mm256_loadu_ps(p); }
    static void store(f32* p, F v) noexcept { _mm256_storeu_ps(p, v); }
    static F set1(f32 v) noexcept { return _mm256_set1_ps(v); }
    static F zero() noexcept { return _mm256_setzero_ps(); }
    static F add(F a, F b) noexcept { return _mm256_add_ps(a, b); }
    static F sub(F a, F b) noexcept { return _mm256_sub_ps(a, b); }
    static F mul(F a, F b) noexcept { return _mm256_mul_ps(a, b); }
    static F div(F a, F b) noexcept { return _mm256_div_ps(a, b); }
    static F sqrt(F a) noexcept { return _mm256_sqrt_ps(a); }
    static M cmplt(F a, F b) noexcept { return _mm256_cmp_ps(a, b, _CMP_LT_OQ); }
    static M cmpge(F a, F b) noexcept { return _mm256_cmp_ps(a, b, _CMP_GE_OQ); }
    static M mand(M a, M b) noexcept { return _mm256_and_ps(a, b); }
    static F select(M m, F a, F b) noexcept { return _mm256_blendv_ps(b, a, m); }
    static F vmin(F a, F b) noexcept { return _mm256_min_ps(a, b); }
    static F vmax(F a, F b) noexcept { return _mm256_max_ps(a, b); }
    static f32 reduceMin(F a) noexcept {
        alignas(32) f32 t[8];
        _mm256_store_ps(t, a);
        f32 r = t[0];
        for (int i = 1; i < 8; ++i) {
            r = t[i] < r ? t[i] : r;
        }
        return r;
    }
    static f32 reduceMax(F a) noexcept {
        alignas(32) f32 t[8];
        _mm256_store_ps(t, a);
        f32 r = t[0];
        for (int i = 1; i < 8; ++i) {
            r = t[i] > r ? t[i] : r;
        }
        return r;
    }
    // ---- curl noise support ----
    using I = __m256i;
    static F neg(F a) noexcept { return _mm256_xor_ps(a, _mm256_set1_ps(-0.0f)); }
    static F floor(F a) noexcept { return _mm256_round_ps(a, _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC); }
    static I set1i(u32 v) noexcept { return _mm256_set1_epi32(static_cast<int>(v)); }
    static I ftoi(F a) noexcept { return _mm256_cvttps_epi32(a); }
    static F itof(I a) noexcept { return _mm256_cvtepi32_ps(a); }
    static I iadd(I a, I b) noexcept { return _mm256_add_epi32(a, b); }
    static I imul(I a, I b) noexcept { return _mm256_mullo_epi32(a, b); }
    static I ixor(I a, I b) noexcept { return _mm256_xor_si256(a, b); }
    static I isrl(I a, u32 n) noexcept { return _mm256_srl_epi32(a, _mm_cvtsi32_si128(static_cast<int>(n))); }
    static I isrlv(I a, I n) noexcept { return _mm256_srlv_epi32(a, n); }
    static void orFlags(u32* f, M m, u32 bit) noexcept {
        __m256i* p = reinterpret_cast<__m256i*>(f);
        const __m256i b = _mm256_and_si256(_mm256_castps_si256(m), _mm256_set1_epi32(static_cast<int>(bit)));
        _mm256_storeu_si256(p, _mm256_or_si256(_mm256_loadu_si256(p), b));
    }
};

} // namespace

const Kernels& avx2Kernels() noexcept {
    static const Kernels k = Generic<Avx2V>::table(SimdLevel::Avx2);
    return k;
}

} // namespace cynebyr::simd
