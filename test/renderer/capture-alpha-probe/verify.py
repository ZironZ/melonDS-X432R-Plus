"""Check exact blend math and the unoccluded retained image in the probe."""
from pathlib import Path
import argparse
import json
from PIL import Image, ImageChops


def verify(folder, enhanced):
    def frame(number):
        path = folder / f"capture/exact-frame-captures/frame{number:06d}/final-top.png"
        with Image.open(path) as im:
            return im.convert("RGB")

    def check(actual, expected, where):
        if actual != expected:
            raise AssertionError(f"{folder} {where}: {actual} != {expected}")

    def mix(first, second, a=8, b=8):
        return tuple(min(63, (a*x+b*y+8) >> 4) for x, y in zip(first, second))

    def pixel(x, y, expected):
        for j in range(scale):
            for i in range(scale):
                rgb = image.getpixel((x*scale+i, y*scale+j))
                check(tuple(c >> 2 for c in rgb), expected, (number, x, y, i, j))

    base = frame(24)
    scale = 4 if enhanced else 1
    check(base.size, (256*scale, 192*scale), "size")
    renderer = json.loads((folder / "completed.json").read_text())["renderer"]
    check(renderer != 0, enhanced, "renderer")
    # Classic normalizes the 5-bit clear through its fixed-function buffer.
    # Compute and Vulkan expand every nonzero channel with a low bit of 1.
    clear = [(40, 20, 12), (41, 20, 12), (41, 21, 13), (41, 21, 13)][renderer]
    triangle = (13, 41, 57) if enhanced else (12, 40, 56)
    red, green, blue, yellow = (48, 8, 28), (4, 56, 16), (12, 24, 60), (62, 60, 0)
    band = (0, 0, 256*scale, 36*scale)
    for phase, number in enumerate(range(24, 249, 32)):
        image = frame(number)
        check(ImageChops.difference(base, image).crop(band).getbbox(), None, (number, "re-filtered background"))
        pixel(8, 16, clear)
        pixel(240, 157, triangle)
        if phase in (0, 7):
            check(ImageChops.difference(base, image).getbbox(), None, "handoff")
        elif phase <= 3:
            a, b = [(8, 8), (10, 5), (16, 12)][phase-1]
            pixel(40, 88, mix(red, clear, a, b))
            pixel(210, 120, mix(red, triangle, a, b))
        elif phase == 4:
            pixel(127, 64, mix(red, clear))
            pixel(128, 64, red)
        elif phase == 5:
            pixel(94, 80, mix(red, green))
            pixel(67, 91, mix(blue, red))
            pixel(78, 97, mix(blue, red))  # Both objects, only one winner.
            pixel(96, 97, mix(yellow, red))
            pixel(80, 155, mix(green, clear))
        else:
            for x in (55, 56, 87, 88):
                pixel(x, 91, mix(red, clear) if 56 <= x < 88 else red)
    if renderer == 3:
        log = (folder / "run.log").read_text(errors="replace")
        if "Vulkan scanout: captured background endpoints active" not in log:
            raise AssertionError("No captured background endpoint dispatch")
    for number, x in [(280, 24), (312, 72)]:
        image = frame(number)
        pixel(8, 16, (40, 20, 12))
        pixel(240, 157, (12, 40, 56))
        # Direct VRAM display is RGB555. Assert the actual red-to-green
        # handoff, including the left patch uncovered by the change.
        if number == 312:
            pixel(40, 88, (40, 20, 12))
        if renderer in (0, 3):
            pixel(110, 110, (42, 12, 22) if number == 280 else (14, 42, 14))
        else:
            # GL has a separate capture rounding policy. The invariant
            # here is that changing the map takes effect on the same bank.
            rgb = image.getpixel((110*scale, 110*scale))
            check(rgb.index(max(rgb)), int(number == 312), (number, "panel colour"))
        if renderer == 3:
            # The panel must be filtered, even on a direct VRAM display.
            samples = [image.getpixel((i, 89*scale))[1] for i in range((x-1)*scale, (x+1)*scale)]
            if len(set(samples)) <= 2:
                raise AssertionError(f"{number}: unscaled overlay edge {samples}")

    number = 344
    image = frame(number)
    check(tuple((a >> 2, b >> 2) for a, b in image.getextrema()), ((0, 0), (62, 62), (0, 0)), "CPU overwrite")
    print(f"{folder}: 11 checkpoints passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="Replay folder containing capture/ and run.log")
    parser.add_argument("--software", action="store_true", help="Check the native 1x control")
    args = parser.parse_args()
    verify(args.folder, not args.software)
