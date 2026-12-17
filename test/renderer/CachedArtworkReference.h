// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>
#include "types.h"

namespace melonDS::TestScenes {
// Independent scalar reference for cached BG RGB placement with sheet-clamped
// taps. Repeating the sample center does not imply wrapping the filter taps.
inline u32 CachedBackgroundRGB(const std::vector<u32>& source,u32 width,u32 height,u32 scale,
    double x,double y,bool clamp,bool linear){
    const s32 ew=width*scale,eh=height*scale;
    if(!clamp){x-=std::floor(x/width)*width;y-=std::floor(y/height)*height;}
    const auto fetch=[&](s32 px,s32 py){return source[std::clamp(py,0,eh-1)*ew+std::clamp(px,0,ew-1)];};
    if(!linear)return (fetch(std::floor(x*scale),std::floor(y*scale))>>2)&0x003F3F3F;
    const double px=x*scale-.5,py=y*scale-.5;const s32 bx=std::floor(px),by=std::floor(py);
    const double fx=px-bx,fy=py-by;u32 result=0;
    for(u32 shift:{0u,8u,16u}){
        const auto channel=[&](s32 dx,s32 dy){return double((fetch(bx+dx,by+dy)>>shift)&255);};
        const double value=(channel(0,0)*(1-fx)+channel(1,0)*fx)*(1-fy)+(channel(0,1)*(1-fx)+channel(1,1)*fx)*fy;
        result|=(u32(std::clamp(std::floor(value),0.,255.))>>2)<<shift;
    }
    return result;
}
}
