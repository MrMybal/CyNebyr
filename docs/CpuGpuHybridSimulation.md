# CPU SIMD, GPU and Hybrid simulation

## Frame order (identical on CPU and GPU)

1. floating-origin shift (`originShift`, WorldSpace emitters)
2. update: `age += dt`, Update modules in stage order, `p += v * dt`, Collision modules,
   death (`age >= lifetime` or KillBox)
3. events: collisions, deaths (budgets per type), compaction
4. spawn: timeline spawns `[spawnBaseId, +n)`, then event spawns, Init modules, OnSpawn events

Timeline spawns are clamped to the free slots identically on both paths (`min(spawnCount, free)`),
and particle ids are assigned from the CPU timeline, so particles are comparable by id.

## CPU SIMD simulator (`CpuParticleSim`)

* SoA streams, 64-byte aligned, capacity padded to 16; scratch arrays (flags, collision data,
  physics queries) and event buffers are allocated in `initialize()`; **`step()` never allocates**.
* Update runs in chunks on an injectable `IJobSystem` (`ThreadPoolJobSystem` provided); events and
  compaction run serially in index order → **1 thread == N threads, bit for bit**.
* SIMD kernels: gravity, drag, integration, vortex, attractor, **curl noise** (lattice PCG hashes
  with 32-bit integer SIMD), plane collision, death flags, floating-origin shift, bounds. One ISA-agnostic template (`src/simd/SimdGeneric.h`) instantiated
  per translation unit: `Scalar.cpp`, `Sse2.cpp`, `Avx2.cpp` (`/arch:AVX2`, `-mavx2`),
  `Avx512.cpp` (`/arch:AVX512`, F/DQ/BW/VL), `Neon.cpp`, `Sve.cpp` (`-march=armv8.2-a+sve`, VLA).
  The level is chosen at runtime (`CPUID`/`XGETBV`, `HWCAP_SVE`) — `CYNEBYR_SIMD=<level>` forces one.
  Every level performs the same IEEE operations in the same order as the scalar reference (no FMA,
  no rcp/rsqrt approximations, masked selects instead of branches) → **bit-exact with scalar**.
* `IVfxPhysicsCollision` (future Cyphys): batched segment sweeps per chunk, in simulation space with
  the absolute LWC origin of that space, thread-safe and allocation-free by contract.
  `SimpleShapeCollision` (spheres / half-spaces in world space) is the reference implementation.
* `IVfxEventSink` (future CyPhonyr / CyOrbe): batched `VfxEvent`s (type, ids, tick, position,
  velocity, impact speed, normal, absolute `worldPosition`, instance, system id).
* `CpuRibbonBuilder`: groups by `RibbonId`, orders by `ParticleId`, keeps the youngest
  `maxSegments` points, emits camera-facing triangle strips (same parametrisation as the GPU).

## GPU runtime (`ParticleRuntime.slang`)

* Freelist (dead-list stack) + alive-list ping-pong compaction, `InterlockedAdd` counters.
* `csBeginFrame` writes the update dispatch arguments; `csPrepareSpawn` grants timeline spawns and
  GPU→GPU event spawns against the freelist and writes the spawn dispatch arguments; `csEndFrame`
  writes `VkDrawIndirectCommand` (6 vertices × alive instances) and the post-frame dispatch.
* Events: per-type budget counters, one event buffer (`GpuVfxEvent`, 64 B). A child emitter with
  `SpawnFromEvents` binds its parent's event buffer + counters (**GPU→GPU**, no CPU round-trip).
* Light particles (`BindLight`) → `GpuLightParticle` list (ReSTIR DI); mesh particles →
  `VkAccelerationStructureInstanceKHR`-compatible records (`GpuTlasInstance`).

## Hybrid (`SimTarget::Hybrid`)

CPU: timelines, bursts, LWC / floating origin, LOD, budgets (`VfxWorld`). GPU: simulation.
GPU → CPU: the backend copies each frame's event buffer into one of N host-visible slots;
`EventReadbackRing::drain()` delivers a slot `N-1` frames later (no stall) and keeps only the
`maxEventsPerFrame` strongest impacts (e.g. 16–32 per frame for CyPhonyr).

## LWC, floating origin, LOD

* Instances are placed with `WorldPos` (double). LocalSpace particles stay relative to their
  instance; WorldSpace particles live relative to the world floating origin.
* `VfxWorld::setCamera()` rebases the origin when the camera is farther than `rebaseDistance`
  (2048 m); the origin is snapped to a power-of-two grid (64 m) so the float shift is exact.
  Measured: 0.3 mm error at 1.25·10⁸ km from the absolute origin (camera nearby).
* LOD: 4 levels by distance (spawn-rate multipliers), collisions disabled beyond
  `disableCollisionDistance`, 3D fluids paused beyond `disableFluid3DDistance`, culling by distance
  or frustum with `Pause`, `TickLowRate` or `Kill`; global CPU / GPU particle budgets.
