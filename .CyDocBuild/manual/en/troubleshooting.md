---
id: troubleshooting
title: Troubleshooting
description: Resolve missing packages, invisible effects, shader failures and incompatible assets.
section: Manual
parent: overview
order: 90
revision: 1
---

## CMake cannot find dependencies {#packages}

Confirm that CySokl and CySkalyr were installed for the target platform. Add both
install prefixes to `CMAKE_PREFIX_PATH`, or supply their `*_DIR` package directories.
Check that versions meet 0.2 and 0.10 respectively and that both libraries use
the same static/shared flavour. Reconfigure after correcting the paths; CMake
should print the selected versions and dependency types.

If the Cyveyl extension is enabled, also provide Cyveyl 2.0.1+ and its dependencies.
A core-only application can leave the extension disabled.

## The simulation runs but nothing is visible {#invisible}

Check `world.stats()` and `world.emitterInfo()`. A zero live count can come from
spawn settings, capacity, lifetime, culling or particle budgets. Set a nearby
camera in centimetres and inspect the graph diagnostics. Confirm that the timestep
is positive and the emitter is not past its non-looping duration.

A positive CPU count confirms simulation, not rendering. Add renderer modules
and consume the data in a host renderer. For GPU and hybrid emitters, execute
the GPU frame records through the backend after ticking the world. Check the
renderer resources and pass order described in [integration](doc:integration).

## Slang or Vulkan setup fails {#gpu}

Set a real compiler installation with `CYNEBYR_SLANG_DIR`, `SLANG_DIR` or
`VULKAN_SDK`. Pass the installed shader and shared include directories to shader
compilation. Confirm that the chosen binding model matches the backend.

For GPU tests, use a Vulkan 1.3-capable driver. If validation layers are required,
point `CYNEBYR_VK_LAYER_PATH` to the directory containing
`VkLayer_khronos_validation.json`. Cyveyl's ShaderSystem needs its own compiler
path. Resolve the first compiler or Vulkan diagnostic before retrying.

## The effect has the wrong scale or orientation {#units}

Use centimetres and +Z up. Supply angles in radians. A source scene in metres
needs length, velocity, acceleration and inverse-length conversions; renaming an
axis alone is insufficient. Review [frame and units](doc:frame-units#migration).

## An older asset will not load {#assets}

`VersionMismatch` for format 1 is intentional. Re-export the scene with the
current frame, units and binary format 2. If the integrity check fails, verify
the file bytes and encoding backend. Do not patch the version number in a binary
file or ignore a failed status.

## Events arrive later than expected {#events}

GPU-to-CPU events use a bounded ring with N−1 frames of latency. Verify the backend
copy and completion order, ring draining and per-type budgets. The retained set
may omit weaker impacts when over budget. CPU callbacks run on the calling thread;
physics sweeps may run on workers. See [events and threading](doc:simulation#events).

For an unresolved issue, provide a minimal graph, dependency versions, platform,
chosen target and the relevant diagnostic in the
[project issue tracker](https://github.com/MrMybal/CyNebyr/issues).
