#pragma once

// Dynamic SoA particle attribute schema. GraphValidator computes the *minimal* layout for an
// emitter (e.g. no Rotation / RibbonId streams when no module needs them). Each attribute
// component is one 32-bit stream; streams are padded so each one starts on a 64-byte boundary
// (CPU) / a 16-byte boundary (GPU, stream offset = streamIndex * capacity).

#include "cynebyr/core/Types.h"

namespace cynebyr {
// Size of a particle that no InitSize module sets: 100 cm (the former 1 m). Sprites and lights use the
// size as a length; ribbons multiply it by BindRibbon::width, meshes by BindMesh::scale.
inline constexpr cysokl::f32 kDefaultParticleSize = 100.0f;
} // namespace cynebyr

#include <array>
#include <string_view>

namespace cynebyr {

enum class AttributeId : cysokl::u8 {
    Position = 0,     // float3
    Velocity = 1,     // float3
    Age = 2,          // float
    Lifetime = 3,     // float
    ParticleId = 4,   // uint (stored as raw bits in a float stream)
    Color = 5,        // float4 linear RGBA
    Size = 6,         // float (base size, InitSize)
    SizeScale = 7,    // float (CurveSizeOverLife output)
    Rotation = 8,     // float (radians, sprites)
    RotationRate = 9, // float (radians / s)
    RibbonId = 10,    // uint
    Count = 11,
};

using AttributeMask = cysokl::u32;

[[nodiscard]] constexpr AttributeMask attrBit(AttributeId id) noexcept { return 1u << static_cast<cysokl::u32>(id); }

struct AttributeInfo {
    AttributeId id;
    std::string_view name;
    cysokl::u8 components;
    bool isUint;
};

inline constexpr std::array<AttributeInfo, static_cast<std::size_t>(AttributeId::Count)> kAttributeInfos = {{
    {AttributeId::Position, "Position", 3, false},
    {AttributeId::Velocity, "Velocity", 3, false},
    {AttributeId::Age, "Age", 1, false},
    {AttributeId::Lifetime, "Lifetime", 1, false},
    {AttributeId::ParticleId, "ParticleId", 1, true},
    {AttributeId::Color, "Color", 4, false},
    {AttributeId::Size, "Size", 1, false},
    {AttributeId::SizeScale, "SizeScale", 1, false},
    {AttributeId::Rotation, "Rotation", 1, false},
    {AttributeId::RotationRate, "RotationRate", 1, false},
    {AttributeId::RibbonId, "RibbonId", 1, true},
}};

[[nodiscard]] constexpr const AttributeInfo& attributeInfo(AttributeId id) noexcept {
    return kAttributeInfos[static_cast<std::size_t>(id)];
}

// Attributes every emitter always carries (lifecycle + integration + stable identity).
inline constexpr AttributeMask kMandatoryAttributes = attrBit(AttributeId::Position) | attrBit(AttributeId::Velocity) |
                                                     attrBit(AttributeId::Age) | attrBit(AttributeId::Lifetime) |
                                                     attrBit(AttributeId::ParticleId);

inline constexpr cysokl::u32 kInvalidStream = 0xFFFFFFFFu;

class AttributeLayout {
public:
    constexpr AttributeLayout() noexcept { build(kMandatoryAttributes); }
    constexpr explicit AttributeLayout(AttributeMask mask) noexcept { build(mask | kMandatoryAttributes); }

    [[nodiscard]] constexpr AttributeMask mask() const noexcept { return mask_; }
    [[nodiscard]] constexpr bool has(AttributeId id) const noexcept { return (mask_ & attrBit(id)) != 0; }
    // First stream of an attribute (component c lives at stream(id) + c), kInvalidStream if absent.
    [[nodiscard]] constexpr cysokl::u32 stream(AttributeId id) const noexcept { return firstStream_[static_cast<std::size_t>(id)]; }
    [[nodiscard]] constexpr cysokl::u32 streamCount() const noexcept { return streamCount_; }
    [[nodiscard]] constexpr cysokl::u32 bytesPerParticle() const noexcept { return streamCount_ * 4u; }
    [[nodiscard]] constexpr bool operator==(const AttributeLayout& o) const noexcept { return mask_ == o.mask_; }

    // Capacity rounded so every stream starts 64-byte aligned (16 floats). Above kMaxCapacity the rounding
    // no longer fits in 32 bits: the simulators refuse such an emitter (VfxLimits refuses it far earlier).
    static constexpr cysokl::u32 kMaxCapacity = 0xFFFFFFF0u;
    [[nodiscard]] static constexpr cysokl::u32 paddedCapacity(cysokl::u32 capacity) noexcept {
        return capacity > kMaxCapacity ? kMaxCapacity : (capacity + 15u) / 16u * 16u;
    }
    // 32-bit words of the streams of `capacity` particles (never wraps).
    [[nodiscard]] constexpr cysokl::u64 streamWords(cysokl::u32 capacity) const noexcept {
        return static_cast<cysokl::u64>(streamCount_) * paddedCapacity(capacity);
    }

private:
    constexpr void build(AttributeMask mask) noexcept {
        mask_ = mask;
        streamCount_ = 0;
        for (std::size_t i = 0; i < firstStream_.size(); ++i) {
            if ((mask & (1u << i)) != 0) {
                firstStream_[i] = streamCount_;
                streamCount_ += kAttributeInfos[i].components;
            } else {
                firstStream_[i] = kInvalidStream;
            }
        }
    }

    AttributeMask mask_ = 0;
    cysokl::u32 streamCount_ = 0;
    std::array<cysokl::u32, static_cast<std::size_t>(AttributeId::Count)> firstStream_{};
};

} // namespace cynebyr
