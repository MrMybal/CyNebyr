---
id: api
title: Public API and assets
description: Locate public headers, runtime entry points, asset contracts and GPU layouts.
section: Reference
parent: overview
kind: api
order: 80
revision: 2
---

## Headers and responsibilities {#headers}

Include `cynebyr/CyNebyr.h` for the core public API. Optional Vulkan and Cyveyl
interfaces have their own headers and CMake targets.

| Header below `cynebyr/` | Main interfaces |
| --- | --- |
| `graph/VfxSystem.h` | System, emitters, fluid grids, exposed parameters and bindings |
| `graph/VfxEmitter.h` | Emitter configuration, LOD, spawn timeline |
| `graph/VfxModules.h` | Typed modules and field reflection |
| `compiler/GraphValidator.h` | Graph diagnostics and minimal attribute layouts |
| `compiler/SlangCodegen.h` | Shader generation, parameter packing and offline Slang invocation |
| `runtime/VfxWorld.h` | Instances, camera, CPU simulation and GPU frame records |
| `runtime/AssetCodec.h` | Binary save/load and replaceable asset codec |
| `runtime/EventReadback.h` | Bounded asynchronous event ring |
| `cpu/CpuParticleSim.h` | Direct CPU simulator and particle streams |
| `fluid/CpuFluidSim.h` | Direct CPU fluid solver and velocity-field sampling |
| `integration/CyveylVfxExtension.h` | Optional Cyveyl extension |

## World entry points {#world}

The following public signatures use CySokl scalars and CySkalyr vectors:

```cpp
VfxInstanceHandle spawn(const VfxSystem& system, const cyskalyr::DVec3& position, Status* status = nullptr);
bool destroy(VfxInstanceHandle h);
bool setPosition(VfxInstanceHandle h, const cyskalyr::DVec3& position);
bool setRotation(VfxInstanceHandle h, const cyskalyr::Quat& rotation);
bool setScale(VfxInstanceHandle h, cysokl::f32 scale);
bool isFinished(VfxInstanceHandle h) const;
bool setAutoDestroy(VfxInstanceHandle h, bool enabled);
Status setParam(VfxInstanceHandle h, std::string_view name, cyskalyr::Vec4 value);
void setCamera(const VfxCamera& camera);
void tick(cysokl::f32 dt);
```

These are members of `cynebyr::VfxWorld`. `spawn()` copies the system, allocates
runtime state and returns an instance handle; check `valid()` before use: an effect
with a validation error, or above `VfxWorldConfig::limits`, is refused and `status`
says why. `destroy()` and the setters report whether the handle was found.
`setParam()` returns `Status` and updates bound numeric fields; values written
through `system()` are followed too, but the sizes (`capacity`, events and spawns
per frame, fluid dimensions) stay those of `spawn()`. `setCamera()` serves LOD and
culling; `tick()` advances simulation and produces GPU frame records.

`isFinished()` tells when nothing can be born and nothing is left. With
`setAutoDestroy()`, or `VfxWorldConfig::autoDestroy` for all, the world then removes
the effect by itself. The 64-bit `value` of a handle is never given twice in practice.

`stats()` provides world counters; `emitterInfo()` returns LOD, culling and
simulation origin information. `cpuSimulator()` and `cpuFluid()` return pointers
for CPU-backed instances. `gpuFrames()` and `gpuFluidFrames()` provide spans
for the backend: those of the last tick, or, after `queueGpuFrames(true)`, all those
not taken yet by `consumeGpuFrames()` (at most `maxQueuedGpuTicks` ticks, 8 by default).

## Asset format {#assets}

Use `saveVfxSystem()` and `loadVfxSystem()` from `runtime/AssetCodec.h`.
`IVfxAssetCodec` allows an external storage implementation. The default format is
little endian:

```text
"CYNB" | u32 version | u32 flags | u64 FNV-1a(payload) | payload
```

Payload records contain a name hash, type, byte count and data. Modules are stored
by name and fields by name hash. Unknown records can be skipped. Format version 2
uses the current frame and centimetres; version 1 is rejected with
`VersionMismatch`. Integrity and version failures return a status rather than
silently converting the asset. Loading also refuses an effect larger than its
`VfxLimits` argument. Saving replaces the file in one step: a failure leaves the
former one whole. See [migration](doc:frame-units#migration).

## GPU layout contract {#gpu}

| Shared type | Bytes |
| --- | --- |
| `GpuFrameConstants` | 304 |
| `GpuVfxEvent` | 64 |
| `GpuLightParticle` | 32 |
| `GpuTlasInstance` | 64 |
| `GpuFluidGridDesc` | 128 |
| `GpuRenderConstants` | 256 |
| `GpuBindlessTable` | 96 |

Headers under `cynebyr/shared/` define the C++/Slang contract. Preserve alignment,
field order and matrix conventions when writing a backend. Do not copy private
implementation types into a consumer; use the installed public declarations.
