// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanArtworkPreparation.h"
#include <cassert>
#include "VulkanShaderPrograms.h"
namespace melonDS
{
VulkanArtworkPreparation::~VulkanArtworkPreparation()
{
    const auto device=Context.GetDevice();
    if (Pad) vkDestroyPipeline(device,Pad,nullptr);
    if (Layout) vkDestroyPipelineLayout(device,Layout,nullptr);
    if (Pool) vkDestroyDescriptorPool(device,Pool,nullptr);
    if (SetLayout) vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Prepared);
}
bool VulkanArtworkPreparation::Init(VkDescriptorBufferInfo native,u32 width,u32 height,bool background,bool coverageOnly,u32 paddingRadius)
{
    Width=width;Height=height;
    const auto device=Context.GetDevice();
    if (!Vulkan::CreateDeviceBuffer(Context,Prepared,VkDeviceSize(width)*height*sizeof(u32),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    const VkDescriptorSetLayoutBinding bindings[] {
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
    const VkDescriptorSetLayoutCreateInfo setInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,2,bindings};
    if (vkCreateDescriptorSetLayout(device,&setInfo,nullptr,&SetLayout)!=VK_SUCCESS) return false;
    const VkPushConstantRange constants {VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Parameters)};
    const VkPipelineLayoutCreateInfo layoutInfo {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if (vkCreatePipelineLayout(device,&layoutInfo,nullptr,&Layout)!=VK_SUCCESS) return false;
    const VkDescriptorPoolSize poolSize {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2};
    const VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&poolSize};
    if (vkCreateDescriptorPool(device,&poolInfo,nullptr,&Pool)!=VK_SUCCESS) return false;
    const VkDescriptorSetAllocateInfo allocate {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if (vkAllocateDescriptorSets(device,&allocate,&Set)!=VK_SUCCESS) return false;
    const VkDescriptorBufferInfo buffers[] {native,{Prepared.Handle,0,Prepared.Size}};
    VkWriteDescriptorSet writes[2];
    for (u32 i=0;i<2;++i) writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};
    vkUpdateDescriptorSets(device,2,writes,0,nullptr);
    Pad=Vulkan::CreateSizedComputePipeline(Context,Layout,VulkanShaders::ArtworkPadding(background,coverageOnly),"ArtworkTransparentRGBPadding",std::array{u32(paddingRadius)});
    return Pad!=VK_NULL_HANDLE;
}

void VulkanArtworkPreparation::Record(VkCommandBuffer command,u32 base,u32 width,u32 height,s32 x,s32 y,bool clamp,u32 workWidth,u32 workHeight,u32 backdrop) const
{
    // The previous source's network consumed Prepared and wrote its own output.
    const VkMemoryBarrier reuse {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0,1,&reuse,0,nullptr,0,nullptr);
    workWidth=workWidth?workWidth:Width;workHeight=workHeight?workHeight:Height;
    assert(workWidth<=Width&&workHeight<=Height);
    const Parameters parameters {base,width,height,x,y,clamp?1u:0u,workWidth,workHeight,backdrop};
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pad);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(parameters),&parameters);
    vkCmdDispatch(command,(workWidth+7)/8,(workHeight+7)/8,1);
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0,1,&ready,0,nullptr,0,nullptr);
}
}
