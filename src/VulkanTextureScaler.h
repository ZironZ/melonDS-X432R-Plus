// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "VulkanSupport.h"
#include "RendererSettings.h"
#include <memory>
#include <set>
#include <tuple>

namespace melonDS
{

// Append may update push constants but cannot replace a recorded buffer,
// rewrite descriptors or write to mapped input. On failure, submit first.
enum class TextureScaleInput { Host, Staged, Append };
enum class TextureScalerOutput { RGB6A5, RGBA8, Both };

class VulkanTextureModelWorkspace;
class VulkanTextureScaler
{
public:
    explicit VulkanTextureScaler(const Vulkan::Context& context);
    ~VulkanTextureScaler();
    bool Prepare(u32 width, u32 height, u32 scale, const u32* rgba, bool binaryAlpha,RendererSettings::GLScaleAlgorithm algorithm=RendererSettings::GLScaleAlgorithm::Spline36,
                 RendererSettings::TextureAlpha alpha=RendererSettings::TextureAlpha::Bilinear, TextureScalerOutput output=TextureScalerOutput::RGB6A5, bool preserveTransparentRGB=true,
                 TextureScaleInput input=TextureScaleInput::Host);
    void RecordInput(VkCommandBuffer command, VkBuffer staging, VkDeviceSize offset) const;
    void Record(VkCommandBuffer command) const;
    const Vulkan::Buffer& GetOutput() const;
    u32 GetRGBAOffset() const;

private:
    bool Init();
    const Vulkan::Context& Context;
    Vulkan::Buffer Input, Output;
    std::unique_ptr<VulkanTextureModelWorkspace> Model;
    std::set<std::tuple<int,u32,u32,u32,u32,bool>> FailedModels;
    bool UseModel=false,UseSplineAlpha=false,SplineAlphaAttempted=false;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkDescriptorSet Set = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE, SplineAlphaPipeline = VK_NULL_HANDLE;
    struct Parameters { u32 Width, Height, Scale, BinaryAlpha, RGBAOffset; } Params {};
};

}
