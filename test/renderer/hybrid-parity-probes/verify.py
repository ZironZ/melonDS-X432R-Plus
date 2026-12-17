"""Verify the parity probes against stable frame exports, without enhanced golden images.

Pass the ROM stem and the renderer-test output directory. For rotation, remap, hidden and extra,
also pass --software pointing at the software export. Use 4x Hybrid, NNEDI3 or
Spline36, Improved Rotation, Automatic alpha, standard sampling and enhanced
capture. The schedule below assumes direct boot with the internal firmware.
"""
from argparse import ArgumentParser
import csv
from pathlib import Path

import numpy as np
from PIL import Image


def lcd(root, frame, sub=False):
    screen = "bottom" if sub else "top"
    path = root / "exact-frame-captures" / f"frame{frame:06}" / f"final-{screen}.png"
    with Image.open(path) as src:
        return np.asarray(src.convert("RGB"), dtype=np.int16)


def verify_held(root):
    # Six CPU-visible RGB555 words and two independent guest edits.
    def phase(i):
        return lcd(root, 19 + 16*i)

    code = phase(20)
    words = [sum(int(code[(20+20*i)*4, (20+12*k)*4, 0] > 128) << k
                 for k in range(16)) for i in range(6)]
    assert words == [0x9954, 0xa195, 0x97e2, 0x93a2, 0x9954, 0xf286], words
    for p, y in [(5, 152), (6, 80)]:
        assert phase(p)[4*y, 48, 0] > 240, f"hidden guest write in phase {p}"
    for old, new in [(0, 3), (4, 5), (4, 6), (7, 9), (8, 10)]:
        # Phase 6 edits the same half-row as the left panel edge. Keep
        # the crop clear of the edit and its final scaler footprint.
        panel = np.s_[176:460, 108:460]
        assert np.array_equal(phase(old)[panel], phase(new)[panel]), (old, new)
    for p in (0, 1, 2, 15, 16, 17, 18, 19):
        assert len(set(phase(p)[320, 120:136, 1])) > 2, f"lost panel edge in phase {p}"
    for p in (1, 2):
        # Apply the LCD operation after reconstructing the old image.
        color = phase(0) >> 2
        color -= (color * (1 if p == 1 else 8) + 15) >> 4
        assert np.array_equal(phase(p), (color << 2) | (color >> 4)), p


def verify_remap(root, software):
    # BG2 now consumes C after C was the last bank captured. The game
    # pans half a texel, then rotates. At 1x only the rotation is visible.
    def panel_edge(folder, phase, y):
        image = lcd(folder, 19 + phase*16, phase >= 15)
        scale = image.shape[1] // 256
        white = np.flatnonzero(image[y*scale, :, 0] > 200)
        assert white.size, (phase, y, "missing white panel")
        return white[0] / scale

    for start in (11, 15):
        for y in (80, 100):
            identity, pan, rotated = [panel_edge(root, start+i, y) for i in range(3)]
            assert abs(identity - 32) <= 0.5, (start, y, identity)
            assert 0.25 <= identity - pan <= 0.75, (start, y, identity, pan)
            ref = panel_edge(software, start+2, y)
            assert abs(rotated - ref) <= 1, (start, y, rotated, ref)
    # On return to direct VRAM display the filtered edge must survive.
    restored = lcd(root, 19 + 14*16)
    assert len(np.unique(restored[320, 112:144, 0])) > 2, "lost retained panel"


def verify_mosaic(root, software):
    # R15 and R37 have different matrices in each pose but the same
    # first sample in every mosaic block. Classify each DS cell by its
    # closest source colour so filtering at the boundaries remains legal.
    for phase in (15, 37):
        poses = []
        for pose in (0, 1):
            frame = 13 + 16*phase + 8*pose
            ref = lcd(software, frame)[56:120, 72:136]
            palette = np.unique(ref.reshape(-1, 3), axis=0)
            assert len(palette) >= 3, (phase, pose, "missing reference mark")
            image = lcd(root, frame)
            scale = image.shape[1] // 256
            mark = image[56*scale:120*scale, 72*scale:136*scale]
            cells = mark.reshape(64, scale, 64, scale, 3).mean((1, 3))
            distance = np.sum((cells[:, :, None] - palette)**2, axis=-1)
            wrong = np.any(palette[distance.argmin(2)] != ref, axis=2)
            assert not wrong.any(), (phase, pose, "misplaced mosaic", wrong.sum())
            poses.append(mark)
        assert np.array_equal(*poses), (phase, "unstable mosaic")


