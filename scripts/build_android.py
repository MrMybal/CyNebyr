#!/usr/bin/env python3
"""Cross-compiles CyNebyr::Core + GpuShaders for Android ARM64 (NEON kernels, SVE when the NDK
clang supports it) and, with --run-tests, runs the CPU suites on a connected device. Uses an already
installed NDK and adb — nothing is downloaded.

  python scripts/build_android.py                        # static, API 28, CyNebyr::Core only
  python scripts/build_android.py --run-tests            # + the suites and the fingerprints on the device
  python scripts/build_android.py --shared --run-tests   # the same against the shared prefixes
  options: [--ndk <path>] [--api 28] [--build-dir <dir>] [--config Release]
           [--cyskalyr-dir <prefix>/lib/cmake/CySkalyr] [--cysokl-dir <prefix>/lib/cmake/CySokl]
           [--adb <path>] [--serial <device>]

The NDK toolchain restricts find_package to its sysroot: CySkalyr and CySokl are named by their
package directories. Default: the Android prefixes of sibling checkouts, install-android-arm64-v8a
(static) or install-android-arm64-v8a-shared (--shared), the same flavour for both (one copy of each
per process); --cyskalyr-dir / --cysokl-dir replace them.

--run-tests pushes the test programs (and, with --shared, libcyskalyr.so and libcysokl.so) to
/data/local/tmp/cynebyr-tests[-shared] and runs them with LD_LIBRARY_PATH there:
cynebyr_dependency_link, cynebyr_contracts, cynebyr_cpu_sim_simd, cynebyr_slang_codegen (no slangc on
the device: the SPIR-V compilation is skipped), cynebyr_fluid_sim, cynebyr_frame_unit_invariance and
cynebyr_fingerprints, compared with tests/data/fingerprints.txt. Exit code 1 when any of them fails or
no device answers.

NDK lookup: --ndk, ANDROID_NDK_HOME, ANDROID_NDK_ROOT, <ANDROID_HOME|ANDROID_SDK_ROOT|%LOCALAPPDATA%/Android/Sdk>/ndk/<latest>
adb lookup: --adb, PATH, <same SDK roots>/platform-tools
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build import ROOT, find_cmake, run  # noqa: E402

TESTS = ["cynebyr_dependency_link", "cynebyr_contracts", "cynebyr_cpu_sim_simd", "cynebyr_slang_codegen",
         "cynebyr_fluid_sim", "cynebyr_frame_unit_invariance", "cynebyr_fingerprints"]
REFERENCE = ROOT / "tests" / "data" / "fingerprints.txt"


def sdk_roots() -> list[str]:
    sdks = [os.environ.get("ANDROID_HOME"), os.environ.get("ANDROID_SDK_ROOT")]
    if os.environ.get("LOCALAPPDATA"):
        sdks.append(str(Path(os.environ["LOCALAPPDATA"]) / "Android" / "Sdk"))
    return [s for s in sdks if s]


def find_ndk(explicit: str | None) -> Path | None:
    for c in (explicit, os.environ.get("ANDROID_NDK_HOME"), os.environ.get("ANDROID_NDK_ROOT")):
        if c and (Path(c) / "build" / "cmake" / "android.toolchain.cmake").exists():
            return Path(c)
    for sdk in sdk_roots():
        if (Path(sdk) / "ndk").is_dir():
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


def find_adb(explicit: str | None) -> str | None:
    if explicit:
        return explicit
    exe = shutil.which("adb")
    if exe:
        return exe
    for sdk in sdk_roots():
        cand = Path(sdk) / "platform-tools" / ("adb.exe" if os.name == "nt" else "adb")
        if cand.exists():
            return str(cand)
    return None


def adb(base: list[str], *cmd: str) -> subprocess.CompletedProcess:
    return subprocess.run([*base, *cmd], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          encoding="utf-8", errors="replace")


def run_tests(args, build_dir: Path) -> int:
    adb_exe = find_adb(args.adb)
    if adb_exe is None:
        print("adb not found (--adb, PATH or <SDK>/platform-tools)")
        return 1
    base = [adb_exe] + (["-s", args.serial] if args.serial else [])
    state = adb(base, "get-state")
    if state.returncode != 0 or state.stdout.strip() != "device":
        print(f"no Android device ready: {state.stdout.strip()}")
        return 1
    remote = "/data/local/tmp/cynebyr-tests" + ("-shared" if args.shared else "")
    adb(base, "shell", "rm", "-rf", remote)
    adb(base, "shell", "mkdir", "-p", remote)
    env = ""
    if args.shared:
        for lib in (Path(args.cyskalyr_dir).parents[1] / "libcyskalyr.so", Path(args.cysokl_dir).parents[1] / "libcysokl.so"):
            p = adb(base, "push", str(lib), f"{remote}/{lib.name}")
            if p.returncode != 0:
                print(p.stdout)
                return 1
        env = f"LD_LIBRARY_PATH={remote} "
    adb(base, "push", str(REFERENCE), f"{remote}/fingerprints.txt")
    model = adb(base, "shell", "getprop", "ro.product.model").stdout.strip()
    print(f"device: {model}, {'shared' if args.shared else 'static'} CySokl / CySkalyr, {remote}")
    failures = 0
    for t in TESTS:
        exe = build_dir / t
        p = adb(base, "push", str(exe), f"{remote}/{t}")
        if p.returncode != 0:
            print(f"  {t}: push failed\n{p.stdout}")
            failures += 1
            continue
        extra = " --reference fingerprints.txt" if t == "cynebyr_fingerprints" else ""
        p = adb(base, "shell", f"cd {remote} && chmod +x {t} && {env}./{t}{extra}; echo \"exit=$?\"")
        out = p.stdout.replace("\r\n", "\n").rstrip().splitlines()
        code = out[-1][5:] if out and out[-1].startswith("exit=") else "?"
        summary = [ln for ln in out if "checks" in ln or "observables compared" in ln]
        ok = code == "0"
        failures += 0 if ok else 1
        print(f"  {t}: {'PASS' if ok else 'FAIL'} (exit {code}) {summary[-1].strip() if summary else ''}")
        if not ok:
            print("\n".join("    " + ln for ln in out[-40:]))
    print(f"{len(TESTS) - failures} of {len(TESTS)} programs passed on the device")
    return 0 if failures == 0 else 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ndk", default=None)
    ap.add_argument("--api", default="28")
    ap.add_argument("--build-dir", default=None,
                    help="default: build/android-arm64, build/android-arm64-shared with --shared")
    ap.add_argument("--config", default="Release")
    ap.add_argument("--shared", action="store_true", help="link the shared CySokl / CySkalyr prefixes")
    ap.add_argument("--run-tests", action="store_true", help="build the suites and run them on the device")
    ap.add_argument("--cyskalyr-dir", default=None)
    ap.add_argument("--cysokl-dir", default=None)
    ap.add_argument("--adb", default=None)
    ap.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"))
    args = ap.parse_args()
    deps = ROOT.parent
    prefix = "install-android-arm64-v8a" + ("-shared" if args.shared else "")
    if args.cyskalyr_dir is None:
        args.cyskalyr_dir = str(deps / "CySkalyr" / "build" / prefix / "lib" / "cmake" / "CySkalyr")
    if args.cysokl_dir is None:
        args.cysokl_dir = str(deps / "CySokl" / "build" / prefix / "lib" / "cmake" / "CySokl")
    build_dir = Path(args.build_dir) if args.build_dir else ROOT / "build" / ("android-arm64" + ("-shared" if args.shared else ""))

    ndk = find_ndk(args.ndk)
    if ndk is None:
        print("Android NDK not found (set ANDROID_NDK_HOME): skipping Android build.")
        return 1 if args.run_tests else 0
    cmake = find_cmake()
    ninja = find_ninja(cmake)
    if ninja is None:
        sys.exit("ninja not found")
    run([cmake, "-S", str(ROOT), "-B", str(build_dir), "-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={ninja}",
         f"-DCMAKE_TOOLCHAIN_FILE={ndk / 'build' / 'cmake' / 'android.toolchain.cmake'}",
         "-DANDROID_ABI=arm64-v8a", f"-DANDROID_PLATFORM=android-{args.api}", f"-DCMAKE_BUILD_TYPE={args.config}",
         f"-DCYNEBYR_BUILD_TESTS={'ON' if args.run_tests else 'OFF'}", "-DCYNEBYR_BUILD_EXAMPLES=OFF",
         f"-DCySkalyr_DIR={args.cyskalyr_dir}", f"-DCySokl_DIR={args.cysokl_dir}"])
    targets = TESTS if args.run_tests else ["CyNebyrCore"]
    run([cmake, "--build", str(build_dir)] + [x for t in targets for x in ("--target", t)])
    print(f"Android ARM64 ({'shared' if args.shared else 'static'}) built with NDK {ndk.name}, API {args.api}")
    if args.run_tests:
        return run_tests(args, build_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
