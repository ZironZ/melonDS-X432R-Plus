// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
namespace melonDS
{
inline std::string WithWideColorRules(std::string source)
{
    constexpr const char* rules=R"(
ivec3 WidePolicyBackdrop(uint policy)
{
    uint c=policy>>9u;
    return ivec3((c&31u)*2u,((c>>5u)&31u)*2u+((c>>15u)&1u),(c>>9u)&62u);
}
ivec3 WideColorEffect(ivec3 color,int mode,int factor)
{
    if(mode==2)color+=((63-color)*factor+8)>>4;
    if(mode==3)color-=(color*factor+7)>>4;
    return color;
}
struct WidePatternRow { uvec4 tiles[4]; uvec4 policy; };
ivec3 WidePatternColor(WidePatternRow row, int side, int nativeX)
{
    int phase = nativeX & 15;
    uint pair = row.tiles[side*2 + phase/8][(phase&7)/2];
    uint rgb = (pair >> (uint(phase&1)*16u)) & 65535u;
    uint policy = row.policy[side];
    return WideColorEffect(WidePolicyBackdrop(rgb<<9u), int((policy>>2u)&3u), int((policy>>4u)&31u));
}
ivec3 WideMasterBrightness(ivec3 color,int mode,int factor)
{
    if(mode==1)color+=((63-color)*factor)>>4;
    if(mode==2)color-=(color*factor+15)>>4;
    return color;
}
uint WidePerimeterPolicy(uint horizontal,uint vertical,bool useHorizontal,bool useVertical)
{
    if(!useVertical)return horizontal;
    if(!useHorizontal)return vertical;
    const uint renderingBits=~(3u<<28u);
    return (horizontal & renderingBits) == (vertical & renderingBits) ? horizontal : 0u;
}
// Preserve the existing GL variant semantics: horizontal=0, vertical=1,
// rectangular=2. In particular zero-alpha horizontal captures retain their
// legacy color unless material blending selects the backdrop.
ivec4 WideComposeRGBA8(vec4 raw,uint policy,uint back,int shape)
{
    if(raw.a==0.0&&(shape==1||(shape==2&&(policy&2u)!=0u)))policy=back;
    if((policy&1u)==0u)return ivec4(0);
    ivec3 c=ivec3(raw.rgb*255.0)>>2;
    if((policy&2u)==0u||(shape!=0&&raw.a==0.0))c=WidePolicyBackdrop(policy);
    if((policy&(1u<<25u))!=0u)
    {
        if(raw.a==0.0&&shape!=1)c=WideColorEffect(WidePolicyBackdrop(policy),int((policy>>26u)&3u),int((policy>>4u)&31u));
        else{int a=(int(raw.a*255.0)>>3)+1;c=(c*a+WidePolicyBackdrop(policy)*(32-a)+16)>>5;}
    }
    else c=WideColorEffect(c,int((policy>>2u)&3u),int((policy>>4u)&31u));
    return ivec4((c<<2)|(c>>6),255);
}
ivec4 WideCaptureBlendRGBA8(ivec4 a,ivec4 b,int eva,int evb)
{
    a>>=3;b>>=3;
    int aa=a.a>0?1:0,ab=b.a>0?1:0;
    return ivec4(min((a.rgb*aa*eva+b.rgb*ab*evb+8)>>4,ivec3(31))<<3,
        ((eva>0?aa:0)|(evb>0?ab:0))*255);
}
// Horizontal feedback composes its input before RGB555 capture blending.
// Unlike legacy horizontal display, transparent 3D selects the backdrop first.
ivec4 WideFeedbackComposeRGBA8(vec4 raw,uint policy,uint back)
{
    if(raw.a==0.0)policy=back;
    if((policy&1u)==0u)return ivec4(0);
    ivec3 c=(policy&2u)==0u?WidePolicyBackdrop(policy):ivec3(raw.rgb*255.0)>>2;
    if((policy&(1u<<25u))!=0u)
    {
        int a=(int(raw.a*255.0)>>3)+1;
        c=(c*a+WidePolicyBackdrop(policy)*(32-a)+16)>>5;
    }
    else c=WideColorEffect(c,int((policy>>2u)&3u),int((policy>>4u)&31u));
    return ivec4((c<<2)|(c>>6),255);
}
vec4 WideRasterRGBA8(uint colorValue)
{
    uvec4 bytes=uvec4((uvec3(colorValue,colorValue>>8u,colorValue>>16u)&63u)*255u+31u,
        (colorValue>>24u&31u)*255u+15u)/uvec4(63,63,63,31);
    return vec4(bytes)/255.0;
}
)";
    const std::string marker="// SHARED_WIDE_COLOR_RULES";
    const auto offset=source.find(marker);
    if(offset!=std::string::npos)source.replace(offset,marker.size(),rules);
    return source;
}
}
