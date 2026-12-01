#include "cynebyr/core/Cpu.h"
#include "../core/Prelude.h"

#include <cstdlib>
#include <cstring>
#include <thread>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#include <immintrin.h>
#define CYN_X86 1
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include <cpuid.h>
#include <immintrin.h>
#define CYN_X86 1
#endif

#if defined(__linux__) && defined(__aarch64__)
#include <sys/auxv.h>
#endif

namespace cynebyr {
namespace {

#if defined(CYN_X86)
void cpuidex(int leaf, int sub, int out[4]) {
#if defined(_MSC_VER)
    __cpuidex(out, leaf, sub);
#else
    unsigned a = 0, b = 0, c = 0, d = 0;
    __cpuid_count(static_cast<unsigned>(leaf), static_cast<unsigned>(sub), a, b, c, d);
    out[0] = static_cast<int>(a);
    out[1] = static_cast<int>(b);
    out[2] = static_cast<int>(c);
    out[3] = static_cast<int>(d);
#endif
}

unsigned long long xgetbv0() {
#if defined(_MSC_VER)
    return _xgetbv(0);
#else
    unsigned eax = 0, edx = 0;
    __asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
    return (static_cast<unsigned long long>(edx) << 32) | eax;
#endif
}
#endif

CpuFeatures detect() noexcept {
    CpuFeatures f{};
    const unsigned hc = std::thread::hardware_concurrency();
    f.logicalCores = hc == 0 ? 1u : hc;
#if defined(CYN_X86)
    int r[4] = {0, 0, 0, 0};
    cpuidex(0, 0, r);
    const int maxLeaf = r[0];
    cpuidex(1, 0, r);
    f.sse2 = (r[3] & (1 << 26)) != 0;
    const bool osxsave = (r[2] & (1 << 27)) != 0;
    const bool avx = (r[2] & (1 << 28)) != 0;
    f.fma = (r[2] & (1 << 12)) != 0;
    bool ymmOs = false;
    bool zmmOs = false;
    if (osxsave) {
        const unsigned long long xcr0 = xgetbv0();
        ymmOs = (xcr0 & 0x6) == 0x6;
        zmmOs = (xcr0 & 0xE6) == 0xE6;
    }
    if (maxLeaf >= 7) {
        cpuidex(7, 0, r);
        f.avx2 = avx && ymmOs && (r[1] & (1 << 5)) != 0;
        f.avx512f = zmmOs && (r[1] & (1 << 16)) != 0;
        f.avx512dq = zmmOs && (r[1] & (1 << 17)) != 0;
        f.avx512bw = zmmOs && (r[1] & (1 << 30)) != 0;
        f.avx512vl = zmmOs && (r[1] & (1 << 31)) != 0;
    }
    f.fma = f.fma && ymmOs;
#elif defined(__aarch64__) || defined(_M_ARM64)
    f.neon = true;
#if defined(__linux__) && defined(HWCAP_SVE)
    f.sve = (getauxval(AT_HWCAP) & HWCAP_SVE) != 0;
#endif
#endif
    return f;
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
    case SimdLevel::Avx512: return f.avx512f && f.avx512dq && f.avx512bw && f.avx512vl;
    case SimdLevel::Neon: return f.neon;
    case SimdLevel::Sve: return f.sve;
    case SimdLevel::Automatic: return true;
    }
    return false;
}

SimdLevel bestSimdLevel() noexcept {
    constexpr SimdLevel order[] = {SimdLevel::Avx512, SimdLevel::Avx2, SimdLevel::Sse2, SimdLevel::Sve, SimdLevel::Neon};
    for (const SimdLevel l : order) {
        if (isSimdLevelAvailable(l)) {
            return l;
        }
    }
    return SimdLevel::Scalar;
}

SimdLevel resolveSimdLevel(SimdLevel requested) noexcept {
    if (requested == SimdLevel::Automatic) {
        // Environment override for validation runs (scripts/verify_simd.py).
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
