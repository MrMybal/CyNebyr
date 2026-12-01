// CyNebyr shader units: Cyngine's frame and unit (+X forward, +Y right, +Z up, left-handed, 1 = 1 cm),
// see docs/FrameAndUnits.md. Every dimensioned constant of the shader library is written here.
#pragma once

// One metre in world units.
static const float CYN_UNITS_PER_METRE = 100.0;
// Cyngine's up axis.
static const float3 CYN_WORLD_UP = float3(0.0, 0.0, 1.0);
// Size of a particle that no InitSize module sets (== cynebyr::kDefaultParticleSize): 1 m.
static const float CYN_DEFAULT_PARTICLE_SIZE = 1.0 * CYN_UNITS_PER_METRE;
// Below this speed a velocity-aligned sprite faces the camera (1e-4 m/s).
static const float CYN_SPRITE_MIN_ALIGN_SPEED = 1e-4 * CYN_UNITS_PER_METRE;
// Added to |grad |vorticity|| (1/(length.time)) before normalising it: 1e-5 per metre.
static const float CYN_FLUID_VORTICITY_EPSILON = 1e-5 / CYN_UNITS_PER_METRE;
// Smallest ray-march step of the volume renderer: 1 mm.
static const float CYN_VOLUME_MIN_STEP = 1e-3 * CYN_UNITS_PER_METRE;
