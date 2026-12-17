// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D.h"
#include "GPU3D_TextureTypes.h"
#include <algorithm>
#include <array>
namespace melonDS {
// Established GL sprite-draw classification. This is presentation policy,
// separate from guest UVs, texture ownership and API sampler state.
inline bool BuildSpriteUVInsetBounds(const Polygon* poly, u32 texWidth, u32 texHeight,
                                     TextureSpriteUVInsetBounds& bounds)
{
    const auto addUnique=[](auto value,auto* values,int& count) {
        for(int i=0;i<count;++i)if(values[i]==value)return true;
        if(count>=2)return false;
        values[count++]=value;return true;
    };
    bounds = {};
    if (poly->Type == 1 || poly->NumVertices != 4)
        return false;
    if (((poly->TexParam >> 16) & 0xF) != 0)
        return false;
    if (((poly->TexParam >> 30) & 0x3) != 0)
        return false;

    s32 uniqueX[4] = {};
    s32 uniqueY[4] = {};
    int uniqueXCount = 0;
    int uniqueYCount = 0;
    s16 uniqueU[4] = {};
    s16 uniqueV[4] = {};
    int uniqueUCount = 0;
    int uniqueVCount = 0;
    const s32 maxTexU = static_cast<s32>(texWidth << 4);
    const s32 maxTexV = static_cast<s32>(texHeight << 4);
    s32 minU = 0x7FFFFFFF, minV = 0x7FFFFFFF;
    s32 maxU = -0x7FFFFFFF, maxV = -0x7FFFFFFF;

    for (u32 i = 0; i < poly->NumVertices; i++)
    {
        const Vertex* vtx = poly->Vertices[i];
        if (!addUnique(vtx->FinalPosition[0], uniqueX, uniqueXCount) ||
            !addUnique(vtx->FinalPosition[1], uniqueY, uniqueYCount))
            return false;

        const s32 u = vtx->TexCoords[0];
        const s32 v = vtx->TexCoords[1];
        if (u < 0 || v < 0 || u > maxTexU || v > maxTexV)
            return false;
        if (!addUnique(static_cast<s16>(u), uniqueU, uniqueUCount) ||
            !addUnique(static_cast<s16>(v), uniqueV, uniqueVCount))
            return false;

        minU = std::min(minU, u);
        minV = std::min(minV, v);
        maxU = std::max(maxU, u);
        maxV = std::max(maxV, v);
    }

    if (uniqueXCount != 2 || uniqueYCount != 2 ||
        uniqueUCount != 2 || uniqueVCount != 2)
        return false;
    if (maxU - minU < 32 || maxV - minV < 32)
        return false;

    bounds.Valid = true;
    bounds.U0 = static_cast<u16>(minU);
    bounds.V0 = static_cast<u16>(minV);
    bounds.U1 = static_cast<u16>(maxU);
    bounds.V1 = static_cast<u16>(maxV);
    return true;
}

inline std::array<float,4> TextureSpriteInsetNormalized(const TextureSpriteUVInsetBounds& bounds,u32 width,u32 height)
{
    if(!bounds.Valid)return {};
    const float invWidth=1.0f/static_cast<float>(width),invHeight=1.0f/static_cast<float>(height);
    return {((static_cast<float>(bounds.U0)*(1.0f/16.0f))+0.5f)*invWidth,
            ((static_cast<float>(bounds.V0)*(1.0f/16.0f))+0.5f)*invHeight,
            ((static_cast<float>(bounds.U1)*(1.0f/16.0f))-0.5f)*invWidth,
            ((static_cast<float>(bounds.V1)*(1.0f/16.0f))-0.5f)*invHeight};
}
inline bool IsLargeTranslucentTextureDraw(const Polygon* poly)
{
    if (poly->Type == 1 || poly->NumVertices < 3)
        return false;
    if (!poly->Translucent && (((poly->Attr >> 16) & 0x1F) == 31))
        return false;

    s32 minX = 0x7FFFFFFF, minY = 0x7FFFFFFF;
    s32 maxX = -0x7FFFFFFF, maxY = -0x7FFFFFFF;
    for (u32 i = 0; i < poly->NumVertices; i++)
    {
        const Vertex* vtx = poly->Vertices[i];
        const s32 x = static_cast<s32>(vtx->FinalPosition[0]);
        const s32 y = static_cast<s32>(vtx->FinalPosition[1]);
        minX = std::min(minX, x);
        minY = std::min(minY, y);
        maxX = std::max(maxX, x);
        maxY = std::max(maxY, y);
    }

    const s32 width = maxX - minX;
    const s32 height = maxY - minY;
    const s64 area = static_cast<s64>(width) * static_cast<s64>(height);
    return (width >= 80 && height >= 40) ||
           (width >= 160 && height >= 24) ||
           (width >= 40 && height >= 80) ||
           (area >= 4096 && (width >= 64 || height >= 64));
}

}
