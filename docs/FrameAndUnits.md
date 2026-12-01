# Frame and units

CyNebyr works in Cyngine's frame and unit, CySkalyr's convention: **+X forward, +Y right, +Z up,
left-handed, 1 unit = 1 cm**, seconds, radians (the public `InitCone::angleDegrees` stays in degrees
until phase 3 of the port). Every library of Cyngine uses the same, so nothing converts at their
boundaries. Matrices are CySkalyr's: column vectors, stored by columns, `clip = M * v`.

## From the former frame

Until migration phase 2, CyNebyr used Cyveyl's former frame (OpenXR's: +X right, +Y up, -Z forward,
right-handed) in metres. A scene written in that frame maps to the new one by

```text
new (x, y, z) = (-old z, old x, old y) * 100        (positions, displacements, velocities, accelerations)
```

a change of handedness (determinant -1): `cross` of two converted vectors is minus the converted
`cross`. Where an orientation is arbitrary, the new formulas keep the same physical result:

| Where | Formula now | Why |
|---|---|---|
| `InitSphere` direction, `InitBox` / `InitVelocity` random offsets | each random draw keeps its former axis: sphere direction `(-u, sq cos phi, sq sin phi)`, box and velocity `r = (-r2, r0, r1)` | same particles (the distributions are the same anyway) |
| `InitCone` basis | helper `+Z` (or `+Y` when the axis is vertical), `t = cross(axis, helper)`, `b = cross(t, axis)` | the same particles leave in the same physical directions |
| Ribbon side vector (CPU and GPU) | `side = cross(toCamera, tangent)` | same vertices; their triangles are now clockwise from the front, Cyngine's rule |
| Mesh particle basis (`cynParticleBasis`) | forward = velocity on local **+Z** (the asset's up), helper `+Z` / `+Y`, columns `(-b2, t2, f)` | an asset converted to the new frame keeps its physical orientation |
| Curl noise | evaluated in a fixed noise space `n = A(p * frequency + scroll * time)`, `A(v) = (v.y, v.z, -v.x)`, result mapped back `(-c.z, c.x, c.y)` | same field, same particles (the noise lattice keeps its orientation) |
| `Vortex` | `v += cross(axis, r) * strength` (unchanged) | the sense of a rotation is a convention: Cyngine's is left-handed. A converted scene negates `strength` |
| `InitMeshSurface` | normal `cross(b - a, c - a)` (unchanged), point `a + (c - a) r1 + (b - a) r2` (r1 and r2 swapped) | Cyngine's front faces are clockwise; triangles from a right-handed source are reversed when converted |
| Fluid vorticity confinement | unchanged | two cross products: invariant under any orthogonal change of frame |

A 2D fluid grid is now **`dimX == 1`, in the Y-Z plane** (vertical, facing a camera that looks
along +X): the image of the former 2D plane (x, y). Before, a 2D grid was `dimZ == 1`.

## Units

The factor is applied to the value in the former unit. Dimensionless quantities, times, angles,
colours, temperatures (K above ambient), smoke density / fuel (abstract concentrations, not mass
densities) and photometric intensities keep their value.

| Dimension | Factor | Fields |
|---|---|---|
| length | x100 | `InitSphere::center, radius`; `InitCone::apex`; `InitBox::center, extents`; `InitMeshSurface::triangles`; `InitSize::min, max` (particle size); `Vortex::center`; `PointAttractor::position, radius, epsilon`; `VectorField3D::boundsMin, boundsMax`; `KillBox::boxMin, boxMax`; `PlaneCollision::offset, radius`; `DepthCollision::thickness`; `RayQueryCollision::radius`; `PhysicsCollision::radius`; `BindSprite::softness`; the default particle size (`kDefaultParticleSize`, 1 m = 100); `FluidGridDesc::cellSize, origin`; `FluidSource::position, radius`; `EmitterLodSettings::distances, maxDistance, disableCollisionDistance, disableFluid3DDistance`; `VfxEmitter::boundsRadius`; `VfxWorldConfig::rebaseDistance` (2048 m = 204800), `rebaseSnap` (64 m = 6400); `SimpleShapeCollision::Sphere::radius`, `HalfSpace::offset`; `VfxCollisionQuery::radius`; `WorldPos` |
| velocity | x100 | `InitCone::speedMin, speedMax`; `InitSphere::radialSpeedMin, radialSpeedMax`; `InitMeshSurface::normalSpeed`; `InitVelocity::velocity, randomness`; `Drag::wind`; `EmitEventOnCollision::minImpactSpeed`; `FluidSource::velocity`; `FluidGridDesc::maxVelocity` |
| acceleration | x100 | `Gravity::acceleration` (981 cm/s^2); `CurlNoise3D::strength`; `PointAttractor::strength`; `VectorField::strength` (the field holds unit-free directions); `FluidGridDesc::densityWeight, temperatureLift` (per unit of density / temperature) |
| 1 / length | x0.01 | `CurlNoise3D::frequency`; `BindVolume::extinction`, `BindVolume::emissionScale` (per unit length of ray); `BindMesh::scale` (mesh scale per cm of particle size: 1 -> 0.01, the mesh keeps its size when the particle size is 100 cm) |
| 1 / time, ratios, angles, times | x1 | `Drag::coefficient`; `Vortex::strength, pull` (sign: see above); `SampleFluidVelocity::strength`; `InitRotation` (rad, rad/s); `SpawnFromEvents::velocityInherit`; `BindLight::radiusScale`; `BindRibbon::width` (a fraction of the particle size, which is a length); fluid dissipations, rates, `vorticity` (multiplied by the cell size inside), `expansion`, combustion |
| direction (unit) | frame only | `InitCone::axis`; `Vortex::axis`; `PlaneCollision::normal`; `SimpleShapeCollision::HalfSpace::normal`, `VfxCollisionHit::normal`; `FluidGridDesc::gravityDir` (0, 0, -1); `CurlNoise3D::scroll` (noise cells per second, world axes) |
| photometric | x1 | `BindLight::intensity` (as Cyveyl: point lights keep their units) |

Defaults follow: `Gravity` (0, 0, -981), `InitCone::axis` / `Vortex::axis` / `PlaneCollision::normal`
(0, 0, 1), `CurlNoise3D::scroll` (0, 0, 0.25), every default length x100.

Internal constants with a dimension: the epsilon that normalises the gradient of |vorticity|
(1/(length.time)) 1e-5 -> 1e-7; the smallest volume ray-march step (length) 1e-3 -> 0.1; the speed
under which a velocity-aligned sprite faces the camera 1e-4 -> 1e-2. The shader side gathers them
in `shaders/cynebyr/Units.slang`; the C++ side has no other dimensioned constant than its defaults
(and `cyskalyr::kCmPerMeter` where a conversion is needed).

## Matrices in the shared structures

`GpuFrameConstants::viewProj`, `GpuRenderConstants::viewProj / prevViewProj` and
`GpuVolumeRenderDesc::invViewProj` hold four **columns** (`float4[4]`, 64 bytes as before, a copy of
a `cyskalyr::Mat4`); shaders read them with `cynTransformColumns`. `GpuTlasInstance::transform` stays
row-major 3x4: it is Vulkan's `VkTransformMatrixKHR`.
