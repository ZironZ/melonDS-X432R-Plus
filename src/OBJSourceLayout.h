// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MELONDS_OBJ_SOURCE_LAYOUT
#define MELONDS_OBJ_SOURCE_LAYOUT
#ifdef __cplusplus
#include "OBJGeometry.h"
namespace melonDS
{
#define OBJ_UINT u32
#define OBJ_FN static constexpr
#else
#define OBJ_UINT uint
#define OBJ_FN
#endif

// Format 0: tiled 4bpp; 1: tiled 8bpp; 2: linear RGB555/opacity.
// Mapping masks, VRAM access and palette storage belong to the caller.
OBJ_FN OBJ_UINT OBJSourceAddress(OBJ_UINT format, OBJ_UINT base, OBJ_UINT stride, OBJ_UINT x, OBJ_UINT y)
{
    if (format == 2u) return base + y * stride + x * 2u;
    if (format == 1u) return base + (x >> 3u) * 64u + (y >> 3u) * stride + (x & 7u) + (y & 7u) * 8u;
    return base + (x >> 3u) * 32u + (y >> 3u) * stride + ((x & 7u) >> 1u) + (y & 7u) * 4u;
}
OBJ_FN OBJ_UINT OBJSourceIndex(OBJ_UINT format, OBJ_UINT value, OBJ_UINT x)
{
    return format == 0u ? (value >> ((x & 1u) * 4u)) & 15u : value;
}

#ifdef __cplusplus
struct OBJSourceLayout
{
    u32 Format, Width, Height, Base, Stride, PaletteBase;
    bool ExtendedPalette, Valid;
    bool operator==(const OBJSourceLayout& b) const
    {
        return Format==b.Format && Width==b.Width && Height==b.Height && Base==b.Base && Stride==b.Stride &&
            PaletteBase==b.PaletteBase && ExtendedPalette==b.ExtendedPalette && Valid==b.Valid;
    }

    static constexpr OBJSourceLayout Decode(u16 attr0, u16 attr1, u16 attr2, u32 control)
    {
        const auto geometry = OBJGeometry::Decode(attr0, attr1);
        const u32 tile = attr2 & 1023;
        const bool bitmap = ((attr0 >> 10) & 3) == 3;
        const u32 format = bitmap ? 2 : (attr0 & 0x2000) ? 1 : 0;
        OBJSourceLayout out {format,u32(geometry.Width),u32(geometry.Height),0,0,0,false,true};
        if (bitmap)
        {
            if (control & 0x40)
            {
                out.Valid = !(control & 0x20);
                out.Base = tile << (7 + ((control >> 22) & 1));
                out.Stride = out.Width * 2;
            }
            else
            {
                out.Base = (control & 0x20) ? ((tile & 31) << 4) + ((tile & 0x3E0) << 7)
                                          : ((tile & 15) << 4) + ((tile & 0x3F0) << 7);
                out.Stride = (control & 0x20) ? 512 : 256;
            }
        }
        else
        {
            out.Base = tile << (5 + ((control & 16) ? (control >> 20) & 3 : 0));
            out.Stride = (control & 16) ? (out.Width >> 3) * (format == 1 ? 64 : 32) : 1024;
            out.ExtendedPalette = format == 1 && (control & (1u << 31));
            out.PaletteBase = format == 0 ? (attr2 >> 12) * 16 : out.ExtendedPalette ? (attr2 >> 12) * 256 : 0;
        }
        return out;
    }
};
}
#endif
#undef OBJ_UINT
#undef OBJ_FN
#endif
