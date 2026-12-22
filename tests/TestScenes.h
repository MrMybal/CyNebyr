#pragma once

// Shared VFX graphs used by the CPU, codegen, GPU parity and measurement suites, so the very same
// VfxEmitter is exercised on every execution path.

#include "cynebyr/CyNebyr.h"
#include "../src/core/Prelude.h"

namespace cyntest {

using namespace cynebyr;

// Fully featured sparks emitter: every SIMD kernel + scalar modules + collisions + events.
inline VfxEmitter makeSparksEmitter(u32 capacity = 20000, SimTarget target = SimTarget::Cpu) {
    VfxEmitter e;
    e.name = "Sparks";
    e.target = target;
    e.capacity = capacity;
    e.seed = 1234;
    e.add(SpawnRate{3000.0f});
    e.add(SpawnBurst{0.0f, 2000u, 0.0f, 1u});
    e.add(InitSphere{{0.0f, 0.0f, 100.0f}, 50.0f, 0u, 200.0f, 600.0f});
    e.add(InitVelocity{{0.0f, 0.0f, 400.0f}, {100.0f, 100.0f, 100.0f}});
    e.add(InitLifetime{0.8f, 2.5f});
    e.add(InitColor{{1.0f, 0.6f, 0.2f, 1.0f}, {1.0f, 0.9f, 0.5f, 1.0f}});
    e.add(InitSize{2.0f, 6.0f});
    e.add(InitRotation{0.0f, 6.2831853f, -3.0f, 3.0f});
    e.add(Gravity{{0.0f, 0.0f, -981.0f}});
    e.add(Drag{0.3f, {0.0f, 100.0f, 0.0f}});
    e.add(CurlNoise3D{200.0f, 0.007f, {0.0f, 0.0f, 0.3f}});
    e.add(Vortex{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, -1.5f, 0.3f});
    e.add(PointAttractor{{0.0f, 0.0f, 300.0f}, 400.0f, 300.0f, 10.0f});
    e.add(UpdateRotation{});
    e.add(CurveSizeOverLife{FloatCurve::linear(1.0f, 0.2f)});
    e.add(GradientColorOverLife{ColorGradient::twoKeys({1.0f, 1.0f, 1.0f, 1.0f}, {1.0f, 0.2f, 0.0f, 0.0f}),
                                {2.0f, 2.0f, 2.0f, 1.0f}});
    e.add(KillBox{{-5000.0f, -5000.0f, -5000.0f}, {5000.0f, 5000.0f, 5000.0f}, 0u});
    e.add(PlaneCollision{{0.0f, 0.0f, 1.0f}, 0.0f, 0.5f, 0.2f, 0.0f});
    e.add(EmitEventOnSpawn{100000u});
    e.add(EmitEventOnDeath{100000u});
    e.add(EmitEventOnCollision{50.0f, 100000u});
    e.add(BindSprite{});
    return e;
}

// Position-independent emitter (forces do not depend on absolute positions): used to compare
// LocalSpace vs WorldSpace / floating-origin simulations.
inline VfxEmitter makeBallisticEmitter(SimSpace space) {
    VfxEmitter e;
    e.name = "Ballistic";
    e.space = space;
    e.capacity = 2048;
    e.seed = 77;
    e.lod.maxDistance = 1.0e11f;
    e.lod.disableCollisionDistance = 1.0e11f;
    e.lod.distances = {1.0e11f, 1.0e11f, 1.0e11f};
    e.add(SpawnBurst{0.0f, 500u, 0.0f, 1u});
    e.add(InitSphere{{0.0f, 0.0f, 0.0f}, 200.0f, 0u, 100.0f, 300.0f});
    e.add(InitLifetime{100.0f, 100.0f});
    e.add(Gravity{{0.0f, 0.0f, -200.0f}});
    e.add(Drag{0.2f, {0.0f, 50.0f, 0.0f}});
    return e;
}

// Parent (bursts, dies quickly, death events) -> child spawned from the parent's death events.
inline VfxSystem makeFireworkSystem(SimTarget target = SimTarget::Cpu) {
    VfxSystem sys("Firework");
    VfxEmitter parent;
    parent.name = "Shell";
    parent.target = target;
    parent.capacity = 1024;
    parent.seed = 5;
    parent.add(SpawnBurst{0.0f, 100u, 0.0f, 1u});
    parent.add(InitSphere{{0.0f, 0.0f, 1000.0f}, 20.0f, 0u, 300.0f, 500.0f});
    parent.add(InitLifetime{0.4f, 0.6f});
    parent.add(Gravity{});
    parent.add(EmitEventOnDeath{4096u});
    parent.add(BindLight{});
    sys.addEmitter(parent);

    VfxEmitter child;
    child.name = "Embers";
    child.target = target;
    child.capacity = 4096;
    child.seed = 6;
    child.add(SpawnFromEvents{"Shell", gpu::CYN_EVENT_DEATH, 3u, 4096u, 0.5f});
    child.add(InitSphere{{0.0f, 0.0f, 0.0f}, 5.0f, 0u, 50.0f, 100.0f});
    child.add(InitLifetime{5.0f, 5.0f});
    child.add(Gravity{});
    child.add(Drag{0.5f, {}});
    child.add(BindSprite{});
    sys.addEmitter(child);
    return sys;
}

// Multi-ribbon trails (InitRibbon + BindRibbon).
inline VfxEmitter makeTrailEmitter(SimTarget target = SimTarget::Gpu) {
    VfxEmitter e;
    e.name = "Trails";
    e.target = target;
    e.capacity = 4096;
    e.add(SpawnRate{240.0f});
    e.add(InitCone{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 0.610865235f /* 35 deg */, 300.0f, 600.0f});
    e.add(InitLifetime{1.5f, 2.0f});
    e.add(InitRibbon{4u});
    e.add(InitColor{{0.2f, 0.6f, 1.0f, 1.0f}, {0.6f, 0.9f, 1.0f, 1.0f}});
    e.add(Gravity{{0.0f, 0.0f, -300.0f}});
    e.add(CurveSizeOverLife{FloatCurve::linear(1.0f, 0.0f)});
    e.add(BindRibbon{1u, 0.15f, 2.0f, 48u});
    return e;
}

// Mesh debris lit by the path tracer: TLAS export, light export, depth + ray-query collisions.
inline VfxEmitter makeDebrisEmitter(SimTarget target = SimTarget::Gpu) {
    VfxEmitter e;
    e.name = "Debris";
    e.target = target;
    e.capacity = 8192;
    e.add(SpawnBurst{0.0f, 400u, 2.0f, 0u});
    e.add(InitCone{{0.0f, 0.0f, 50.0f}, {0.0f, 0.0f, 1.0f}, 1.04719758f /* 60 deg */, 400.0f, 1200.0f});
    e.add(InitLifetime{3.0f, 5.0f});
    e.add(InitSize{5.0f, 20.0f});
    e.add(InitRotation{0.0f, 6.28f, -8.0f, 8.0f});
    e.add(InitColor{{1.0f, 0.5f, 0.1f, 1.0f}, {1.0f, 0.8f, 0.3f, 1.0f}});
    e.add(Gravity{});
    e.add(UpdateRotation{});
    e.add(DepthCollision{0.35f, 0.3f, 50.0f});
    e.add(RayQueryCollision{0.35f, 0.3f, 5.0f});
    e.add(EmitEventOnCollision{300.0f, 32u});
    e.add(BindMesh{7u, 0.01f, 1u, 0u, 0u});
    e.add(BindLight{3.0f, 25.0f, 512u});
    return e;
}

// Aux-buffer features: mesh-surface spawning and a 3D vector field.
inline VfxEmitter makeAuxEmitter(SimTarget target = SimTarget::Gpu) {
    VfxEmitter e;
    e.name = "Surface";
    e.target = target;
    e.capacity = 4096;
    e.seed = 31;
    e.add(SpawnRate{600.0f});
    InitMeshSurface mesh;
    // Front faces clockwise: the first two triangles face -Z (down), the third +Y.
    mesh.triangles = {{100.0f, -100.0f, 0.0f}, {-100.0f, -100.0f, 0.0f}, {100.0f, 100.0f, 0.0f},
                      {100.0f, 100.0f, 0.0f},  {-100.0f, -100.0f, 0.0f}, {-100.0f, 100.0f, 0.0f},
                      {0.0f, 0.0f, 200.0f},    {0.0f, 0.0f, 250.0f},     {0.0f, 50.0f, 200.0f}};
    mesh.normalSpeed = 150.0f;
    e.add(mesh);
    e.add(InitLifetime{1.0f, 2.0f});
    VectorField vf;
    vf.field.nx = 4;
    vf.field.ny = 4;
    vf.field.nz = 4;
    vf.field.boundsMin = {-200.0f, -200.0f, -100.0f};
    vf.field.boundsMax = {200.0f, 200.0f, 300.0f};
    for (u32 z = 0; z < 4; ++z) {
        for (u32 y = 0; y < 4; ++y) {
            for (u32 x = 0; x < 4; ++x) {
                vf.field.data.push_back({static_cast<f32>(y) - 1.5f, 1.5f - static_cast<f32>(x), 0.5f});
            }
        }
    }
    vf.strength = 200.0f;
    e.add(vf);
    e.add(BindSprite{});
    return e;
}

// A World emitter near the origin with one module that has a place in the world: 0 plane, 1 vortex, 2 attractor,
// 3 vector field, 4 kill box (outside), 5 kill box (inside).
constexpr u32 kPlacedModules = 6;
inline VfxEmitter makePlacedEmitter(u32 which, SimTarget target = SimTarget::Cpu) {
    VfxEmitter e;
    e.name = "Placed";
    e.space = SimSpace::World;
    e.target = target;
    e.capacity = 512;
    e.lod.maxDistance = 1.0e9f;
    e.lod.disableCollisionDistance = 1.0e9f;
    e.lod.disableFluid3DDistance = 1.0e9f;
    e.lod.spawnRateScale[0] = e.lod.spawnRateScale[1] = e.lod.spawnRateScale[2] = e.lod.spawnRateScale[3] = 1.0f;
    e.add(SpawnBurst{0.0f, 400u, 0.0f, 1u});
    e.add(InitSphere{{0.0f, 0.0f, 495.0f}, 60.0f, 0u, 10.0f, 80.0f});
    e.add(InitLifetime{100.0f, 100.0f});
    e.add(Gravity{});
    if (which == 0) {
        const Vec3 n = cyskalyr::normalize(Vec3{0.1f, -0.2f, 1.0f});
        e.add(PlaneCollision{n, -420.0f, 0.5f, 0.1f, 2.0f});
    } else if (which == 1) {
        e.add(Vortex{{30.0f, 0.0f, 450.0f}, {0.0f, 0.0f, 1.0f}, 9.0f, 3.0f});
    } else if (which == 2) {
        e.add(PointAttractor{{100.0f, 50.0f, 500.0f}, 3000.0f, 400.0f, 10.0f});
    } else if (which == 3) {
        VectorField vf;
        vf.field.nx = vf.field.ny = vf.field.nz = 4;
        vf.field.boundsMin = {-200.0f, -200.0f, 250.0f};
        vf.field.boundsMax = {200.0f, 200.0f, 650.0f};
        vf.field.data.resize(64);
        for (u32 i = 0; i < 64; ++i) {
            vf.field.data[i] = {static_cast<f32>(i % 4) - 1.5f, static_cast<f32>(i / 4 % 4) - 1.5f, 2.0f};
        }
        vf.strength = 400.0f;
        e.add(vf);
    } else {
        // Crossed by the particles as they fall, after the origin moved.
        KillBox box;
        box.killInside = which == 5 ? 1u : 0u;
        box.boxMin = {-1000.0f, -1000.0f, which == 5 ? -500.0f : 100.0f};
        box.boxMax = {1000.0f, 1000.0f, which == 5 ? 100.0f : 2000.0f};
        e.add(box);
    }
    return e;
}

// Each kind of birth and each module that holds a place, a direction or a length, at least once.
constexpr u32 kOrientedEmitters = 7;
inline VfxEmitter makeOrientedEmitter(u32 which, SimTarget target = SimTarget::Cpu, SimSpace space = SimSpace::Local) {
    VfxEmitter e;
    e.name = "Oriented";
    e.space = space;
    e.target = target;
    e.capacity = 512;
    e.lod.maxDistance = 1.0e9f;
    e.lod.disableCollisionDistance = 1.0e9f;
    e.lod.disableFluid3DDistance = 1.0e9f;
    e.localOffset = {20.0f, -10.0f, 5.0f};
    e.add(SpawnBurst{0.0f, 200u, 0.0f, 1u});
    e.add(InitLifetime{100.0f, 100.0f});
    if (which == 0) {
        e.add(InitCone{{10.0f, 0.0f, 0.0f}, {1.0f, 0.2f, -0.3f}, 0.2f, 100.0f, 200.0f});
        e.add(InitVelocity{{0.0f, 50.0f, 0.0f}, {10.0f, 20.0f, 30.0f}});
        e.add(InitSize{5.0f, 15.0f});
    } else if (which == 1) {
        e.add(InitBox{{30.0f, 0.0f, 0.0f}, {50.0f, 20.0f, 5.0f}});
        e.add(Vortex{{0.0f, 10.0f, 0.0f}, {0.0f, 0.6f, 0.8f}, 6.0f, 2.0f});
    } else if (which == 2) {
        InitMeshSurface mesh;
        mesh.triangles = {{0.0f, 0.0f, 0.0f}, {80.0f, 0.0f, 10.0f}, {0.0f, 60.0f, 20.0f}};
        mesh.normalSpeed = 40.0f;
        e.add(mesh);
        e.add(PointAttractor{{100.0f, 50.0f, 40.0f}, 300.0f, 150.0f, 10.0f});
    } else if (which == 3) {
        e.add(InitSphere{{}, 60.0f, 0u, 10.0f, 30.0f});
        VectorField vf;
        vf.field.nx = vf.field.ny = vf.field.nz = 4;
        vf.field.boundsMin = {-100.0f, -200.0f, -50.0f};
        vf.field.boundsMax = {200.0f, 100.0f, 150.0f};
        vf.field.data.resize(64);
        for (u32 i = 0; i < 64; ++i) {
            vf.field.data[i] = {static_cast<f32>(i % 4) - 1.0f, static_cast<f32>(i / 4 % 4) - 1.5f, 0.5f};
        }
        vf.strength = 100.0f;
        e.add(vf);
    } else if (which == 4) {
        e.add(InitSphere{{0.0f, 0.0f, 30.0f}, 60.0f, 1u, 10.0f, 30.0f});
        e.add(CurlNoise3D{80.0f, 0.004f, {0.1f, 0.0f, 0.25f}});
        e.add(Drag{0.4f, {}});
    } else if (which == 5) {
        e.add(InitSphere{{0.0f, 0.0f, 50.0f}, 40.0f, 0u, 0.0f, 20.0f});
        e.add(InitVelocity{{0.0f, 0.0f, -100.0f}, {}});
        e.add(PlaneCollision{cyskalyr::normalize(Vec3{0.1f, -0.2f, 1.0f}), 10.0f, 0.5f, 0.1f, 3.0f});
    } else {
        e.add(InitBox{{}, {50.0f, 50.0f, 50.0f}});
        e.add(InitVelocity{{40.0f, 0.0f, 0.0f}, {}});
        e.add(KillBox{{-60.0f, -40.0f, -30.0f}, {90.0f, 100.0f, 100.0f}, 0u});
    }
    return e;
}

// Smoke + embers coupled to a 3D Eulerian fire grid.
inline VfxSystem makeSmokeAndFireSystem(SimTarget target = SimTarget::Cpu, u32 dim = 24) {
    VfxSystem sys("SmokeAndFire");
    FluidGridDesc fluid;
    fluid.name = "Plume";
    fluid.target = target;
    fluid.dimX = dim;
    fluid.dimY = dim;
    fluid.dimZ = dim + dim / 2;
    fluid.cellSize = 10.0f;
    fluid.origin = {-5.0f * static_cast<f32>(dim), -5.0f * static_cast<f32>(dim), 0.0f};
    FluidSource burner;
    burner.position = {5.0f * static_cast<f32>(dim), 5.0f * static_cast<f32>(dim), 25.0f};
    burner.radius = 25.0f;
    burner.velocity = {0.0f, 0.0f, 150.0f};
    burner.velocityRate = 4.0f;
    burner.densityRate = 2.0f;
    burner.temperature = 2.0f;
    burner.temperatureRate = 6.0f;
    burner.fuelRate = 1.5f;
    fluid.sources.push_back(burner);
    sys.addFluid(fluid);

    VfxEmitter embers;
    embers.name = "Embers";
    embers.target = target;
    embers.capacity = 4096;
    embers.add(SpawnRate{300.0f});
    embers.add(InitSphere{{0.0f, 0.0f, 30.0f}, 20.0f, 0u, 20.0f, 60.0f});
    embers.add(InitLifetime{2.0f, 3.0f});
    embers.add(SampleFluidVelocity{"Plume", 3.0f});
    embers.add(Drag{0.1f, {}});
    embers.add(BindSprite{});
    embers.add(InitSize{1.5f, 4.0f});
    sys.addEmitter(embers);

    VfxEmitter volume;
    volume.name = "Volume";
    volume.target = target;
    volume.capacity = 1;
    volume.add(BindVolume{"Plume", 0.04f, 0.7f, 0.01f});
    sys.addEmitter(volume);
    return sys;
}

} // namespace cyntest
