// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "WideBorderRepairShader.h"
#include "WideColorShader.h"

namespace melonDS::VulkanShaders
{

inline std::string WidePresentation(bool liveRaster, bool captured)
{
    std::string source = "#version 450\n";
    if (liveRaster) source += "#define WIDE_LIVE_RASTER\n";
    if (captured) source += "#define WIDE_CAPTURED_SOURCE\n";
    source += R"(
// SHARED_WIDE_COLOR_RULES
// SHARED_WIDE_BORDER_REPAIR
layout(local_size_x=8,local_size_y=8)in;
struct Edge{uvec4 current,captured;};
layout(std430,binding=0)readonly buffer Plan{Edge edges[448];ivec4 display[384];WidePatternRow patterns[192];}plan;
layout(std430,binding=1)readonly buffer Native{uint pixels[];}nativeInput;
#ifdef WIDE_LIVE_RASTER
layout(binding=2)uniform usampler2D raster;
#endif
layout(std430,binding=3)writeonly buffer Output{uint pixels[];}outputData;
#ifdef WIDE_CAPTURED_SOURCE
layout(std430,binding=4)readonly buffer Captures{uint pixels[];}captureInput;
struct CapturePlan{Edge edges[448];ivec4 display[384];};
layout(std430,binding=5)readonly buffer CapturePlans{CapturePlan values[];}capturePlans;
#endif
layout(push_constant)uniform Parameters{uint rasterScale,targets,captureScale,captureOverlapX,captureOverlapY,captureSlots,ViewWidth,ViewHeight,OutputScale,OverlapX,OverlapY;}cmd;
uint Policy(ivec2 native,uint engine,bool captured,uint repair)
{
    ivec2 p=clamp(native,ivec2(0),ivec2(255,191));
    uint h=engine*2u+(native.x<128?0u:1u),v=engine*2u+(native.y<96?0u:1u);
    uint horizontal=captured?plan.edges[p.y].captured[h]:plan.edges[p.y].current[h];
    uint vertical=captured?plan.edges[192+p.x].captured[v]:plan.edges[192+p.x].current[v];
    bool outsideX=native.x<0||native.x>=256||(repair&1u)!=0u,outsideY=native.y<0||native.y>=192||(repair&2u)!=0u;
    return WidePerimeterPolicy(horizontal,vertical,outsideX,outsideY);
}
ivec3 Compose(vec4 raw,uint policy,uint back)
{
    return WideComposeRGBA8(raw,policy,back,cmd.ViewHeight==192u?0:cmd.ViewWidth==256u?1:2).rgb>>2;
}
void main()
{
    uvec3 p=gl_GlobalInvocationID;uint width=cmd.ViewWidth*cmd.OutputScale,height=cmd.ViewHeight*cmd.OutputScale;
    if(p.x>=width||p.y>=height)return;
    uint index=(p.z*height+p.y)*width+p.x;
    ivec2 center=ivec2(p.xy)-ivec2((cmd.ViewWidth-256u)*cmd.OutputScale/2u,(cmd.ViewHeight-192u)*cmd.OutputScale/2u);
    bool inCenter=all(greaterThanEqual(center,ivec2(0)))&&all(lessThan(center,ivec2(256u,192u)*int(cmd.OutputScale)));
    bool coverColumn=cmd.ViewWidth>256u&&(center.x<int(cmd.OutputScale)||center.x>=255*int(cmd.OutputScale));
    bool nearSide=cmd.ViewWidth>256u&&(center.x<16*int(cmd.OutputScale)||center.x>=240*int(cmd.OutputScale));
    if(inCenter&&!nearSide&&cmd.OverlapX==0u&&cmd.OverlapY==0u)
    {outputData.pixels[index]=nativeInput.pixels[(p.z*192u*cmd.OutputScale+uint(center.y))*256u*cmd.OutputScale+uint(center.x)];return;}
    // Signed division must floor in the added top/left strips.
    ivec2 native=ivec2(floor(vec2(center)/float(cmd.OutputScale)));
    uint row=uint(clamp(native.y,0,191));
    uint engine=(plan.display[row].w&1)!=0?p.z:p.z^1u;
    ivec4 presentation=plan.display[engine*192u+row];ivec3 color=ivec3(0);
    uint repair=0u;
#ifdef WIDE_LIVE_RASTER
    int inset=(presentation.w>>12)&31;
    if(inCenter&&nearSide&&engine==0u&&(cmd.targets&(1u<<p.z))!=0u&&presentation.x<0&&
       (presentation.w&3842)==2&&(native.x<inset||native.x>=256-inset))repair=1u;
    if(inCenter&&coverColumn&&(cmd.targets&(1u<<p.z))!=0u&&presentation.x<0&&
       (presentation.w&3842)==2&&(plan.edges[row].current[engine*2u+(native.x==255?1u:0u)]&(1u<<29u))!=0u)
        repair=1u;
#endif
    if(inCenter&&(cmd.OverlapX!=0u||cmd.OverlapY!=0u)&&(cmd.targets&(1u<<p.z))!=0u&&presentation.x<0)
    {
        bool usesCapture=(presentation.w&3840)!=0,available=false;
        uint capturedH=0u,capturedV=0u;
#ifdef WIDE_LIVE_RASTER
        available=!usesCapture&&(presentation.w&2)!=0;
#endif
#ifdef WIDE_CAPTURED_SOURCE
        if(usesCapture)
        {
            available=true;uint slot=uint((presentation.w>>8)&15)-1u;
            capturedH=capturePlans.values[slot].edges[row].current[2u+(native.x<128?0u:1u)];
            capturedV=capturePlans.values[slot].edges[192+native.x].current[2u+(native.y<96?0u:1u)];
        }
#endif
        uint h=engine*2u+(native.x<128?0u:1u),v=engine*2u+(native.y<96?0u:1u);
        if(available&&cmd.OverlapX!=0u&&(native.x<int(cmd.OverlapX)||native.x>=256-int(cmd.OverlapX))&&
            (!usesCapture||cmd.captureOverlapX>=cmd.OverlapX)&&
            ShouldFillWideNarrowBorder(plan.edges[row].current[h],capturedH,usesCapture))repair|=1u;
        if(available&&cmd.OverlapY!=0u&&(native.y<int(cmd.OverlapY)||native.y>=192-int(cmd.OverlapY))&&
            (!usesCapture||cmd.captureOverlapY>=cmd.OverlapY)&&
            ShouldFillWideNarrowBorder(plan.edges[192+native.x].current[v],capturedV,usesCapture))repair|=2u;
    }
    if(inCenter&&repair==0u)
    {outputData.pixels[index]=nativeInput.pixels[(p.z*192u*cmd.OutputScale+uint(center.y))*256u*cmd.OutputScale+uint(center.x)];return;}
    if((cmd.targets&(1u<<p.z))==0u){outputData.pixels[index]=0xFF000000u;return;}
    if(presentation.x>=0)color=ivec3(presentation.x);
#ifdef WIDE_CAPTURED_SOURCE
    else if((presentation.w&3840)!=0)
    {
        uint slot=uint((presentation.w>>8)&15)-1u;
        uvec2 sourcePos=(p.xy*2u+1u)*cmd.captureScale/(cmd.OutputScale*2u);
        uint sw=(cmd.ViewHeight==192u?cmd.ViewWidth-256u+2u*cmd.captureOverlapX:cmd.ViewWidth)*cmd.captureScale;
        uint sh=(cmd.ViewWidth==256u?cmd.ViewHeight-192u+2u*cmd.captureOverlapY:cmd.ViewHeight)*cmd.captureScale;
        if(cmd.ViewHeight==192u&&sourcePos.x>=((cmd.ViewWidth+256u)/2u-cmd.captureOverlapX)*cmd.captureScale)sourcePos.x-=(256u-2u*cmd.captureOverlapX)*cmd.captureScale;
        if(cmd.ViewWidth==256u&&sourcePos.y>=((cmd.ViewHeight+192u)/2u-cmd.captureOverlapY)*cmd.captureScale)sourcePos.y-=(192u-2u*cmd.captureOverlapY)*cmd.captureScale;
        uint value=captureInput.pixels[(slot*sh+sourcePos.y)*sw+sourcePos.x];
        vec4 raw=vec4(uvec4(value,value>>8u,value>>16u,value>>24u)&255u)/255.0;
        if((presentation.w&16)!=0)
        {
            uint side=native.x<128?0u:1u;
            raw=vec4(WideComposeRGBA8(raw,capturePlans.values[slot].edges[row].current[side],
                capturePlans.values[slot].edges[row].captured[side],0))/255.0;
        }
        if((presentation.w&4)!=0)color=ivec3(raw.rgb*255.0)>>2;
        else if(cmd.ViewHeight==192u)
        {
            if((presentation.w&8)==0||raw.a!=0.0)
            {raw.a=1.0;color=Compose(raw,Policy(native,engine,false,repair),Policy(native,engine,true,repair));}
        }
        else color=Compose(raw,Policy(native,engine,false,repair),Policy(native,engine,true,repair));
    }
#endif
#ifdef WIDE_LIVE_RASTER
    else if ((cmd.targets&4u)!=0u && engine==0u && (presentation.w&3842)==2 &&
             native.y>=0 && native.y<192 && (native.x<0 || native.x>=256) &&
             (plan.patterns[row].policy[native.x<0?0:1]&3u)==1u)
        color=WidePatternColor(plan.patterns[row],native.x<0?0:1,native.x);
    else if((presentation.w&2)!=0)
    {
        uvec2 samplePos=(p.xy*2u+1u)*cmd.rasterScale/(cmd.OutputScale*2u);
        uint sampleColor=texelFetch(raster,ivec2(samplePos),0).r;
        color=Compose(WideRasterRGBA8(sampleColor),Policy(native,engine,false,repair),Policy(native,engine,true,repair));
    }
#endif
    color=WideMasterBrightness(color,presentation.y,presentation.z)<<2;
    outputData.pixels[index]=uint(color.b)|(uint(color.g)<<8u)|(uint(color.r)<<16u)|0xFF000000u;
}
)";
    return WithWideBorderRepair(WithWideColorRules(source));
}

