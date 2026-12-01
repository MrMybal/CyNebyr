// NEON kernels (AArch64, 4 lanes). NEON is mandatory on AArch64: no extra flag.
// Built only for arm64 targets (Android ARM64, Apple Silicon, Windows on ARM).

#include "SimdGeneric.h"
#include "../core/Prelude.h"

#include <arm_neon.h>

namespace cynebyr::simd {
namespace {

struct NeonV {
    using F = float32x4_t;
    using M = uint32x4_t;
    static constexpr u32 lanes() noexcept { return 4; }
    static F load(const f32* p) noexcept { return vld1q_f32(p); }
    static void store(f32* p, F v) noexcept { vst1q_f32(p, v); }
    static F set1(f32 v) noexcept { return vdupq_n_f32(v); }
    static F zero() noexcept { return vdupq_n_f32(0.0f); }
    static F add(F a, F b) noexcept { return vaddq_f32(a, b); }
    static F sub(F a, F b) noexcept { return vsubq_f32(a, b); }
    static F mul(F a, F b) noexcept { return vmulq_f32(a, b); }
    static F div(F a, F b) noexcept { return vdivq_f32(a, b); }
    static F sqrt(F a) noexcept { return vsqrtq_f32(a); }
    static M cmplt(F a, F b) noexcept { return vcltq_f32(a, b); }
    static M cmpge(F a, F b) noexcept { return vcgeq_f32(a, b); }
    static M mand(M a, M b) noexcept { return vandq_u32(a, b); }
    static F select(M m, F a, F b) noexcept { return vbslq_f32(m, a, b); }
    static F vmin(F a, F b) noexcept { return vminq_f32(a, b); }
    static F vmax(F a, F b) noexcept { return vmaxq_f32(a, b); }
    static f32 reduceMin(F a) noexcept { return vminvq_f32(a); }
    static f32 reduceMax(F a) noexcept { return vmaxvq_f32(a); }
    // ---- curl noise support ----
    using I = uint32x4_t;
    static F neg(F a) noexcept { return vnegq_f32(a); }
    static F floor(F a) noexcept { return vrndmq_f32(a); }
    static I set1i(u32 v) noexcept { return vdupq_n_u32(v); }
    static I ftoi(F a) noexcept { return vreinterpretq_u32_s32(vcvtq_s32_f32(a)); }
    static F itof(I a) noexcept { return vcvtq_f32_u32(a); }
    static I iadd(I a, I b) noexcept { return vaddq_u32(a, b); }
    static I imul(I a, I b) noexcept { return vmulq_u32(a, b); }
    static I ixor(I a, I b) noexcept { return veorq_u32(a, b); }
    static I isrl(I a, u32 n) noexcept { return vshlq_u32(a, vdupq_n_s32(-static_cast<int32_t>(n))); }
    static I isrlv(I a, I n) noexcept { return vshlq_u32(a, vnegq_s32(vreinterpretq_s32_u32(n))); }
    static void orFlags(u32* f, M m, u32 bit) noexcept {
        vst1q_u32(f, vorrq_u32(vld1q_u32(f), vandq_u32(m, vdupq_n_u32(bit))));
    }
};

} // namespace

const Kernels& neonKernels() noexcept {
    static const Kernels k = Generic<NeonV>::table(SimdLevel::Neon);
    return k;
}

} // namespace cynebyr::simd
