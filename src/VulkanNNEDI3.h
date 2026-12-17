// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <bitset>

#include "VulkanNativeReconstruction.h"

namespace melonDS
{

// Opaque native-screen reconstruction using the shared OpenGL NNEDI3 kernels.
// Inputs and output contain two consecutive screens. The caller makes input
// writes visible and owns command completion before destroying this component.
class VulkanNNEDI3 final : public VulkanNativeReconstruction
{
public:
    VulkanNNEDI3(const Vulkan::Context& context, int scale,const VulkanReconstructionSource& source = {});
    ~VulkanNNEDI3() override;
    VulkanNNEDI3(const VulkanNNEDI3&) = delete;
    VulkanNNEDI3& operator=(const VulkanNNEDI3&) = delete;

    bool Init(VkDescriptorBufferInfo source, u32 nativeWordOffset, VkDescriptorBufferInfo output) override;
    void Record(VkCommandBuffer command) const override;
    void RecordEndpoints(VkCommandBuffer command, VkDescriptorBufferInfo dispatches) const override;
    void RecordScreenRows(VkCommandBuffer command, u32 screen, const std::bitset<192>& rows) const;
    void RecordSource(VkCommandBuffer command,u32 inputOffset,u32 outputOffset,u32 width=0,u32 height=0,u32 layers=0) const override;

private:
    bool PreparePipelines();
    void RecordPasses(VkCommandBuffer command, u32 inputOffset, u32 outputOffset, u32 width, u32 height,
                      u32 layers, VkDescriptorBufferInfo dispatches) const;
    struct Pass
    {
        u32 Width, Height;
        u32 SourceOffset, NativeInput;
    };

    const Vulkan::Context& Context;
    const u32 Scale;
    const u32 PassCount;
    const VulkanReconstructionSource Source;
    u32 NativeWordOffset=0;
    std::array<Vulkan::Buffer, 2> Work;
    std::array<VkDescriptorSet, 5> Sets {};
    std::array<VkPipeline, 3> Pipelines {};
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
};

}
