// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "OBJSourceLayout.h"
#include "WideCaptureLayout.h"
namespace melonDS
{
// Same whole-screen identity proof used by GL's decoded OBJ capture consumer.
// Source-bank provenance belongs to the caller. Native artwork ahead of any
// capture piece blocks borrowing the complete canvas; artwork behind it does not.
inline bool IsWideCaptureOBJLayout(const u16* oam,u32 control)
{
    WideCaptureLayout layout;
    int capturePriority=-1,otherPriority=512;
    for(u32 i=0;i<128;++i)
    {
        const u32 a0=oam[i*4],a1=oam[i*4+1],a2=oam[i*4+2];
        const u32 transform=(a0>>8)&3,mode=(a0>>10)&3;
        if(transform==2||mode==2||(mode==3&&!(a2>>12)))continue;
        const auto geometry=OBJGeometry::Decode(a0,a1);
        const s32 x=s32(a1<<23)>>23;const u32 y=a0&255;
        if(x>=256||x<=-geometry.BoundWidth||(y>=192&&y+geometry.BoundHeight<=256))continue;
        const int priority=((a2>>10)&3)*128+i;
        const auto source=OBJSourceLayout::Decode(a0,a1,a2,control);
        const bool captured=mode==3&&source.Valid&&source.Stride==512&&source.Base<256*192*2;
        if(!captured){otherPriority=std::min(otherPriority,priority);continue;}
        if(transform!=0||(a0&0x1000)||(a1&0x3000)||(a2>>12)!=15||
            !layout.Add(x,y,geometry.Width,geometry.Height,(source.Base>>1)&255,(source.Base>>9)&255))return false;
        capturePriority=std::max(capturePriority,priority);
    }
    return layout.Complete()&&otherPriority>=capturePriority;
}
}
