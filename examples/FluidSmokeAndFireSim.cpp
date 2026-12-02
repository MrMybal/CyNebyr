#include "../src/core/TraceSession.h"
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
    cynebyr::app::TraceSession traceSession;
    CYN_TRACE_SCOPE("CyNebyr.Application");
    const std::filesystem::path out =
        argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path() / "cynebyr_fire.ppm";

    VfxSystem sys("Campfire");
    FluidGridDesc fire;
    fire.name = "Fire";
    fire.dimX = 1; // 2D (vertical Y-Z plane)
    fire.dimY = 160;
    fire.dimZ = 200;
    fire.cellSize = 2.0f;
    fire.origin = {-2.0f, -160.0f, 0.0f};
    fire.vorticity = 0.6f;
    fire.maccormack = 1;
    FluidSource burner;
    burner.position = {1.0f, 160.0f, 15.0f};
    burner.radius = 25.0f;
    burner.velocity = {0.0f, 0.0f, 100.0f};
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
    embers.add(InitBox{{0.0f, 0.0f, 20.0f}, {0.0f, 20.0f, 5.0f}});
    embers.add(InitLifetime{2.0f, 4.0f});
    embers.add(SampleFluidVelocity{"Fire", 4.0f});
    embers.add(BindSprite{});
    sys.addEmitter(embers);

    VfxWorld world;
    const VfxInstanceHandle h = world.spawn(sys, {0.0, 0.0, 0.0});
    world.setCamera(VfxCamera{.position = {500.0, 0.0, 150.0}});
    for (int i = 0; i < 360; ++i) {
        CYN_TRACE_FRAME_BEGIN(static_cast<std::uint64_t>(i));
        world.tick(1.0f / 60.0f);
        CYN_TRACE_FRAME_END();
    }
    const CpuFluidSim* sim = world.cpuFluid(h, 0);
    const CpuParticleSim* particles = world.cpuSimulator(h, 0);

    // Image of the Y-Z plane (Y to the right, Z up): smoke grey * density, fire = blackbody(temperature),
    // embers as bright dots. Cell (0, y, z) of the 2D grid is at y + z * dimY.
    const cysokl::u32 w = fire.dimY;
    const cysokl::u32 hgt = fire.dimZ;
    std::vector<cyskalyr::Vec3> img(static_cast<std::size_t>(w) * hgt);
    for (cysokl::u32 z = 0; z < hgt; ++z) {
        for (cysokl::u32 y = 0; y < w; ++y) {
            const cyskalyr::Vec4 s = sim->scalars()[y + z * w];
            const cysokl::f32 smoke = std::min(1.0f, s.x * 0.15f);
            const cyskalyr::Vec3 emission = fireEmission(s.y, 0.4f);
            img[y + (hgt - 1 - z) * w] = cyskalyr::Vec3{0.08f, 0.08f, 0.1f} * (1.0f - smoke) + cyskalyr::Vec3{0.45f, 0.45f, 0.45f} * smoke + emission;
        }
    }
    for (cysokl::u32 i = 0; i < particles->aliveCount(); ++i) {
        const cyskalyr::Vec3 p = particles->position(i) - fire.origin;
        const cysokl::i32 py = static_cast<cysokl::i32>(p.y / fire.cellSize);
        const cysokl::i32 pz = static_cast<cysokl::i32>(p.z / fire.cellSize);
        if (py >= 0 && pz >= 0 && py < static_cast<cysokl::i32>(w) && pz < static_cast<cysokl::i32>(hgt)) {
            img[static_cast<cysokl::u32>(py) + (hgt - 1 - static_cast<cysokl::u32>(pz)) * w] = {1.0f, 0.8f, 0.3f};
        }
    }
    std::ofstream f(out, std::ios::binary);
    f << "P6\n" << w << " " << hgt << "\n255\n";
    for (const cyskalyr::Vec3& c : img) {
        const unsigned char rgb[3] = {static_cast<unsigned char>(std::min(1.0f, c.x) * 255.0f),
                                      static_cast<unsigned char>(std::min(1.0f, c.y) * 255.0f),
                                      static_cast<unsigned char>(std::min(1.0f, c.z) * 255.0f)};
        f.write(reinterpret_cast<const char*>(rgb), 3);
    }
    std::printf("fire %ux%u after %.1f s, %u embers, image -> %s\n", w, hgt, sim->time(), particles->aliveCount(),
                out.string().c_str());
    return 0;
}
