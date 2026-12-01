# CyNebyr

[Français](README.fr.md)

**CyNebyr** is the VFX engine of **Cyngine**: one VFX graph compiled to a specialised **Slang
compute shader** per emitter *or* simulated by a **deterministic CPU SIMD** simulator — or both
(Hybrid) — with 2D/3D **smoke, fire and explosions**, LWC (double) positions with a floating
origin, LOD / budgets, and an optional native plug-in for the **Cyveyl** renderer.

MIT licence — Copyright © 2026 MrMybal CyberAlien.

## Highlights

* **One graph, three targets** — `SimTarget::Gpu` (generated Slang, no GPU interpreter),
  `SimTarget::Cpu` (SoA SIMD: scalar / SSE2 / AVX2 / AVX-512 / NEON / SVE, runtime dispatch,
  bit-exact across levels), `SimTarget::Hybrid` (CPU timeline + GPU simulation + bounded async
  GPU→CPU event readback).
* **36 typed modules**: spawn (rate, bursts, from events), init (sphere, cone, box, mesh surface,
  velocity, lifetime, colour, size, rotation, ribbon), forces (gravity, drag/wind, curl noise,
  vortex, attractor, vector field, fluid coupling), curves/gradients, kill volumes, collisions
  (planes, depth buffer + Hi-Z, `VK_KHR_ray_query`, physics engine), events, renderers (sprites,
  ribbons, meshes + TLAS, light particles for ReSTIR DI, volumes).
* **GraphValidator** (dead writes, cycles, default reads, GPU rules) + **minimal SoA layout**.
* **Deterministic**: stateless PCG32 keyed by `(seed, particleId, tick, stream)`; 1 thread == N
  threads; CPU == GPU within 5·10⁻⁷ m (median) on the parity suite.
* **Zero allocation** in `CpuParticleSim::step()`, `CpuFluidSim::step()`, `VfxWorld::tick()`.
* **Eulerian fluids 2D/3D** (advection, MacCormack, vorticity confinement, Jacobi pressure,
  combustion with blackbody emission), CPU reference == `FluidGrid2D3D.slang` (5·10⁻⁶ rel. L2).
* **Interfaces for the ecosystem**: `IVfxPhysicsCollision` (Cyphys), `IVfxEventSink`
  (CyPhonyr / CyOrbe), `IVfxAssetCodec` (CyKive), `IJobSystem` (any scheduler).
* **Cyngine's frame and unit**: +X forward, +Y right, +Z up, left-handed, 1 unit = 1 cm
  ([docs/FrameAndUnits.md](docs/FrameAndUnits.md): unit table, conversion from the former frame).
* **Standalone**: `CyNebyr::Core` is C++20 on top of the Cyngine base libraries only (CySokl,
  CySkalyr): no Vulkan, no Cyveyl / Cyphys / Cyprisme / CyKive, and the build never downloads anything.

## Build

Requirements: CMake ≥ 3.24, a C++20 compiler (MSVC 2022, Clang, GCC), the installed packages
**CySokl ≥ 0.2** and **CySkalyr ≥ 0.10**, both static or both shared: `CMAKE_PREFIX_PATH` (or
`CySokl_DIR` / `CySkalyr_DIR`, required with the Android NDK); without it the static prefixes of
sibling checkouts (`../CySokl/build/install[-linux]`, `../CySkalyr/build/install[-linux]`) are
tried. Optional: `slangc`
(`CYNEBYR_SLANG_DIR` / `SLANG_DIR` / `VULKAN_SDK`) for SPIR-V validation, a Vulkan 1.3 driver for the
GPU suites, `VK_LAYER_KHRONOS_validation` (`CYNEBYR_VK_LAYER_PATH`).

```bash
cmake --preset windows-x64-tests -DCYNEBYR_SLANG_DIR=<slang>
cmake --build --preset windows-x64-tests
ctest --preset windows-x64-tests
# GPU parity + measurements (headless Vulkan, validation layers)
cmake --preset windows-x64-gpu -DCYNEBYR_SLANG_DIR=<slang> -DCYNEBYR_VK_LAYER_PATH=<dir> -DCYNEBYR_REQUIRE_VALIDATION_LAYERS=ON
# Cyveyl extension
cmake -B build/cyveyl -DCYNEBYR_ENABLE_CYVEYL=ON -DCYNEBYR_BUILD_TESTS=ON
```

Helpers: `scripts/build.py`, `scripts/validate.py` (build + tests + install + consumer),
`scripts/verify_simd.py`, `scripts/build_android.py` (API 28; `--shared` for the shared CySokl /
CySkalyr prefixes, `--run-tests` to run the suites and the fingerprints on a connected device).
`cynebyr_fingerprints` compares every observable result with `tests/data/fingerprints.txt`, the same
on every platform.

| Option | Default | |
|---|---|---|
| `CYNEBYR_BUILD_TESTS` | OFF | CPU / codegen / fluid suites |
| `CYNEBYR_BUILD_GPU_TESTS` | OFF | `CyNebyr::VulkanRunner` + GPU parity |
| `CYNEBYR_BUILD_MEASUREMENTS` | OFF | `cynebyr_measurements` |
| `CYNEBYR_BUILD_EXAMPLES` | OFF | examples |
| `CYNEBYR_ENABLE_CYVEYL` | OFF | `CyNebyr::CyveylExtension` |
| `CYNEBYR_SANITIZE_ADDRESS` | OFF | ASan / UBSan |

## Consume

```cmake
find_package(CyNebyr CONFIG REQUIRED)
target_link_libraries(game PRIVATE CyNebyr::CyNebyr)       # Core + GpuShaders
# ${CyNebyr_SHADERS_DIR} / ${CyNebyr_SLANG_INCLUDE_DIRS} -> slangc / libslang include paths
```

```cpp
#include <cynebyr/CyNebyr.h>
cynebyr::VfxSystem fire("Campfire");
cynebyr::VfxEmitter& sparks = fire.addEmitter({});
sparks.add(cynebyr::SpawnRate{500.0f}).add(cynebyr::InitCone{}).add(cynebyr::InitLifetime{})
      .add(cynebyr::Gravity{}).add(cynebyr::CurlNoise3D{}).add(cynebyr::BindSprite{});
cynebyr::VfxWorld world;
auto h = world.spawn(fire, {1.0e9, 0.0, 0.0});           // LWC double position
world.setCamera({{1.0e9, 1.7, -5.0}, {}});
world.tick(1.0f / 60.0f);
```

## Documentation

[Architecture](docs/Architecture.md) · [Graph & Slang codegen](docs/GraphAndSlangCodegen.md) ·
[CPU / GPU / Hybrid](docs/CpuGpuHybridSimulation.md) · [Fluids](docs/FluidAndVolumetricSim.md) ·
[Cyveyl integration](docs/CyveylIntegration.md) · [Validation](docs/Validation.md) ·
[Consumer handoff](docs/ConsumerHandoff.md) · [Execution plan](docs/ExecutionPlan.md)
