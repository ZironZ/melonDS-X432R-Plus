#include "VulkanShaderPrograms.h"
// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanNativeLayerResolve.h"
#include "RendererSettings.h"
#include <cassert>
namespace melonDS {
VulkanNativeLayerResolve::~VulkanNativeLayerResolve(){
    const auto device=Context.GetDevice();
    if(Pipeline)vkDestroyPipeline(device,Pipeline,nullptr);
    if(Pipeline2D)vkDestroyPipeline(device,Pipeline2D,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    if(Sampler)vkDestroySampler(device,Sampler,nullptr);
}
bool VulkanNativeLayerResolve::Init(VkDescriptorBufferInfo reconstructed,VkDescriptorBufferInfo layers,
    VkDescriptorBufferInfo controls,VkDescriptorBufferInfo output,u32 sourcePlanes){
    const VkDeviceSize pixels=49152ull*Scale*Scale;
    if(Scale<2||Scale>RendererSettings::MaxVulkanRasterScale||!sourcePlanes||sourcePlanes>3||
        !reconstructed.buffer||reconstructed.range<pixels*sourcePlanes*16||!layers.buffer||
        !controls.buffer||controls.range<384*16||!output.buffer||output.range<pixels*2*4)return false;
    const auto device=Context.GetDevice();
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.addressModeU=sampler.addressModeV=sampler.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if(vkCreateSampler(device,&sampler,nullptr,&Sampler)!=VK_SUCCESS)return false;
    VkDescriptorSetLayoutBinding bindings[7];
    for(u32 i=0;i<4;++i)bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    bindings[4]={4,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,&Sampler};
    bindings[5]={5,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    bindings[6]={6,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,7,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,12};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,6},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1}};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,2,sizes};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo infos[]{reconstructed,layers,controls,output};VkWriteDescriptorSet writes[4];
    for(u32 i=0;i<4;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&infos[i],nullptr};
    vkUpdateDescriptorSets(device,4,writes,0,nullptr);
    if(!BindCompletedScreen(output)||!BindForeground(output))return false;
    SourcePlanes=sourcePlanes;
    Pipeline=CreatePipeline(true);
    return Pipeline!=VK_NULL_HANDLE;
}
VkPipeline VulkanNativeLayerResolve::CreatePipeline(bool raster)const{
    return Vulkan::CreateSizedComputePipeline(Context,Layout,VulkanShaders::NativeLayerResolve(raster),
        raster?"SharedNativeLayerResolve":"SharedNativeLayerResolve2D",std::array{Scale,SourcePlanes});
}
bool VulkanNativeLayerResolve::BindNoRaster(){
    if(!Pipeline2D)Pipeline2D=CreatePipeline(false);
    UsesRaster=false;return Pipeline2D!=VK_NULL_HANDLE;
}
void VulkanNativeLayerResolve::BindOutput(VkDescriptorBufferInfo output){
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,3,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&output,nullptr};
    vkUpdateDescriptorSets(Context.GetDevice(),1,&write,0,nullptr);
}
bool VulkanNativeLayerResolve::BindCompletedScreen(VkDescriptorBufferInfo source){
    if(!source.buffer||source.range<2ull*256*192*Scale*Scale*4)return false;
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,5,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&source,nullptr};
    vkUpdateDescriptorSets(Context.GetDevice(),1,&write,0,nullptr);return true;
}
bool VulkanNativeLayerResolve::BindForeground(VkDescriptorBufferInfo source){
    if(!source.buffer||source.range<2ull*256*192*Scale*Scale*4)return false;
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,6,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&source,nullptr};
    vkUpdateDescriptorSets(Context.GetDevice(),1,&write,0,nullptr);return true;
}
bool VulkanNativeLayerResolve::BindRaster(const VulkanRenderer3D::RasterImage& raster){
    if(!raster.View||raster.Extent.width!=256*Scale||raster.Extent.height!=192*Scale)return false;
    const VkDescriptorImageInfo image{VK_NULL_HANDLE,raster.View,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,4,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&image,nullptr,nullptr};
    vkUpdateDescriptorSets(Context.GetDevice(),1,&write,0,nullptr);UsesRaster=true;return true;
}
void VulkanNativeLayerResolve::Record(VkCommandBuffer command,bool candidateOnly,bool brightness,bool completedScreen,bool foreground,bool debugTint,
    std::optional<u32> physicalLCD)const{
    assert(!physicalLCD || *physicalLCD<2);
    const VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT,
        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&before,0,nullptr,0,nullptr);
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,UsesRaster?Pipeline:Pipeline2D);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    const u32 parameters[]{candidateOnly?(1u<<28):0u,brightness?1u:0u,
        (completedScreen?1u:0u)|(foreground?2u:0u)|(debugTint?4u:0u)|(physicalLCD.value_or(0)<<3u)};
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(parameters),parameters);
    vkCmdDispatch(command,32*Scale,24*Scale,physicalLCD ? 1 : 2);
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&ready,0,nullptr,0,nullptr);
}
}
