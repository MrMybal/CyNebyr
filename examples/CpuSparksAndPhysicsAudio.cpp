#include "../src/core/TraceSession.h"
// Example: CPU SIMD sparks bouncing on physics shapes, collision events turned into audio cues.
//   * IVfxPhysicsCollision : SimpleShapeCollision stands in for Cyphys (ground + sphere, LWC world)
//   * IVfxEventSink        : prints "audio" triggers the way CyPhonyr would consume them
//   * gameplay parameter   : "Intensity" scales the spawn rate at runtime (no recompilation)

#include "cynebyr/CyNebyr.h"

#include <cstdio>

using namespace cynebyr;

namespace {

class AudioCueSink final : public IVfxEventSink {
public:
    void onVfxEvents(std::span<const VfxEvent> events) override {
        for (const VfxEvent& e : events) {
            if (e.type == VfxEventType::Collision && e.impactSpeed > 400.0f) {
                ++loudImpacts;
                if (printed < 8) {
                    ++printed;
                    std::printf("  [audio] impact %.0f cm/s at (%.1f, %.1f, %.1f) -> play 'spark_tick' (gain %.2f)\n",
                                e.impactSpeed, e.worldPosition.x, e.worldPosition.y, e.worldPosition.z,
                                e.impactSpeed / 1200.0f);
                }
            } else if (e.type == VfxEventType::Death) {
                ++deaths;
            }
        }
    }
    cysokl::u64 loudImpacts = 0;
    cysokl::u64 deaths = 0;
    int printed = 0;
};

} // namespace

int main() {
    cynebyr::app::TraceSession traceSession;
    CYN_TRACE_SCOPE("CyNebyr.Application");
    VfxSystem sys("Grinder");
    VfxEmitter e;
    e.name = "Sparks";
    e.capacity = 50000;
    e.add(SpawnRate{4000.0f});
    e.add(InitCone{{0.0f, 0.0f, 100.0f}, {0.0f, 0.3f, 1.0f}, 0.52359879f /* 30 deg */, 600.0f, 1200.0f});
    e.add(InitLifetime{1.0f, 2.0f});
    e.add(InitColor{{1.0f, 0.7f, 0.2f, 1.0f}, {1.0f, 0.9f, 0.6f, 1.0f}});
    e.add(Gravity{});
    e.add(Drag{0.2f, {}});
    e.add(PhysicsCollision{0.35f, 0.25f, 1.0f, 0xFFFFFFFFu});
    e.add(EmitEventOnCollision{200.0f, 64u});
    e.add(EmitEventOnDeath{1024u});
    e.add(BindSprite{});
    sys.addEmitter(e);
    sys.exposeParam("Intensity", cyskalyr::Vec4{4000.0f, 0, 0, 0});
    sys.bindParam("Intensity", "Sparks", 0, "rate");

    const GraphValidationResult v = validateSystem(sys);
    std::printf("validation: %u error(s), %u warning(s)\n%s", v.count(DiagnosticSeverity::Error),
                v.count(DiagnosticSeverity::Warning), v.format().c_str());

    // Physics world in absolute (LWC) coordinates: a workshop 10 000 km away from the origin.
    const cyskalyr::DVec3 workshop{0.0, 1.0e9, 0.0};
    SimpleShapeCollision physics;
    physics.addHalfSpace({0.0f, 0.0f, 1.0f}, 0.0);
    physics.addSphere(workshop + cyskalyr::DVec3{0.0, 150.0, 150.0}, 80.0f);

    AudioCueSink audio;
    ThreadPoolJobSystem jobs;
    VfxWorldConfig cfg;
    cfg.jobs = &jobs;
    cfg.physics = &physics;
    cfg.events = &audio;
    VfxWorld world(cfg);
    const VfxInstanceHandle h = world.spawn(sys, workshop);
    world.setCamera(VfxCamera{.position = workshop + cyskalyr::DVec3{600.0, 0.0, 170.0}});

    for (int frame = 0; frame < 240; ++frame) {
        CYN_TRACE_FRAME_BEGIN(static_cast<std::uint64_t>(frame));
        if (frame == 120) {
            (void)world.setParam(h, "Intensity", cyskalyr::Vec4{1000.0f, 0, 0, 0}); // gameplay throttles the grinder
        }
        world.tick(1.0f / 60.0f);
        CYN_TRACE_FRAME_END();
    }
    const CpuParticleSim* sim = world.cpuSimulator(h, 0);
    std::printf("SIMD %.*s, alive %u, loud impacts %llu, deaths %llu, floating origin rebases %u\n",
                static_cast<int>(toString(sim->simdLevel()).size()), toString(sim->simdLevel()).data(), sim->aliveCount(),
                static_cast<unsigned long long>(audio.loudImpacts), static_cast<unsigned long long>(audio.deaths),
                world.stats().rebases);
    return sim->aliveCount() > 0 && audio.loudImpacts > 0 ? 0 : 1;
}
