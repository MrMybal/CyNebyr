// Example: 2D fire + smoke on the CPU reference solver, embers carried by the plume, written as a
// PPM image (smoke density + blackbody fire emission) — the same fields VolumeRaymarch.slang renders.
//   cynebyr_fluid_smoke_fire [output.ppm]

#include "cynebyr/CyNebyr.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace cynebyr;

int main(int argc, char** argv) {
    const std::filesystem::path out =
        argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path() / "cynebyr_fire.ppm";

    VfxSystem sys("Campfire");
    FluidGridDesc fire;
    fire.name = "Fire";
    fire.dimX = 160;
    fire.dimY = 200;
    fire.dimZ = 1; // 2D
    fire.cellSize = 0.02f;
    fire.origin = {-1.6f, 0.0f, 0.0f};
    fire.vorticity = 0.6f;
    fire.maccormack = 1;
    FluidSource burner;
    burner.position = {1.6f, 0.15f, 0.01f};
    burner.radius = 0.25f;
    burner.velocity = {0.0f, 1.0f, 0.0f};
    burner.velocityRate = 2.0f;
    burner.densityRate = 1.5f;
    burner.temperature = 1.0f;
    burner.temperatureRate = 4.0f;
    burner.fuelRate = 3.0f;
    fire.sources.push_back(burner);
    sys.addFluid(fire);

    VfxEmitter embers;
    embers.name = "Embers";
    embers.capacity = 2000;
    embers.add(SpawnRate{120.0f});
    embers.add(InitBox{{0.0f, 0.2f, 0.0f}, {0.2f, 0.05f, 0.0f}});
    embers.add(InitLifetime{2.0f, 4.0f});
    embers.add(SampleFluidVelocity{"Fire", 4.0f});
    embers.add(BindSprite{});
    sys.addEmitter(embers);

    VfxWorld world;
    const VfxInstanceHandle h = world.spawn(sys, {0.0, 0.0, 0.0});
    world.setCamera(VfxCamera{.position = {0.0, 1.5, -5.0}});
    for (int i = 0; i < 360; ++i) {
        world.tick(1.0f / 60.0f);
    }
    const CpuFluidSim* sim = world.cpuFluid(h, 0);
    const CpuParticleSim* particles = world.cpuSimulator(h, 0);

    // Image: y up, smoke grey * density, fire = blackbody(temperature), embers as bright dots.
    const u32 w = fire.dimX;
    const u32 hgt = fire.dimY;
    std::vector<Vec3> img(static_cast<std::size_t>(w) * hgt);
    for (u32 y = 0; y < hgt; ++y) {
        for (u32 x = 0; x < w; ++x) {
            const Vec4 s = sim->scalars()[x + y * w];
            const f32 smoke = std::min(1.0f, s.x * 0.15f);
            const Vec3 emission = fireEmission(s.y, 0.4f);
            img[x + (hgt - 1 - y) * w] = Vec3{0.08f, 0.08f, 0.1f} * (1.0f - smoke) + Vec3{0.45f, 0.45f, 0.45f} * smoke + emission;
        }
    }
    for (u32 i = 0; i < particles->aliveCount(); ++i) {
        const Vec3 p = particles->position(i) - fire.origin;
        const i32 px = static_cast<i32>(p.x / fire.cellSize);
        const i32 py = static_cast<i32>(p.y / fire.cellSize);
        if (px >= 0 && py >= 0 && px < static_cast<i32>(w) && py < static_cast<i32>(hgt)) {
            img[static_cast<u32>(px) + (hgt - 1 - static_cast<u32>(py)) * w] = {1.0f, 0.8f, 0.3f};
        }
    }
    std::ofstream f(out, std::ios::binary);
    f << "P6\n" << w << " " << hgt << "\n255\n";
    for (const Vec3& c : img) {
        const unsigned char rgb[3] = {static_cast<unsigned char>(std::min(1.0f, c.x) * 255.0f),
                                      static_cast<unsigned char>(std::min(1.0f, c.y) * 255.0f),
                                      static_cast<unsigned char>(std::min(1.0f, c.z) * 255.0f)};
        f.write(reinterpret_cast<const char*>(rgb), 3);
    }
    std::printf("fire %ux%u after %.1f s, %u embers, image -> %s\n", w, hgt, sim->time(), particles->aliveCount(),
                out.string().c_str());
    return 0;
}
