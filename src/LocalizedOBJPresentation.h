// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include "OBJGeometry.h"
#include "LocalizedArtworkCoverage.h"
#include "TiledBGSourceLayout.h"

namespace melonDS
{
// DS OBJ wins a priority tie with BG. At priority 3, the highest-numbered
// enabled BG can therefore be resolved over backdrop without hiding any
// lower operand. The caller must also rule out effects and special layers.
inline u32 FindLocalizedTextUnderlay(u32 textMask, u32 priorities)
{
    for (int bg=3;bg>=0;--bg)
        if ((textMask&(1u<<bg)) && ((priorities>>(2*bg))&3u)==3u) return u32(bg);
    return 4;
}

// Keep individual RGB products for the lower planes. The ordered shader
// still selects the first nontransparent texel at each sample. Only the
// deepest plane may bake in backdrop, and only if no OBJ can lie behind it.
struct AffineTextStack
{
    u32 Layers=0, Opaque=4;
};

inline AffineTextStack PlanAffineTextStack(u32 enabled, u32 plainText, u32 priorities,
                                           u32 front, u32 objPriorities)
{
    if (front>=4 || !(enabled&(1u<<front))) return {};
    const u32 lower=enabled&~(1u<<front);
    if (!lower || (lower&plainText)!=lower) return {};
    const auto key=[&](u32 bg){return (((priorities>>(2*bg))&3u)<<2)|bg;};
    u32 bottom=front;
    for (u32 bg=0;bg<4;++bg)
        if (lower&(1u<<bg))
        {
            if (key(bg)<key(front)) return {};
            if (key(bg)>key(bottom)) bottom=bg;
        }
    const bool behind=(objPriorities>>(1+(key(bottom)>>2)))!=0;
    return {lower,behind ? 4u : bottom};
}

// Bound the local compositor by the rows each OAM version actually owned.
// An affine sprite at identity still needs the same filter as its next pose.
struct LocalizedOBJFootprint
{
    int Left=256, Top=192, Right=0, Bottom=0;
    bool Ordinary=false;
    LocalizedArtworkCoverage Coverage;

