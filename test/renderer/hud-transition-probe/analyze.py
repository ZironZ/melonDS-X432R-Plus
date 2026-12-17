"""Verify the native witness and measure unchanged HUD pixels by presentation phase."""
import argparse
import csv
import hashlib
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

phase_names = ["2d", "hidden-layer", "visible-3d", "after-3d",
               "affine-2d", "after-affine", "occluded-3d", "after-occlusion"]
anchors = dict(zip(phase_names, range(16,320,40)))
regions = dict(tile=(20,20,60,60), sprite=(20,84,60,124),
               witness=(144,44,242,153), bottom=(0,0,256,192))
route_names = ["unobserved", "other", "endpoint", "selector", "fallback-only", "foreground-only",
               "history", "black-as-fallback", "direct", "native-upscale", "physical-native",
               "strict-affine", "capture-presentation"]

def image(folder, frame, side):
    path=folder/"capture/exact-frame-captures"/f"frame{frame:06d}"/f"final-{side}.png"
    with Image.open(path) as im:
        return np.array(im.convert("RGB"))

def crop(arr, box):
    scale=arr.shape[1]//256
    x0,y0,x1,y1=(x*scale for x in box)
    return arr[y0:y1,x0:x1]

def diff(expected, actual):
    d=np.max(np.abs(expected.astype(np.int16)-actual.astype(np.int16)),axis=2)
    return dict(changed=int((d>0).sum()), over4=int((d>4).sum()), over16=int((d>16).sum()),
                max=int(d.max()), pixels=int(d.size))

def route_rows(folder):
    csv_path=folder/"capture/hybrid-demand.csv"
    frames={}
    if not csv_path.exists():
        return frames
    with csv_path.open(newline="",encoding="utf-8-sig") as f:
        for raw in csv.DictReader(f):
            row={k:int(v) for k,v in raw.items()}
            if row["lcd"]!=0:
                continue
            frame=frames.setdefault(row["frame"],dict(routes={}, simpleRows=0, endpointRows=0))
            count=row["end"]-row["first"]
            role=route_names[row["route"]]
            frame["routes"][role]=frame["routes"].get(role,0)+count
            frame["simpleRows"]+=count*row["legacy_wins_base"]
            if row["presentation"]&3:
                frame["endpointRows"]+=count
    return frames

def analyze(folder, native_folder, observer_folder=None):
    output=folder/"analysis.json"
    selected = ["vk","vk-simple-off","vk-rotation-off","vk-stack","compute","compute-simple-off",
                "compute-rotation-off","compute-stack","classic"]
    metadata={}
    for f in [native_folder]+[folder/p for p in selected if (folder/p/"completed.json").exists()]:
        metadata[f.name]=json.loads((f/"completed.json").read_text(encoding="utf-8"))
    frames=metadata["native"]["frames"]
    native={f:image(native_folder,f,"top") for f in frames}
    base=native[anchors["2d"]]
    bottom=image(native_folder,anchors["2d"],"bottom")
    for area in ("tile","sprite"):
        assert len(np.unique(crop(base,regions[area]).reshape(-1,3),axis=0))>=3,(area,"missing native HUD")
    assert len(np.unique(bottom.reshape(-1,3),axis=0))>=3,"missing bottom control HUD"
    for f in frames:
        for area in ("tile","sprite"):
            assert np.array_equal(crop(native[f],regions[area]),crop(base,regions[area])),(f,area)
        assert np.array_equal(image(native_folder,f,"bottom"),bottom),(f,"bottom")
    for phase,f in anchors.items():
        changed=diff(base,native[f])["changed"]
        if phase in ("visible-3d","affine-2d"):
            assert changed>100,(f,phase,"missing witness")
        else:
            assert changed==0,(f,phase,"unintended native difference",changed)
    def signature(im):
        return hashlib.sha256(im.tobytes()).hexdigest()
    known={signature(native[anchors[p]]):p for p in ("2d","visible-3d","affine-2d")}
    witness={f:known.get(signature(native[f]),"transition") for f in frames}
    report=dict(provenance=metadata,native_displayed=witness,anchor_frames=anchors,bounds=regions,profiles={})
    for profile in selected:
        if profile not in metadata:
            continue
        d=folder/profile
        top0=image(d,anchors["2d"],"top")
        bottom0=image(d,anchors["2d"],"bottom")
        routes=route_rows(d)
        results={}
        for f in frames:
            top=image(d,f,"top")
            bottom=image(d,f,"bottom")
            results[f]={k:diff(crop(top0,box),crop(top,box)) for k,box in regions.items() if k!="bottom"}
            if f in anchors.values():
                expanded=np.repeat(np.repeat(native[f],4,axis=0),4,axis=1)
                for name in ("tile","sprite"):
                    results[f][name]["nearestRGB6"] = int(
                        ((crop(top,regions[name])>>2)==(crop(expanded,regions[name])>>2)).all(2).sum())
            results[f]["bottom"]=diff(bottom0,bottom)
            if f in routes:
                results[f]["route"]=routes[f]
        report["profiles"][profile]={"frames":results,"phases":{p:results[f] for p,f in anchors.items()}}
        if observer_folder is not None and (observer_folder/profile/"completed.json").exists():
            probe=observer_folder/profile
            observed=json.loads((probe/"completed.json").read_text(encoding="utf-8"))
            assert observed["rom"]==metadata[profile]["rom"] and observed["revision"]==metadata[profile]["revision"]
            for f in frames:
                for side in ("top","bottom"):
                    assert np.array_equal(image(d,f,side),image(probe,f,side)),("trace changed pixels",profile,f,side)
            rows={}
            for line in (probe/"run.log").read_text(encoding="utf-8",errors="replace").splitlines():
                if not line.startswith("[hud-route] "):
                    continue
                row=dict(word.split("=") for word in line.split()[1:])
                # On this boot-from-power-on probe the renderer presents
                # guest draw N at replay index N-1.
                rows[int(row.pop("guest"))-1]=row
            report["profiles"][profile]["observed"]={phase:rows[f] for phase,f in anchors.items()}
        print(profile, {p: (results[f]["tile"]["over4"],results[f]["sprite"]["over4"],
                            results[f]["bottom"]["over4"]) for p,f in anchors.items()})
    output.write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")

    picks=["vk","vk-simple-off","compute","compute-simple-off","vk-stack","compute-stack"]
    picks=[p for p in picks if p in report["profiles"]]
    if not picks:
        return
    show=["2d","visible-3d","affine-2d","occluded-3d"]
    preview=Image.new("RGB",(140+340*len(show),28+180*len(picks)), "#20232a")
    labels=ImageDraw.Draw(preview)
    for j,phase in enumerate(show):
        labels.text((148+340*j,9),phase,fill="white")
    for i,p in enumerate(picks):
        labels.text((7,36+180*i),p,fill="white")
        for j,phase in enumerate(show):
            im=image(folder/p,anchors[phase],"top")
            for box,offset in (("tile",0),("sprite",168)):
                preview.paste(Image.fromarray(crop(im,regions[box])),(140+340*j+offset,28+180*i))
    preview.save(folder/"hud-comparison.png")

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("artifacts",type=Path)
    parser.add_argument("--scaler",type=int,default=4)
    parser.add_argument("--observer",type=Path)
    args=parser.parse_args()
    analyze(args.artifacts/f"scaler-{args.scaler}",args.artifacts/"scaler-4/native",
            args.observer/f"scaler-{args.scaler}" if args.observer else None)
