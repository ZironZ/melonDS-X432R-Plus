// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <optional>
#include "WideWindowPolicy.h"
namespace melonDS
{
struct WideSceneRow
{
    static constexpr u32 CaptureShift=8,CaptureMask=15u<<CaptureShift;
    static constexpr u32 DirectVRAM=4,ComposedCapture=8,DeferredCapture=16;
    static constexpr u32 LetterboxShift=12; // five display-only bits for each row's symmetric inset
    u32 WinRegs=0xFFFFFFFFu,WinMask=0,OBJWindowEnabled=0;
    s32 WinPos[4]{256,256,256,256};
    u32 BGPrio[4]{~0u,~0u,~0u,~0u},EnableOBJ=0,Enable3D=0;
    u32 BlendCnt=0,BlendCoef[4]{},BackColor=0;
    // Display base override, master mode/factor, flags: routing bit 0, live bit 1.
    std::array<s32,4> Display{};
    bool Identity3D=true;
    u32 SourceLayer=0;
    s32 BGOffset[4][2]{};
    u32 BGMosaicEnable[4]{};
};
using WideSceneRows=std::array<std::array<WideSceneRow,192>,2>;
struct WideFramePlan
{
    struct Edge{std::array<u32,4> Current{},Captured{};};
    std::array<Edge,448> Edges;
    std::array<std::array<s32,4>,384> Display;
};
// Resource-independent native perimeter policy. Corners remain an intersection
// of independently proven axes in the consumer, as in GL's rectangular path.
inline WideFramePlan BuildWideLiveFramePlan(const WideSceneRows& rows,int width,int height,bool sourceACanvas=false,
                                            bool completeFrame=true, const u8* edgeOBJ=nullptr)
{
    WideFramePlan result{};
    // Capture source A is Engine A's graphics canvas before the LCD display
    // mux. A simultaneous VRAM/FIFO display must not substitute its retained
    // product, layer identity or direct-VRAM policy for that canvas.
    std::optional<std::array<WideSceneRow,192>> canvas;
    if(sourceACanvas)
    {
        canvas.emplace(rows[0]);
        for(auto& row:*canvas){row.SourceLayer=0;row.Display[3]&=1;}
    }
    for(u32 engine=0;engine<2;++engine)
    {
        const auto* source=engine==0&&canvas?canvas->data():rows[engine].data();
        const bool expandVertical=height>192&&CanExpandVerticalNarrowBorder(source);
        for(u32 y=0;y<192;++y)result.Display[engine*192+y]=source[y].Display;
        const auto set=[&](u32 index,u32 side,int x,int y)
        {
            const auto& row=source[y];
            if(height>192&&row.SourceLayer==0&&!row.Identity3D)return;
            const u32 slot=engine*2+side;
            if(row.Display[3]&WideSceneRow::DirectVRAM)
            {
                result.Edges[index].Current[slot]=WideEdgeVisible;
                result.Edges[index].Captured[slot]=WideEdgeVisible;
                return;
            }
            if(height>192&&width>256)
            {
                result.Edges[index].Current[slot]=MakeRectangularWindowPolicy(source,row.SourceLayer,x,y,expandVertical);
                result.Edges[index].Captured[slot]=MakeRectangularWindowPolicy(source,row.SourceLayer,x,y,expandVertical,true);
            }
            else if(height>192)
            {
                result.Edges[index].Current[slot]=MakeVerticalWindowPolicy(source,row.SourceLayer,x,side,expandVertical);
                result.Edges[index].Captured[slot]=MakeVerticalWindowPolicy(source,row.SourceLayer,x,side,expandVertical,true);
            }
            else
            {
                result.Edges[index].Current[slot]=MakeWideWindowEdgePolicy(row,row.SourceLayer,side!=0,row.OBJWindowEnabled!=0);
                result.Edges[index].Captured[slot]=MakeWideWindowPolicy(row,row.SourceLayer,x,row.OBJWindowEnabled!=0,true);
            }
        };
        if(width>256)for(u32 y=0;y<192;++y)for(u32 side=0;side<2;++side)set(y,side,side?255:0,y);
        if(height>192)for(u32 x=0;x<256;++x)for(u32 side=0;side<2;++side)set(192+x,side,x,side?191:0);
    }
    if (!sourceACanvas && completeFrame && width>256)
    {
        const auto box=FindWideLetterbox(rows[0].data(),edgeOBJ);
        for (int y=box.First;y<box.End;++y)
        {
            const auto& row=rows[0][y];
            if (!(row.Display[3]&2) || row.Display[0]>=0 || (height>192 && !row.Identity3D)) continue;
            result.Display[y][3]|=box.ExtendRow(y,row,result.Edges[y])<<WideSceneRow::LetterboxShift;
        }
    }
    return result;
}
}
