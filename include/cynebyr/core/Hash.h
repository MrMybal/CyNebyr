#pragma once

// 64-bit identifiers (FNV-1a) and the stateless deterministic PRNG shared bit-for-bit by the
// CPU simulator and the generated Slang shaders (see shaders/cynebyr/CyNebyrShared.slang).

#include "cynebyr/core/Types.h"

#include <string_view>

namespace cynebyr {

[[nodiscard]] constexpr u64 fnv1a64(std::string_view text) noexcept {
    u64 hash = 0xcbf29ce484222325ull;
    for (const char c : text) {
        hash ^= static_cast<u64>(static_cast<unsigned char>(c));
        hash *= 0x100000001b3ull;
    }
    return hash;
}

struct SystemId {
    u64 value = 0;
    constexpr bool operator==(const SystemId&) const noexcept = default;
};
struct EmitterId {
    u64 value = 0;
    constexpr bool operator==(const EmitterId&) const noexcept = default;
};
struct AttrId {
    u64 value = 0;
    constexpr bool operator==(const AttrId&) const noexcept = default;
};

[[nodiscard]] constexpr SystemId makeSystemId(std::string_view name) noexcept { return {fnv1a64(name)}; }
[[nodiscard]] constexpr EmitterId makeEmitterId(std::string_view name) noexcept { return {fnv1a64(name)}; }
[[nodiscard]] constexpr AttrId makeAttrId(std::string_view name) noexcept { return {fnv1a64(name)}; }

// PCG-RXS-M-XS 32-bit hash (Jarzynski & Olano, "Hash Functions for GPU Rendering", 2020).
[[nodiscard]] constexpr u32 pcgHash(u32 v) noexcept {
    const u32 state = v * 747796405u + 2891336453u;
    const u32 word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

// Stateless PCG32 draw keyed by (emitterSeed, particleId, tick, stream).
// Identical on CPU and GPU, independent of thread count, slot order or SIMD level.
[[nodiscard]] constexpr u32 rngU32(u32 seed, u32 particleId, u32 tick, u32 stream) noexcept {
    return pcgHash(seed ^ pcgHash(particleId ^ pcgHash(tick ^ pcgHash(stream))));
}

// 24 high bits -> [0, 1) exactly representable float.
[[nodiscard]] constexpr f32 unitFloat(u32 bits) noexcept {
    return static_cast<f32>(bits >> 8u) * (1.0f / 16777216.0f);
}

[[nodiscard]] constexpr f32 rngFloat01(u32 seed, u32 particleId, u32 tick, u32 stream) noexcept {
    return unitFloat(rngU32(seed, particleId, tick, stream));
}

// Random streams: each module owns kRngStreamsPerModule consecutive stream ids.
inline constexpr u32 kRngStreamsPerModule = 8u;
[[nodiscard]] constexpr u32 rngStream(u32 moduleIndex, u32 k) noexcept { return moduleIndex * kRngStreamsPerModule + k; }

// Classic stateful PCG32 (O'Neill) for tools / CPU-only utilities (never used inside step()).
class Pcg32 {
public:
    constexpr explicit Pcg32(u64 seed = 0x853c49e6748fea9bull, u64 sequence = 0xda3e39cb94b95bdbull) noexcept {
        inc_ = (sequence << 1u) | 1u;
        next();
        state_ += seed;
        next();
    }
    constexpr u32 next() noexcept {
        const u64 old = state_;
        state_ = old * 6364136223846793005ull + inc_;
        const u32 xorshifted = static_cast<u32>(((old >> 18u) ^ old) >> 27u);
        const u32 rot = static_cast<u32>(old >> 59u);
        return (xorshifted >> rot) | (xorshifted << ((~rot + 1u) & 31u));
    }
    constexpr f32 nextFloat01() noexcept { return unitFloat(next()); }

private:
    u64 state_ = 0;
    u64 inc_ = 0;
};

} // namespace cynebyr
