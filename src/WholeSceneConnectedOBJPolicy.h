// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <algorithm>
#include <array>
#include <vector>

namespace melonDS
{
struct ConnectedOBJSourceInput
{
    int OAM = -1, MatrixIndex = -1;
    int X = 0, Y = 0, Width = 0, Height = 0, BoundWidth = 0, BoundHeight = 0;
    int Matrix[4] {};
    u32 Mode = 0, Type = 0, Palette = 0, Tile = 0, Stride = 0, Priority = 0;
    bool Mosaic = false;
};

struct ConnectedOBJSourcePair
{
    int Members[2] {-1, -1};
    int X[2] {}, Y[2] {};
    int Width = 0, Height = 0;
};

// First experiment: two consecutive normal OAM entries forming one complete
// tiled source rectangle. Shared matrices alone are not evidence of a join.
inline bool PlanConnectedOBJSourcePair(const ConnectedOBJSourceInput& a,
                                       const ConnectedOBJSourceInput& b,
                                       ConnectedOBJSourcePair& result,
                                       int maximumExtent = 64,
                                       bool consecutive = true, bool completeEdge = true)
{
    if (a.MatrixIndex < 0 || a.MatrixIndex != b.MatrixIndex ||
        (consecutive && b.OAM != a.OAM + 1) || a.Mode != 0 || b.Mode != 0 ||
        a.Type > 1 || a.Type != b.Type || a.Mosaic || b.Mosaic ||
        a.Priority != b.Priority || a.Palette != b.Palette || a.Stride != b.Stride ||
        a.Width <= 0 || a.Height <= 0 || b.Width <= 0 || b.Height <= 0)
        return false;
    for (int i = 0; i < 4; i++)
        if (a.Matrix[i] != b.Matrix[i]) return false;
    if (s64(a.Matrix[0]) * a.Matrix[3] == s64(a.Matrix[1]) * a.Matrix[2])
        return false;

    // OAM positions wrap at 512 horizontally and 256 vertically. Compare
    // centers on the nearest periodic image, then map exactly to source space.
    auto wrap = [](int value, int period) {
        return ((value + period / 2) % period + period) % period - period / 2;
    };
    s64 dx2 = wrap(2 * (b.X - a.X) + b.BoundWidth - a.BoundWidth, 1024);
    s64 dy2 = wrap(2 * (b.Y - a.Y) + b.BoundHeight - a.BoundHeight, 512);
    s64 sx512 = dx2 * a.Matrix[0] + dy2 * a.Matrix[1] + (a.Width - b.Width) * 256;
    s64 sy512 = dx2 * a.Matrix[2] + dy2 * a.Matrix[3] + (a.Height - b.Height) * 256;
    if (sx512 % 512 != 0 || sy512 % 512 != 0) return false;
    int sx = int(sx512 / 512), sy = int(sy512 / 512);
    bool vertical = (sy == a.Height || sy == -b.Height) &&
        (completeEdge ? sx == 0 && a.Width == b.Width : sx < a.Width && sx + b.Width > 0);
    bool horizontal = (sx == a.Width || sx == -b.Width) &&
        (completeEdge ? sy == 0 && a.Height == b.Height : sy < a.Height && sy + b.Height > 0);
    if (!vertical && !horizontal) return false;
    if (sx % 8 != 0 || sy % 8 != 0) return false;
    // The decoder must address the adjoining tiles of the same source layout.
    s64 expectedTile = s64(a.Tile) + (sy / 8) * s64(a.Stride) + (sx / 8) * (a.Type == 0 ? 32 : 64);
    if (expectedTile != b.Tile) return false;
    int minX = std::min(0, sx), minY = std::min(0, sy);
    result.Width = std::max(a.Width, sx + b.Width) - minX;
    result.Height = std::max(a.Height, sy + b.Height) - minY;
    if (result.Width > maximumExtent || result.Height > maximumExtent) return false;
    result.X[0] = -minX; result.Y[0] = -minY;
    result.X[1] = sx - minX; result.Y[1] = sy - minY;
    return true;
}

// Select complete, unambiguous two-piece sources. Count oversized neighbors
// before applying the source-cache limit: a three-piece object must not become
// a partial pair just because its other edge exceeds that limit. Inputs keep
// OAM order, including ineligible entries; each member retains its own drawing
// bounds, order and effects after source reconstruction.
inline std::vector<ConnectedOBJSourcePair> PlanConnectedOBJSourcePairs(
    const ConnectedOBJSourceInput* sources, int count, int maximumExtent = 64)
{
    count = std::clamp(count, 0, 128);
    std::array<int,128> degree {};
    std::vector<ConnectedOBJSourcePair> candidates;
    for (int i = 0; i + 1 < count; ++i)
    {
        ConnectedOBJSourcePair pair;
        if (!PlanConnectedOBJSourcePair(sources[i], sources[i + 1], pair, 128)) continue;
        pair.Members[0] = i;
        pair.Members[1] = i + 1;
        candidates.push_back(pair);
        ++degree[i];
        ++degree[i + 1];
    }
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](const auto& pair) {
        return degree[pair.Members[0]] != 1 || degree[pair.Members[1]] != 1 ||
            pair.Width > maximumExtent || pair.Height > maximumExtent;
    }), candidates.end());
    return candidates;
}

