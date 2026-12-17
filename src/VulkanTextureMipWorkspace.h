// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "VulkanSupport.h"
#include <vector>

namespace melonDS
{

// Appending to an upload batch requires the same source descriptor and sufficient scratch.
// Keep RGBA8 reduction products distinct from RGB6/A5 cache products so successive
// mip levels never reduce already-quantized guest-format colors.
class VulkanTextureMipWorkspace
{
public:
    explicit VulkanTextureMipWorkspace(const Vulkan::Context& context) : Context(context) {}
    ~VulkanTextureMipWorkspace();
    bool Prepare(u32 width,u32 height,u32 levels,const Vulkan::Buffer& source,u32 rgbaOffset,bool preserveTransparentRGB=true,bool append=false);
    // Independently reconstructed source level, without reduction or readback.
    // Decoded binary sources cut out/pad; expanded native RGB6/A5 sources keep
    // their alpha and use round-trip colour repacking (the GL crop contract).
    bool PrepareSource(u32 width,u32 height,const Vulkan::Buffer& source,u32 rgbaOffset,bool preserveExpanded=false);
    void Record(VkCommandBuffer command) const;
    const Vulkan::Buffer& GetOutput() const { return Scratch; }
    const std::vector<VkBufferImageCopy>& GetCopies() const { return Copies; }

private:
    bool Init();
    bool PrepareStorage(const Vulkan::Buffer& source,VkDeviceSize bytes, bool append=false);
    VkBuffer BoundSource = VK_NULL_HANDLE;
    const Vulkan::Context& Context;
    Vulkan::Buffer Scratch;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pipeline=VK_NULL_HANDLE;
    struct Parameters { u32 Width,Height,SourceOffset,TargetOffset,PackedOffset,First,PreserveTransparentRGB; };
    std::vector<Parameters> Steps;
    std::vector<VkBufferImageCopy> Copies;
};

}
