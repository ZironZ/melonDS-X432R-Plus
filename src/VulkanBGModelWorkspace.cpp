// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanBGModelWorkspace.h"
#include "VulkanShaderPrograms.h"
#include "WholeSceneScalePolicy.h"
namespace melonDS {
VulkanBGModelWorkspace::VulkanBGModelWorkspace(const Vulkan::Context& context,u32 scale,
    RendererSettings::GLScaleAlgorithm algorithm,bool contour,u32 width,u32 height,bool nativeRGB,bool premultipliedRGB)
    :Context(context),Scale(scale),Width(width),Height(height),Algorithm(algorithm),Contour(contour),NativeRGB(nativeRGB),PremultipliedRGB(premultipliedRGB),Preparation(context){}
VulkanBGModelWorkspace::~VulkanBGModelWorkspace(){
    Neural.reset();const auto device=Context.GetDevice();
    if(Copy)vkDestroyPipeline(device,Copy,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,RGB);
}
bool VulkanBGModelWorkspace::Init(VkDescriptorBufferInfo native,VkDescriptorBufferInfo output){
    if(!Width||!Height||Width>1040||Height>1040)return false;
    if(!Preparation.Init(native,Width,Height,true,false,NativeRGB?1:CachedArtworkPaddingRadius(Algorithm,true))||!Vulkan::CreateDeviceBuffer(Context,RGB,
        VkDeviceSize(Width)*Height*Scale*Scale*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    VulkanReconstructionSource view{Width,Height,1,true,false};view.NativeArtworkRGB=NativeRGB;view.PremultipliedRGB=PremultipliedRGB;view.PreserveAlpha=PremultipliedRGB;
    Neural=VulkanNativeReconstruction::Create(Context,Scale,Algorithm,view);
    if(!Neural||!Neural->Init(Preparation.GetInfo(),0,{RGB.Handle,0,RGB.Size}))return false;
    const auto device=Context.GetDevice();const u32 count=Contour?3u:2u;
    VkDescriptorSetLayoutBinding bindings[3];for(u32 i=0;i<count;++i)bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,count,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,4*sizeof(u32)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,count};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&ps};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo buffers[]{{RGB.Handle,0,RGB.Size},output,Preparation.GetInfo()};
    VkWriteDescriptorSet writes[3];for(u32 i=0;i<count;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};
    vkUpdateDescriptorSets(device,count,writes,0,nullptr);
    Copy = Vulkan::CreateSizedComputePipeline(Context, Layout, VulkanShaders::BGFullMapCopy(Contour),
        "BGFullMapCopy", std::array{Scale});
    return Copy != VK_NULL_HANDLE;
}
void VulkanBGModelWorkspace::Record(VkCommandBuffer command,u32 nativeBase,u32 outputBase,u32 width,u32 height,bool clamp,u32 backdrop){
    Preparation.Record(command,nativeBase,width,height,-8,-8,clamp,width+16,height+16,backdrop);
    Neural->RecordSource(command,0,0,width+16,height+16);
    const u32 params[]{outputBase,width,height,backdrop};
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Copy);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),params);
    vkCmdDispatch(command,(width*Scale+7)/8,(height*Scale+7)/8,1);
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
}
}
