"""Build the standalone HUD transition test ROM with BlocksDS."""
import argparse
from pathlib import Path
import subprocess

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cc", type=Path, required=True)
p.add_argument("--ndstool", type=Path, required=True)
p.add_argument("--out", type=Path, required=True)
variants = p.add_mutually_exclusive_group()
variants.add_argument("--overlap", action="store_true", help="Place the affine marker under the HUD as a rejection control")
variants.add_argument("--moving-overlap", action="store_true", help="Sweep an affine sprite behind a stationary HUD")
variants.add_argument("--marker-overlap", action="store_true", help="Sweep an affine sprite behind a stationary ordinary sprite")
a = p.parse_args()
source = Path(__file__).resolve().parent
out = a.out.resolve()
out.mkdir(parents=True, exist_ok=True)
arm7 = out / "arm7.elf"
name = ("hud-marker-overlap" if a.marker_overlap else "hud-moving-overlap" if a.moving_overlap
        else "hud-transition-overlap" if a.overlap else "hud-transition")
arm9 = out / (name + ".elf")
subprocess.run([a.cc.resolve(), "-mcpu=arm7tdmi", "-nostdlib", "-Wl,-Ttext=0x03800000",
                source.parent / "probe-common/arm7.s", "-o", arm7], check=True)
subprocess.run([a.cc.resolve(), "-O2", "-Wall", "-Wextra", "-Werror", "-mcpu=arm946e-s",
                "-marm", "-ffreestanding", "-nostdlib", "-Wl,-Ttext=0x02000000", "-Wl,-e,_start",
                f"-DHUD_AFFINE_OVERLAP={int(a.overlap)}",
                f"-DHUD_MARKER_OVERLAP={int(a.marker_overlap)}",
                source / ("moving-overlap.c" if a.moving_overlap or a.marker_overlap else "scene.c"), "-o", arm9], check=True)
subprocess.run([a.ndstool.resolve(), "-c", out / (name + ".nds"), "-h", "0x200",
                "-9", arm9, "-7", arm7], check=True)
