#include "VulkanShaderPrograms.h"
// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanArtworkMask.h"
namespace melonDS {
VulkanArtworkMask::~VulkanArtworkMask(){
    Reconstruction.reset();const auto device=Context.GetDevice();
    if(Merge)vkDestroyPipeline(device,Merge,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Mask);
}
bool VulkanArtworkMask::Init(VkDescriptorBufferInfo native,VkDescriptorBufferInfo output){
    if((Scale!=2&&Scale!=4)||Width<(Background?17u:1u)||Height<(Background?17u:1u)||Width>1040||Height>1040)return false;
    // Every mask consumes only native presence. RGB padding cannot affect that
    // signal; xBRZ also needs the classifier's RGB channels to carry the mask.
    using Alpha=RendererSettings::AffineAlphaReconstruction;
    const bool direct=Algorithm==Alpha::NativeMask||Algorithm==Alpha::Bilinear;
    if(!direct){
        RendererSettings::GLScaleAlgorithm model;
        switch(Algorithm){
        case Alpha::Spline36:model=RendererSettings::GLScaleAlgorithm::Spline36;break;
        case Alpha::NNEDI3:model=RendererSettings::GLScaleAlgorithm::NNEDI3;break;
        case Alpha::XBRZ:model=RendererSettings::GLScaleAlgorithm::XBRZ;break;
        default:return false;
        }
        if(!Preparation.Init(native,Width,Height,Background,true)||!Vulkan::CreateDeviceBuffer(Context,Mask,
            VkDeviceSize(Width)*Height*Scale*Scale*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
        Reconstruction=VulkanNativeReconstruction::Create(Context,Scale,model,{Width,Height,1,true,true});
        if(!Reconstruction||!Reconstruction->Init(Preparation.GetInfo(),0,{Mask.Handle,0,Mask.Size}))return false;
    }
    const auto device=Context.GetDevice();
    const VkDescriptorSetLayoutBinding bindings[]{
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,2,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,7*sizeof(u32)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&ps};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo buffers[]{direct?native:VkDescriptorBufferInfo{Mask.Handle,0,Mask.Size},output};VkWriteDescriptorSet writes[2];
    for(u32 i=0;i<2;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};
    vkUpdateDescriptorSets(device,2,writes,0,nullptr);
    Merge=Vulkan::CreateSizedComputePipeline(Context,Layout,VulkanShaders::ArtworkMask(direct,Algorithm==Alpha::Bilinear),
        "ArtworkCoverageMerge",std::array{u32(Scale),Background?8u:0u});return Merge!=VK_NULL_HANDLE;
}
void VulkanArtworkMask::Record(VkCommandBuffer command,u32 nativeBase,u32 outputBase,u32 width,u32 height,bool clamp){
    const u32 outputWidth=Background?width:Width,outputHeight=Background?height:Height;
    if(Reconstruction){
        if(Background)Preparation.Record(command,nativeBase,width,height,-8,-8,clamp,width+16,height+16);
        else Preparation.Record(command,nativeBase,width,height);
        Reconstruction->RecordSource(command,0,0,outputWidth+(Background?16:0),outputHeight+(Background?16:0));
    }
    // RGB and mask are produced independently. The merge reads and replaces
    // alpha in the cached RGB product before any scene can sample it.
    const VkMemoryBarrier merge{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&merge,0,nullptr,0,nullptr);
    const u32 params[]{outputBase,outputWidth,outputHeight,nativeBase,width,height,clamp?1u:0u};
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Merge);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),params);
    vkCmdDispatch(command,(outputWidth*Scale+7)/8,(outputHeight*Scale+7)/8,1);
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
}
}
