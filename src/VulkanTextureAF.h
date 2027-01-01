// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanSupport.h"
#include "TextureAF.h"
#include <cstring>

namespace melonDS::Vulkan
{
// Used synchronously on the renderer thread at a settings boundary. The test
// owns all resources except the device, command pool and graphics queue.
struct AFProbe
{
    const Context& C;
    VkDevice D;
    Buffer Upload{}, Readout{};
    VkImage Image{};
    VkDeviceMemory Memory{};
    VkImageView View{};
    VkSampler Sampler{};
    VkDescriptorSetLayout SetLayout{};
    VkDescriptorPool Pool{};
    VkPipelineLayout Layout{};
    VkPipeline Pipeline{};
    VkCommandBuffer Cmd{};

    explicit AFProbe(const Context& context) : C(context), D(C.GetDevice()) {}
    ~AFProbe()
    {
        if (Cmd) vkFreeCommandBuffers(D,C.GetCommandPool(),1,&Cmd);
        vkDestroyPipeline(D,Pipeline,nullptr);
        vkDestroyPipelineLayout(D,Layout,nullptr);
        vkDestroyDescriptorPool(D,Pool,nullptr);
        vkDestroyDescriptorSetLayout(D,SetLayout,nullptr);
        vkDestroySampler(D,Sampler,nullptr);
        vkDestroyImageView(D,View,nullptr);
        vkDestroyImage(D,Image,nullptr);
        vkFreeMemory(D,Memory,nullptr);
        DestroyBuffer(D,Readout);
        DestroyBuffer(D,Upload);
    }

    bool CreateTexture(float level)
    {
        using namespace TextureAF;
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType=VK_IMAGE_TYPE_2D;
        info.format=VK_FORMAT_R8G8B8A8_UNORM;
        info.extent={Size,Size,1};
        info.mipLevels=Levels;
        info.arrayLayers=2;
        info.samples=VK_SAMPLE_COUNT_1_BIT;
        info.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        if (vkCreateImage(D,&info,nullptr,&Image)!=VK_SUCCESS) return false;
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(D,Image,&req);
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize=req.size;
        if (!C.FindMemoryType(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,alloc.memoryTypeIndex) ||
            vkAllocateMemory(D,&alloc,nullptr,&Memory)!=VK_SUCCESS ||
            vkBindImageMemory(D,Image,Memory,0)!=VK_SUCCESS) return false;
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image=Image;
        view.viewType=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        view.format=info.format;
        view.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,Levels,0,2};
        if (vkCreateImageView(D,&view,nullptr,&View)!=VK_SUCCESS) return false;
        VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler.magFilter=sampler.minFilter=VK_FILTER_LINEAR;
        sampler.mipmapMode=VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sampler.anisotropyEnable=VK_TRUE;
        sampler.maxAnisotropy=level;
        sampler.maxLod=VK_LOD_CLAMP_NONE;
        return vkCreateSampler(D,&sampler,nullptr,&Sampler)==VK_SUCCESS;
    }

