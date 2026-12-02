---
id: fluids
title: Smoke, fire and fluid grids
description: Configure 2D and 3D fluid simulation, couple particles and render volumes.
section: Reference
parent: simulation
order: 50
revision: 1
---

## Configure a grid {#grid}

Add a `FluidGridDesc` to a system with `VfxSystem::addFluid()`. Give it a unique
name for `SampleFluidVelocity` and `BindVolume` to reference. Set dimensions, cell
size, origin, simulation target and sources. Lengths use centimetres. A 2D grid
has `dimX == 1` and occupies the vertical Y-Z plane; other grids are 3D.

Fields are cell-centred float4 arrays: velocity, scalar quantities (density,
temperature above ambient, fuel and divergence), pressure and auxiliary curl data.
Buoyancy acts opposite `gravityDir`, upward along +Z with the defaults.
`examples/FluidSmokeAndFireSim.cpp` shows a complete CPU setup.

## Solver sequence {#solver}

The CPU solver and `FluidGrid2D3D.slang` use the same sequence:

1. Inject density, fuel, temperature and velocity from sources.
2. Advect velocity and scalars with clamped trilinear sampling and optional
   MacCormack correction with a limiter.
3. Burn fuel, release heat and smoke, apply expansion, buoyancy and dissipation,
   and clamp speed for the CFL limit.
4. Compute curl and apply vorticity confinement.
5. Compute divergence, solve pressure by even/odd Jacobi iterations, then project
   velocity and enforce solid boundaries.

The collocated-grid pressure operator uses the wide Laplacian consistent with
the central divergence and gradient. Initialise buffers before stepping. CPU
steps are allocation-free and deterministic across worker counts.

## Couple particles and volumes {#coupling}

`SampleFluidVelocity` blends particle velocity toward the sampled fluid velocity.
`VfxWorld` automatically binds CPU fluid fields through `IVfxVelocityField`; the
GPU shader samples `gFluidVelocity`. Match the referenced name and simulation
space to the grid. The coupling coefficient is clamped through its timestep factor.

`VolumeRaymarch.slang` integrates density using Beer–Lambert extinction, a
directional light, a short shadow march, ambient illumination and blackbody fire
emission. Scene reversed-Z depth limits the opaque occlusion. The host must
provide the depth/HDR resources and schedule the pass. On CPU, `blackbodyRGB()`
and `fireEmission()` supply the corresponding colour and emission functions.

## Control cost {#cost}

Grid cost grows with cell count and pressure iterations. Start with a small grid,
increase resolution only when the effect requires it, and use emitter/world LOD
settings for distant effects. A 2D grid can represent vertical smoke at much lower
cost than a full 3D volume. For rendering boundaries, see
[Cyveyl integration](doc:integration#renderer).
