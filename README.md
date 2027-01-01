<p align="center"><img src="https://raw.githubusercontent.com/melonDS-emu/melonDS/master/res/icon/melon_128x128.png"></p>
<h1 align="center"><b>melonDS X432R+</b></h1>
<p align="center">
<a href="https://www.gnu.org/licenses/gpl-3.0" alt="License: GPLv3"><img src="https://img.shields.io/badge/License-GPL%20v3-%23ff554d.svg"></a>
</p>

melonDS X432R+ is an experimental fork of
[melonDS](https://github.com/melonDS-emu/melonDS).
It is like the old DeSmuME X432R fork, but for users that want upscaled
2D graphics, 3D texture scaling, and widescreen.

Nintendo DS games use many different graphics tricks, so some enhancements
can cause visual problems. In most games, though, you can turn on at least
some of the features and things will look noticeably better.

## Main Additions

- 3D texture scaling using the GPU (Spline36, xBRZ, ArtCNN, ArtCNN DN,
  NNEDI3, and CuNNy).
- Whole-scene 2D scaling modes for UI, sprites, title screens, text, menus, and
  mixed 2D/3D scenes.
- `Hybrid Upscale`, the main 2D scaling mode, which tries to combine sharp 3D
  with cleaner scaled 2D. When different things make scaling unsafe, it falls
  back to the low-res image for those pixels.
- `Postprocessing Upscale`, the other major mode, which scales the 2D and 3D
  together as one image. This is less likely to have weird scaling issues than
  the Hybrid mode, but the 3D usually looks softer.
- Widescreen and FOV options.
- Trilinear and anisotropic filtering.
- `3D anti-aliasing`.
- Ambient occlusion (SSAO) for more natural shadows in 3D scenes.
- Screen sharpening and LCD ghosting filters.
- Debug tools for whole-scene 2D, texture-scaling inspection, timings,
  replays, and renderer comparison.
- A Vulkan renderer and OpenGL renderer fixes.
- FMV tearing fixes and full-colour playback to reduce banding.
- JIT optimizations and bug fixes.

Most of the enhancements in this fork are GPU-based and require Classic OpenGL,
OpenGL Compute, or Vulkan.

## How It Looks

<p align="center">
  <b>Mario Kart DS</b><br>
  OpenGL Compute at 4x internal resolution, with and without X432R+ enhancements<br>
  Hybrid Upscale and texture upscaling with NNEDI3, plus 4x anisotropic filtering<br>
  <img src="hybrid-comparison.webp" alt="Yoshi on the Mario Kart DS character selection screen, alternating between the original and enhanced views at 4x internal resolution">
</p>

## Getting Started

1. Open Config -> Video settings.
2. Select `OpenGL (Compute shader)` or `Vulkan (Experimental)`. If neither
   is available, use `OpenGL (Classic)`.
3. Click `Recommended settings`.
4. Try other upscaling algorithms and adjust `Internal resolution` to suit
   your game and GPU.

The recommended settings use Hybrid Upscale at 4x resolution with Spline36
and 4x anisotropic filtering. They also set up the advanced options for you,
so you don't have to go through them one by one.

Texture upscaling is left off because it can cause slowdowns, but it is worth
trying. The example above has it on and uses NNEDI3. Try a few algorithms and
see what you like. It really depends on the game. If things run too slowly,
see the suggestions under **If things run slowly** below.

`Recommended settings` won't change your widescreen, sharpening or LCD
ghosting settings. Feel free to play around with the other options. If
you don't like how things look, just click `Cancel`.

OpenGL Compute requires OpenGL 4.3. On macOS, Classic OpenGL offers Spline36
and xBRZ. Select Vulkan to use ArtCNN, ArtCNN DN, NNEDI3 or CuNNy.

The video settings dialog also has helpful tooltips. Click the `?` button
in the dialog, then click a setting to see what it does.

## Settings

### Screen upscaling

`Hybrid Upscale` keeps high-resolution 3D while improving the 2D artwork around
it. It works well in many games, but some effects are difficult to handle.
Parts of the image may stay at their original detail when scaling them would
look worse.

If Hybrid looks wrong, try `Postprocessing Upscale`. It scales the 2D and 3D
together as one image, which avoids some of those problems, but usually makes
the 3D look softer. It can work particularly well in games that use 3D textures
to draw 2D artwork, such as Final Fantasy Tactics A2 or Professor Layton.

If 2D and 3D edges don't line up properly in Postprocessing, try
`Render 3D at native resolution`. Normally, Postprocessing renders the 3D at
high resolution and then reduces it before upscaling everything together.
This option renders the 3D at the original DS resolution instead. You lose
some 3D detail, but certain games look better this way.

### Texture filtering and upscaling

`Anisotropic filtering` helps reduce shimmer on slanted or distant textured
surfaces. It is usually less demanding than texture upscaling.

`Upscale textures`, on the `3D` tab, is worth trying when textures are
right up in your face. It can make them look much better, but it can also
cause stutter.

Both options can leave thin lines or stray pixels around texture edges,
particularly on UI and sprites. Try `Reduce 2D texture artifacts` if this
happens. It can cost performance and won't fix every game, so sometimes turning
filtering or texture upscaling off is the better choice.

If transparent edges look blocky with texture upscaling on, try
`Cleaner transparent edges`.

### Choosing an algorithm

Texture and screen upscaling have separate algorithm choices. You can use the
same one for both, or mix them. Try a few and see what suits the game's artwork.

Algorithm-wise, none of them are perfect.<br>
`Spline36` is usually a low-cost option. It smooths pixel edges but leaves the
underlying blockiness visible.<br>
`xBRZ` rounds off pixel-art shapes. It can look clean and crisp, but small
details may become smudged or distorted.<br>
`ArtCNN` gives a sharp, detailed look, but can make noisy textures and rough
edges stand out.<br>
`ArtCNN DN` gives a smoother, cleaner look, sometimes at the expense of fine
detail.<br>
`NNEDI3` smooths edges and diagonals with less reshaping than xBRZ. It can look
soft, especially around small text.<br>
`CuNNy` gives a crisp look with more visible pixel structure than ArtCNN in
some scenes. Text and fine details can look cleaner or rougher depending on
the artwork.<br>

### Lighting

For subtle shadows where 3D objects meet, try `3D -> Lighting -> Screen space
ambient occlusion (SSAO, experimental)`.

With SSAO on, enable `Advanced settings` to see the strength slider.
Start at 100% and lower it if shadows look too dark. If flat artwork or
menus pick up unwanted shadows, turn SSAO off.

### If things run slowly

Check `Config -> Emu settings -> CPU emulation -> Enable JIT recompiler`.
The JIT recompiler speeds up CPU emulation no matter what renderer you use.

For graphics slowdowns, try lowering `Internal resolution` first. If you
are using OpenGL, give `Vulkan (Experimental)` a try. It's often faster.
Spline36 is usually a good choice for performance, but try xBRZ too. It
can be faster on some hardware and in some scenes, including with Hybrid.

If Hybrid is still too slow, enable `Advanced settings` and try
`Native Stack Upscale` or `Presentation Overlay Upscale` on the `2D & screen`
tab. Both keep high-resolution 3D but use simpler approaches to scaling and
combining the 2D graphics.

They can be faster, but parts of the picture may look wrong, even in simple
scenes. Try both to see whether either works well with your game. Hybrid
handles more of these cases correctly, which is why it is recommended.

If texture upscaling causes stutter, try `Limit upscaling of changing textures`
or `Defer texture upscaling`. The first uses simpler scaling for rapidly
changing textures. The second leaves some new textures at their original
detail until they are reused and stable enough to upscale.

For slowdowns caused by screen upscaling, you can also enable
`Advanced settings` and adjust `Slowdown fallback` on the `2D & screen` tab.

If you use CuNNy or ArtCNN, you can try `FP16 for CuNNy and ArtCNN` under
`Advanced settings -> Rendering adjustments -> Experimental neural upscaling`.
Restart the emulator after changing it. Speed and image quality vary by GPU.

### Anti-aliasing and final image settings

`3D anti-aliasing` smooths jagged 3D edges. Classic OpenGL uses MSAA. Compute
and Vulkan force the DS anti-aliasing effect on. When unchecked, it follows
the game's setting. If the game already enables it, checking this makes no
additional difference in Compute or Vulkan.

It is worth trying, including with Postprocessing, but it can cause stray
dark or bright lines in some games. Classic, Compute, and Vulkan can also
look different, so try another renderer if something looks wrong.

If the image looks too blurry, choose a `Screen sharpening` level under
`Final image` on the `General` tab.

In the same section, `LCD ghosting` blends frames to mimic how the original
DS screen softens changes from one image to the next. It helps with flickering
effects in games such as Hotel Dusk, though `Natural blur` can also leave trails
when things move.

### Widescreen and FOV

`Expanded view (recommended)` reveals more of the 3D scene. Choose a preset,
or use `Custom` to set your own aspect ratio and FOV. Increasing FOV above 100%
reveals more scenery above and below the original picture as well as to the
sides. Some games hide objects outside their original view, so you may see
missing scenery.

For supported games, try `Game patch (experimental)` as an alternative, or
`Game-specific widescreen fixes (experimental)` in `Advanced settings` for
missing scenery.

Touch controls stay in the original center area with Expanded view. Use a
fresh boot to apply widescreen changes.

If fades or transitions look wrong, try `Extend screen masks and transitions`
in `Advanced settings`. If thin borders keep the scene boxed in, try
`Expand scenes behind narrow borders` too. It requires the transitions option.
Both can help, but can also cause visual problems in some games, so turn them
off if they make things worse.

For Pokémon Black, White, Black 2 and White 2, enable
`Game-specific widescreen fixes (experimental)` and
`Show more of the map in Pokémon` in `Advanced settings` to load extra scenery
for Expanded view. Save in-game before turning it on or off, then restart the
game. Save states made with it on won't load with it off, and vice versa.

### Audio

If you hear crackling with VSync, check that `Dynamic audio rate control` is
on under `Config -> Audio settings -> Audio output`. It works at normal speed
with `Config -> Limit framerate` on and `Config -> Audio sync` off.

## Known Limits

- Hybrid Upscale is conservative on purpose. Native-looking output may be a
  fallback just because the alternative looks far worse. It is not automatically
  a bug.
- Edge cases involving blending, screen masks, display capture, and brightness
  effects are all things that can cause the 2D scaling to fall back.
- Text may look darker after scaling with most algorithms except xBRZ.
- 3D texture scaling is optional and performance-sensitive.
  `Defer texture upscaling` and `Limit upscaling of changing textures` help,
  but you may still get hitches.
- Anisotropic filtering and texture scaling can leave thin lines, stray pixels,
  or weird-looking UI around texture edges. `Reduce 2D texture artifacts` helps
  in some games, but you may need to turn filtering or texture scaling off.
- Widescreen is still experimental. It can reveal missing scenery or things
  the game wasn't meant to show, and the extra screen area can look wrong or
  flicker during fades and transitions. With Expanded view, menus, logos, and
  borders may stay at their original size instead of filling the wider screen.
- Game patches can stretch menus and effects. Most haven't been tested with
  this emulator, and are ported from TWiLight Menu++'s widescreen collection.
- `Vulkan (Experimental)` requires a GPU that supports Vulkan 1.1 with compute
  shaders, or MoltenVK on macOS. It can still have driver issues or look
  slightly different from OpenGL, so try switching renderers if something looks
  wrong.
- `3D anti-aliasing` will sometimes cause sporadic black or bright lines to
  appear.

## BIOS, Firmware, And Games

You need your own legally obtained game dumps. Firmware boot, as opposed to
direct boot, requires BIOS and firmware dumps from an original DS or DS Lite.

Possible firmware sizes:

- 128 KB: DSi/3DS DS-mode firmware, reduced because it lacks bootcode.
- 256 KB: regular DS firmware.
- 512 KB: iQue DS firmware.

DS BIOS dumps from a DSi or 3DS can be used for DS-mode compatibility. DSi-mode
BIOS dumps are not the same thing.

## Building

See [BUILD.md](./BUILD.md) for build instructions on Linux, Windows, macOS, and
Nix. X432R+ does not require a separate build system.

## Relationship To melonDS

This fork depends on upstream melonDS and keeps its licensing and much of its
project structure. X432R+ changes are renderer-focused.

Please do not report X432R+-specific enhancement bugs to upstream melonDS
unless you can reproduce the same problem in an official upstream build with the
enhancement features disabled.

## Credits

The Vulkan renderer builds on
[melonDS PR #2770](https://github.com/melonDS-emu/melonDS/pull/2770).

Scaler algorithms used by this fork:

- Artoriuz for the ArtCNN models: https://github.com/Artoriuz/ArtCNN
- funnyplanter for CuNNy: https://github.com/funnyplanter/CuNNy
- tritical for NNEDI3, and bjin for the mpv NNEDI3 prescaler shaders:
  https://github.com/bjin/mpv-prescalers
- Zenju for xBRZ, with Hyllian's xBR shader code and hunterk's RetroArch
  xbrz-freescale port: https://github.com/libretro/glsl-shaders

Upstream melonDS credits:

- Martin for GBAtek.
- Cydrak for extra 3D GPU research.
- limittox for the icon.
- The melonDS community for testing, issue reports, and suggestions.

## License

[![GNU GPLv3 Image](https://www.gnu.org/graphics/gplv3-127x51.png)](http://www.gnu.org/licenses/gpl-3.0.en.html)

melonDS and this fork are free software: you can redistribute them and/or modify
them under the terms of the GNU General Public License as published by the Free
Software Foundation, either version 3 of the License, or at your option any
later version.

External assets:

- Images used in the input config dialog: see
  [src/frontend/qt_sdl/InputConfig/resources/LICENSE.md](./src/frontend/qt_sdl/InputConfig/resources/LICENSE.md).
- The CuNNy compute shaders keep funnyplanter's upstream license notices: see
  [src/OpenGL_shaders](./src/OpenGL_shaders).
- The NNEDI3 compute shaders are based on the LGPL mpv prescaler shaders,
  and the original NNEDI3 algorithm and weights are tritical's (GPL).
