// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include "BitmapRowSampling.h"
#include "PixelCenterSampling.h"

namespace melonDS
{
// Conservative encoded-memory footprint of one enhanced output row. Four
// affine corners bound every sample; wrapping can split each axis in two.
// Extra pages are safe, but an actually sampled matching page must never be
// omitted. Source opacity and the native pixel-center result are irrelevant.
template<typename MatchesPage>
bool AffineBitmapTouchesPage(const BitmapRowSampling& in, u32 scale, u32 memoryMask,
                             bool wrap, MatchesPage matches, u32 outputWidth = 256, u32 pageShift = 14)
{
    if (!scale || !outputWidth || !in.Width || !in.Height || in.Mosaic || (in.Type != 4 && in.Type != 5)) return true;
    const auto floorDiv = [](s64 a, s64 b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    s32 minX = 0, maxX = 0, minY = 0, maxY = 0;
    bool first = true;
    for (u32 x : {0u, outputWidth * scale - 1}) for (u32 y : {0u, scale - 1})
    {
        const s32 sx = s32(floorDiv(s64(in.X) * scale * 2 + s64(in.A) * (2*x+1) + s64(in.B) * (2*y+1), 512*scale));
        const s32 sy = s32(floorDiv(s64(in.Y) * scale * 2 + s64(in.C) * (2*x+1) + s64(in.D) * (2*y+1), 512*scale));
        if (first) { minX = maxX = sx; minY = maxY = sy; first = false; }
        else { minX = std::min(minX,sx); maxX = std::max(maxX,sx); minY = std::min(minY,sy); maxY = std::max(maxY,sy); }
    }
    struct Range { s32 First, Last; };
    const auto split = [wrap](s32 lo, s32 hi, s32 extent, std::array<Range,2>& ranges) -> u32
    {
        if (!wrap)
        {
            lo = std::max(lo,0); hi = std::min(hi,extent-1);
            ranges[0] = {lo,hi}; return lo <= hi ? 1 : 0;
        }
        if (s64(hi)-lo+1 >= extent) { ranges[0] = {0,extent-1}; return 1; }
        lo = WrapAffineSample(lo,extent); hi = WrapAffineSample(hi,extent);
        if (lo <= hi) { ranges[0] = {lo,hi}; return 1; }
        ranges[0] = {lo,extent-1}; ranges[1] = {0,hi}; return 2;
    };
    std::array<Range,2> xs,ys;
    const u32 nx = split(minX,maxX,in.Width,xs), ny = split(minY,maxY,in.Height,ys);
    const u32 bytesPerPixel = in.Type == 5 ? 2 : 1;
    const u32 pageSize=1u<<pageShift;
    for (u32 yi = 0; yi < ny; ++yi) for (u32 xi = 0; xi < nx; ++xi)
    {
        // Include the complete linear interval between the rectangle's first
        // and last texel. Row gaps only make this bound more conservative.
        const u32 firstPixel = ys[yi].First * in.Width + xs[xi].First;
        const u32 lastPixel = ys[yi].Last * in.Width + xs[xi].Last;
        u32 bytes = (lastPixel-firstPixel+1) * bytesPerPixel;
        if (bytes >= memoryMask+1)
        {
            for (u32 page = 0; page <= (memoryMask>>pageShift); ++page) if (matches(page)) return true;
            continue;
        }
        u32 address = (in.MapOffset + firstPixel * bytesPerPixel) & memoryMask;
        while (bytes)
        {
            if (matches(address>>pageShift)) return true;
            const u32 step = std::min(bytes,pageSize-(address&(pageSize-1)));
            bytes -= step; address = (address+step)&memoryMask;
        }
    }
    return false;
}
}
