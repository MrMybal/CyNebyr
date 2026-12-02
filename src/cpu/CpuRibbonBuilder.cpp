#include "../core/Trace.h"
#include "cynebyr/cpu/CpuRibbonBuilder.h"
#include "../core/Prelude.h"

#include <algorithm>
#include <bit>

namespace cynebyr {

void CpuRibbonBuilder::reserve(u32 maxParticles) {
    order_.resize(maxParticles);
    keys_.resize(maxParticles);
}

u32 CpuRibbonBuilder::build(const CpuParticleSim& sim, const BindRibbon& params, const Vec3& cameraPos,
                            std::span<RibbonVertex> out, std::span<RibbonRange> ranges, u32* rangeCount) {
    CYN_TRACE_SCOPE("CyNebyr.CpuRibbonBuilder.build");
    const u32 n = sim.aliveCount() < order_.size() ? sim.aliveCount() : static_cast<u32>(order_.size());
    if (rangeCount != nullptr) {
        *rangeCount = 0;
    }
    if (n < 2) {
        return 0;
    }
    const std::span<const f32> ribbon = sim.stream(AttributeId::RibbonId);
    const std::span<const f32> size = sim.stream(AttributeId::Size);
    const std::span<const f32> scale = sim.stream(AttributeId::SizeScale);
    const bool hasColor = sim.layout().has(AttributeId::Color);

    // Sort key = ribbonId << 32 | particleId (in-place std::sort: no allocation).
    for (u32 i = 0; i < n; ++i) {
        const u64 rid = ribbon.empty() ? 0u : std::bit_cast<u32>(ribbon[i]);
        keys_[i] = (rid << 32u) | sim.particleId(i);
        order_[i] = i;
    }
    std::sort(order_.data(), order_.data() + n, [this](u32 a, u32 b) { return keys_[a] < keys_[b]; });

    u32 written = 0;
    u32 ranged = 0;
    u32 start = 0;
    while (start < n) {
        const u64 rid = keys_[order_[start]] >> 32u;
        u32 end = start + 1;
        while (end < n && (keys_[order_[end]] >> 32u) == rid) {
            ++end;
        }
        // Keep the youngest `maxSegments` points of this ribbon.
        u32 first = start;
        if (params.maxSegments > 1 && end - start > params.maxSegments) {
            first = end - params.maxSegments;
        }
        const u32 count = end - first;
        if (count >= 2 && written + count * 2 <= out.size()) {
            const u32 firstVertex = written;
            for (u32 k = first; k < end; ++k) {
                const u32 idx = order_[k];
                const Vec3 p = sim.position(idx);
                const Vec3 prev = sim.position(order_[k > first ? k - 1 : k]);
                const Vec3 next = sim.position(order_[k + 1 < end ? k + 1 : k]);
                const Vec3 tangent = cyskalyr::normalizeOr(next - prev, Vec3{});
                const Vec3 toCam = cyskalyr::normalizeOr(cameraPos - p, Vec3{});
                Vec3 side = cyskalyr::normalizeOr(cyskalyr::cross(toCam, tangent), Vec3{});
                const f32 w = params.width * (size.empty() ? kDefaultParticleSize : size[idx]) * (scale.empty() ? 1.0f : scale[idx]) * 0.5f;
                side = side * w;
                Vec4 c{1.0f, 1.0f, 1.0f, 1.0f};
                if (hasColor) {
                    c = {sim.stream(AttributeId::Color, 0)[idx], sim.stream(AttributeId::Color, 1)[idx],
                         sim.stream(AttributeId::Color, 2)[idx], sim.stream(AttributeId::Color, 3)[idx]};
                }
                RibbonVertex& a = out[written++];
                RibbonVertex& b = out[written++];
                // u = segment index * uvTiling (identical parametrisation on the GPU RibbonBuilder).
                const f32 u = static_cast<f32>(k - first) * params.uvTiling;
                a = RibbonVertex{p - side, u, c, 0.0f, static_cast<f32>(rid)};
                b = RibbonVertex{p + side, u, c, 1.0f, static_cast<f32>(rid)};
            }
            if (ranged < ranges.size()) {
                ranges[ranged++] = {static_cast<u32>(rid), firstVertex, written - firstVertex};
            }
        }
        start = end;
    }
    if (rangeCount != nullptr) {
        *rangeCount = ranged;
    }
    return written;
}

} // namespace cynebyr
