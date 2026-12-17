"""Replay both DS probes, with an optional matched OpenGL pre-batching build."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tomllib

source = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("probe_replay", source.parent / "hud-transition-probe/replay.py")
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)

SCENES = {
    "capture-alpha": ("clear", "half", "independent", "additive", "window", "overlap", "obj-window", "restore",
                      "direct-red", "direct-green", "cpu-overwrite"),
    "affine-windows": ("rectangular", "obj-window", "alpha", "transparent", "indexed-bitmap",
                       "steep-and-cut", "moving-rectangle", "affine-capture"),
    "scanline-batching": ("rectangular", "unwindowed", "3d-scroll", "bitmap", "capture", "palette-write"),
}
RENDERERS = {"software": 0, "classic": 1, "compute": 2, "vulkan": 3}
PROFILES = ("native", "hybrid-off", "hybrid-on", "4x-scaler-disabled", "hybrid-capture-option-off")


def run(args):
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    # Fourteen scenes across two ROMs. PNG checkpoints and CSVs are
    # bounded (<1 GiB estimated); no savestate or raw VRAM dumps are made.
    if shutil.disk_usage(out).free < 21*2**30:
        raise RuntimeError("Insufficient room for the cohort and 20 GiB reserve")
    store = args.store.resolve() if args.store else out/"frozen"
    store.mkdir(parents=True, exist_ok=True)
    env = {k:v for k,v in os.environ.items()
           if not k.upper().startswith(("MELONDS_", "VK_", "QT_", "MDS_PROFILE", "WIDEMELON_"))}
    if os.name == "nt":
        env.update(PATH="C:/msys64/ucrt64/bin;"+env["PATH"], QT_PLUGIN_PATH="C:/msys64/ucrt64/share/qt6/plugins")
    env.update(SDL_AUDIODRIVER="dummy")

    for kind in args.rom:
        checkpoints = [i*40+offset for i in range(len(SCENES[kind])) for offset in (14,34)]
        if kind == "capture-alpha":
            checkpoints = [24 + i*32 for i in range(len(SCENES[kind]))]
        edge_motion = args.edge_motion and kind == "affine-windows"
        if edge_motion:
            checkpoints = sorted(set(checkpoints) | set(range(153, 169)))
        for backend in args.backend:
            renderer = RENDERERS[backend]
            profiles = ("native",) if renderer == 0 else PROFILES[:3]
            if args.profile and renderer != 0:
                profiles = args.profile
            for profile in profiles:
                folder = out/kind/backend/profile
                folder.mkdir(parents=True, exist_ok=True)
                exe = folder/("melonDS.exe" if os.name == "nt" else "melonDS")
                rom = folder/"fixture.nds"
                scale = 1 if profile == "native" else 4
                config = probe.make_config(renderer, 4, False, profile == "hybrid-on", args.scaler)
                config = config.replace("ScaleFactor = 4", f"ScaleFactor = {scale}")
                if profile in ("native", "4x-scaler-disabled"):
                    config = config.replace("WholeScene2DScale = true", "WholeScene2DScale = false")
                if profile != "hybrid-capture-option-off":
                    config = config.replace("WholeScene2DScaleCaptureBacked = false", "WholeScene2DScaleCaptureBacked = true")
                inputs = dict(exe=probe.assets.digest(args.exe), rom=probe.assets.digest(args.rom_dir/(kind+".nds")),
                              revision=args.revision, renderer=renderer, profile=profile, scaler=args.scaler,
                              checkpoints=checkpoints)
                dependencies = [(args.exe, exe, "exe"), (args.rom_dir/(kind+".nds"), rom, "rom")]
                # The Windows Vulkan loader looks next to the staged executable.
                shaderc = args.exe.with_name("libshaderc_shared.dll")
                if renderer == 3 and shaderc.is_file():
                    inputs["shaderc"] = probe.assets.digest(shaderc)
                    dependencies.append((shaderc, folder/shaderc.name, "shaderc"))
                if (folder/"completed.json").exists():
                    if json.loads((folder/"completed.json").read_text()) != inputs:
                        raise RuntimeError(f"Inputs changed for completed replay {folder}")
                    continue
                # Only link the frozen benchmark snapshot, never a live executable.
                for original, link, hash_key in dependencies:
                    frozen = store/(inputs[hash_key]+link.suffix)
                    probe.assets.ensure_asset_snapshot(original, frozen, inputs[hash_key])
                    if not link.exists():
                        probe.assets.stage_immutable(frozen, link)
                    if probe.assets.digest(link) != inputs[hash_key]:
                        raise RuntimeError(f"Wrong staged input {link}")
                (folder/"portable").mkdir(exist_ok=True)
                (folder/"portable/melonDS.toml").write_text(config)
                probe.json_file(folder/"case.json", dict(rom=rom.as_posix(), outputDir=(folder/"capture").as_posix(),
                    purpose="comparison", rtc=dict(mode="fixed"), steps=[dict(frames=checkpoints[-1]+3)],
                    captures=dict(wholeSceneCsv=True, frames=[dict(frame=n, surfaces=["finalTop","finalBottom"])
                                                          for n in checkpoints])))
                probe.assets.check_other_emulators()
                with (folder/"run.log").open("wb") as log:
                    subprocess.run([exe, "--renderer-test", folder/"case.json"], cwd=folder, env=env, stdout=log,
                                   stderr=subprocess.STDOUT, timeout=150, check=True,
                                   creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
                verdict = json.loads((folder/"capture/verdict.json").read_text(encoding="utf-8-sig"))
                frames = verdict["exactFrameCaptures"]
                if not (verdict["completed"] and not verdict["assertionsFailed"] and len(frames) == len(checkpoints)
                        and all(c["frame"]==n and c["captureComplete"] and c["exportComplete"] and
                                c["width"]==256*scale for c,n in zip(frames,checkpoints))):
                    raise RuntimeError(f"Incomplete or wrong-size captures in {folder}")
                log = (folder/"run.log").read_text(encoding="utf-8", errors="replace")
                if ("Vulkan GPU scanout" in log) != (renderer == 3) or ("Created a OpenGL context" in log) != (renderer in (1,2)):
                    raise RuntimeError(f"Unexpected renderer in {folder}")
                effective = tomllib.loads((folder/"portable/melonDS.toml").read_text(encoding="utf-8-sig"))
                if renderer == 3 and "vulkan unavailable:" in log.lower():
                    raise RuntimeError(f"Vulkan unavailable in {folder}, see run.log")
                if effective["3D"]["Renderer"] != renderer or "undefined arm9 instruction" in log.lower():
                    raise RuntimeError(f"Unexpected execution state in {folder}")
                probe.json_file(folder/"completed.json", inputs)
                exe.unlink()
                rom.unlink()
                print(kind, backend, profile, len(frames), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--rom-dir", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--store", type=Path, help="Shared immutable asset directory")
    parser.add_argument("--revision", required=True)
    parser.add_argument("--rom", nargs="+", choices=SCENES, default=["affine-windows", "scanline-batching"])
    parser.add_argument("--backend", nargs="+", choices=RENDERERS, default=list(RENDERERS))
    parser.add_argument("--scaler", type=int, default=4)
    parser.add_argument("--profile", nargs="+", choices=PROFILES, help="Select profiles for hardware renderers")
    parser.add_argument("--edge-motion", action="store_true", help="Record 16 frames of the moving transparent source")
    options = parser.parse_args()
    options.rom_dir = options.rom_dir.resolve()
    options.exe = options.exe.resolve()
    run(options)
