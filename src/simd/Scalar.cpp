// Scalar reference kernels (lanes = 1). Compiled without any ISA flag.

#include "SimdGeneric.h"
#include "../core/Prelude.h"

namespace cynebyr::simd {

const Kernels& scalarKernels() noexcept {
    static const Kernels k = Generic<ScalarLaneV>::table(SimdLevel::Scalar);
    return k;
}

const Kernels& kernels(SimdLevel level) noexcept {
    switch (level) {
#if defined(CYNEBYR_SIMD_HAS_SSE2)
    case SimdLevel::Sse2: return sse2Kernels();
#endif
#if defined(CYNEBYR_SIMD_HAS_AVX2)
    case SimdLevel::Avx2: return avx2Kernels();
#endif
#if defined(CYNEBYR_SIMD_HAS_AVX512)
    case SimdLevel::Avx512: return avx512Kernels();
#endif
#if defined(CYNEBYR_SIMD_HAS_NEON)
    case SimdLevel::Neon: return neonKernels();
#endif
#if defined(CYNEBYR_SIMD_HAS_SVE)
    case SimdLevel::Sve: return sveKernels();
#endif
    default: return scalarKernels();
    }
}

} // namespace cynebyr::simd
