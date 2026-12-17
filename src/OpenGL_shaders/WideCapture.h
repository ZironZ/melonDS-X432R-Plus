// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../WideColorShader.h"
static const std::string kWideCaptureSource = ::melonDS::WithWideColorRules(R"(#version 140
uniform sampler2D InputA;
uniform sampler2D InputB;
uniform int uWidth;
uniform int uOverlap;
uniform bool uFullWidth;
uniform bool uSourceBFullWidth;
uniform bvec2 uCompose;
uniform int uMode;
uniform ivec2 uBlend;
struct EdgeRow { uvec4 Current; uvec4 Captured; };
layout(std140) uniform ubWideWindows { EdgeRow uEdges[192]; };
smooth in vec3 fTexcoord;
out vec4 oColor;
// SHARED_WIDE_COLOR_RULES
ivec4 source(vec4 raw, uint policy, uint back)
{
    return WideFeedbackComposeRGBA8(raw,policy,back);
}
void main()
{
    float gap = float(256 - 2*uOverlap);
    float packedWidth = float(uWidth) - gap;
    float x = fTexcoord.x*(uFullWidth ? float(uWidth) : packedWidth);
    if (!uFullWidth && x >= packedWidth*0.5) x += gap;
    vec2 expanded = vec2(x/float(uWidth),fTexcoord.y);
    int side = x < float(uWidth)*0.5 ? 0 : 1;
    vec2 packedCoord = vec2((side == 0 ? x : x-gap)/packedWidth,fTexcoord.y);
    int line = clamp(int(fTexcoord.y*192.0),0,191);
    vec4 a = texture(InputA,expanded);
    vec4 b = texture(InputB,uSourceBFullWidth ? expanded : packedCoord);
    ivec4 ca = uCompose.x ? source(a,uEdges[line].Current[side],uEdges[line].Captured[side]) : ivec4(a*255.0);
    ivec4 cb = uCompose.y ? source(b,uEdges[line].Current[2+side],uEdges[line].Captured[2+side]) : ivec4(b*255.0);
    ivec4 c = cb;
    if (uMode != 1)
    {
        c = WideCaptureBlendRGBA8(ca,cb,uBlend.x,uBlend.y);
    }
    oColor = vec4(c)/255.0;
}
)");
static const char* kWideCaptureFS=kWideCaptureSource.c_str();
