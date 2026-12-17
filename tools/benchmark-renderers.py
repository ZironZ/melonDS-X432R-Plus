#!/usr/bin/env python3
# Copyright 2026 ZironZ
# SPDX-License-Identifier: GPL-3.0-or-later
"""Paired OpenGL Compute/Vulkan replay benchmarks, using one frozen executable.

Requires Python 3.11+, a renderer-test build with both backends, and local replay
fixtures. See test/README.md for timing and input-isolation guidance.
"""

import argparse
import base64
import csv
import hashlib
import importlib.util
import json
import math
import os
from pathlib import Path
import re
import shutil
import statistics
import struct
import subprocess
import time
import tomllib


ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location(
    "replay_validation", ROOT / "test/renderer/validate_replay_comparison.py")
validation = importlib.util.module_from_spec(spec)
spec.loader.exec_module(validation)
PROFILES = ("native1x", "native-final2x", "native-final-gpu2x", "native-cunny2x", "scaled2x", "scaled4x", "compositor2x", "compositor4x", "ordinary-layers2x", "ordinary-layers4x", "postprocess2x", "postprocess4x", "neural-layers2x", "neural-layers4x", "native-sharpen", "filtered-textures2x", "filtered-textures4x", "atlas-textures2x", "atlas-textures4x", "source-mips2x", "source-mips4x", "margin-textures2x", "margin-textures4x", "connected-textures2x", "connected-textures4x", "source-mips-no-alpha2x", "source-mips-no-alpha4x")
PROFILES += ("native-linear-sharpen",)
PROFILES += ("source-mips-topology2x", "source-mips-topology4x")
PROFILES += ("source-mips-atlas2x", "source-mips-atlas4x")
PROFILES += ("reconstructed2x", "reconstructed4x", "reconstructed-atlas2x", "reconstructed-atlas4x")
PROFILES += ("legacy-textures2x", "legacy-textures4x")
PROFILES += ("filtered-native1x",)
PROFILES += ("hybrid2x", "hybrid4x")
PROFILES += ("recommended4x",)
# Qt/Win32 fixture: 512x192 presentation surface plus the 25-pixel menu.
# Pinning the normal client rectangle avoids inherited multi-monitor geometry
# being applied asynchronously partway through a short replay.
FIXED_WINDOW_GEOMETRY = "AdnQywADAAAAAAPAAAABqQAABb8AAAKgAAADwAAAAcgAAAW/AAACoAAAAAAAAAAACgAAAAPAAAAByAAABb8AAAKg"
FIXED_WINDOW_NORMAL_SIZE = (512, 217)
FIXED_WINDOW_SURFACE_SIZE = (512, 192)


def qt_normal_window_size(geometry):
    raw = base64.b64decode(geometry, validate=True)
    if len(raw) != 66 or struct.unpack_from(">IHH", raw) != (0x01D9D0CB, 3, 0):
        raise ValueError("Unsupported Qt saved-geometry format; cannot verify benchmark size")
    if raw[44] or raw[45]:
        raise ValueError("Maximized/fullscreen window is not the fixed benchmark fixture")
    left, top, right, bottom = struct.unpack_from(">4i", raw, 24)
    return right-left+1, bottom-top+1


def screen_rotation(scenario):
    rotation = scenario.get("screenRotation", 0)
    if type(rotation) is not int or rotation not in range(4):
        raise ValueError("screenRotation must be 0, 1, 2 or 3 quarter turns")
    return rotation


def window_scale(scenario):
    scale = scenario.get("windowScale", 1)
    if type(scale) is not int or scale not in (1, 2):
        raise ValueError("windowScale must be 1 or 2")
    return scale


def screen_ghosting(scenario):
    mode = scenario.get("screenGhosting", 0)
    if type(mode) is not int or mode not in (0, 1, 2):
        raise ValueError("screenGhosting must be 0, 1 or 2")
    return mode


def screen_vsync_interval(scenario):
    interval = scenario.get("vsyncInterval", 0)
    if type(interval) is not int or interval not in range(21):
        raise ValueError("vsyncInterval must be an integer from 0 (off) to 20")
    return interval


def configure_vsync(text, scenario):
    interval = screen_vsync_interval(scenario)
    return set_table(text, "Screen", dict(VSync=interval > 0, VSyncInterval=max(1, interval)))


def fixed_window_sizes(rotation=0, scale=1):
    # Two horizontal screens, with identical pixel count in either orientation.
    surface = (384, 256) if rotation % 2 else FIXED_WINDOW_SURFACE_SIZE
    surface = tuple(d * scale for d in surface)
    return surface, (surface[0], surface[1] + 25)


def fixed_window_config(text, rotation=0, scale=1):
    _, normal = fixed_window_sizes(rotation, scale)
    raw = bytearray(base64.b64decode(FIXED_WINDOW_GEOMETRY))
    dx, dy = (normal[i] - FIXED_WINDOW_NORMAL_SIZE[i] for i in range(2))
    # This pinned Qt v3 fixture stores frame, normal and restored rectangles.
    for offset in (8, 24, 50):
        left, top, right, bottom = struct.unpack_from(">4i", raw, offset)
        struct.pack_into(">4i", raw, offset, left, top, right + dx, bottom + dy)
    geometry = base64.b64encode(raw).decode("ascii")
    return set_table(text, "Instance0.Window0", dict(Geometry=geometry,
        ScreenLayout=2, ScreenSizing=0, ScreenGap=0))


def png_dimensions(path):
    with path.open("rb") as stream:
        header = stream.read(24)
    if header[:8] != b"\x89PNG\r\n\x1a\n" or header[12:16] != b"IHDR":
        raise ValueError(f"{path}: invalid PNG header")
    return struct.unpack(">II", header[16:24])
BACKENDS = ("opengl", "vulkan-qt", "vulkan")
# Each backend occupies every ordinal position equally on average, and GL
# precedes/follows each Vulkan path twice. Restart the processes for every run.
ORDERS = (("opengl", "vulkan-qt", "vulkan"),
          ("vulkan", "vulkan-qt", "opengl"),
          ("vulkan-qt", "opengl", "vulkan"),
          ("vulkan", "opengl", "vulkan-qt"))
INPUT_FIELDS = ("frame", "nlines", "key_mask", "touch_active", "touch_press",
                "touch_release", "touch_x", "touch_y")


def native_window(backend):
    return backend.startswith("vulkan-native")


def gl_window(backend):
    return backend in ("opengl", "opengl-before", "vulkan", "vulkan-before")


def display_method(backend):
    if native_window(backend):
        return 0  # Automatic
    return 1 if gl_window(backend) else 2  # OpenGL or Qt


