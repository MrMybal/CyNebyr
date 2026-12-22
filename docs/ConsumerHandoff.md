# CyNebyr — Consumer handoff (Cyveyl, Cyphys, CyPhonyr, CyOrbe, CyGameSDK)

CyNebyr 2.0.2 is consumed as an installed CMake package. It works in Cyngine's frame and unit (+X
forward, +Y right, +Z up, left-handed, 1 unit = 1 cm, radians: [FrameAndUnits.md](FrameAndUnits.md))
and its public API takes CySokl's and CySkalyr's types, written out: `cysokl::u32`, `cysokl::f32`,
`cyskalyr::Vec3`, `cyskalyr::Vec4`, `cyskalyr::DVec3` (large-world positions), `cyskalyr::Aabb`,
`cyskalyr::Frustum`. Nothing converts at the boundary with the other Cyngine libraries.

```cmake
find_package(CyNebyr 2.0 CONFIG REQUIRED)       # prefix: <CyNebyr>/build/install (+ CySkalyr 0.12 / CySokl 0.3.1 prefixes)
target_link_libraries(<target> PRIVATE CyNebyr::CyNebyr)            # Core + GpuShaders
target_link_libraries(<target> PRIVATE CyNebyr::CyveylExtension)    # when installed with CYNEBYR_ENABLE_CYVEYL=ON
```

