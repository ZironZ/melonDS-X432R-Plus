// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "VulkanNativeReconstruction.h"
#include "VulkanTextureScaler.h"

namespace melonDS
{

// A cache-miss RGB workspace. The texture cache keeps immutable image products;
// its owner completes uploads before resizing or reusing this scratch storage.
class VulkanTextureModelWorkspace
{
public:
    VulkanTextureModelWorkspace(const Vulkan::Context& context, u32 scale,
        RendererSettings::GLScaleAlgorithm algorithm, u32 width, u32 height,
        RendererSettings::TextureAlpha alpha, bool retainRGBA=false)
        : Context(context), Scale(scale), Width(width), Height(height), Algorithm(algorithm), Alpha(alpha), RetainRGBA(retainRGBA) {}
    ~VulkanTextureModelWorkspace();

    bool Init();
    void Prepare(u32 width, u32 height, const u32* rgba, bool binaryAlpha, RendererSettings::TextureAlpha alpha, TextureScalerOutput output=TextureScalerOutput::RGB6A5, bool preserveTransparentRGB=true);
    void Record(VkCommandBuffer command) const;
    bool Covers(u32 width, u32 height, u32 scale, RendererSettings::GLScaleAlgorithm algorithm, RendererSettings::TextureAlpha alpha, bool retainRGBA=false) const
    {
        // The separate mask is optional per dispatch. The color model in a
        // combined RGBA workspace, however, has a different output contract.
        const bool compatibleAlpha = AlphaClass(alpha) == AlphaClass(Alpha) ||
                                     (AlphaModel && AlphaClass(alpha) == 0);
        return width <= Width && height <= Height && scale == Scale && algorithm == Algorithm &&
               compatibleAlpha && (!retainRGBA || RetainRGBA);
    }
    static u32 AlphaClass(RendererSettings::TextureAlpha alpha)
    { return alpha==RendererSettings::TextureAlpha::XBRZ||alpha==RendererSettings::TextureAlpha::NNEDI3?u32(alpha):0; }
    u32 GetWidth() const { return Width; }
    u32 GetHeight() const { return Height; }
    const Vulkan::Buffer& GetInput() const { return Input; }
    const Vulkan::Buffer& GetOutput() const { return Output; }
    u32 GetRGBAOffset() const { return Params.RGBAOffset; }

private:
    const Vulkan::Context& Context;
    const u32 Scale, Width, Height;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    const RendererSettings::TextureAlpha Alpha;
    const bool RetainRGBA;
    Vulkan::Buffer Input, RGB, Output, Mask;
    std::unique_ptr<VulkanNativeReconstruction> Model, AlphaModel;
    struct Parameters { u32 Width, Height, Scale, BinaryAlpha, Alpha, RGBAOffset; } Params {};
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkDescriptorSet Set = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Repack = VK_NULL_HANDLE;
};

}
