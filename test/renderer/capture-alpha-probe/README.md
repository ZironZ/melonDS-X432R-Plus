# Captured background alpha probe

The ARM9 captures one opaque 3D scene into bank C. It then remaps C as a
direct-colour BG2 and keeps the same image while changing the layers in
front of it. The sloping edge crosses the panel. RGB555 guest capture and
the retained high-resolution image have intentionally different low bits.

| Replay frame | Exercise |
| --- | --- |
| 24 | Bare capture, including an unoccluded strip for comparison |
| 56 | Ordinary BG0 with 8/16 of each operand |
| 88 | BG0 at 10/16 and BG2 at 5/16 |
| 120 | Additive 16/16 and 12/16 with red or blue saturation |
| 152 | WIN0 enables effects to the left of x=128 |
| 184 | BG0 over BG1, two overlapping forced-alpha sprites above them |
| 216 | OBJ window enables the effect only from x=56 through 87 |
| 248 | Original capture after removing all overlays |
| 280 | Direct VRAM display reads C while 3D and a translucent red panel replace it |
| 312 | Same bank and coefficients, with a new green panel and different boundaries |
| 344 | CPU replaces all displayed pixels with solid green |

Use a fresh output directory. From the repository root, run these commands
with the ARM GCC and ndstool paths from BlocksDS. The verifier requires Pillow.

```sh
python test/renderer/capture-alpha-probe/build.py --cc <arm-none-eabi-gcc> --ndstool <ndstool> --out build/alpha-rom
python test/renderer/hybrid-edge-probes/replay.py --exe <melonDS> --revision <id> --rom-dir build/alpha-rom --rom capture-alpha --out build/alpha-results --backend software vulkan classic compute --profile hybrid-on --scaler 0
python test/renderer/capture-alpha-probe/verify.py build/alpha-results/capture-alpha/software/native --software
python test/renderer/capture-alpha-probe/verify.py build/alpha-results/capture-alpha/vulkan/hybrid-on
python test/renderer/capture-alpha-probe/verify.py build/alpha-results/capture-alpha/classic/hybrid-on
python test/renderer/capture-alpha-probe/verify.py build/alpha-results/capture-alpha/compute/hybrid-on
```

Software checks the native LCD. The GPU checks expect 4× Hybrid with
high-resolution capture and capture-backed reconstruction enabled. All four
check actual coefficients in flat areas, both sides of window boundaries,
the winning sprite, the uncovered strip and the return to the bare capture.
The last three checkpoints exercise direct display and invalidation. Vulkan
also has to filter the panel edges across native pixel boundaries. The two
OpenGL renderers have their own direct capture rounding, so the probe checks
the change of panel colour and exact clearing of uncovered areas there.
The renderer-side captured UI tests separately compare both native LCDs,
guest VRAM and the retained capture across the off/on/off sequence.
