// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"

namespace melonDS
{
struct ExtendedBitmapLayout
{
    u32 Width;
    u32 Height;
    u32 RowShift;
    u32 MapOffset;

    static constexpr ExtendedBitmapLayout Decode(u32 control)
    {
        const u32 size = (control >> 14) & 3;
        const u32 shift = size == 0 ? 7 : size == 1 ? 8 : 9;
        const u32 height = size == 0 ? 128 : size == 3 ? 512 : 256;
        return {1u << shift, height, shift, (control & 0x1F00) << 6};
    }

    // Mode 6 is an indexed linear bitmap starting at address zero. The
    // extended bitmap base/format fields do not select its source memory.
    static constexpr ExtendedBitmapLayout DecodeLarge(u32 control)
    {
        const u32 size = (control >> 14) & 3;
        const u32 shift = size == 1 ? 10 : 9;
        const u32 height = size == 0 ? 1024 : size == 2 ? 256 : 512;
        return {1u << shift, height, shift, 0};
    }
};

struct BitmapRowSampling
{
    u32 Type, Width, Height, MapOffset;
    s32 X, Y, A, B, C, D;
    bool Mosaic;
};

inline bool BitmapNeedsSubpixelGeometry(s32 x, s32 y, s32 a, s32 b, s32 c, s32 d, u32 scale)
{
    if (scale <= 1) return false;
    // A changed matrix is not sufficient: constant/half-rate scanline steps
    // can still sample precisely the same native texel at every subpixel.
    // Preserve final-image filtering when source geometry adds no new samples.
    if (!(x&255) && !(y&255) && a==256 && b==0 && c==0 && d>=-256 && d<=256) return false;
    const auto floorDiv=[](s64 n,s64 divisor) { return n>=0?n/divisor:-((-n+divisor-1)/divisor); };
    const s64 twiceScale=2*scale, last=twiceScale-1, divisor=512*scale;
    const auto low=[last](s32 u,s32 v) { return s64(u<0?u:0)*last+(u>0?u:0)+s64(v<0?v:0)*last+(v>0?v:0); };
    const auto high=[last](s32 u,s32 v) { return s64(u>0?u:0)*last+(u<0?u:0)+s64(v>0?v:0)*last+(v<0?v:0); };
    s64 minX=s64(x)*twiceScale+low(a,b), maxX=s64(x)*twiceScale+high(a,b);
    s64 minY=s64(y)*twiceScale+low(c,d), maxY=s64(y)*twiceScale+high(c,d);
    // Native-X fractional origins repeat within 256 pixels for 8.8 steps.
    const u32 bits=(u32(a)|u32(c))&255;
    const u32 period=bits?256/(bits&(0u-bits)):1;
    for (u32 i=0;i<period;++i)
    {
        if (floorDiv(minX,divisor)!=floorDiv(maxX,divisor) ||
            floorDiv(minY,divisor)!=floorDiv(maxY,divisor)) return true;
        minX+=s64(a)*twiceScale; maxX+=s64(a)*twiceScale;
        minY+=s64(c)*twiceScale; maxY+=s64(c)*twiceScale;
    }
    return false;
}

// Keep the ordinary bitmap fast path limited to integral unit sampling.
// Retained direct-color captures use the full affine scanout transform.
inline bool CaptureBitmapMosaicEligible(bool mosaic, u32 size, s32 x, s32 y,
                                       s32 a, s32 b, s32 c, s32 d)
{
    return !mosaic || !size ||
        (a == 256 && b == 0 && c == 0 && d == 256 && !(x & 255) && !(y & 255));
}

// A bounded raw-row representation. No approximation of affine sampling:
// each visible pixel samples one texel of this row at the native pixel center.
// Other sampling patterns retain the ordinary renderer.
inline int BitmapRowSourceAddress(const BitmapRowSampling& in, u32 byteSize)
{
    if ((in.Type != 4 && in.Type != 5) || in.Width != 256 || in.Height != 256 ||
        in.X != 0 || in.Y < 0 || in.Y >= 256 * 256 ||
        in.A != 256 || in.B != 0 || in.C != 0 || in.D < 0 || in.D > 1 || in.Mosaic)
        return -1;
    const u32 stride = in.Type == 5 ? 512 : 256;
    const u64 start = static_cast<u64>(in.MapOffset) + (in.Y >> 8) * stride;
    if (start + stride > byteSize) return -1;
    return static_cast<int>(start);
}
}
