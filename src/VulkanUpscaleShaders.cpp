// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanUpscaleShaders.h"
#include "VulkanShaderPrograms.h"
#include "VulkanHalfStoreShader.h"

namespace melonDS::VulkanUpscaleShaders
{
namespace
{

#include "OpenGL_shaders/2DSpline36FS.h"
#include "OpenGL_shaders/3DTexcacheRepackFS.h"
#include "OpenGL_shaders/2DXBRZ_PreprocessFS.h"
#include "OpenGL_shaders/2DXBRZ_FreescaleFS.h"

std::string ShaderBody(const char* glsl)
{
    std::string source = glsl;
    const auto version = source.find("#version 140");
    if (version == std::string::npos)
        return {};
    source.erase(version, sizeof("#version 140") - 1);
    return source;
}

}

std::string XbrzPreprocess(u32 nativeOffset, u32 infoBinding, u32 nativeBinding)
{
    return "#version 450\n#define VULKAN_XBRZ_PREPROCESS\n#define XBRZ_NATIVE_OFFSET " +
        std::to_string(nativeOffset) + "u\n#define XBRZ_INFO_BINDING " +
        std::to_string(infoBinding) + "\n#define XBRZ_NATIVE_BINDING " +
        std::to_string(nativeBinding) + "\n" + ShaderBody(k2DXBRZ_PreprocessFS);
}

std::string FinalNative(RendererSettings::GLScaleAlgorithm algorithm, u32 scale)
{
    if (algorithm == RendererSettings::GLScaleAlgorithm::XBRZ)
        return "#version 450\n#define VULKAN_OUTPUT_SCALE " + std::to_string(scale) +
               "\n#define VULKAN_XBRZ_FINAL\n" + ShaderBody(k2DXBRZ_FreescaleFS);
    return VulkanShaders::FinalSpline36();
}

std::string CaptureFilter(RendererSettings::GLScaleAlgorithm algorithm)
{
    return VulkanShaders::CaptureFilterBody(algorithm == RendererSettings::GLScaleAlgorithm::XBRZ);
}

std::string TextureSpline36(bool bilinearAlpha)
{
    return "#version 450\n#define VULKAN_TEXTURE_UPSCALE\n#define VULKAN_TEXTURE_REPACK\n" +
        std::string(bilinearAlpha?"":"#define VULKAN_TEXTURE_SPLINE_ALPHA\n") +
        VulkanHalfStoreFunctions() + ShaderBody(k2DSpline36FS) + ShaderBody(k3DTexcacheRepackFS) + R"(
void main()
{
    uvec2 p = gl_GlobalInvocationID.xy;
    uvec2 outputSize = size * scale;
    if (any(greaterThanEqual(p, outputSize))) return;
    // Match the GL RGBA8 intermediate before its integer-cache repack.
    vec4 color = FilterSpline36(vec2(p) + 0.5);
    color.a = float(FragmentUNorm8(color.a))/255.0;
    color = unpackUnorm4x8(packUnorm4x8(color));
    if ((binaryAlpha & 4u) != 0u) {
        ScaledRGBA[p.y * outputSize.x + p.x] = packUnorm4x8(color);
        return;
    }
    if (rgbaOffset != 0u)
        ScaledRGBA[rgbaOffset + p.y * outputSize.x + p.x] = packUnorm4x8(color);
    color = ApplyTextureAlphaPolicy(color, (binaryAlpha & 1u) != 0u, (binaryAlpha & 2u) != 0u);
    uvec4 packed = uvec4(QuantizeRGB8ToRGB6(color.r * 255.0),
        QuantizeRGB8ToRGB6(color.g * 255.0), QuantizeRGB8ToRGB6(color.b * 255.0),
        QuantizeChannel(color.a, 31.0));
    ScaledRGBA[p.y * outputSize.x + p.x] = packed.r | (packed.g << 8) | (packed.b << 16) | (packed.a << 24);
}
)";
}

void DispatchXbrzPreprocess(VkCommandBuffer command, VkPipeline pipeline, u32 layers,
                            VkDescriptorBufferInfo dispatches)
{
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    if (dispatches.buffer)
        vkCmdDispatchIndirect(command, dispatches.buffer, dispatches.offset);
    else
        vkCmdDispatch(command, 256 / 8, 192 / 8, layers);
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &ready, 0, nullptr, 0, nullptr);
}

}