def snapshot_for(args, backend):
    return args.output / ("reference.exe" if backend in ("opengl-before", "vulkan-native-before", "vulkan-before") else "benchmark.exe")


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def set_table(text, name, settings, replace=False):
    """Edit an exact TOML table, preserving unrelated tables and values."""
    pattern = re.compile(r"^\[" + re.escape(name) + r"\]\s*$", re.M) if name else None
    match = pattern.search(text) if pattern else None
    if name and not match:
        text += "\n[" + name + "]\n"
        match = pattern.search(text)
    start = match.end() if match else 0
    following = re.search(r"^\[", text[start:], re.M)
    end = start + following.start() if following else len(text)
    body = "\n" if replace else text[start:end]
    for key, value in settings.items():
        line = key + " = " + json.dumps(value)
        body, count = re.subn(r"^" + re.escape(key) + r"\s*=.*$", lambda _: line, body, flags=re.M)
        if not count:
            body = body.rstrip() + "\n" + line + "\n"
    return text[:start] + body.rstrip() + "\n\n" + text[end:]


def configure(text, backend, profile):
    hybrid = profile in ("hybrid2x", "hybrid4x")
    if hybrid:
        profile = "postprocess" + profile.removeprefix("hybrid")
    native_filter = profile == "filtered-native1x"
    legacy_textures = profile in ("legacy-textures2x", "legacy-textures4x")
    reconstructed = legacy_textures or profile in ("reconstructed2x", "reconstructed4x", "reconstructed-atlas2x", "reconstructed-atlas4x")
    source_atlas = profile in ("source-mips-atlas2x", "source-mips-atlas4x", "reconstructed-atlas2x", "reconstructed-atlas4x")
    atlas_textures = source_atlas or profile in ("atlas-textures2x", "atlas-textures4x")
    source_mips_no_alpha = profile in ("source-mips-no-alpha2x", "source-mips-no-alpha4x")
    source_topology = source_atlas or profile in ("source-mips-topology2x", "source-mips-topology4x")
    source_mips = source_topology or source_mips_no_alpha or profile in ("source-mips2x", "source-mips4x")
    margin_textures = profile in ("margin-textures2x", "margin-textures4x")
    connected_textures = profile in ("connected-textures2x", "connected-textures4x")
    filtered_textures = legacy_textures or atlas_textures or source_mips or margin_textures or connected_textures or profile in ("filtered-textures2x", "filtered-textures4x")
    compositor = reconstructed or profile in ("compositor2x", "compositor4x") or filtered_textures
    neural_layers = profile in ("neural-layers2x", "neural-layers4x")
    ordinary = neural_layers or profile in ("ordinary-layers2x", "ordinary-layers4x")
    postprocess = profile in ("postprocess2x", "postprocess4x")
    scaled = compositor or neural_layers or filtered_textures or profile in ("scaled2x", "scaled4x", "compositor2x", "compositor4x", "ordinary-layers2x", "ordinary-layers4x", "postprocess2x", "postprocess4x")
    scale = 4 if profile in ("scaled4x", "compositor4x", "ordinary-layers4x", "postprocess4x", "neural-layers4x", "filtered-textures4x", "atlas-textures4x", "source-mips4x", "margin-textures4x", "connected-textures4x", "source-mips-no-alpha4x") else 2
    if profile in ("source-mips-topology4x", "source-mips-atlas4x"): scale = 4
    if reconstructed: scale = 4 if profile.endswith("4x") else 2
    upscale = not native_filter and profile not in ("native1x", "native-sharpen", "native-linear-sharpen")
    algorithm = 5 if neural_layers or profile == "native-cunny2x" else 0
    # Replace the GL table: inherited fork-specific enhancements must not
    # silently turn this into a comparison of different quality settings.
    gl = dict(ScaleFactor=scale if upscale else 1, HiresCoordinates=scaled,
              BetterPolygons=False, ReadableTextureCache=False, MSAA=False,
              TextureAnisotropy=1, TextureScaling=False,
              WidescreenWidth=256, WidescreenHeight=192, WidescreenCustom=False,
              WidescreenGameFixes=False, WidescreenExpandNarrowBorders=False,
              WholeScene2DScale=upscale, WholeScene2DScaleMode=0 if ordinary else 1 if compositor else 2,
              WholeScene2DScaleAlgorithm=algorithm, WholeScene2DScaleSourceBoundaryGuard=ordinary,
              WholeScene2DScaleExactFinalFallback=False, WholeScene2DScaleForegroundOverlay=False,
              WholeScene2DScaleCaptureBacked=scaled, WholeScene2DScaleVRAMDisplay=scaled,
              WholeScene2DScaleFinalUpscaleRender3DNative=not scaled,
              WholeScene2DScaleFinalUpscale3DCoverageAware=True,
              WholeScene2DScaleFinalUpscale3DRepresentativeSemantics=False,
              WholeScene2DScaleFinalUpscale3DSplitSemantics=True,
              WholeScene2DScaleFinalUpscale3DSharpenSplitCoverage=False)
    vk = dict(RasterScale=scale if scaled else 1, FinalNativeUpscale=upscale and not compositor and not ordinary,
              FinalUpscaleAlgorithm=algorithm, EngineAPresentation=profile != "native-final2x",
              HighResolutionCapture=scaled, EnhancedAffineBG=compositor)
    if ordinary:
        vk["OrdinaryLayerReconstruction"] = True
    if reconstructed:
        # GL's high-resolution compositor filters ordinary BG/OBJ sources with
        # Spline36. Vulkan's matching source filters are separate opt-ins. Do
        # not change the established compositor profiles or mix in connected,
        # neural, contour or whole-stack reconstruction here.
        vk.update(FilteredAffineBG=True, FilteredTextBG=True, FilteredOBJ=True)
    if neural_layers:
        vk["OrdinaryLayerAlgorithm"] = algorithm
    if postprocess:
        vk["Final3DResolve"] = True
    if hybrid:
        gl["WholeScene2DScaleMode"] = 4
        vk["SceneMode"] = 4
    if filtered_textures or native_filter:
        # Same source scaler, mip/cutout policy and scene quality in both APIs.
        # Keep the established profiles unchanged as regression controls.
        gl.update(TextureAnisotropy=4, TextureScaling=not native_filter, TextureScalingAlgorithm=0,
                  TextureFilterBinaryAlphaHandling=True, TextureFilterMipmapAlphaHandling=not source_mips_no_alpha,
                  TextureFilterMipmapPremultipliedAlphaHandling=False,
                  TextureFilterMipmapSubrectHandling=atlas_textures)
        vk["Spline36Textures"] = not native_filter
    if legacy_textures:
        gl.update(TextureScalingLegacyAlphaHandling=True, TextureFilterMipmapAlphaHandling=False,
                  TextureScalingSourceMips=False)
        vk.update(TextureAlgorithm=0, TextureAlpha=0)
    if connected_textures:
        gl.update(ReconstructCompatible3D=True, ReconstructCompatible3DEdgeContext=True,
                  ReconstructCompatible3DFractionalAlpha=True)
    if margin_textures:
        gl["TextureScalingEdgeExtendUnusedMargins"] = True
    if source_mips:
        gl["TextureScalingSourceMips"] = True
    if source_topology:
        gl["TextureFilterMipmapTopologyHandling"] = True
    if profile == "recommended4x":
        # VideoSettingsDialog::applyRecommendedDefaults, from neutral settings.
        # Preserved options (widescreen, sharpening, LCD response) stay neutral;
        # VSync and emulation limits are disabled for throughput measurement.
        gl.update(ScaleFactor=4, BetterPolygons=not backend.startswith("vulkan"),
                  HiresCoordinates=True, CutsceneScaler=0, CutsceneTextures=True,
                  TextureAnisotropy=4, TextureFilterMipDepth=3,
                  TextureFilterBinaryAlphaHandling=True, TextureFilterMipmapAlphaHandling=True,
                  TextureFilterMipmapPremultipliedAlphaHandling=False, TextureFilterMipmapSubrectHandling=False,
                  TextureScaling=False, TextureScalingLegacyAlphaHandling=False,
                  TextureScalingQualityAlphaHandling=False, TextureScalingAlpha=0,
                  TextureScalingFrequentChangePolicy=True, TextureScalingDeferred=False,
                  TextureScalingNativeMipFloor=False, TextureScalingSourceMips=False,
                  TextureFilterSmart2D=False, TextureFilterTranslucentGuard=False, TextureFilterSpriteUVInset=False,
                  TextureScalingEdgeExtendUnusedMargins=False, ReconstructCompatible3D=False,
                  ReconstructCompatible3DEdgeContext=False, ReconstructCompatible3DFractionalAlpha=False,
                  WholeScene2DScale=True, WholeScene2DScaleMode=4, WholeScene2DScaleAlgorithm=0,
                  WholeScene2DScaleSourceBoundaryGuard=False, WholeScene2DScaleFragmentationFallback=0,
                  WholeScene2DScaleExactFinalFallback=False, WholeScene2DScaleForegroundOverlay=False,
                  WholeScene2DScaleCaptureBacked=True, WholeScene2DScaleLegacyFilteredCapture=False,
                  WholeScene2DScaleDebugTint=False,
                  WholeScene2DScaleNoWrapFilterTaps=True, WholeScene2DScaleFinalUpscaleRender3DNative=False,
                  WholeScene2DScaleFinalUpscale3DFilter=0, WholeScene2DScaleFinalUpscale3DCoverageAware=True,
                  WholeScene2DScaleFinalUpscale3DRepresentativeSemantics=False,
                  WholeScene2DScaleFinalUpscale3DSplitSemantics=True,
                  WholeScene2DScaleFinalUpscale3DSharpenSplitCoverage=False,
                  WholeScene2DScaleOverlayLegacyUnderlay=False,
                  WholeScene2DScaleHybridWindowEdgeAssist=True, WholeScene2DScaleHybridTarget2AlphaBlendAssist=True,
                  WholeScene2DScaleHybridNativeEffectGuard=False, WholeScene2DScaleHybridForeground2DBase=True,
                  WholeScene2DScaleHybridCleanLegacyCandidate=True, WholeScene2DScaleHybridStrictAffineHighRes=True,
                  WholeScene2DScaleHybridStrictAffineSourceEnhancement=True,
                  WholeScene2DScaleHybridStrictAffineConnectedSources=True,
                  WholeScene2DScaleHybridStrictAffineOpaqueAssemblies=True,
                  WholeScene2DScaleHybridStrictAffineTopTextBG=True,
                  WholeScene2DScaleHybridStrictAffineMaskedOBJMLAA=False,
                  HybridAffineAlpha=5, HybridAffineSampling=0, HybridNNEDI3PremultipliedRGB=False,
                  WidescreenExtendWindows=True)
        vk.update(RasterScale=4, SceneMode=4, FinalNativeUpscale=True, FinalUpscaleAlgorithm=0,
                  Final3DResolve=True, EngineAPresentation=True, HighResolutionCapture=True,
                  OrdinaryLayerReconstruction=False)
    if backend.startswith("vulkan"):
        # Write canonical shared preferences as well as the legacy Vulkan keys
        # consumed by frozen reference executables. Ignore inherited migration
        # markers so both binaries execute the profile's original quality.
        gl.update(ScaleFactor=vk["RasterScale"],
                  WholeScene2DScale=vk["FinalNativeUpscale"] or vk.get("OrdinaryLayerReconstruction", False),
                  TextureScaling=vk.get("Spline36Textures", False),
                  TextureScalingAlgorithm=vk.get("TextureAlgorithm", 0),
                  TextureScalingAlpha=vk.get("TextureAlpha", 0),
                  TextureScalingDeferred=vk.get("DeferredTextures", False))
    text = set_table(text, "", dict(AudioSync=False, LimitFPS=False))
    # Reference executables predating the selector still read the two booleans.
    text = set_table(text, "Screen", dict(DisplayMethod=display_method(backend), UseGL=gl_window(backend),
                                          NativeVulkan=native_window(backend), VSync=False))
    text = set_table(text, "3D", dict(Renderer=2 if backend.startswith("opengl") else 3,
                                      SharedSettingsVersion=1))
    text = set_table(text, "3D.GL", gl, replace=True)
    text = set_table(text, "3D.Vulkan", vk, replace=True)
    text = set_table(text, "Instance0", dict(SaveFilePath="", SavestatePath="",
                                               CheatFilePath="", FirmwareSaveFilePath="", EnableCheats=False))
    for window in range(4):
        text = set_table(text, f"Instance0.Window{window}", dict(
            Enabled=window == 0, ScreenFilter=False, ScreenSharpen=False,
            ScreenSharpenStrength=0, ScreenLCDGhosting=False, ScreenLCDGhostingMode=0,
            ShowOSD=False, ScreenAspectTop=0, ScreenAspectBot=0,
            ScreenRotation=0, ScreenSwap=False))
    if profile in ("native-sharpen", "native-linear-sharpen"):
        text=set_table(text,"Instance0.Window0",dict(ScreenSharpen=True,
            ScreenSharpenStrength=2,IntegerScaling=True,ScreenFilter=profile=="native-linear-sharpen"))
    if profile == "recommended4x":
        text = set_table(text, "Instance0.Window0", dict(ScreenFilter=True))
    tomllib.loads(text)  # Reject malformed or duplicate configuration keys.
    return text