Verified: `cmake --install <build> --prefix build/install` + a fresh `find_package(CyNebyr)` consumer
(`scripts/validate.py`). `find_dependency(CySokl 0.3.1)` and `find_dependency(CySkalyr 0.12)` need their
prefixes on `CMAKE_PREFIX_PATH`, the same flavour (static or shared). The Cyveyl-enabled install
(`build/install-cyveyl`) exports `CyNebyr::CyveylExtension` and calls `find_dependency(Cyveyl 2.7)`
(Cyveyl's package finds Cyprisme 0.8 itself).

Package variables: `CyNebyr_SHADERS_DIR` (`share/CyNebyr/shaders`, add as slangc / libslang `-I`),
`CyNebyr_INCLUDE_DIR`, `CyNebyr_SLANG_INCLUDE_DIRS` (both), `CyNebyr_HAS_CYVEYL_EXTENSION`,
`CyNebyr_HAS_VULKAN_RUNNER`. Imported targets: `CyNebyr::Core`, `CyNebyr::GpuShaders`,
`CyNebyr::CyNebyr` (+ `CyNebyr::VulkanRunner`, `CyNebyr::CyveylExtension` when built).
`CyNebyr::GpuShaders` also defines `CYNEBYR_SHADERS_DIR` / `CYNEBYR_SHARED_INCLUDE_DIR` for consumers.

Threading: `VfxWorld`, `CpuParticleSim` and `CpuFluidSim` are driven from one thread; parallelism
is internal through the injected `IJobSystem`. Callbacks (`IVfxEventSink`) run on the thread that
called `tick()`/`step()`. `IVfxPhysicsCollision::sweepParticles` is called from worker threads.

---

## Cyveyl (renderer)

**Use** `cynebyr::integration::CyveylVfxExtension` (`include/cynebyr/integration/CyveylVfxExtension.h`).

```cpp
// Cyveyl 2.0's package embeds no slangc path: give one to its ShaderSystem
// (ShaderSystem::setSlangCompilerPath, or CYVEYL_SLANGC / CYVEYL_SLANG_DIR).
cynebyr::integration::CyveylVfxExtension vfx(world, {/*shaderCacheDir, includeDirs, slangc*/});
renderer.registerExtension(&vfx, 10);
// per frame: world.setCamera(LWC camera); world.tick(dt); renderer.renderFrame(...)
```

| Need from Cyveyl | Where it is used |
|---|---|
| `ExtensionContext::device`, `shaderSystem`, `maxFramesInFlight` | all allocations / shader registration (no second VkDevice) |
| `FrameBlackboard::cameraUniforms` (`worldPosition`, `prevWorldPosition`, `view`, `viewProj`, `prevViewProj`, `invViewProj`, `nearPlane`, `deltaTime`, `frameIndex`) | frame constants, LWC offsets, sprites (camera right / up = rows 1 / 2 of Cyveyl's `view`, whose rows are forward, right, up), volume ray-march; the matrices are copied by columns into the shared structures |
| `hdrColorTarget` (ColorAttachment + Storage + Sampled) | sprites, ribbons, meshes, volume ray-march |
| `depthBuffer` (reversed-Z, sampled, depth attachment) | occlusion and softness of the sprites, ribbons and volumes; the mesh particles write it (depth collisions: see below) |
| `scene` (first directional light, `luminanceUnit()`) | light of the mesh particles |
| `tlasBindlessIndex` | `RayQueryCollision` (`CYN_FRAME_FLAG_TLAS_VALID`) |
| `frameSlot` | ring buffers for frame / render constants |

What CyNebyr publishes back:

* `lightBuffer(instance, emitter)` — `gpu::GpuLightParticle[]` (camera-relative position + radius,
  linear colour + intensity), count in the emitter counters (`CYN_COUNTER_LIGHTS`). **Hook for
  ReSTIR DI**: Cyveyl can add these lights to its light candidate list for the frame.
* `tlasInstanceBuffer(instance, emitter)` — `gpu::GpuTlasInstance[]`, bit-compatible with
  `VkAccelerationStructureInstanceKHR` (BLAS address from `BindMesh::blasLow/High`), count in
  `CYN_COUNTER_TLAS_INSTANCES`. **Hook for path tracing**: Cyveyl can append them to the TLAS build
  in `PreRayTrace`.
* `fluidScalarsBuffer(instance, fluid)` — density / temperature / fuel cells (volumetric lighting,
  froxels, …).

Open items for Cyveyl (not required by CyNebyr 2.0): a public API to inject external light lists and
TLAS instances; sampled access to the *previous* frame depth / Hi-Z in `PreCullCompute` so
`DepthCollision` can run in production (the shaders and `CYN_FRAME_FLAG_DEPTH_VALID` are ready); motion vectors
that a colour attachment can write, so that the mesh particles have theirs.

The textures and the triangles of the effects are given by the game: `setMaterial()` and `setMesh()`, see
[CyveylIntegration.md](CyveylIntegration.md).

## Cyphys (physics)

**Implement** `cynebyr::IVfxPhysicsCollision` (`include/cynebyr/cpu/PhysicsCollisionHook.h`):

```cpp
class CyphysVfxCollision final : public cynebyr::IVfxPhysicsCollision {
    void sweepParticles(std::span<const cynebyr::VfxCollisionQuery> q, std::span<cynebyr::VfxCollisionHit> hits,
                        const cyskalyr::DVec3& simOrigin) override; // q[i].start/end/radius/mask in sim space, cm
};
```

Contract: batched per simulation chunk, **thread-safe for disjoint spans**, **no allocation**, sim-space
segments with the absolute LWC origin of that space (`simOrigin + start` in double precision).
Fill `hit`, `position` (contact on the surface), `normal`, `fraction`, `material`. Used by
`PhysicsCollision`, and on the CPU path by `DepthCollision` / `RayQueryCollision`. Pass it in
`VfxWorldConfig::physics` (or `CpuSimConfig::physics`). Reference: `SimpleShapeCollision`.

## CyPhonyr (audio)

**Implement** `cynebyr::IVfxEventSink` (`include/cynebyr/cpu/EventSink.h`), set it in
`VfxWorldConfig::events`. Events are batched per emitter step: `VfxEvent{type (Spawn/Death/Collision),
emitterIndex, particleId, tick, position (sim space), worldPosition (LWC double), velocity,
impactSpeed, normal, age, lifetime, instance, system}`. Per-type budgets come from the
`EmitEventOn*` modules (`maxPerFrame`). With Cyveyl, the events of the Hybrid emitters reach the same sink by
themselves, a few frames late, those of the strongest impacts (`maxEventsPerStep`). In another backend, give them to
`VfxWorld::postEvents()`, or feed the GPU event copies into `cynebyr::EventReadbackRing`
(`configure(framesInFlight, gpuCapacity, maxEventsPerFrame)`, then `submit()` / `drain(tick, sink)`): bounded,
N-1 frames of latency, strongest impacts first.

## CyOrbe (ECS)

* A VFX component = `VfxInstanceHandle` returned by `VfxWorld::spawn(system, cyskalyr::DVec3)`; transform
  sync with `setPosition(handle, cyskalyr::DVec3)`; destruction with `destroy(handle)`.
* Gameplay parameters: `VfxSystem::exposeParam` / `bindParam` at authoring time,
  `VfxWorld::setParam(handle, "Intensity", cyskalyr::Vec4)` at runtime (value-only, never recompiles).
* Gameplay events: same `IVfxEventSink` as CyPhonyr (dispatch by `instance` / `system`).
* Scheduling: inject the ECS job scheduler by implementing `cynebyr::IJobSystem`
  (`workerCount()`, blocking `parallelFor(count, grain, RangeFn)` — must not allocate).
* Camera: `VfxWorld::setCamera(VfxCamera{.position = cyskalyr::DVec3, .frustum = cyskalyr::Frustum})` each
  frame (drives floating origin and LOD; the default frustum culls nothing).

## CyGameSDK (tools / editor)

* Build graphs in code or from a node editor: `VfxSystem` → `VfxEmitter` → modules (`VfxModules.h`);
  `makeModule(ModuleType)`, `moduleName`, `visitModuleFields` give a generic, reflection-based UI.
* Validate live with `validateSystem()` (diagnostic codes in [GraphAndSlangCodegen.md](GraphAndSlangCodegen.md)).
* Preview the generated GPU code with `SlangCodegen` (see `examples/SlangCodegenInspector.cpp`);
  `computeTopologyHash()` tells whether an edit needs a shader rebuild or only `packParams()`.
* Save / load `.cynebyr` with `saveVfxSystem` / `loadVfxSystem` (or a CyKive `IVfxAssetCodec`). A codec
  used directly (`decode`) does not apply `VfxLimits`: call `checkLimits()` on its result.

## Versioning

* `cynebyr::kVersionString` = `2.0.2`, package `SameMajorVersion` compatibility.
* `.cynebyr` format version 2 (tagged records, forward compatible): Cyngine's frame and unit. Version 1
  files (CyNebyr 1.x: +Y up, metres) are refused with `VersionMismatch` and a message asking to export
  them again; nothing reinterprets them.
* GPU matrices (`viewProj`, `prevViewProj`, `invViewProj`) are stored by columns (a `cyskalyr::Mat4`
  copied as is); `GpuTlasInstance::transform` stays Vulkan's row-major 3x4.
* GPU contract: `GpuFrameConstants` 304 B, `GpuVfxEvent` 64 B, `GpuLightParticle` 32 B,
  `GpuTlasInstance` 64 B, `GpuFluidGridDesc` 128 B, `GpuRenderConstants` 256 B,
  `GpuBindlessTable` 96 B — checked on both the C++ and the Slang side.
