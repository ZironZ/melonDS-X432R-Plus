// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "OBJGeometry.h"
#include <algorithm>
#include <array>
#include <bitset>

namespace melonDS
{
class GPU;
class GPU2D;
bool WideCoverOBJAtPixel(const GPU& gpu, const GPU2D& engine, const u16* oam, int x, int y);
// -1 means a capture-backed, mosaic or transformed mask could cover this pixel.
int WideOBJWindowAtPixel(const GPU& gpu, const GPU2D& engine, const u16* oam, int x, int y);

// Match the decoded GL cover test, including signed X and modulo-256 Y.
// Transparent texels do not shrink these conservative sprite bounds.
inline bool WideCoverSpriteOverlaps(s32 positionX,s32 positionY,s32 width,s32 height,int x,int y)
{
    const int sx=(positionX&511)>=256?(positionX&511)-512:positionX&511;
    return x>=sx&&x<sx+width&&((y-positionY)&255)<height;
}

inline u32 WideCoverSpriteEdges(s32 x,s32 y,s32 width,s32 height,int line)
{
    return (WideCoverSpriteOverlaps(x,y,width,height,0,line) ? 1u : 0u) |
           (WideCoverSpriteOverlaps(x,y,width,height,255,line) ? 2u : 0u);
}

// Resource-independent decode for a backend observing raw OAM. GL can retain
// its decoded sprite list; both use the same overlap and coordinate semantics.
struct WideCoverOBJBounds
{
    struct Rectangle { s32 X,Y,Width,Height; };
    std::array<Rectangle,128> Rectangles{};
    u32 Count=0;

    static WideCoverOBJBounds Decode(const u16* oam,u32 display)
    {
        WideCoverOBJBounds result;
        for(u32 i=0;i<128;++i)
        {
            const u32 a0=oam[i*4],a1=oam[i*4+1],a2=oam[i*4+2];
            if(((a0>>8)&3)==2)continue;
            if(((a0>>10)&3)==3&&(((display&0x60)==0x60)||!(a2>>12)))continue;
            const auto geometry=OBJGeometry::Decode(a0,a1);
            const s32 x=s32(a1<<23)>>23;
            if(x<=-geometry.BoundWidth)continue;
            result.Rectangles[result.Count++]={x,s32(a0&255),geometry.BoundWidth,geometry.BoundHeight};
        }
        return result;
    }
    u32 HorizontalOverlap(u32 y) const
    {
        u32 result=0;
        for(u32 i=0;i<Count&&result!=3;++i)
        {
            const auto& r=Rectangles[i];
            result|=WideCoverSpriteEdges(r.X,r.Y,r.Width,r.Height,y);
        }
        return result;
    }
    std::bitset<256> Columns(u32 y) const
    {
        std::bitset<256> result;
        for(u32 i=0;i<Count;++i)
        {
            const auto& r=Rectangles[i];if(((s32(y)-r.Y)&255)>=r.Height)continue;
            const auto first=std::max(0,r.X),last=std::min(256,r.X+r.Width);
            if(first>=last)continue;
            result|=((~std::bitset<256>{})>>(256-(last-first)))<<first;
        }
        return result;
    }
};
}
