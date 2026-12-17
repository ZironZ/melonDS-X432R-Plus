// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "VulkanSupport.h"
#include <algorithm>
#include <cassert>
#include <utility>
#include <vector>

namespace melonDS
{

// One pool per texture cache. Only optimal-tiled, non-sparse 3D texture
// images use these blocks. Never mix buffers or linear images into them.
class VulkanTextureImagePool
{
public:
    static constexpr VkDeviceSize BlockSize = 2 * 1024 * 1024;
    struct Slice
    {
        VkDeviceSize Offset = 0, Bytes = 0;
        bool Pooled = false;
    };

    class FreeRanges
    {
        struct Range { VkDeviceSize Begin, End; };
        std::vector<Range> Free {{0, BlockSize}};

    public:
        bool Take(VkDeviceSize bytes, VkDeviceSize alignment, Slice& slice)
        {
            for (auto it = Free.begin(); it != Free.end(); ++it)
            {
                // Vulkan memory alignments are powers of two.
                const auto start = (it->Begin + alignment - 1) & ~(alignment - 1);
                if (start >= it->End || bytes > it->End - start) continue;
                const auto end = start + bytes;
                slice = {start, bytes, true};
                if (start == it->Begin)
                {
                    it->Begin = end;
                    if (end == it->End) Free.erase(it);
                }
                else
                {
                    const auto oldEnd = it->End;
                    it->End = start;
                    if (end < oldEnd) Free.insert(it + 1, {end, oldEnd});
                }
                return true;
            }
            return false;
        }

        void Return(Slice slice)
        {
            Range range{slice.Offset, slice.Offset + slice.Bytes};
            auto next = std::lower_bound(Free.begin(), Free.end(), range.Begin,
                [](Range r, VkDeviceSize offset) { return r.Begin < offset; });
            assert(next == Free.end() || range.End <= next->Begin);
            assert(next == Free.begin() || (next - 1)->End <= range.Begin);
            if (next != Free.end() && range.End == next->Begin)
            {
                range.End = next->End;
                next = Free.erase(next);
            }
            if (next != Free.begin() && (next - 1)->End == range.Begin)
                (next - 1)->End = range.End;
            else
                Free.insert(next, range);
        }

        bool Empty() const
        {
            return Free.size() == 1 && Free.front().Begin == 0 && Free.front().End == BlockSize;
        }
    };

    struct Stats
    {
        u64 Allocations = 0, Dedicated = 0, Failures = 0;
        u64 Used = 0, Reserved = 0, Peak = 0;
        u64 FailedRequestBytes = 0;
    };
    Stats Counters;

    bool Allocate(const Vulkan::Context& context, VkImage image, VkDeviceMemory& memory, Slice& slice,
                  PFN_vkAllocateMemory allocate = vkAllocateMemory)
    {
        Counters.FailedRequestBytes = 0;
        const auto device = context.GetDevice();
        if (!GetRequirements)
            GetRequirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements2>(
                vkGetDeviceProcAddr(device, "vkGetImageMemoryRequirements2"));
        if (!GetRequirements) return false;
        VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        VkMemoryRequirements2 requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dedicated};
        VkImageMemoryRequirementsInfo2 info{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, nullptr, image};
        GetRequirements(device, &info, &requirements);
        const auto& req = requirements.memoryRequirements;
        u32 type;
        if (!context.FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, type))
            return false;

        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, BlockSize, type};
        if (!dedicated.requiresDedicatedAllocation && !dedicated.prefersDedicatedAllocation &&
            req.size <= BlockSize / 2)
        {
            for (auto& block : Blocks)
            {
                if (block.Type != type || !block.Ranges.Take(req.size, req.alignment, slice)) continue;
                memory = block.Memory;
                Counters.Used += req.size;
                return true;
            }
            // Fragmentation can strand space in partially occupied blocks.
            // Stop growing the pool when two blocks' worth is already free.
            if (Counters.Reserved - Counters.Used < 2 * BlockSize)
            {
                Block block{type};
                if (allocate(device, &alloc, nullptr, &block.Memory) == VK_SUCCESS)
                {
                    memory = block.Memory;
                    block.Ranges.Take(req.size, req.alignment, slice);
                    Blocks.push_back(std::move(block));
                    Record(req.size, BlockSize);
                    return true;
                }
                // A small image may still fit when another whole block does not.
                ++Counters.Failures;
            }
        }

        VkMemoryDedicatedAllocateInfo owner{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        owner.image = image;
        alloc.pNext = &owner;
        alloc.allocationSize = req.size;
        const auto result = allocate(device, &alloc, nullptr, &memory);
        if (result != VK_SUCCESS)
        {
            if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY)
                Counters.FailedRequestBytes = req.size;
            memory = VK_NULL_HANDLE;
            ++Counters.Failures;
            return false;
        }
        slice = {0, req.size, false};
        ++Counters.Dedicated;
        Record(req.size, req.size);
        return true;
    }

    // Called only by the image's existing retirement path, after destroying
    // its view and image. Recycled images retain their slice until then.
    void Release(VkDevice device, VkDeviceMemory memory, Slice slice)
    {
        Counters.Used -= slice.Bytes;
        if (slice.Pooled)
        {
            auto it = std::find_if(Blocks.begin(), Blocks.end(),
                [memory](const Block& b) { return b.Memory == memory; });
            assert(it != Blocks.end());
            it->Ranges.Return(slice);
            if (!it->Ranges.Empty()) return;
            Blocks.erase(it);
            Counters.Reserved -= BlockSize;
        }
        else
            Counters.Reserved -= slice.Bytes;
        vkFreeMemory(device, memory, nullptr);
    }

private:
    void Record(VkDeviceSize bytes, VkDeviceSize allocation)
    {
        ++Counters.Allocations;
        Counters.Used += bytes;
        Counters.Reserved += allocation;
        Counters.Peak = std::max(Counters.Peak, Counters.Reserved);
    }

    struct Block
    {
        u32 Type;
        VkDeviceMemory Memory = VK_NULL_HANDLE;
        FreeRanges Ranges;
    };
    std::vector<Block> Blocks;
    PFN_vkGetImageMemoryRequirements2 GetRequirements = nullptr;
};

}
