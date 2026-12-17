// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D_TextureBoundsPolicy.h"
#include "GPU3D_TexcacheDecode.h"
#include <unordered_map>

namespace melonDS
{
inline s32 ClampTextureCoordinate(s32 coord, s32 maxCoord)
{
    return std::min<s32>(std::max<s32>(coord, 0), maxCoord);
}

struct TextureFrameEdgeExtendCandidate
{
    u32 TexParam = 0;
    u32 TexPalette = 0;
    u32 Width = 0;
    u32 Height = 0;
    bool Valid = true;
    bool Seen = false;
    u32 X0 = 0;
    u32 Y0 = 0;
    u32 X1 = 0;
    u32 Y1 = 0;
};

using TextureFrameEdgeExtendCandidateMap = std::unordered_map<u64, size_t>;

inline u64 MakeTextureFrameEdgeExtendCandidateKey(u32 texParam, u32 texPalette)
{
    return (static_cast<u64>(texParam) << 32) | texPalette;
}

inline bool GetTextureDrawBounds(const Polygon* poly, u32 texWidth, u32 texHeight,
                                 u32& x0, u32& y0, u32& x1, u32& y1)
{
    if (poly->Type == 1 || poly->NumVertices < 3 || poly->NumVertices > 10)
        return false;

    const s32 maxTexU = static_cast<s32>(texWidth << 4);
    const s32 maxTexV = static_cast<s32>(texHeight << 4);
    s32 minU = 0x7FFFFFFF, minV = 0x7FFFFFFF;
    s32 maxU = -0x7FFFFFFF, maxV = -0x7FFFFFFF;

    for (u32 i = 0; i < poly->NumVertices; i++)
    {
        const s32 u = ClampTextureCoordinate(poly->Vertices[i]->TexCoords[0], maxTexU);
        const s32 v = ClampTextureCoordinate(poly->Vertices[i]->TexCoords[1], maxTexV);
        minU = std::min(minU, u);
        minV = std::min(minV, v);
        maxU = std::max(maxU, u);
        maxV = std::max(maxV, v);
    }

    if (minU >= maxU || minV >= maxV)
        return false;

    x0 = static_cast<u32>(std::max<s32>(0, minU >> 4));
    y0 = static_cast<u32>(std::max<s32>(0, minV >> 4));
    x1 = std::min<u32>(texWidth, static_cast<u32>((maxU + 15) >> 4));
    y1 = std::min<u32>(texHeight, static_cast<u32>((maxV + 15) >> 4));
    return x0 < x1 && y0 < y1;
}

inline TextureFrameEdgeExtendCandidate& FindOrAddEdgeExtendCandidate(
    std::vector<TextureFrameEdgeExtendCandidate>& candidates,
    TextureFrameEdgeExtendCandidateMap& candidateMap,
    u32 texParam, u32 texPalette, u32 width, u32 height)
{
    const u64 key = MakeTextureFrameEdgeExtendCandidateKey(texParam, texPalette);
    auto it = candidateMap.find(key);
    if (it != candidateMap.end())
        return candidates[it->second];

    candidates.push_back({});
    candidateMap.emplace(key, candidates.size() - 1);
    TextureFrameEdgeExtendCandidate& candidate = candidates.back();
    candidate.TexParam = texParam;
    candidate.TexPalette = texPalette;
    candidate.Width = width;
    candidate.Height = height;
    return candidate;
}

inline void AccumulateTextureFrameEdgeExtendCandidate(
    const Polygon* poly, bool texEnable,
    std::vector<TextureFrameEdgeExtendCandidate>& candidates,
    TextureFrameEdgeExtendCandidateMap& candidateMap)
{
    const u32 texParam = poly->TexParam & ~0xC00F0000;
    const u32 textype = (texParam >> 26) & 0x7;
    if (!texEnable || !textype)
        return;

    const u32 texWidth = TextureWidth(texParam);
    const u32 texHeight = TextureHeight(texParam);
    TextureFrameEdgeExtendCandidate& candidate =
        FindOrAddEdgeExtendCandidate(candidates, candidateMap, texParam, poly->TexPalette, texWidth, texHeight);

    u32 x0, y0, x1, y1;
    const bool eligible = ((poly->TexParam >> 16) & 0xF) == 0 &&
        GetTextureDrawBounds(poly, texWidth, texHeight, x0, y0, x1, y1);
    if (!eligible)
    {
        candidate.Valid = false;
        return;
    }

    if (!candidate.Seen)
    {
        candidate.Seen = true;
        candidate.X0 = x0;
        candidate.Y0 = y0;
        candidate.X1 = x1;
        candidate.Y1 = y1;
    }
    else
    {
        candidate.X0 = std::min(candidate.X0, x0);
        candidate.Y0 = std::min(candidate.Y0, y0);
        candidate.X1 = std::max(candidate.X1, x1);
        candidate.Y1 = std::max(candidate.Y1, y1);
    }
}

inline void AccumulateTextureFrameEdgeExtendCandidates(Polygon* const* polygons, int count, bool enabled,
    std::vector<TextureFrameEdgeExtendCandidate>& candidates, TextureFrameEdgeExtendCandidateMap& map)
{
    for (int i=0; i<count; ++i)
        AccumulateTextureFrameEdgeExtendCandidate(polygons[i], enabled, candidates, map);
}

inline bool FindTextureFrameEdgeExtendBounds(const std::vector<TextureFrameEdgeExtendCandidate>& candidates,
                                             const TextureFrameEdgeExtendCandidateMap& candidateMap,
                                             u32 texParam, u32 texPalette, TextureSamplingBounds& bounds)
{
    const u64 key = MakeTextureFrameEdgeExtendCandidateKey(texParam, texPalette);
    auto it = candidateMap.find(key);
    if (it == candidateMap.end() || it->second >= candidates.size())
        return false;

    const TextureFrameEdgeExtendCandidate& candidate = candidates[it->second];
    if (!candidate.Valid || !candidate.Seen)
        return false;
    if (candidate.Width == 0 || candidate.Height == 0 ||
        candidate.X0 >= candidate.X1 || candidate.Y0 >= candidate.Y1)
        return false;
    if (candidate.X0 == 0 && candidate.Y0 == 0 &&
        candidate.X1 == candidate.Width && candidate.Y1 == candidate.Height)
        return false;

    const u32 horizontalTailThreshold = std::max<u32>(16, candidate.Width / 8);
    const u32 verticalTailThreshold = std::max<u32>(16, candidate.Height / 8);
    const bool hasSignificantTail =
        candidate.X0 >= horizontalTailThreshold ||
        candidate.Width - candidate.X1 >= horizontalTailThreshold ||
        candidate.Y0 >= verticalTailThreshold ||
        candidate.Height - candidate.Y1 >= verticalTailThreshold;
    if (!hasSignificantTail)
        return false;

    bounds = {};
    bounds.Valid = true;
    bounds.EdgeExtendMargins = true;
    bounds.X0 = static_cast<u16>(candidate.X0);
    bounds.Y0 = static_cast<u16>(candidate.Y0);
    bounds.X1 = static_cast<u16>(candidate.X1);
    bounds.Y1 = static_cast<u16>(candidate.Y1);
    return true;
}
}