def expanded_view(scenario):
    view = scenario.get("expandedView")
    if view is None:
        return None
    required={"width", "height", "target"}
    if not isinstance(view, dict) or not required <= set(view) <= required | {"expandNarrowBorders", "customAspect"}:
        raise ValueError("expandedView requires width, height and target; expandNarrowBorders/customAspect are optional")
    if "expandNarrowBorders" in view and type(view["expandNarrowBorders"]) is not bool:
        raise ValueError("expandNarrowBorders must be a boolean")
    if any(type(view[key]) is not int for key in required) or not (
        256 <= view["width"] <= 768 and view["width"] % 2 == 0 and
        192 <= view["height"] <= 768 and view["height"] % 2 == 0 and
        view["target"] in (0, 1, 2) and (view["width"] > 256 or view["height"] > 192)):
        raise ValueError("Invalid expandedView extent or display target")
    if "customAspect" in view:
        custom = view["customAspect"]
        if (not isinstance(custom, dict) or set(custom) != {"width", "height", "fovPercent"} or
                any(type(value) is not int for value in custom.values()) or
                not 1 <= custom["width"] <= 32 or not 1 <= custom["height"] <= 32 or
                not 100 <= custom["fovPercent"] <= 300):
            raise ValueError("customAspect requires integer width/height (1..32) and fovPercent (100..300)")
    return view


