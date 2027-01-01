// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D.h"
#include "GPU3D_TextureTypes.h"
#include <algorithm>
#include <array>
#include <unordered_map>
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

// Center constant native texel-boundary coordinates under filtered sampling so
// constant-axis polygons sample the texel nearest sampling selects instead of
// straddling an adjacent transparent or mismatched border texel.
inline std::array<s32, 2> ConstantBoundaryTexcoordOffset(const Polygon* poly)
{
    if (!poly || poly->NumVertices == 0)
        return {0, 0};

    std::array<s32, 2> offset{0, 0};
    for (int axis = 0; axis < 2; ++axis)
    {
        const s16 first = poly->Vertices[0]->TexCoords[axis];
        if ((first & 0xF) != 0)
            continue;
        bool constant = true;
        for (u32 i = 1; i < poly->NumVertices; ++i)
        {
            if (poly->Vertices[i]->TexCoords[axis] != first)
            {
                constant = false;
                break;
            }
        }
        if (constant)
            offset[axis] = 8;
    }
    return offset;
}

struct SpriteUnusedRepeatTextureState
{
    u8 SeenZeroMask = 0;
    u8 SeenMaxMask = 0;
    u8 DisallowedMask = 0;
};

using SpriteUnusedRepeatTextureMap = std::unordered_map<u64, SpriteUnusedRepeatTextureState>;

inline u64 MakeSpriteUnusedRepeatTextureKey(u32 texParam, u32 texPalette)
{
    return (static_cast<u64>(texParam & ~0xC00F0000u) << 32) | texPalette;
}

inline void AccumulateSpriteUnusedRepeatPolygon(const Polygon* poly, bool texEnable,
                                                SpriteUnusedRepeatTextureMap& map)
{
    if (!poly || !texEnable || poly->IsShadowMask || poly->NumVertices == 0)
        return;
    const u32 textype = (poly->TexParam >> 26) & 0x7;
    if (!textype)
        return;

    const u64 key = MakeSpriteUnusedRepeatTextureKey(poly->TexParam, poly->TexPalette);
    SpriteUnusedRepeatTextureState& state = map[key];
    if (((poly->TexParam >> 30) & 0x3) != 0)
    {
        state.DisallowedMask |= 3u;
        return;
    }

    const s32 maxTexU = static_cast<s32>((8u << ((poly->TexParam >> 20) & 7)) << 4);
    const s32 maxTexV = static_cast<s32>((8u << ((poly->TexParam >> 23) & 7)) << 4);
    for (u32 i = 0; i < poly->NumVertices; ++i)
    {
        const s32 u = poly->Vertices[i]->TexCoords[0];
        const s32 v = poly->Vertices[i]->TexCoords[1];
        if (u < 0 || u > maxTexU)
            state.DisallowedMask |= 1u;
        else
        {
            if (u == 0) state.SeenZeroMask |= 1u;
            if (u == maxTexU) state.SeenMaxMask |= 1u;
        }
        if (v < 0 || v > maxTexV)
            state.DisallowedMask |= 2u;
        else
        {
            if (v == 0) state.SeenZeroMask |= 2u;
            if (v == maxTexV) state.SeenMaxMask |= 2u;
        }
    }
}

// Identifies non-mirrored REPEAT axes on axis-aligned sprite quads whose
// coordinates span a partial texture period touching only one wrap boundary
// (0 or maxTex) and where no draw of the same texture in the frame wraps or
// reaches both opposite boundaries on that axis. Returns a 2-bit mask
// (bit 0 = S, bit 1 = T) safe to clamp with hardware CLAMP_TO_EDGE when filtered.
inline u8 CandidateSpriteUnusedRepeatClampMask(const Polygon* poly, u32 texWidth, u32 texHeight)
{
    if (!poly || poly->Type == 1 || poly->NumVertices != 4 || poly->IsShadowMask)
        return 0;
    if (((poly->TexParam >> 30) & 0x3) != 0)
        return 0;

    u8 eligibleWrapAxes = 0;
    for (int axis = 0; axis < 2; ++axis)
    {
        const bool wrap = ((poly->TexParam >> (16 + axis)) & 1) != 0;
        const bool mirror = ((poly->TexParam >> (18 + axis)) & 1) != 0;
        if (wrap && !mirror)
            eligibleWrapAxes |= static_cast<u8>(1u << axis);
    }
    if (!eligibleWrapAxes)
        return 0;

    const auto addUnique = [](auto value, auto* values, int& count) {
        for (int i = 0; i < count; ++i)
            if (values[i] == value)
                return true;
        if (count >= 2)
            return false;
        values[count++] = value;
        return true;
    };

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

    for (u32 i = 0; i < poly->NumVertices; ++i)
    {
        const Vertex* vtx = poly->Vertices[i];
        if (!addUnique(vtx->FinalPosition[0], uniqueX, uniqueXCount) ||
            !addUnique(vtx->FinalPosition[1], uniqueY, uniqueYCount))
            return 0;

        const s32 u = vtx->TexCoords[0];
        const s32 v = vtx->TexCoords[1];
        if (u < 0 || v < 0 || u > maxTexU || v > maxTexV)
            return 0;
        if (!addUnique(static_cast<s16>(u), uniqueU, uniqueUCount) ||
            !addUnique(static_cast<s16>(v), uniqueV, uniqueVCount))
            return 0;

        minU = std::min(minU, u);
        minV = std::min(minV, v);
        maxU = std::max(maxU, u);
        maxV = std::max(maxV, v);
    }

    if (uniqueXCount != 2 || uniqueYCount != 2 ||
        uniqueUCount != 2 || uniqueVCount != 2)
        return 0;
    if (maxU - minU < 32 || maxV - minV < 32)
        return 0;

    u8 mask = 0;
    if ((eligibleWrapAxes & 1u) != 0 &&
        ((minU == 0 && maxU < maxTexU) || (minU > 0 && maxU == maxTexU)))
    {
        mask |= 1u;
    }
    if ((eligibleWrapAxes & 2u) != 0 &&
        ((minV == 0 && maxV < maxTexV) || (minV > 0 && maxV == maxTexV)))
    {
        mask |= 2u;
    }
    return mask;
}

inline u8 SpriteUnusedRepeatClampMask(const Polygon* poly, u32 texWidth, u32 texHeight,
                                      const SpriteUnusedRepeatTextureMap& map)
{
    const u8 candidate = CandidateSpriteUnusedRepeatClampMask(poly, texWidth, texHeight);
    if (!candidate)
        return 0;

    const u64 key = MakeSpriteUnusedRepeatTextureKey(poly->TexParam, poly->TexPalette);
    const auto it = map.find(key);
    if (it == map.end())
        return candidate;

    const SpriteUnusedRepeatTextureState& state = it->second;
    const u8 blocked = state.DisallowedMask | (state.SeenZeroMask & state.SeenMaxMask);
    return static_cast<u8>(candidate & ~blocked);
}

}
