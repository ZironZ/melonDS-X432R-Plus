// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanArtworkMask.h"
namespace melonDS {
// One native OAM-resolved ordinary surface per LCD/capture plane, followed by
// the existing artwork RGB/coverage kernels. The display owner serializes reuse.
class VulkanResolvedOBJ {
public:
    VulkanResolvedOBJ(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,
        RendererSettings::AffineAlphaReconstruction alpha,bool premultipliedRGB=false)
        :Context(context),Scale(scale),Algorithm(algorithm),Alpha(alpha),PremultipliedRGB(premultipliedRGB),Preparation(context){}
    ~VulkanResolvedOBJ();
    VulkanResolvedOBJ(const VulkanResolvedOBJ&)=delete;
    VulkanResolvedOBJ& operator=(const VulkanResolvedOBJ&)=delete;
    bool InitScanout(VkDescriptorBufferInfo inputs);
    void Record(VkCommandBuffer command,u32 firstPlane,u32 count);
    VkDescriptorBufferInfo GetInfo()const{return {Output.Handle,0,Output.Size};}
    VkDescriptorBufferInfo GetNativeInfo()const{return {Native.Handle,0,Native.Size};}
private:
    const Vulkan::Context& Context;
    const u32 Scale;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    const RendererSettings::AffineAlphaReconstruction Alpha;
    const bool PremultipliedRGB;
    VulkanArtworkPreparation Preparation;
    std::unique_ptr<VulkanNativeReconstruction> RGB;
    std::unique_ptr<VulkanArtworkMask> Mask;
    Vulkan::Buffer Native,Output;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Prepass=VK_NULL_HANDLE;
};
}
