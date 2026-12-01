#!/usr/bin/env python3
"""Cross-compiles CyNebyr::Core + GpuShaders for Android ARM64 (NEON kernels, SVE when the NDK
clang supports it). Uses an already installed NDK — nothing is downloaded.

  python scripts/build_android.py [--ndk <path>] [--api 29] [--build-dir build/android-arm64]
                                  [--cyskalyr-dir <prefix>/lib/cmake/CySkalyr] [--cysokl-dir <prefix>/lib/cmake/CySokl]
The NDK toolchain restricts find_package to its sysroot: CySkalyr and CySokl are named by their
package directories (default: the static Android prefixes of sibling checkouts).
NDK lookup: --ndk, ANDROID_NDK_HOME, ANDROID_NDK_ROOT, <ANDROID_HOME|ANDROID_SDK_ROOT|%LOCALAPPDATA%/Android/Sdk>/ndk/<latest>
"""
from __future__ import annotations

import argparse
import os
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build import ROOT, find_cmake, run  # noqa: E402


def find_ndk(explicit: str | None) -> Path | None:
    for c in (explicit, os.environ.get("ANDROID_NDK_HOME"), os.environ.get("ANDROID_NDK_ROOT")):
        if c and (Path(c) / "build" / "cmake" / "android.toolchain.cmake").exists():
            return Path(c)
    sdks = [os.environ.get("ANDROID_HOME"), os.environ.get("ANDROID_SDK_ROOT")]
    if os.environ.get("LOCALAPPDATA"):
        sdks.append(str(Path(os.environ["LOCALAPPDATA"]) / "Android" / "Sdk"))
    for sdk in sdks:
        if sdk and (Path(sdk) / "ndk").is_dir():
            versions = sorted((p for p in (Path(sdk) / "ndk").iterdir() if p.is_dir()), reverse=True)
            for v in versions:
                if (v / "build" / "cmake" / "android.toolchain.cmake").exists():
                    return v
    return None


def find_ninja(cmake: str) -> str | None:
    exe = shutil.which("ninja")
    if exe:
        return exe
    cand = Path(cmake).parents[2] / "Ninja" / ("ninja.exe" if os.name == "nt" else "ninja")
    return str(cand) if cand.exists() else None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ndk", default=None)
    ap.add_argument("--api", default="29")
    ap.add_argument("--build-dir", default=str(ROOT / "build" / "android-arm64"))
    ap.add_argument("--config", default="Release")
    deps = ROOT.parent
    ap.add_argument("--cyskalyr-dir",
                    default=str(deps / "CySkalyr" / "build" / "install-android-arm64-v8a" / "lib" / "cmake" / "CySkalyr"))
    ap.add_argument("--cysokl-dir",
                    default=str(deps / "CySokl" / "build" / "install-android-arm64-v8a" / "lib" / "cmake" / "CySokl"))
    args = ap.parse_args()
    ndk = find_ndk(args.ndk)
    if ndk is None:
        print("Android NDK not found (set ANDROID_NDK_HOME): skipping Android build.")
        return 0
    cmake = find_cmake()
    ninja = find_ninja(cmake)
    if ninja is None:
        sys.exit("ninja not found")
    run([cmake, "-S", str(ROOT), "-B", args.build_dir, "-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={ninja}",
         f"-DCMAKE_TOOLCHAIN_FILE={ndk / 'build' / 'cmake' / 'android.toolchain.cmake'}",
         "-DANDROID_ABI=arm64-v8a", f"-DANDROID_PLATFORM=android-{args.api}", f"-DCMAKE_BUILD_TYPE={args.config}",
         "-DCYNEBYR_BUILD_TESTS=OFF", "-DCYNEBYR_BUILD_EXAMPLES=OFF",
         f"-DCySkalyr_DIR={args.cyskalyr_dir}", f"-DCySokl_DIR={args.cysokl_dir}"])
    run([cmake, "--build", args.build_dir, "--target", "CyNebyrCore"])
    print(f"Android ARM64 CyNebyr::Core built with NDK {ndk.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
