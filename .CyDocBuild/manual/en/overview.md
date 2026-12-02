---
id: overview
title: CyNebyr
description: Build particle effects, smoke and fire with one graph and CPU, GPU or hybrid execution.
section: Manual
order: 0
revision: 2
---

## Start here {#start}

CyNebyr 2.0.1 is Cyngine's C++20 VFX library. Engine and tools developers author a
`VfxSystem` containing emitters and optional fluid grids. The same typed module graph
can run through the CPU SIMD simulator or compile to specialised Slang shaders.
The host supplies rendering and any physics, audio or ECS integration.

1. [Build and install the library](doc:installation).
2. [Create a CPU effect](doc:quickstart).
3. [Choose an execution target](doc:simulation).
4. [Integrate a renderer or engine service](doc:integration).

## Choose your components {#components}

| CMake target | Purpose | Requirements |
| --- | --- | --- |
| `CyNebyr::Core` | Graphs, compiler, CPU particles and fluids, runtime, asset codec | C++20, CySokl 0.2+, CySkalyr 0.10+ |
| `CyNebyr::GpuShaders` | Slang library and shader include paths | Core |
| `CyNebyr::CyNebyr` | Core and GpuShaders together | Core dependencies |
| `CyNebyr::VulkanRunner` | Optional headless GPU runner | Vulkan 1.3, bundled volk and Vulkan-Headers |
| `CyNebyr::CyveylExtension` | Optional Cyveyl renderer extension | Cyveyl 2.0.1+ and its dependencies |

The default CMake configure step performs no downloads. `Core` has no Vulkan or Cyveyl
dependency. GPU and hybrid targets require a backend to consume the frame records;
calling `VfxWorld::tick()` alone does not submit GPU work.

Optional [CyInsightLib tracing](doc:tracing) measures CyNebyr in the host application's
shared session without instrumenting dependencies.

## Conventions and limits {#conventions}

Cyngine uses +X forward, +Y right, +Z up, a left-handed frame, centimetres, seconds
and radians. Public vectors and scalar types come from CySkalyr and CySokl.
Read [frame and units](doc:frame-units) before importing an existing effect.

The Cyveyl extension renders sprites and volumes. Ribbon and mesh drawing, external
light-list ingestion, TLAS integration and production depth collision need host
renderer work; [integration](doc:integration#renderer) describes those boundaries.
See [troubleshooting](doc:troubleshooting) for common setup failures.

## License {#license}

CyNebyr is MIT licensed, copyright © 2026 MrMybal CyberAlien. Reader and component
terms are described in [licenses](doc:licenses). The reader is generated with
CyDoc 0.2.0; Node.js is needed only to generate it, not to read it.
