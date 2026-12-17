// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanSupport.h"
namespace melonDS {
// Final semantic-edge correction. The display owner supplies an unbrightened
// color image whose temporary alpha carries binary OBJ/BG owner bits.
// One scratch image avoids reading neighbors while overwriting their colors.
class VulkanMaskedEdgeSmoothing {
public:
    VulkanMaskedEdgeSmoothing(const Vulkan::Context& context,u32 scale):Context(context),Scale(scale){}
    ~VulkanMaskedEdgeSmoothing();
    VulkanMaskedEdgeSmoothing(const VulkanMaskedEdgeSmoothing&)=delete;
    VulkanMaskedEdgeSmoothing& operator=(const VulkanMaskedEdgeSmoothing&)=delete;
    bool InitScanout(VkDescriptorBufferInfo controls);
    // The caller retires previous descriptor users before rebinding the source.
    bool BindSource(VkDescriptorBufferInfo source);
    void Record(VkCommandBuffer command,bool lateBrightness,bool separateOwners=false,u32 screens=3)const;
private:
    void RecordPass(VkCommandBuffer command,u32 owners,bool lateBrightness,bool quantizeInput,bool preserveMasks,u32 screens)const;
    const Vulkan::Context& Context;
    const u32 Scale;
    Vulkan::Buffer Scratch;
    VkDescriptorBufferInfo Input{};
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pipeline=VK_NULL_HANDLE;
};
}
