#!/usr/bin/env python3
"""Runs the CPU SIMD regression once per forced SIMD level (CYNEBYR_SIMD environment override of
cynebyr::resolveSimdLevel) and reports which levels are available / bit-exact on this machine.

  python scripts/verify_simd.py [--build-dir build/windows-x64-tests] [--config Release]
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LEVELS = ["scalar", "sse2", "avx2", "avx512", "neon", "sve"]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--build-dir", default=str(ROOT / "build" / ("windows-x64-tests" if os.name == "nt" else "portable-tests")))
    ap.add_argument("--config", default="Release")
    args = ap.parse_args()
    name = "cynebyr_cpu_sim_simd" + (".exe" if os.name == "nt" else "")
    candidates = [Path(args.build_dir) / args.config / name, Path(args.build_dir) / name]
    exe = next((c for c in candidates if c.exists()), None)
    if exe is None:
        sys.exit(f"{name} not found in {args.build_dir} (build with CYNEBYR_BUILD_TESTS=ON first)")
    failures = 0
    for level in LEVELS:
        env = dict(os.environ, CYNEBYR_SIMD=level)
        r = subprocess.run([str(exe)], env=env, capture_output=True, text=True)
        exact = [l.strip() for l in r.stdout.splitlines() if "bit-exact" in l or "not available" in l]
        status = "PASS" if r.returncode == 0 else "FAIL"
        failures += 0 if r.returncode == 0 else 1
        print(f"[{status}] CYNEBYR_SIMD={level:<7} -> {r.returncode}")
        if level == "scalar":
            for l in exact:
                print("         ", l)
    print("SIMD verification", "PASSED" if failures == 0 else "FAILED")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
