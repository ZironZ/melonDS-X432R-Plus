// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanArtworkPreparation.h"
#include "VulkanNativeReconstruction.h"
namespace melonDS {
// Cache-miss coverage, independent of the RGB model. The artwork
// cache owns product lifetimes; the caller grows scratch after completion.
class VulkanArtworkMask {
public:
    VulkanArtworkMask(const Vulkan::Context& context,u32 scale,u32 width,u32 height,bool background=true,RendererSettings::AffineAlphaReconstruction algorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3)
        :Context(context),Scale(scale),Width(width),Height(height),Background(background),Algorithm(algorithm),Preparation(context){}
    ~VulkanArtworkMask();
    bool Init(VkDescriptorBufferInfo native,VkDescriptorBufferInfo output);
    void Record(VkCommandBuffer command,u32 nativeBase,u32 outputBase,u32 width,u32 height,bool clamp);
    u32 GetWidth()const{return Width;}
    u32 GetHeight()const{return Height;}
private:
    const Vulkan::Context& Context;
    const u32 Scale,Width,Height;
    const bool Background;
    const RendererSettings::AffineAlphaReconstruction Algorithm;
    VulkanArtworkPreparation Preparation;
    std::unique_ptr<VulkanNativeReconstruction> Reconstruction;
    Vulkan::Buffer Mask;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Merge=VK_NULL_HANDLE;
};
}
