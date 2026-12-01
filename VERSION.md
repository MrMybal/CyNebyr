# CyNebyr Version History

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