inline std::string WideCapture(bool sourceA, bool feedback)
{
    std::string source = "#version 450\n";
    if (sourceA) source += "#define WIDE_SOURCE_A\n";
    if (feedback) source += "#define WIDE_CAPTURE_FEEDBACK\n";
    source += R"(
// SHARED_WIDE_COLOR_RULES
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)buffer Atlas{uint pixels[];}outputData;
struct Edge{uvec4 current,captured;};
struct FramePlan{Edge edges[448];ivec4 display[384];};
layout(std430,binding=1)readonly buffer Plans{FramePlan values[];}plans;
#ifdef WIDE_SOURCE_A
layout(binding=2)uniform usampler2D raster;
#endif
layout(push_constant)uniform Parameters{uint slot,control,sourceB,composeB,ViewWidth,ViewHeight,Scale,StoredWidth,StoredHeight,OverlapX,OverlapY;}cmd;
uint Policy(ivec2 native,bool back,uint slot)
{
    ivec2 p=clamp(native,ivec2(0),ivec2(255,191));
    uint h=native.x<128?0u:1u,v=native.y<96?0u:1u;
    uint horizontal=back?plans.values[slot].edges[p.y].captured[h]:plans.values[slot].edges[p.y].current[h];
    uint vertical=back?plans.values[slot].edges[192+p.x].captured[v]:plans.values[slot].edges[192+p.x].current[v];
    bool hx=native.x<0||native.x>=256||((native.x<int(cmd.OverlapX)||native.x>=256-int(cmd.OverlapX))&&
        (plans.values[slot].edges[p.y].current[h]&(1u<<28u))!=0u);
    bool vy=cmd.ViewWidth==256u||native.y<0||native.y>=192||((native.y<int(cmd.OverlapY)||native.y>=192-int(cmd.OverlapY))&&
        (plans.values[slot].edges[192+p.x].current[v]&(1u<<28u))!=0u);
    return WidePerimeterPolicy(horizontal,vertical,hx,vy);
}
void main()
{
    uvec2 p=gl_GlobalInvocationID.xy;if(p.x>=cmd.StoredWidth||p.y>=cmd.StoredHeight)return;
    uvec2 expanded=p;
    if(cmd.ViewHeight==192u&&p.x>=((cmd.ViewWidth-256u)/2u+cmd.OverlapX)*cmd.Scale)expanded.x+=(256u-2u*cmd.OverlapX)*cmd.Scale;
    if(cmd.ViewWidth==256u&&p.y>=((cmd.ViewHeight-192u)/2u+cmd.OverlapY)*cmd.Scale)expanded.y+=(192u-2u*cmd.OverlapY)*cmd.Scale;
    vec4 raw=vec4(0);
#ifdef WIDE_SOURCE_A
    raw=WideRasterRGBA8(texelFetch(raster,ivec2(expanded),0).r);
#endif
    ivec2 native=ivec2(floor(vec2(expanded)/float(cmd.Scale)))-ivec2((cmd.ViewWidth-256u)/2u,(cmd.ViewHeight-192u)/2u);
    // Horizontal GL products retain raw pixels and their capture-time policies.
    // Display and feedback have different zero-alpha composition semantics.
    ivec4 color=ivec4(0);
#ifdef WIDE_SOURCE_A
    color=cmd.ViewHeight==192u||(cmd.control&(1u<<24u))!=0u?ivec4(raw*255.0):
        WideComposeRGBA8(raw,Policy(native,false,cmd.slot),Policy(native,true,cmd.slot),cmd.ViewHeight==192u?0:cmd.ViewWidth==256u?1:2);
#endif
#ifdef WIDE_CAPTURE_FEEDBACK
    uint value=outputData.pixels[(cmd.sourceB*cmd.StoredHeight+p.y)*cmd.StoredWidth+p.x];
    vec4 b=vec4(uvec4(value,value>>8u,value>>16u,value>>24u)&255u)/255.0;
    ivec4 cb=cmd.composeB!=0u?WideFeedbackComposeRGBA8(b,Policy(native,false,cmd.sourceB),Policy(native,true,cmd.sourceB)):ivec4(b*255.0);
#ifdef WIDE_SOURCE_A
    if(cmd.ViewHeight==192u&&(cmd.control&(1u<<24u))==0u)
        color=WideFeedbackComposeRGBA8(raw,Policy(native,false,cmd.slot),Policy(native,true,cmd.slot));
#endif
    color=(cmd.control>>29u)==1u?cb:WideCaptureBlendRGBA8(color,cb,int(min(cmd.control&31u,16u)),int(min((cmd.control>>8u)&31u,16u)));
#else
    // GL's one-axis horizontal source-A path retains unscaled source strips.
    // Its vertical/rectangular capture shaders apply the RGB555 blend stage.
    if(cmd.ViewHeight>192u&&(cmd.control>>29u)>=2u)
        color=WideCaptureBlendRGBA8(color,ivec4(0),int(min(cmd.control&31u,16u)),0);
#endif
    outputData.pixels[(cmd.slot*cmd.StoredHeight+p.y)*cmd.StoredWidth+p.x]=
        uint(color.r)|(uint(color.g)<<8u)|(uint(color.b)<<16u)|(uint(color.a)<<24u);
}
)";
    return WithWideColorRules(source);
}
}
