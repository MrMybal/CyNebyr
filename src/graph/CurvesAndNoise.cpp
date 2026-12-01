#include "cynebyr/graph/CurvesAndNoise.h"

namespace cynebyr {

Vec3 VectorField3D::sample(const Vec3& p) const noexcept {
    if (!valid()) {
        return {0.0f, 0.0f, 0.0f};
    }
    const Vec3 size = boundsMax - boundsMin;
    const f32 tx = clampf((p.x - boundsMin.x) / size.x, 0.0f, 1.0f) * static_cast<f32>(nx - 1);
    const f32 ty = clampf((p.y - boundsMin.y) / size.y, 0.0f, 1.0f) * static_cast<f32>(ny - 1);
    const f32 tz = clampf((p.z - boundsMin.z) / size.z, 0.0f, 1.0f) * static_cast<f32>(nz - 1);
    const f32 fx = minf(std::floor(tx), static_cast<f32>(nx - 2));
    const f32 fy = minf(std::floor(ty), static_cast<f32>(ny - 2));
    const f32 fz = minf(std::floor(tz), static_cast<f32>(nz - 2));
    const u32 x0 = static_cast<u32>(fx);
    const u32 y0 = static_cast<u32>(fy);
    const u32 z0 = static_cast<u32>(fz);
    const f32 ax = tx - fx;
    const f32 ay = ty - fy;
    const f32 az = tz - fz;
    const Vec3 c00 = lerp(at(x0, y0, z0), at(x0 + 1, y0, z0), ax);
    const Vec3 c10 = lerp(at(x0, y0 + 1, z0), at(x0 + 1, y0 + 1, z0), ax);
    const Vec3 c01 = lerp(at(x0, y0, z0 + 1), at(x0 + 1, y0, z0 + 1), ax);
    const Vec3 c11 = lerp(at(x0, y0 + 1, z0 + 1), at(x0 + 1, y0 + 1, z0 + 1), ax);
    return lerp(lerp(c00, c10, ay), lerp(c01, c11, ay), az);
}

} // namespace cynebyr
