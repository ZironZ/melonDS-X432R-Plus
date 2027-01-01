// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanCuNNy.h"

#include <algorithm>
#include <cassert>
#include "VulkanCuNNyShaders.h"
#include "VulkanArtCNNShaders.h"

namespace melonDS
{

VulkanCuNNy::VulkanCuNNy(const Vulkan::Context& context, int scale, u32 width, u32 height,
                       u32 layers, bool artwork,bool dynamicViews,bool nativeLayerAlpha)
    : Context(context), Scale(std::clamp(scale, 2, RendererSettings::MaxVulkanRasterScale)),
      Width(width), Height(height), Layers(layers), Artwork(artwork),DynamicViews(dynamicViews),NativeLayerAlpha(nativeLayerAlpha)
{
}

VulkanCuNNy::~VulkanCuNNy()
{
    const auto device = Context.GetDevice();
    if (SharedConvolutions)
    {
        // The context owns passes 0-5 and both layouts. Only the resolve is local.
        if (Pipelines.back()) vkDestroyPipeline(device, Pipelines.back(), nullptr);
    }
    else if (!SharedArtwork())
    {
        for (auto pipeline : Pipelines)
            if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
        if (Layout) vkDestroyPipelineLayout(device, Layout, nullptr);
        if (SetLayout) vkDestroyDescriptorSetLayout(device, SetLayout, nullptr);
    }
    for (auto pipeline : AlphaPipelines)
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    if (Pool) vkDestroyDescriptorPool(device, Pool, nullptr);
    for (auto& buffer : Work) Vulkan::DestroyBuffer(device, buffer);
    for (auto& buffer : AlphaWork) Vulkan::DestroyBuffer(device, buffer);
}

bool VulkanCuNNy::Init(VkDescriptorBufferInfo source, u32 nativeWordOffset, VkDescriptorBufferInfo output)
{
    if (!Width || !Height || !Layers || Width > 1024 || Height > 1024 || Layers > 2) return false;
    if(DynamicViews&&!Artwork)return false;
    if(NativeLayerAlpha&&(!Artwork||!DynamicViews))return false;
    NativeWordOffset = nativeWordOffset;
    const auto device = Context.GetDevice();
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    if(source.range>properties.limits.maxStorageBufferRange||output.range>properties.limits.maxStorageBufferRange)return false;
    for (u32 plane = 0; plane < Work.size(); ++plane)
    {
        // Eight packed feature vectors per native pixel, then RGB at 2x.
        const VkDeviceSize pixels = VkDeviceSize(Width) * Height * Layers * (plane < 2 ? 8 : 4);
        if(pixels*8>properties.limits.maxStorageBufferRange)return false;
        if (!Vulkan::CreateDeviceBuffer(Context, Work[plane], pixels * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
            return false;
    }
    if(NativeLayerAlpha)
        for(u32 i=0;i<AlphaWork.size();++i)
            if(!Vulkan::CreateDeviceBuffer(Context,AlphaWork[i],VkDeviceSize(Width)*Height*Layers*8*(i?4:1),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    const u32 bindingCount=NativeLayerAlpha?4u:3u,setCount=u32(Sets.size())+(NativeLayerAlpha?2u:0u);
    if (SharedArtwork())
    {
        if (!Context.GetCuNNyArtworkLayouts(SetLayout, Layout)) return false;
    }
    else if (Context.SupportsCNNHalf() && (NativeLayerAlpha || (Width == 256 && Height == 192)))
    {
        if (!Context.GetCuNNyHalfLayouts(NativeLayerAlpha, SetLayout, Layout)) return false;
        SharedConvolutions = true;
    }
    else
    {
        const VkDescriptorSetLayoutCreateInfo setInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            nullptr, 0, bindingCount, bindings};
        if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &SetLayout) != VK_SUCCESS) return false;
        const VkPushConstantRange constants {VK_SHADER_STAGE_COMPUTE_BIT, 0, (Artwork?4u:2u)*u32(sizeof(u32))};
        const VkPipelineLayoutCreateInfo layoutInfo {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            nullptr, 0, 1, &SetLayout, 1, &constants};
        if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &Layout) != VK_SUCCESS) return false;
    }
    const VkDescriptorPoolSize poolSize {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, bindingCount * setCount};
    const VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        nullptr, 0, setCount, 1, &poolSize};
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &Pool) != VK_SUCCESS) return false;
    std::array<VkDescriptorSetLayout, 7> layouts;
    layouts.fill(SetLayout);
    const VkDescriptorSetAllocateInfo allocate {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        nullptr, Pool, u32(Sets.size()), layouts.data()};
    if (vkAllocateDescriptorSets(device, &allocate, Sets.data()) != VK_SUCCESS) return false;
    const auto info = [&](u32 plane) { return VkDescriptorBufferInfo {Work[plane].Handle, 0, Work[plane].Size}; };
    for (u32 pass = 0; pass < Sets.size(); ++pass)
    {
        const std::string name = "CuNNy4x32Pass" + std::to_string(pass);
        if (SharedArtwork())
            Pipelines[pass] = Context.GetCuNNyArtworkPipeline(pass, Scale);
        else if (SharedConvolutions && pass < 6)
            Pipelines[pass] = Context.GetCuNNyHalfPipeline(NativeLayerAlpha, pass);
        else
            Pipelines[pass] = Vulkan::CreateCNNPipeline(Context, Layout, name.c_str(), pass < 6, [&](bool fp16) {
                return VulkanCuNNyShaders::Pass(pass, Scale, Width, Height, Artwork, NativeLayerAlpha, fp16, Context.CuNNyVectors);
            });
        if (!Pipelines[pass]) return false;
        const VkDescriptorBufferInfo buffers[] = {
            pass == 0 ? source : info(pass == 6 ? 2 : (pass - 1) % 2),
            source,
            pass == 6 ? output : info(pass == 5 ? 2 : pass % 2),
        };
        VkWriteDescriptorSet writes[3];
        for (u32 binding = 0; binding < 3; ++binding)
            writes[binding] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Sets[pass], binding, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffers[binding], nullptr};
        vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
        if(NativeLayerAlpha)
        {
            const VkDescriptorBufferInfo alpha {AlphaWork[1].Handle,0,AlphaWork[1].Size};
            const VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Sets[pass],3,0,1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&alpha,nullptr};
            vkUpdateDescriptorSets(device,1,&write,0,nullptr);
        }
    }
    if(NativeLayerAlpha)
    {
        const VkDescriptorSetAllocateInfo alphaAllocate {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            nullptr,Pool,u32(AlphaSets.size()),layouts.data()};
        if(vkAllocateDescriptorSets(device,&alphaAllocate,AlphaSets.data())!=VK_SUCCESS)return false;
        for(u32 pass=0;pass<AlphaSets.size();++pass)
        {
            const VkDescriptorBufferInfo alpha0 {AlphaWork[0].Handle,0,AlphaWork[0].Size};
            const VkDescriptorBufferInfo alpha1 {AlphaWork[1].Handle,0,AlphaWork[1].Size};
            const VkDescriptorBufferInfo buffers[] {pass?alpha0:source,source,pass?alpha1:alpha0,alpha1};
            VkWriteDescriptorSet writes[4];
            for(u32 i=0;i<4;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,AlphaSets[pass],i,0,1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};
            vkUpdateDescriptorSets(device,4,writes,0,nullptr);
            // GL CuNNy's native-layer path obtains alpha from the ArtCNN YUVA
            // preparation and 2x chroma spline, independently of its RGB model.
            AlphaPipelines[pass]=Vulkan::CreateComputePipeline(Context,Layout,
                VulkanArtCNNShaders::Pass(pass?9:0,2,false,true,true),"CuNNyNativeLayerAlpha");
            if(!AlphaPipelines[pass])return false;
        }
    }
    return true;
}

