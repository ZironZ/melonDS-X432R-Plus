"""Verify that the ordinary sprite retains one outline through an affine sweep."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image

from replay import marker_control, marker_sweep, moving_period


def frame(folder, index):
    path = folder / 'capture/exact-frame-captures' / f'frame{index:06d}' / 'final-bottom.png'
    with Image.open(path) as image:
        pixels = np.asarray(image.convert('RGB'), dtype=np.int16)
    assert pixels.shape == (768, 1024, 3), (folder, index, pixels.shape)
    stamp = sum(1 << i for i in range(10) if pixels[172*4, (180+8*i)*4].mean() > 160)
    return pixels[92*4:100*4, 124*4:132*4], stamp


def check(folder):
    first, _ = frame(folder, marker_sweep.start)
    red = first[:, :, 0]
    solid = int(red.max())
    assert solid >= 240, (folder, 'expected solid red marker')
    mixed_edge = (red > 12) & (red < solid-12)
    assert mixed_edge.sum() >= 100, (folder, 'marker was not reconstructed')
    max_error = mixed = 0
    for index in marker_sweep:
        pixels, stamp = frame(folder, index)
        assert stamp < moving_period, (folder, index, stamp)
        assert np.array_equal(pixels[:, :, 0], red), (folder, index, 'fixed marker outline changed')
        assert not (pixels[:, :, 2][red == solid] > 12).any(), (folder, index, 'blue leaked through solid red')
        if index not in marker_control:
            continue
        blue_only, control_stamp = frame(folder, index+2*moving_period)
        assert control_stamp == stamp+512, (folder, index, 'disc control pose differed')
        blue = blue_only[:, :, 2]
        exposed = mixed_edge & (blue > 25)
        assert exposed.any(), (folder, index, 'no overlap at a soft edge')
        # Undo final RGB6-to-RGB8 expansion. Allow one step for measuring
        # coverage via quantized red and one for the final blue resolve.
        expected = (blue[exposed] >> 2) * (1-(red[exposed] >> 2)/(solid >> 2))
        error = np.abs((pixels[:, :, 2][exposed] >> 2)-expected)
        assert error.max() <= 2, (folder, index, 'blue did not fill remaining coverage', error.max())
        mixed += int(exposed.sum())
        max_error = max(max_error, float(error.max()))
    return dict(stableFrames=len(marker_sweep), partialEdgePixels=int(mixed_edge.sum()),
                mixedSamples=mixed, maxBlueErrorRGB6=round(max_error, 3))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path, help='the scaler directory from replay.py --marker-overlap')
    args = parser.parse_args()
    results = {backend: check(args.directory / backend) for backend in ('vk', 'compute')}
    (args.directory / 'marker-overlap-report.json').write_text(json.dumps(results, indent=2)+'\n', encoding='utf-8')
    print(json.dumps(results, indent=2))
