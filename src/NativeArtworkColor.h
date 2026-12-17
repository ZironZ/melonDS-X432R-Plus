// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "types.h"

namespace melonDS
{
// Keep RGB6 in each channel's low six bits for native composition, and cache
// the source-pass UNORM8 residual in the two spare bits. Filter taps recover
// OpenGL's stored source bytes without another image or per-tap division.
inline u32 EncodeNativeArtworkColor(u32 color)
{
    u32 encoded = color;
    for (u32 shift = 0; shift < 24; shift += 8)
    {
        const u32 value = (color >> shift) & 63;
        const u32 fixed = value * 4096 / 63;
        const u32 stored = (fixed * 255 + 2048) >> 12;
        encoded |= (stored - value * 4) << (shift + 6);
    }
    return encoded;
}
}
