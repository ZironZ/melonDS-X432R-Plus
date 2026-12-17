// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D_Vulkan.h"
#include <cstring>
#include <vector>
namespace melonDS::TestScenes
{
class RasterFixture
{
public:
    const Vulkan::Context& Context;
    VulkanRenderer3D::RasterImage Raster {};
    VkDeviceMemory Memory=VK_NULL_HANDLE;
    VkCommandBuffer Command=VK_NULL_HANDLE;
    VkFence Fence=VK_NULL_HANDLE;
    Vulkan::Buffer Upload;
    bool Written=false;
    explicit RasterFixture(const Vulkan::Context& context):Context(context){}
    ~RasterFixture(){const auto d=Context.GetDevice();if(Fence)vkDestroyFence(d,Fence,nullptr);
        if(Command)vkFreeCommandBuffers(d,Context.GetCommandPool(),1,&Command);
        if(Raster.View)vkDestroyImageView(d,Raster.View,nullptr);if(Raster.Image)vkDestroyImage(d,Raster.Image,nullptr);
        if(Memory)vkFreeMemory(d,Memory,nullptr);Vulkan::DestroyBuffer(d,Upload);}
    bool Init(u32 scale,u32 width=0,u32 height=0)
    {
        const auto d=Context.GetDevice();Raster.Extent={width?width:256*scale,height?height:192*scale};
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};image.imageType=VK_IMAGE_TYPE_2D;
        image.format=VK_FORMAT_R32_UINT;image.extent={Raster.Extent.width,Raster.Extent.height,1};
        image.mipLevels=image.arrayLayers=1;image.samples=VK_SAMPLE_COUNT_1_BIT;image.tiling=VK_IMAGE_TILING_OPTIMAL;
        image.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        if(vkCreateImage(d,&image,nullptr,&Raster.Image)!=VK_SUCCESS)return false;
        VkMemoryRequirements requirements;vkGetImageMemoryRequirements(d,Raster.Image,&requirements);
        u32 type;if(!Context.FindMemoryType(requirements.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,type))return false;
        VkMemoryAllocateInfo memory{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,requirements.size,type};
        if(vkAllocateMemory(d,&memory,nullptr,&Memory)!=VK_SUCCESS||vkBindImageMemory(d,Raster.Image,Memory,0)!=VK_SUCCESS)return false;
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};view.image=Raster.Image;
        view.viewType=VK_IMAGE_VIEW_TYPE_2D;view.format=VK_FORMAT_R32_UINT;view.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        if(vkCreateImageView(d,&view,nullptr,&Raster.View)!=VK_SUCCESS)return false;
        return InitUpload(Raster.Extent);
    }
    bool InitUpload(VkExtent2D extent)
    {
        const auto d=Context.GetDevice();
        VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,Context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
        VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        return vkAllocateCommandBuffers(d,&command,&Command)==VK_SUCCESS&&
            vkCreateFence(d,&fence,nullptr,&Fence)==VK_SUCCESS&&Vulkan::CreateHostBuffer(Context,Upload,
                extent.width*extent.height*4,VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    }
    bool Paint(const std::vector<u32>& pixels)
    {
        if(!PaintImage(Raster,pixels,Written))return false;
        Written=true;
        Raster.Revision=Context.NextContentRevision();
        return true;
    }
    // Seed a completed raster on the renderer's own device. The image remains
    // renderer-owned and must be in the same sampled layout on return.
    bool PaintImage(const VulkanRenderer3D::RasterImage& target,const std::vector<u32>& pixels,bool initialized=true)
    {
        if(pixels.size()!=size_t(target.Extent.width)*target.Extent.height)return false;
        if(!Upload.Handle)
        {
            if(!InitUpload(target.Extent))return false;
        }
        if(pixels.size()*sizeof(u32)!=Upload.Size)return false;
        std::memcpy(Upload.Mapped,pixels.data(),Upload.Size);const auto d=Context.GetDevice();
        vkResetCommandBuffer(Command,0);VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if(vkBeginCommandBuffer(Command,&begin)!=VK_SUCCESS)return false;
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};barrier.image=target.Image;
        barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        barrier.oldLayout=initialized?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;barrier.srcAccessMask=initialized?VK_ACCESS_SHADER_READ_BIT:0;
        barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(Command,initialized?VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT:VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
        VkBufferImageCopy copy{};copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        copy.imageExtent={target.Extent.width,target.Extent.height,1};
        vkCmdCopyBufferToImage(Command,Upload.Handle,target.Image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
        barrier.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;barrier.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
        if(vkEndCommandBuffer(Command)!=VK_SUCCESS)return false;vkResetFences(d,1,&Fence);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&Command;
        Written=true;
        if(vkQueueSubmit(Context.GetQueue(),1,&submit,Fence)!=VK_SUCCESS||vkWaitForFences(d,1,&Fence,VK_TRUE,UINT64_MAX)!=VK_SUCCESS)return false;
        Raster.Revision=Context.NextContentRevision();
        return true;
    }
};
}
