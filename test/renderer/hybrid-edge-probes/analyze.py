"""Validate the probe scenes and measure output changes and OpenGL draw counts."""
import argparse
import csv
import json
from pathlib import Path
from statistics import median

import numpy as np
from PIL import Image

from replay import SCENES


def frame(folder, number, screen):
    path = folder/"capture/exact-frame-captures"/f"frame{number:06}"/f"final-{screen}.png"
    with Image.open(path) as image:
        return np.array(image.convert("RGB"), dtype=np.int16)


def identify(bottom):
    scale = bottom.shape[1]//256

    def bit(column, row):
        return int(bottom[(row*8+4)*scale, (column*8+4)*scale].mean() > 128)

    phases = [i for i in range(8) if bit(i, 0)]
    if len(phases) != 1:
        raise ValueError(f"Invalid guest phase stamp {phases}")
    return phases[0], bit(9, 0), sum(bit(i, 1)<<i for i in range(32))


def image_diff(first, second):
    delta = np.max(np.abs(first-second), axis=2)
    return {"pixels": int(np.count_nonzero(delta)), "gt8": int(np.count_nonzero(delta>8)), "max": int(delta.max())}


def crop(image, x0, y0, x1, y1):
    scale = image.shape[1]//256
    return image[y0*scale:y1*scale, x0*scale:x1*scale]


def triangle_edges(image):
    white_rows = np.min(image[(42,54,66,78,90,102), :, :], axis=2)>245
    return [int(np.flatnonzero(row)[0]) for row in white_rows]


def triangle_edge_diff(native, software):
    white = np.min(software,axis=2)>245
    padded = np.pad(white,1)
    height, width = white.shape
    near_boundary = np.zeros_like(white)
    for y in range(3):
        for x in range(3):
            near_boundary |= padded[y:y+height,x:x+width] != white
    return int(np.count_nonzero((native != software).any(axis=2) & ~near_boundary))


def fixture_controls(root):
    affine = root/"affine-windows/software/native"
    batching = root/"scanline-batching/software/native"
    rectangle, _ = load(affine,0,0)
    indexed, _ = load(affine,4,0)
    first_mask, _ = load(affine,1,0)
    second_mask, _ = load(affine,1,1)
    backdrop = first_mask[100,45]
    # The rectangular window is separate. These points cross the moving mask,
    # its hole and the backdrop while the artwork's transform stays constant.
    if not (np.array_equal(first_mask[99,84], backdrop) and
            not np.array_equal(first_mask[99,107], backdrop) and
            np.array_equal(second_mask[99,107], backdrop) and
            not np.array_equal(second_mask[99,181], backdrop)):
        raise ValueError("Guest OBJ mask or its moving hole did not render as intended")
    if not np.array_equal(rectangle,indexed):
        raise ValueError("Indexed bitmap and tiled affine controls use different source pixels")
    mixed, _ = load(batching,2,0)
    # Find the left edge of the untextured white triangle in successive bands.
    edges = triangle_edges(mixed)
    if not all(abs(b-a) >= 22 for a,b in zip(edges,edges[1:])):
        raise ValueError(f"Guest 3D scroll did not move the triangle in alternating bands: {edges}")
    rect_blend, _ = load(batching,0,0)
    palette_write, _ = load(batching,5,0)
    affected_rows = np.where((rect_blend != palette_write).any(axis=(1,2)))[0]
    if not len(affected_rows) or affected_rows[0] != 96:
        raise ValueError(f"Mid-frame palette write did not first change row 96: {affected_rows}")
    return {"tiledAndBitmapIdentical": True, "objMaskAndHoleConfirmed": True,
            "software3DLeftEdges": edges, "paletteFirstChangedRow": int(affected_rows[0])}


def load(folder, phase, pose):
    number = phase*40+(14,34)[pose]
    identity = identify(frame(folder, number, "bottom"))
    if identity[:2] != (phase,pose):
        raise ValueError(f"Unmatched guest frame in {folder} at {number}: {identity}")
    return frame(folder, number, "top"), f"{identity[2]:08x}"


def draws(folder, phase):
    path = folder/"capture/whole-scene-frame-times-renderer-details.csv"
    with path.open(encoding="utf-8-sig", newline="") as stream:
        rows = [r for r in csv.DictReader(stream) if 40*phase+10 <= int(r["frame"]) <= 40*phase+33]
    fields = {"partial": "a_update_partial_composite_count", "prepass": "a_native_prepass_count",
              "exact": "a_native_exact_final_count"}
    if len(rows) != 24 or any(field not in rows[0] for field in fields.values()):
        raise ValueError(f"Missing draw counts in {path}")
    return {name: median(int(r[field]) for r in rows) for name,field in fields.items()}


