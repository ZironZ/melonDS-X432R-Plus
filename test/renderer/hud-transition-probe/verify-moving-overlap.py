"""Check HUD stability and overlap ownership from a matched moving-OBJ replay."""
import argparse
from functools import lru_cache
import json
from math import ceil
from pathlib import Path

import numpy as np
from PIL import Image

from replay import moving_checkpoints, moving_native_offset, moving_period

PANEL = (104, 72, 152, 112)
HUD = (12, 20, 60, 55)
PAIR = {'Vulkan': 'vk', 'Classic': 'classic', 'Compute': 'compute'}
# Bound the entire 32-square source, not just the visible cutout in the
# software frame. The inverse of the fixture's 8.8 matrix gives its screen
# extent. Include three native pixels for the subpixel/half-open bounds and
# the supported path's 12-pixel filter collar.
SOURCE_RADIUS = ceil(16*256*(239+92)/(239*239+92*92))
SPRITE_REGION_RADIUS = SOURCE_RADIUS+3+12


@lru_cache(maxsize=40)
def image(folder, frame, lcd):
    path = folder / 'capture/exact-frame-captures' / f'frame{frame:06d}' / f'final-{lcd}.png'
    with Image.open(path) as im:
        return np.asarray(im.convert('RGB'), dtype=np.uint8)


def crop(im, rect, scale=1):
    x0, y0, x1, y1 = rect
    return im[y0*scale:y1*scale, x0*scale:x1*scale]


def stamp(im, scale):
    # Decode a native tile for each bit, well away from the shape and HUD.
    return sum((1<<i) for i in range(9) if im[172*scale, (180+8*i)*scale].mean()>160)


def differ(a, b):
    return np.max(np.abs(a.astype(np.int16)-b.astype(np.int16)), axis=2)


def native_checks(native):
    poses = {}
    counts = {}
    for f in moving_checkpoints:
        n = f+moving_native_offset
        top = image(native,n,'top')
        opaque = image(native,n,'bottom')
        repeat = image(native,n+moving_period,'top')
        clear = image(native,n+moving_period,'bottom')
        tick = stamp(top, 1)
        assert tick==stamp(opaque,1) and tick<112, (f,'first take')
        assert stamp(repeat,1)==tick+256==stamp(clear,1), (f,'second take')
        assert np.array_equal(top[:168],repeat[:168]), (f,'paired motion')
        poses[f] = tick
        source = crop(opaque,PANEL).astype(np.uint16)>>2
        under = crop(clear,PANEL).astype(np.uint16)>>2
        expected = (source+under)>>1
        got = crop(top,PANEL).astype(np.uint16)>>2
        assert np.array_equal(expected,got), (f,'native 8/16 + 8/16 RGB6 equation')
        # A whole enhanced sprite pasted over the HUD would overwrite the
        # alpha operation and escape the opaque panel. Count native witnesses.
        marker = np.any(under!=(clear[0,0]>>2),axis=2)
        counts[f] = dict(pose=tick, markerUnderPanel=int(marker.sum()),
                         wrongUnblendedAlphaPixels=int(np.count_nonzero(marker & np.any(under!=got,axis=2))),
                         wrongUnoccludedPixels=int(np.count_nonzero(marker & np.any(source!=under,axis=2))))
    assert not counts[moving_checkpoints[0]]['markerUnderPanel']
    assert not counts[moving_checkpoints[-1]]['markerUnderPanel']
    assert max(c['wrongUnblendedAlphaPixels'] for c in counts.values())>=200
    assert max(c['wrongUnoccludedPixels'] for c in counts.values())>=200
    return poses, counts


def fixed_native_interior(ref, margin=3):
    # Do not judge fractional edge coverage against a binary DS raster.
    # Qualify only samples whose entire 7x7 native neighborhood agrees.
    h,w = ref.shape[:2]
    same = np.zeros((h,w),dtype=bool)
    center = ref[margin:-margin,margin:-margin]
    all_same = np.ones(center.shape[:2],dtype=bool)
    for y in range(2*margin+1):
        for x in range(2*margin+1):
            all_same &= (ref[y:y+h-2*margin,x:x+w-2*margin]==center).all(2)
    same[margin:-margin,margin:-margin] = all_same
    return same


