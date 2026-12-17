// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanResolvedOBJ.h"
#include "VulkanScanoutOBJShader.h"
#include "WholeSceneScalePolicy.h"
#include <cassert>
namespace melonDS {
VulkanResolvedOBJ::~VulkanResolvedOBJ(){
    Mask.reset();RGB.reset();const auto device=Context.GetDevice();
    if(Prepass)vkDestroyPipeline(device,Prepass,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Output);Vulkan::DestroyBuffer(device,Native);
}
bool VulkanResolvedOBJ::InitScanout(VkDescriptorBufferInfo inputs){
    // The output buffer stores reconstruction texels on the artwork grid.
    if(Scale!=2&&Scale!=4)return false;
    if(PremultipliedRGB&&!UsePremultipliedArtworkRGB(true,Algorithm,Alpha))return false;
    constexpr VkDeviceSize nativeBytes=3ull*256*192*sizeof(u32);
    const VkDeviceSize outputBytes=nativeBytes*(Scale*Scale+1);
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    if(outputBytes>properties.limits.maxStorageBufferRange)return false;
    const auto device=Context.GetDevice();
    if(!Vulkan::CreateDeviceBuffer(Context,Native,nativeBytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT)||
       !Vulkan::CreateDeviceBuffer(Context,Output,outputBytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    const VkDescriptorBufferInfo native{Native.Handle,0,Native.Size};
    if(!Preparation.Init(native,256,192,false,false,CachedArtworkPaddingRadius(Algorithm)))return false;
    VulkanReconstructionSource view{256,192,1,true,false};view.PremultipliedRGB=PremultipliedRGB;view.PreserveAlpha=PremultipliedRGB;
    RGB=VulkanNativeReconstruction::Create(Context,Scale,Algorithm,view);
    if(!RGB||!RGB->Init(Preparation.GetInfo(),0,GetInfo()))return false;
    if(!PremultipliedRGB){
        Mask=std::make_unique<VulkanArtworkMask>(Context,Scale,256,192,false,Alpha);
        if(!Mask->Init(native,GetInfo()))return false;
    }
    constexpr u32 count=3;
    VkDescriptorSetLayoutBinding bindings[count];
    for(u32 i=0;i<count;++i)bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,count,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(u32)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,count};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&ps};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo infos[]{native,GetInfo(),inputs};VkWriteDescriptorSet writes[count];
    for(u32 i=0;i<count;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&infos[i],nullptr};
    vkUpdateDescriptorSets(device,count,writes,0,nullptr);
    Prepass = Vulkan::CreateSizedComputePipeline(Context, Layout,
        ScanoutOrdinaryOBJShader(), "ScanoutOrdinaryOBJ", std::array{Scale});
    return Prepass!=VK_NULL_HANDLE;
}
void VulkanResolvedOBJ::Record(VkCommandBuffer command,u32 firstPlane,u32 count){
    assert(count&&firstPlane+count<=3);
    const VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&reuse,0,nullptr,0,nullptr);
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Prepass);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(firstPlane),&firstPlane);
    vkCmdDispatch(command,32,24,count);
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    for(u32 plane=firstPlane;plane<firstPlane+count;++plane){
        const u32 base=plane*49152u;Preparation.Record(command,base,256,192);
        RGB->RecordSource(command,0,base*Scale*Scale);
        if(Mask)Mask->Record(command,base,base*Scale*Scale,256,192,true);
    }
}
}
