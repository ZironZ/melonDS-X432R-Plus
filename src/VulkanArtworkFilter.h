// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanNativeReconstruction.h"
namespace melonDS {
// Shared analytic artwork filters on bounded RGBA8 views. xBRZ needs a
// classification pass; Spline36 directly filters the prepared source. Source
// caches own preparation, immutable outputs and reuse.
class VulkanArtworkFilter final:public VulkanNativeReconstruction {
public:
    VulkanArtworkFilter(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,const VulkanReconstructionSource& source)
        :Context(context),Scale(scale),Algorithm(algorithm),Source(source){}
    ~VulkanArtworkFilter()override;
    bool Init(VkDescriptorBufferInfo source,u32 nativeWordOffset,VkDescriptorBufferInfo output)override;
    void Record(VkCommandBuffer command)const override{RecordSource(command,NativeOffset,0);}
    void RecordSource(VkCommandBuffer command,u32 inputOffset,u32 outputOffset,u32 width=0,u32 height=0,u32 layers=0)const override;
private:
    const Vulkan::Context& Context;
    const u32 Scale;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    const VulkanReconstructionSource Source;
    u32 NativeOffset=0;
    VkDeviceSize InputWords=0,OutputWords=0;
    Vulkan::Buffer Info;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Preprocess=VK_NULL_HANDLE,Filter=VK_NULL_HANDLE;
};
}
