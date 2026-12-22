---
id: graph
title: Graph and Slang generation
description: Assemble typed modules, diagnose a graph and distinguish value edits from topology changes.
section: Reference
parent: overview
order: 30
revision: 2
---

## Author a graph {#modules}

A `VfxSystem` owns emitters and fluid grids. Each `VfxEmitter` owns an ordered
`VfxModuleGraph`. Modules run in six stages; insertion order is retained inside
each stage. The module list and reflected fields are declared in
`cynebyr/graph/VfxModules.h`.

| Stage | Modules |
| --- | --- |
| Spawn | `SpawnRate`, `SpawnBurst`, `SpawnFromEvents` |
| Init | `InitSphere`, `InitCone`, `InitBox`, `InitMeshSurface`, `InitVelocity`, `InitLifetime`, `InitColor`, `InitSize`, `InitRotation`, `InitRibbon` |
| Update | `Gravity`, `Drag`, `CurlNoise3D`, `Vortex`, `PointAttractor`, `VectorField`, `SampleFluidVelocity`, `UpdateRotation`, `CurveSizeOverLife`, `GradientColorOverLife`, `KillBox` |
| Collision | `PlaneCollision`, `DepthCollision`, `RayQueryCollision`, `PhysicsCollision` |
| Event | `EmitEventOnSpawn`, `EmitEventOnDeath`, `EmitEventOnCollision` |
| Render | `BindSprite`, `BindRibbon`, `BindMesh`, `BindLight`, `BindVolume` |

Each module declares the attributes it reads and writes. The resulting minimal
SoA layout always includes Position, Velocity, Age, Lifetime and ParticleId, plus
the additional attributes written by the graph. Reflection also drives asset
serialization, parameter bindings and GPU packing.

`BindSprite::blend` and `BindRibbon::blend` are `kBlendAdditive` (adds its light) or
`kBlendAlpha` (hides what is behind it). `materialId` and `meshId` are numbers the
renderer has a texture and triangles for: see [integration](doc:integration#renderer).

## Validate before execution {#validation}

`validateEmitter()` and `validateSystem()` return diagnostics with stable codes.
Resolve errors before compiling or running an effect. Useful codes include:

| Diagnostic | Action |
| --- | --- |
| `dead-write` | Check whether a later initialisation overwrites the value before any read |
| `default-read` | Initialise the attribute or deliberately use its default |
| `event-cycle` | Remove the cycle between event-driven emitters |
| `unknown-event-source` | Correct the source emitter name |
| `missing-parent-event` | Enable the event on the source emitter |
| `unknown-fluid` | Add or rename the referenced fluid grid |
| `axis-not-unit` | Normalise the module's axis |
| `bad-binding` | Check the exposed parameter, module index and field name |

## Generate a shader {#generation}

Include `cynebyr/compiler/SlangCodegen.h` or the umbrella header:

```cpp
cynebyr::GeneratedEmitterShader shader;
const auto status = cynebyr::SlangCodegen().generate(
    effect.emitters()[0], &effect, 0, shader);
if (!status) return 1;
```

The result contains the source, layout, parameter slots, bindings, entry points
and required capabilities. Compile its advertised entry points with `slangc` or
your host ShaderSystem. Add the installed `CyNebyr_SLANG_INCLUDE_DIRS` as includes.
The compiler emits specialised update and spawn functions; the GPU does not
interpret the module graph at runtime.

`ShaderBindingModel::DescriptorSets` uses descriptor set 0 and `CYN_BINDING_*`.
`CyveylBindless` uses Cyveyl's global heap and a 96-byte `GpuBindlessTable` push
constant block. Choose the model that matches the host backend.

## Update values without recompiling {#parameters}

`buildParamLayout()` determines the layout and `packParams()` packs current module
values into float4 parameter slots and an auxiliary buffer. Changing values or
gameplay parameters needs a buffer update. Changing module order, curve key counts,
renderers or attribute layout changes the topology and requires regeneration.
Compare `computeTopologyHash()` to decide whether pipelines can be reused.

`examples/SlangCodegenInspector.cpp` demonstrates inspecting a `.cynebyr` asset,
its layouts and entry points. [Assets and public APIs](doc:api#assets) describes
the binary format.
