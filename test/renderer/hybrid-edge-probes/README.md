# Hybrid renderer edge probes

The ROMs use generated artwork and boot directly. They advance through their
scenes every 40 frames. Press Right or Left to select the next or previous
scene and hold it on screen. The top LCD shows the scene. The first row of
tiles on the bottom LCD identifies the scene and the first or second pose. The
second row encodes a 32-bit checksum of 384 RGB555 words read by the ARM9 from
the LCDC capture bank. Compare the second pose for capture scenes, after the
readback has settled.

## Affine windows

| Scene | What it exercises |
| --- | --- |
| Rectangular | Opaque tiled affine artwork with a stable rectangular window. The CPU writes a ¾-texel row step in HBlank while the matrix's vertical step stays zero. |
| OBJ window | A moving sprite-shaped mask with a hole and a separate rectangular window. |
| Alpha | The same affine layer on both sides of the LCD. The window applies a 50/50 backdrop blend on the left. |
| Transparent | Patterned holes. The second pose scrolls the art with a half-texel X offset so footprints can contain a hole and multiple colours. |
| Indexed bitmap | The opaque tiled scene's exact source pixels in a linear indexed bitmap. |
| Steep and cut | Four texels per row, then ¾ texel per row, with a deliberate source jump at line 128. |
| Moving rectangle | A rectangular window whose left and right edges change in HBlank. |
| Affine capture | Source-A display capture active while drawing the rectangular control. |

## Scanline batching

The CPU alternates brightness modes and varies strength every 12 rows. The
scenes use a rectangular window, disable the window, add live 3D with an
alternating 32-pixel horizontal scroll, switch to an indexed bitmap, turn on
display capture, or write a BG palette entry on row 96.

## Reproduce

Build with Python 3, `arm-none-eabi-gcc` and BlocksDS `ndstool`. Put the SDK
runtime libraries on `PATH`. `analyze.py` uses NumPy and Pillow.

```text
python test/renderer/hybrid-edge-probes/build.py --cc PATH_TO_GCC --ndstool PATH_TO_NDSTOOL --out build/hybrid-edge-probes/roms
python test/renderer/hybrid-edge-probes/replay.py --exe PATH_TO_CURRENT_EXE --revision CURRENT_REVISION --rom-dir build/hybrid-edge-probes/roms --out build/hybrid-edge-probes/current
python test/renderer/hybrid-edge-probes/replay.py --exe PATH_TO_PRIOR_EXE --revision PRIOR_REVISION --rom-dir build/hybrid-edge-probes/roms --out build/hybrid-edge-probes/pre-batch --rom scanline-batching --backend classic compute --profile hybrid-on
python test/renderer/hybrid-edge-probes/analyze.py build/hybrid-edge-probes/current --split build/hybrid-edge-probes/pre-batch
```

Repeat the current replay with `--backend classic compute vulkan --profile
4x-scaler-disabled` for the 4× control with scene scaling disabled. Use
`--backend classic compute --profile hybrid-capture-option-off` for the
4× Hybrid control with **Enhance captured screen images** disabled. Captures
default to 4× Hybrid NNEDI3 where scene scaling is active. The replay records
configuration, executable and ROM hashes. The analyzer writes
`measurements.json`, checks phase and pose stamps, and verifies the intended
sprite mask, bitmap, 3D scroll and palette-write controls in the software run.

Use `--rom affine-windows --edge-motion` to sample 16 consecutive frames
of the moving source (153–168). Compare the same built ROM on both versions.
The first pose repeats a single opaque colour when part of the footprint is
transparent, so skipping the filter gives the same result. The second pose
exposes the difference. The final scaler can spread colour changes around
a hole. The OpenGL lifetime and Vulkan scanout suites check coverage and
the two- and three-sample RGB6 averages before that scaler runs.

## Regression checks

Pass `--require-native-capture --require-windowed-affine` to `analyze.py`
to check these properties on a fresh replay.

- The guest capture checksums must match software with screen enhancement
  enabled. The LCD can still show the enhanced image.
- In both poses the sprite window must preserve the hole and the area
  outside the mask. The filter should change the visible affine artwork,
  including the blended region in the alpha scene.
- The indexed bitmap and tiled controls must produce identical colours
  from the same source pixels.
- The steep band must keep its original sampling while the gentler band
  shows the effect of filtering.
