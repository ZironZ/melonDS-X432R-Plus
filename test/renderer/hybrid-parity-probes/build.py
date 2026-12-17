"""Build standalone DS renderer test ROMs with BlocksDS."""
import argparse
from pathlib import Path
import subprocess


def build(cc, ndstool, out):
    source = Path(__file__).resolve().parent
    out = out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    arm7 = out / "arm7.elf"
    subprocess.run([cc.resolve(), "-mcpu=arm7tdmi", "-nostdlib", "-Wl,-Ttext=0x03800000",
                    source.parent / "probe-common/arm7.s", "-o", arm7], check=True)
    for name in ("held", "remap", "extra", "ordinary", "rotation", "layers", "windows", "hidden"):
        arm9 = out / f"{name}.elf"
        src = "held" if name == "remap" else name
        flags = ["-DREMAP_CAPTURE"] if name == "remap" else []
        subprocess.run([cc.resolve(), "-O2", "-Wall", "-Wextra", "-Werror", "-mcpu=arm946e-s",
                        "-marm", "-ffreestanding", "-nostdlib", "-Wl,-Ttext=0x02000000", "-Wl,-e,_start",
                        "-Wno-unused-function", *flags, source / f"{src}.c", "-o", arm9], check=True)
        subprocess.run([ndstool.resolve(), "-c", out / f"{name}.nds", "-h", "0x200", "-9", arm9, "-7", arm7],
                       check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", type=Path, required=True)
    parser.add_argument("--ndstool", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    build(args.cc, args.ndstool, args.out)
