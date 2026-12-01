#!/usr/bin/env python3
"""CyNebyr validation: configure + build + run every CTest suite, then verify the CMake install
and a find_package(CyNebyr) consumer. Exit code != 0 on the first failure.

  python scripts/validate.py                                    # CPU / codegen / fluid suites
  python scripts/validate.py --gpu --vk-layer-path D:/vvl       # + headless Vulkan parity (0 VL errors)
  python scripts/validate.py --cyveyl                           # + Cyveyl integration suite
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build import ROOT, find_cmake, run  # noqa: E402

CONSUMER = """cmake_minimum_required(VERSION 3.24)
project(CyNebyrConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
find_package(CyNebyr CONFIG REQUIRED)
message(STATUS "CyNebyr_SHADERS_DIR = ${CyNebyr_SHADERS_DIR}")
if(NOT EXISTS "${CyNebyr_SHADERS_DIR}/cynebyr/ParticleRuntime.slang")
  message(FATAL_ERROR "installed shader library missing")
endif()
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE CyNebyr::CyNebyr)
get_target_property(_cyskalyr_type CySkalyr::CySkalyr TYPE)
if(WIN32 AND _cyskalyr_type STREQUAL "SHARED_LIBRARY")
  add_custom_command(TARGET consumer POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_RUNTIME_DLLS:consumer> $<TARGET_FILE_DIR:consumer> COMMAND_EXPAND_LISTS)
endif()
"""
CONSUMER_MAIN = """#include <cynebyr/CyNebyr.h>
#include <cstdio>
int main() {
    cynebyr::VfxSystem sys("Consumer");
    cynebyr::VfxEmitter e;
    e.add(cynebyr::SpawnRate{100.0f});
    e.add(cynebyr::Gravity{});
    e.add(cynebyr::BindSprite{});
    sys.addEmitter(e);
    cynebyr::GeneratedEmitterShader g;
    if (!cynebyr::SlangCodegen().generate(sys.emitters()[0], &sys, 0, g)) return 1;
    cynebyr::VfxWorld world;
    world.spawn(sys, {0.0, 0.0, 0.0});
    for (int i = 0; i < 60; ++i) world.tick(1.0f / 60.0f);
    std::printf("consumer OK: %zu bytes of Slang, shaders at %s\\n", g.source.size(), CYNEBYR_SHADERS_DIR);
    return 0;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--gpu", action="store_true")
    ap.add_argument("--cyveyl", action="store_true")
    ap.add_argument("--slang-dir", default=os.environ.get("SLANG_DIR", ""))
    ap.add_argument("--vk-layer-path", default=os.environ.get("CYNEBYR_VK_LAYER_PATH", ""))
    ap.add_argument("--config", default="Release")
    ap.add_argument("--skip-install", action="store_true")
    ap.add_argument("--install-prefix", default=str(ROOT / "build" / "install"))
    ap.add_argument("--prefix-path", default="",
                    help="CMAKE_PREFIX_PATH: the CySkalyr and CySokl prefixes, same flavour (default: sibling static prefixes)")
    args = ap.parse_args()

    build_args = [sys.executable, str(ROOT / "scripts" / "build.py"), "--config", args.config]
    if args.gpu:
        build_args.append("--gpu")
    if args.cyveyl:
        build_args.append("--cyveyl")
    if args.slang_dir:
        build_args += ["--slang-dir", args.slang_dir]
    if args.vk_layer_path:
        build_args += ["--vk-layer-path", args.vk_layer_path]
    if args.prefix_path:
        build_args += ["--prefix-path", args.prefix_path]
    prefix = Path(args.install_prefix)
    if not args.skip_install:
        build_args += ["--install", str(prefix)]
    run(build_args)

    suffix = "gpu" if args.gpu else ("cyveyl" if args.cyveyl else "tests")
    build_dir = ROOT / "build" / f"{'windows-x64' if os.name == 'nt' else 'portable'}-{suffix}"
    ctest = str(Path(find_cmake()).with_name("ctest.exe" if os.name == "nt" else "ctest"))
    env = dict(os.environ)
    if args.vk_layer_path:
        env["VK_ADD_LAYER_PATH"] = args.vk_layer_path
    run([ctest, "--test-dir", str(build_dir), "-C", args.config, "--output-on-failure"], env=env)

    if not args.skip_install:
        cmake = find_cmake()
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "src"
            src.mkdir()
            (src / "CMakeLists.txt").write_text(CONSUMER)
            (src / "main.cpp").write_text(CONSUMER_MAIN)
            bdir = Path(tmp) / "build"
            gen = ["-G", "Visual Studio 17 2022", "-A", "x64"] if os.name == "nt" else ["-G", "Ninja"]
            # The consumer finds CySokl / CySkalyr where the build found them (find_dependency).
            deps = [f"-D{line.split(':', 1)[0]}={line.split('=', 1)[1].strip()}"
                    for line in (build_dir / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
                    if line.startswith(("CySkalyr_DIR:", "CySokl_DIR:"))]
            run([cmake, "-S", str(src), "-B", str(bdir), *gen, f"-DCMAKE_PREFIX_PATH={prefix}", *deps])
            run([cmake, "--build", str(bdir), "--config", args.config])
            exe = bdir / args.config / "consumer.exe" if os.name == "nt" else bdir / "consumer"
            run([str(exe)])
    print("\nCyNebyr validation PASSED")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except subprocess.CalledProcessError as e:
        print(f"\nCyNebyr validation FAILED: {e}", file=sys.stderr)
        sys.exit(1)
