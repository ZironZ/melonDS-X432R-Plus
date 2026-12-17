// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D.h"
namespace melonDS::TestScenes
{
inline void SetTriangle(GPU3D& gpu, melonDS::Polygon& triangle, Vertex (&vertices)[3])
{
    constexpr s32 positions[3][2] = {{20, 24}, {20, 104}, {100, 24}};
    for (int i = 0; i < 3; ++i)
    {
        for (int axis = 0; axis < 2; ++axis)
        {
            vertices[i].FinalPosition[axis] = positions[i][axis];
            vertices[i].HiresPosition[axis] = positions[i][axis] * 16 + 12;
        }
        vertices[i].FinalColor[0] = 511;
        triangle.Vertices[i] = &vertices[i];
        triangle.FinalW[i] = 1024;
        triangle.FinalZ[i] = 0x400000;
    }
    triangle.NumVertices = 3;
    triangle.VTop = 0;
    triangle.VBottom = 1;
    triangle.FacingView = true;
    triangle.Attr = 31u << 16;
    gpu.RenderPolygonRAM[0] = &triangle;
    gpu.RenderNumPolygons = 1;
    gpu.RenderDispCnt = 0;
    gpu.RenderClearAttr1 = 0;
    gpu.RenderClearAttr2 = 0x7FFF;
}
}