void VulkanCuNNy::Record(VkCommandBuffer command) const
{
    RecordSource(command, NativeWordOffset, 0);
}

void VulkanCuNNy::RecordSource(VkCommandBuffer command, u32 inputOffset, u32 outputOffset,u32 width,u32 height,u32 layers) const
{
    RecordPasses(command, inputOffset, outputOffset, width, height, layers, {});
}

void VulkanCuNNy::RecordEndpoints(VkCommandBuffer command, VkDescriptorBufferInfo dispatches) const
{
    assert(!Artwork && !NativeLayerAlpha && Width == 256 && Height == 192 && Layers == 2);
    RecordPasses(command, 0, 0, Width, Height, Layers, dispatches);
}

void VulkanCuNNy::RecordPasses(VkCommandBuffer command, u32 inputOffset, u32 outputOffset, u32 width,
                               u32 height, u32 layers, VkDescriptorBufferInfo dispatches) const
{
    layers = layers ? layers : Layers;
    assert(layers <= Layers);
    width=width?width:Width;height=height?height:Height;
    assert(DynamicViews?(width<=Width&&height<=Height):(width==Width&&height==Height));
    Vulkan::CNNProfile* profile = nullptr;
    if (Context.GPUProfiling)
    {
        if (!Profile)
            Profile = std::make_unique<Vulkan::CNNProfile>(Context,
                NativeLayerAlpha ? "CuNNyLayer" : Artwork ? "CuNNyArtwork" : "CuNNy",
                u32(Sets.size() + (NativeLayerAlpha ? AlphaSets.size() : 0)));
        profile = Profile.get();
        profile->Begin(command, width, height, layers, dispatches.buffer != VK_NULL_HANDLE);
    }
    if(NativeLayerAlpha)
    {
        const VkMemoryBarrier reuse {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
            VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0,1,&reuse,0,nullptr,0,nullptr);
        const u32 parameters[] {width,height,inputOffset,0};
        vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(parameters),parameters);
        for(u32 pass=0;pass<AlphaPipelines.size();++pass)
        {
            vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,AlphaPipelines[pass]);
            vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&AlphaSets[pass],0,nullptr);
            const u32 factor=pass?2u:1u;
            vkCmdDispatch(command,(width*factor+7)/8,(height*factor+7)/8,layers);
            vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0,1,&reuse,0,nullptr,0,nullptr);
            if (profile) profile->Mark(command);
        }
    }
    const u32 offsets[]{inputOffset,outputOffset,width,height,u32(DynamicViews)};
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,SharedArtwork() ? Vulkan::Context::CuNNyArtworkPushBytes : (Artwork?4u:2u)*u32(sizeof(u32)),offsets);
    for (u32 pass = 0; pass < Sets.size(); ++pass)
    {
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, Pipelines[pass]);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, Layout, 0, 1, &Sets[pass], 0, nullptr);
        const u32 factor = pass < 6 ? 1 : Scale;
        if (dispatches.buffer)
            vkCmdDispatchIndirect(command, dispatches.buffer, dispatches.offset +
                                  (pass < 6 ? 0 : 4 * sizeof(VkDispatchIndirectCommand)));
        else
            vkCmdDispatch(command, (width * factor + 7) / 8, (height * factor + 7) / 8, layers);
        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 1, &ready, 0, nullptr, 0, nullptr);
        if (profile) profile->Mark(command);
    }
}

}