struct ConnectedOBJSourceMember { int Index, X, Y; };
struct ConnectedOBJSourceAssembly
{
    std::vector<ConnectedOBJSourceMember> Members;
    int Width = 0, Height = 0;
};

// Complete edge-connected rectangles, including grids and unequal tiled pieces.
// Never salvage a pair from an oversized, overlapping or incomplete component.
// There are at most 128 inputs: adjacency traversal and overlap proof are O(n²)
// and run only when the caller's OAM/source-control snapshot changes.
inline std::vector<ConnectedOBJSourceAssembly> PlanConnectedOBJSourceAssemblies(
    const ConnectedOBJSourceInput* sources, int count, int maximumExtent = 64)
{
    count = std::clamp(count, 0, 128);
    std::array<int,128> component; component.fill(-1);
    std::array<int,128> x {}, y {};
    std::vector<ConnectedOBJSourceAssembly> result;
    for (int root = 0; root < count; ++root)
    {
        if (component[root] >= 0 || sources[root].MatrixIndex < 0) continue;
        std::vector<int> members {root}; component[root] = root;
        x[root] = y[root] = 0;
        bool consistent = true;
        for (size_t next = 0; next < members.size(); ++next)
        {
            const int a = members[next];
            for (int b = 0; b < count; ++b)
            {
                if (a == b || sources[b].MatrixIndex < 0) continue;
                ConnectedOBJSourcePair edge;
                if (!PlanConnectedOBJSourcePair(sources[a], sources[b], edge, 128, false, false)) continue;
                const int bx = x[a] + edge.X[1] - edge.X[0], by = y[a] + edge.Y[1] - edge.Y[0];
                if (component[b] < 0) { component[b] = root; x[b] = bx; y[b] = by; members.push_back(b); }
                else if (component[b] != root || x[b] != bx || y[b] != by)
                    consistent = false;
            }
        }
        if (members.size() < 2 || !consistent) continue;
        int left = 0, top = 0, right = 0, bottom = 0, firstOAM = 128, lastOAM = -1;
        int area = 0;
        for (int a : members)
        {
            left = std::min(left, x[a]); top = std::min(top, y[a]);
            right = std::max(right, x[a] + sources[a].Width); bottom = std::max(bottom, y[a] + sources[a].Height);
            firstOAM = std::min(firstOAM, sources[a].OAM); lastOAM = std::max(lastOAM, sources[a].OAM);
            area += sources[a].Width * sources[a].Height;
            for (int b : members) if (a != b && x[a] < x[b] + sources[b].Width && x[b] < x[a] + sources[a].Width &&
                y[a] < y[b] + sources[b].Height && y[b] < y[a] + sources[a].Height) consistent = false;
        }
        if (!consistent || lastOAM - firstOAM + 1 != int(members.size()) || right - left > maximumExtent ||
            bottom - top > maximumExtent || area != (right - left) * (bottom - top)) continue;
        std::sort(members.begin(), members.end(), [&](int a, int b) { return sources[a].OAM < sources[b].OAM; });
        ConnectedOBJSourceAssembly assembly; assembly.Width = right - left; assembly.Height = bottom - top;
        for (int a : members) assembly.Members.push_back({a, x[a] - left, y[a] - top});
        result.push_back(std::move(assembly));
    }
    return result;
}
}
