#include "cynebyr/core/Cpu.h"
#include "../core/Prelude.h"

#include <cysokl/platform/Cpu.h>

#include <cstdlib>
#include <cstring>

namespace cynebyr {
namespace {

// CPU detection is CySokl's (cysokl::cpuInfo): one detection for every Cyngine library.
CpuFeatures detect() noexcept {
    const cysokl::CpuInfo& info = cysokl::cpuInfo();
    CpuFeatures f{};
    f.logicalCores = info.logicalCores == 0 ? 1u : info.logicalCores;
    f.sse2 = info.supports(cysokl::CpuBackend::Sse2);
    f.avx2 = info.supports(cysokl::CpuBackend::Avx2);
    f.fma = f.avx2 && info.has(cysokl::CpuFeature::Fma);
    f.avx512f = info.osSupportsAvx512 && info.has(cysokl::CpuFeature::Avx512F);
    f.avx512dq = info.osSupportsAvx512 && info.has(cysokl::CpuFeature::Avx512DQ);
    f.avx512bw = info.osSupportsAvx512 && info.has(cysokl::CpuFeature::Avx512BW);
    f.avx512vl = info.osSupportsAvx512 && info.has(cysokl::CpuFeature::Avx512VL);
    f.neon = info.supports(cysokl::CpuBackend::Neon);
    f.sve = info.supports(cysokl::CpuBackend::Sve);
    return f;
}

// Highest CyNebyr level allowed by cysokl::activeCpuBackend(), i.e. by CYSOKL_MAX_CPU_BACKEND or
// cysokl::setMaxCpuBackend(): the one switch of every Cyngine library.
SimdLevel ceilingOf(cysokl::CpuBackend b) noexcept {
    switch (b) {
    case cysokl::CpuBackend::Scalar: return SimdLevel::Scalar;
    case cysokl::CpuBackend::Sse2:
    case cysokl::CpuBackend::Sse42: return SimdLevel::Sse2;
    case cysokl::CpuBackend::Avx2: return SimdLevel::Avx2;
    case cysokl::CpuBackend::Avx512: return SimdLevel::Avx512;
    case cysokl::CpuBackend::Neon: return SimdLevel::Neon;
    case cysokl::CpuBackend::Sve: return SimdLevel::Sve;
    }
    return SimdLevel::Scalar;
}

bool belowCeiling(SimdLevel level, SimdLevel ceiling) noexcept {
    if (level == SimdLevel::Scalar || ceiling == level) {
        return true;
    }
    switch (ceiling) {
    case SimdLevel::Avx512: return level == SimdLevel::Avx2 || level == SimdLevel::Sse2;
    case SimdLevel::Avx2: return level == SimdLevel::Sse2;
    case SimdLevel::Sve: return level == SimdLevel::Neon;
    default: return false;
    }
}

bool compiledIn(SimdLevel level) noexcept {
    switch (level) {
    case SimdLevel::Scalar: return true;
#if defined(CYNEBYR_SIMD_HAS_SSE2)
    case SimdLevel::Sse2: return true;
#endif
#if defined(CYNEBYR_SIMD_HAS_AVX2)
    case SimdLevel::Avx2: return true;
#endif
#if defined(CYNEBYR_SIMD_HAS_AVX512)
    case SimdLevel::Avx512: return true;
#endif
#if defined(CYNEBYR_SIMD_HAS_NEON)
    case SimdLevel::Neon: return true;
#endif
#if defined(CYNEBYR_SIMD_HAS_SVE)
    case SimdLevel::Sve: return true;
#endif
    default: return false;
    }
}

} // namespace

const CpuFeatures& cpuFeatures() noexcept {
    static const CpuFeatures features = detect();
    return features;
}

bool isSimdLevelAvailable(SimdLevel level) noexcept {
    if (!compiledIn(level)) {
        return false;
    }
    const CpuFeatures& f = cpuFeatures();
    switch (level) {
    case SimdLevel::Scalar: return true;
    case SimdLevel::Sse2: return f.sse2;
    case SimdLevel::Avx2: return f.avx2;
    case SimdLevel::Avx512: return cysokl::cpuInfo().supports(cysokl::CpuBackend::Avx512);
    case SimdLevel::Neon: return f.neon;
    case SimdLevel::Sve: return f.sve;
    case SimdLevel::Automatic: return true;
    }
    return false;
}

SimdLevel bestSimdLevel() noexcept {
    constexpr SimdLevel order[] = {SimdLevel::Avx512, SimdLevel::Avx2, SimdLevel::Sse2, SimdLevel::Sve, SimdLevel::Neon};
    const SimdLevel ceiling = ceilingOf(cysokl::activeCpuBackend());
    for (const SimdLevel l : order) {
        if (belowCeiling(l, ceiling) && isSimdLevelAvailable(l)) {
            return l;
        }
    }
    return SimdLevel::Scalar;
}

SimdLevel resolveSimdLevel(SimdLevel requested) noexcept {
    if (requested == SimdLevel::Automatic) {
        // CYNEBYR_SIMD (scripts/verify_simd.py) still forces one level; otherwise the best level
        // under cysokl::activeCpuBackend() (CYSOKL_MAX_CPU_BACKEND, shared by every library).
#if defined(_MSC_VER)
        char* env = nullptr;
        std::size_t len = 0;
        SimdLevel fromEnv = SimdLevel::Automatic;
        if (_dupenv_s(&env, &len, "CYNEBYR_SIMD") == 0 && env != nullptr) {
            (void)parseSimdLevel(env, fromEnv);
            std::free(env);
        }
#else
        SimdLevel fromEnv = SimdLevel::Automatic;
        if (const char* env = std::getenv("CYNEBYR_SIMD")) {
            (void)parseSimdLevel(env, fromEnv);
        }
#endif
        if (fromEnv != SimdLevel::Automatic) {
            return isSimdLevelAvailable(fromEnv) ? fromEnv : SimdLevel::Scalar;
        }
        return bestSimdLevel();
    }
    return isSimdLevelAvailable(requested) ? requested : SimdLevel::Scalar;
}

std::string_view toString(SimdLevel level) noexcept {
    switch (level) {
    case SimdLevel::Automatic: return "automatic";
    case SimdLevel::Scalar: return "scalar";
    case SimdLevel::Sse2: return "sse2";
    case SimdLevel::Avx2: return "avx2";
    case SimdLevel::Avx512: return "avx512";
    case SimdLevel::Neon: return "neon";
    case SimdLevel::Sve: return "sve";
    }
    return "unknown";
}

bool parseSimdLevel(std::string_view text, SimdLevel& out) noexcept {
    constexpr SimdLevel all[] = {SimdLevel::Automatic, SimdLevel::Scalar, SimdLevel::Sse2, SimdLevel::Avx2,
                                 SimdLevel::Avx512, SimdLevel::Neon, SimdLevel::Sve};
    for (const SimdLevel l : all) {
        if (text == toString(l)) {
            out = l;
            return true;
        }
    }
    return false;
}

u32 simdLaneCount(SimdLevel level) noexcept {
    switch (level) {
    case SimdLevel::Sse2: return 4;
    case SimdLevel::Avx2: return 8;
    case SimdLevel::Avx512: return 16;
    case SimdLevel::Neon: return 4;
    case SimdLevel::Sve: return 4; // runtime vector length >= 128 bits; kernels use svcntw()
    default: return 1;
    }
}

} // namespace cynebyr
