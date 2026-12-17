// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanSupport.h"
namespace melonDS
{
// Immutable artwork -> padded RGB input or a binary RGBA coverage mask. Background patches
// use the GL eight-pixel logical border; sprites retain their slot semantics.
class VulkanArtworkPreparation
{
public:
    explicit VulkanArtworkPreparation(const Vulkan::Context& context):Context(context){}
    VulkanArtworkPreparation(const VulkanArtworkPreparation&)=delete;
    VulkanArtworkPreparation& operator=(const VulkanArtworkPreparation&)=delete;
    ~VulkanArtworkPreparation();
    bool Init(VkDescriptorBufferInfo native,u32 width,u32 height,bool background=false,bool coverageOnly=false,u32 paddingRadius=1);
    void Record(VkCommandBuffer command,u32 base,u32 width,u32 height,s32 x=0,s32 y=0,bool clamp=true,u32 workWidth=0,u32 workHeight=0,u32 backdrop=~0u) const;
    VkDescriptorBufferInfo GetInfo() const {return {Prepared.Handle,0,Prepared.Size};}
private:
    struct Parameters {u32 Base,Width,Height;s32 X,Y;u32 Clamp,WorkWidth,WorkHeight,Backdrop;};
    const Vulkan::Context& Context;
    u32 Width=0,Height=0;
    Vulkan::Buffer Prepared;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pad=VK_NULL_HANDLE;
};
}
