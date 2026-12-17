// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanTextureMipWorkspace.h"
#include "VulkanShaderPrograms.h"
#include "GPU3D_TextureMipPolicy.h"
#include <algorithm>
#include <string>

namespace melonDS
{

VulkanTextureMipWorkspace::~VulkanTextureMipWorkspace()
{
    const auto device=Context.GetDevice();
    if(Pipeline)vkDestroyPipeline(device,Pipeline,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Scratch);
}

bool VulkanTextureMipWorkspace::Init()
{
    const auto device=Context.GetDevice();
    const VkDescriptorSetLayoutBinding bindings[]{
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,2,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Parameters)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&range};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&size};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    Pipeline = Vulkan::CreateComputePipeline(Context, Layout,
        VulkanShaders::TextureAlphaAwareMips(), "TextureAlphaAwareMips");
    return Pipeline != VK_NULL_HANDLE;
}

bool VulkanTextureMipWorkspace::Prepare(u32 width,u32 height,u32 levels,const Vulkan::Buffer& source,u32 rgbaOffset,bool preserveTransparentRGB,bool append)
{
    if(!width||!height||levels<2||levels>TextureMipmapLevelCount(width,height,1)||!rgbaOffset||
        (VkDeviceSize(rgbaOffset)+VkDeviceSize(width)*height)*4>source.Size)return false;
    Steps.clear();Copies.clear();
    u32 total=0,sourceOffset=rgbaOffset;
    for(u32 level=1;level<levels;++level)
    {
        const u32 w=std::max(1u,width>>1),h=std::max(1u,height>>1);
        Steps.push_back({width,height,sourceOffset,total,0,level==1?1u:0u,u32(preserveTransparentRGB)});
        VkBufferImageCopy copy{};copy.bufferOffset=VkDeviceSize(total)*4;
        copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,level,0,1};copy.imageExtent={w,h,1};
        Copies.push_back(copy);sourceOffset=total;total+=w*h;width=w;height=h;
    }
    const VkDeviceSize bytes=VkDeviceSize(total)*8;
    if(!PrepareStorage(source,bytes,append))return false;
    for(u32 i=0;i<Steps.size();++i){Steps[i].PackedOffset=total+Steps[i].TargetOffset;Copies[i].bufferOffset+=VkDeviceSize(total)*4;}
    return true;
}

bool VulkanTextureMipWorkspace::PrepareStorage(const Vulkan::Buffer& source,VkDeviceSize bytes, bool append)
{
    if (append) return BoundSource == source.Handle && bytes <= Scratch.Size;
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    if(bytes>properties.limits.maxStorageBufferRange)return false;
    if(!Pipeline&&!Init())return false;
    if(Scratch.Size<bytes)
    {
        Vulkan::Buffer replacement;
        if(!Vulkan::CreateDeviceBuffer(Context,replacement,bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
        Vulkan::DestroyBuffer(Context.GetDevice(),Scratch);Scratch=replacement;
    }
    BoundSource = source.Handle;
    const VkDescriptorBufferInfo buffers[]{{source.Handle,0,source.Size},{Scratch.Handle,0,Scratch.Size}};
    VkWriteDescriptorSet writes[2]{};
    for(u32 i=0;i<2;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};
    vkUpdateDescriptorSets(Context.GetDevice(),2,writes,0,nullptr);
    return true;
}

bool VulkanTextureMipWorkspace::PrepareSource(u32 width,u32 height,const Vulkan::Buffer& source,u32 rgbaOffset,bool preserveExpanded)
{
    if(!width||!height||(VkDeviceSize(rgbaOffset)+VkDeviceSize(width)*height)*4>source.Size)return false;
    const VkDeviceSize bytes=VkDeviceSize(width)*height*4;
    if(!PrepareStorage(source,bytes))return false;
    Steps={{width,height,rgbaOffset,0,0,preserveExpanded?3u:2u,1u}};Copies.clear();
    return true;
}

void VulkanTextureMipWorkspace::Record(VkCommandBuffer command) const
{
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    const VkMemoryBarrier next{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
    for(const auto& step:Steps)
    {
        vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(step),&step);
        const u32 divisor=step.First>=2?1:2;
        vkCmdDispatch(command,(std::max(1u,step.Width/divisor)+7)/8,(std::max(1u,step.Height/divisor)+7)/8,1);
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0,1,&next,0,nullptr,0,nullptr);
    }
    const VkMemoryBarrier output{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,1,&output,0,nullptr,0,nullptr);
}

}
