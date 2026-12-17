// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <algorithm>

namespace melonDS
{
// Conservative bounds of all nontransparent tiles, in source texels.
struct AffineTileBounds
{
    int Left, Top, Right, Bottom;

    // Intersect a native scanline with one half-open source interval in 8.8.
    static void Clip(s64 origin, int step, int low, int high, int& first, int& end)
    {
        if (first >= end) return;
        if (low >= high) { end = first; return; }
        low *= 256;
        high *= 256;
        if (step < 0)
        {
            // Negating integer samples maps [low,high) to [1-high,1-low).
            const int previousLow = low;
            low = 1 - high;
            high = 1 - previousLow;
            origin = -origin;
            step = -step;
        }
        if (origin >= high || origin + (end - 1) * step < low) { end = first; return; }
        if (!step) return;
        if (origin < low) first = std::max(first, int((low - origin + step - 1) / step));
        if (origin + (end - 1) * step >= high) end = int((high - origin + step - 1) / step);
    }
};

// Encoded tiled BG artwork before any screen transform or API allocation.
// Types follow the shared source-prepass convention: text 4/8-bit, affine
// 8-bit map, and extended affine 16-bit map. Palette offsets count 256 colors.
struct TiledBGSourceLayout
{
    u32 Width, Height, Type, PalOffset, TileOffset, MapOffset, Clamp;
    bool operator==(const TiledBGSourceLayout& b) const
    {
        return Width == b.Width && Height == b.Height && Type == b.Type &&
            PalOffset == b.PalOffset && TileOffset == b.TileOffset &&
            MapOffset == b.MapOffset && Clamp == b.Clamp;
    }
    bool Supported() const
    {
        return Type <= 3 && Width >= 8 && Height >= 8 && Width <= 1024 && Height <= 1024 &&
            !(Width & 7) && !(Height & 7) && (Type > 1 || (Width <= 512 && Height <= 512)) &&
            (Type == 2 || !(MapOffset & 1));
    }
    u32 MapAddress(u32 x, u32 y) const
    {
        if (Type >= 2) return MapOffset + ((x >> 3) + (y >> 3) * (Width >> 3)) * (Type == 2 ? 1 : 2);
        return MapOffset + ((x >> 3) & 31) * 2 + ((y >> 3) & 31) * 64 +
            (Width == 512 ? (x >> 8) * 2048 : 0) +
            (Height == 512 ? (y >> 8) * (Width == 512 ? 4096 : 2048) : 0);
    }
    u32 TileIndex(u32 map) const { return Type == 2 ? map : map & 1023; }
    u32 PaletteBank(u32 map) const { return Type == 0 || (Type != 2 && PalOffset) ? map >> 12 : 0; }
    u32 PaletteIndex(u32 map, u32 index) const
    {
        return PalOffset * 256 + PaletteBank(map) * (Type == 0 ? 16 : 256) + index;
    }
    // Nibble address for 4-bit sources; byte address otherwise.
    u32 PixelAddress(u32 map, u32 x, u32 y) const
    {
        x &= 7; y &= 7;
        if (Type != 2) { if (map & 0x400) x ^= 7; if (map & 0x800) y ^= 7; }
        return TileOffset * (Type == 0 ? 2 : 1) + TileIndex(map) * 64 + y * 8 + x;
    }
};
}
