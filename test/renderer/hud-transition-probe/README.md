# HUD consistency across Hybrid presentation paths

This probe isolates a renderer decision from changes the game actually draws.
Two top-screen HUD objects never move or change their palettes. One is an
ordinary tiled background and one is a regular paletted sprite. A second
tiled HUD on the bottom screen is the independent-LCD control.

The ROM repeats eight 40-frame phases without input. It requires no retail
ROM, BIOS, firmware or save state.

| Phase | Top LCD away from the HUD |
| --- | --- |
| 0 | Pure 2D baseline |
| 1 | The game submits a 3D triangle but leaves its 3D layer disabled |
| 2 | The same triangle is visible, far from the fixed HUD |
| 3 | Return to pure 2D |
| 4 | Independently transformed 2D background, no live 3D |
| 5 | Return to pure 2D |
| 6 | Enabled 3D layer, triangle hidden by a backdrop-colored opaque tile layer |
| 7 | Return to pure 2D |

Phase 1 distinguishes issuing 3D commands from presenting 3D. Phase 6
distinguishes presenting a 3D layer from a visible difference in the completed
scene. Treat the timing of the first changed *presented* frame as a measured
result. The guest switches at VBlank, not at a host replay callback.

## Build and replay

With the BlocksDS toolchain's normal runtime on PATH, run:

    python build.py --cc <arm-none-eabi-gcc> --ndstool <ndstool> --out <artifacts>
    python replay.py --exe <renderer-test-melonDS> --rom <artifacts>/hud-transition.nds --out <artifacts> --revision <git-commit>
    python analyze.py <artifacts>

The matrix uses 4× by default for enhanced backends and native software at
1× as the guest witness. It compares Vulkan and Compute Hybrid with the
simpler-composition and Improved Rotation controls independently, plus
Native Stack and Classic checks. Use `--profiles` to narrow the replay and
`--scaler 0`, `4`, or `5` for Spline36, NNEDI3, or CuNNy respectively.
Replays stage a frozen ROM and executable by SHA-256 and use isolated
portable configs. They are visual correctness runs, not FPS measurements.

Compare unchanged HUD regions within each renderer and scaler as the
scene changes. Check moving or transformed artwork separately.

## Localized Vulkan handoff regression

Use the same ROM and renderer profile for a baseline and candidate replay.
Compare their intermediate directories (the ones containing the per-renderer
runs) with:

    python verify-localized.py <baseline>/scaler-4 <candidate>/scaler-4

The check requires the fixed HUD to match pure 2D through the affine phase.
It also requires the enhanced marker to match its original strict-affine
output. A change simply disabling Improved Rotation therefore does not pass.
If the replays include Compute, its before and after pixels must agree.

Build with `--overlap` to put the same affine marker under the sprite HUD.
Replay `hud-transition-overlap.nds` on both builds and pass `--overlap` to
the verifier. The overlapping scene changes legitimately, so its protected
invariant is that the candidate preserves the original full compositor's
output, not that its HUD area is static.

## Moving overlap and blend ownership

`--moving-overlap` builds a separate ROM. The marker traverses a fixed
translucent panel. The other LCD shows the same pose behind an opaque panel
on the first pass and with the panel absent on the second pass.

    python build.py --cc <arm-none-eabi-gcc> --ndstool <ndstool> --out <artifacts>/rom --moving-overlap
    python replay.py --exe <renderer-test-melonDS> --rom <artifacts>/rom/hud-moving-overlap.nds --out <artifacts> --revision <git-commit> --moving-overlap
    python verify-moving-overlap.py <artifacts>/scaler-4 --require-correct-enhanced Vulkan Classic Compute --require-localized Vulkan Classic Compute

The default moving replay includes native software and both rotation
settings for Vulkan, Classic and Compute. Use `--scaler 0` for Spline36
or `--scaler 5` for CuNNy. An existing software run from the same ROM
and executable can be supplied with `--native`.
The verifier checks the observed pose stamps and the software compositor's
known 8/16 + 8/16 result. The localized check requires exact HUD stability,
no change outside the transformed source and filter envelope, and a visible
enhancement within it. Use `--backends Vulkan` after a Vulkan-only replay.

## Fixed foreground marker over moving affine artwork

`--marker-overlap` uses the same sweep with an ordinary red sprite in front
of a rotated blue sprite. The third take removes only the red sprite to
expose independently rendered blue control samples at matching positions.

    python build.py --cc <arm-none-eabi-gcc> --ndstool <ndstool> --out <artifacts>/rom --marker-overlap
    python replay.py --exe <renderer-test-melonDS> --rom <artifacts>/rom/hud-marker-overlap.nds --out <artifacts> --revision <git-commit> --marker-overlap
    python verify-marker-overlap.py <artifacts>/scaler-4

The red channel isolates the foreground outline over black or blue. It must
remain exact over the continuous sweep on each backend. At matched overlap
poses blue must show only through the marker's remaining coverage. This
fixture checks motion across the localized region, not the transition to an
LCD with no affine sprite at all.
