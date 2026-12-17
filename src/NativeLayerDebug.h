// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
namespace melonDS {
struct NativeLayerDebugRGB {u8 r,g,b;};
constexpr NativeLayerDebugRGB NativeLayerDebugTint(int mask,int special)
{
    if(special==1)return {255,0,255};
    if(mask==1)return {255,89,51};
    if(mask==2)return {51,255,51};
    if(mask==4)return {51,179,255};
    if(mask==8)return {255,191,51};
    if(mask==16)return {255,255,51};
    if(mask==32)return {153,153,153};
    return {255,255,255};
}
constexpr u32 DecodeNativeLayerMeta(u32 pixel)
{
    const auto top=NativeLayerDebugTint(pixel&255,(pixel>>16)&3);
    const auto second=NativeLayerDebugTint((pixel>>8)&255,0);
    return u32((top.r*3+second.r)/4)|(u32((top.g*3+second.g)/4)<<8)|
        (u32((top.b*3+second.b)/4)<<16)|0xFF000000u;
}
constexpr u32 DecodeNativeLayerCoverage(u32 pixel){return (pixel&0x0000FFFFu)|0xFF000000u;}
}
