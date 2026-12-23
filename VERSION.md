# CyNebyr Version History

[Français](VERSION.fr.md)

## Distribution and integration limits

CyNebyr is distributed as a source library. The version number does not establish a
separate Alpha/Beta/Stable designation. The current issue list is maintained in the
[project tracker](https://github.com/MrMybal/CyNebyr/issues); these notes do not contain
a bug-by-bug inventory.

- The Cyveyl extension renders sprites, ribbons, meshes and volumes. Consumption of exported light
  lists/TLAS records and previous-frame depth/Hi-Z integration need host work. Sprites are not lit,
  mesh particles have no shadow nor motion vectors, and stereo frames show no effect.
- GPU and hybrid emitters need a GPU backend; `VfxWorld::tick()` alone does not submit GPU work.
- `.cynebyr` format 1 is rejected; re-export old scenes using format 2, centimetres and +Z up.
- The bilingual local manual uses CyDoc 0.2.0; this is the reader/tooling version, not CyNebyr's.
- Native dependencies must match the target architecture and static/shared flavour.

## Unreleased

- **Size limits (B1)**: `VfxLimits` sets the largest particles, events per frame, fluid cells, fluid
  iterations, vector field cells, ribbon segments and lights of an effect. `loadVfxSystem(path, out,
  codec, limits)` refuses a file above them; `VfxWorldConfig::limits` and
  `SlangCodegenOptions::limits` set them for a world and the code generator. New: `checkLimits`,
  `VfxWorld::config`, `FluidGridDesc::validGrid`, `AttributeLayout::kMaxCapacity` / `streamWords`,
  and an optional `VfxLimits` argument on `validateEmitter` / `validateSystem`.
- **Behaviour (B1)**: `VfxWorld::spawn` validates the effect and returns an invalid handle when
  `validateSystem` reports an error; its new optional `Status*` says why. Such effects used to
  spawn. `FluidGridDesc::cellCount` and `eventBufferCapacity` stop at 0xFFFFFFFF instead of
  wrapping.
- **Events (B2)**: `VfxWorld::tick` delivers the events of an effect once every effect has stepped,
  no longer in the middle of the simulation, in the same order. `IVfxEventSink::onVfxEvents` may
  spawn, destroy or move effects: a new one starts at the next tick, a destroyed one delivers
  nothing more, `tick` itself is ignored.
- **Sub-emitters (B3)**: the events of a parent are converted to the simulation space of the child
  (`CpuStepContext::parentToSim`, `GpuFrameConstants::parentToSim`). World sparks of a Local rocket
  used to appear at the world's origin, and the reverse.
- **GPU contract (B3)**: `GpuFrameConstants` grows from 208 to 224 bytes: shaders generated and
  compiled by an earlier version must be generated again (the caches of the library do it by
  themselves).
- **Sub-emitters (B4)**: a child reads the events of its parent only when the parent stepped since.
  A paused, killed or slowed parent (`CullBehavior`) made its children be born again at every tick,
  on the CPU and on the GPU (`GpuFrameConstants::eventSpawnParams.y` is then 0).
- Module values changed in game (`setParam()`, or a field written through `VfxWorld::system()`) now
  reach the GPU: the Cyveyl extension compares the values with the last ones sent and copies them on
  the GPU timeline, without touching the frames in flight. Same for the sources, the settings and
  the volume rendering values of a fluid, on the GPU and on the CPU (the world never called
  `CpuFluidSim::setDesc()`). The size of a grid still cannot change while it plays. New:
  `CyveylVfxExtensionStats::valueUploads`, a `const` overload of `VfxWorld::system()`. (B5)
- Identical effects launched at the same moment are all drawn by the Cyveyl extension: shaders and
  pipelines are now shared by every effect that runs the same source, instead of being registered
  again (which destroyed those of the previous effect). Shader files are named by a hash of the
  source. (B6)
- On the GPU (Cyveyl extension), the parent of a `SpawnFromEvents` emitter and the fluid of
  `SampleFluidVelocity` are looked up at every step: a child declared before its parent, or one
  whose parent or fluid was paused when the effect appeared, no longer stays without events or wind.
  (B7)
- The Cyveyl extension releases the GPU memory of an effect once it is destroyed (after the frames
  in flight); it used to keep everything until `onUnregister()`. An effect that cannot be created
  frees what it had allocated, is skipped until it is destroyed, and no longer stops the effects
  after it nor the frame: `recordPasses()` succeeds, see `stats().failedEffects`, `lastError()` and
  `retryFailedEffects()`. An effect destroyed between the tick and the frame is ignored. (B8)
- GPU effects run once per tick, whatever the frame rate: a frame without a tick no longer steps
  them again, several ticks between two frames are all run in order (the first ones, with their
  spawns and origin moves, were lost), and the steps of a frame that was given up
  (`onFrameDiscarded()`) are run by the next one. New: `VfxWorld::queueGpuFrames()`,
  `consumeGpuFrames()`, `tickCount()`, `VfxWorldConfig::maxQueuedGpuTicks` (8),
  `GpuEmitterFrame::worldTick` and `simOrigin`, `GpuFluidFrame::worldTick`,
  `EmitterRuntimeInfo::active`, `VfxWorldStats::droppedGpuFrames`. Without `queueGpuFrames(true)`,
  which the Cyveyl extension asks for, `gpuFrames()` still holds the last tick only. (B9)
- Drawing no longer depends on a step having run in the same frame, and the lights and TLAS
  instances exported to Cyveyl follow the camera at every frame. (B9)
- `VfxWorld::simulationOrigin()` and `EmitterRuntimeInfo::simOrigin` give the origin the particles
  are relative to now: between a rebase and the next step they used to return the new origin, too
  early. (B9)
- Ray query collisions (`RayQueryCollision` on the GPU) bounce on the real normal of the triangle
  they meet, and on the nearest one: particles used to go back where they came from, sometimes from
  a hidden triangle. Contact position as on the CPU: the sphere is put on the surface along that
  normal. Generated shaders have to be compiled again (done by the extension). (B10)
- The name of an emitter no longer reaches the command line of slangc, the file names of the shader
  caches nor the generated source: a name read from an effect file could run a command, write
  outside the cache or break the shader. `compileWithSlangc` starts the compiler without a shell
  (arguments are passed as they are) and puts its output in place in one step, so that two processes
  can share a cache. Cached shaders are named by a hash of their source and of the shader library
  (new `shaderLibraryDigest`), identical emitters with different names share them; old cache files
  are no longer read and can be deleted. (B11)
- The places held by the modules of a World emitter (vortex, attractor, vector field, kill box,
  collision plane) stay where they are when the floating origin moves, on the CPU and in the
  generated shaders; they are positions in the world, as they already were until the first move of
  the origin. A World emitter can also sample the fluids of its effect: the grid is around the
  effect whatever the space of the emitter (the `fluid-local-space` warning is gone).
  `GpuFrameConstants` grows to 256 bytes (`worldToSim`, `systemToSim`), new
  `CpuStepContext::systemToSim`; `IVfxVelocityField::sampleVelocity` receives a position relative to
  the effect (unchanged for Local emitters). Generated shaders have to be compiled again. (B12)
- Every effect instance has its own floating origin, that follows it (`spawn`, `setPosition`): far
  from the absolute origin the World emitters are precise without any camera, on a server for
  instance, and their particles are the same whatever is looked at. **Behaviour change:**
  `setCamera` and `rebaseOrigin` no longer move particles, `floatingOrigin()` is no longer what they
  are relative to (read `simulationOrigin()`, as before), and `VfxWorldStats::rebases` counts the
  moves of the instances' origins. `VfxWorldConfig::originPerInstance = false` gives the single
  origin that follows the camera back. (B13)
- The clocks of the emitters and of the fluids no longer drift: the spawn rate was wrong after three
  hours, and an emitter stopped after six days. From 1024 s on they run in f64
  (`EmitterSpawnState::preciseTime`, `advanceClock`); before that, results are unchanged to the last
  bit. (B14)
- `VfxWorld::tick()` shares the effects between the threads of `VfxWorldConfig::jobs`: 400 effects
  of 500 particles, 3.6 ms per tick whatever the threads before, now 2.6 ms with 2, 0.8 ms with 8,
  0.5 ms with 24. Same results to the last bit, and events still delivered in order on the calling
  thread. `IVfxPhysicsCollision::sweepParticles` may be called by several effects at the same time
  (it already was by the parts of a large emitter). New `CpuFluidSim::setJobSystem`. (O1)
- Starting an effect no longer copies it whole nor allocates its simulators (O2).
  `VectorField3D::data` and `InitMeshSurface::triangles` are now a `SharedArray<Vec3>`
  (`cynebyr/core/SharedArray.h`): same use as a `std::vector`, shared by the copies until one of
  them is changed. `VfxWorld` keeps the simulators of destroyed effects for the next ones, up to
  `VfxWorldConfig::spareSimulatorBytes` (64 MB; 0 to keep none). The event buffer holds at most one
  event of each kind per particle. Spawn + destroy: 100 000 particles 1 190 -> 3.4 us, 20 000
  particles 239 -> 3.4 us; copy of a 64^3 vector field 370 -> 0.1 us. Same results, bit for bit.
  API: code that takes these two fields as a `std::vector` must take a `SharedArray` or a
  `std::span`.
- Cyveyl extension: an effect starts without a hitch (O3). The buffers of finished effects serve the
  next ones (up to `CyveylVfxExtensionConfig::spareBufferBytes`, 256 MB; 0 to keep none), their
  first contents are written by the frame itself instead of ~17 blocking uploads, what an effect
  does not use has no buffer, and meshes and vector fields are one buffer for all the effects that
  have the same. `CyveylVfxExtension::prepare(system, instances)`, to call while loading, compiles
  the shaders and sets the memory aside. First frame of an effect (validation layer on): 100 000
  particles 2.7 -> 0.16 ms, 64^3 vector field 5.3 -> 0.14 ms, smoke and fire 3.9 -> 0.5 ms; a 64^3
  field also cost 3 ms at every frame, now 0.13 ms. New statistics `createdBuffers` and
  `spareBytes`; `packParams()` without the large arrays.
- `VfxWorld::isFinished(handle)`: nothing more can be born and nothing is left of the effect,
  neither particles nor smoke (A1). `setAutoDestroy(handle, true)`, or `VfxWorldConfig::autoDestroy`
  for all, removes it at the end of the tick that finishes it, after its last events. On the GPU,
  without reading anything back: once the last particles that may exist have lived their time. A
  looping effect ends when its rates are set to 0; an effect paused by its distance is not finished.
  New in `VfxEmitter.h`: `spawnTimelineOver()`, `longestLifetime()`.
- An effect can be turned and scaled (A2): `VfxWorld::setRotation(handle, quaternion)`,
  `setScale(handle, factor)`, `instancePlacement(handle)`; the new `VfxPlacement` is in
  `cynebyr/core/Placement.h`. It is the same effect seen turned and larger, at the same pace:
  births, speeds, sizes, forces, places of the modules, fluid grids, drawn smoke, culling radius.
  Gravity and wind keep their direction in the world. The particles of a Local emitter turn with it;
  those of a World one are born turned and scaled, then stay as they are. The CPU and the GPU do the
  same. An effect that is not placed gives exactly the same particles as before. For the backends:
  `GpuFrameConstants` grows to 304 bytes (`rotation`, `turn`, `eventTurn`, the `w` of `originShift`,
  `emitterOrigin` and `parentToSim`, flags `CYN_FRAME_FLAG_PLACED`, `_PLACED_MODULES`, `_TURNED`,
  `_EVENTS_TURNED`): the shaders are generated again. `GpuVolumeRenderDesc` is in the axes and units
  of the effect. New `CpuStepContext::placement`, `change`, `parentChange`,
  `CpuFluidSim::setRotation()`, `CpuParticleSim::defaultSize()`; `packFluidGridDesc()` and
  `GpuFluidSimulation::recordStep()` take the rotation.
- The shots of a burst are counted by a division, no longer one by one (B15): an endless burst with
  a tiny interval froze `tick()`. The shortest interval is 0.1 ms (`kMinBurstInterval`); the
  validator warns below it. Also held: the particles asked for by an event (`countPerEvent` of
  several billions froze the CPU, and gave nothing on the GPU), and counts beyond 32 bits. The
  numbers of particles of the other effects do not change.
- A step that spans several loops of an emitter fires the bursts of all of them, no longer of the
  first and the last one only (B16): 10 particles per loop of 0.1 s gave 60 particles in 3 s at a
  step of 0.5 s, and gives 300 at any step. Seen with `CullBehavior::TickLowRate` and after long
  frames. A loop lasts 0.1 ms at the least.
- `PhysicsCollision` on the GPU (depth buffer) considers surfaces solid for 50 cm behind what is
  seen, as `DepthCollision` does by default, no longer for 0.5 cm, and stops the particles at their
  `radius` (B17). The GPU code of the emitters that have one of these modules changes. Without
  effect in Cyveyl until it provides its depth buffer.
- `CullBehavior::Kill` kills the particles of the GPU emitters too (B18): they came back frozen when
  the effect was in reach again. The first step after it carries the order (`CYN_FRAME_FLAG_CLEAR`,
  read by the generated shaders, which are to be generated again); a backend has nothing to do. An
  effect stepped at a low rate (`TickLowRate`) is drawn at every frame, since B9.
- A burst that does not come again is no longer lost when its time comes while nothing can be born
  (B19): CPU budget reached, effect at a level of detail whose `spawnRateScale` is 0. It waits, for
  as long as its particles would have lived, and so does the effect before `isFinished()`; the
  bursts that come again go on with their rhythm. So do the bursts of the GPU steps given up because
  nobody ran them (`maxQueuedGpuTicks`), which come with the next step
  (`GpuEmitterFrame::onceSpawned`). A burst made smaller by the distance or the budget keeps one
  particle at the least.
- The room kept for the GPU steps depends on the living effects (B20). It grew at every effect made,
  even when others were destroyed: 4.5 MB were copied at each creation after 20 000 of them.
- Every setting has to be a finite number (B21): the validator refuses the others ("not-finite") in
  the modules, the emitters, the fluids and the parameters, hence `VfxWorld::spawn()` does. An
  infinite spawn rate was accepted and gave an effect without particles, or 4 billion of them asked
  for. Only the distances of the levels of detail and `boundsRadius` may be infinite ("never").
  `setParam()` and `setModuleField()` refuse such a value and change nothing. The bounds of a vector
  field must have a size. The samples of a field and the triangles of a mesh are not checked.
- `VfxInstanceHandle::value` and `VfxEvent::instance` have 64 bits instead of 32 (B22), of which 32
  count the effects made in the same place: the handle of a destroyed effect became valid again for
  another one after 4096 of them, a few minutes of gunfire. API change for the code that copies the
  value in 32 bits; `VfxEvent` keeps its size (its `reserved` field is gone).
- The sizes of a playing effect are those it had at `spawn()` (B23), whatever the game writes in
  `VfxWorld::system()` since: `capacity`, `maxPerFrame` of the events, `maxSpawnsPerFrame`,
  dimensions of a fluid; and `maxLights`, `ribbonCount` and `maxSegments` once its shader is
  generated. Less is taken into account for the last five, more is not. They were read again at each
  step while the buffers kept their first size: a larger `capacity` made the particles disappear in
  Cyveyl, more events went past their buffer, and more spawns from events gave the same id to
  several particles, on the CPU too. For a backend: allocate from `frame.w` and `emitter.w` of the
  first `GpuFrameConstants`, and `dims` of the first `GpuFluidGridDesc`, which do not change. The
  other settings of a fluid whose dimensions are changed are now followed.
- `EventReadbackRing::drain()` delivers the frames that wait in their order (B24): when two were
  ready, the newest could come first.
- After a bounce on a `PlaneCollision`, the way of a particle is still followed from where it was
  before the step (B25), for `IVfxPhysicsCollision` on the CPU and for `RayQueryCollision` on the
  GPU. It was worked out from the speed after the bounce, hence from under the plane: 108 particles
  of 500 went through a wall standing on the ground. `cynRayQueryCollide()` takes this position
  instead of the duration of the step, and the generated code of the emitters that have a
  `RayQueryCollision` changes.
- `saveVfxSystem()` writes another file next to the asset, then puts it in its place (B26): an
  error, a full disk or a crash leaves the former effect whole, and what reads the file meanwhile
  gets the old effect or the new one, never a part. A write error that only shows when the file is
  closed is reported. On Windows the call is refused, after a few tries, if a program keeps the
  former file open. `loadVfxSystem()` closes the file before it decodes it.
- `compileWithSlangc()` no longer deletes the former output before it starts the compiler (B11): of
  two games that share a shader cache, one could lose the shader it had just compiled, and then the
  effect. The same shader compiled again is left in place. If a program keeps the output open while
  another shader is to replace it, on Windows, the call reports an error; it used to succeed with
  the former shader.
- The drawing in Cyveyl is complete (A3). `BindSprite::blend` and `BindRibbon::blend`: additive as
  before (`kBlendAdditive`, the default) or opaque smoke (`kBlendAlpha`), sorted back to front on the
  GPU. Ribbons are drawn, in one piece over the particles that died before older ones, and so are the
  mesh particles, opaque, lit by the sun of the scene. `CyveylVfxExtension::setMaterial()` gives the
  texture of a `materialId`, `setMesh()` the triangles of a `meshId`; new `BindMesh::materialId`. The
  events of the Hybrid emitters reach `VfxWorldConfig::events` a few frames later, as those of a CPU
  emitter; for a step, at most `maxEventsPerStep`, the strongest impacts. New: `VfxWorld::postEvents()`,
  `VfxWorldConfig::maxPostedEvents`, `VfxWorldStats::droppedEvents`,
  `CyveylVfxExtensionConfig::renderRibbons`, `renderMeshes`, `maxEventsPerStep` and `depthFormat`,
  statistics `ribbonDraws`, `meshDraws`, `sortedEmitters`, `readEvents`, `droppedEvents`, validator
  error `blend`.
- **Behaviour changes (A3)**: the sprites are hidden by the surfaces in front of them, and fade near
  them (`softness`), in Cyveyl; they were seen through walls. The effects are drawn from the farthest
  to the nearest, no longer in the order they were made. Nothing is drawn in stereo frames, whose
  two-layer images the extension has never handled. The existing `BindRibbon` and `BindMesh` appear; `renderRibbons` and
  `renderMeshes` turn them off.
- The Cyveyl extension requires Cyveyl 2.7 (Cyprisme 0.9, CySkalyr 0.12.1, CySokl 0.4), whose layouts changed (A3):
  an extension built against an earlier one must be rebuilt.
- File format (A3): unchanged version. The new fields are saved by name: the former files give the
  look they had, and an earlier CyNebyr reads the new files without these fields. The generated
  shaders change (done again by the extension). `GpuRenderConstants` keeps its size, its `params` and
  `reserved` fields have a use; new `CYN_TABLE_SORT_*`, `CYN_RENDER_FLAG_*`.

## 2.0.2 — CySokl 0.3.1, CySkalyr 0.12, Cyveyl 2.3 and CyInsightLib 0.1.1

- **Dependencies**: CySokl 0.3.1 and CySkalyr 0.12 (`find_package` / `find_dependency`; 2.0.1
  required 0.2 and 0.10). No change to CyNebyr's API or results: every simulated observable keeps its bits.
- The Cyveyl extension requires Cyveyl 2.3 (Cyprisme 0.8): 2.3.0 changed the layout of `Renderer`,
  `GpuScene` and `TextureManager`, and its package accepts only 2.3.x requests. An extension built
  against an earlier Cyveyl must be rebuilt.
- Optional tracing pins CyInsightLib 0.1.1 (tag `v0.1.1`, now a public repository) and requires
  0.1.1 from an installed package.
- Optional `CYNEBYR_TRACE` instrumentation through the application's common shared CyInsightLib
  runtime: world/CPU/fluid/compiler/asset/GPU recording scopes, counters and failure logs.
- Bundled examples and test executables can capture to `CYNEBYR_TRACE_FILE`; libraries do not
  own sessions or files. The OFF build has no CyInsightLib dependency. Dependencies are not instrumented.
- English/French tracing guide in the CyDoc 0.2.0 manual.
- CPU level: CyNebyr chooses its SIMD level under `cysokl::activeCpuBackend()`, so
  `CYSOKL_MAX_CPU_BACKEND` (or `cysokl::setMaxCpuBackend`) caps it like every other Cyngine
  library; `CYNEBYR_SIMD=<level>` still forces one level.
- Complete English/French local manual (`Documentation/Documentation.html`), CyDoc 0.2.0.
- `tests/data/fingerprints.txt` changes only on the generated Slang sources, whose header names
  the version.

## 2.0.1 — Cyveyl 2.0.1

- The Cyveyl extension requires Cyveyl 2.0.1 (`find_package` / `find_dependency(Cyveyl 2.0.1)`): its
  `GpuScene` / `RtScene` changed layout, an extension built against 2.0.0 must be rebuilt.
- No other change: same API, same results (only the version written at the top of the generated Slang
  changes).

## 2.0.0 — CyNebyr on CySokl / CySkalyr, in Cyngine's frame and unit

- **Dependencies**: CySokl 0.2 and CySkalyr 0.10 (installed packages, static or shared, the same
  flavour); the Cyveyl extension needs Cyveyl 2.0.1 (Cyprisme 0.5): 2.0.1 changed the layout of GpuScene / RtScene, so an extension built against 2.0.0 must be rebuilt.
- **Types**: the public API takes CySokl's and CySkalyr's types, written out (`cysokl::u32`,
  `cyskalyr::Vec3`, `cyskalyr::Vec4`, `cyskalyr::DVec3` for large-world positions, `cyskalyr::Aabb`,
  `cyskalyr::Plane`, `cyskalyr::Frustum`). CyNebyr's own `Vec2/3/4`, `WorldPos`, `Aabb`, `Plane`,
  `Frustum`, scalar helpers and its C++ copy of PCG32 / FNV-1a are gone (`cyskalyr::pcgHash`,
  `cyskalyr::unitFloat`, `cysokl::fnv1a64`, `cysokl::Pcg32` give the same bits).
- **Frame and unit**: +X forward, +Y right, +Z up, left-handed, 1 unit = 1 cm, radians
  ([docs/FrameAndUnits.md](docs/FrameAndUnits.md)): every default, shader constant and test.
  `InitCone::angleDegrees` becomes `InitCone::halfAngle` (radians). A 2D fluid grid is `dimX == 1`
  (Y-Z plane). Vortex follows Cyngine's rotation sense. `VfxCamera::frustum` has no `enabled` flag:
  the default frustum contains everything.
- **Determinism**: elementary functions are CySkalyr's, so MSVC, GCC, Clang and Android ARM64 give the
  same bits on every observable (`cynebyr_fingerprints`, `tests/data/fingerprints.txt`).
- **Formats**: `.cynebyr` format version 2; version 1 files are refused with a message. GPU matrices
  in the shared structures are stored by columns.
- **Tests**: `cynebyr_dependency_link`, `cynebyr_frame_unit_invariance` (same trajectories as 1.x,
  converted), `cynebyr_fingerprints`; `scripts/build_android.py --shared --run-tests`.
- **Fixes**: GCC compiles the tests; the GPU tests' SPIR-V cache follows the shader library.

## 1.0.0 — First complete release (Jalons 0 → 5)

- **Jalon 0** — project foundation: CMake package (`find_package(CyNebyr CONFIG)`), C++20 core types,
  PCG32 stateless PRNG, runtime CPU feature detection, job system, frame allocator, dual-language
  C++ / Slang GPU contract headers, typed module graph with static reflection, spawn timeline,
  gameplay parameters, standalone `.cynebyr` binary format (`IVfxAssetCodec`).
- **Jalon 1** — CPU SIMD simulator (scalar / SSE2 / AVX2 / AVX-512 / NEON / SVE, bit-exact,
  runtime dispatch), zero allocation per step, determinism 1 == N threads, events
  (`IVfxEventSink`), physics collisions (`IVfxPhysicsCollision`), CPU ribbons, `VfxWorld` with LWC,
  floating origin, LOD, culling and budgets, bounded GPU → CPU event readback ring.
- **Jalon 2** — `GraphValidator` (minimal SoA layout, dead code, cycles, GPU rules), `SlangCodegen`
  (one specialised compute shader per emitter, hot-reloadable parameters, topology hash), the
  `CyNebyr::GpuShaders` Slang library, real SPIR-V compilation of every generated entry point.
- **Jalon 3** — Eulerian 2D / 3D smoke and fire (CPU reference + `FluidGrid2D3D.slang`): MacCormack,
  vorticity confinement, consistent wide-stencil Jacobi projection, combustion, blackbody emission,
  fluid → particle coupling, volumetric ray-march.
- **Jalon 4** — `CyNebyr::VulkanRunner` (headless Vulkan 1.3, vendored volk): CPU == GPU parity,
  GPU → GPU events, GPU → CPU readback, fluid parity, 0 Vulkan validation errors (sync validation on).
- **Jalon 5** — `CyNebyr::CyveylExtension` (bindless binding model, RenderGraph passes, sprites,
  volumes, light / TLAS export), measurements, scripts, examples, consumer handoff.
