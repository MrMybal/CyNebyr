---
id: api
title: Public API and assets
description: Locate public headers, runtime entry points, asset contracts and GPU layouts.
section: Reference
parent: overview
kind: api
order: 80
revision: 1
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
VfxInstanceHandle spawn(const VfxSystem& system, const cyskalyr::DVec3& position);
bool destroy(VfxInstanceHandle h);
bool setPosition(VfxInstanceHandle h, const cyskalyr::DVec3& position);
Status setParam(VfxInstanceHandle h, std::string_view name, cyskalyr::Vec4 value);
void setCamera(const VfxCamera& camera);
void tick(cysokl::f32 dt);
```

These are members of `cynebyr::VfxWorld`. `spawn()` copies the system, allocates
runtime state and returns an instance handle; check `valid()` before use.
`destroy()` and `setPosition()` report whether the handle was found. `setParam()`
returns `Status` and updates bound numeric fields. `setCamera()` may change the
floating origin; `tick()` advances simulation and produces GPU frame records.

`stats()` provides world counters; `emitterInfo()` returns LOD, culling and
simulation origin information. `cpuSimulator()` and `cpuFluid()` return pointers
for CPU-backed instances. `gpuFrames()` and `gpuFluidFrames()` provide spans
for the backend. Consume per-frame data before advancing the world again.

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
silently converting the asset. See [migration](doc:frame-units#migration).

## GPU layout contract {#gpu}

| Shared type | Bytes |
| --- | --- |
| `GpuFrameConstants` | 208 |
| `GpuVfxEvent` | 64 |
| `GpuLightParticle` | 32 |
| `GpuTlasInstance` | 64 |
| `GpuFluidGridDesc` | 128 |
| `GpuRenderConstants` | 256 |
| `GpuBindlessTable` | 96 |

Headers under `cynebyr/shared/` define the C++/Slang contract. Preserve alignment,
field order and matrix conventions when writing a backend. Do not copy private
implementation types into a consumer; use the installed public declarations.