def configure_view(text, view):
    if not view:
        return text
    values = dict(WidescreenWidth=view["width"], WidescreenHeight=view["height"],
                  WidescreenDisplay=view["target"], WidescreenMethod=1,
                  WidescreenExtendWindows=True, WidescreenExpandNarrowBorders=view.get("expandNarrowBorders", False))
    if "customAspect" in view:
        custom = view["customAspect"]
        values.update(WidescreenCustom=True, WidescreenAspectWidth=custom["width"],
                      WidescreenAspectHeight=custom["height"], WidescreenFOVPercent=custom["fovPercent"])
    return set_table(text, "3D.GL", values)


def stage_immutable(snapshot, destination):
    # Link only our frozen copies, never the build executable or user input.
    try:
        os.link(snapshot, destination)
    except OSError:
        shutil.copy2(snapshot, destination)


def ensure_asset_snapshot(original, cache, expected_digest):
    # A failed copy must not leave a truncated file with a trusted hash name.
    if cache.is_file() and digest(cache) == expected_digest:
        return
    partial = cache.with_name(cache.name + ".partial")
    try:
        shutil.copy2(original, partial)
        if digest(partial) != expected_digest:
            raise ValueError(f"{original}: input changed while preparing its snapshot")
        os.replace(partial, cache)
    finally:
        if partial.exists():
            partial.unlink()


def image_capture_schedule(start, frames, windows=False, history=False):
    checkpoints = (start, start + frames - 1)
    captures = set(checkpoints)
    if history:
        if start < 4:
            raise ValueError("Historical images require four preceding frames")
        captures.update(f - i for f in checkpoints for i in range(1, 5))
    return [dict(frame=f, surfaces=["finalTop", "finalBottom"] +
                 (["window"] if windows and f in checkpoints else [])) for f in sorted(captures)]


def vulkan_screen_fixture(text):
    config = tomllib.loads(text)["3D"]
    vk = config["Vulkan"]
    final = vk.get("FinalNativeUpscale", False)
    ordinary = vk.get("OrdinaryLayerReconstruction", False)
    resolve = vk.get("Final3DResolve", False)
    if not ordinary and not (final and not resolve):
        return None
    enabled = config["GL"]["WholeScene2DScale"]
    return dict(finalImage=enabled and final, ordinaryLayers=enabled and ordinary,
                resolve3D=enabled and resolve, mode=vk.get("SceneMode", 2),
                finalFilter=vk.get("FinalUpscaleAlgorithm", 0), ordinaryFilter=vk.get("OrdinaryLayerAlgorithm", 0))


def prepare(args, scenario, backend, directory, images):
    source = read_json(Path(scenario["manifest"]))
    if "warmupFrames" in scenario:
        source["warmupFrames"] = scenario["warmupFrames"]
    directory.mkdir(parents=True)
    portable = directory / "portable"
    portable.mkdir()
    config_path = Path(scenario["config"])
    text = configure(config_path.read_text(encoding="utf-8-sig"), backend, scenario["profile"])
    if backend.startswith("vulkan"):
        fixture = vulkan_screen_fixture(text)
        if fixture is not None:
            source["vulkanScreenFixture"] = fixture
    text = configure_vsync(text, scenario)
    rotation = screen_rotation(scenario)
    windowScale = window_scale(scenario)
    ghosting = screen_ghosting(scenario)
    text = set_table(text, "Instance0.Window0", dict(ScreenRotation=rotation,
        ScreenLCDGhosting=ghosting != 0, ScreenLCDGhostingMode=ghosting))
    view = expanded_view(scenario)
    text = configure_view(text, view)
    if args.fixed_window:
        text = fixed_window_config(text, rotation, windowScale)
    assets = {}
    for field, target in (("rom", "game.nds"), ("savestate", "game.state")):
        original = Path(source[field])
        # Snapshot ROMs once, then hard-link our own immutable snapshot.
        expected_digest = digest(original)
        cache = args.output / "assets" / (expected_digest + original.suffix)
        ensure_asset_snapshot(original, cache, expected_digest)
        destination = directory / target
        if field == "rom":
            stage_immutable(cache, destination)
        else:
            shutil.copy2(cache, destination)
        source[field] = destination.as_posix()
        assets[field] = digest(cache)
    rom_source = Path(read_json(Path(scenario["manifest"]))["rom"])
    for save in (rom_source.with_suffix(".sav"), rom_source.parent / "game.sav"):
        if save.is_file():
            shutil.copy2(save, directory / "game.sav")
            assets["save"] = digest(save)
            break
    # Firmware can be writable: copy it for every run, never hard-link it.
    def isolate(match):
        key, encoded = match.groups()
        original = Path(json.loads(encoded))
        if not original.is_absolute():
            original = (config_path.parent / original).resolve()
        destination = directory / (key + "-" + original.name)
        shutil.copy2(original, destination)
        assets[key] = digest(original)
        return key + " = " + json.dumps(destination.as_posix())
    text = re.sub(r'^(BIOS[79]Path|FirmwarePath) = ("[^"\r\n]+")$', isolate, text, flags=re.M)
    (portable / "melonDS.toml").write_text(text, encoding="utf-8")
    (directory / "prepared-config.toml").write_text(text, encoding="utf-8")
    stage_immutable(snapshot_for(args, backend), directory / "melonDS.exe")
    prefix = source.get("warmupFrames", 0) + sum(s.get("frames", 0) for s in source["steps"])
    start = prefix + args.settle
    frames = scenario["samples"]
    source.pop("expectations", None)
    source["purpose"] = "comparison" if images else "performance"
    source["rtc"] = {"mode": "savestate"}
    source["steps"] += [{"frames": args.settle}, {"frames": frames}]
    source["captures"] = {"wholeSceneCsv": True}
    if images:
        source["captures"]["frames"] = image_capture_schedule(start, frames, args.window_images, args.history_images)
    source["outputDir"] = (directory / "capture").as_posix()
    write_json(directory / "case.json", source)
    write_json(directory / "inputs.json", dict(assets=assets, profile=scenario["profile"],
                                               timedStart=start, samples=frames,
                                               validationEnabled=args.validation, windowImages=args.window_images,
                                               fixedDpi=args.fixed_dpi, fixedWindow=args.fixed_window,
                                               expandedView=view, screenRotation=rotation, windowScale=windowScale,
                                               screenGhosting=ghosting, historyImages=args.history_images,
                                               vsyncInterval=screen_vsync_interval(scenario)))
    return start, start + frames, assets


