#pragma once

// Curves, colour gradients, value/curl noise and 3D vector fields.
// Every evaluation here is mirrored operation-for-operation in shaders/cynebyr/ForcesAndNoise.slang
// (same constants, same evaluation order) so that CPU and GPU simulations agree.

#include "cynebyr/core/Hash.h"
#include "cynebyr/core/Types.h"

#include <array>
#include <cmath>
#include <vector>

namespace cynebyr {

inline constexpr u32 kMaxCurveKeys = 8;

// Piecewise-linear curve with up to 8 keys (times strictly increasing in [0, 1]).
struct FloatCurve {
    u32 keyCount = 2;
    std::array<f32, kMaxCurveKeys> times{0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    std::array<f32, kMaxCurveKeys> values{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};

    [[nodiscard]] static FloatCurve constant(f32 v) noexcept {
        FloatCurve c;
        c.values.fill(v);
        return c;
    }
    [[nodiscard]] static FloatCurve linear(f32 from, f32 to) noexcept {
        FloatCurve c;
        c.values.fill(to);
        c.values[0] = from;
        return c;
    }
    FloatCurve& setKey(u32 index, f32 time, f32 value) noexcept {
        times[index] = time;
        values[index] = value;
        return *this;
    }

    [[nodiscard]] f32 evaluate(f32 t) const noexcept {
        if (keyCount == 0) {
            return 1.0f;
        }
        if (t <= times[0] || keyCount == 1) {
            return values[0];
        }
        for (u32 k = 1; k < keyCount; ++k) {
            if (t <= times[k]) {
                const f32 span = times[k] - times[k - 1];
                const f32 f = span > 0.0f ? (t - times[k - 1]) / span : 1.0f;
                return values[k - 1] + (values[k] - values[k - 1]) * f;
            }
        }
        return values[keyCount - 1];
    }
    bool operator==(const FloatCurve&) const noexcept = default;
};

struct ColorGradient {
    u32 keyCount = 2;
    std::array<f32, kMaxCurveKeys> times{0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    std::array<Vec4, kMaxCurveKeys> colors{Vec4{1, 1, 1, 1}, Vec4{1, 1, 1, 1}, Vec4{1, 1, 1, 1}, Vec4{1, 1, 1, 1},
                                           Vec4{1, 1, 1, 1}, Vec4{1, 1, 1, 1}, Vec4{1, 1, 1, 1}, Vec4{1, 1, 1, 1}};

    [[nodiscard]] static ColorGradient twoKeys(const Vec4& from, const Vec4& to) noexcept {
        ColorGradient g;
        g.colors.fill(to);
        g.colors[0] = from;
        return g;
    }
    ColorGradient& setKey(u32 index, f32 time, const Vec4& color) noexcept {
        times[index] = time;
        colors[index] = color;
        return *this;
    }

    [[nodiscard]] Vec4 evaluate(f32 t) const noexcept {
        if (keyCount == 0) {
            return Vec4{1, 1, 1, 1};
        }
        if (t <= times[0] || keyCount == 1) {
            return colors[0];
        }
        for (u32 k = 1; k < keyCount; ++k) {
            if (t <= times[k]) {
                const f32 span = times[k] - times[k - 1];
                const f32 f = span > 0.0f ? (t - times[k - 1]) / span : 1.0f;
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
[[nodiscard]] inline f32 latticeValue(i32 x, i32 y, i32 z) noexcept {
    const u32 h = cyskalyr::pcgHash(static_cast<u32>(x) * 73856093u ^
                                    cyskalyr::pcgHash(static_cast<u32>(y) * 19349663u ^
                                                      cyskalyr::pcgHash(static_cast<u32>(z) * 83492791u)));
    return cyskalyr::unitFloat(h) * 2.0f - 1.0f;
}

// Value noise with analytic derivatives (quintic fade). Returns (value, d/dx, d/dy, d/dz).
[[nodiscard]] inline Vec4 valueNoiseGrad(const Vec3& p) noexcept {
    const f32 fx = cyskalyr::floor(p.x);
    const f32 fy = cyskalyr::floor(p.y);
    const f32 fz = cyskalyr::floor(p.z);
    const i32 ix = static_cast<i32>(fx);
    const i32 iy = static_cast<i32>(fy);
    const i32 iz = static_cast<i32>(fz);
    const Vec3 w{p.x - fx, p.y - fy, p.z - fz};
    const Vec3 u{w.x * w.x * w.x * (w.x * (w.x * 6.0f - 15.0f) + 10.0f),
                 w.y * w.y * w.y * (w.y * (w.y * 6.0f - 15.0f) + 10.0f),
                 w.z * w.z * w.z * (w.z * (w.z * 6.0f - 15.0f) + 10.0f)};
    const Vec3 du{30.0f * w.x * w.x * (w.x * (w.x - 2.0f) + 1.0f), 30.0f * w.y * w.y * (w.y * (w.y - 2.0f) + 1.0f),
                  30.0f * w.z * w.z * (w.z * (w.z - 2.0f) + 1.0f)};

    const f32 a = latticeValue(ix, iy, iz);
    const f32 b = latticeValue(ix + 1, iy, iz);
    const f32 c = latticeValue(ix, iy + 1, iz);
    const f32 d = latticeValue(ix + 1, iy + 1, iz);
    const f32 e = latticeValue(ix, iy, iz + 1);
    const f32 f = latticeValue(ix + 1, iy, iz + 1);
    const f32 g = latticeValue(ix, iy + 1, iz + 1);
    const f32 h = latticeValue(ix + 1, iy + 1, iz + 1);

    const f32 k0 = a;
    const f32 k1 = b - a;
    const f32 k2 = c - a;
    const f32 k3 = e - a;
    const f32 k4 = a - b - c + d;
    const f32 k5 = a - c - e + g;
    const f32 k6 = a - b - e + f;
    const f32 k7 = -a + b + c - d + e - f - g + h;

    const f32 value = k0 + k1 * u.x + k2 * u.y + k3 * u.z + k4 * u.x * u.y + k5 * u.y * u.z + k6 * u.z * u.x +
                      k7 * u.x * u.y * u.z;
    const f32 dx = du.x * (k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z);
    const f32 dy = du.y * (k2 + k5 * u.z + k4 * u.x + k7 * u.z * u.x);
    const f32 dz = du.z * (k3 + k6 * u.x + k5 * u.y + k7 * u.x * u.y);
    return {value, dx, dy, dz};
}

inline constexpr Vec3 kCurlOffsetY{31.416f, -47.853f, 12.793f};
inline constexpr Vec3 kCurlOffsetZ{-233.145f, -113.408f, -185.31f};

// Divergence-free curl of the vector potential (N(p), N(p + oY), N(p + oZ)).
[[nodiscard]] inline Vec3 curl(const Vec3& p) noexcept {
    const Vec4 nx = valueNoiseGrad(p);
    const Vec4 ny = valueNoiseGrad(p + kCurlOffsetY);
    const Vec4 nz = valueNoiseGrad(p + kCurlOffsetZ);
    // (dPz/dy - dPy/dz, dPx/dz - dPz/dx, dPy/dx - dPx/dy)
    return {nz.z - ny.w, nx.w - nz.y, ny.y - nx.z};
}

// The curl noise force at q = p * frequency + scroll * time (world axes). The noise lattice keeps the
// orientation it had in CyNebyr's former frame (docs/FrameAndUnits.md): q is read in noise space
// (q.y, q.z, -q.x) and the curl is mapped back (-c.z, c.x, c.y), the same field and particles.
[[nodiscard]] inline Vec3 curlWorld(const Vec3& q) noexcept {
    const Vec3 c = curl({q.y, q.z, 0.0f - q.x});
    return {0.0f - c.z, c.x, c.y};
}

} // namespace noise

// Regular 3D grid of velocity vectors sampled trilinearly (clamped to its bounds).
struct VectorField3D {
    u32 nx = 0;
    u32 ny = 0;
    u32 nz = 0;
    Vec3 boundsMin{-100.0f, -100.0f, -100.0f}; // cm
    Vec3 boundsMax{100.0f, 100.0f, 100.0f};
    std::vector<Vec3> data;

    [[nodiscard]] bool valid() const noexcept {
        return nx >= 2 && ny >= 2 && nz >= 2 && data.size() == static_cast<std::size_t>(nx) * ny * nz;
    }
    [[nodiscard]] Vec3 at(u32 x, u32 y, u32 z) const noexcept { return data[(static_cast<std::size_t>(z) * ny + y) * nx + x]; }
    [[nodiscard]] Vec3 sample(const Vec3& p) const noexcept;
    bool operator==(const VectorField3D&) const = default;
};

} // namespace cynebyr
