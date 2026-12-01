// SVE kernels (vector-length agnostic, lanes = svcntw()). Compiled with -march=armv8.2-a+sve for
// this translation unit only; selected at runtime when HWCAP_SVE is reported by the kernel.

#include "SimdGeneric.h"
#include "../core/Prelude.h"

#include <arm_sve.h>

namespace cynebyr::simd {
namespace {

struct SveV {
    using F = svfloat32_t;
    using M = svbool_t;
    static u32 lanes() noexcept { return static_cast<u32>(svcntw()); }
    static svbool_t all() noexcept { return svptrue_b32(); }
    static F load(const f32* p) noexcept { return svld1_f32(all(), p); }
    static void store(f32* p, F v) noexcept { svst1_f32(all(), p, v); }
    static F set1(f32 v) noexcept { return svdup_n_f32(v); }
    static F zero() noexcept { return svdup_n_f32(0.0f); }
    static F add(F a, F b) noexcept { return svadd_f32_x(all(), a, b); }
    static F sub(F a, F b) noexcept { return svsub_f32_x(all(), a, b); }
    static F mul(F a, F b) noexcept { return svmul_f32_x(all(), a, b); }
    static F div(F a, F b) noexcept { return svdiv_f32_x(all(), a, b); }
    static F sqrt(F a) noexcept { return svsqrt_f32_x(all(), a); }
    static M cmplt(F a, F b) noexcept { return svcmplt_f32(all(), a, b); }
    static M cmpge(F a, F b) noexcept { return svcmpge_f32(all(), a, b); }
    static M mand(M a, M b) noexcept { return svand_b_z(all(), a, b); }
    static F select(M m, F a, F b) noexcept { return svsel_f32(m, a, b); }
    static F vmin(F a, F b) noexcept { return svmin_f32_x(all(), a, b); }
    static F vmax(F a, F b) noexcept { return svmax_f32_x(all(), a, b); }
    static f32 reduceMin(F a) noexcept { return svminv_f32(all(), a); }
    static f32 reduceMax(F a) noexcept { return svmaxv_f32(all(), a); }
    // ---- curl noise support ----
    using I = svuint32_t;
    static F neg(F a) noexcept { return svneg_f32_x(all(), a); }
    static F floor(F a) noexcept { return svrintm_f32_x(all(), a); }
    static I set1i(u32 v) noexcept { return svdup_n_u32(v); }
    static I ftoi(F a) noexcept { return svreinterpret_u32_s32(svcvt_s32_f32_x(all(), a)); }
    static F itof(I a) noexcept { return svcvt_f32_u32_x(all(), a); }
    static I iadd(I a, I b) noexcept { return svadd_u32_x(all(), a, b); }
    static I imul(I a, I b) noexcept { return svmul_u32_x(all(), a, b); }
    static I ixor(I a, I b) noexcept { return sveor_u32_x(all(), a, b); }
    static I isrl(I a, u32 n) noexcept { return svlsr_n_u32_x(all(), a, n); }
    static I isrlv(I a, I n) noexcept { return svlsr_u32_x(all(), a, n); }
    static void orFlags(u32* f, M m, u32 bit) noexcept {
        const svuint32_t cur = svld1_u32(all(), f);
        svst1_u32(all(), f, svorr_n_u32_m(m, cur, bit));
    }
};

} // namespace

const Kernels& sveKernels() noexcept {
    static const Kernels k = Generic<SveV>::table(SimdLevel::Sve);
    return k;
}

} // namespace cynebyr::simd
