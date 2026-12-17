// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "OBJSourceLayoutShader.h"

namespace melonDS
{
// Both passes consume the same immutable per-line OAM and palette snapshots.
inline constexpr char ScanoutInputs[] = R"(
// SHARED_OBJ_SOURCE_LAYOUT
struct Sprite { int left, right, x, y, dx, dy, stepYX, stepYY; uint size, base, stride, format, paletteBase, flags, artwork, artworkRegion; };

struct BGRow { uint type, size, mapBase, tileBase, paletteBase, artwork; int x, y, dx, dy, stepYX, stepYY; };
struct Engine {
    uint mode, display, layers, brightness, blend, factors;
    uint cnt[4], winPos[4], layerOutput;
    BGRow bg[4];
    uint winRegs, winMask, mosaic, objBase, objCount, objMosaic, palette[256];
    uint bgMap[32], objMap[16];
    uint movieLayer, movieBank, movieBase, movieHeight, movieControl, movieMap[16], stackOptions, bgBase;
};
struct Row {
    uint y, mainLCD, captureOffset, captureWidth, rasterEnabled, captureControl;
    int scroll;
    uint aux[128], sourceB[128];
    uint enhancedAux, enhancedB;
    Engine engines[2];
};
layout(std430,binding=SCANOUT_INPUT) readonly buffer Inputs {
    uint first, end, slot, scale, retain, filterOBJ, finalInput, resolve3D, bgFilter;
    uint hybrid, foregroundOffset, movieMask, artworkScale, artworkMask, maskedEdgeOffset, precisionCapture;
    uint captureChunks[64];
    Row rows[192];
    uint bg[425984]; // live A and B followed by 1 MiB of versioned inputs
    uint extPalette[16384];
    uint objVRAM[98304], objPalette[4096];
    // The fixed sprite array is followed by optional enhanced feedback rows.
    Sprite objects[49152];
#ifdef SCANOUT_ENHANCED
    uint feedback[];
#endif
} src;
#define row src.rows[y]
#define e row.engines[engine]
uint paletteRGB6(uint rgb) {
    return ((rgb & 31u)<<1u) | ((rgb & 992u)<<4u) | ((rgb & 31744u)<<7u) | ((rgb & 32768u)>>7u);
}
)";
inline constexpr char ScanoutOBJRead[] = R"(
uint objAddress(Sprite sprite, uint engine, ivec2 p)
{
    uint address=OBJSourceAddress(sprite.format,sprite.base,sprite.stride,uint(p.x),uint(p.y));
    return engine==0u ? address&262143u : 262144u+(address&131071u);
}

uint objWord(uint addr)
{
    return src.objVRAM[addr>>2u]>>((addr&3u)*8u);
}

uint palettedOBJ(Sprite sprite, uint y, uint engine, ivec2 p)
{
    uint index=OBJSourceIndex(sprite.format,objWord(objAddress(sprite,engine,p))&255u,uint(p.x));
    if (index==0u) return 0u;
    index+=sprite.paletteBase;
    uint entry=(sprite.flags&16u)!=0u ? src.objPalette[engine*2048u+(index>>1u)]
                                    : e.palette[128u+((index&255u)>>1u)];
    return paletteRGB6(entry>>((index&1u)*16u))|0xff000000u;
}

)";

inline std::string ScanoutOrdinaryOBJShader()
{
    return WithOBJSourceLayout(std::string(R"(#version 450
layout(constant_id=0) const uint Scale=1u;
layout(local_size_x=8,local_size_y=8) in;
#define SCANOUT_INPUT 2
)")+ScanoutInputs+ScanoutOBJRead+R"(
layout(std430,binding=0) writeonly buffer Native { uint pixels[]; } nativeOBJ;
layout(std430,binding=1) buffer Presentation { uint pixels[]; } presentation;
layout(push_constant) uniform Parameters { uint firstPlane; } params;

void main()
{
    uint x=gl_GlobalInvocationID.x, y=gl_GlobalInvocationID.y;
    uint engine=params.firstPlane+gl_GlobalInvocationID.z;
    uint index=(engine*192u+y)*256u+x;
    uint color=0u, tag=0u, best=4u;
    for (uint i=0u; i<e.objCount && best!=0u; ++i) {
        Sprite s=src.objects[e.objBase+i];
        uint priority=s.flags&3u;
        if ((s.flags&32u)!=0u || priority>=best || int(x)<s.left || int(x)>=s.right) continue;
        ivec2 point=ivec2(s.x,s.y)+(int(x)-s.left)*ivec2(s.dx,s.dy);
        uint c=palettedOBJ(s,y,engine,point>>8);
        if (c==0u) continue;
        color=c;
        best=priority;
        tag=1024u|((s.flags>>8u)&127u)|(priority<<7u)|((s.flags>>24u)==128u ? 512u : 0u);
    }
    // Same UNORM8 residual encoding as EncodeNativeArtworkColor.
    uvec3 rgb=(uvec3(color)>>uvec3(0,8,16))&63u;
    uvec3 residual=(((rgb*4096u/63u)*255u+2048u)>>12u)-rgb*4u;
    nativeOBJ.pixels[index]=color|(residual.r<<6u)|(residual.g<<14u)|(residual.b<<22u);
    presentation.pixels[3u*49152u*Scale*Scale+index]=tag;
}
)");
}
}
