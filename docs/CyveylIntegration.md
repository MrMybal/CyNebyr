# Cyveyl integration (`CyNebyr::CyveylExtension`)

Optional target, **OFF by default** (`-DCYNEBYR_ENABLE_CYVEYL=ON`), built against **Cyveyl 2.0.1**
(Cyprisme 0.5, CySkalyr 0.10): both work in Cyngine's frame and unit (+X forward, +Z up, cm), the
matrices of Cyveyl's camera snapshot are copied by columns, and sprite axes come from rows 1 (right) and
2 (up) of its view matrix. Cyveyl 2.0's package embeds no slangc path: give one to its `ShaderSystem`. When a Cyveyl install is found
next to the repository (`../Cyveyl/build/install`, plus `../Cyprism/build/install` for its
Cyprisme dependency) the configure step prints a hint; enabling the option uses that prefix
automatically, any other install can be passed through `CMAKE_PREFIX_PATH`.

```cpp
cynebyr::VfxWorld world;                                   // gameplay side (CyNebyr::Core)
cynebyr::integration::CyveylVfxExtension vfx(world);        // glue
renderer.registerExtension(&vfx, /*priority*/ 10);          // Cyveyl renderer (engine side)
// every frame
world.setCamera(cynebyr::VfxCamera{.position = cameraWorldPos, .frustum = frustum}); // cyskalyr::DVec3, cm
world.tick(dt);
renderer.renderFrame(scene, camera, target, settings);
```

## Contract

* **No second VkDevice.** Buffers, shaders and pipelines are created through the
  `cyveyl::rhi::Device` given in `ExtensionContext`; shaders are registered in Cyveyl's
  `ShaderSystem` (precompiled with slangc when available, hot-reloadable from the generated
  `.slang`); all GPU work is recorded as RenderGraph passes.
* **Bindless binding model.** The emitter shaders are generated with
  `ShaderBindingModel::CyveylBindless`: resources are storage buffers of Cyveyl's global bindless
  heap (set 0), addressed by a 96-byte `GpuBindlessTable` push-constant block (`CYN_TABLE_*`);
  sampled / storage textures and the TLAS use Cyveyl's bindless texture / acceleration-structure
  arrays.
* **Read-only render stages.** `vsSprite` / `fsSprite` are compiled with `CYN_STORAGE_READONLY=1`:
  the bindless heap is declared `ByteAddressBuffer` (NonWritable), so the pipelines do not need
  `vertexPipelineStoresAndAtomics` / `fragmentStoresAndAtomics` (not enabled by Cyveyl).
* **Synchronisation.** Every CyNebyr buffer is imported once per frame graph
  (`RenderGraph::importBuffer`) and declared on each pass, so Cyveyl inserts Sync2 barriers between
  CyNebyr and Cyveyl passes; the dispatch chain inside a simulation pass uses RHI memory barriers.
* **LWC.** Camera matrices come from `FrameBlackboard::cameraUniforms` (camera-relative, copied by columns);
  `simToCamera` is recomputed in double precision from `cameraUniforms.worldPosition`.

## Stages

| Stage | CyNebyr passes |
|---|---|
| `PreCullCompute` | `CyNebyr.Fluid.<name>` (FluidGrid2D3D chain) then `CyNebyr.Simulate.<emitter>` (BeginFrame → Update (indirect) → PrepareSpawn → Spawn (indirect) → EndFrame → light / TLAS export); GPU→GPU events between emitters of a system |
| `PreRayTrace` | light list (`GpuLightParticle`, ReSTIR DI) and TLAS instance records are ready; published through `lightBuffer()` / `tlasInstanceBuffer()` |
| `TransparentAndVolumetric` | `CyNebyr.Sprites.<emitter>`: additive sprites into `hdrColorTarget` (`drawIndirect` from `csEndFrame`); `CyNebyr.Volume.<fluid>`: `csVolumeRaymarch` into the HDR storage image with scene-depth occlusion |

`GeometryOpaque` mesh particles are expected to be drawn by Cyveyl from the exported instance
records (Cyprisme meshlets); ribbons are generated (`csRibbon*` compiled and registered) and drawn
by the host renderer.

## Validation

`tests/CyveylIntegration.cpp` builds a headless Cyveyl device + renderer, registers the extension
with GPU sparks, a GPU→GPU firework and a GPU smoke/fire grid, renders 45 RasterPure frames and
checks that the GPU alive count read back from Cyveyl buffers equals the CPU reference simulation
driven by the same timeline (4249 == 4249), that 300 embers were spawned from 100 GPU death events,
and that the Cyveyl device reports zero validation errors / warnings (all PASS).
`examples/CyveylExtensionBootstrap.cpp` shows the minimal engine-side setup.
