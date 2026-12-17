"""Build with build.py, then replay the high-priority cases with --exe, --roms and --out."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tomllib

from verify import verify_held, verify_mark, verify_remap

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'hud-transition-probe'))
from replay import assets, make_config


def run(args):
    if shutil.disk_usage(args.out.parent).free < 22 * 2**30:
        raise RuntimeError("Need 2 GiB plus 20 GiB reserve")
    frozen = args.out / "frozen"
    frozen.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, SDL_AUDIODRIVER="dummy")
    env["PATH"] = str(args.exe.parent) + os.pathsep + env["PATH"]

    def snapshot(path):
        digest = assets.digest(path)
        target = frozen / (digest + path.suffix)
        assets.ensure_asset_snapshot(path, target, digest)
        return target

    exe = snapshot(args.exe)
    shaderc = args.exe.with_name("libshaderc_shared.dll")
    dll = snapshot(shaderc) if shaderc.exists() else None
    for rom in args.cases:
        source = snapshot(args.roms / (rom + ".nds"))
        if rom == "held":
            frames = [19 + 16*i for i in range(21)]
        elif rom == "remap":
            frames = [19 + 16*i for i in range(11, 18)]
        else:
            count = dict(ordinary=48, rotation=48, layers=16, extra=24, windows=26, hidden=4)[rom]
            frames = [(21 if rom == "layers" else 13) + 8*i for i in range(count*2)]
        reference = None
        renderers = dict(held=[3], remap=[0, 1, 2, 3], ordinary=[3], layers=[1, 2, 3],
                         extra=[0, 1, 2, 3], rotation=[0, 1, 2, 3], windows=[1, 2, 3],
                         hidden=[0, 1, 2])
        for renderer in renderers[rom]:
            folder = args.out / rom / ("software", "classic", "compute", "vulkan")[renderer]
            portable = folder / "portable"
            portable.mkdir(parents=True)
            binary = folder / args.exe.name
            game = folder / "game.nds"
            dependencies = [(exe, binary), (source, game)]
            if dll and renderer == 3:
                dependencies.append((dll, folder / shaderc.name))
            for src, dest in dependencies:
                assets.stage_immutable(src, dest)
                assert assets.digest(dest) == src.stem

            config = make_config(renderer, 4, True, True, args.scaler)
            config = config.replace("WholeScene2DScaleCaptureBacked = false",
                                    "WholeScene2DScaleCaptureBacked = true")
            config += "\n[3D.Vulkan]\nHighResolutionCapture = true\n"
            settings = portable / "melonDS.toml"
            settings.write_text(config)
            output = folder / "capture"
            manifest = dict(rom=game.as_posix(), outputDir=output.as_posix(),
                            steps=[dict(frames=max(frames)+2, release=True, releaseKeys=True)],
                            captures=dict(frames=[dict(frame=f, surfaces=["finalTop", "finalBottom"])
                                                  for f in frames]))
            if rom == "hidden" and renderer:
                manifest["captures"]["wholeSceneCsv"] = True
            plan = folder / "case.json"
            plan.write_text(json.dumps(manifest, indent=2))
            with (folder / "run.log").open("wb") as log:
                subprocess.run([binary, "--renderer-test", plan], cwd=folder, env=env,
                               check=True, timeout=240, stdout=log, stderr=subprocess.STDOUT)
            verdict = json.loads((output / "verdict.json").read_text())
            assert verdict["completed"] and not verdict["assertionsFailed"]
            assert tomllib.loads(settings.read_text(encoding="utf-8-sig"))["3D"]["Renderer"] == renderer
            log = (folder / "run.log").read_text(errors="replace")
            if renderer == 3:
                assert "Vulkan GPU scanout" in log or "4x 3D raster enabled" in log, log[-1600:]
            if renderer in (1, 2):
                assert "Created a OpenGL context" in log, log[-1600:]
            if not renderer:
                reference = output
            elif rom == "held":
                verify_held(output)
            elif rom == "remap":
                verify_remap(output, reference)
            else:
                verify_mark(rom, output, reference, vulkan=renderer == 3, opengl=renderer in (1, 2))
            print(rom, folder.name, "passed", flush=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for option in ("exe", "roms", "out"):
        cli.add_argument("--" + option, type=lambda s: Path(s).resolve(), required=True)
    cli.add_argument("--scaler", type=int, choices=(0, 4), default=4)
    cases = ("held", "remap", "ordinary", "layers", "extra", "rotation", "windows", "hidden")
    cli.add_argument("--cases", nargs="+", choices=cases, default=cases)
    run(cli.parse_args())
