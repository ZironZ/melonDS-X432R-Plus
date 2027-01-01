// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanNativeLayerUpscale.h"
#include <algorithm>
#include <cassert>
#include "VulkanShaderPrograms.h"
namespace melonDS {
static VulkanReconstructionSource ForegroundSource(RendererSettings::GLScaleAlgorithm algorithm)
{
    VulkanReconstructionSource input;
    input.Artwork = input.PreserveAlpha = true;
    input.NativeLayerRGBA = algorithm != RendererSettings::GLScaleAlgorithm::Spline36;
    return input;
}

bool VulkanNativeLayerUpscale::PreservesUniformBackdrop(RendererSettings::GLScaleAlgorithm algorithm)
{
    // Only use a hard patch boundary for filters with verified flat colours.
    // ArtCNN luma reconstruction can shift a constant input after RGB6 conversion.
    using Filter = RendererSettings::GLScaleAlgorithm;
    return algorithm == Filter::Spline36 || algorithm == Filter::XBRZ ||
           algorithm == Filter::NNEDI3 || algorithm == Filter::CuNNy4x32;
}

VulkanNativeLayerUpscale::~VulkanNativeLayerUpscale(){
    Model.reset();ForegroundModel.reset();
    const auto device=Context.GetDevice();
    if(Pipeline)vkDestroyPipeline(device,Pipeline,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Output);
    Vulkan::DestroyBuffer(device,Foreground);
}
bool VulkanNativeLayerUpscale::Init(VkDescriptorBufferInfo native, bool ordinaryScene){
    static_assert(sizeof(VulkanNativeLayerPixel)==12&&sizeof(VulkanReconstructedLayerPixel)==16);
    if(!Width||!Height||Width>1024||Height>1024||Scale<1||Scale>RendererSettings::MaxVulkanRasterScale||!Layers||Layers>6)return false;
    const VkDeviceSize inputBytes=VkDeviceSize(Width)*Height*Layers*sizeof(VulkanNativeLayerPixel);
    if(native.range!=VK_WHOLE_SIZE&&native.range<inputBytes)return false;
    const VkDeviceSize outputBytes=inputBytes/sizeof(VulkanNativeLayerPixel)*Scale*Scale*sizeof(VulkanReconstructedLayerPixel);
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    if(inputBytes>properties.limits.maxStorageBufferRange||outputBytes>properties.limits.maxStorageBufferRange)return false;
    const auto device=Context.GetDevice();
    if(!Vulkan::CreateDeviceBuffer(Context,Output,outputBytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    const VkDescriptorSetLayoutBinding bindings[]{
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
    constexpr u32 bindingCount=2;
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,bindingCount,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,2*sizeof(u32)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,bindingCount};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&ps};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo infos[]{native,GetInfo()};
    VkWriteDescriptorSet writes[bindingCount];
    for(u32 i=0;i<bindingCount;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&infos[i],nullptr};
    vkUpdateDescriptorSets(device,bindingCount,writes,0,nullptr);
    const bool model = Algorithm != RendererSettings::GLScaleAlgorithm::Spline36;
    const bool tiled4x = ordinaryScene && Width == 256 && Height == 192 && Scale == 4 && !model;
    Pipeline=Vulkan::CreateSizedComputePipeline(Context,Layout,
        VulkanShaders::NativeLayerUpscale(model, tiled4x),
        "NativeLayerUpscale",std::array{Width,Height,Scale});
    if(!Pipeline)return false;
    if(Algorithm!=RendererSettings::GLScaleAlgorithm::Spline36)
    {
        auto model=std::make_unique<VulkanNativeLayerModel>(Context,Width,Height,Scale,Algorithm);
        if(!model->Init(native,GetInfo()))return false;
        Model=std::move(model);
    }
    return true;
}
void VulkanNativeLayerUpscale::Record(VkCommandBuffer command,bool legacy,bool foreground)const{
    RecordRange(command,legacy,0,Layers);
    if(foreground)RecordForeground(command);
}
void VulkanNativeLayerUpscale::RecordForeground(VkCommandBuffer command, std::optional<u32> plane) const{
    assert(ForegroundModel && (!plane || *plane<Layers));
    if (!plane) ForegroundModel->Record(command);
    else {
        const u32 offset=*plane*Width*Height;
        ForegroundModel->RecordSource(command,offset,offset*Scale*Scale,Width,Height,1);
    }
}
void VulkanNativeLayerUpscale::RecordPlane(VkCommandBuffer command,u32 plane,bool legacy)const{
    assert(plane<Layers);
    RecordRange(command,legacy,plane,1);
}
bool VulkanNativeLayerUpscale::InitForeground(VkDescriptorBufferInfo source){
    const VkDeviceSize bytes=VkDeviceSize(Width)*Height*Layers*sizeof(u32);
    if(!source.buffer||source.range<bytes)return false;
    auto filter=VulkanNativeReconstruction::Create(Context,Scale,Algorithm,ForegroundSource(Algorithm));
    if(!filter)return false;
    if(!Vulkan::CreateDeviceBuffer(Context,Foreground,bytes*Scale*Scale,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT)||!filter->Init(source,0,GetForegroundInfo())){
        filter.reset();
        Vulkan::DestroyBuffer(Context.GetDevice(),Foreground);
        return false;
    }
    ForegroundModel=std::move(filter);
    return true;
}
void VulkanNativeLayerUpscale::RecordRange(VkCommandBuffer command,bool legacy,u32 firstLayer,u32 count)const{
    const VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0,1,&reuse,0,nullptr,0,nullptr);
    const u32 params[]{legacy?1u:0u,firstLayer};
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),params);
    vkCmdDispatch(command,(Width*Scale+7)/8,(Height*Scale+7)/8,count);
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    if(Model)for(u32 plane=firstLayer;plane<firstLayer+count;++plane)Model->Record(command,plane);
}
}