def check_windowed_affine(scene, pose, base, on, metrics):
    if scene == "obj-window":
        if not metrics["rotationOnVsOff"]["gt8"] or metrics["hole"]["pixels"] or metrics["outside"]["pixels"]:
            raise ValueError(f"Affine filter missed the sprite mask or crossed its coverage in {base}")
    elif scene == "indexed-bitmap":
        tiled, _ = load(base/"hybrid-on", 0, pose)
        if not metrics["rotationOnVsOff"]["gt8"] or not np.array_equal(tiled, on):
            raise ValueError(f"Indexed and tiled affine colours differ in {base}")
    elif scene == "alpha" and not metrics["blended"]["gt8"]:
        raise ValueError(f"Affine filter missed the blended region in {base}")
    elif scene == "steep-and-cut" and (metrics["steep"]["pixels"] or not metrics["gentle"]["gt8"]):
        raise ValueError(f"Affine filter changed the steep region or missed the gentle region in {base}")


def analyze(root, split, batched, require_native_capture=False, require_windowed_affine=False):
    result = {"fixtureControls": fixture_controls(root)}
    # capture-alpha has its own verifier and 32-frame schedule.
    for kind in ("affine-windows", "scanline-batching"):
        scenes = SCENES[kind]
        result[kind] = {}
        for phase, scene in enumerate(scenes):
            entry = {"poses": []}
            for pose in range(2):
                profile_root = root/kind
                software, signature = load(profile_root/"software/native", phase, pose)
                profiles = {"software": {"nativeCapture": signature}}
                for backend in ("classic", "compute", "vulkan"):
                    base = profile_root/backend
                    native, native_signature = load(base/"native", phase, pose)
                    off, off_signature = load(base/"hybrid-off", phase, pose)
                    on, on_signature = load(base/"hybrid-on", phase, pose)
                    regions = {}
                    if kind == "affine-windows" and scene == "obj-window":
                        hole = 84 if pose == 0 else 158
                        regions = {"hole": (hole-2,97,hole+2,101), "outside": (225,62,250,116)}
                    if kind == "affine-windows" and scene == "alpha":
                        regions = {"blended": (22,20,116,172), "unblended": (140,20,234,172)}
                    if kind == "affine-windows" and scene == "steep-and-cut":
                        regions = {"steep": (22,20,234,70), "gentle": (22,82,234,116), "cut": (22,126,234,130)}
                    metrics = {"nativeVsSoftware": image_diff(native, software),
                               "nativeUpperSixVsSoftware": image_diff(native>>2, software>>2),
                               "rotationOnVsOff": image_diff(on, off),
                               "nativeCapture": native_signature, "rotationOffCapture": off_signature,
                               "rotationOnCapture": on_signature}
                    if scene == "3d-scroll":
                        metrics["native3DLeftEdges"] = triangle_edges(native)
                        metrics["nativeChangesAwayFrom3DEdge"] = triangle_edge_diff(native,software)
                    if "capture" in scene and pose == 1:
                        if "00000000" in (signature,native_signature,off_signature,on_signature):
                            raise ValueError(f"Missing guest capture signature in {base}, {scene}")
                        if require_native_capture and {native_signature, off_signature, on_signature} != {signature}:
                            raise ValueError(f"Guest capture differs from software in {base}, {scene}")
                        for profile,key in (("4x-scaler-disabled", "scalerDisabled4xCapture"),
                                            ("hybrid-capture-option-off", "captureOptionOffSignature")):
                            if (base/profile/"completed.json").exists():
                                _, metrics[key] = load(base/profile, phase, pose)
                    metrics.update({name:image_diff(crop(on,*roi),crop(off,*roi)) for name,roi in regions.items()})
                    if kind == "affine-windows" and require_windowed_affine:
                        check_windowed_affine(scene, pose, base, on, metrics)
                    if kind == "scanline-batching" and split and batched and backend != "vulkan":
                        split_image, split_signature = load(split/kind/backend/"hybrid-on", phase, pose)
                        batch_image, batch_signature = load(batched/kind/backend/"hybrid-on", phase, pose)
                        metrics["batchedVsSplit"] = image_diff(batch_image, split_image)
                        number = phase*40+(14,34)[pose]
                        metrics["batchedVsSplitBottom"] = image_diff(
                            frame(batched/kind/backend/"hybrid-on",number,"bottom"),
                            frame(split/kind/backend/"hybrid-on",number,"bottom"))
                        metrics["batchCaptureSignatures"] = [split_signature,batch_signature]
                    profiles[backend] = metrics
                entry["poses"].append(profiles)
            if kind == "scanline-batching" and split and batched:
                entry["draws"] = {backend: {"split":draws(split/kind/backend/"hybrid-on",phase),
                                            "batched":draws(batched/kind/backend/"hybrid-on",phase)}
                                  for backend in ("classic", "compute")}
            result[kind][scene] = entry
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--split", type=Path)
    parser.add_argument("--require-native-capture", action="store_true", help="Require all guest capture signatures to match software")
    parser.add_argument("--require-windowed-affine", action="store_true", help="Check enhanced coverage and equivalent bitmap colours")
    args = parser.parse_args()
    result = analyze(args.root, args.split, args.root if args.split else None, args.require_native_capture, args.require_windowed_affine)
    (args.root/"measurements.json").write_text(json.dumps(result,indent=2)+"\n")
