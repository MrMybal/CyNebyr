# CyNebyr — Validation

Reference machine: Windows 10 x64, MSVC 19.44 (VS 2022), CMake 3.31, 24 logical cores
(AVX-512 capable CPU), NVIDIA GeForce RTX 3090 (Vulkan 1.4 driver), slangc 2026.19,
`VK_LAYER_KHRONOS_validation` (synchronization validation enabled).

All targets build with `/W4 /permissive-` and **zero warnings**.

## Suites (CTest)

| Suite | Jalon | Content | Result |
|---|---|---|---|
| `cynebyr_contracts` | 0 | C++ ↔ Slang layouts, PCG32 golden values, attribute layouts, curves / curl noise, module reflection, spawn timeline, gameplay parameters, `.cynebyr` round-trip (byte-stable, corruption / version checks), job system, allocator, SIMD dispatch | 14 cases, PASS |
| `cynebyr_cpu_sim_simd` | 1 | SSE2 / AVX2 / AVX-512 **bit-exact** vs scalar (streams + events), vectorised curl noise bit-exact with `noise::curl` (10 007 particles, negative / large coordinates, tails), 1 thread == 8 threads, **0 allocation** in `step()` and `VfxWorld::tick()`, event budgets, physics hook (no penetration), SpawnFromEvents, **floating origin at 1.25·10⁸ km** (0.32 mm), LOD / culling / budgets, ribbons, hot reload, readback ring | 13 cases, PASS |
| `cynebyr_slang_codegen` | 2 | validator diagnostics, minimal layouts, deterministic generation, topology hash vs hot-reload values, complex graphs (events in, ribbons, mesh / TLAS / lights, aux, ray query, fluids), **58 generated entry points compiled to SPIR-V**, Slang side of the layout contract | 6 cases, PASS |
| `cynebyr_fluid_sim` | 3 | 3D 32×48×32 and 2D 128² fire over 500 frames (no NaN / Inf, bounded speed), projection residual (0.93 → 0.001 s⁻¹ in 3D, 25.5 → 0.20 on a random field), vorticity confinement, combustion, MacCormack, determinism, 0 allocation, fluid → particle coupling through `VfxWorld` | 7 cases, PASS |
| `cynebyr_gpu_parity` | 4 | Vulkan 1.3 headless, layout contract executed on the GPU, **CPU SIMD == GPU Slang** (4983 / 4983 ids, 100 % within 1 mm, median 5.8·10⁻⁷ m, death events identical every frame, hot reload on both paths), **GPU→GPU events** (300 / 300 embers), GPU→CPU readback ring, light export, **fluid parity** (rel. L2 ≈ 5·10⁻⁶), **0 validation errors, 0 validation warnings** | 6 cases, PASS |
| `cynebyr_cyveyl_integration` | 5 | real Cyveyl 1.0.0 headless renderer (device owned by Cyveyl) + `CyveylVfxExtension`, 45 RasterPure frames: **GPU sparks alive 4249 == CPU reference 4249**, GPU→GPU firework (300 embers), GPU smoke / fire grid + volume ray-march, 3 sprite emitters drawn into the HDR target, LDR frame captured, **0 Cyveyl validation errors, 0 warnings** | 1 case, PASS |

Build-time shader validation (`CyNebyrShaderValidation`): the whole library (`LibraryValidation.slang`,
compute + vertex + fragment), `VolumeRaymarch` and the 10 fluid kernels are compiled to SPIR-V in
**both binding models** (descriptor sets and Cyveyl bindless). Vertex / fragment entry points used
with Cyveyl are compiled with `CYN_STORAGE_READONLY=1` (read-only heap, no
`vertexPipelineStoresAndAtomics` requirement).

Configurations validated on the reference machine:

| Build | Suites | Result |
|---|---|---|
| `windows-x64-tests` (default options, extension OFF) | 4 | 100 % |
| `windows-x64-gpu` (VulkanRunner, validation layers required) | 5 | 100 % |
| `windows-x64-cyveyl` (`CYNEBYR_ENABLE_CYVEYL=ON`) | 5 | 100 % |
| `android-arm64` (NDK 27.2, clang, `-Wall -Wextra -Wpedantic`) | build of `CyNebyr::Core` incl. NEON + SVE kernels | 0 warning |

Install: `cmake --install build/windows-x64-tests --prefix build/install` installs `CyNebyrCore`,
headers, `share/CyNebyr/shaders` and the CMake package; a fresh consumer project
(`find_package(CyNebyr CONFIG REQUIRED)`, `CyNebyr::CyNebyr`) configures with
`CyNebyr_SHADERS_DIR = <prefix>/share/CyNebyr/shaders`, builds, generates Slang and simulates
(`scripts/validate.py`). The Cyveyl-enabled install (`build/install-cyveyl`) additionally exports
`CyNebyr::CyveylExtension` and `find_dependency(Cyveyl)`.

`scripts/verify_simd.py`: every forced level passes; SSE2 / AVX2 / AVX-512 bit-exact with scalar
(NEON / SVE compiled for Android ARM64, not executable on this x64 host).

## Reproduce

```bash
python scripts/validate.py                                                # CPU / codegen / fluids + install + consumer
python scripts/validate.py --gpu --slang-dir <slang> --vk-layer-path <dir> # + GPU parity (validation layers required)
python scripts/validate.py --cyveyl                                       # + Cyveyl integration
python scripts/verify_simd.py
```

## Measurements

Produced by `cynebyr_measurements` (`CYNEBYR_BUILD_MEASUREMENTS=ON`, Release, validation layers off).

### CPU SIMD — 50k particles (sparks graph: 8 forces / curves + plane collision + events)

| SIMD level | threads | alive | ms / step |
|---|---|---|---|
| scalar | 1 | 50286 | 9.14 |
| scalar | 24 | 50286 | 1.30 |
| sse2 | 1 | 50286 | 4.81 |
| sse2 | 24 | 50286 | 1.00 |
| avx2 | 1 | 50286 | 1.07 |
| avx2 | 24 | 50286 | 0.41 |
| avx512 | 1 | 50286 | 0.97 |
| avx512 | 24 | 50286 | 0.39 |

Reading: the analytic curl noise (3 gradient-noise evaluations = 24 PCG lattice hashes per particle)
dominates this graph. It is vectorised (`CurlOps` in `src/simd/SimdGeneric.h`: floor, 32-bit integer
multiply / xor / variable shifts) and stays **bit-exact** with `noise::curl` on every level. Before
vectorisation every level ran at ≈ 7.5 ms (1 thread); AVX-512 is now ×7.7 faster. SSE2 gains less
because it has no 32-bit `mullo`, no variable shifts and no `floor` (exact emulations). Curves and
gradients remain scalar.

### CPU reference fluid — 64³ smoke + fire (30 Jacobi iterations)

| threads | ms / step |
|---|---|
| 1 | 70.2 |
| 24 | 10.6 |

### GPU — NVIDIA GeForce RTX 3090, generated Slang kernels, Vulkan timestamps

| workload | alive / cells | GPU ms / frame |
|---|---|---|
| 1M-capacity sparks (8 forces, curl noise, plane collision, events) | 1 004 577 | 4.24 |
| 64³ smoke + fire grid (30 Jacobi iterations) | 262 144 | 0.39 |
