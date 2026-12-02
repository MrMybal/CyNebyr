#pragma once

// Runtime SIMD dispatch. Kernels for every ISA are compiled in separate translation units with
// per-file flags; the level actually used is chosen at runtime (never -march=native globally).

#include "cynebyr/core/Types.h"

#include <string_view>

namespace cynebyr {

enum class SimdLevel : cysokl::u8 {
    Automatic = 0,
    Scalar = 1,
    Sse2 = 2,
    Avx2 = 3,
    Avx512 = 4,
    Neon = 5,
    Sve = 6,
};

struct CpuFeatures {
    bool sse2 = false;
    bool avx2 = false;
    bool fma = false;
    bool avx512f = false;
    bool avx512dq = false;
    bool avx512bw = false;
    bool avx512vl = false;
    bool neon = false;
    bool sve = false;
    cysokl::u32 logicalCores = 1;
};

[[nodiscard]] const CpuFeatures& cpuFeatures() noexcept;

// True when the kernel for `level` was compiled in AND the running CPU/OS supports it.
[[nodiscard]] bool isSimdLevelAvailable(SimdLevel level) noexcept;
// Best available level on this machine, under cysokl::activeCpuBackend().
[[nodiscard]] SimdLevel bestSimdLevel() noexcept;
// Automatic -> CYNEBYR_SIMD if set, else the best level allowed by cysokl::activeCpuBackend()
// (CYSOKL_MAX_CPU_BACKEND / cysokl::setMaxCpuBackend); unavailable -> Scalar.
[[nodiscard]] SimdLevel resolveSimdLevel(SimdLevel requested) noexcept;

[[nodiscard]] std::string_view toString(SimdLevel level) noexcept;
[[nodiscard]] bool parseSimdLevel(std::string_view text, SimdLevel& out) noexcept;

// Lanes processed per iteration by the kernel of a level (1 for scalar).
[[nodiscard]] cysokl::u32 simdLaneCount(SimdLevel level) noexcept;

} // namespace cynebyr
