// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "types.h"

namespace melonDS
{

// The ordinary BG0 3D route uses the native sprite rasterizer. Resolve the
// possible color effects before 3D coverage is known, so the GPU only needs
// the raster and these scanline operands.
struct EngineAPresentationSprite
{
    u32 Color;
    u32 Without3D;
    u32 With3D;
    u32 InFront;
};

struct EngineAPresentationLine
{
    static constexpr u32 NoRaster = ~0u;
    enum CompositionMode : u32 { BackdropOnly, Sprites, Layers, RawLayers };

    u32 RasterY = NoRaster;
    s32 Scroll = 0;
    u32 Backdrop = 0;
    u32 Brightness = 0;
    u32 Without3D = 0;
    u32 With3D = 0;
    u32 Mode = BackdropOnly;
    u32 Screen = 0;
    // Raw native contributors use shared integer ordering/effect semantics.
    u32 Priorities = 0;
    u32 Blend = 0;
    u32 Factors = 0;
};

}