def verify_bitmap_geometry(rom, root):
    # The same mark and affine matrix are encoded as tiles and bitmaps.
    # Use the tiled result from this run so different scalers can keep their
    # own reconstruction. Mode 6 also sees unrelated VRAM outside the mark.
    tiled, bitmaps = (0, (2, 3)) if rom == "rotation" else (14, (13, 15))
    y, x = np.ogrid[-80:80, -80:80]
    disc = x*x + y*y < 80*80
    for pose in (0, 1):
        def mark(phase):
            frame = (13 if rom == "rotation" else 21) + 16*phase + 8*pose
            return lcd(root, frame)[272:432, 336:496][disc]

        control = mark(tiled)
        assert np.ptp(control[:, 0]) > 128, (rom, "missing tiled control")
        if pose:
            assert np.any(abs(control - previous) > 4), (rom, "stationary control")
        previous = control
        for phase in bitmaps:
            # Allow one RGB6 step at a filtered boundary on the larger grid.
            error = abs(mark(phase) - control).max()
            assert error <= 4, (rom, phase, pose, "bitmap differs from tiles", error)


def window_texel(x, y):
    # Opaque texels in common.h, independent of palette and filter.
    return (((x-15)**2 + (y-15)**2 <= 211) &
            ~((x < 12) & (y > 13) & (y < 19)) &
            ~((x >= 13) & (x < 19) & (y >= 9) & (y < 15)))


def window_weight(u, v):
    i, j = np.floor(u-.5), np.floor(v-.5)
    fx, fy = u-.5-i, v-.5-j
    return sum(window_texel(i+x, j+y)*wx*wy
               for x, wx in enumerate((1-fx, fx))
               for y, wy in enumerate((1-fy, fy)))


