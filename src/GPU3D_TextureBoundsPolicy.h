// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D.h"
#include "GPU3D_TextureTypes.h"
#include <algorithm>
#include <vector>

namespace melonDS
{
// Established GL atlas admission, one-native-texel dependency halo and UV
// translation. These policies do not own texture storage or API resources.
inline bool BuildSafeTextureSamplingBounds(const Polygon* poly, u32 texWidth, u32 texHeight, TextureSamplingBounds& bounds)
{
    const auto addUnique=[](s16 value,s16 values[4],int& count) {
        for(int i=0;i<count;++i)if(values[i]==value)return true;
        if(count>=2)return false;
        values[count++]=value;return true;
    };
    bounds = {};
    if (poly->Type == 1 || poly->NumVertices != 4)
        return false;
    if (((poly->TexParam >> 16) & 0xF) != 0)
        return false;

    const s32 maxTexU = static_cast<s32>(texWidth << 4);
    const s32 maxTexV = static_cast<s32>(texHeight << 4);
    s32 minU = 0x7FFFFFFF, minV = 0x7FFFFFFF;
    s32 maxU = -0x7FFFFFFF, maxV = -0x7FFFFFFF;
    s16 uniqueU[4] = {};
    s16 uniqueV[4] = {};
    int uniqueUCount = 0;
    int uniqueVCount = 0;

    for (u32 i = 0; i < poly->NumVertices; i++)
    {
        const s32 u = poly->Vertices[i]->TexCoords[0];
        const s32 v = poly->Vertices[i]->TexCoords[1];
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

    if (uniqueUCount != 2 || uniqueVCount != 2 || minU >= maxU || minV >= maxV)
        return false;

    u32 x0 = static_cast<u32>(minU >> 4);
    u32 y0 = static_cast<u32>(minV >> 4);
    u32 x1 = std::min<u32>(texWidth, static_cast<u32>((maxU + 15) >> 4));
    u32 y1 = std::min<u32>(texHeight, static_cast<u32>((maxV + 15) >> 4));

    if (x0 > 0) x0--;
    if (y0 > 0) y0--;
    if (x1 < texWidth) x1++;
    if (y1 < texHeight) y1++;
    if (x0 >= x1 || y0 >= y1)
        return false;
    if (x0 == 0 && y0 == 0 && x1 == texWidth && y1 == texHeight)
        return false;

    bounds.Valid = true;
    bounds.X0 = static_cast<u16>(x0);
    bounds.Y0 = static_cast<u16>(y0);
    bounds.X1 = static_cast<u16>(x1);
    bounds.Y1 = static_cast<u16>(y1);
    return true;
}

inline bool TextureBoundsRemapCoordinates(const TextureSamplingBounds& bounds)
{
    return bounds.Valid && !bounds.EdgeExtendMargins;
}

inline s32 AdjustTextureCoord(s32 value, u16 origin, u16 end)
{
    const s32 start = static_cast<s32>(origin) << 4;
    const s32 limit = static_cast<s32>(end) << 4;
    return std::min<s32>(std::max<s32>(value, start), limit) - start;
}

inline bool NormalizeTextureSamplingBounds(u32 width,u32 height,const TextureSamplingBounds* source,TextureSamplingBounds& target)
{
    if(!source||!source->Valid)return false;
    const u32 x0=std::min<u32>(source->X0,width),y0=std::min<u32>(source->Y0,height);
    const u32 x1=std::min<u32>(source->X1,width),y1=std::min<u32>(source->Y1,height);
    if(x0>=x1||y0>=y1||(x0==0&&y0==0&&x1==width&&y1==height))return false;
    target={true,source->EdgeExtendMargins,u16(x0),u16(y0),u16(x1),u16(y1)};
    return true;
}

inline void CropTextureToBounds(u32 width,const u32* source,const TextureSamplingBounds& bounds,std::vector<u32>& target)
{
    const u32 w=bounds.X1-bounds.X0,h=bounds.Y1-bounds.Y0;
    target.resize(size_t(w)*h);
    for(u32 y=0;y<h;++y)
    {
        const auto* row=source+size_t(bounds.Y0+y)*width+bounds.X0;
        std::copy(row,row+w,target.data()+size_t(y)*w);
    }
}

inline void EdgeExtendTextureMargins(u32 width, u32 height, u32* data, const TextureSamplingBounds& bounds)
{
    if (!bounds.Valid || !bounds.EdgeExtendMargins)
        return;

    const u32 x0 = std::min<u32>(bounds.X0, width);
    const u32 y0 = std::min<u32>(bounds.Y0, height);
    const u32 x1 = std::min<u32>(bounds.X1, width);
    const u32 y1 = std::min<u32>(bounds.Y1, height);
    if (x0 >= x1 || y0 >= y1)
        return;
    if (x0 == 0 && y0 == 0 && x1 == width && y1 == height)
        return;

    for (u32 y = 0; y < height; y++)
    {
        const u32 srcY = std::min<u32>(std::max<u32>(y, y0), y1 - 1);
        for (u32 x = 0; x < width; x++)
        {
            const u32 srcX = std::min<u32>(std::max<u32>(x, x0), x1 - 1);
            if (srcX == x && srcY == y)
                continue;

            data[static_cast<size_t>(y) * width + x] =
                data[static_cast<size_t>(srcY) * width + srcX];
        }
    }
}

inline u64 TextureSamplingBoundsIdentity(const TextureSamplingBounds& bounds)
{
    return u64(bounds.X0)|(u64(bounds.Y0)<<16)|(u64(bounds.X1)<<32)|(u64(bounds.Y1)<<48)|
        (bounds.EdgeExtendMargins?0x8000000000000000ull:0);
}
}
