# Fluids, smoke and fire (2D / 3D)

`FluidGridDesc` describes a grid attached to a system (system / emitter local space):
`dimX == 1` → 2D in the vertical Y-Z plane (128²–512²), otherwise 3D (32³–128³); lengths in cm, buoyancy
along `-gravityDir` (default +Z). Fields are cell-centred and collocated,
stored as `float4` cells: velocity (xyz), scalars (density, temperature above ambient, fuel,
divergence), pressure, auxiliary (curl, |curl|).

## Solver (CpuFluidSim == FluidGrid2D3D.slang, same kernels, same order)

| # | Kernel | Notes |
|---|---|---|
| 1 | `csFluidInject` | sources: density / fuel rates, velocity and temperature blends (linear falloff) |
| 2 | `csFluidAdvectVelocity`, `csFluidAdvectScalars` | semi-Lagrangian back-trace, trilinear clamped sampling; optional MacCormack-style correction with min/max limiter |
| 3 | `csFluidCombustion` | fuel burns above the ignition temperature: heat release, smoke, gas expansion source; buoyancy `β(T−T₀) − αρ`; rational dissipation `1/(1+k·dt)`; CFL speed clamp |
| 4 | `csFluidCurl` | vorticity vector and magnitude |
| 5 | `csFluidVorticity` | confinement force `ε·h·(N × ω)` |
| 6 | `csFluidDivergence` | central differences, solid walls, minus the expansion source |
| 7 | `csFluidJacobiEven` / `csFluidJacobiOdd` | ping-pong Jacobi, warm start, Neumann boundaries. On a collocated grid the Poisson operator consistent with the central divergence/gradient is the **wide Laplacian** (±2 cells, 4h²) — this is what makes the projection actually remove the measured divergence |
| 8 | `csFluidProject` | `v −= ∇p`, solid walls |

The solver is deterministic for any thread count and allocation-free per step. Stability over
500 frames (3D 32×48×32 and 2D 128²) is part of the regression suite; projection reduces the
divergence by ~3 orders of magnitude (0.93 → 0.001 s⁻¹ in the 3D fire test).

## Coupling

* fluid → particles: `SampleFluidVelocity` (`v += (u_fluid(p) − v)·clamp(k·dt)`) on CPU through
  `IVfxVelocityField` (implemented by `CpuFluidSim`, bound automatically by `VfxWorld`) and on the
  GPU through the `gFluidVelocity` buffer (`cynSampleFluidVelocity`, identical formula).
* rendering: `VolumeRaymarch.slang` (`csVolumeRaymarch`) marches the scalar field in
  camera-relative space, Beer–Lambert extinction, single scattering towards a directional light with
  a short shadow march, ambient term, and **blackbody emission** of the temperature
  (Tanner Helland fit, `800 K + 1200 K × T`, radiance ∝ T⁴); `blackbodyRGB()` / `fireEmission()`
  are the CPU equivalents. Opaque occlusion comes from the reversed-Z scene depth.

## GPU parity

`GpuParityRegression` runs `FluidGrid2D3D.slang` on the GPU and the CPU solver side by side:
relative L2 error ≈ 5·10⁻⁶ on velocity, density and temperature after 60 (3D) / 120 (2D) steps.
