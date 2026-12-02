---
id: frame-units
title: Frame, units and asset migration
description: Apply Cyngine coordinates, centimetres, radians and version 2 asset conventions.
section: Reference
parent: overview
order: 60
revision: 1
---

## Coordinate contract {#frame}

CyNebyr uses +X forward, +Y right and +Z up in a left-handed frame. One unit is
one centimetre. Times use seconds and angles use radians, including
`InitCone::halfAngle`. Vectors are CySkalyr types; matrices use column vectors,
column-major storage and `clip = M * v`. No conversion is needed at the boundary
with other Cyngine libraries following these conventions.

| Quantity | Unit or convention |
| --- | --- |
| Position, radius, size, grid cell size, LOD distance | cm |
| Velocity | cm/s |
| Acceleration | cm/s²; gravity defaults to `(0, 0, -981)` |
| Angles, angular velocity | rad, rad/s |
| Frequency and extinction per length | cm⁻¹ |
| Temperature, colours, ratios, fuel and density concentrations | Keep their model-specific values |

`cyskalyr::DVec3` stores absolute large-world positions. Particle streams remain
single precision relative to their instance or floating origin. See
[simulation](doc:simulation#lwc) for rebasing.

## Convert an older scene {#migration}

CyNebyr 1.x used +X right, +Y up, −Z forward in metres. Convert its positions,
displacements, velocities and accelerations as follows:

```text
new (x, y, z) = (-old z, old x, old y) * 100
```

Directions change frame without scaling. Inverse lengths such as noise frequency
scale by 0.01. Times, ratios and photometric intensities retain their values.
Convert degree-based cone angles to radians and rename `angleDegrees` to
`halfAngle`. Vortex strength changes sign to preserve the old physical rotation.
The handedness change also requires attention to cross products and triangle
winding; Cyngine front faces are clockwise.

For a 2D fluid grid, use `dimX == 1` in Y-Z instead of the former `dimZ == 1`.
Do not silently reinterpret binary assets: format version 1 is rejected with
`VersionMismatch`. Re-export the scene using the current frame and format version 2.

## Shared GPU matrices {#matrices}

`GpuFrameConstants::viewProj`, `GpuRenderConstants::viewProj` and `prevViewProj`,
and `GpuVolumeRenderDesc::invViewProj` contain four float4 columns, matching
`cyskalyr::Mat4`. Shaders apply them through `cynTransformColumns`.
`GpuTlasInstance::transform` remains Vulkan's row-major 3×4 layout.
