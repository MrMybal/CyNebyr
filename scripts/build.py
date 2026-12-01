#!/usr/bin/env python3
"""CyNebyr build helper (no network access, no package download).

Examples:
  python scripts/build.py                                  # Release, tests ON
  python scripts/build.py --gpu --vk-layer-path D:/vvl      # + VulkanRunner, GPU parity, measurements
  python scripts/build.py --cyveyl                          # + CyNebyr::CyveylExtension
  python scripts/build.py --install build/install           # + cmake --install
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def find_cmake() -> str:
    exe = shutil.which("cmake")
    if exe:
        return exe
    for base in (os.environ.get("ProgramFiles", r"C:\Program Files"), os.environ.get("ProgramFiles(x86)", "")):
        for edition in ("Community", "Professional", "Enterprise", "BuildTools"):
            cand = Path(base) / "Microsoft Visual Studio" / "2022" / edition / "Common7" / "IDE" / "CommonExtensions" / \
                "Microsoft" / "CMake" / "CMake" / "bin" / "cmake.exe"
            if cand.exists():
                return str(cand)
    sys.exit("cmake not found (install CMake >= 3.24 or Visual Studio 2022)")


def run(cmd: list[str], env: dict[str, str] | None = None) -> None:
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True, env=env)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build-dir", default=None)
    ap.add_argument("--config", default="Release")
    ap.add_argument("--generator", default="Visual Studio 17 2022" if os.name == "nt" else "Ninja")
    ap.add_argument("--slang-dir", default=os.environ.get("SLANG_DIR", ""))
    ap.add_argument("--vk-layer-path", default=os.environ.get("CYNEBYR_VK_LAYER_PATH", ""))
    ap.add_argument("--gpu", action="store_true", help="CYNEBYR_BUILD_GPU_TESTS + CYNEBYR_BUILD_MEASUREMENTS")
    ap.add_argument("--cyveyl", action="store_true", help="CYNEBYR_ENABLE_CYVEYL=ON")
    ap.add_argument("--no-tests", action="store_true")
    ap.add_argument("--install", default=None, help="install prefix (runs cmake --install)")
    ap.add_argument("--asan", action="store_true")
    ap.add_argument("--prefix-path", default="",
                    help="CMAKE_PREFIX_PATH: the CySkalyr and CySokl prefixes, same flavour (default: sibling static prefixes)")
    args = ap.parse_args()

    cmake = find_cmake()
    suffix = "gpu" if args.gpu else ("cyveyl" if args.cyveyl else "tests")
    build_dir = Path(args.build_dir) if args.build_dir else ROOT / "build" / f"{'windows-x64' if os.name == 'nt' else 'portable'}-{suffix}"
    cfg = [cmake, "-S", str(ROOT), "-B", str(build_dir), "-G", args.generator]
    if args.generator.startswith("Visual Studio"):
        cfg += ["-A", "x64"]
    else:
        cfg += [f"-DCMAKE_BUILD_TYPE={args.config}"]
    cfg += [f"-DCYNEBYR_BUILD_TESTS={'OFF' if args.no_tests else 'ON'}", "-DCYNEBYR_BUILD_EXAMPLES=ON"]
    if args.gpu:
        cfg += ["-DCYNEBYR_BUILD_GPU_TESTS=ON", "-DCYNEBYR_BUILD_MEASUREMENTS=ON"]
    if args.cyveyl:
        cfg += ["-DCYNEBYR_ENABLE_CYVEYL=ON"]
    if args.slang_dir:
        cfg += [f"-DCYNEBYR_SLANG_DIR={args.slang_dir}"]
    if args.vk_layer_path:
        cfg += [f"-DCYNEBYR_VK_LAYER_PATH={args.vk_layer_path}", "-DCYNEBYR_REQUIRE_VALIDATION_LAYERS=ON"]
    if args.asan:
        cfg += ["-DCYNEBYR_SANITIZE_ADDRESS=ON"]
    if args.prefix_path:
        cfg += [f"-DCMAKE_PREFIX_PATH={args.prefix_path}"]
    run(cfg)
    run([cmake, "--build", str(build_dir), "--config", args.config, "--parallel"])
    if args.install:
        run([cmake, "--install", str(build_dir), "--config", args.config, "--prefix", args.install])
    return 0


if __name__ == "__main__":
    sys.exit(main())
