# CyNebyr — Architecture

CyNebyr is the VFX engine of Cyngine: **one VFX graph** (`VfxSystem` / `VfxEmitter` /
`VfxModuleGraph`) that runs on three execution targets — a **Slang compute shader generated per
emitter** (`SimTarget::Gpu`), a **deterministic CPU SIMD simulator** (`SimTarget::Cpu`), or both
(`SimTarget::Hybrid`: CPU timeline / LWC / LOD, GPU mass simulation, bounded GPU→CPU event readback).

## Targets

| Target | Contents | Dependencies |
|---|---|---|
| `CyNebyr::Core` | graph model, `GraphValidator`, `SlangCodegen`, CPU SIMD simulator, CPU ribbons, CPU fluids, `VfxWorld` (LWC + floating origin + LOD/budgets), `.cynebyr` codec, event / physics interfaces | C++20 STL, CySokl 0.3.1+, CySkalyr 0.12+ |
| `CyNebyr::GpuShaders` | Slang library (`shaders/cynebyr/*.slang`) + `CyNebyr_SHADERS_DIR`, compile definitions for shader roots | `CyNebyr::Core` |
| `CyNebyr::CyNebyr` | umbrella (`Core` + `GpuShaders`) | — |
| `CyNebyr::VulkanRunner` *(opt-in)* | headless Vulkan 1.3 runner for GPU tests / measurements | `GpuShaders`, vendored volk + Vulkan-Headers |
| `CyNebyr::CyveylExtension` *(opt-in, OFF)* | `cyveyl::renderer::IRenderExtension` implementation | `GpuShaders`, `Cyveyl::Cyveyl` |

`CyNebyr::Core` never includes Vulkan, Cyveyl, Cyphys, Cyprisme or CyKive headers, and the CMake
default configure step downloads nothing. Optional `CYNEBYR_TRACE=ON` instrumentation reuses
the host's shared CyInsightLib runtime or a package, with a pinned GitHub fallback. It instruments
CyNebyr's implementation only; the application owns the session. See the
[tracing guide](../Documentation/Documentation.html#/en/tracing).

## Data flow

```text
                 authoring (CyGameSDK / CyUI node graph, .cynebyr assets)
                                   │
                        VfxSystem ─┼─ VfxEmitter ── VfxModuleGraph (typed modules)
                                   │
                    GraphValidator (types, cycles, dead writes, minimal SoA layout)
                 ┌─────────────────┴──────────────────┐
         SlangCodegen                          CpuParticleSim (SoA, SIMD kernels)
   specialised .slang per emitter               IVfxPhysicsCollision / IVfxEventSink
   (+ packParams: hot-reloadable values)                 │
                 │                                       │
  VulkanRunner (tests)  CyveylExtension (prod)      VfxWorld (LWC, floating origin, LOD,
                 └────────── GpuEmitterFrame ◄──────── budgets, timelines, event routing)
```

* `VfxWorld` owns the **timeline** of every emitter (rate accumulator, bursts, loops, LOD scaling)
  for *all* targets: GPU emitters receive the spawn count, the base particle id and the floating
  origin shift in `GpuFrameConstants`, so CPU and GPU simulations are driven by the exact same
  frame data. This is what makes the CPU == GPU parity test possible.
* Randomness is stateless (PCG32 hash of `(seed, particleId, tick, stream)`), so results do not
  depend on slot order, thread count, SIMD width or GPU scheduling.

## Source layout

```text
include/cynebyr/core      Types (SimTarget, SimSpace, RenderType; vectors are CySkalyr's), Hash (ids, PCG streams), Cpu dispatch,
                          FrameAllocator / AlignedArray, IJobSystem, Status, Version
include/cynebyr/shared    dual-language C++/Slang contract (GpuFrameConstants, events, fluids, bindless table)
include/cynebyr/graph     AttributeLayout, curves / noise / vector fields, modules, emitter, system
include/cynebyr/compiler  GraphValidator, SlangCodegen (+ param packing, slangc invocation)
include/cynebyr/cpu       CpuParticleSim, CpuRibbonBuilder, IVfxPhysicsCollision, IVfxEventSink
include/cynebyr/fluid     FluidGridDesc, CpuFluidSim
include/cynebyr/runtime   VfxWorld, EventReadbackRing, AssetCodec (.cynebyr)
include/cynebyr/vulkan    VulkanRunner, GpuEmitterSimulation, GpuFluidSimulation (opt-in)
include/cynebyr/integration CyveylVfxExtension (opt-in)
shaders/cynebyr           CyNebyrShared, ParticleRuntime, ForcesAndNoise, GpuCollisions, GpuEvents,
                          FluidGrid2D3D, RenderCommon, ParticleSort, RibbonBuilder, SpriteRender,
                          MeshParticleRender, VolumeRaymarch
src/simd                  Scalar / Sse2 / Avx2 / Avx512 / Neon / Sve kernels (one template, per-file ISA flags)
```

## Engineering rules (enforced)

* C++20, `/W4 /permissive-` or `-Wall -Wextra -Wpedantic`, zero warnings in the tree.
* No global `-march=native`, no `-ffast-math` / `/fp:fast`; `/fp:precise` and `-ffp-contract=off`.
* Zero heap allocation inside `CpuParticleSim::step()`, `CpuFluidSim::step()` and `VfxWorld::tick()`
  (verified by replacing `operator new` in the regression tests).
* Every GPU structure shared with Slang is a multiple of 16 bytes and is size-checked on both sides
  (C++ `static_assert`, Slang `sizeof` folded by slangc and executed on the GPU).

See also: [GraphAndSlangCodegen.md](GraphAndSlangCodegen.md), [CpuGpuHybridSimulation.md](CpuGpuHybridSimulation.md),
[FluidAndVolumetricSim.md](FluidAndVolumetricSim.md), [CyveylIntegration.md](CyveylIntegration.md),
[Validation.md](Validation.md), [ConsumerHandoff.md](ConsumerHandoff.md).
