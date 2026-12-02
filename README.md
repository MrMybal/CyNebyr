<table width="100%">
  <tr>
    <td width="300" align="left" valign="top">
      <a href="Documentation/Documentation.html#/en/overview">Manual</a><br>
      <a href="https://github.com/MrMybal/CyNebyr">Repository</a><br><br>
      <sub>README</sub><br>
      <a href="README.md">English</a> · <a href="README.fr.md">Français</a>
    </td>
    <td width="400" align="center" valign="middle">
      <strong>CPU · GPU · Hybrid</strong><br>
      <sub>Particles · Smoke · Fire</sub>
    </td>
    <td width="300" align="right" valign="top">
      <p><sub>Library license</sub><br><a href="LICENSE"><strong>MIT</strong></a></p>
      <p><sub>Version</sub><br><a href="VERSION.md"><strong>2.0.1</strong></a><br><strong>SOURCE DISTRIBUTION</strong></p>
      <sub>Windows · Linux · Android ARM64</sub>
    </td>
  </tr>
</table>

<h1 align="center">CyNebyr</h1>

Cyngine's C++20 VFX library for engine and tools developers. Author one typed
particle graph, run it with deterministic CPU SIMD or compile specialised Slang
shaders, and combine it with 2D/3D smoke and fire. The host engine provides
rendering and optional physics, audio and ECS services.