def validate_presentations(rows, start, end):
    """A completed emulation frame is not necessarily a window presentation."""
    selected = [r for r in rows if start <= int(r["frame"]) < end]
    skipped = [int(r["frame"]) for r in selected if int(r.get("present_swap_count", "0")) < 1]
    if len(selected) != end - start or skipped:
        raise ValueError(f"Incomplete window presentation in frames {start}..{end-1}; "
                         f"{len(skipped)} skipped, first {skipped[:8]}")
    return dict(frames=len(selected), skipped=0)


def presentation_clock(rows, start, end):
    """Optional absolute bounds for exactly the intervals used in the FPS result."""
    if not rows or "present_counter" not in rows[0]:
        return None  # Historical CSVs retain their original qualification.
    selected = [r for r in rows if start-1 <= int(r["frame"]) < end]
    if len(selected) != end-start+1:
        raise ValueError("Absolute presentation clock requires the preceding interval endpoint")
    frequency = int(selected[0]["present_frequency"])
    if frequency <= 0 or any(int(r["present_frequency"]) != frequency for r in selected):
        raise ValueError("Presentation clock frequency is invalid or changed")
    for previous, current in zip(selected, selected[1:]):
        ticks = int(current["present_counter"])-int(previous["present_counter"])
        interval = (ticks*2000000+frequency)//(frequency*2)
        if ticks <= 0 or interval != int(current["present_interval_us"]):
            raise ValueError("Absolute presentation timestamps disagree with FPS intervals")
    return dict(clock="SDL performance counter", frequency=frequency,
                startCounter=int(selected[0]["present_counter"]),
                endCounter=int(selected[-1]["present_counter"]))


def check_other_emulators():
    # Runs use isolated processes sequentially. Another live emulator (including
    # a different checkout) makes CPU/GPU timing incomparable; never stop it.
    if os.name == "nt":
        result = subprocess.run(["tasklist", "/FO", "CSV", "/NH", "/FI", "IMAGENAME eq melonDS.exe"],
                                capture_output=True, text=True, errors="replace", check=True,
                                creationflags=subprocess.CREATE_NO_WINDOW)
        pids = [row[1] for row in csv.reader(result.stdout.splitlines())
                if len(row) >= 2 and row[0].lower() == "melonds.exe"]
        if pids:
            raise RuntimeError("Other melonDS process(es) are active: " + ", ".join(pids) +
                               ". Leave them untouched and run performance qualification when idle.")


