// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanArtworkPreparation.h"
#include "VulkanNativeReconstruction.h"
namespace melonDS {
// Full logical-map workspace for networks whose intermediate edge clamping
// cannot be reproduced by independently expanded CuNNy-style patches.
// The revision cache grows this only before command recording and after its
// normal completion callback. Persistent products belong to the caller.
class VulkanBGModelWorkspace {
public:
    VulkanBGModelWorkspace(const Vulkan::Context& context,u32 scale,
        RendererSettings::GLScaleAlgorithm algorithm,bool contour,u32 width,u32 height,bool nativeRGB=false,bool premultipliedRGB=false);
    ~VulkanBGModelWorkspace();
    bool Init(VkDescriptorBufferInfo native,VkDescriptorBufferInfo output);
    void Record(VkCommandBuffer command,u32 nativeBase,u32 outputBase,u32 width,u32 height,bool clamp,u32 backdrop=~0u);
    u32 GetWidth()const{return Width;}
    u32 GetHeight()const{return Height;}
private:
    const Vulkan::Context& Context;
    const u32 Scale,Width,Height;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    const bool Contour,NativeRGB,PremultipliedRGB;
    VulkanArtworkPreparation Preparation;
    std::unique_ptr<VulkanNativeReconstruction> Neural;
    Vulkan::Buffer RGB;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Copy=VK_NULL_HANDLE;
};
}