def backend_checks(root, name, native, poses):
    on, off = root/name, root/(name+'-rotation-off')
    results = {}
    for lcd in ('top','bottom'):
        fixed = crop(image(off,moving_checkpoints[0],lcd),HUD,4)
        idle = crop(image(native,moving_checkpoints[0]+moving_native_offset,lcd),PANEL)>>2
        idle = np.repeat(np.repeat(idle,4,axis=0),4,axis=1)
        records = {}
        for frame,tick in poses.items():
            a,b = image(on,frame,lcd),image(off,frame,lcd)
            assert stamp(a,4)==tick==stamp(b,4), (name,frame,lcd,tick,stamp(a,4),stamp(b,4))
            assert stamp(image(on,frame+moving_period,lcd),4)==tick+256
            assert stamp(image(off,frame+moving_period,lcd),4)==tick+256
            delta = differ(a,b)
            n = frame+moving_native_offset
            ref = image(native,n,lcd)
            interior = fixed_native_interior(ref)
            panel_marker = np.any(image(native,n+moving_period,'bottom')!=ref[0,0],axis=2)
            # The clear control also witnesses the expected moving region
            # even when the marker is hidden by the opaque panel.
            my,mx = np.where(panel_marker[60:138])
            outside = delta.copy()
            marker_crop = np.zeros((0,0),dtype=np.int16)
            if mx.size:
                my+=60
                marker_crop = crop(delta,(mx.min(),my.min(),mx.max()+1,my.max()+1),4)
                x = 48+2*(tick-20)
                radius=SPRITE_REGION_RADIUS
                outside[(96-radius)*4:(96+radius)*4,max(x-radius,0)*4:min(x+radius,256)*4] = 0
            interior = crop(interior & panel_marker,PANEL)
            mask = np.repeat(np.repeat(interior,4,axis=0),4,axis=1)
            # Native RGB6 floor is stable even if the presentation expands
            # those six bits back to eight with different low bits.
            oracle = np.repeat(np.repeat(crop(ref,PANEL)>>2,4,axis=0),4,axis=1)
            displayed = crop(a,PANEL,4)>>2
            on_flat = differ(displayed,oracle)[mask]
            off_flat = differ(crop(b,PANEL,4)>>2,oracle)[mask]
            backdrop_only = mask & (differ(displayed,idle)<=1) & (differ(oracle,idle)>2)
            localized = b.copy()
            collar = np.array([], dtype=np.int16)
            if 20<=tick<=100:
                # Offline comparison only. Keep the finished-screen filter
                # outside the shape's conservative envelope. Inside use the
                # fully composited image, not its independently shaded sprite.
                x = 48+2*(tick-20)
                rect = (max(0,x-34), 62, min(256,x+34), 130)
                x0,y0,x1,y1 = rect
                localized[y0*4:y1*4,x0*4:x1*4] = crop(a,rect,4)
                edge = crop(delta,rect,4)
                collar = np.concatenate((edge[:4].flatten(),edge[-4:].flatten(),edge[:,:4].flatten(),edge[:,-4:].flatten()))
                assert np.array_equal(crop(localized,rect,4),crop(a,rect,4))
            assert np.array_equal(crop(localized,HUD,4),crop(b,HUD,4))
            records[frame] = dict(
                onVsOffOver4=int((delta>4).sum()), panelOnVsOffOver4=int((crop(delta,PANEL,4)>4).sum()),
                movingRegionOnVsOffOver4=int((marker_crop>4).sum()),
                outsideMovingRegionOnVsOff=int(np.count_nonzero(outside)),
                hudOnVsIdleOver4=int((differ(crop(a,HUD,4),fixed)>4).sum()),
                hudOnVsIdleChanged=int(np.count_nonzero(differ(crop(a,HUD,4),fixed))),
                hudOffVsIdleOver4=int((differ(crop(b,HUD,4),fixed)>4).sum()),
                localizedHardCutCollarOver4=int((collar>4).sum()),
                overlapInteriorPixels=int(mask.sum()), onInteriorOver2RGB6=int((on_flat>2).sum()),
                offInteriorOver2RGB6=int((off_flat>2).sum()), onBackdropOnlyInsteadOfMarker=int(backdrop_only.sum()))
        results[lcd] = records
    return results


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('scaler_directory', type=Path)
    cli.add_argument('--native', type=Path, help='Use a previously recorded aligned native profile')
    cli.add_argument('--backends', nargs='+', choices=PAIR, default=list(PAIR))
    cli.add_argument('--require-correct-enhanced', nargs='+', choices=PAIR,
                     help='Fail if a candidate loses or misblends any sampled flat overlap interiors')
    cli.add_argument('--require-localized', nargs='+', choices=PAIR,
                     help='Require a stable HUD and localized, visibly enhanced motion')
    args = cli.parse_args()
    root = args.scaler_directory
    native = args.native or root/'native'
    profiles = [PAIR[name]+suffix for name in args.backends for suffix in ('','-rotation-off')]
    records = [json.loads((p/'completed.json').read_text(encoding='utf-8')) for p in (native,*(root/name for name in profiles))]
    assert len({(r['exe'],r['rom'],r['revision']) for r in records})==1, 'mixed replay inputs'
    assert len({r['scaler'] for r in records[1:]})==1, 'mixed enhanced scalers'
    poses,witnesses = native_checks(native)
    results = {name: backend_checks(root,PAIR[name],native,poses) for name in args.backends}
    classic_compute_same = None
    if 'Classic' in results and 'Compute' in results:
        classic_compute_same = {lcd: {state: all(np.array_equal(
            image(root/('classic'+state),f,lcd), image(root/('compute'+state),f,lcd)) for f in moving_checkpoints)
            for state in ('','-rotation-off')} for lcd in ('top','bottom')}
    report = dict(nativeFrameOffset=moving_native_offset,native=witnesses, backends=results, classicComputeExact=classic_compute_same)
    (root/'moving-overlap-report.json').write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8')
    print(f"Native alpha and ownership checked at {len(witnesses)} matched poses")
    for key,values in results.items():
        for lcd,frames in values.items():
            print(key,lcd,{field:max(row[field] for row in frames.values()) for field in next(iter(frames.values()))})
    if classic_compute_same is not None:
        print('Classic/Compute exact:',classic_compute_same)
    for backend in args.require_correct_enhanced or ():
        for lcd,frames in results[backend].items():
            errors = {f:r['onInteriorOver2RGB6'] for f,r in frames.items() if r['onInteriorOver2RGB6']}
            assert not errors, (backend,lcd,'enhanced overlap interior failed',errors)
    for backend in args.require_localized or ():
        for lcd,frames in results[backend].items():
            assert all(not r['hudOnVsIdleChanged'] for r in frames.values()), (backend,lcd,'HUD changed')
            assert all(not r['outsideMovingRegionOnVsOff'] for r in frames.values()), (backend,lcd,'unrelated pixel changed')
            assert max(r['movingRegionOnVsOffOver4'] for r in frames.values())>100, (backend,lcd,'no moving enhancement')


if __name__=='__main__':
    main()
