// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <memory>
#include "VulkanCNN.h"
#include "VulkanNativeReconstruction.h"

namespace melonDS
{

// CuNNy 4x32 reconstructs native RGB at 2x; Spline36 handles larger outputs.
// Model arithmetic and weights are taken from the existing shared GLSL sources.
class VulkanCuNNy final : public VulkanNativeReconstruction
{
public:
    VulkanCuNNy(const Vulkan::Context& context, int scale, u32 width = 256, u32 height = 192,
                u32 layers = 2, bool artwork = false,bool dynamicViews=false,bool nativeLayerAlpha=false);
    ~VulkanCuNNy() override;
    VulkanCuNNy(const VulkanCuNNy&) = delete;
    VulkanCuNNy& operator=(const VulkanCuNNy&) = delete;
    bool Init(VkDescriptorBufferInfo source, u32 nativeWordOffset, VkDescriptorBufferInfo output) override;
    void Record(VkCommandBuffer command) const override;
    void RecordSource(VkCommandBuffer command, u32 inputOffset, u32 outputOffset,u32 width=0,u32 height=0,u32 layers=0) const override;

    void RecordEndpoints(VkCommandBuffer command, VkDescriptorBufferInfo dispatches) const override;

private:
    void RecordPasses(VkCommandBuffer command, u32 inputOffset, u32 outputOffset, u32 width, u32 height,
                      u32 layers, VkDescriptorBufferInfo dispatches) const;
    bool SharedArtwork() const { return Artwork && !NativeLayerAlpha; }
    const Vulkan::Context& Context;
    // Keep issued queries alive until the model retires, even if profiling is toggled off.
    mutable std::unique_ptr<Vulkan::CNNProfile> Profile;
    const u32 Scale;
    const u32 Width, Height, Layers;
    const bool Artwork,DynamicViews;
    const bool NativeLayerAlpha;
    bool SharedConvolutions = false;
    u32 NativeWordOffset = 0;
    std::array<Vulkan::Buffer, 3> Work;
    std::array<VkDescriptorSet, 7> Sets {};
    std::array<VkPipeline, 7> Pipelines {};
    std::array<Vulkan::Buffer, 2> AlphaWork;
    std::array<VkDescriptorSet, 2> AlphaSets {};
    std::array<VkPipeline, 2> AlphaPipelines {};
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
};

}