def run(args, scenario, backend, trial, images=False):
    directory = args.output / ("images" if images else "performance") / scenario["name"] / str(trial) / backend
    cached = directory.exists() and args.resume
    if cached:
        saved = read_json(directory / "inputs.json")
        if saved["profile"] != scenario["profile"] or saved["samples"] != scenario["samples"]:
            raise ValueError(f"{directory}: existing run uses a different profile or sample count")
        if saved.get("validationEnabled",False) != args.validation or saved.get("windowImages",False) != args.window_images:
            raise ValueError(f"{directory}: existing run uses different qualification probes")
        if saved.get("fixedDpi", False) != args.fixed_dpi:
            raise ValueError(f"{directory}: existing run uses different DPI scaling")
        if saved.get("fixedWindow", False) != args.fixed_window:
            raise ValueError(f"{directory}: existing run uses different window sizing")
        if saved.get("expandedView") != expanded_view(scenario):
            raise ValueError(f"{directory}: existing run uses a different expanded view")
        if saved.get("screenRotation", 0) != screen_rotation(scenario):
            raise ValueError(f"{directory}: existing run uses a different screen rotation")
        if saved.get("windowScale", 1) != window_scale(scenario):
            raise ValueError(f"{directory}: existing run uses a different window scale")
        if saved.get("screenGhosting", 0) != screen_ghosting(scenario) or saved.get("historyImages", False) != args.history_images:
            raise ValueError(f"{directory}: existing run uses different temporal settings/probes")
        if saved.get("vsyncInterval", 0) != screen_vsync_interval(scenario):
            raise ValueError(f"{directory}: existing run uses a different VSync interval")
        if digest(directory / "melonDS.exe") != digest(snapshot_for(args, backend)):
            raise ValueError(f"{directory}: existing executable differs")
        start, assets = saved["timedStart"], saved["assets"]
        end = start + saved["samples"]
        requested = read_json(Path(scenario["manifest"]))
        expected_start = scenario.get("warmupFrames", requested.get("warmupFrames", 0)) + args.settle + sum(s.get("frames", 0) for s in requested["steps"])
        if start != expected_start:
            raise ValueError(f"{directory}: existing run uses a different schedule")
    else:
        start, end, assets = prepare(args, scenario, backend, directory, images)
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(("QT_", "VK_", "MELONDS_", "WIDEMELON_", "MDS_PROFILE"))}
    env["PATH"] = os.pathsep.join([str(p) for p in args.runtime_dir] + [env.get("PATH", "")])
    if args.qt_plugin_path:
        env["QT_PLUGIN_PATH"] = str(args.qt_plugin_path)
    if args.fixed_dpi:
        # Test-only override: equal logical geometries must not acquire
        # different physical render targets on different Windows monitors.
        env["QT_ENABLE_HIGHDPI_SCALING"] = "0"
    if args.validation:
        env["VK_INSTANCE_LAYERS"] = "VK_LAYER_KHRONOS_validation"
        env["VK_LAYER_VALIDATE_SYNC"] = "1"
    if expanded_view(scenario):
        env["MELONDS_VULKAN_LIVE_EXPANDED_VIEW"] = "1"
    if not cached:
        if not images:
            check_other_emulators()
        with (directory / "run.log").open("wb") as stream:
            process = subprocess.run([str(directory / "melonDS.exe"), "--renderer-test", str(directory / "case.json")],
                cwd=directory, env=env, stdout=stream, stderr=subprocess.STDOUT,
                creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0, timeout=args.timeout)
        if process.returncode:
            raise RuntimeError(f"{directory}: process exited {process.returncode}")
        if not images:
            check_other_emulators()
    effective = tomllib.loads((directory / "portable/melonDS.toml").read_text(encoding="utf-8-sig"))
    interval = screen_vsync_interval(scenario)
    if (effective["Screen"]["VSync"] != (interval > 0) or
            effective["Screen"]["VSyncInterval"] != max(1, interval)):
        raise ValueError(f"{directory}: VSync interval changed during replay")
    if scenario["profile"] == "recommended4x" and not effective["3D"]["GL"]["HiresCoordinates"]:
        raise ValueError(f"{directory}: Recommended requires high-resolution geometry coordinates")
    if effective["Instance0"]["Window0"]["ScreenRotation"] != screen_rotation(scenario):
        raise ValueError(f"{directory}: screen rotation changed during replay")
    if effective["Instance0"]["Window0"]["ScreenFilter"] != (scenario["profile"] in ("native-linear-sharpen", "recommended4x")):
        raise ValueError(f"{directory}: screen filtering changed during replay")
    if effective["Instance0"]["Window0"]["ScreenLCDGhostingMode"] != screen_ghosting(scenario):
        raise ValueError(f"{directory}: screen ghosting changed during replay")
    view=expanded_view(scenario)
    if view and effective["3D"]["GL"].get("WidescreenExpandNarrowBorders",False)!=view.get("expandNarrowBorders",False):
        raise ValueError(f"{directory}: narrow-border quality changed during replay")
    if view and "customAspect" in view:
        custom = view["customAspect"]
        settings = effective["3D"]["GL"]
        if not settings["WidescreenCustom"] or any(settings[key] != custom[field] for key, field in (
                ("WidescreenAspectWidth", "width"), ("WidescreenAspectHeight", "height"), ("WidescreenFOVPercent", "fovPercent"))):
            raise ValueError(f"{directory}: custom aspect/FOV changed during replay")
    window_size = None
    if args.fixed_window:
        window_size = qt_normal_window_size(effective["Instance0"]["Window0"]["Geometry"])
        if window_size != fixed_window_sizes(screen_rotation(scenario), window_scale(scenario))[1]:
            raise ValueError(f"{directory}: window changed from the fixed fixture: {window_size}")
    if (effective["3D"]["Renderer"] != (2 if backend.startswith("opengl") else 3) or
        effective["Screen"].get("DisplayMethod", display_method(backend)) != display_method(backend) or
        effective["Screen"]["UseGL"] != gl_window(backend) or
        effective["Screen"].get("NativeVulkan", False) != native_window(backend)):
        raise ValueError(f"{directory}: renderer/presenter configuration changed")
    log = (directory / "run.log").read_text(errors="replace")
    marker = "TileScale:" if backend.startswith("opengl") else "Vulkan: native 3D renderer ready"
    if marker not in log or any(s in log for s in ("falling back to software", "using native output",
                                                   "scaled presentation unavailable", "Native Vulkan window failed", "VUID-", "SYNC-HAZARD")):
        raise ValueError(f"{directory}: backend or presentation failed; inspect run.log")
    if native_window(backend) and "Vulkan window:" not in log:
        raise ValueError(f"{directory}: native Vulkan window did not present")
    if native_window(backend) and interval > 1 and not any(
            f"{kind} VSync interval {interval} (" in log for kind in ("native", "relative")):
        raise ValueError(f"{directory}: requested native VSync interval did not activate")
    if native_window(backend) and screen_ghosting(scenario) and f"GPU source temporal history ready (mode={screen_ghosting(scenario)}," not in log:
        raise ValueError(f"{directory}: temporal history did not become ready")
    if expanded_view(scenario) and backend.startswith("vulkan") and "experimental live expanded scene active" not in log:
        raise ValueError(f"{directory}: expanded Vulkan scene was not exercised")
    if view and "customAspect" in view and backend.startswith("vulkan"):
        scale = effective["3D"]["Vulkan"]["RasterScale"]
        if f"experimental live expanded scene active ({view['width']*scale}x{view['height']*scale})" not in log:
            raise ValueError(f"{directory}: custom view did not resolve to the requested qualification extent")
    if scenario["profile"].startswith("postprocess") and backend.startswith("vulkan") and "native-scene postprocessing active" not in log:
        raise ValueError(f"{directory}: native-scene postprocessing was not exercised")
    if scenario["profile"].startswith("hybrid") and backend.startswith("vulkan") and "Vulkan: Hybrid active" not in log:
        raise ValueError(f"{directory}: Hybrid was not exercised")
    if scenario["profile"].startswith("neural-layers") and backend.startswith("vulkan") and "ordinary-layer reconstruction active (CuNNy 4x32)" not in log:
        raise ValueError(f"{directory}: neural ordinary-layer reconstruction was not exercised")
    if scenario["profile"].startswith("filtered-textures") and backend.startswith("vulkan") and "GPU-resident alpha-aware scaled-source mip chain active" not in log:
        raise ValueError(f"{directory}: scaled alpha-aware texture mip generation was not exercised")
    if scenario["profile"].startswith("legacy-textures") and backend.startswith("vulkan") and not any(
            marker in log for marker in ("legacy unpadded texture alpha active", "legacy unpadded Spline36 texture alpha active")):
        raise ValueError(f"{directory}: legacy unpadded texture alpha was not exercised")
    if scenario["profile"] == "filtered-native1x" and backend.startswith("vulkan") and not all(
            marker in log for marker in ("1x filtered native-resolution display capture enabled", "1x 3D raster enabled")):
        raise ValueError(f"{directory}: native texture filtering silently retained the unfiltered fallback")
    if scenario["profile"].startswith(("atlas-textures", "source-mips-atlas", "reconstructed-atlas")) and backend.startswith("vulkan") and "bounds-keyed atlas texture crop active" not in log:
        raise ValueError(f"{directory}: bounds-keyed atlas texture cropping was not exercised")
    if scenario["profile"].startswith(("source-mips", "reconstructed-atlas")) and backend.startswith("vulkan") and "native-source mip scaling active" not in log:
        raise ValueError(f"{directory}: native-source mip scaling was not exercised")
    if scenario["profile"].startswith("margin-textures") and backend.startswith("vulkan") and "retained unused texture margin extension active" not in log:
        raise ValueError(f"{directory}: retained texture margin extension was not exercised")
    if scenario["profile"].startswith("connected-textures") and backend.startswith("vulkan") and "connected 3D texture reconstruction active" not in log:
        raise ValueError(f"{directory}: connected 3D texture reconstruction was not exercised")
    if scenario["profile"] in ("native-sharpen", "native-linear-sharpen") and native_window(backend) and "native sharpening active" not in log:
        raise ValueError(f"{directory}: native window sharpening was not exercised")
    verdict = read_json(directory / "capture/verdict.json")
    validation.validate_run(verdict, "images" if images else "performance")
    if verdict["framesRun"] != end or verdict.get("assertionsFailed", 0):
        raise ValueError(f"{directory}: incomplete replay")
    with (directory / "capture/whole-scene-frame-times.csv").open(encoding="utf-8-sig", newline="") as stream:
        rows = [r for r in csv.DictReader(stream) if int(r["frame"]) < end]
    selected = [r for r in rows if start <= int(r["frame"]) < end]
    presentation = validate_presentations(rows, start, end) if not images or args.window_images else None
    intervals = [int(r["present_interval_us"]) for r in selected]
    if len(selected) != scenario["samples"] or min(intervals) <= 0:
        raise ValueError(f"{directory}: incomplete or invalid timed interval")
    inputs = [tuple(r[k] for k in INPUT_FIELDS) for r in rows]
    result = dict(backend=backend, trial=trial, assets=assets, timedStart=start, frames=end,
                  sampleFrames=len(selected), inputHash=hashlib.sha256(json.dumps(inputs).encode()).hexdigest(),
                  fps=1e6 / statistics.mean(intervals),
                  rendererDetailRows=sum(r["renderer_timing"] == "1" for r in selected),
                  p95ms=sorted(intervals)[math.ceil(len(intervals) * .95) - 1] / 1000,
                  emulationMeanMS=statistics.mean(int(r["runframe_us"]) for r in selected) / 1000)
    if args.fixed_window:
        result["windowNormalSize"] = window_size
    if presentation is not None:
        result["windowPresentation"] = presentation
        clock = presentation_clock(rows, start, end)
        if clock is not None:
            result["presentationClock"] = clock
    if images:
        result["images"] = {p.relative_to(directory / "capture").as_posix(): digest(p)
                            for p in (directory / "capture").rglob("*.png")}
        names = {"finalTop": "final-top.png", "finalBottom": "final-bottom.png", "window": "window.png"}
        expected_images = {f"exact-frame-captures/frame{capture['frame']:06d}/{names[surface]}"
                           for capture in image_capture_schedule(start, scenario["samples"], args.window_images, args.history_images)
                           for surface in capture["surfaces"]}
        if set(result["images"]) != expected_images:
            raise ValueError(f"{directory}: missing image probes")
        if args.fixed_window:
            for relative in result["images"]:
                if relative.endswith("/window.png") and png_dimensions(directory / "capture" / relative) != fixed_window_sizes(screen_rotation(scenario), window_scale(scenario))[0]:
                    raise ValueError(f"{directory}: physical presentation size differs from the fixed fixture")
    write_json(directory / "summary.json", result)
    print(f"{scenario['name']} {trial} {backend}: {result['fps']:.2f} FPS, p95 {result['p95ms']:.3f} ms" +
          (" (images; not a performance result)" if images else ""), flush=True)
    return result, verdict


