// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace melonDS
{
// Shared storage-buffer adapter for the two Vulkan consumers of the GL merge.
inline std::string WithVulkanResolvedOBJFetch(std::string source)
{
    const std::string marker="// VULKAN_RESOLVED_OBJ_FETCH";
    source.replace(source.find(marker),marker.size(),R"(
ivec3 ResolvedOBJSize(int textureID,int level){return ivec3(256,192,3);}
vec4 ResolvedOBJFetch(int textureID,ivec3 p,int level){
    uint tag=resolvedOBJ.pixels[3u*49152u*ArtworkScale*ArtworkScale+(ResolvedOBJPlane()*192u+uint(p.y))*256u+uint(p.x)];
    if(p.z==0)return vec4(0,0,0,(tag&1024u)!=0u?1.0:0.0);
    if(p.z==1)return vec4(float((tag>>9u)&1u),0,0,float((tag>>7u)&3u))/255.0;
    return vec4(1,0,float(tag&127u)/255.0,0);
}
vec4 ResolvedOBJFetch(int textureID,ivec2 p,int level){
    uint index=(ResolvedOBJPlane()*192u*ArtworkScale+uint(p.y))*256u*ArtworkScale+uint(p.x);
    return unpackUnorm4x8(resolvedOBJ.pixels[index]);
}
#define RESOLVED_OBJ_LIBRARY
#define NativeOrdinaryOBJLayerTex 0
#define OrdinaryPresentationTex 1
#define PRESENTATION_SCALE int(ArtworkScale)
#define uPointRGB (PointOrdinaryRGB != 0u)
#define uPointAlpha (PointOrdinaryAlpha != 0u)
#define uScaleFactor int(cmd.scale)
#define textureSize ResolvedOBJSize
#define texelFetch ResolvedOBJFetch
// SHARED_RESOLVED_ORDINARY_OBJ
#undef texelFetch
#undef textureSize
#undef uScaleFactor
#undef uPointAlpha
#undef uPointRGB
#undef PRESENTATION_SCALE
#undef OrdinaryPresentationTex
#undef NativeOrdinaryOBJLayerTex
)");
    return source;
}

inline std::string WithResolvedOrdinaryOBJ(std::string source)
{
#include "OpenGL_shaders/2DResolvedOBJMergeFS.h"
    std::string library(k2DResolvedOBJMergeFS);
    const auto version = library.find("#version");
    library.erase(version, library.find('\n', version) - version + 1);
    const std::string marker = "// SHARED_RESOLVED_ORDINARY_OBJ";
    source.replace(source.find(marker), marker.size(), library);
    return source;
}
}
