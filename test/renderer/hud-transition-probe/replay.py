"""Capture stock renderer output for the HUD transition ROM."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tomllib

root = Path(__file__).resolve().parents[3]
spec = importlib.util.spec_from_file_location("benchmark_assets", root / "tools/benchmark-renderers.py")
assets = importlib.util.module_from_spec(spec)
spec.loader.exec_module(assets)

profiles = dict(
    native=(0, 4, False, False),
    vk=(3, 4, True, True),
    **{"vk-simple-off": (3, 4, False, True), "vk-rotation-off": (3, 4, True, False),
       "vk-stack": (3, 0, False, True), "compute": (2, 4, True, True),
       "compute-simple-off": (2, 4, False, True), "compute-rotation-off": (2, 4, True, False),
       "compute-stack": (2, 0, False, True), "classic": (1, 4, True, True)},
)
transition_profiles = tuple(profiles)
profiles['classic-rotation-off'] = (1, 4, True, False)
phase_frames = 40
# Sample each plateau. The exact-frame numbering can be shifted by one
# relative to the guest vblank, so also keep a bounded boundary window.
transition_checkpoints = sorted({phase_frames*i+16 for i in range(8)} |
                                {phase_frames*i+j for i in range(1,8) for j in (-2,-1,0,1,2)})
moving_period = 112
moving_native_offset = -2 # Exported native LCDs are two guest poses ahead of the enhanced LCDs.
moving_checkpoints = (8, 18, 21, 28, 34, 38, 39, 40, 41, 43, 47, 51, 55, 59, 63,
                      67, 71, 75, 77, 78, 79, 80, 86, 94, 108)
marker_sweep = range(33, 94)
marker_control = (53, 56, 60, 62, 66)

def json_file(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")

def make_config(renderer, mode, simple, rotation, algorithm):
    def boolean(flag):
        return str(flag).lower()
    return f"""[Emu]
ConsoleType = 0
ExternalBIOSEnable = false
DirectBoot = true

[3D]
Renderer = {renderer}
SharedSettingsVersion = 1

[3D.GL]
ScaleFactor = {1 if renderer==0 else 4}
TextureScaling = false
TextureAnisotropy = 1
WholeScene2DScale = {boolean(renderer != 0)}
WholeScene2DScaleAlgorithm = {algorithm}
WholeScene2DScaleMode = {mode}
WholeScene2DScaleFragmentationFallback = 0
WholeScene2DScaleExactFinalFallback = false
WholeScene2DScaleForegroundOverlay = false
WholeScene2DScaleDebugTint = false
WholeScene2DScaleCaptureBacked = false
WholeScene2DScaleHybridForeground2DBase = true
WholeScene2DScaleHybridCleanLegacyCandidate = {boolean(simple)}
WholeScene2DScaleHybridStrictAffineHighRes = {boolean(rotation)}
WholeScene2DScaleHybridStrictAffineSourceEnhancement = true
WholeScene2DScaleHybridStrictAffineTopTextBG = true
WholeScene2DScaleHybridStrictAffineConnectedSources = true
WholeScene2DScaleHybridStrictAffineOpaqueAssemblies = true
WholeScene2DScaleHybridStrictAffineMaskedOBJMLAA = false
WholeScene2DScaleFinalUpscaleRender3DNative = false
WholeScene2DScaleFinalUpscale3DCoverageAware = true
WholeScene2DScaleFinalUpscale3DSplitSemantics = true
HybridAffineAlpha = 5
HybridAffineSampling = 0
HybridNNEDI3PremultipliedRGB = false
WidescreenWidth = 256
WidescreenHeight = 192
WidescreenCustom = false
WidescreenGameFixes = false

