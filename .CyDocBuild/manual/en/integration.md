---
id: integration
title: Renderer and engine integration
description: Attach Cyveyl and connect physics, audio, ECS, asset codecs and schedulers.
section: Reference
parent: overview
order: 70
revision: 5
---

## Cyveyl renderer {#renderer}

Build with `CYNEBYR_ENABLE_CYVEYL=ON` and link `CyNebyr::CyveylExtension`.
The installed Cyveyl package must be 2.7 (2.7.0 or a later 2.7 patch) and supplies
its own Cyprisme 0.9 dependency. An extension compiled against an earlier Cyveyl must
be rebuilt because 2.7.0 changed the renderer and scene layouts. Supply a `slangc` path to Cyveyl's ShaderSystem through
`setSlangCompilerPath`, `CYVEYL_SLANGC` or `CYVEYL_SLANG_DIR`.

```cpp
cynebyr::VfxWorld world;
cynebyr::integration::CyveylVfxExtension vfx(world);
renderer.registerExtension(&vfx, 10);
// Each frame: update world camera, tick the world, render the host scene.
```

Call `vfx.prepare(system, instances)` while loading: it compiles the shaders and sets
the memory aside, so that the effect starts without a hitch. An effect that cannot be
created is skipped, not the frame: see `stats().failedEffects` and `lastError()`.

All GPU resources use the device supplied by Cyveyl; the extension creates no
second Vulkan device. It records work into the RenderGraph, imports its buffers
once per frame and declares pass access for synchronisation. Generated shaders
use the Cyveyl bindless model. Vertex and fragment stages use `CYN_STORAGE_READONLY=1`.

| Host stage | CyNebyr work |
| --- | --- |
| `PreCullCompute` | Fluid kernels, emitter update/spawn, GPU event routing, light and TLAS export |
| `PreRayTrace` | Exported light and TLAS instance buffers available to the host |
| `OpaqueLighting` | Mesh particles into the HDR target and the depth buffer (raster and hybrid modes) |
| `TransparentAndVolumetric` | Ribbons, sprites and volume ray-march into the HDR target, the farthest effect first |

`BindSprite` and `BindRibbon` choose their `blend`: `kBlendAdditive` for sparks and fire,
`kBlendAlpha` for smoke and dust, sorted back to front on the GPU. After registration, the
game gives what the numbers of the modules stand for:

```cpp
vfx.setMaterial(7, {smokeTexture, sampler}); // materialId of BindSprite, BindRibbon, BindMesh
cynebyr::integration::CyveylVfxMesh debris;
debris.positions = positions; // centimetres; normals, uvs and indices are optional
debris.indices = indices;
const cynebyr::Status status = vfx.setMesh(5, debris); // meshId of BindMesh
```

The texture stays yours and has a straight alpha; the triangles are copied. Without a
material a sprite is a soft disc, a ribbon has soft edges and a mesh the colour of its
particle. Meshes are lit by the first directional light of the scene.

The events of Hybrid emitters reach `VfxWorldConfig::events` a few frames later, at most
`maxEventsPerStep` of them for a step, those of the strongest impacts.

The host must connect exported `lightBuffer()` and `tlasInstanceBuffer()` records to its
light candidate list and TLAS build; the path tracer sees the mesh particles that way.
Sprites are not lit by the scene, mesh particles have no shadow nor motion vectors, and
stereo frames show no effect. Production `DepthCollision` needs sampled previous-frame depth/Hi-Z access at
the simulation stage. Camera matrices are copied by columns, with sprite right/up
axes from view rows 1 and 2. See `examples/CyveylExtensionBootstrap.cpp`.

## Engine services {#services}

| Integration | Public interface | Host responsibility |
| --- | --- | --- |
| Physics / Cyphys | `IVfxPhysicsCollision` | Batched, thread-safe, allocation-free sweeps; return contact position, normal, fraction and material |
| Audio / CyPhonyr | `IVfxEventSink` | Consume bounded collision/spawn/death events; choose an audio budget |
| ECS / CyOrbe | `VfxInstanceHandle`, `VfxWorld` | Spawn/destroy instances, synchronise transforms and camera, update gameplay parameters |
| Scheduling | `IJobSystem` | Provide blocking `parallelFor()` and an allocation-free hot path |
| Assets / CyKive | `IVfxAssetCodec` | Supply storage encoding when the default binary format is unsuitable |
| Tools / CyGameSDK | Module reflection, validator, `SlangCodegen` | Author graphs, display diagnostics and rebuild shaders when topology changes |

Physics queries use simulation-space segments plus an absolute double-precision
origin. Reconstruct world positions by adding the origin. Event callbacks carry
both simulation-space and absolute world positions. Keep the injected services
alive while the world uses them. [Simulation](doc:simulation#events) specifies
the threading and readback contracts.

## Custom GPU backend {#custom}

Consume `VfxWorld::gpuFrames()` and `gpuFluidFrames()` after each tick, or call
`queueGpuFrames(true)` once and `consumeGpuFrames(tick)` after having run them, when frames
and ticks do not go together: every record has to run once, in order. Allocate buffers to match the generated bindings and shared layouts; provide camera data,
compile entry points and schedule the indirect update/spawn chain. Manage GPU
dependencies and any event readbacks. `VulkanRunner` and the Cyveyl extension
illustrate the two binding models. They do not automatically integrate another
renderer's depth, materials or lighting.
