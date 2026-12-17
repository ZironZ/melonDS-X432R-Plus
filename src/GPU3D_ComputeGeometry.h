// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>

#include "Utils.h"
#include "types.h"

namespace melonDS
{

struct ComputeRasterLayout
{
    static constexpr int CoarseTilesX = 8;

    int TileScale;
    int TileSize;
    int CoarseTilesY;
    int ClearBinLocalSize;
    int Width;
    int Height;

    int CoarseWidth() const { return CoarseTilesX * TileSize; }
    int CoarseHeight() const { return CoarseTilesY * TileSize; }
    int CoarseArea() const { return CoarseTilesX * CoarseTilesY; }
    int TilesPerLine() const { return Width / TileSize; }
    int TileLines() const { return Height / TileSize; }
    int MaxWorkTiles() const { return TilesPerLine() * TileLines() * 16; }
};

inline ComputeRasterLayout MakeComputeRasterLayout(int width, int height, int scale)
{
    // At 5x and above the larger tiles keep the binning workload bounded.
    const int tileScale = std::max(1, 2 * GetMSBit(2 * scale / 9));
    const int tileSize = std::min(8 * tileScale, 32);
    const int coarseTilesY = tileSize < 32 ? 4 : 6;
    const int clearBinLocalSize = tileSize < 32 ? 64 : 48;
    ComputeRasterLayout layout {tileScale, tileSize, coarseTilesY, clearBinLocalSize, width, height};

    // Storage and dispatch cover complete coarse tiles.
    layout.Width = ((width + layout.CoarseWidth() - 1) / layout.CoarseWidth()) * layout.CoarseWidth();
    layout.Height = ((height + layout.CoarseHeight() - 1) / layout.CoarseHeight()) * layout.CoarseHeight();
    return layout;
}

inline s32 ScaleComputeRasterCoordinate(s32 native, s32 subpixel, int scale, bool highPrecision)
{
    return highPrecision ? (subpixel * scale) >> 4 : native * scale;
}

// The geometry engine clips against the expanded view. Preserve the compute
// renderer's exact projection/rounding and its unexpanded vertical source when
// it is available; storage padding is deliberately not part of this transform.
template<typename Vertex>
inline std::array<s32,2> ScaleComputeViewPosition(const Vertex& vertex,int scale,bool highPrecision,
                                                int width,int height)
{
    std::array<s32,2> result;
    for(int axis=0;axis<2;++axis)
        result[axis]=ScaleComputeRasterCoordinate(vertex.FinalPosition[axis],vertex.HiresPosition[axis],scale,highPrecision);
    if(width>256||height>192)
    {
        const u64 wideX=u64(vertex.HiresPosition[0])*width;
        result[0]=highPrecision?s32((wideX*scale)/(16*256)):s32(wideX/(16*256))*scale;
    }
    if(height>192)
    {
        const s64 nativeY=s64(vertex.NativeSourcePosition[1])+(height-192)*8;
        const s64 wideY=vertex.NativeSourceValid&&nativeY>=0&&nativeY<=height*16?
            nativeY:(u64(vertex.HiresPosition[1])*height)/192;
        result[1]=highPrecision?s32((wideY*scale)>>4):s32(wideY>>4)*scale;
    }
    return result;
}

// Edge walking must use extrema from the same grid as its slope setup.
// Native-coordinate ties can separate when subpixel positions are scaled.
// Keep the native tie rules: first top vertex, rightmost bottom vertex.
inline void SelectComputePolygonExtrema(const s32 positions[][2], u32 count,
                                       u32& top, u32& bottom)
{
    top = bottom = 0;
    for (u32 i = 1; i < count; i++)
    {
        if (positions[i][1] < positions[top][1])
            top = i;
        if (positions[i][1] > positions[bottom][1] ||
            (positions[i][1] == positions[bottom][1] &&
             positions[i][0] > positions[bottom][0]))
            bottom = i;
    }
}

}
