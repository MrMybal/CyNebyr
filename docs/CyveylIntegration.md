# Cyveyl integration (`CyNebyr::CyveylExtension`)

Optional target, **OFF by default** (`-DCYNEBYR_ENABLE_CYVEYL=ON`), built against **Cyveyl 2.7**
(Cyprisme 0.8, CySkalyr 0.12.1, CySokl 0.4): both work in Cyngine's frame and unit (+X forward, +Z up, cm), the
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
* **Read-only render stages.** The vertex and fragment stages are compiled with `CYN_STORAGE_READONLY=1`:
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
| `PreCullCompute` | `CyNebyr.Fluid.<name>` (FluidGrid2D3D chain) then `CyNebyr.Simulate.<emitter>` (BeginFrame → Update (indirect) → PrepareSpawn → Spawn (indirect) → EndFrame, then the copy of the events of a Hybrid emitter); GPU→GPU events between emitters of a system. `CyNebyr.Export.<emitter>`, at every frame: light / TLAS export, ribbons turned towards the camera, particles sorted back to front (`kBlendAlpha`) |
| `PreRayTrace` | light list (`GpuLightParticle`, ReSTIR DI) and TLAS instance records are ready; published through `lightBuffer()` / `tlasInstanceBuffer()` |
| `OpaqueLighting` | `CyNebyr.Meshes.<emitter>`: mesh particles, opaque, into `hdrColorTarget` and `depthBuffer` (raster modes and Hybrid; Cyveyl has no such stage when it traces paths, where the TLAS instance records stand for them) |
| `TransparentAndVolumetric` | `CyNebyr.Ribbons.<emitter>`, `CyNebyr.Sprites.<emitter>`: into `hdrColorTarget`, additive or alpha, hidden by the scene depth; `CyNebyr.Volume.<fluid>`: `csVolumeRaymarch` into the HDR storage image with scene-depth occlusion |

## What is drawn, and how

| Module | Look |
|---|---|
| `BindSprite`, `BindRibbon` | `blend` = `kBlendAdditive` (0, adds its light: sparks, fire) or `kBlendAlpha` (1, hides what is behind: smoke, dust). It can change while the effect plays. The sprites of an alpha emitter are sorted back to front on the GPU, at every frame |
| `BindSprite` | a soft disc, or the texture of its material (flipbook included); fades within `softness` cm of a surface |
| `BindRibbon` | soft edges, or the texture of its material, repeated `uvTiling` times from a particle to the next; it goes on over the particles that died before older ones (up to 64 in a row) |
| `BindMesh` | the triangles given for its `meshId`, up (+Z) along the way of the particle, lit by the sun of the scene (its first directional light) and `volumeAmbient` |
| `BindVolume` | the fluid grid, ray-marched |

The game says what the numbers of the modules stand for, after `registerExtension()`:

```cpp
vfx.setMaterial(7, {smokeTexture, sampler});  // BindSprite / BindRibbon / BindMesh::materialId; the texture stays yours
cynebyr::integration::CyveylVfxMesh debris;   // copied
debris.positions = positions;                 // cm; clockwise seen from outside
debris.normals = normals;                     // or none: flat triangles
debris.uvs = uvs;                             // or none
debris.indices = indices;                     // or none
const cynebyr::Status s = vfx.setMesh(5, debris); // BindMesh::meshId
```

A texture has a straight alpha and is in `TextureLayout::ShaderReadOnly`; it is multiplied by the colour of the
particle. A number without a material is no error: the effect has the look of the table above. A mesh without
triangles is not drawn.

**Order.** The effects are drawn one after the other, the farthest first, by the place of the effect; in an effect,
the emitters in their order (ribbon, then sprites), then the fluids. Two smokes that go through each other are
therefore not mixed particle by particle, and the segments of a ribbon are not sorted among themselves.

**Not done**: sprites lit by the scene, shadows and motion vectors of the mesh particles, stereo
(`renderStereoFrame()`: nothing is drawn rather than an effect in one eye), emitters simulated on the CPU.

## Events for the game

The events of a **Hybrid** emitter come back by themselves and reach `VfxWorldConfig::events`, as those of a CPU one:
absolute position, impact speed, effect and system. They are copied by the frame that made them, read once the GPU is
done with it (a few frames later, without waiting), then given by the next `tick()`. At most `maxEventsPerStep` (64) are
kept for a step of an emitter, those of the strongest impacts; `stats().readEvents` and `droppedEvents` count them. The
last events of an effect come even when it is gone. A `Gpu` emitter gives none, and copies nothing.

## Validation

`tests/CyveylIntegration.cpp` builds a headless Cyveyl device + renderer, registers the extension
with GPU sparks, a GPU→GPU firework and a GPU smoke/fire grid, renders 45 RasterPure frames and
checks that the GPU alive count read back from Cyveyl buffers equals the CPU reference simulation
driven by the same timeline (4249 == 4249), that 300 embers were spawned from 100 GPU death events,
and that the Cyveyl device reports zero validation errors / warnings (all PASS). It then draws smoke, ribbons,
meshes and Hybrid sparks in the raster, Forward+, Hybrid and path-traced modes.
`tests/CyveylEffects.cpp` checks the drawing pixel by pixel in a small host of its own: blend, order (against a CPU
composition, up to 5 000 particles on one pixel), textures, ribbons, meshes, depth, events against a CPU world.
`examples/CyveylExtensionBootstrap.cpp` shows the minimal engine-side setup.
