// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <algorithm>
namespace melonDS {
// Source-derived levels take precedence over full-sheet topology/atlas policy.
// Backend-specific cropped-source execution remains a separate decision.
inline bool TextureSourceMipScalingEnabled(bool requested,bool filtered,u32 scale)
{
    return requested&&filtered&&scale>1&&(scale&(scale-1))==0;
}
inline u32 TextureMipmapLevelCount(u32 width,u32 height,u32 minimum)
{
    u32 levels=1;
    while(width>1||height>1)
    {
        const u32 nextWidth=std::max(1u,width>>1),nextHeight=std::max(1u,height>>1);
        if(minimum>1&&(nextWidth<minimum||nextHeight<minimum))break;
        width=nextWidth;height=nextHeight;++levels;
    }
    return levels;
}
inline u32 TextureMipmapTexels(u32 width,u32 height,u32 levels)
{
    u32 texels=0;
    for(u32 i=0;i<levels;++i){texels+=width*height;width=std::max(1u,width>>1);height=std::max(1u,height>>1);}
    return texels;
}
inline u32 TextureNativeMipmapLevelCount(u32 width,u32 height,u32 scale,u32 minimum)
{
    u32 nativeLevels=1;while(scale>1){scale>>=1;++nativeLevels;}
    return std::min(TextureMipmapLevelCount(width,height,minimum),nativeLevels);
}
}
