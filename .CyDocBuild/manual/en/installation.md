---
id: installation
title: Build and installation
description: Configure CMake, select optional backends and consume the installed package.
section: Manual
parent: overview
order: 10
revision: 2
---

## Requirements {#requirements}

Use CMake 3.24 or later and a C++20 compiler such as MSVC 2022, GCC or Clang.
Install CySokl 0.2 or later and CySkalyr 0.10 or later first. Both dependencies must
use the same static/shared flavour. CyNebyrCore itself is built as a static library.
Use matching compiler, architecture and build configuration for native dependencies.

Clone `https://github.com/MrMybal/CyNebyr.git`. Set `CMAKE_PREFIX_PATH` to the
dependency install prefixes, or set `CySokl_DIR` and `CySkalyr_DIR` to the directories
containing their package configuration files. Without explicit hints, the build
tries the sibling repositories' `build/install` prefixes, or `build/install-linux`
on Linux. The default CMake build downloads no dependencies. Optional
[CyInsightLib tracing](doc:tracing) can fetch its pinned runtime when explicitly enabled.

## Windows {#windows}

From the repository root, with the dependencies installed:

```sh
cmake --preset windows-x64-tests
cmake --build --preset windows-x64-tests
ctest --preset windows-x64-tests
cmake --install build/windows-x64-tests --config Release --prefix build/install
```

This builds the CPU library, examples and regression programs. Slang compilation
checks additionally need `slangc`; set `CYNEBYR_SLANG_DIR`, `SLANG_DIR` or `VULKAN_SDK`
to its installation. A CPU-only application does not need a Vulkan driver.

## Portable and Android builds {#portable}

With Ninja and a configured C++ compiler:

```sh
cmake --preset portable-tests -DCMAKE_BUILD_TYPE=Release
cmake --build --preset portable-tests
ctest --preset portable-tests
cmake --install build/portable-tests --prefix build/install
```

For Android ARM64, install the Android NDK and matching Android builds of CySokl
and CySkalyr. `python scripts/build_android.py --help` lists explicit dependency
paths and NDK options. The script defaults to API 28. `--shared` selects shared
dependency prefixes; `--run-tests` runs the suites on a connected device through
ADB. The separate `android-arm64` CMake preset targets API 29.

## Optional components {#options}

| Option | Default | Effect |
| --- | --- | --- |
| `CYNEBYR_BUILD_TESTS` | OFF | CPU, graph, fluid and contract suites |
| `CYNEBYR_BUILD_GPU_TESTS` | OFF | Headless Vulkan runner and GPU parity suite |
| `CYNEBYR_BUILD_MEASUREMENTS` | OFF | Measurement executable |
| `CYNEBYR_BUILD_EXAMPLES` | OFF | Example programs |
| `CYNEBYR_ENABLE_CYVEYL` | OFF | Cyveyl extension, requiring Cyveyl 2.0.1+ |
| `CYNEBYR_SANITIZE_ADDRESS` | OFF | AddressSanitizer; UBSan also on supported non-MSVC compilers |

The `windows-x64-gpu` preset adds GPU tests and measurements. Set
`CYNEBYR_VK_LAYER_PATH` to the validation-layer directory and
`CYNEBYR_REQUIRE_VALIDATION_LAYERS=ON` to require it. GPU execution needs Vulkan 1.3.

## Consume the package {#consume}

Add the CyNebyr install prefix and both dependency prefixes to the consumer's
`CMAKE_PREFIX_PATH`, then use:

```cmake
find_package(CyNebyr 2.0.1 CONFIG REQUIRED)
target_link_libraries(game PRIVATE CyNebyr::CyNebyr)
```

`CyNebyr::CyNebyr` combines `Core` and `GpuShaders`. `CyNebyr_SHADERS_DIR` points to
`share/CyNebyr/shaders`; `CyNebyr_SLANG_INCLUDE_DIRS` contains the shader and shared
header roots for `slangc` or libslang. Install the complete include, library, shader
and CMake package directories. [Create a first effect](doc:quickstart).
