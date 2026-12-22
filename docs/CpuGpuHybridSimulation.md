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
  The level is chosen at runtime from CySokl's detection (`cysokl::cpuInfo`): the best level under
  `cysokl::activeCpuBackend()`, so `CYSOKL_MAX_CPU_BACKEND=<tier>` (or `cysokl::setMaxCpuBackend`)
  caps CyNebyr like every other Cyngine library; `CYNEBYR_SIMD=<level>` still forces one level
  (`scripts/verify_simd.py`). The origin-shift and bounds kernels stay CyNebyr's: on the Quest 3
  (NEON) they are faster than CySkalyr's `translatePoints` / `boundsOfPoints` (0.63 against 0.83 and
  0.40 against 0.50 ns per particle on 10^6 particles), and equal on x86.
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
`maxEventsPerFrame` strongest impacts (e.g. 16–32 per frame for CyPhonyr). The Cyveyl extension does all of it
and gives the events to `VfxWorld::postEvents()`: the next `tick()` delivers them to `VfxWorldConfig::events`,
before those of the CPU emitters, at most `VfxWorldConfig::maxPostedEvents` between two ticks.

## LWC, floating origin, LOD

* Instances are placed with `cyskalyr::DVec3` (double, cm). LocalSpace particles stay relative to their
  instance; WorldSpace particles live relative to a floating origin.
* The places the modules hold (vortex centre, attractor, vector field bounds, kill box, collision plane)
  are relative to the effect for a LocalSpace emitter and absolute for a WorldSpace one: they are brought to
  the current origin at every step, on the CPU (f64) and in the generated shaders
  (`GpuFrameConstants::worldToSim`). Fluid grids and bound velocity fields are around the effect for both
  (`systemToSim`).
* `setRotation()` and `setScale()` turn and enlarge an instance around its position (`VfxPlacement`). Particles
  always live in the axes of the world, in centimetres: nothing changes for who draws them. Births are placed
  when they happen. For a LocalSpace emitter the update modules work on a copy brought back to the axes and units of
  the effect, whose speed changes are then placed, and the living particles follow each turn (`turn`). Gravity and
  wind are directions of the world; a scale also applies to them, so that the effect keeps its shape and its pace.
* Each instance has its own origin, moved by `spawn()` and `setPosition()` when the instance is farther
  than `rebaseDistance` (204800 cm = 2048 m) from it; no camera is needed (dedicated server) and the
  particles are the same whatever is looked at. The origin is snapped to a 6400 cm (64 m) grid
  (`cyskalyr::snapOrigin`): origins are whole centimetres, so the f32 shift between two of them is exact.
  With `VfxWorldConfig::originPerInstance = false` a single origin follows the camera instead
  (`setCamera()`, `rebaseOrigin()`): precise near the camera only.
  Read `simulationOrigin()` to place particles, not `floatingOrigin()`.
* LOD: 4 levels by distance (spawn-rate multipliers), collisions disabled beyond
  `disableCollisionDistance`, 3D fluids paused beyond `disableFluid3DDistance`, culling by distance
  or frustum with `Pause`, `TickLowRate` or `Kill`; global CPU / GPU particle budgets.
