// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"

namespace melonDS
{
// OAM shape/size decoding is independent of the rendering API. Reserved shapes
// retain the existing 8x8 behavior in both renderers.
struct OBJGeometry
{
    s32 Width, Height, BoundWidth, BoundHeight;
    // Static storage matters here: GCC otherwise copies both local constexpr
    // tables to the stack for every enabled OAM entry in an inlined caller.
    inline static constexpr s32 Widths[16] = {8,16,8,8, 16,32,8,8, 32,32,16,8, 64,64,32,8};
    inline static constexpr s32 Heights[16] = {8,8,16,8, 16,8,32,8, 32,16,32,8, 64,32,64,8};

    static constexpr OBJGeometry Decode(u16 attr0, u16 attr1)
    {
        const u32 size = (attr0 >> 14) | ((attr1 & 0xC000) >> 12);
        const s32 width = Widths[size], height = Heights[size];
        const s32 multiplier = ((attr0 >> 8) & 3) == 3 ? 2 : 1;
        return {width, height, width * multiplier, height * multiplier};
    }
};
}
