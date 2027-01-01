// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>
#include "GPU3D_Vulkan_shaders.h"
#include "VulkanCaptureTexture.h"
namespace melonDS {
inline std::string RasterShaderSource(const std::string& body,
                                   const std::vector<const char*>& defines,
                                   int tileSize, bool expanded, bool filtered, bool inset, bool captureTextures,
                                   const std::string& manualShader = {})
{
    std::string source = "#version 450\n";
    for (const char* define : defines)
    {
        source += "#define ";
        source += define;
        source += '\n';
    }

    const auto define = [&](const char* name, int value)
    {
        source += "#define ";
        source += name;
        source += ' ';
        source += std::to_string(value);
        source += '\n';
    };
    const std::string_view stage = defines.front();
    const bool raster = stage == "Rasterise";
    const bool textured = raster && std::find_if(defines.begin(),defines.end(),
        [](std::string_view option){return option == "UseTexture";}) != defines.end();
    if (expanded && (raster || stage == "DepthBlend" || stage == "FinalPass")) source += "#define ExpandedView\n";
    if (textured && filtered) source += "#define FILTERABLE_TEXTURE_CACHE\n";
    if (textured && inset) source += "#define TextureSpriteInset\n";
    // Fixed workgroup sizes are part of the program. Framebuffer extents and
    // buffer addressing are specialization constants for the target pipeline.
    define("TileSize", tileSize);
    define("CoarseTileCountY", tileSize < 32 ? 4 : 6);
    define("CoarseTileArea", 8 * (tileSize < 32 ? 4 : 6));
    define("ClearCoarseBinMaskLocalSize", tileSize < 32 ? 64 : 48);
    source += R"(
layout(constant_id=0) const int RasterScale=1;
layout(constant_id=1) const int OutputWidth=256;
layout(constant_id=2) const int OutputHeight=192;
layout(constant_id=3) const int ScreenWidth=256;
layout(constant_id=4) const int ScreenHeight=192;
layout(constant_id=5) const int MaxWorkTiles=12288;
const int NativeWidth=256*RasterScale, NativeHeight=192*RasterScale;
)";
    if (captureTextures)
    {
        source += "#define CaptureBackedTextures\n";
        define("CapturePagePixels", VulkanCaptureTextureSource::PagePixels);
        define("CapturePageCount", VulkanCaptureTextureSource::PageCount);
        define("CaptureWrapShift", VulkanCaptureTextureSource::WrapShift);
        define("CaptureBaseShift", VulkanCaptureTextureSource::BaseShift);
        define("CaptureTexturePixels", VulkanCaptureTextureSource::TextureBytes / sizeof(u16));
    }
    if (textured && filtered) source += manualShader;
    source += VulkanRendererShaders::Common;
    source += body;

    return source;
}
}
