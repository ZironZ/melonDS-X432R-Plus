#!/usr/bin/env python3
# Copyright 2026 ZironZ
# SPDX-License-Identifier: GPL-3.0-or-later
"""Guards against comparing different presentation workloads in replay runs."""
import base64
import importlib.util
import re
from pathlib import Path
import struct
import tempfile
import tomllib
import unittest
from types import SimpleNamespace

spec = importlib.util.spec_from_file_location("benchmark", Path(__file__).resolve().parents[2] / "tools/benchmark-renderers.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)


class BenchmarkGeometryTests(unittest.TestCase):
    def test_recommended_profile_tracks_dialog_and_keeps_presenters_explicit(self):
        source = (Path(__file__).resolve().parents[2] /
                  'src/frontend/qt_sdl/VideoSettingsDialog.cpp').read_text()
        preset = source.split('void VideoSettingsDialog::applyRecommendedDefaults()')[1].split('    auto setChecked =')[0]
        literals = re.findall(r'cfg\.Set(?:Bool|Int)\("([^"]+)",\s*(true|false|\d+)\);', preset)
        protection = source.split('void VideoSettingsDialog::applyTexture2DAtlasProtection(bool enabled)')[1].split('    {')[0]
        protection_keys = re.findall(r'cfg\.SetBool\("([^"]+)", enabled\);', protection)
        for backend in ('opengl', 'vulkan-native'):
            config = tomllib.loads(benchmark.configure('', backend, 'recommended4x'))
            for key, value in literals:
                if key == '3D.GL.BetterPolygons' and backend != 'opengl':
                    continue  # The Vulkan button preserves this inactive GL preference.
                table, field = key.rsplit('.', 1)
                actual = config
                for part in table.split('.'):
                    actual = actual[part]
                self.assertEqual(actual[field], {'true': True, 'false': False}.get(value, int(value) if value.isdigit() else None), key)
            for key in protection_keys:
                self.assertFalse(config['3D']['GL'][key.removeprefix('3D.GL.')], key)
            self.assertEqual(config['3D']['GL']['TextureFilterMipDepth'], 3)
            self.assertEqual(config['3D']['GL']['WholeScene2DScaleMode'], 4)
            self.assertEqual(config['3D']['GL']['WholeScene2DScaleAlgorithm'], 0)
            self.assertTrue(config['Instance0']['Window0']['ScreenFilter'])
            self.assertFalse(config['LimitFPS'])
            self.assertFalse(config['AudioSync'])
            self.assertFalse(config['Screen']['VSync'])
            self.assertEqual(config['Screen']['NativeVulkan'], backend == 'vulkan-native')
            self.assertEqual(config['Screen']['UseGL'], backend == 'opengl')
            vk = config['3D']['Vulkan']
            self.assertEqual(vk['RasterScale'], 4)
            self.assertTrue(vk['FinalNativeUpscale'] and vk['Final3DResolve'])
            self.assertFalse(vk['OrdinaryLayerReconstruction'])

    def test_custom_view_uses_frontend_resolution_and_validates_preferences(self):
        view=dict(width=512,height=288,target=2,customAspect=dict(width=16,height=9,fovPercent=150))
        self.assertEqual(benchmark.expanded_view(dict(expandedView=view)),view)
        text=benchmark.configure('', 'vulkan-native', 'postprocess2x')
        configured=tomllib.loads(benchmark.configure_view(text,view))['3D']['GL']
        for key,expected in dict(WidescreenCustom=True,WidescreenAspectWidth=16,WidescreenAspectHeight=9,
                WidescreenFOVPercent=150,WidescreenWidth=512,WidescreenHeight=288,WidescreenDisplay=2).items():
            self.assertEqual(configured[key],expected)
        for custom in (None,{},dict(width=33,height=9,fovPercent=150),dict(width=16,height=0,fovPercent=150),
                dict(width=16,height=9,fovPercent=99),dict(width=16,height=9,fovPercent=301),
                dict(width=True,height=9,fovPercent=150),dict(width=16,height=9,fovPercent=150,unknown=0)):
            with self.assertRaises(ValueError):
                benchmark.expanded_view(dict(expandedView=dict(view,customAspect=custom)))

    def test_prepared_view_pins_border_quality_and_records_it_for_resume(self):
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory);(root/'assets').mkdir();(root/'benchmark.exe').write_bytes(b'fixture')
            rom=root/'fixture.nds';rom.write_bytes(b'rom');state=root/'fixture.state';state.write_bytes(b'state')
            config=root/'settings.toml';config.write_text('[3D.GL]\nWidescreenExpandNarrowBorders = true\n')
            manifest=root/'case.json'
            benchmark.write_json(manifest,dict(rom=str(rom),savestate=str(state),steps=[dict(frames=1)]))
            args=SimpleNamespace(output=root,fixed_window=False,fixed_dpi=False,validation=False,window_images=False,history_images=False,settle=1)
            texts=[]
            for index,enabled in enumerate((None,False,True)):
                view=dict(width=342,height=192,target=2)
                if enabled is not None:view['expandNarrowBorders']=enabled
                scenario=dict(manifest=str(manifest),config=str(config),profile='postprocess2x',samples=100,expandedView=view)
                target=root/str(index);benchmark.prepare(args,scenario,'vulkan-native',target,True)
                text=(target/'prepared-config.toml').read_text();texts.append(text)
                self.assertEqual(tomllib.loads(text)['3D']['GL']['WidescreenExpandNarrowBorders'],enabled is True)
                self.assertEqual(benchmark.read_json(target/'inputs.json')['expandedView'],view)
            self.assertEqual(texts[0],texts[1])
            self.assertNotEqual(texts[1],texts[2])

    def test_narrow_border_quality_is_an_explicit_validated_view_setting(self):
        view=dict(width=342,height=192,target=2)
        self.assertEqual(benchmark.expanded_view(dict(expandedView=view)),view)
        for enabled in (False,True):
            requested=dict(view,expandNarrowBorders=enabled)
            self.assertEqual(benchmark.expanded_view(dict(expandedView=requested)),requested)
        for invalid in (1,0,'true',None):
            with self.assertRaises(ValueError):
                benchmark.expanded_view(dict(expandedView=dict(view,expandNarrowBorders=invalid)))
        for invalid in (dict(view,unknown=True),dict(width=342,height=192),dict(view,target=True)):
            with self.assertRaises(ValueError):benchmark.expanded_view(dict(expandedView=invalid))

    def test_window_timing_rejects_emulated_frames_without_presentation(self):
        rows = [dict(frame=str(i), present_swap_count='1') for i in range(6)]
        self.assertEqual(benchmark.validate_presentations(rows, 2, 5), dict(frames=3, skipped=0))
        rows[1]['present_swap_count'] = '0'  # Settling is outside the measured interval.
        benchmark.validate_presentations(rows, 2, 5)
        rows[3]['present_swap_count'] = '0'
        with self.assertRaisesRegex(ValueError, '1 skipped'):
            benchmark.validate_presentations(rows, 2, 5)
        rows[3]['present_swap_count'] = '2'  # Multiple windows may present in one frame.
        benchmark.validate_presentations(rows, 2, 5)
        with self.assertRaises(ValueError): benchmark.validate_presentations(rows[:4], 2, 5)
        del rows[3]['present_swap_count']
        with self.assertRaises(ValueError): benchmark.validate_presentations(rows, 2, 5)

    def test_actual_saved_windows_have_different_workloads(self):
        enlarged = "AdnQywADAAAAAAH/AAABlQAACf4AAATMAAAB/wAAAbQAAAn+AAAEzAAAAAAAAAAACgAAAAH/AAABtAAACf4AAATM"
        self.assertEqual(benchmark.qt_normal_window_size(benchmark.FIXED_WINDOW_GEOMETRY), (512, 217))
        self.assertEqual(benchmark.qt_normal_window_size(enlarged), (2048, 793))

    def test_unknown_and_maximized_geometry_are_rejected(self):
        raw = bytearray(base64.b64decode(benchmark.FIXED_WINDOW_GEOMETRY))
        raw[44] = 1
        with self.assertRaises(ValueError): benchmark.qt_normal_window_size(base64.b64encode(raw))
        raw[44] = 0
        struct.pack_into(">H", raw, 4, 2)
        with self.assertRaises(ValueError): benchmark.qt_normal_window_size(base64.b64encode(raw))

    def test_fixture_preserves_renderer_quality_settings(self):
        source = '[3D.Vulkan]\nFilteredOBJ = true\n[Instance0.Window0]\nScreenLayout = 0\nGeometry = "old"\n'
        configured = tomllib.loads(benchmark.fixed_window_config(source))
        self.assertTrue(configured['3D']['Vulkan']['FilteredOBJ'])
        self.assertEqual(configured['Instance0']['Window0']['ScreenLayout'], 2)
        self.assertEqual(benchmark.qt_normal_window_size(configured['Instance0']['Window0']['Geometry']), (512, 217))

    def test_physical_png_dimensions_are_independent_of_saved_geometry(self):
        png = base64.b64decode('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aD1sAAAAASUVORK5CYII=')
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'window.png'
            path.write_bytes(png)
            self.assertEqual(benchmark.png_dimensions(path), (1, 1))
            self.assertNotEqual(benchmark.png_dimensions(path), benchmark.FIXED_WINDOW_SURFACE_SIZE)


if __name__ == '__main__': unittest.main()
