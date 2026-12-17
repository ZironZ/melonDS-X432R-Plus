#!/usr/bin/env python3
# Copyright 2026 ZironZ
# SPDX-License-Identifier: GPL-3.0-or-later
"""Input isolation and failed-copy controls; no game data or renderer required."""
import errno
import importlib.util
from pathlib import Path
import tempfile
import tomllib
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("renderer_benchmark", ROOT / "tools/benchmark-renderers.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)


class StagingTests(unittest.TestCase):
    def test_shared_vulkan_profiles_match_legacy_references_after_migration(self):
        for version in (0, 1):
            inherited = f"[3D]\nSharedSettingsVersion = {version}\n[3D.GL]\nScaleFactor = 16\nTextureScaling = true\nTextureScalingAlgorithm = 5\nTextureScalingAlpha = 2\nTextureScalingDeferred = true\n"
            for backend in ("vulkan-before", "vulkan-native"):
                for profile in benchmark.PROFILES:
                    config = tomllib.loads(benchmark.configure(inherited, backend, profile))["3D"]
                    gl, vk = config["GL"], config["Vulkan"]
                    self.assertEqual(config["SharedSettingsVersion"], 1)
                    self.assertEqual(gl["ScaleFactor"], vk["RasterScale"])
                    self.assertEqual(gl["TextureScaling"], vk.get("Spline36Textures", False))
                    self.assertEqual(gl["TextureScalingAlgorithm"], vk.get("TextureAlgorithm", 0))
                    self.assertEqual(gl["TextureScalingAlpha"], vk.get("TextureAlpha", 0))
                    self.assertEqual(gl["TextureScalingDeferred"], vk.get("DeferredTextures", False))

    def test_raw_vulkan_screen_paths_are_explicit_replay_fixtures(self):
        ordinary = benchmark.vulkan_screen_fixture(benchmark.configure("", "vulkan", "neural-layers4x"))
        self.assertEqual(ordinary, dict(finalImage=False, ordinaryLayers=True, resolve3D=False,
                                        mode=2, finalFilter=5, ordinaryFilter=5))
        self.assertIsNone(benchmark.vulkan_screen_fixture(benchmark.configure("", "vulkan", "postprocess4x")))

    def test_vsync_intervals_are_explicit_and_ignore_inherited_preferences(self):
        for interval in range(21):
            scenario = dict(vsyncInterval=interval)
            self.assertEqual(benchmark.screen_vsync_interval(scenario), interval)
            config = tomllib.loads(benchmark.configure_vsync("[Screen]\nVSync = true\nVSyncInterval = 19\n", scenario))
            self.assertEqual(config["Screen"]["VSync"], interval > 0)
            self.assertEqual(config["Screen"]["VSyncInterval"], max(1, interval))
        default = tomllib.loads(benchmark.configure_vsync("[Screen]\nVSyncInterval = 19\n", {}))
        self.assertFalse(default["Screen"]["VSync"])
        self.assertEqual(default["Screen"]["VSyncInterval"], 1)
        for interval in (-1, 21, True, 1.5, "2"):
            with self.assertRaises(ValueError):
                benchmark.screen_vsync_interval(dict(vsyncInterval=interval))

    def test_legacy_texture_profiles_select_only_qualified_settings(self):
        for scale in (2,4):
            for backend in ("opengl","vulkan-native"):
                config=tomllib.loads(benchmark.configure("",backend,f"legacy-textures{scale}x"))
                gl,vk=config["3D"]["GL"],config["3D"]["Vulkan"]
                self.assertEqual((gl["ScaleFactor"],vk["RasterScale"]),(scale,scale))
                self.assertTrue(gl["TextureScalingLegacyAlphaHandling"])
                self.assertTrue(gl["TextureScaling"] and vk["Spline36Textures"])
                self.assertEqual(gl["TextureScalingAlgorithm"],0)
                self.assertEqual(vk["TextureAlgorithm"],0)
                self.assertEqual(vk["TextureAlpha"],0)
                for key in ("FilteredAffineBG","FilteredTextBG","FilteredOBJ"):
                    self.assertTrue(vk[key])
                self.assertFalse(gl["TextureFilterMipmapAlphaHandling"])
                self.assertFalse(gl["TextureScalingSourceMips"])

    def test_native_filter_profile_keeps_native_geometry_and_disables_upscaling(self):
        for backend in ("opengl","vulkan-native"):
            config=tomllib.loads(benchmark.configure("",backend,"filtered-native1x"))
            gl,vk=config["3D"]["GL"],config["3D"]["Vulkan"]
            self.assertEqual(gl["ScaleFactor"],1)
            self.assertEqual(vk["RasterScale"],1)
            self.assertEqual(gl["TextureAnisotropy"],4)
            self.assertTrue(gl["TextureFilterMipmapAlphaHandling"])
            self.assertFalse(gl["TextureScaling"])
            self.assertFalse(gl["WholeScene2DScale"])
            self.assertFalse(vk["FinalNativeUpscale"])

    def test_reconstructed_scene_profiles_enable_corresponding_source_filters(self):
        for scale in (2,4):
            for atlas in (False,True):
                profile=f"reconstructed{'-atlas' if atlas else ''}{scale}x"
                self.assertIn(profile,benchmark.PROFILES)
                for backend in ("opengl","vulkan-native"):
                    config=tomllib.loads(benchmark.configure("",backend,profile))
                    gl,vk=config["3D"]["GL"],config["3D"]["Vulkan"]
                    self.assertEqual(gl["ScaleFactor"],scale)
                    self.assertEqual(vk["RasterScale"],scale)
                    self.assertEqual(gl["WholeScene2DScaleMode"],1)
                    self.assertEqual(gl["WholeScene2DScale"], backend == "opengl")
                    self.assertEqual(gl["WholeScene2DScaleAlgorithm"],0)
                    for key in ("EnhancedAffineBG","FilteredAffineBG","FilteredTextBG","FilteredOBJ"):
                        self.assertTrue(vk[key])
                    for key in ("OrdinaryLayerReconstruction","ConnectedOBJ","NeuralOBJ","ContourOBJ"):
                        self.assertNotIn(key,vk)
                    self.assertEqual(gl["TextureScaling"],atlas)
                    if atlas:
                        for key in ("TextureScalingSourceMips","TextureFilterMipmapSubrectHandling","TextureFilterMipmapAlphaHandling"):
                            self.assertTrue(gl[key])
        old=tomllib.loads(benchmark.configure("","vulkan-native","compositor2x"))
        self.assertNotIn("FilteredOBJ",old["3D"]["Vulkan"])

    def test_source_mip_topology_profiles_keep_matched_quality(self):
        for scale in (2,4):
            for backend in ("opengl", "vulkan-before", "vulkan-native"):
                config = tomllib.loads(benchmark.configure("",backend,f"source-mips-topology{scale}x"))
                gl, vk = config["3D"]["GL"],config["3D"]["Vulkan"]
                self.assertEqual(gl["ScaleFactor"],scale)
                self.assertEqual(vk["RasterScale"],scale)
                for key in ("TextureScaling","TextureScalingSourceMips","TextureFilterMipmapTopologyHandling","TextureFilterMipmapAlphaHandling"):
                    self.assertTrue(gl[key])
                self.assertFalse(gl["TextureFilterMipmapSubrectHandling"])
                self.assertEqual(gl["TextureAnisotropy"],4)

    def test_cropped_source_profiles_require_both_features(self):
        for scale in (2,4):
            for backend in ("opengl","vulkan-native"):
                config=tomllib.loads(benchmark.configure("",backend,f"source-mips-atlas{scale}x"))
                gl,vk=config["3D"]["GL"],config["3D"]["Vulkan"]
                self.assertEqual(gl["ScaleFactor"],scale)
                self.assertEqual(vk["RasterScale"],scale)
                for key in ("TextureScaling","TextureScalingSourceMips","TextureFilterMipmapTopologyHandling","TextureFilterMipmapSubrectHandling","TextureFilterMipmapAlphaHandling"):
                    self.assertTrue(gl[key])
                self.assertEqual(gl["TextureScalingAlgorithm"],0)

    def test_temporal_capture_schedule_preserves_checkpoint_boundaries(self):
        self.assertEqual(benchmark.screen_ghosting({}), 0)
        for mode in (0,1,2):
            self.assertEqual(benchmark.screen_ghosting(dict(screenGhosting=mode)), mode)
        for mode in (-1,3,True,1.5,"1"):
            with self.assertRaises(ValueError):benchmark.screen_ghosting(dict(screenGhosting=mode))
        schedule=benchmark.image_capture_schedule(10,10,True,True)
        self.assertEqual([c["frame"] for c in schedule], [6,7,8,9,10,15,16,17,18,19])
        self.assertEqual([c["frame"] for c in schedule if "window" in c["surfaces"]], [10,19])
        self.assertTrue(all(c["surfaces"][:2]==["finalTop","finalBottom"] for c in schedule))
        self.assertEqual([c["frame"] for c in benchmark.image_capture_schedule(10,10)], [10,19])
        with self.assertRaises(ValueError):benchmark.image_capture_schedule(3,10,True,True)

    def test_rotated_window_fixture_and_rejected_rotations(self):
        for rotation, scale in ((r,s) for r in range(4) for s in (1,2)):
            scenario = dict(screenRotation=rotation)
            self.assertEqual(benchmark.screen_rotation(scenario), rotation)
            self.assertEqual(benchmark.window_scale(dict(windowScale=scale)), scale)
            config = tomllib.loads(benchmark.fixed_window_config("", rotation, scale))
            geometry = config["Instance0"]["Window0"]["Geometry"]
            surface, normal = benchmark.fixed_window_sizes(rotation, scale)
            self.assertEqual(benchmark.qt_normal_window_size(geometry), normal)
            self.assertEqual(surface[0] * surface[1], 512 * 192 * scale * scale)
            if rotation == 0 and scale == 1:
                self.assertEqual(geometry, benchmark.FIXED_WINDOW_GEOMETRY)
        for rotation in (-1, 4, True, 1.5, "1"):
            with self.assertRaises(ValueError):
                benchmark.screen_rotation(dict(screenRotation=rotation))
        for scale in (0, 3, True, 1.5, "2"):
            with self.assertRaises(ValueError):
                benchmark.window_scale(dict(windowScale=scale))
        for backend in ("opengl", "vulkan-before", "vulkan-native"):
            config = tomllib.loads(benchmark.configure("", backend, "native-linear-sharpen"))
            self.assertEqual(config["3D"]["GL"]["ScaleFactor"], 1)
            self.assertEqual(config["3D"]["Vulkan"]["RasterScale"], 1)
            self.assertFalse(config["3D"]["GL"]["WholeScene2DScale"])
            self.assertTrue(config["Instance0"]["Window0"]["ScreenFilter"])
            self.assertEqual(config["Instance0"]["Window0"]["ScreenSharpenStrength"], 2)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="melonds-benchmark-staging-")
        self.root = Path(self.temp.name).resolve()
        assert self.root.is_relative_to(Path(tempfile.gettempdir()).resolve())
        self.addCleanup(self.temp.cleanup)
        self.original = self.root / "original.nds"
        self.original.write_bytes(b"immutable synthetic fixture")
        self.expected = benchmark.digest(self.original)
        self.cache = self.root / (self.expected + ".nds")

    def test_snapshot_repairs_corruption_and_never_accepts_a_partial_copy(self):
        self.cache.write_bytes(b"truncated")

        def interrupted_copy(source, target):
            Path(target).write_bytes(b"partial")
            raise OSError(errno.ENOSPC, "simulated full drive")

        with mock.patch.object(benchmark.shutil, "copy2", side_effect=interrupted_copy):
            with self.assertRaises(OSError):
                benchmark.ensure_asset_snapshot(self.original, self.cache, self.expected)
        self.assertEqual(self.cache.read_bytes(), b"truncated")
        self.assertFalse(self.cache.with_name(self.cache.name + ".partial").exists())
        benchmark.ensure_asset_snapshot(self.original, self.cache, self.expected)
        self.assertEqual(benchmark.digest(self.cache), self.expected)
        self.assertEqual(benchmark.digest(self.original), self.expected)
        with mock.patch.object(benchmark.shutil, "copy2", side_effect=AssertionError("valid snapshot recopied")):
            benchmark.ensure_asset_snapshot(self.original, self.cache, self.expected)

    def test_runtime_links_only_frozen_snapshot_and_supports_copy_fallback(self):
        benchmark.ensure_asset_snapshot(self.original, self.cache, self.expected)
        runtime = self.root / "runtime.exe"
        benchmark.stage_immutable(self.cache, runtime)
        self.assertTrue(self.cache.samefile(runtime))
        self.assertFalse(self.original.samefile(runtime))
        copied = self.root / "fallback.exe"
        with mock.patch.object(benchmark.os, "link", side_effect=OSError(errno.EXDEV, "cross-device")):
            benchmark.stage_immutable(self.cache, copied)
        self.assertEqual(benchmark.digest(copied), self.expected)
        self.assertFalse(self.cache.samefile(copied))


if __name__ == "__main__":
    unittest.main()
