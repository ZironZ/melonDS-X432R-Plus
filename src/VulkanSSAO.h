// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "GPU3D_Vulkan_shaders.h"
#include "SSAOShader.h"

namespace melonDS::VulkanRendererShaders
{
inline const std::string& SSAODepthBlend()
{
    static const std::string source = "#define SSAODepth\n" + DepthBlend;
    return source;
}

// A native or enhanced raster can emit both images in one dispatch. Keep
// the normal final color for capture, readback and later DS texture sampling.
inline const std::string& SSAOFinalPass()
{
    static const std::string source = BuildFinalPass(R"(
#define PackedLCD
#ifdef ExpandedView
layout (set = 2, binding = 2, r32ui) writeonly uniform uimage2D ShadedLCD;
layout (set = 2, binding = 3, r32ui) writeonly uniform uimage2D ShadedCenter;
#else
layout (set = 2, binding = 1, r32ui) writeonly uniform uimage2D ShadedLCD;
#endif

)" + SSAOShader::PackedLighting, R"(
    storeShadedLCD(ivec2(gl_GlobalInvocationID.xy), color.x, depth.x, attr.x);
)");
    return source;
}
}
