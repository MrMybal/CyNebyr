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
            if (e.type == VfxEventType::Collision && e.impactSpeed > 4.0f) {
                ++loudImpacts;
                if (printed < 8) {
                    ++printed;
                    std::printf("  [audio] impact %.1f m/s at (%.2f, %.2f, %.2f) -> play 'spark_tick' (gain %.2f)\n",
                                e.impactSpeed, e.worldPosition.x, e.worldPosition.y, e.worldPosition.z,
                                e.impactSpeed / 12.0f);
                }
            } else if (e.type == VfxEventType::Death) {
                ++deaths;
            }
        }
    }
    u64 loudImpacts = 0;
    u64 deaths = 0;
    int printed = 0;
};

} // namespace

int main() {
    VfxSystem sys("Grinder");
    VfxEmitter e;
    e.name = "Sparks";
    e.capacity = 50000;
    e.add(SpawnRate{4000.0f});
    e.add(InitCone{{0.0f, 1.0f, 0.0f}, {0.3f, 1.0f, 0.0f}, 30.0f, 6.0f, 12.0f});
    e.add(InitLifetime{1.0f, 2.0f});
    e.add(InitColor{{1.0f, 0.7f, 0.2f, 1.0f}, {1.0f, 0.9f, 0.6f, 1.0f}});
    e.add(Gravity{});
    e.add(Drag{0.2f, {}});
    e.add(PhysicsCollision{0.35f, 0.25f, 0.01f, 0xFFFFFFFFu});
    e.add(EmitEventOnCollision{2.0f, 64u});
    e.add(EmitEventOnDeath{1024u});
    e.add(BindSprite{});
    sys.addEmitter(e);
    sys.exposeParam("Intensity", Vec4{4000.0f, 0, 0, 0});
    sys.bindParam("Intensity", "Sparks", 0, "rate");

    const GraphValidationResult v = validateSystem(sys);
    std::printf("validation: %u error(s), %u warning(s)\n%s", v.count(DiagnosticSeverity::Error),
                v.count(DiagnosticSeverity::Warning), v.format().c_str());

    // Physics world in absolute (LWC) coordinates: a workshop 10 000 km away from the origin.
    const WorldPos workshop{1.0e7, 0.0, 0.0};
    SimpleShapeCollision physics;
    physics.addHalfSpace({0.0f, 1.0f, 0.0f}, 0.0);
    physics.addSphere(workshop + WorldPos{1.5, 1.5, 0.0}, 0.8f);

    AudioCueSink audio;
    ThreadPoolJobSystem jobs;
    VfxWorldConfig cfg;
    cfg.jobs = &jobs;
    cfg.physics = &physics;
    cfg.events = &audio;
    VfxWorld world(cfg);
    const VfxInstanceHandle h = world.spawn(sys, workshop);
    world.setCamera(VfxCamera{.position = workshop + WorldPos{0.0, 1.7, -6.0}});

    for (int frame = 0; frame < 240; ++frame) {
        if (frame == 120) {
            (void)world.setParam(h, "Intensity", Vec4{1000.0f, 0, 0, 0}); // gameplay throttles the grinder
        }
        world.tick(1.0f / 60.0f);
    }
    const CpuParticleSim* sim = world.cpuSimulator(h, 0);
    std::printf("SIMD %.*s, alive %u, loud impacts %llu, deaths %llu, floating origin rebases %u\n",
                static_cast<int>(toString(sim->simdLevel()).size()), toString(sim->simdLevel()).data(), sim->aliveCount(),
                static_cast<unsigned long long>(audio.loudImpacts), static_cast<unsigned long long>(audio.deaths),
                world.stats().rebases);
    return sim->aliveCount() > 0 && audio.loudImpacts > 0 ? 0 : 1;
}
