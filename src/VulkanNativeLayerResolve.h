// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D_Vulkan.h"
#include <optional>
namespace melonDS {
// Resolves reconstructed native top/second layers against the live 3D raster.
// The caller owns the input/output buffers and retires their pending readers.
class VulkanNativeLayerResolve {
public:
    VulkanNativeLayerResolve(const Vulkan::Context& context,u32 scale):Context(context),Scale(scale){}
    ~VulkanNativeLayerResolve();
    VulkanNativeLayerResolve(const VulkanNativeLayerResolve&)=delete;
    VulkanNativeLayerResolve& operator=(const VulkanNativeLayerResolve&)=delete;
    bool Init(VkDescriptorBufferInfo reconstructed,VkDescriptorBufferInfo layers,
              VkDescriptorBufferInfo controls,VkDescriptorBufferInfo output,u32 sourcePlanes);
    bool BindRaster(const VulkanRenderer3D::RasterImage& raster);
    bool BindNoRaster();
    void BindOutput(VkDescriptorBufferInfo output);
    bool BindCompletedScreen(VkDescriptorBufferInfo source);
    bool BindForeground(VkDescriptorBufferInfo source);
    void Record(VkCommandBuffer command,bool candidateOnly=true,bool brightness=false,bool completedScreen=false,bool foreground=false,bool debugTint=false,
                std::optional<u32> physicalLCD={})const;
private:
    VkPipeline CreatePipeline(bool raster)const;
    const Vulkan::Context& Context;
    const u32 Scale;
    VkSampler Sampler=VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pipeline=VK_NULL_HANDLE;
    VkPipeline Pipeline2D=VK_NULL_HANDLE;
    bool UsesRaster=true;
    u32 SourcePlanes=0;
};
}