    bool CreatePipeline(VkDescriptorSet& set)
    {
        constexpr auto imageType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto bufferType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        const VkDescriptorSetLayoutBinding bindings[]={
            {0,imageType,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
            {1,bufferType,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
        VkDescriptorSetLayoutCreateInfo desc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        desc.bindingCount=2;
        desc.pBindings=bindings;
        if (vkCreateDescriptorSetLayout(D,&desc,nullptr,&SetLayout)!=VK_SUCCESS) return false;
        VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layout.setLayoutCount=1;
        layout.pSetLayouts=&SetLayout;
        if (vkCreatePipelineLayout(D,&layout,nullptr,&Layout)!=VK_SUCCESS) return false;
        Pipeline=CreateComputePipeline(C,Layout,TextureAF::ComputeSource(true),"AF sampling probe");
        if (!Pipeline) return false;
        VkDescriptorPoolSize sizes[]={{imageType,1},{bufferType,1}};
        VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool.maxSets=1;
        pool.poolSizeCount=2;
        pool.pPoolSizes=sizes;
        if (vkCreateDescriptorPool(D,&pool,nullptr,&Pool)!=VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool=Pool;
        alloc.descriptorSetCount=1;
        alloc.pSetLayouts=&SetLayout;
        if (vkAllocateDescriptorSets(D,&alloc,&set)!=VK_SUCCESS) return false;
        VkDescriptorImageInfo image{Sampler,View,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorBufferInfo buffer{Readout.Handle,0,sizeof(TextureAF::Output)};
        VkWriteDescriptorSet writes[]={
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,imageType,&image,nullptr,nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,1,0,1,bufferType,nullptr,&buffer,nullptr}};
        vkUpdateDescriptorSets(D,2,writes,0,nullptr);
        return true;
    }

    TextureAF::Result Run(float level)
    {
        using namespace TextureAF;
        constexpr auto unknown=Result::Inconclusive;
        VkDescriptorSet set{};
        if (!CreateTexture(level) ||
            !CreateHostBuffer(C,Upload,Size*Size*3*sizeof(Pixel),VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
            !CreateHostBuffer(C,Readout,sizeof(Output),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
            !CreatePipeline(set)) return unknown;
        std::memset(Readout.Mapped,0,sizeof(Output));
        VkBufferImageCopy regions[Levels]{};
        size_t offset=0;
        for (u32 i=0;i<Levels;++i)
        {
            auto pixels=Mip(i);
            regions[i].bufferOffset=offset;
            regions[i].imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,i,0,2};
            regions[i].imageExtent={u32(Size)>>i,u32(Size)>>i,1};
            std::memcpy(static_cast<u8*>(Upload.Mapped)+offset,pixels.data(),pixels.size()*sizeof(Pixel));
            offset+=pixels.size()*sizeof(Pixel);
        }
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool=C.GetCommandPool();
        alloc.commandBufferCount=1;
        if (vkAllocateCommandBuffers(D,&alloc,&Cmd)!=VK_SUCCESS) return unknown;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkBeginCommandBuffer(Cmd,&begin)!=VK_SUCCESS) return unknown;
        VkImageMemoryBarrier image{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        image.srcQueueFamilyIndex=image.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        image.image=Image;
        image.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,Levels,0,2};
        image.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        image.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(Cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
            0,0,nullptr,0,nullptr,1,&image);
        vkCmdCopyBufferToImage(Cmd,Upload.Handle,Image,image.newLayout,Levels,regions);
        image.oldLayout=image.newLayout;
        image.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        image.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        image.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(Cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0,0,nullptr,0,nullptr,1,&image);
        vkCmdBindPipeline(Cmd,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
        vkCmdBindDescriptorSets(Cmd,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&set,0,nullptr);
        vkCmdDispatch(Cmd,Width/8,Height/8,1);
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        host.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
        host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(Cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
            0,1,&host,0,nullptr,0,nullptr);
        if (vkEndCommandBuffer(Cmd)!=VK_SUCCESS) return unknown;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;
        submit.pCommandBuffers=&Cmd;
        if (vkQueueSubmit(C.GetQueue(),1,&submit,VK_NULL_HANDLE)!=VK_SUCCESS ||
            vkQueueWaitIdle(C.GetQueue())!=VK_SUCCESS) return unknown;
        Output out;
        std::memcpy(out.data(),Readout.Mapped,sizeof(out));
        return Evaluate(out);
    }
};

inline int SelectAF(const Context& context,const TextureAF::Filter& filter)
{
    if (filter.Anisotropy<=1) return 0;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(context.GetPhysicalDevice(),&props);
    auto key=std::string("Vulkan ")+props.deviceName+"/"+std::to_string(props.vendorID)+"/"+
        std::to_string(props.deviceID)+"/"+std::to_string(props.driverVersion);
    float limit=context.MaxSamplerAnisotropy();
    return TextureAF::Select(filter,limit,key,[&]{
        return AFProbe(context).Run(std::min(limit,float(filter.MaxAnisotropy())));
    });
}
}