> **2.0.1 · Source distribution**
>
> The renderer extension requires Cyveyl 2.0.1 or later. Read the
> [version notes and integration limits](VERSION.md) and the
> [issue tracker](https://github.com/MrMybal/CyNebyr/issues).

## What you can build

Create sparks, trails, event-driven secondary emitters and volumetric effects.
`VfxWorld` manages timelines, large-world positions, floating origins, LOD and
budgets. Use the CPU simulator, connect a GPU backend or enable the Cyveyl extension
to draw sprites and volumes. This repository provides a library and examples,
without a standalone graphical editor.

## Features

* **One graph, three targets** — `SimTarget::Gpu` (generated Slang, no GPU interpreter),
  `SimTarget::Cpu` (SoA SIMD: scalar / SSE2 / AVX2 / AVX-512 / NEON / SVE, runtime dispatch,
  bit-exact across levels), `SimTarget::Hybrid` (CPU timeline + GPU simulation + bounded async
  GPU→CPU event readback).
* **36 typed modules**: spawn (rate, bursts, from events), init (sphere, cone, box, mesh surface,
  velocity, lifetime, colour, size, rotation, ribbon), forces (gravity, drag/wind, curl noise,
  vortex, attractor, vector field, fluid coupling), curves/gradients, kill volumes, collisions
  (planes, depth buffer + Hi-Z, `VK_KHR_ray_query`, physics engine), events, renderers (sprites,
  ribbons, meshes + TLAS, light particles for ReSTIR DI, volumes).
* **GraphValidator** (dead writes, cycles, default reads, GPU rules) + **minimal SoA layout**.
* **Deterministic**: stateless PCG32 keyed by `(seed, particleId, tick, stream)`; 1 thread == N
  threads.
* **Zero allocation** in `CpuParticleSim::step()`, `CpuFluidSim::step()`, `VfxWorld::tick()`.
* **Eulerian fluids 2D/3D** (advection, MacCormack, vorticity confinement, Jacobi pressure,
  combustion with blackbody emission), CPU reference == `FluidGrid2D3D.slang`.
* **Interfaces for the ecosystem**: `IVfxPhysicsCollision` (Cyphys), `IVfxEventSink`
  (CyPhonyr / CyOrbe), `IVfxAssetCodec` (CyKive), `IJobSystem` (any scheduler).
* **Cyngine's frame and unit**: +X forward, +Y right, +Z up, left-handed, 1 unit = 1 cm
  ([docs/FrameAndUnits.md](docs/FrameAndUnits.md): unit table, conversion from the former frame).
* **Standalone**: `CyNebyr::Core` is C++20 on top of the Cyngine base libraries only (CySokl,
  CySkalyr): no Vulkan, no Cyveyl / Cyphys / Cyprisme / CyKive. The default build downloads nothing.

---

## Installation

Build the source and install the CMake package. The project includes Windows/MSVC,
portable Ninja and Android ARM64 workflows. Install CMake 3.24+, a C++20 compiler,
**CySokl 0.2+** and **CySkalyr 0.10+** first, both static or both shared. The default
CMake build downloads no dependencies.

The [bilingual manual](Documentation/Documentation.html#/en/overview) uses
**CyDoc 0.2.0**. After cloning or extracting, open `Documentation/Documentation.html`
locally and keep the whole `Documentation/` folder together. GitHub displays HTML
as source; the local reader needs neither Node.js nor a web server.

## Source, build and required libraries

```sh
git clone https://github.com/MrMybal/CyNebyr.git
cd CyNebyr
cmake --preset windows-x64-tests
cmake --build --preset windows-x64-tests
ctest --preset windows-x64-tests
cmake --install build/windows-x64-tests --config Release --prefix build/install
```

Set `CMAKE_PREFIX_PATH`, or `CySokl_DIR` and `CySkalyr_DIR`, to the installed
packages. Otherwise, CMake tries sibling static prefixes
(`../CySokl/build/install`, `../CySkalyr/build/install`, with `-linux` on Linux).

<details>
<summary>Portable builds and GPU options</summary>

With Ninja and a configured compiler, use the `portable-tests` presets.
Android uses `scripts/build_android.py` (API 28 by default; `--shared` for shared
dependencies, `--run-tests` for a connected ADB device).

Slang compilation needs `slangc` (`CYNEBYR_SLANG_DIR`, `SLANG_DIR` or `VULKAN_SDK`).
The `windows-x64-gpu` preset adds GPU parity and measurements. GPU tests need
Vulkan 1.3; `CYNEBYR_VK_LAYER_PATH` selects validation layers and
`CYNEBYR_REQUIRE_VALIDATION_LAYERS=ON` requires them.

| CMake option | Default | Scope |
| --- | --- | --- |
| `CYNEBYR_BUILD_TESTS` | OFF | CPU, graph and fluid suites |
| `CYNEBYR_BUILD_GPU_TESTS` | OFF | Vulkan runner and GPU parity |
| `CYNEBYR_BUILD_MEASUREMENTS` | OFF | Measurement executable |
| `CYNEBYR_BUILD_EXAMPLES` | OFF | Examples |
| `CYNEBYR_TRACE` | OFF | CyInsightLib instrumentation in CyNebyr only |
| `CYNEBYR_ENABLE_CYVEYL` | OFF | Cyveyl 2.0.1+ extension |
| `CYNEBYR_SANITIZE_ADDRESS` | OFF | Sanitizers |

Helpers: `scripts/build.py`, `scripts/validate.py`, `scripts/verify_simd.py`,
`scripts/build_android.py`.

For tracing, see [Debugging with CyInsightLib](Documentation/Documentation.html#/en/tracing).
The host owns the common session. Tracing can reuse its shared runtime or an installed
package; its opt-in GitHub fallback fetches the guide's pinned revision. The default
OFF build needs no CyInsightLib headers, runtime or network access.

</details>

### Consume the installed package

```cmake
find_package(CyNebyr 2.0.1 CONFIG REQUIRED)
target_link_libraries(game PRIVATE CyNebyr::CyNebyr)
```

`CyNebyr_SHADERS_DIR` and `CyNebyr_SLANG_INCLUDE_DIRS` expose installed shader paths.

```cpp
#include <cynebyr/CyNebyr.h>

cynebyr::VfxSystem effect("Sparks");
cynebyr::VfxEmitter emitter;
emitter.target = cynebyr::SimTarget::Cpu;
emitter.add(cynebyr::SpawnRate{500.0f})
       .add(cynebyr::InitCone{})
       .add(cynebyr::InitLifetime{})
       .add(cynebyr::Gravity{});
effect.addEmitter(emitter);

cynebyr::VfxWorld world;
const auto instance = world.spawn(effect, {0.0, 0.0, 0.0});
world.setCamera({{0.0, -500.0, 170.0}, {}});
world.tick(1.0f / 60.0f);
```

This simulates CPU particles; rendering needs a host rendering path. Camera values
are centimetres with +Z up. Read the
[complete quickstart](Documentation/Documentation.html#/en/quickstart) and
[integration limits](Documentation/Documentation.html#/en/integration).

---

## License

CyNebyr uses the [MIT License](LICENSE), copyright © 2026 MrMybal CyberAlien.

| Library · source | License · terms | Use / scope |
| --- | --- | --- |
| [CySokl](https://github.com/MrMybal/CySokl) | [MIT](https://github.com/MrMybal/CySokl/blob/main/LICENSE) | Required base types, hashing, CPU detection |
| [CySkalyr](https://github.com/MrMybal/CySkalyr) | [MIT](https://github.com/MrMybal/CySkalyr/blob/main/LICENSE) | Required mathematics |
| [Cyveyl](https://github.com/MrMybal/Cyveyl) | [MIT](https://github.com/MrMybal/Cyveyl/blob/main/LICENSE) | Optional renderer extension; retain its dependency notices |
| [volk](https://github.com/zeux/volk) | [MIT](third_party/licenses/volk.LICENSE.md) | Vendored optional Vulkan runner |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | [Apache-2.0 OR MIT](third_party/licenses/vulkan-headers.LICENSE.md) | Vendored optional Vulkan headers |
| [Slang](https://github.com/shader-slang/slang) | [Apache-2.0 WITH LLVM-exception](https://github.com/shader-slang/slang/blob/master/LICENSE) | Optional external shader compiler; retain bundled third-party notices |
| [CyDoc 0.2.0](https://github.com/MrMybal/CyDoc/tree/v0.2.0) | [MIT](Documentation/DocData/licenses/CyDoc.LICENSE.txt) | Documentation reader and generation |
| [CyInsightLib](https://github.com/MrMybal/CyInsightLib) (private) | [MIT](https://github.com/MrMybal/CyInsightLib/blob/fc67532b4e4d4a848820e537b594ccb003ef3895/LICENSE) | Optional shared tracing runtime; `CYNEBYR_TRACE=ON` |
| [marked](https://github.com/markedjs/marked), [Prism](https://github.com/PrismJS/prism), [esbuild](https://github.com/evanw/esbuild) | MIT | Documentation generation only; see installed package notices |

Preserve complete dependency notices.
[third_party/manifest.json](third_party/manifest.json) records vendored versions
and files; this table is an index of terms and scope.

## References and links

- [English manual](Documentation/Documentation.html#/en/overview) · [French manual](Documentation/Documentation.html#/fr/overview)
- [Version notes and limits](VERSION.md)
- [Source repository](https://github.com/MrMybal/CyNebyr) · [Issue tracker](https://github.com/MrMybal/CyNebyr/issues)
- [Technical architecture](docs/Architecture.md) · [Consumer integration](docs/ConsumerHandoff.md)

<details>
<summary><strong>AI Usage</strong></summary>

- [Reader and page index](Documentation/DocAI.md) — generated manual navigation.
- [Consumer integration](docs/ConsumerHandoff.md) — build with the library and connect services.
- [Graph and compiler](docs/GraphAndSlangCodegen.md) — modules, shaders and assets.

</details>
