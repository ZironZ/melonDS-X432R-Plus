#include "VulkanShaderPrograms.h"
// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanNativeLayerModel.h"
#include "VulkanNativeLayerUpscale.h"
namespace melonDS
{
VulkanNativeLayerModel::~VulkanNativeLayerModel()
{
    Model.reset();const auto device=Context.GetDevice();
    if(Pack)vkDestroyPipeline(device,Pack,nullptr);
    if(Merge)vkDestroyPipeline(device,Merge,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Input);Vulkan::DestroyBuffer(device,Colors);
}
bool VulkanNativeLayerModel::Init(VkDescriptorBufferInfo native,VkDescriptorBufferInfo reconstructed)
{
    if(!VulkanNativeReconstruction::SupportsArtwork(Algorithm))return false;
    const auto device=Context.GetDevice();
    if(!Vulkan::CreateDeviceBuffer(Context,Input,VkDeviceSize(Width)*Height*2*sizeof(u32),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
       !Vulkan::CreateDeviceBuffer(Context,Colors,Input.Size*Scale*Scale,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    VulkanReconstructionSource source;
    source.Width=Width;source.Height=Height;source.Layers=2;source.Artwork=true;
    source.PreserveAlpha=true;source.NativeLayerRGBA=true;
    Model=VulkanNativeReconstruction::Create(Context,Scale,Algorithm,source);
    if(!Model||!Model->Init({Input.Handle,0,Input.Size},0,{Colors.Handle,0,Colors.Size}))return false;
    VkDescriptorSetLayoutBinding bindings[4];
    for(u32 i=0;i<4;++i)bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,4,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,4};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&size};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo infos[]{native,reconstructed,{Input.Handle,0,Input.Size},{Colors.Handle,0,Colors.Size}};
    VkWriteDescriptorSet writes[4];
    for(u32 i=0;i<4;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&infos[i],nullptr};
    vkUpdateDescriptorSets(device,4,writes,0,nullptr);
    const std::array extent{Width, Height, Scale};
    Pack=Vulkan::CreateSizedComputePipeline(Context,Layout,VulkanShaders::NativeLayerModel(false),"NativeLayerModelInput",extent);
    Merge=Vulkan::CreateSizedComputePipeline(Context,Layout,VulkanShaders::NativeLayerModel(true),"NativeLayerModelGuard",extent);
    return Pack&&Merge;
}
void VulkanNativeLayerModel::Record(VkCommandBuffer command,u32 plane)const
{
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    const auto barrier=[&]{vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0,1,&ready,0,nullptr,0,nullptr);};
    barrier();
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pack);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(plane),&plane);
    vkCmdDispatch(command,(Width+7)/8,(Height+7)/8,2);barrier();
    Model->Record(command);barrier();
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Merge);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(plane),&plane);
    vkCmdDispatch(command,(Width*Scale+7)/8,(Height*Scale+7)/8,1);barrier();
}
}
