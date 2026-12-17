// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <bitset>
#include <vector>
#include "VulkanSupport.h"

namespace melonDS
{
// Both native sprite and bitmap artwork use immutable slots in device storage.
// Submit only changed source rectangles and coalesce adjacent upload regions.
template<size_t Capacity>
void RecordArtworkUploads(VkCommandBuffer command, const Vulkan::Buffer& staging,
    const Vulkan::Buffer& device, u32 slotPixels, std::bitset<Capacity>& dirty,
    const std::array<u32, Capacity>& bytes)
{
    if (!dirty.any()) return;
    const VkMemoryBarrier reuse {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 1, &reuse, 0, nullptr, 0, nullptr);
    std::vector<VkBufferCopy> copies;
    for (u32 i = 0; i < Capacity; ++i) if (dirty[i])
    {
        const VkDeviceSize offset = VkDeviceSize(i) * slotPixels * sizeof(u32);
        if (!copies.empty() && copies.back().srcOffset + copies.back().size == offset) copies.back().size += bytes[i];
        else copies.push_back({offset, offset, bytes[i]});
    }
    vkCmdCopyBuffer(command, staging.Handle, device.Handle, u32(copies.size()), copies.data());
    dirty.reset();
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &ready, 0, nullptr, 0, nullptr);
}
}
