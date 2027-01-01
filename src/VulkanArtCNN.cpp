// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanArtCNN.h"

#include <algorithm>
#include <cassert>

namespace melonDS
{

VulkanArtCNN::VulkanArtCNN(const Vulkan::Context& context, int scale, bool denoise,const VulkanReconstructionSource& source)
    : Context(context), Scale(std::clamp(scale, 2, RendererSettings::MaxVulkanRasterScale)),
      Denoise(denoise), PassCount(Scale == 2 ? 11 : 12),Source(source)
{
}

VulkanArtCNN::~VulkanArtCNN()
{
    const auto device = Context.GetDevice();
    if (Pool) vkDestroyDescriptorPool(device, Pool, nullptr);
    for (auto& buffer : Work)
        Vulkan::DestroyBuffer(device, buffer);
}

bool VulkanArtCNN::Init(VkDescriptorBufferInfo source, u32 nativeWordOffset, VkDescriptorBufferInfo output)
{
    if(!Source.Width||!Source.Height||Source.Width>1040||Source.Height>1040||!Source.Layers||Source.Layers>2||Source.AlphaOnly)return false;
    if(!Source.Artwork&&(Source.Width!=256||Source.Height!=192||Source.Layers!=2))return false;
    NativeWordOffset = nativeWordOffset;
    const auto device = Context.GetDevice();
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    for (u32 plane = 0; plane < Work.size(); ++plane)
    {
        if (plane == RGBA && Scale == 2) continue;
        const VkDeviceSize pixels = VkDeviceSize(Source.Width) * Source.Height * Source.Layers * (plane == YUVA || plane == Packed ? 1 : 4);
        if (pixels*8>properties.limits.maxStorageBufferRange || !Vulkan::CreateDeviceBuffer(Context, Work[plane], pixels * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
            return false;
    }
    static_assert(sizeof(NativeWordOffset) == Vulkan::Context::ArtCNNScreenPushBytes);
    static_assert(4 * sizeof(u32) == Vulkan::Context::ArtCNNArtworkPushBytes);
    if (!Context.GetArtCNNLayouts(Source.Artwork, SetLayout, Layout)) return false;
    const VkDescriptorPoolSize poolSize {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * PassCount};
    const VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        nullptr, 0, PassCount, 1, &poolSize};
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &Pool) != VK_SUCCESS) return false;
    std::array<VkDescriptorSetLayout, 12> layouts;
    layouts.fill(SetLayout);
    const VkDescriptorSetAllocateInfo allocate {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        nullptr, Pool, PassCount, layouts.data()};
    if (vkAllocateDescriptorSets(device, &allocate, Sets.data()) != VK_SUCCESS) return false;

    constexpr Plane inputs[] = {YUVA, YUVA, Conv0, Work0, Work1, Work0, Work1, Work0, Packed, YUVA, Chroma, RGBA};
    constexpr Plane targets[] = {YUVA, Conv0, Work0, Work1, Work0, Work1, Work0, Packed, Luma, Chroma, RGBA, RGBA};
    const auto info = [&](Plane plane) { return VkDescriptorBufferInfo {Work[plane].Handle, 0, Work[plane].Size}; };
    for (u32 pass = 0; pass < PassCount; ++pass)
    {
        Pipelines[pass] = Context.GetArtCNNPipeline(pass, Scale, Denoise, Source.Artwork,
            Source.Artwork && Source.PreserveAlpha, Source.TextureRGBA8);
        if (!Pipelines[pass]) return false;
        const VkDescriptorBufferInfo buffers[] = {
            pass == 0 ? source : info(inputs[pass]),
            pass == 7 ? info(Conv0) : pass == 10 ? info(Luma) : source,
            pass == PassCount - 1 ? output : info(targets[pass]),
        };
        VkWriteDescriptorSet writes[3];
        for (u32 binding = 0; binding < 3; ++binding)
            writes[binding] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Sets[pass], binding, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffers[binding], nullptr};
        vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
    }
    return true;
}


void VulkanArtCNN::Record(VkCommandBuffer command) const
{
    RecordSource(command,NativeWordOffset,0);
}
void VulkanArtCNN::RecordSource(VkCommandBuffer command,u32 inputOffset,u32 outputOffset,u32 width,u32 height,u32 layers) const
{
    layers = layers ? layers : Source.Layers;
    assert(layers <= Source.Layers);
    width=width?width:Source.Width;height=height?height:Source.Height;
    assert(width<=Source.Width&&height<=Source.Height);
    assert(Source.Artwork||(width==256&&height==192&&outputOffset==0));
    if(Source.Artwork)
    {
        const u32 work[]{width,height,inputOffset,outputOffset};
        vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(work),work);
    }
    else vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(inputOffset),&inputOffset);
    Vulkan::CNNProfile* profile = nullptr;
    if (Context.GPUProfiling)
    {
        if (!Profile)
            Profile = std::make_unique<Vulkan::CNNProfile>(Context, Denoise ? "ArtCNNDN" : "ArtCNN", PassCount);
        profile = Profile.get();
        profile->Begin(command, width, height, layers, false);
    }
    for(u32 pass=0;pass<PassCount;++pass)
    {
        vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipelines[pass]);
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Sets[pass],0,nullptr);
        const u32 dispatchScale=pass<8?1:pass<11?2:Scale;
        vkCmdDispatch(command,(width*dispatchScale+7)/8,(height*dispatchScale+7)/8,layers);
        const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
        if (profile) profile->Mark(command);
    }
}

}
