#pragma once

// Private shorthands of CyNebyr's sources and tests (never installed): the public headers write the
// CySokl / CySkalyr types out (cysokl::u32, cyskalyr::Vec3, cyskalyr::DVec3...).

#include "cynebyr/core/Types.h"

namespace cynebyr {

using cysokl::f32;
using cysokl::f64;
using cysokl::i32;
using cysokl::i64;
using cysokl::u16;
using cysokl::u32;
using cysokl::u64;
using cysokl::u8;
using cyskalyr::Aabb;
using cyskalyr::Frustum;
using cyskalyr::Plane;
using cyskalyr::Quat;
using cyskalyr::Vec2;
using cyskalyr::Vec3;
using cyskalyr::Vec4;
using WorldPos = cyskalyr::DVec3; // large-world position, cm

} // namespace cynebyr