    bool Include(const u16* oam, int firstRow, int endRow)
    {
        for (int i=0;i<128;++i)
        {
            const auto* a=oam+4*i;
            if ((a[0]&0x300)==0x200) continue;
            const auto box=OBJGeometry::Decode(a[0],a[1]);
            const int x=int(a[1]&255)-int(a[1]&256), y=a[0]&255;
            if (x+box.BoundWidth<=0 || (y>=192 && y+box.BoundHeight<=256)) continue;
            if (a[0]&0x1c00) return false; // Special material, window or mosaic.
            if (!(a[0]&0x100)) { Ordinary=true; continue; }
            const auto* matrix=oam+16*((a[1]>>9)&31)+3;
            for (int row=firstRow;row<endRow;++row)
            {
                const int sy=(row-y)&255;
                if (sy>=box.BoundHeight) continue;
                int first=std::max(0,-x), end=std::min(box.BoundWidth,256-x);
                const auto clip=[&](int size,int dx,int dy) {
                    const int origin=size*128-(box.BoundWidth/2)*dx+(sy-box.BoundHeight/2)*dy;
                    const int before=(std::max(dx,0)+std::max(dy,0)+255)/256;
                    const int after=(std::max(-dx,0)+std::max(-dy,0)+255)/256;
                    AffineTileBounds::Clip(origin,dx,-before,size+after,first,end);
                };
                clip(box.Width,s16(matrix[0]),s16(matrix[4]));
                clip(box.Height,s16(matrix[8]),s16(matrix[12]));
                if (first>=end) continue;
                Coverage.Include(i,x+first,x+end,row);
                Left=std::min(Left,x+first);
                Right=std::max(Right,x+end);
                Top=std::min(Top,row);
                Bottom=std::max(Bottom,row+1);
            }
        }
        return true;
    }
};

struct LocalizedAffineArtwork
{
    int Left=256, Right=0;
    bool Transformed=false;
};

inline LocalizedAffineArtwork FindLocalizedAffineArtwork(const u16* oam)
{
    LocalizedAffineArtwork artwork;
    for (int i=0;i<128;++i)
    {
        const u16* a=oam+4*i;
        if ((a[0]&0x1d00u)!=0x100u) continue;
        const auto box=OBJGeometry::Decode(a[0],a[1]);
        const int x=int(a[1]&255)-int(a[1]&256), y=a[0]&255;
        if (x+box.BoundWidth<=0 || (y>=192 && y+box.BoundHeight<=256)) continue;
        artwork.Left=std::min(artwork.Left,std::max(0,x));
        artwork.Right=std::max(artwork.Right,std::min(256,x+box.BoundWidth));
        const auto* m=oam+16*((a[1]>>9)&31)+3;
        artwork.Transformed|=m[0]!=256 || m[4] || m[8] || m[12]!=256;
    }
    return artwork;
}

// The separate presentation operand must be in front of every enabled BG
// and potential OBJ at its position. Restrict it to one small, unflipped,
// normal sprite on a screen with a transformed lower-priority companion.
// Do not use the companion's position to admit it: moving an affine sprite
// across the screen must not switch an unchanged foreground sprite's filter.
struct LocalizedOBJMarker
{
    int Index=-1, X=0, Y=0, Width=0, Height=0;
    bool operator==(const LocalizedOBJMarker& other) const
    {
        return Index==other.Index && X==other.X && Y==other.Y && Width==other.Width && Height==other.Height;
    }
};

inline LocalizedOBJMarker FindLocalizedOBJMarker(const u16* oam)
{
    // UI pictures often consist of several touching OAM rectangles. Do not
    // scale one tile as a standalone sprite, even if no pixels overlap.
    const auto isolated=[oam](const LocalizedOBJMarker& marker) {
        for (int i=0;i<128;++i)
        {
            const u16* a=oam+4*i;
            if (i==marker.Index || (a[2]&0x0c00u) || ((a[0]>>8)&3u)==2u) continue;
            const auto box=OBJGeometry::Decode(a[0],a[1]);
            const int x=int(a[1]&255)-int(a[1]&256), y=a[0]&255;
            if (x>marker.X+marker.Width || x+box.BoundWidth<marker.X) continue;
            if ((y<=marker.Y+marker.Height && y+box.BoundHeight>=marker.Y) ||
                y+box.BoundHeight>=256+marker.Y) return false;
        }
        return true;
    };
    LocalizedOBJMarker marker;
    bool transformed=false;
    for (int i=0;i<128;++i)
    {
        const u16* a=oam+4*i;
        const u32 transform=(a[0]>>8)&3u, priority=(a[2]>>10)&3u;
        if (transform==2u) continue;
        const auto box=OBJGeometry::Decode(a[0],a[1]);
        const int x=int(a[1]&255)-int(a[1]&256), y=a[0]&255;
        if (x+box.BoundWidth<=0 || (y>=192 && y+box.BoundHeight<=256)) continue;
        if (transform&1u)
        {
            if (priority && !(a[0]&0x1c00u))
            {
                const auto* m=oam+16*((a[1]>>9)&31)+3;
                transformed|=m[0]!=256 || m[4] || m[8] || m[12]!=256;
            }
            continue;
        }
        if (priority || (a[0]&0x1c00u) || (a[1]&0x3000u) ||
            x<0 || y+box.Height>192 || x+box.Width>256 || box.Width>16 || box.Height>16)
            continue;
        const LocalizedOBJMarker candidate{i,x,y,box.Width,box.Height};
        if (isolated(candidate))
        {
            if (marker.Index>=0) return {};
            marker=candidate;
        }
    }
    return transformed ? marker : LocalizedOBJMarker{};
}
}
