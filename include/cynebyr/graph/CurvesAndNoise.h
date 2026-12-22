#pragma once

// Curves, colour gradients, value/curl noise and 3D vector fields.
// Every evaluation here is mirrored operation-for-operation in shaders/cynebyr/ForcesAndNoise.slang
// (same constants, same evaluation order) so that CPU and GPU simulations agree.

#include "cynebyr/core/Hash.h"
#include "cynebyr/core/SharedArray.h"
#include "cynebyr/core/Types.h"
#include "cynebyr/graph/VfxLimits.h"

#include <array>
#include <cmath>
#include <vector>

namespace cynebyr {

inline constexpr cysokl::u32 kMaxCurveKeys = 8;

// Piecewise-linear curve with up to 8 keys (times strictly increasing in [0, 1]).
struct FloatCurve {
    cysokl::u32 keyCount = 2;
    std::array<cysokl::f32, kMaxCurveKeys> times{0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    std::array<cysokl::f32, kMaxCurveKeys> values{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};

    [[nodiscard]] static FloatCurve constant(cysokl::f32 v) noexcept {
        FloatCurve c;
        c.values.fill(v);
        return c;
    }
    [[nodiscard]] static FloatCurve linear(cysokl::f32 from, cysokl::f32 to) noexcept {
        FloatCurve c;
        c.values.fill(to);
        c.values[0] = from;
        return c;
    }
    FloatCurve& setKey(cysokl::u32 index, cysokl::f32 time, cysokl::f32 value) noexcept {
        times[index] = time;
        values[index] = value;
        return *this;
    }

    [[nodiscard]] cysokl::f32 evaluate(cysokl::f32 t) const noexcept {
        if (keyCount == 0) {
            return 1.0f;
        }
        if (t <= times[0] || keyCount == 1) {
            return values[0];
        }
        for (cysokl::u32 k = 1; k < keyCount; ++k) {
            if (t <= times[k]) {
                const cysokl::f32 span = times[k] - times[k - 1];
                const cysokl::f32 f = span > 0.0f ? (t - times[k - 1]) / span : 1.0f;
                return values[k - 1] + (values[k] - values[k - 1]) * f;
            }
        }
        return values[keyCount - 1];
    }
    bool operator==(const FloatCurve&) const noexcept = default;
};

struct ColorGradient {
    cysokl::u32 keyCount = 2;
    std::array<cysokl::f32, kMaxCurveKeys> times{0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    std::array<cyskalyr::Vec4, kMaxCurveKeys> colors{cyskalyr::Vec4{1, 1, 1, 1}, cyskalyr::Vec4{1, 1, 1, 1}, cyskalyr::Vec4{1, 1, 1, 1}, cyskalyr::Vec4{1, 1, 1, 1},
                                           cyskalyr::Vec4{1, 1, 1, 1}, cyskalyr::Vec4{1, 1, 1, 1}, cyskalyr::Vec4{1, 1, 1, 1}, cyskalyr::Vec4{1, 1, 1, 1}};

    [[nodiscard]] static ColorGradient twoKeys(const cyskalyr::Vec4& from, const cyskalyr::Vec4& to) noexcept {
        ColorGradient g;
        g.colors.fill(to);
        g.colors[0] = from;
        return g;
    }
    ColorGradient& setKey(cysokl::u32 index, cysokl::f32 time, const cyskalyr::Vec4& color) noexcept {
        times[index] = time;
        colors[index] = color;
        return *this;
    }

    [[nodiscard]] cyskalyr::Vec4 evaluate(cysokl::f32 t) const noexcept {
        if (keyCount == 0) {
            return cyskalyr::Vec4{1, 1, 1, 1};
        }
        if (t <= times[0] || keyCount == 1) {
            return colors[0];
        }
        for (cysokl::u32 k = 1; k < keyCount; ++k) {
            if (t <= times[k]) {
                const cysokl::f32 span = times[k] - times[k - 1];
                const cysokl::f32 f = span > 0.0f ? (t - times[k - 1]) / span : 1.0f;
                return colors[k - 1] + (colors[k] - colors[k - 1]) * f;
            }
        }
        return colors[keyCount - 1];
    }
    bool operator==(const ColorGradient&) const noexcept = default;
};

// ---- Noise --------------------------------------------------------------------------------
namespace noise {

// Lattice hash in [-1, 1].
[[nodiscard]] inline cysokl::f32 latticeValue(cysokl::i32 x, cysokl::i32 y, cysokl::i32 z) noexcept {
    const cysokl::u32 h = cyskalyr::pcgHash(static_cast<cysokl::u32>(x) * 73856093u ^
                                    cyskalyr::pcgHash(static_cast<cysokl::u32>(y) * 19349663u ^
                                                      cyskalyr::pcgHash(static_cast<cysokl::u32>(z) * 83492791u)));
    return cyskalyr::unitFloat(h) * 2.0f - 1.0f;
}

// Value noise with analytic derivatives (quintic fade). Returns (value, d/dx, d/dy, d/dz).
[[nodiscard]] inline cyskalyr::Vec4 valueNoiseGrad(const cyskalyr::Vec3& p) noexcept {
    const cysokl::f32 fx = cyskalyr::floor(p.x);
    const cysokl::f32 fy = cyskalyr::floor(p.y);
    const cysokl::f32 fz = cyskalyr::floor(p.z);
    const cysokl::i32 ix = static_cast<cysokl::i32>(fx);
    const cysokl::i32 iy = static_cast<cysokl::i32>(fy);
    const cysokl::i32 iz = static_cast<cysokl::i32>(fz);
    const cyskalyr::Vec3 w{p.x - fx, p.y - fy, p.z - fz};
    const cyskalyr::Vec3 u{w.x * w.x * w.x * (w.x * (w.x * 6.0f - 15.0f) + 10.0f),
                 w.y * w.y * w.y * (w.y * (w.y * 6.0f - 15.0f) + 10.0f),
                 w.z * w.z * w.z * (w.z * (w.z * 6.0f - 15.0f) + 10.0f)};
    const cyskalyr::Vec3 du{30.0f * w.x * w.x * (w.x * (w.x - 2.0f) + 1.0f), 30.0f * w.y * w.y * (w.y * (w.y - 2.0f) + 1.0f),
                  30.0f * w.z * w.z * (w.z * (w.z - 2.0f) + 1.0f)};

    const cysokl::f32 a = latticeValue(ix, iy, iz);
    const cysokl::f32 b = latticeValue(ix + 1, iy, iz);
    const cysokl::f32 c = latticeValue(ix, iy + 1, iz);
    const cysokl::f32 d = latticeValue(ix + 1, iy + 1, iz);
    const cysokl::f32 e = latticeValue(ix, iy, iz + 1);
    const cysokl::f32 f = latticeValue(ix + 1, iy, iz + 1);
    const cysokl::f32 g = latticeValue(ix, iy + 1, iz + 1);
    const cysokl::f32 h = latticeValue(ix + 1, iy + 1, iz + 1);

    const cysokl::f32 k0 = a;
    const cysokl::f32 k1 = b - a;
    const cysokl::f32 k2 = c - a;
    const cysokl::f32 k3 = e - a;
    const cysokl::f32 k4 = a - b - c + d;
    const cysokl::f32 k5 = a - c - e + g;
    const cysokl::f32 k6 = a - b - e + f;
    const cysokl::f32 k7 = -a + b + c - d + e - f - g + h;

    const cysokl::f32 value = k0 + k1 * u.x + k2 * u.y + k3 * u.z + k4 * u.x * u.y + k5 * u.y * u.z + k6 * u.z * u.x +
                      k7 * u.x * u.y * u.z;
    const cysokl::f32 dx = du.x * (k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z);
    const cysokl::f32 dy = du.y * (k2 + k5 * u.z + k4 * u.x + k7 * u.z * u.x);
    const cysokl::f32 dz = du.z * (k3 + k6 * u.x + k5 * u.y + k7 * u.x * u.y);
    return {value, dx, dy, dz};
}

inline constexpr cyskalyr::Vec3 kCurlOffsetY{31.416f, -47.853f, 12.793f};
inline constexpr cyskalyr::Vec3 kCurlOffsetZ{-233.145f, -113.408f, -185.31f};

// Divergence-free curl of the vector potential (N(p), N(p + oY), N(p + oZ)).
[[nodiscard]] inline cyskalyr::Vec3 curl(const cyskalyr::Vec3& p) noexcept {
    const cyskalyr::Vec4 nx = valueNoiseGrad(p);
    const cyskalyr::Vec4 ny = valueNoiseGrad(p + kCurlOffsetY);
    const cyskalyr::Vec4 nz = valueNoiseGrad(p + kCurlOffsetZ);
    // (dPz/dy - dPy/dz, dPx/dz - dPz/dx, dPy/dx - dPx/dy)
    return {nz.z - ny.w, nx.w - nz.y, ny.y - nx.z};
}

// The curl noise force at q = p * frequency + scroll * time (world axes). The noise lattice keeps the
// orientation it had in CyNebyr's former frame (docs/FrameAndUnits.md): q is read in noise space
// (q.y, q.z, -q.x) and the curl is mapped back (-c.z, c.x, c.y), the same field and particles.
[[nodiscard]] inline cyskalyr::Vec3 curlWorld(const cyskalyr::Vec3& q) noexcept {
    const cyskalyr::Vec3 c = curl({q.y, q.z, 0.0f - q.x});
    return {0.0f - c.z, c.x, c.y};
}

} // namespace noise

// Regular 3D grid of velocity vectors sampled trilinearly (clamped to its bounds).
struct VectorField3D {
    cysokl::u32 nx = 0;
    cysokl::u32 ny = 0;
    cysokl::u32 nz = 0;
    cyskalyr::Vec3 boundsMin{-100.0f, -100.0f, -100.0f}; // cm
    cyskalyr::Vec3 boundsMax{100.0f, 100.0f, 100.0f};
    SharedArray<cyskalyr::Vec3> data; // nx * ny * nz, x first; shared by the copies until one is changed

    [[nodiscard]] bool valid() const noexcept {
        return nx >= 2 && ny >= 2 && nz >= 2 && data.size() == gridCells(nx, ny, nz) && boundsMin.x < boundsMax.x &&
               boundsMin.y < boundsMax.y && boundsMin.z < boundsMax.z;
    }
    [[nodiscard]] cyskalyr::Vec3 at(cysokl::u32 x, cysokl::u32 y, cysokl::u32 z) const noexcept { return data[(static_cast<std::size_t>(z) * ny + y) * nx + x]; }
    [[nodiscard]] cyskalyr::Vec3 sample(const cyskalyr::Vec3& p) const noexcept;
    bool operator==(const VectorField3D&) const = default;
};

} // namespace cynebyr
