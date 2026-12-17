"""Check Vulkan's bounded affine handoff against a pre-change replay."""
import argparse
from itertools import product
import json
from pathlib import Path

import numpy as np
from PIL import Image


def pixels(folder, frame, lcd="top"):
    name = f"capture/exact-frame-captures/frame{frame:06d}/final-{lcd}.png"
    with Image.open(folder/name) as im:
        return np.array(im.convert("RGB"), dtype=np.int16)


def region(im, x0, y0, x1, y1):
    return im[4*y0:4*y1, 4*x0:4*x1]


def verify(before, after):
    old = before/"vk"
    fixed = after/"vk"
    record = json.loads((fixed/"completed.json").read_text())
    assert record["rom"] == json.loads((old/"completed.json").read_text())["rom"]
    frames = record["frames"]
    baseline = pixels(fixed, 16)
    for frame in frames:
        assert np.array_equal(pixels(old,frame,"bottom"),pixels(fixed,frame,"bottom")), (frame,"other LCD")
        prior, current = pixels(old,frame), pixels(fixed,frame)
        if not 161 <= frame <= 200:
            assert np.array_equal(prior,current), (frame,"non-affine frame")
        else:
            assert np.array_equal(region(baseline,12,12,70,130),region(current,12,12,70,130)), (frame,"HUD")
    if (after/"compute/completed.json").exists():
        for frame, lcd in product(frames, ("top","bottom")):
            assert np.array_equal(pixels(before/"compute",frame,lcd),pixels(after/"compute",frame,lcd)), (frame,lcd)

    # Do not accept a stable HUD by falling back on the entire LCD. Compare
    # the visible enhanced marker and its colored fringes with the old route.
    prior = region(pixels(old,176),153,74,245,167)
    current = region(pixels(fixed,176),153,74,245,167)
    coverage = (np.abs(prior-baseline[0,0]).max(2)>8)
    assert coverage.sum()>100 and np.array_equal(prior[coverage],current[coverage]), "marker changed"
    result = dict(enhancedMarkerPixels=int(coverage.sum()), hudCheckpoints=sum(161<=f<=200 for f in frames))
    if (after/"vk-rotation-off/completed.json").is_file():
        off = region(pixels(after/"vk-rotation-off",176),153,74,245,167)
        result["markerOver4VsRotationOff"] = int((np.abs(current-off).max(2)>4).sum())
        assert result["markerOver4VsRotationOff"]>100
    change = np.abs(pixels(fixed,176)-baseline).max(2)
    # A fixed perimeter outside the marker's footprint, not inferred from
    # changed pixels, also passes if the flat-color rounding is eliminated.
    collar = np.concatenate([change[320:331,640:964].flatten(),change[633:645,640:964].flatten(),
                              change[320:644,640:652].flatten(),change[320:644,952:964].flatten()])
    result["flatCollarMax"] = int(collar.max())
    assert collar.max()<=1, "unexpected visible copy boundary in the flat collar"
    return result


def verify_overlap(before, after):
    before, after = before/"vk", after/"vk"
    inputs = json.loads((after/"completed.json").read_text())
    assert inputs["rom"] == json.loads((before/"completed.json").read_text())["rom"]
    quiet = region(pixels(before,16),12,70,70,130)
    active = region(pixels(before,176),12,70,70,130)
    assert (np.abs(quiet-active).max(2)>4).sum()>100, "missing overlap witness"
    for frame, lcd in product(inputs["frames"], ("top","bottom")):
        assert np.array_equal(pixels(before,frame,lcd),pixels(after,frame,lcd)), (frame,lcd,"overlap fallback")
    return 2*len(inputs["frames"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before",type=Path,help="Replay directory containing vk and optionally compute")
    parser.add_argument("after",type=Path,help="Matching candidate replay directory")
    parser.add_argument("--overlap",action="store_true",help="Compare the rejected overlap variant instead")
    opts = parser.parse_args()
    stats = {"unchangedOverlapImages":verify_overlap(opts.before,opts.after)} if opts.overlap else verify(opts.before,opts.after)
    (opts.after/"localized-regression.json").write_text(json.dumps(stats,indent=2)+"\n",encoding="utf-8")
    print(json.dumps(stats))
