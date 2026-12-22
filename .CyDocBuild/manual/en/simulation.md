---
id: simulation
title: CPU, GPU and hybrid simulation
description: Choose an execution path, manage floating origins and route bounded events.
section: Reference
parent: overview
order: 40
revision: 3
---

## Choose the target {#targets}

`SimTarget::Cpu` runs particles in `VfxWorld` using `CpuParticleSim`.
`SimTarget::Gpu` and `SimTarget::Hybrid` use CPU timelines, LWC, LOD and budgets,
and produce GPU frame records. A GPU backend executes their simulation.
Hybrid effects can feed bounded asynchronous GPU events back to CPU services.

The CPU simulator uses aligned SoA streams, runtime SIMD dispatch and an injected
`IJobSystem`. It allocates storage during initialisation; `step()` and
`VfxWorld::tick()` avoid heap allocations. Randomness is keyed by seed, particle
ID, tick and stream, so scheduling does not change the random values.

## Frame order {#frame}

1. Shift world-space particles when the origin of the effect changes; turn and scale
   local ones when the effect was turned or scaled.
2. Advance age, apply update modules, integrate velocity, resolve collisions and
   determine deaths.
3. Emit bounded collision/death events and compact the living particles.
4. Spawn timeline and event particles, apply initialisation modules and emit
   spawn events.

Both paths clamp timeline spawns to free capacity and receive particle IDs from
the same CPU timeline. Use a fixed timestep and identical graph values when
comparing runs. CPU SIMD levels preserve the scalar operation order; GPU floating
point parity is tolerance-based rather than a universal bitwise guarantee.

## Select SIMD {#simd}

Supported implementations are scalar, SSE2, AVX2, AVX-512, NEON and SVE, subject to
architecture and compiler support. Automatic selection respects CySokl's active
backend and `CYSOKL_MAX_CPU_BACKEND`. `CYNEBYR_SIMD` can force an available level;
`scripts/verify_simd.py` exercises supported levels. Avoid global fast-math and
native-architecture flags when building a portable deterministic application.

## Place effects in a large world {#lwc}

Instances and the camera use `cyskalyr::DVec3` in centimetres. Local-space particles
remain relative to their instance. World-space particles remain relative to a
double-precision floating origin that each instance has and that follows it: it moves
when the effect is farther than `VfxWorldConfig::rebaseDistance` (204800 cm by
default); `rebaseSnap` defaults to 6400 cm. Read it with `simulationOrigin()`.
`VfxWorldConfig::originPerInstance = false` gives one origin for all, moved by
`setCamera()`. Places held by the modules of a world-space emitter are positions in
the world. Supply the camera before each tick, for LOD and culling.

Emitters expose four LOD levels with spawn-rate multipliers, collision and fluid
distance limits, and distance/frustum culling. Choose `Pause`, `TickLowRate` or
`Kill` according to the effect. Global CPU and GPU particle budgets live in
`VfxWorldConfig`. If an effect disappears, inspect `emitterInfo()` and the budgets.

## Events and threading {#events}

Inject `IVfxEventSink` through `VfxWorldConfig::events`. `VfxEvent` carries type,
emitter and particle IDs, tick, simulation-space position, absolute world position,
velocity, impact information and instance/system identifiers. Event modules limit
their per-frame output. `SpawnFromEvents` links child emitters to a source emitter;
GPU-to-GPU routing avoids a CPU readback.

The Cyveyl extension reads the events of Hybrid emitters back and gives them to
`VfxWorld::postEvents()`: the next `tick()` delivers them, a few frames late. In your own
backend, do the same or configure `EventReadbackRing`, submit completed backend
copies, then drain the ring into the sink. With N slots, delivery is N−1 frames
later; the budget retains the strongest impacts. The host manages GPU copies and
synchronisation.

Drive each world or simulator from one thread. Sink callbacks run on the calling
thread, once every effect has stepped; they may spawn, destroy or move effects.
With `VfxWorldConfig::jobs`, effects are stepped in parallel. Physics sweeps can run
on workers and must handle disjoint spans safely without allocating. An injected job
system's `parallelFor()` must block until the range is complete. See [integration](doc:integration#services).
