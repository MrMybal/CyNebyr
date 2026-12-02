---
id: tracing
title: Debugging with CyInsightLib
description: Capture CyNebyr timings and counters in the application's common tracing session.
section: Reference
parent: integration
order: 75
revision: 1
---

## Enable instrumentation {#build}

Configure with `-DCYNEBYR_TRACE=ON`. The default is OFF and needs neither CyInsightLib
headers nor its runtime. Only CyNebyr implementation files and this repository's
executables are instrumented; dependencies are not modified or rebuilt with tracing.
Public CyNebyr headers and object layouts do not change.

```sh
cmake -S . -B build/trace -DCYNEBYR_TRACE=ON -DCYNEBYR_BUILD_TESTS=ON -DCYNEBYR_BUILD_EXAMPLES=ON
cmake --build build/trace --config Release
ctest --test-dir build/trace -C Release --output-on-failure
```

Tracing is independent of optimisation. It works in Release, Debug and
RelWithDebInfo with compatible dependency binaries. The usual CySokl/CySkalyr
package requirements still apply.

The build first reuses `CyInsightLib::CyInsightLib` supplied by the host, then
tries an installed CyInsightLib 0.1.0+ package. Otherwise it fetches the guide's
pinned revision `fc67532b4e4d4a848820e537b594ccb003ef3895` from the private
[CyInsightLib repository](https://github.com/MrMybal/CyInsightLib). Use your normal
Git credential manager. Only this explicitly enabled fallback needs network access.
For offline sources set `FETCHCONTENT_SOURCE_DIR_CYINSIGHTLIB`, or provide the
installed package through `CMAKE_PREFIX_PATH` / `CyInsightLib_DIR`.

## Capture an example or test {#capture}

The bundled executables start a session only when `CYNEBYR_TRACE_FILE` is nonempty.
For example, from PowerShell after the build above:

```powershell
$env:CYNEBYR_TRACE_FILE = "$PWD/build/trace/sparks.cytrace"
./build/trace/Release/cynebyr_cpu_sparks_and_physics_audio.exe
Remove-Item Env:CYNEBYR_TRACE_FILE
```

Choose an existing parent directory and a different output file for each concurrent
process. Session startup failure is reported to stderr and does not stop the
application's work. Captures contain source locations and may include application
logs; `.cytrace` files are excluded from Git.

The dedicated `cynebyr_trace_integration` test owns its session explicitly and writes
`cynebyr-integration.cytrace` in its build working directory. Other test executables
use the environment-controlled helper. Do not assign the same output path to
parallel CTest processes.

## Integrate a host application {#host}

CyNebyr never creates a session or opens a capture file from library code. The
application owns `cyi::Session`, calls `Start()`, supplies frame boundaries with
`CYI_FRAME_BEGIN` / `CYI_FRAME_END`, and optionally calls `Read()` for a live overlay.
An empty `cyi::Config::file` enables live-only collection. `Read()` may allocate;
keep it outside simulation and render recording. With `background_thread=false`,
call `Pump()` from application control code.

Provide the common **shared** runtime before adding CyNebyr as a subdirectory,
and link the host to that same runtime. CyNebyr requires the shared form so that
executables, DLLs and plugins all report into one session. Match compiler, ABI,
architecture and CRT/STL settings. Join producers and close scopes before stopping
the session or unloading modules. Never manage a session in `DllMain`.

An installed instrumented CyNebyr package reports `CyNebyr_HAS_TRACE=ON` and calls
`find_dependency(CyInsightLib 0.1.0 CONFIG)`. Supply a separately installed compatible
shared CyInsightLib package to consumers. The fetched runtime is not installed as
a private copy by CyNebyr. On Windows, deploy its single DLL with the application;
bundled executables copy it automatically. Other platforms must resolve the same
shared runtime through the application's loader configuration.

## Available measurements {#measurements}

Scopes use the `CyNebyr.` prefix: world ticks and emitters, CPU particles and worker
chunks, fluids, ribbons, graph validation, parameter packing, Slang generation and
compilation, asset encoding/decoding, event readback, Vulkan operations and Cyveyl
extension recording. Per-particle and per-cell math is not individually traced.

World counters report CPU live particles, instances, culled emitters, forwarded
events and GPU emitter frame records. `Particles.LastStep.*` counters describe
the most recently processed CPU emitter, not a sum over all emitters. Graph and
Slang failure logs point to the existing returned diagnostics.

GPU-related scopes measure CPU recording, uploads, downloads and submission waits;
they do not claim calibrated GPU execution timings. To remove instrumentation
from an existing binary, rebuild CyNebyr with `CYNEBYR_TRACE=OFF`.
