// Link test of the Cyngine base libraries: CyNebyr::Core brings CySokl and CySkalyr, the headers
// match the linked libraries, one CySokl copy per process, a strict float environment on both sides
// of the link, and the shared hashes / generators give the same values as CyNebyr's own copies.

#include "TestHarness.h"
#include "../src/core/Prelude.h"

#include "cynebyr/CyNebyr.h"

#include <cyskalyr/CySkalyr.h>
#include <cysokl/CySokl.h>

#include <bit>
#include <cstdlib>
#include <string_view>

namespace {

bool envSet(const char* name) {
#if defined(_MSC_VER)
    char* v = nullptr;
    std::size_t n = 0;
    const bool set = _dupenv_s(&v, &n, name) == 0 && v != nullptr;
    std::free(v);
    return set;
#else
    return std::getenv(name) != nullptr;
#endif
}

void printVersion(const char* what, const cysokl::Version& v) {
    std::printf("    %-34s %u.%u.%u\n", what, unsigned(v.major), unsigned(v.minor), unsigned(v.patch));
}

} // namespace

TEST_CASE("headers match the linked CySokl and CySkalyr, one CySokl copy per process") {
#if defined(CYSKALYR_SHARED)
    std::printf("    flavour: shared\n");
#else
    std::printf("    flavour: static\n");
#endif
    printVersion("CySokl headers", cysokl::kCySoklVersion);
    printVersion("CySokl linked", cysokl::linkedVersion());
    printVersion("CySkalyr headers", cyskalyr::kCySkalyrVersion);
    printVersion("CySkalyr linked", cyskalyr::linkedVersion());
    printVersion("CySkalyr built against CySokl", cyskalyr::builtAgainstCySoklVersion());
    CHECK(cysokl::linkedVersion() == cysokl::kCySoklVersion);
    CHECK(cyskalyr::linkedVersion() == cyskalyr::kCySkalyrVersion);
    CHECK(cyskalyr::builtAgainstCySoklVersion() == cysokl::linkedVersion());
    CHECK(cysokl::kCySoklVersion.isCompatibleWith(cysokl::Version{0, 2, 0}));
    CHECK(cyskalyr::kCySkalyrVersion.isCompatibleWith(cysokl::Version{0, 8, 0}));
    CHECK(std::string_view(cyskalyr::versionString()) == CYSKALYR_VERSION_STRING);
#if defined(CYSKALYR_SHARED) && !defined(CYSOKL_SHARED)
    CHECK_MSG(false, "shared CySkalyr with a static CySokl");
#endif
}

TEST_CASE("float environment is strict here and inside CySkalyr") {
    CHECK(cyskalyr::floatEnvironmentIsStrict());
    CHECK(cyskalyr::libraryFloatEnvironmentIsStrict());
}

TEST_CASE("CySokl / CySkalyr hashes and generators keep CyNebyr's golden values") {
    // PCG32 stateless hash (the values the Slang copy in CyNebyrShared.slang must give, see
    // tests/Contracts.cpp and the GPU parity suite).
    CHECK(cyskalyr::pcgHash(0u) == 0x07bb2fe2u);
    CHECK(cyskalyr::pcgHash(12345u) == 0xf45ead0eu);
    CHECK(cyskalyr::pcgHash(42u, 7u, 3u, 2u) == 0x0d05afeeu);
    CHECK(cyskalyr::pcgHash(0xDEADBEEFu, 1000u, 60u, 5u) == 0xfa5dc32fu);
    // CounterRng{seed, particle, tick} draws stream 0, 1, 2... of pcgHash(seed, particle, tick, stream).
    cysokl::u32 rngDiff = 0;
    for (cysokl::u32 id = 0; id < 4096u; ++id) {
        cyskalyr::CounterRng rng{0xC0FFEEu, id, id >> 3u};
        for (cysokl::u32 k = 0; k < 16u; ++k) {
            rngDiff += rng.nextU32() != cyskalyr::pcgHash(0xC0FFEEu, id, id >> 3u, k);
        }
    }
    CHECK(rngDiff == 0u);
    CHECK(std::bit_cast<cysokl::u32>(cyskalyr::unitFloat(0xFFFFFFFFu)) == std::bit_cast<cysokl::u32>(0x1.fffffep-1f));

    // FNV-1a 64 (ids of systems, emitters, attributes).
    CHECK(cysokl::fnv1a64("") == 0xcbf29ce484222325ull);
    CHECK(cysokl::fnv1a64("a") == 0xaf63dc4c8601ec8cull);
    CHECK(cynebyr::makeEmitterId("Sparks").value == cysokl::fnv1a64("Sparks"));
}

TEST_CASE("CPU detection of CySokl next to CyNebyr's") {
    std::printf("    cysokl::activeCpuBackend()     %s\n", cysokl::toString(cysokl::activeCpuBackend()));
    std::printf("    cynebyr::bestSimdLevel()       %.*s\n",
                int(cynebyr::toString(cynebyr::bestSimdLevel()).size()), cynebyr::toString(cynebyr::bestSimdLevel()).data());
    CHECK(cysokl::cpuInfo().supports(cysokl::CpuBackend::Scalar));
    // CyNebyr's automatic level follows cysokl::activeCpuBackend() (CYSOKL_MAX_CPU_BACKEND).
    if (!envSet("CYNEBYR_SIMD") && !envSet("CYSOKL_MAX_CPU_BACKEND")) {
        CHECK(cynebyr::resolveSimdLevel(cynebyr::SimdLevel::Automatic) == cynebyr::bestSimdLevel());
        (void)cysokl::setMaxCpuBackend(cysokl::CpuBackend::Scalar);
        CHECK(cynebyr::resolveSimdLevel(cynebyr::SimdLevel::Automatic) == cynebyr::SimdLevel::Scalar);
        if (cynebyr::isSimdLevelAvailable(cynebyr::SimdLevel::Sse2)) {
            (void)cysokl::setMaxCpuBackend(cysokl::CpuBackend::Sse42);
            CHECK(cynebyr::resolveSimdLevel(cynebyr::SimdLevel::Automatic) == cynebyr::SimdLevel::Sse2);
        }
        cysokl::resetMaxCpuBackend();
        CHECK(cynebyr::resolveSimdLevel(cynebyr::SimdLevel::Avx2) ==
              (cynebyr::isSimdLevelAvailable(cynebyr::SimdLevel::Avx2) ? cynebyr::SimdLevel::Avx2 : cynebyr::SimdLevel::Scalar));
    }
}

int main() { return cyntest::runAll("dependency_link"); }