def verify_affine_windows(mark, *, binary_windows=False):
    y, x = np.mgrid[:256, :256]
    sx, sy = x//4 + 72, y//4 + 56
    dx, dy = (x + .5)/4 - 32, (y + .5)/4 - 32
    for pose in (0, 1):
        for phase, control, mask in (
            (11, 0, sx < 104),
            (22, 19, sx < 84 + sy//4),
            (34, 24, sx < 104),
        ):
            out = mark(phase, pose)
            expected = np.where(mask[..., None], mark(control, pose), out[0, 0])
            assert abs(out-expected).max() <= 4, (phase, pose, "window changed artwork")
        # Reconstruct the permission field independently from the ROM's
        # texel formula and matrix. R12 reveals R00. R36 reveals flat BG2
        # and clips to the rotating sprite's fixed OAM drawing bounds.
        for phase, u, v in (
            (12, dx+8, dy+14),
            (36, 16+((193+pose)*dx + 128*dy)/256, 16+(-128*dx + 192*dy)/256),
        ):
            out = mark(phase, pose)
            inside = mark(0, pose) if phase == 12 else out[128, 120]
            if phase == 36:
                assert inside[1] > 140 and out[0, 0, 1] < 140
            if binary_windows:
                weight = window_texel(np.floor(u), np.floor(v))
            else:
                weight = window_weight(u, v)
            if phase == 36:
                weight *= (abs(dx) < 16) & (abs(dy) < 16)
            expected = out[0, 0] + (inside-out[0, 0])*weight[..., None]
            error = abs(out-expected).max()
            assert error <= 4, (phase, pose, "window coverage", error)


def verify_window_neighbors(root):
    # Exercise both a moving BG and a moving mask. The primary crop must
    # stay unchanged even on the first/last row of the second sprite.
    y, x = np.mgrid[56*4:128*4, 72*4:144*4]
    for pose in (0, 1):
        far, near = (lcd(root, 13 + 16*j + 8*pose)[224:512, 288:576] for j in (24, 25))
        assert np.array_equal(far, near), (pose, "moving mask interrupted unrelated BG scroll")
    for base in (0, 12):
        for pose in (0, 1):
            def image(j):
                return lcd(root, 13 + 16*(base+j) + 8*pose)
            def crop(j):
                return image(j)[224:512, 288:576]

            ref = crop(0)
            sky = ref[0, 0]
            for j in (1, 2, 3, 5, 9, 10):
                assert np.array_equal(crop(j), ref), (base, pose, j, "unrelated sprite or WIN0")
            for j in (1, 2, 9, 10):
                hud = image(j)[:, 176*4:208*4]
                assert bool(np.any(hud != sky)) == (j != 10), (base, pose, j, "HUD visibility")
            for j, hidden in ((4, x < 104*4), (11, (x >= 95*4) & (x < 115*4))):
                expected = np.where(hidden[..., None], sky, ref)
                assert np.array_equal(crop(j), expected), (base, pose, j, "rectangle priority")
            assert abs(crop(8)*2 - ref).max() <= 5, (base, pose, "master brightness")
            if base == 12:
                green = ref[128, 120]
                assert green[1] > 140 and sky[1] < 140
                dx, dy = (x+.5)/4-104, (y+.5)/4-88
                a = window_weight(16+((193+pose)*dx+128*dy)/256, 16+(-128*dx+192*dy)/256)
                a *= (abs(dx) < 16) & (abs(dy) < 16)
                b = window_weight((x+.5)/4-106, (y+.5)/4-86)
                for j, weight in ((0, a), (5, a), (6, np.maximum(a, b)), (7, 1-a)):
                    expected = sky + (green-sky)*weight[..., None]
                    assert abs(crop(j)-expected).max() <= 4, (pose, j, "permission field")


def verify_affine_stack(rom, root, software):
    # Each pair changes the source transform by a fraction of a texel.
    # Compare window permissions against the same enhanced source unmasked.
    def mark(phase, pose):
        return lcd(root, 13 + 16*phase + 8*pose)[224:480, 288:544]

    if rom == "rotation":
        verify_affine_windows(mark)

    phases = (11, 12, 16, 22, 34, 35, 36) if rom == "rotation" else (21, 22, 23)
    for phase in phases:
        a, b = (mark(phase, pose) for pose in (0, 1))
        moving = abs(a-b).max(2) > 4
        assert moving.any(), (rom, phase, "lost transform")
        if phase == 35:
            # An unfiltered binary sprite also moves, but only along the
            # silhouette. Check fractional samples on both sides of WIN0.
            assert min(moving[:, :128].sum(), moving[:, 128:].sum()) > 70, phase
        if rom == "extra" or phase in (16, 35):
            for pose, image in enumerate((a, b)):
                ref = lcd(software, 13+16*phase+8*pose)[56:120, 72:136]
                flat = np.logical_and.reduce([
                    (ref == np.roll(ref, (x, y), (0, 1))).all(2)
                    for x in range(-2, 3) for y in range(-2, 3)])
                error = abs(image.reshape(64, 4, 64, 4, 3).mean((1, 3)) - ref)
                assert error[flat].max() <= 10, (rom, phase, pose, "ordering or blend")
            if phase != 35:
                # The cutout above the triangle is visible in every ordering.
                # Its geometry should follow the unoccluded control. A
                # precomposed backdrop can change the filtered fringe slightly.
                control = mark(0 if rom == "rotation" else 16, 0)
                corner = np.s_[80:120, 104:160]
                error = abs(a[corner]-control[corner]).mean()
                assert error <= 2, (rom, phase, "native-grid cutout", error)


def verify_hidden(root, software):
    # Use the native centre column as a colour and row-ownership oracle.
    # Filtering can soften the boundary but must not move it by a DS line.
    for sub in (False, True):
        for frame in range(13, 70, 8):
            ref = lcd(software, frame, sub)[74:98, 108]
            actual = lcd(root, frame, sub)[74*4+2:98*4:4, 108*4+2]
            palette = np.unique(ref, axis=0)
            if frame in (13, 21):
                assert np.any(ref[7] != ref[8]), (frame, sub, "missing line 82 reveal")
            distance = np.abs(actual[:, None, :] - palette).sum(axis=2)
            assert np.array_equal(palette[distance.argmin(1)], ref), (frame, sub, "OBJ reveal")
            # A uniform hidden frame has only one reference colour.
            assert np.abs(actual[18] - ref[18]).max() <= 4, (frame, sub, "tile contents")

    with (root / "whole-scene-frame-times-renderer-details.csv").open() as f:
        rows = list(csv.DictReader(f))
    for engine in ("a", "b"):
        key = engine + "_update_sprite_render_count"
        # One reveal and one window change are possible. Count draws rather
        # than wall time so this fails on the old path even on fast GPUs.
        peak = max(int(row[key]) for row in rows if 13 <= int(row["frame"]) <= 69)
        assert 0 < peak <= 2, (engine, "hidden OBJ render count", peak)


def verify_mark(rom, root, software, *, vulkan=False, opengl=False):
    if rom == "hidden":
        return verify_hidden(root, software)
    if rom == "windows":
        return verify_window_neighbors(root)
    if software and rom in ("rotation", "extra") and (vulkan or opengl):
        verify_affine_stack(rom, root, software)
    if opengl and rom in ("rotation", "layers"):
        verify_bitmap_geometry(rom, root)
    if rom == "rotation":
        verify_mosaic(root, software)

    # Compare a pair of transforms with identical software pixels. For static
    # tiles check filtered external coverage separately from the two-colour
    # diagonal inside the disc.
    phases = {
        "ordinary": (0, 1, 2, 16, 17, 18, 19, 20, 29, 30, 43, 44),
        "layers": (0, 1, 2, 3, 4, 7, 9, 10),
        "extra": (3, 8, 9, 14) if software else (3,),
        # Check geometric coverage independently of forced
        # alpha, bitmap material, and 3D priority. R32 is the ordinary
        # coefficient control. R39 exercises both material and 3D.
        "rotation": (29, 30, 31, 32, 38, 39) if vulkan or opengl else (38,),
    }
    for i in phases[rom]:
        sub = rom == "ordinary" and i == 2
        motion = rom == "rotation" or (rom == "extra" and i != 3)
        first = (21 if rom == "layers" else 13) + 16*i
        poses = []
        for pose in (0, 1):
            frame = first + pose*8
            expected = np.array([4 + i%16, 6 + 6*(i//16), 7 + 14*pose])*255/31
            assert np.max(abs(lcd(root, frame, not sub)[16, 16] - expected)) < 6, (rom, frame)
            out = lcd(root, frame, sub)[224:480, 288:544]
            cells = out.reshape(64, 4, 64, 4, 3)
            if not motion:
                # The inner diagonal accounts for about 40 mixed cells.
                mixed = (np.ptp(cells, axis=(1, 3)).max(2) > 4).sum()
                assert mixed > 100, (rom, i, mixed)
                continue
            reference = lcd(software, frame, sub)[56:120, 72:136]
            if pose:
                assert np.array_equal(reference, previous)
            previous = reference
            flat = np.logical_and.reduce([
                (reference == np.roll(reference, (x, y), (0, 1))).all(2)
                for x in range(-2, 3) for y in range(-2, 3)])
            error = abs(cells.mean((1, 3)) - reference).max(2)
            assert error[flat].max() <= 10, (rom, i, error[flat].max())
            poses.append(out)
        if motion:
            moving = (abs(poses[0] - poses[1]).max(2) > 4)
            assert moving.any(), (rom, i, "lost motion")
            if rom == "rotation" and (vulkan or opengl) and i in (29, 30, 31, 38, 39):
                # A filter can move the internal diagonal while leaving a
                # staircase at the silhouette. Count motion along the native
                # mark boundary only. The interior-only control peaks at 42.
                background = (reference == reference[0, 0]).all(2)
                boundary = np.logical_or.reduce([
                    background != np.roll(background, shift, (0, 1))
                    for shift in ((1, 0), (-1, 0), (0, 1), (0, -1))])
                changed = moving.reshape(64, 4, 64, 4).sum((1, 3))[boundary].sum()
                assert changed > 100, (rom, i, "static silhouette", changed)


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("rom", choices=("held", "remap", "ordinary", "layers", "rotation", "extra", "windows", "hidden"))
    parser.add_argument("root", type=Path)
    parser.add_argument("--software", type=Path)
    backend = parser.add_mutually_exclusive_group()
    backend.add_argument("--vulkan", action="store_true", help="also check Vulkan affine sprite materials")
    backend.add_argument("--opengl", action="store_true", help="check OpenGL bitmap sources and sprite materials")
    args = parser.parse_args()
    if args.rom in ("rotation", "remap", "hidden") and not args.software:
        parser.error(f"the {args.rom} control requires --software")
    if args.rom == "held":
        verify_held(args.root)
    elif args.rom == "remap":
        verify_remap(args.root, args.software)
    else:
        verify_mark(args.rom, args.root, args.software, vulkan=args.vulkan, opengl=args.opengl)