def compare(a, b, kind):
    validation.validate_pair(a[1], b[1], kind)
    for key in ("assets", "timedStart", "frames", "sampleFrames", "inputHash"):
        if a[0][key] != b[0][key]:
            raise ValueError(f"Pair differs in {key}")


def main():
    global BACKENDS, ORDERS
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--plan", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--revision", required=True, help="Source revision of the frozen executable")
    parser.add_argument("--reference-exe", type=Path, help="Add a frozen Vulkan executable; uses the common GL presenter unless --native-presentation is selected")
    parser.add_argument("--reference-revision", help="Source revision of --reference-exe")
    parser.add_argument("--reference-opengl", action="store_true", help="Also run OpenGL from --reference-exe, to qualify changes shared by both renderers")
    parser.add_argument("--reference-presenter", choices=("same", "opengl"), default="same",
                        help="Use the retained OpenGL presenter for the reference Vulkan run; requires --reference-exe and --native-presentation")
    parser.add_argument("--runtime-dir", type=Path, action="append", default=[])
    parser.add_argument("--qt-plugin-path", type=Path)
    parser.add_argument("--phase", choices=("images", "performance"), required=True)
    parser.add_argument("--resume", action="store_true", help="Validate and reuse completed runs; incomplete runs still fail")
    parser.add_argument("--native-presentation", action="store_true", help="Pair OpenGL against native Vulkan window presentation")
    parser.add_argument("--window-images", action="store_true", help="Capture synchronous GL/Vulkan windows in image runs")
    parser.add_argument("--history-images", action="store_true", help="Also capture the four preceding source frames for each image checkpoint")
    parser.add_argument("--validation", action="store_true", help="Enable Vulkan synchronization validation for image qualification")
    parser.add_argument("--fixed-dpi", action="store_true", help="Disable Qt automatic DPI scaling for reproducible Windows/X11 benchmark windows")
    parser.add_argument("--fixed-window", action="store_true", help="Use and verify the fixed Win32 horizontal-screen fixture at the requested rotation; requires --fixed-dpi")
    parser.add_argument("--pairs", type=int, default=4)
    parser.add_argument("--settle", type=int, default=300)
    parser.add_argument("--timeout", type=int, default=360)
    args = parser.parse_args()
    if args.fixed_window and (os.name != "nt" or not args.fixed_dpi):
        parser.error("--fixed-window requires Windows and --fixed-dpi")
    if args.history_images and (args.phase != "images" or not args.window_images):
        parser.error("--history-images requires --phase images and --window-images")
    if args.reference_presenter != "same" and not (args.reference_exe and args.native_presentation):
        parser.error("--reference-presenter opengl requires --reference-exe and --native-presentation")
    if args.native_presentation:
        BACKENDS = ("opengl", "vulkan-native")
        ORDERS = (("opengl", "vulkan-native"), ("vulkan-native", "opengl"))
    if args.reference_exe:
        if not args.reference_revision:
            parser.error("Reference qualification requires --reference-revision")
        BACKENDS = ("opengl", "vulkan-native-before", "vulkan-native") if args.native_presentation else ("opengl", "vulkan-before", "vulkan")
        if args.reference_presenter == "opengl":
            BACKENDS = ("opengl", "vulkan-before", "vulkan-native")
        ORDERS = ((BACKENDS[0], BACKENDS[1], BACKENDS[2]), (BACKENDS[2], BACKENDS[1], BACKENDS[0]),
                  (BACKENDS[1], BACKENDS[0], BACKENDS[2]), (BACKENDS[2], BACKENDS[0], BACKENDS[1]))
    if args.reference_opengl:
        if not args.reference_exe:
            parser.error("--reference-opengl requires --reference-exe")
        BACKENDS += ("opengl-before",)
        a,b,c,d = BACKENDS
        ORDERS = ((d,b,c,a),(a,c,b,d),(c,d,a,b),(b,a,d,c))
    if args.window_images and not (args.native_presentation or args.reference_exe):
        parser.error("Window probes require synchronous native or common-GL reference presentation")
    if args.validation and args.phase != "images":
        parser.error("Validation is excluded from performance measurements")
    args.output = args.output.resolve()
    if args.pairs < 2 or args.settle < 1:
        parser.error("At least two pairs and one settle frame are required")
    plan = read_json(args.plan)
    if len({s["name"] for s in plan}) != len(plan):
        parser.error("Scenario names must be unique")
    for scenario in plan:
        expanded_view(scenario)
        screen_rotation(scenario)
        window_scale(scenario)
        screen_ghosting(scenario)
        screen_vsync_interval(scenario)
        if window_scale(scenario) != 1 and not args.fixed_window:
            parser.error("windowScale requires --fixed-window")
        if not re.fullmatch(r"[A-Za-z0-9_-]+", scenario["name"]) or scenario["profile"] not in PROFILES or scenario["samples"] < 100:
            parser.error("Invalid scenario name, profile, or sample count")
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "assets").mkdir(exist_ok=True)
    snapshot = args.output / "benchmark.exe"
    fingerprint = digest(args.exe)
    if snapshot.exists() and digest(snapshot) != fingerprint:
        parser.error("Output directory already contains a different executable")
    if not snapshot.exists():
        shutil.copy2(args.exe, snapshot)
    reference_fingerprint = None
    if args.reference_exe:
        reference_fingerprint = digest(args.reference_exe)
        reference = args.output / "reference.exe"
        if reference.exists() and digest(reference) != reference_fingerprint:
            parser.error("Output directory already contains a different reference executable")
        if not reference.exists():
            shutil.copy2(args.reference_exe, reference)
    write_json(args.output / f"metadata-{args.phase}.json", dict(
        revision=args.revision, executableSha256=fingerprint, pairs=args.pairs, settleFrames=args.settle,
        referenceRevision=args.reference_revision, referenceExecutableSha256=reference_fingerprint,
        referencePresenter=args.reference_presenter,
        historyImages=args.history_images,
        plan=plan, validationEnabled=args.validation, windowImages=args.window_images, fixedDpi=args.fixed_dpi,
        fixedWindow=args.fixed_window,
        fixedWindowNormalSize=FIXED_WINDOW_NORMAL_SIZE if args.fixed_window and all(screen_rotation(s) % 2 == 0 and window_scale(s) == 1 for s in plan) else None,
        fixedWindowNormalSizes={s["name"]: fixed_window_sizes(screen_rotation(s), window_scale(s))[1] for s in plan} if args.fixed_window else None,
        presenters={backend: {"opengl":"OpenGL", "vulkan":"OpenGL", "vulkan-qt":"Qt",
                                       "opengl-before":"OpenGL (reference OpenGL renderer)",
                                       "vulkan-native":"Vulkan", "vulkan-native-before":"Vulkan (reference)",
                                       "vulkan-before":"OpenGL (reference Vulkan renderer)"}[backend] for backend in BACKENDS}, timedMetric="present_interval_us",
        startedUTC=time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())))
    report = {}
    for scenario in plan:
        pairs = []
        count = 1 if args.phase == "images" else args.pairs
        for trial in range(count):
            order = ORDERS[trial % len(ORDERS)]
            data = {backend: run(args, scenario, backend, trial, args.phase == "images") for backend in order}
            for backend in BACKENDS[1:]:
                compare(data["opengl"], data[backend], args.phase)
            gl = data["opengl"][0]
            pairs.append(dict(runs={backend: data[backend][0] for backend in BACKENDS},
                              deltasPct={backend: (data[backend][0]["fps"] / gl["fps"] - 1) * 100 for backend in BACKENDS[1:]}))
            if args.reference_exe:
                name = "nativeOptimizationDeltaPct" if args.native_presentation else "rendererOptimizationDeltaPct"
                pairs[-1][name] = (data[BACKENDS[2]][0]["fps"] / data[BACKENDS[1]][0]["fps"] - 1) * 100
            if args.reference_opengl:
                pairs[-1]["openglChangeDeltaPct"] = (gl["fps"] / data["opengl-before"][0]["fps"] - 1) * 100
            report[scenario["name"]] = dict(profile=scenario["profile"], pairs=pairs)
            if args.phase == "performance":
                report[scenario["name"]].update(
                    medianFPS={backend: statistics.median(p["runs"][backend]["fps"] for p in pairs) for backend in BACKENDS},
                    pairedMedianDeltaPct={backend: statistics.median(p["deltasPct"][backend] for p in pairs) for backend in BACKENDS[1:]})
                if args.reference_exe:
                    field = "nativeOptimizationDeltaPct" if args.native_presentation else "rendererOptimizationDeltaPct"
                    median = "pairedMedianNativeOptimizationDeltaPct" if args.native_presentation else "pairedMedianRendererOptimizationDeltaPct"
                    report[scenario["name"]][median] = statistics.median(p[field] for p in pairs)
                if args.reference_opengl:
                    report[scenario["name"]]["pairedMedianOpenGLChangeDeltaPct"] = statistics.median(p["openglChangeDeltaPct"] for p in pairs)
            write_json(args.output / f"results-{args.phase}.json", report)


if __name__ == "__main__":
    main()
