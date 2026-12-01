// Link test of the Cyngine base libraries: CyNebyr::Core brings CySokl and CySkalyr, the headers
// match the linked libraries, one CySokl copy per process, a strict float environment on both sides
// of the link, and the shared hashes / generators give the same values as CyNebyr's own copies.

#include "TestHarness.h"

#include "cynebyr/CyNebyr.h"

#include <cyskalyr/CySkalyr.h>
#include <cysokl/CySokl.h>

#include <bit>
#include <string_view>

namespace {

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

TEST_CASE("CySokl / CySkalyr hashes and generators equal CyNebyr's copies") {
    // PCG32 stateless hash: golden values of tests/Contracts.cpp.
    CHECK(cyskalyr::pcgHash(0u) == cynebyr::pcgHash(0u));
    CHECK(cyskalyr::pcgHash(12345u) == 0xf45ead0eu);
    CHECK(cyskalyr::pcgHash(42u, 7u, 3u, 2u) == cynebyr::rngU32(42u, 7u, 3u, 2u));
    CHECK(cyskalyr::pcgHash(0xDEADBEEFu, 1000u, 60u, 5u) == 0xfa5dc32fu);
    cysokl::u32 rngDiff = 0;
    for (cysokl::u32 id = 0; id < 4096u; ++id) {
        cyskalyr::CounterRng rng{0xC0FFEEu, id, id >> 3u};
        for (cysokl::u32 k = 0; k < 16u; ++k) {
            const cysokl::u32 bits = rng.nextU32();
            rngDiff += bits != cynebyr::rngU32(0xC0FFEEu, id, id >> 3u, k);
            rngDiff += std::bit_cast<cysokl::u32>(cyskalyr::unitFloat(bits)) !=
                       std::bit_cast<cysokl::u32>(cynebyr::unitFloat(bits));
        }
    }
    CHECK(rngDiff == 0u);

    // FNV-1a 64 (ids of systems, emitters, attributes).
    for (std::string_view name : {"", "position", "Firework.Burst", "SmokeAndFire/fluid"}) {
        CHECK(cysokl::fnv1a64(name) == cynebyr::fnv1a64(name));
    }

    // Sequential PCG32.
    cysokl::Pcg32 a(0x1234u, 77u);
    cynebyr::Pcg32 b(0x1234u, 77u);
    cysokl::u32 seqDiff = 0;
    for (int i = 0; i < 10000; ++i) {
        seqDiff += a.nextU32() != b.next();
    }
    CHECK(seqDiff == 0u);
}

TEST_CASE("CPU detection of CySokl next to CyNebyr's") {
    std::printf("    cysokl::activeCpuBackend()     %s\n", cysokl::toString(cysokl::activeCpuBackend()));
    std::printf("    cynebyr::bestSimdLevel()       %.*s\n",
                int(cynebyr::toString(cynebyr::bestSimdLevel()).size()), cynebyr::toString(cynebyr::bestSimdLevel()).data());
    CHECK(cysokl::cpuInfo().supports(cysokl::CpuBackend::Scalar));
}

int main() { return cyntest::runAll("dependency_link"); }
