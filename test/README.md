# Tests

The automated tests run through CTest and include their own test data. You do
not need game ROMs, save states, recordings or screenshots to run them.

## Running the tests

Run these commands from the repository root. See [BUILD.md](../BUILD.md) for
the build tools and dependencies required on each platform.

### Policy tests

These tests check rendering decisions, such as when an enhancement should
apply, without running the emulator or using a GPU. They are enabled by
default. To build and run them without the Qt/SDL frontend:

```sh
cmake -S . -B build-policy -DBUILD_QT_SDL=OFF -DBUILD_POLICY_TESTS=ON
cmake --build build-policy --target policy-tests
ctest --test-dir build-policy --output-on-failure
```

### JIT tests

Frontend builds with `ENABLE_JIT=ON` can enable `BUILD_JIT_TESTS` (defaults to
`BUILD_DEBUG_EXPORT_TESTS`). Run `ctest --test-dir build -R '^jit-' --output-on-failure`.
These synthetic CPU tests need no game files or graphics context. See
[JIT regressions](jit/README.md) for coverage and platform limitations.

### Renderer and export tests

The video-settings test opens the tabbed dialog with temporary configuration
and dummy SDL devices. It checks renderer selection, Vulkan control visibility,
filter and resolution values, and Cancel restoration. It also runs in builds
with Vulkan disabled.

Vulkan builds with renderer tests enabled also provide
`vulkan-capture-texture-tests`. It checks retained RGB6 samples through 3D
texturing, positive and negative repeat and mirror coordinates, texture VRAM
wrap, partial native texture pages, native framebuffer parity, and guest VRAM
at 2x, 3x, and 4x. Expected texture samples respect the shared compute raster's
DS 12.4 coordinate precision. Capture and raster debug exports are normalized
to the same RGB8 encoding while retaining every RGB6 value.

`vulkan-upscale-tests` checks NNEDI3 and both shared ArtCNN models at 2x, 3x, and 4x,
including half-float intermediate rounding, both screens, and both framebuffer
slots. When OpenGL compute is available, it compares identical native inputs
against the OpenGL kernels and their final resolve with a one-level RGB8
channel tolerance. ArtCNN includes RGB/YUVA conversion, the residual connection,
depth-to-space, chroma reconstruction, and fragment-equivalent half-float
truncation. The Vulkan raster suite also checks neural fallback rows
beside live scaled 3D and capture, including exact native framebuffer and guest
RGB555 parity.

`vulkan-cunny-tests` checks the shared CuNNy 4x32 model at 2x/3x/4x,
including packed RGBA16F feature planes, bilinear native residuals, Spline36
resolution, CPU/GPU input equivalence, and both retained display slots. Combined
builds compare the original OpenGL kernels within the existing one-level neural
filter bound. This is not a claim of bit-identical OpenGL arithmetic.

`vulkan-window-tests` checks generic CPU/GPU buffer composition, offsets,
rotation, scaling, overlays, resize, retained native rows, and Win32 WSI lifetime.
`vulkan-window-lifecycle-tests` and `vulkan-window-dpi-tests` exercise real Qt
windows without game data: resize, physical DPI extent, fullscreen,
minimize/restore, secondary windows, and presenter switching during paused redraws.

With the frontend build dependencies installed, enable the additional tests:

```sh
cmake -S . -B build -DBUILD_POLICY_TESTS=ON \
  -DBUILD_RENDERER_SHADER_TESTS=ON -DBUILD_DEBUG_EXPORT_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

For multi-configuration generators, select the same configuration when building
and testing, for example `--config Release` and `ctest -C Release`.

The renderer tests require Qt to create an OpenGL 4.3 context with compute
shader support. For headless testing, see the Mesa/Xvfb instructions in
[BUILD.md](../BUILD.md#linux). On unsupported platforms, including native
macOS OpenGL, use `-DBUILD_RENDERER_SHADER_TESTS=OFF`. Policy and export tests
can still run.

### Reading the results

CTest reports whether each test passed. `--output-on-failure` shows the output
from failing tests; the full log is in `Testing/Temporary/LastTest.log` inside
the build directory.

Some tests deliberately introduce bugs to check that the tests detect them.
These are called negative controls. Their expected failure counts as a pass
in CTest. A shader compilation error or failure to create an OpenGL context
is not the intended result and should be investigated.

### Checking display capture

When a game edits a captured pixel in VRAM and blends the image back into the
same bank, the blend must see the edit immediately. Untouched pixels in the
retained high-resolution image keep their subpixel detail. The Classic and
Compute routing tests exercise this with opaque and transparent edits beside a
4× triangle edge. Run the routing and partial-capture checks with:

```sh
ctest --test-dir build -R '^lcd-(routes|partial)-(classic|compute|vulkan)$' --output-on-failure
```

### Comparing GPU timings

On a system with Vulkan and OpenGL 4.3, add `-DENABLE_VULKANRENDERER=ON` to
the renderer-test build above. Run the same synthetic compute workload on each
backend from the repository root:

```sh
./build/melonDS --test-renderer-clocks gl block 2
./build/melonDS --test-renderer-clocks vulkan block 2
```

Each command warms up, measures for two seconds and checks its output. Divide
`computeSpanNS` by `dispatches` in the printed `CLOCK_PROBE` result to get
average GPU nanoseconds per dispatch. This measures the compute workload.
Gameplay FPS also includes emulation, composition and presentation.

For a gameplay comparison, use the same replay, starting state, settings and
frame range on each renderer. Give each run its own writable saves, firmware
and output directory. Keep the original inputs and expected images separate
from generated results.

## What the tests cover

- **Policy tests:** rendering decisions using fixed inputs and expected results.
- **Audio tests (in policy-tests):** pitch preservation and stereo coherence
  from 0.5x to 32x, ring overflow and discontinuities, low-pass bypass and
  attenuation, and pause/resume ramps. These use synthetic signals and need
  no audio device. A normal-speed sync test also models batched Windows audio
  callbacks and reproduces the 256-frame buffer's 50 FPS ceiling as a negative
  control. `tools/audiobench.cpp` additionally measures throughput
  and stresses the producer/consumer ring on two threads.
- **Renderer tests:** scaling, transparency reconstruction, combining sprite
  and background pieces, widescreen output, and display capture. They exercise
  the production shaders using generated textures and buffers.
- **Renderer lifetime tests:** resource cleanup, initialization failures,
  renderer switching, and resolution changes. These run without loading user
  settings or starting audio.
- **Export tests:** writing image and CSV data, background export processing,
  and shutdown.

## Adding tests

Keep new tests self-contained so others can run them without game files or
recordings. Policy cases store input values and expected results directly in
C++; comments can explain where a case came from.

The [lift-policy-rows.ps1](policy/lift-policy-rows.ps1) utility converts a
renderer CSV into candidate policy test data. Review the generated inputs and
expected results before adding a case.

For investigating an existing debug export, you can also run
`debug-export-tests --fixture <capture-directory>`. This optional mode uses an
export you supply; the regular CTest suite does not need one.
