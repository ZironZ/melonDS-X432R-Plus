// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanSupport.h"
#include <cstring>
#include <vector>
using namespace melonDS;

template<typename Cache>
bool ReadReconstructedArtwork(const Vulkan::Context& context,Cache& cache,u32 base,u32 pixels,std::vector<u32>& output)
{
    const auto device=context.GetDevice();
    const VkDeviceSize bytes=VkDeviceSize(pixels)*sizeof(u32);
    Vulkan::Buffer host;
    if(!Vulkan::CreateHostBuffer(context,host,bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT))return false;
    VkCommandBuffer command;
    const VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,
        context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    if(vkAllocateCommandBuffers(device,&allocate,&command)!=VK_SUCCESS){Vulkan::DestroyBuffer(device,host);return false;}
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    bool ok=vkBeginCommandBuffer(command,&begin)==VK_SUCCESS;
    if(ok)
    {
        cache.RecordUploads(command);
        const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&ready,0,nullptr,0,nullptr);
        const auto source=cache.GetReconstructedInfo();
        const VkBufferCopy copy{source.offset+VkDeviceSize(base)*sizeof(u32),0,bytes};
        vkCmdCopyBuffer(command,source.buffer,host.Handle,1,&copy);
        const VkMemoryBarrier visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&visible,0,nullptr,0,nullptr);
        ok=vkEndCommandBuffer(command)==VK_SUCCESS;
        const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&command};
        ok=ok&&vkQueueSubmit(context.GetQueue(),1,&submit,VK_NULL_HANDLE)==VK_SUCCESS&&vkQueueWaitIdle(context.GetQueue())==VK_SUCCESS;
        if(ok){output.resize(bytes/sizeof(u32));std::memcpy(output.data(),host.Mapped,bytes);}
    }
    vkFreeCommandBuffers(device,context.GetCommandPool(),1,&command);Vulkan::DestroyBuffer(device,host);
    return ok;
}
