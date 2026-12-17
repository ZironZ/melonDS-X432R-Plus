// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include "types.h"
namespace melonDS::ScreenEffects {
inline u32 TemporalHistorySlots(u32 mode){return mode==2?5:4;}
inline bool TemporalFrameDiscontinuity(bool valid,u32 previous,u32 next)
{
    return valid&&next!=previous&&u32(next-previous)!=1;
}
inline std::string WithTemporalFilter(std::string source)
{
    constexpr const char* code=R"(
vec3 ResolveTemporalScreenColor(vec3 current,vec3 previous1,vec3 previous2,
    vec3 previous3,vec3 previous4,int mode)
{
    if(mode==0)return current;
    if(mode==1)
    {
        bool alternating=(all(equal(current,previous2))||all(equal(previous1,previous3)))&&
            !all(equal(current,previous1))&&!all(equal(current,previous3))&&!all(equal(previous1,previous2));
        return alternating?(current+previous1)*0.5:current;
    }
    const float response=0.333;
    vec3 color=current;float responseFactor=response;
    color+=(previous1-color)*responseFactor;responseFactor*=response;
    color+=(previous2-color)*responseFactor;responseFactor*=response;
    color+=(previous3-color)*responseFactor;responseFactor*=response;
    color+=(previous4-color)*responseFactor;
    return color;
}
)";
    const std::string marker="// SHARED_SCREEN_TEMPORAL_FILTER";
    const auto at=source.find(marker);if(at!=std::string::npos)source.replace(at,marker.size(),code);
    return source;
}
}
