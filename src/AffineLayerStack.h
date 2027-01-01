// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "types.h"

namespace melonDS
{
// LCD only. The two sides of the sprite window must select one background
// and the backdrop, in either order. Rectangles override both at the sample.
constexpr bool CanFilterOBJWindow(u32 display, u32 backgrounds, u32 permissions, u32 blend)
{
    return (display & 0x8000u) && backgrounds && !(backgrounds & (backgrounds - 1)) &&
        !(blend & 0xc0u) && ((permissions ^ (permissions >> 8)) & backgrounds);
}

// A line-driven transform with no hardware vertical step can skip whole
// texels. Use the windowed scanline filter for the screen in that case.
// Stable stretches still interpolate, and hard cuts keep their DS sample.
constexpr bool DiscontinuousWindowStep(s32 oldX, s32 oldY, s32 x, s32 y, s32 stepX, s32 stepY)
{
    const s64 dx = s64(x) - oldX, dy = s64(y) - oldY;
    return !stepX && !stepY && (dx < -512 || dx > 512 || dy < -512 || dy > 512);
}

// Keep the ordinary colour filter's fringe clear of the mask texture.
// Vulkan tests horizontal spans of the latched row. GL has whole OAM boxes.
constexpr bool SeparateWindowSpans(int left, int right, int otherLeft, int otherRight)
{
    return right + 2 <= otherLeft || otherRight + 2 <= left;
}

// LatchWindowScanline fills disabled regions with ones. Require every
// region (including outside) to pass all enabled layers and effects.
constexpr bool WindowPreservesLayers(u32 permissions, u32 layers)
{
    const u32 required = ((layers & 31u) | 32u) * 0x01010101u;
    return (permissions & required) == required;
}

// Live BG0 supplies the raster. Every companion must have an independent
// source and known ordering. Only the original single-tile route has a
// proven second operand for DS effects. Sprite material is checked at latch.
constexpr bool SupportsLiveAffineStack(u32 backgrounds, u32 tiled, u32 text,
                                       bool ordinarySprites, u32 blend)
{
    if (!tiled || backgrounds != (1u | tiled | text)) return false;
    return !(blend & 0xc0u) || (!ordinarySprites && !text && !(tiled & (tiled - 1)));
}

// Window sprites provide binary permissions, never a colour operand.
constexpr bool SupportsWindowedAffineStack(u32 backgrounds, u32 tiled, u32 text,
    bool rectangular, bool objectWindow, bool colorSprites)
{
    const bool oneTile = tiled && !(tiled & (tiled - 1));
    if (!rectangular && !objectWindow) return false;
    if (oneTile && backgrounds == tiled) return !colorSprites;
    return backgrounds == text && !(text & (text - 1)) &&
        (objectWindow ? !colorSprites : rectangular);
}
}
