---
id: quickstart
title: Create a CPU effect
description: Construct an emitter, simulate sixty frames and inspect the live particle count.
section: Manual
parent: overview
order: 20
revision: 1
---

## Goal {#goal}

Create a deterministic CPU effect without a renderer. First
[install the package and link your executable](doc:installation#consume).
The program below spawns sparks for one simulated second and reports the live count.
It does not draw an image; a host renderer consumes the simulation's particle data.

## Complete example {#example}

```cpp
#include <cynebyr/CyNebyr.h>
#include <cstdio>

int main() {
    cynebyr::VfxSystem effect("Sparks");
    cynebyr::VfxEmitter emitter;
    emitter.name = "Sparks";
    emitter.target = cynebyr::SimTarget::Cpu;
    emitter.capacity = 2048;
    emitter.add(cynebyr::SpawnRate{500.0f})
           .add(cynebyr::InitCone{})
           .add(cynebyr::InitLifetime{})
           .add(cynebyr::Gravity{});
    effect.addEmitter(emitter);

    cynebyr::VfxWorld world;
    const auto instance = world.spawn(effect, {0.0, 0.0, 0.0});
    if (!instance.valid()) return 1;
    world.setCamera({{0.0, -500.0, 170.0}, {}});
    for (int frame = 0; frame < 60; ++frame)
        world.tick(1.0f / 60.0f);
    std::printf("Alive: %u\n", static_cast<unsigned>(world.stats().cpuAlive));
    return world.stats().cpuAlive > 0 ? 0 : 1;
}
```

## Understand the result {#result}

`SpawnRate` controls particles per second, `InitCone` initialises their direction
and speed, `InitLifetime` sets their lifetime, and `Gravity` accelerates them toward
-Z. The library uses centimetres: the camera is 500 cm to the side and 170 cm high.
The default frustum disables frustum culling. The emitter defaults to local space.

`world.spawn()` copies the system and allocates its runtime state. Keep the instance
handle to move or destroy the effect. Call `setCamera()` before `tick()` each frame
when the camera moves. Read `world.stats()` or `world.cpuSimulator(instance, 0)` to
inspect the result. Add a renderer binding and a host rendering path for visible output.

## Change the effect {#next}

Choose a fixed `emitter.seed` to reproduce a scene. Add modules before adding the
emitter to the system. Graph changes should be [validated](doc:graph#validation).
Expose gameplay parameters through `VfxSystem::exposeParam()` and `bindParam()`, then
update instance values through `VfxWorld::setParam()`.

For complete host examples, read `examples/CpuSparksAndPhysicsAudio.cpp`,
`examples/FluidSmokeAndFireSim.cpp` and `examples/CyveylExtensionBootstrap.cpp` in the
source repository. Continue with [simulation](doc:simulation) or
[graph and shader generation](doc:graph).
