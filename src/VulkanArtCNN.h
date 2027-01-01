// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <memory>
#include "VulkanCNN.h"

#include "VulkanNativeReconstruction.h"

namespace melonDS
{

// Opaque native-screen ArtCNN reconstruction. Model math and weights come
// from the shared kernels; packed half-float planes match OpenGL image stores.
class VulkanArtCNN final : public VulkanNativeReconstruction
{
public:
    VulkanArtCNN(const Vulkan::Context& context, int scale, bool denoise,const VulkanReconstructionSource& source = {});
    ~VulkanArtCNN() override;
    VulkanArtCNN(const VulkanArtCNN&) = delete;
    VulkanArtCNN& operator=(const VulkanArtCNN&) = delete;

    bool Init(VkDescriptorBufferInfo source, u32 nativeWordOffset, VkDescriptorBufferInfo output) override;
    void Record(VkCommandBuffer command) const override;
    void RecordSource(VkCommandBuffer command,u32 inputOffset,u32 outputOffset,u32 width=0,u32 height=0,u32 layers=0) const override;

private:
    enum Plane { YUVA, Conv0, Work0, Work1, Packed, Luma, Chroma, RGBA, PlaneCount };
    const Vulkan::Context& Context;
    // Keep issued queries alive until the model retires, even if profiling is toggled off.
    mutable std::unique_ptr<Vulkan::CNNProfile> Profile;
    const u32 Scale;
    const bool Denoise;
    const u32 PassCount;
    const VulkanReconstructionSource Source;
    u32 NativeWordOffset = 0;
    std::array<Vulkan::Buffer, PlaneCount> Work;
    std::array<VkDescriptorSet, 12> Sets {};
    std::array<VkPipeline, 12> Pipelines {};
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
};

}