[Screen]
UseGL = {boolean(renderer in (1, 2))}
VSync = false
NativeVulkan = {boolean(renderer == 3)}
"""

def run(args):
    requested=transition_checkpoints
    marker_overlap=getattr(args, 'marker_overlap', False)
    if marker_overlap:
        requested=list(marker_sweep)+[2*moving_period+i for i in marker_control]
    elif args.moving_overlap:
        requested=list(moving_checkpoints)+[moving_period+i for i in moving_checkpoints]
    out=args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    # A bounded correctness sweep, not a timing job. Even 10 profiles with
    # 43 pairs of uncompressed RGBA frames would be under 3 GiB.
    if shutil.disk_usage(out).free < 23*2**30:
        raise RuntimeError("Less than 23 GiB free for the replay and reserved workspace")
    store=out/"frozen"
    store.mkdir(exist_ok=True)
    frozen={}
    for key, original in (("exe", args.exe), ("nds", args.rom)):
        digest=assets.digest(original)
        snapshot=store/(digest+"."+key)
        assets.ensure_asset_snapshot(original, snapshot, digest)
        frozen[key]=snapshot
    env={k:v for k,v in os.environ.items()
         if not k.upper().startswith(("MELONDS_", "VK_", "QT_", "MDS_PROFILE", "WIDEMELON_"))}
    if os.name=="nt":
        env.update(PATH="C:/msys64/ucrt64/bin;"+env["PATH"],
                   QT_PLUGIN_PATH="C:/msys64/ucrt64/share/qt6/plugins")
    env.update(SDL_AUDIODRIVER="dummy")
    for profile in args.profiles:
        renderer,mode,simple,rotation=profiles[profile]
        checkpoints=[f+moving_native_offset for f in requested] if (args.moving_overlap or marker_overlap) and renderer==0 else requested
        folder=out/("scaler-"+str(args.scaler))/profile
        folder.mkdir(parents=True, exist_ok=True)
        executable=folder/("melonDS.exe" if os.name=="nt" else "melonDS")
        rom=folder/"fixture.nds"
        inputs=dict(profile=profile, scaler=args.scaler, exe=frozen["exe"].stem, rom=frozen["nds"].stem,
                    frames=checkpoints, renderer=renderer, mode=mode, simpler=simple, rotation=rotation,
                    revision=args.revision)
        prior=folder/"completed.json"
        if prior.exists():
            if json.loads(prior.read_text(encoding="utf-8"))!=inputs:
                raise RuntimeError(f"Already recorded different inputs at {folder}")
            continue
        for key,path in (("exe", executable), ("nds", rom)):
            if not path.exists():
                assets.stage_immutable(frozen[key], path)
            assert assets.digest(path)==frozen[key].stem
        cfg=make_config(renderer, mode, simple, rotation, args.scaler)
        (folder/"portable").mkdir(exist_ok=True)
        (folder/"portable/melonDS.toml").write_text(cfg, encoding="utf-8")
        (folder/"profile.toml").write_text(cfg, encoding="utf-8")
        manifest=dict(rom=rom.as_posix(), outputDir=(folder/"capture").as_posix(),
                      purpose="comparison", rtc=dict(mode="fixed"), warmupFrames=0,
                      steps=[dict(frames=max(checkpoints)+2)], captures=dict(
                          wholeSceneCsv=True, hybridDemand=renderer!=0, lcdRoutes=renderer!=0,
                          frames=[dict(frame=f, surfaces=["finalTop","finalBottom"]) for f in checkpoints]))
        json_file(folder/"case.json",manifest)
        assets.check_other_emulators()
        with (folder/"run.log").open("wb") as log:
            subprocess.run([executable, "--renderer-test", folder/"case.json"], cwd=folder, env=env,
                           stdout=log, stderr=subprocess.STDOUT, timeout=125, check=True,
                           creationflags=subprocess.CREATE_NO_WINDOW if os.name=="nt" else 0)
        verdict=json.loads((folder/"capture/verdict.json").read_text(encoding="utf-8-sig"))
        captures=verdict["exactFrameCaptures"]
        assert verdict["completed"] and not verdict["assertionsFailed"] and len(captures)==len(checkpoints)
        assert all(c["frame"]==f and c["captureComplete"] and c["exportComplete"] and
                   c["width"]==(256 if renderer==0 else 1024) for c,f in zip(captures,checkpoints))
        log=(folder/"run.log").read_text(encoding="utf-8", errors="replace")
        assert "undefined arm9 instruction" not in log.lower() and "falling back to software" not in log.lower()
        # A diagnostic build may interleave stderr route output with the
        # startup banner, but a scanout trace and the 4x raster both prove VK.
        vk_active="Vulkan GPU scanout" in log or ("[hud-route]" in log and "4x 3D raster enabled" in log)
        assert vk_active==(renderer==3)
        assert ("Created a OpenGL context" in log)==(renderer in (1,2))
        effective=tomllib.loads((folder/"portable/melonDS.toml").read_text(encoding="utf-8-sig"))
        assert effective["3D"]["Renderer"]==renderer
        json_file(prior,inputs)
        executable.unlink()
        rom.unlink()
        print(f"{profile} · {len(captures)} captures", flush=True)

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--exe", type=Path, required=True)
    p.add_argument("--rom", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--scaler", type=int, choices=range(6), default=4)
    p.add_argument("--profiles", nargs="+", choices=profiles)
    p.add_argument("--revision", required=True)
    tests=p.add_mutually_exclusive_group()
    tests.add_argument("--moving-overlap", action="store_true", help="Capture matched opaque and unobstructed control passes")
    tests.add_argument("--marker-overlap", action="store_true", help="Capture a continuous sweep and disc-only controls")
    opts=p.parse_args()
    if opts.profiles is None:
        opts.profiles=(['vk','compute'] if opts.marker_overlap else
                       ['native','vk','vk-rotation-off','classic','classic-rotation-off','compute','compute-rotation-off']
                       if opts.moving_overlap else transition_profiles)
    run(opts)
