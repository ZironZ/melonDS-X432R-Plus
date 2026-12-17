// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanTextureModelWorkspace.h"
#include "VulkanShaderPrograms.h"
#include <cassert>
#include <cstring>
#include "TextureReconstructionRules.h"

namespace melonDS {
VulkanTextureModelWorkspace::~VulkanTextureModelWorkspace(){
    AlphaModel.reset();Model.reset();const auto device=Context.GetDevice();
    if(Repack)vkDestroyPipeline(device,Repack,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Input);Vulkan::DestroyBuffer(device,RGB);Vulkan::DestroyBuffer(device,Output);Vulkan::DestroyBuffer(device,Mask);
}
bool VulkanTextureModelWorkspace::Init(){
    if(!Width||!Height||Width>1024||Height>1024||Scale<2||Scale>RendererSettings::MaxVulkanTextureScale)return false;
    const VkDeviceSize sourceBytes=VkDeviceSize(Width)*Height*4,outputBytes=sourceBytes*Scale*Scale;
    const VkDeviceSize cacheBytes=outputBytes*(RetainRGBA?2:1);
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    if(cacheBytes>properties.limits.maxStorageBufferRange||sourceBytes>properties.limits.maxStorageBufferRange)return false;
    const bool splineRGB=Algorithm==RendererSettings::GLScaleAlgorithm::Spline36;
    const bool modelAlpha=Alpha==RendererSettings::TextureAlpha::NNEDI3||Alpha==RendererSettings::TextureAlpha::XBRZ;
    const bool combined=modelAlpha&&TextureReconstruction::ColorSuppliesAlpha(Algorithm,Alpha);
    if(!Vulkan::CreateHostBuffer(Context,Input,sourceBytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT)||
       (!splineRGB&&!Vulkan::CreateDeviceBuffer(Context,RGB,outputBytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))||
       !Vulkan::CreateDeviceBuffer(Context,Output,cacheBytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    VulkanReconstructionSource textureSource{Width,Height,1};
    textureSource.Artwork=true;
    // This is decoded straight RGBA8 texture data, not the 2D mask contract.
    textureSource.TextureRGBA8=true;
    if(!splineRGB){
        auto colorSource=textureSource;
        colorSource.DynamicViews=true;
        colorSource.PreserveAlpha=combined;
        Model=VulkanNativeReconstruction::Create(Context,Scale,Algorithm,colorSource);
        if(!Model||!Model->Init({Input.Handle,0,Input.Size},0,{RGB.Handle,0,RGB.Size}))return false;
    }
    if(modelAlpha&&!combined){
        if(!Vulkan::CreateDeviceBuffer(Context,Mask,outputBytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
        const auto alphaAlgorithm=Alpha==RendererSettings::TextureAlpha::NNEDI3?RendererSettings::GLScaleAlgorithm::NNEDI3:RendererSettings::GLScaleAlgorithm::XBRZ;
        auto alphaSource=textureSource;
        alphaSource.AlphaOnly=true;
        AlphaModel=VulkanNativeReconstruction::Create(Context,Scale,alphaAlgorithm,alphaSource);
        if(!AlphaModel||!AlphaModel->Init({Input.Handle,0,Input.Size},0,{Mask.Handle,0,Mask.Size}))return false;
    }
    const auto device=Context.GetDevice();
    VkDescriptorSetLayoutBinding bindings[4];for(u32 i=0;i<4;++i)bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,4,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Parameters)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&ps};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo native{Input.Handle,0,Input.Size};
    const VkDescriptorBufferInfo rgb=RGB.Handle?VkDescriptorBufferInfo{RGB.Handle,0,RGB.Size}:native;
    const VkDescriptorBufferInfo mask=Mask.Handle?VkDescriptorBufferInfo{Mask.Handle,0,Mask.Size}:rgb;
    const VkDescriptorBufferInfo buffers[]{native,rgb,{Output.Handle,0,Output.Size},mask};VkWriteDescriptorSet writes[4];
    for(u32 i=0;i<4;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};
    vkUpdateDescriptorSets(device,4,writes,0,nullptr);
    const auto source = VulkanShaders::TextureModelAlphaRepack(splineRGB);
    if (source.empty()) return false;
    Repack = Vulkan::CreateComputePipeline(Context, Layout, source, "TextureModelAlphaRepack");
    return Repack != VK_NULL_HANDLE;
}
void VulkanTextureModelWorkspace::Prepare(u32 width,u32 height,const u32* rgba,bool binaryAlpha,RendererSettings::TextureAlpha alpha,TextureScalerOutput output, bool preserveTransparentRGB){
    const bool retainRGBA = output == TextureScalerOutput::Both;
    assert(width<=Width&&height<=Height&&(!retainRGBA||RetainRGBA));
    if (rgba) std::memcpy(Input.Mapped,rgba,VkDeviceSize(width)*height*4);
    Params={width,height,Scale,u32(binaryAlpha) | (retainRGBA && preserveTransparentRGB ? 2u : 0u) | (output == TextureScalerOutput::RGBA8 ? 4u : 0u),u32(alpha),retainRGBA?width*height*Scale*Scale:0};
}
void VulkanTextureModelWorkspace::Record(VkCommandBuffer command)const{
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_HOST_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_HOST_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    if(Model)Model->RecordSource(command,0,0,Params.Width,Params.Height);
    if(AlphaModel && Params.Alpha == u32(Alpha))AlphaModel->RecordSource(command,0,0,Params.Width,Params.Height);
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Repack);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Params),&Params);
    vkCmdDispatch(command,(Params.Width*Scale+7)/8,(Params.Height*Scale+7)/8,1);
    const VkMemoryBarrier output{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&output,0,nullptr,0,nullptr);
}
}
