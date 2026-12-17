// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanNativeReconstruction.h"
namespace melonDS
{
// Reuses one two-plane model workspace for each scene plane's top/second colors.
// Native selection and class coverage remain the coordinator's existing products.
class VulkanNativeLayerModel
{
public:
    VulkanNativeLayerModel(const Vulkan::Context& context,u32 width,u32 height,u32 scale,
        RendererSettings::GLScaleAlgorithm algorithm)
        :Context(context),Width(width),Height(height),Scale(scale),Algorithm(algorithm) {}
    ~VulkanNativeLayerModel();
    VulkanNativeLayerModel(const VulkanNativeLayerModel&)=delete;
    VulkanNativeLayerModel& operator=(const VulkanNativeLayerModel&)=delete;
    bool Init(VkDescriptorBufferInfo native,VkDescriptorBufferInfo reconstructed);
    void Record(VkCommandBuffer command,u32 plane)const;
private:
    const Vulkan::Context& Context;
    const u32 Width,Height,Scale;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    Vulkan::Buffer Input,Colors;
    std::unique_ptr<VulkanNativeReconstruction> Model;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pack=VK_NULL_HANDLE,Merge=VK_NULL_HANDLE;
};
}
