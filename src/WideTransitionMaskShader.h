// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace melonDS
{
// Source interpretation and pixel-centre arithmetic are shared. Texture
// resources, sampling state, polygon storage and dispatch stay API-specific.
// Both raster shaders append this during static initialization.
inline constexpr char WideTransitionMaskRules[] = R"(
bool WideTransitionMaskVisible(ivec2 position,ivec2 origin,ivec2 extent,uint mode)
{
    if(mode==0u)return true;
    bool nativePixel=all(greaterThanEqual(position,origin))&&all(lessThan(position,origin+extent));
    return nativePixel!=(mode==2u);
}
vec2 WideTransitionMaskUV(ivec2 position,ivec2 origin,ivec2 extent,vec4 bounds,vec2 repetitions)
{
    vec2 p=vec2(clamp(position-origin,ivec2(0),extent-ivec2(1)));
    p=(p+vec2(0.5))*(256.0/float(extent.x));
    vec2 uv=(p-bounds.xy)/(bounds.zw-bounds.xy);
    return (any(lessThan(uv,vec2(0)))||any(greaterThanEqual(uv,vec2(1)))?vec2(0):uv)*repetitions;
}
)";
}
