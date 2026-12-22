# VFX graph model and Graph → Slang compiler

## Modules

A `VfxEmitter` owns an ordered `VfxModuleGraph`. Modules are typed structs (`std::variant`) grouped
in six stages, executed in stage order (authoring order is kept inside a stage):

| Stage | Modules |
|---|---|
| Spawn | `SpawnRate`, `SpawnBurst`, `SpawnFromEvents` (GPU→GPU / CPU event routing) |
| Init | `InitSphere`, `InitCone`, `InitBox`, `InitMeshSurface` (area-weighted), `InitVelocity`, `InitLifetime`, `InitColor`, `InitSize`, `InitRotation`, `InitRibbon` |
| Update | `Gravity`, `Drag` (+ wind), `CurlNoise3D` (analytic, divergence-free), `Vortex`, `PointAttractor`, `VectorField` (3D grid), `SampleFluidVelocity` (fluid → particle coupling), `UpdateRotation`, `CurveSizeOverLife`, `GradientColorOverLife`, `KillBox` |
| Collision | `PlaneCollision`, `DepthCollision` (depth buffer + G-buffer normals + Hi-Z), `RayQueryCollision` (`VK_KHR_ray_query`), `PhysicsCollision` (`IVfxPhysicsCollision` on CPU) |
| Event | `EmitEventOnSpawn`, `EmitEventOnDeath`, `EmitEventOnCollision` (per-type per-frame budgets) |
| Render | `BindSprite`, `BindRibbon`, `BindMesh` (+ TLAS export), `BindLight` (ReSTIR DI list), `BindVolume` |

Each module declares the attributes it reads and writes (`kReads` / `kWrites`) and exposes its
fields through static reflection (`visitFields`). Reflection drives serialisation (`.cynebyr`),
gameplay parameter bindings (`VfxSystem::bindParam` / `setParam`), GPU parameter packing and
the code generator — there is no hand-written per-module glue elsewhere.

## GraphValidator

`validateEmitter()` / `validateSystem()` produce diagnostics with stable codes, e.g.
`dead-write` (an Init write fully overwritten before any read), `default-read` (an attribute read
but never written), `unused-attribute`, `event-cycle` (SpawnFromEvents cycles across emitters),
`unknown-event-source`, `missing-parent-event`, `event-target-mismatch`, `gpu-event-filter`,
`unknown-fluid`, `curve-keys`, `lifetime`, `axis-not-unit`, `blend`, `bad-binding`, `capacity`, `size-limit` …
`VfxLimits` holds the largest sizes of an effect (particles, fluid / vector field cells, events, ribbon
segments, lights): `loadVfxSystem()` refuses a file above them, `VfxWorld::spawn()` refuses any effect
with an error. The defaults are generous; a game sets its own (`VfxWorldConfig::limits`).
It also computes the **minimal SoA `AttributeLayout`**: mandatory streams (Position, Velocity,
Age, Lifetime, ParticleId) plus only the attributes some module writes — an emitter without
rotation or ribbons never allocates `Rotation` / `RibbonId` streams.

## SlangCodegen

`SlangCodegen::generate()` emits one `.slang` file per emitter:

1. `#define CYN_USE_*` feature switches (aux buffer, events, events-in, fluid, depth, ray query,
   mesh, lights, render) and `CYN_BINDLESS` (binding model), then `#include` of the library.
2. `static const uint CYN_STREAM_*` — the minimal layout.
3. `struct Particle` with only the present attributes + generated `cynLoadParticle` /
   `cynStoreParticle`.
4. `cynInitParticle()` — Init modules inlined in order, PCG32 streams `moduleIndex * 8 + k`.
5. `cynUpdateParticle()` — floating-origin shift, age, Update modules, integration, collisions,
   death test, KillBox.
6. Entry points `csBeginFrame`, `csUpdate`, `csPrepareSpawn`, `csSpawn`, `csEndFrame`, plus per
   renderer `vsSprite`/`fsSprite`, `csRibbonClear`/`csRibbonScatter`/`csRibbonBuild` and
   `vsRibbon`/`fsRibbon`, `vsMesh`/`fsMesh`/`csExportTlasInstances`, `csExportLights`.

There is no interpreter and no per-module branching on the GPU: only the modules of that emitter
are compiled in. Module **values** live in `gParams` (float4 slots described by `ParamLayout`, packed
by `packParams`): editing a value, a curve key value or a gameplay parameter is a buffer upload.
The **topology** (module list, curve key counts, mesh / vector-field sizes, layout) is summarised by
`computeTopologyHash()`; a change regenerates and recompiles the shader (slangc here, libslang /
`ShaderSystem` hot reload inside Cyveyl).

### Binding models

| Model | Use | Resources |
|---|---|---|
| `DescriptorSets` (default) | VulkanRunner, custom engines | descriptor set 0, bindings `CYN_BINDING_*` (0–23) |
| `CyveylBindless` | `CyNebyr::CyveylExtension` | Cyveyl global bindless heap (set 0) + 96-byte `GpuBindlessTable` push constants (`CYN_TABLE_*`) |

The shader library uses the same resource names in both models: in bindless mode they are
wrapper structs with `__subscript` accessors over `RWByteAddressBuffer` (frame constants become
`Load<GpuFrameConstants>(0)`), and atomics go through `CYN_ATOMIC_*`.

### Example (excerpt of a generated update kernel)

```hlsl
    // Gravity#8
    {
        p.velocity = cynAccelerate(p.velocity, cynP(22u).xyz, dt);
    }
    // CurlNoise3D#10
    {
        float sdt = cynP(25u).x * dt;
        float3 sc = cynP(27u).xyz * time;
        float fq = cynP(26u).x;
        float3 q = float3(p.position.x * fq + sc.x, p.position.y * fq + sc.y, p.position.z * fq + sc.z);
        float3 cv = cynCurl(q);
        p.velocity = float3(p.velocity.x + cv.x * sdt, p.velocity.y + cv.y * sdt, p.velocity.z + cv.z * sdt);
    }
```

`examples/SlangCodegenInspector.cpp` prints the layout, parameter slots, bindings and entry points
of any `.cynebyr` asset and compiles every entry point when slangc is available.

## The `.cynebyr` format

Binary, little endian: `"CYNB" | u32 version | u32 flags | u64 FNV-1a(payload) | payload`.
The payload is a tree of tagged records `(u64 nameHash, u8 type, u32 size, bytes)`; module types
are stored by name, fields by name hash, unknown records are skipped (forward compatible).
`IVfxAssetCodec` lets CyKive provide another backend.
