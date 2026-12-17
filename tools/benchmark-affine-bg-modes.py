#!/usr/bin/env python3
# Copyright 2026 ZironZ
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare nearest and Spline36 affine BG modes through the existing replay harness.

Pass benchmark-renderers.py arguments, including the same frozen executable for
--exe and --reference-exe and a scaled2x/scaled4x plan. This changes source
quality and coordinator routes; it is not a matched-quality optimization test.
OpenGL retains its standard profile as a control. Local replay assets are needed.
"""

import argparse
import importlib.util
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("renderer_benchmark", ROOT / "tools/benchmark-renderers.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)

standard_configure = benchmark.configure
standard_write_json = benchmark.write_json


def configure(text, backend, profile):
    if profile not in ("scaled2x", "scaled4x"):
        raise ValueError("Affine BG mode comparison requires a qualified 2x/4x raster profile")
    return benchmark.set_table(standard_configure(text, backend, profile), "3D.Vulkan", {
        "EnhancedAffineBG": True,
        "FilteredAffineBG": backend in ("vulkan", "vulkan-native"),
    })


def write_json(path, value):
    if path.name.startswith("metadata-"):
        value["affineBGModeComparison"] = {
            "before": "enhanced affine BG nearest",
            "after": "enhanced affine BG Spline36",
            "matchedQualityOptimization": False,
            "openGLProfileUnchanged": True,
        }
    standard_write_json(path, value)


def main():
    # Let the shared parser handle help and all remaining replay arguments.
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--reference-exe", type=Path)
    args, _ = parser.parse_known_args()
    if args.exe and (not args.reference_exe or benchmark.digest(args.exe) != benchmark.digest(args.reference_exe)):
        parser.error("Mode comparison requires identical --exe and --reference-exe snapshots")
    benchmark.configure = configure
    benchmark.write_json = write_json
    benchmark.main()


if __name__ == "__main__":
    main()
