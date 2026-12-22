#pragma once

// VfxPlacement: how an effect is turned and scaled in the world (VfxWorld::setRotation() / setScale()).

#include "cynebyr/core/Types.h"

namespace cynebyr {

// An effect is written for no rotation and the scale 1. A place (relative to it), a direction, a speed `v` of it is
// toWorld(v) in the world: the same effect, `scale` times larger, seen turned.
struct VfxPlacement {
    cyskalyr::Quat rotation{}; // unit
    cysokl::f32 scale = 1.0f;  // > 0

    [[nodiscard]] bool isIdentity() const noexcept { return *this == VfxPlacement{}; }
    // Directions of the world that the effect does not turn (gravity, wind), in the axes of the effect.
    [[nodiscard]] cyskalyr::Vec3 turnBack(const cyskalyr::Vec3& v) const noexcept {
        return cyskalyr::rotate(cyskalyr::conjugate(rotation), v);
    }
    [[nodiscard]] cyskalyr::Vec3 toWorld(const cyskalyr::Vec3& v) const noexcept { return cyskalyr::rotate(rotation, v * scale); }
    [[nodiscard]] cyskalyr::Vec3 toEffect(const cyskalyr::Vec3& v) const noexcept { return turnBack(v) / scale; }
    // What brings a thing placed by `before` where this one places it. The identity, exactly, if they are the same.
    [[nodiscard]] VfxPlacement since(const VfxPlacement& before) const noexcept {
        return before == *this ? VfxPlacement{}
                               : VfxPlacement{cyskalyr::normalizeOr(rotation * cyskalyr::conjugate(before.rotation)), scale / before.scale};
    }

    bool operator==(const VfxPlacement&) const noexcept = default;
};

} // namespace cynebyr
