// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ScreenSharpen.h"
#include "ScreenTemporalFilter.h"

namespace melonDS::Vulkan::WindowShaders
{
inline constexpr char Vertex[] = R"glsl(
#version 450
layout(push_constant) uniform Parameters {
    vec2 corners[4]; vec2 extent; uvec2 size; uint first; uint linear; float sharpen; uint stride;
    uvec4 history; uint temporalMode;
} p;
layout(location=0) out vec2 uv;
void main() {
    const int indices[6] = int[6](0,1,2,2,1,3);
    int i = indices[gl_VertexIndex];
    uv = vec2(i & 1, i >> 1);
    gl_Position = vec4(p.corners[i] / p.extent * 2.0 - 1.0, 0, 1);
}
)glsl";

inline std::string Fragment()
{
    constexpr const char* source = R"glsl(
#version 450
layout(set=0,binding=0,std430) readonly buffer Pixels { uint pixels[]; };
layout(set=0,binding=1,std430) readonly buffer History { uint historyPixels[]; };
layout(push_constant) uniform Parameters {
    vec2 corners[4]; vec2 extent; uvec2 size; uint first; uint linear; float sharpen; uint stride;
    uvec4 history; uint temporalMode;
} p;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
layout(constant_id=0) const bool SharpenEnabled=false;
layout(constant_id=1) const bool TemporalEnabled=false;
// SHARED_SCREEN_SHARPEN
// SHARED_SCREEN_TEMPORAL_FILTER
vec4 samplePixel(ivec2 pos) {
    pos = clamp(pos, ivec2(0), ivec2(p.size)-1);
    return unpackUnorm4x8(pixels[p.first + uint(pos.y)*p.stride + uint(pos.x)]).bgra;
}
vec4 spatialPixel(vec2 coord) {
    if (p.linear == 0) return samplePixel(ivec2(floor(coord)));
    else {
        coord -= 0.5;
        ivec2 base = ivec2(floor(coord)); vec2 f = fract(coord);
        return mix(mix(samplePixel(base), samplePixel(base+ivec2(1,0)), f.x),
                    mix(samplePixel(base+ivec2(0,1)), samplePixel(base+ivec2(1,1)), f.x), f.y);
    }
}
vec3 historyPixel(ivec2 pos,uint offset){
    pos=clamp(pos,ivec2(0),ivec2(p.size)-1);
    return unpackUnorm4x8(historyPixels[offset+uint(pos.y)*p.size.x+uint(pos.x)]).bgr;
}
vec3 filteredHistory(vec2 coord,uint offset){
    if(p.linear==0u)return historyPixel(ivec2(floor(coord)),offset);
    coord-=0.5;ivec2 base=ivec2(floor(coord));vec2 f=fract(coord);
    return mix(mix(historyPixel(base,offset),historyPixel(base+ivec2(1,0),offset),f.x),
        mix(historyPixel(base+ivec2(0,1),offset),historyPixel(base+ivec2(1,1),offset),f.x),f.y);
}
vec4 filteredPixel(vec2 coord){
    vec4 current=spatialPixel(coord);if(!TemporalEnabled||p.temporalMode==0u)return current;
    vec3 previous1=filteredHistory(coord,p.history.x),previous2=filteredHistory(coord,p.history.y),previous3=filteredHistory(coord,p.history.z);
    vec3 previous4=p.temporalMode==2u?filteredHistory(coord,p.history.w):vec3(0);
    current.rgb=ResolveTemporalScreenColor(current.rgb,previous1,previous2,previous3,previous4,int(p.temporalMode));
    return current;
}
void main() {
    vec2 coord = uv * vec2(p.size);
    // A nearest sample chooses a texel first. Center all four sharpening
    // taps on its grid so rounding at a half-way boundary cannot skip a tap.
    if (SharpenEnabled && p.sharpen>0.0 && p.linear==0u) coord=floor(coord)+0.5;
    color = filteredPixel(coord);
    if(SharpenEnabled&&p.sharpen>0.0)color.rgb=SharpenScreenColor(color.rgb,
        filteredPixel(coord+vec2(-1,0)).rgb,filteredPixel(coord+vec2(1,0)).rgb,
        filteredPixel(coord+vec2(0,-1)).rgb,filteredPixel(coord+vec2(0,1)).rgb,p.sharpen);
}
)glsl";
    return ScreenEffects::WithTemporalFilter(ScreenEffects::WithSharpen(source));
}
}
