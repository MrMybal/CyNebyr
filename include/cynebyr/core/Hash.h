#pragma once

// 64-bit identifiers (FNV-1a of CySokl) and CyNebyr's random streams. The stateless PRNG is
// CySkalyr's: cyskalyr::pcgHash(emitterSeed, particleId, tick, stream) with cyskalyr::unitFloat,
// the formula shaders/cynebyr/CyNebyrShared.slang copies bit for bit (cynRngU32 / cynRng).

#include "cynebyr/core/Types.h"

#include <cyskalyr/random/Sequences.h>
#include <cysokl/hash/Hash.h>

#include <string_view>

namespace cynebyr {

struct SystemId {
    cysokl::u64 value = 0;
    constexpr bool operator==(const SystemId&) const noexcept = default;
};
struct EmitterId {
    cysokl::u64 value = 0;
    constexpr bool operator==(const EmitterId&) const noexcept = default;
};
struct AttrId {
    cysokl::u64 value = 0;
    constexpr bool operator==(const AttrId&) const noexcept = default;
};

[[nodiscard]] constexpr SystemId makeSystemId(std::string_view name) noexcept { return {cysokl::fnv1a64(name)}; }
[[nodiscard]] constexpr EmitterId makeEmitterId(std::string_view name) noexcept { return {cysokl::fnv1a64(name)}; }
[[nodiscard]] constexpr AttrId makeAttrId(std::string_view name) noexcept { return {cysokl::fnv1a64(name)}; }

// Random streams: each module owns kRngStreamsPerModule consecutive stream ids. A module draws
// cyskalyr::pcgHash(emitterSeed, particleId, tick, rngStream(moduleIndex, k)): independent of slots,
// thread count, SIMD level and CPU / GPU.
inline constexpr cysokl::u32 kRngStreamsPerModule = 8u;
[[nodiscard]] constexpr cysokl::u32 rngStream(cysokl::u32 moduleIndex, cysokl::u32 k) noexcept { return moduleIndex * kRngStreamsPerModule + k; }

} // namespace cynebyr
