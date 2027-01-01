// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanSupport.h"
#include "Platform.h"
#include <cstdio>
#include <vector>

namespace melonDS::Vulkan
{
// Pass inputs and outputs always use the same packed format. A rejected
// half pipeline can be replaced independently, including in the artwork cache.
template<class Generate>
VkPipeline CreateCNNPipeline(const Context& context, VkPipelineLayout layout,
                             const char* name, bool convolution, Generate generate)
{
    if (convolution && context.SupportsCNNHalf())
    {
        if (auto pipeline = CreateComputePipeline(context, layout, generate(true), name))
        {
            Platform::Log(Platform::LogLevel::Info, "Vulkan %s FP16 ready\n", name);
            return pipeline;
        }
        Platform::Log(Platform::LogLevel::Info, "Vulkan %s FP16 failed, retry FP32\n", name);
    }
    return CreateComputePipeline(context, layout, generate(false), name);
}

// Each sample owns distinct queries. Never wait on a pending submission or
// accidentally read a prior frame before a queued reset has executed.
class CNNProfile
{
    static constexpr u32 Samples[] = {1, 10, 30, 60, 120, 300, 600};
    static constexpr u32 Slots = sizeof(Samples) / sizeof(Samples[0]);
    static constexpr u32 Stride = 13;
    VkDevice Device = VK_NULL_HANDLE;
    VkQueryPool Pool = VK_NULL_HANDLE;
    u32 Call = 0, Issued = 0, Read = 0, Count = 0, Next = 0;
    u64 Mask = 0;
    double TickMS = 0;
    const char* Name = nullptr;
    struct Shape { u32 Width, Height, Layers; bool Indirect; } Shapes[Slots]{};

    void Poll()
    {
        while (Read < Issued)
        {
            u64 ticks[Stride]{};
            auto result = vkGetQueryPoolResults(Device, Pool, Read * Stride, Count,
                sizeof(ticks), ticks, sizeof(u64), VK_QUERY_RESULT_64_BIT);
            if (result == VK_NOT_READY) return;
            if (result != VK_SUCCESS)
            {
                Platform::Log(Platform::LogLevel::Info, "Vulkan %s GPU query failed %d\n", Name, int(result));
                ++Read;
                continue;
            }
            char line[384]{};
            size_t n = 0;
            double total = 0;
            for (u32 i = 1; i < Count; ++i)
            {
                const double ms = ((ticks[i] - ticks[i-1]) & Mask) * TickMS;
                total += ms;
                int len = std::snprintf(line+n, sizeof(line)-n, " p%u=%.3f", i-1, ms);
                if (len < 0 || size_t(len) >= sizeof(line)-n) break;
                n += size_t(len);
            }
            const auto& s = Shapes[Read];
            Platform::Log(Platform::LogLevel::Info,
                "Vulkan %s GPU ms call=%u %ux%ux%u indirect=%d total=%.3f%s\n",
                Name, Samples[Read], s.Width, s.Height, s.Layers, int(s.Indirect), total, line);
            ++Read;
        }
    }
public:
    CNNProfile(const CNNProfile&) = delete;
    CNNProfile& operator=(const CNNProfile&) = delete;
    ~CNNProfile() { if (Pool) vkDestroyQueryPool(Device, Pool, nullptr); }
    CNNProfile(const Context& context, const char* name, u32 passes)
    {
        Name = name;
        Count = passes + 1;
        Device = context.GetDevice();
        auto gpu = context.GetPhysicalDevice();
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu, &props);
        u32 count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
        const u32 bits = families[context.GetQueueFamily()].timestampValidBits;
        TickMS = props.limits.timestampPeriod * 1e-6;
        const VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr,
            0, VK_QUERY_TYPE_TIMESTAMP, Slots * Stride, 0};
        if (!bits || bits > 64 || TickMS <= 0 || Count > Stride ||
            vkCreateQueryPool(Device, &info, nullptr, &Pool) != VK_SUCCESS)
        {
            Pool = VK_NULL_HANDLE;
            Platform::Log(Platform::LogLevel::Info, "Vulkan %s GPU timestamps unavailable\n", Name);
            return;
        }
        Platform::Log(Platform::LogLevel::Info, "Vulkan %s profiling %u passes\n", name, passes);
        Mask = ~u64(0) >> (64 - bits);
    }
    void Begin(VkCommandBuffer cmd, u32 w, u32 h, u32 layers, bool indirect)
    {
        Next = 0;
        if (!Pool) return;
        Poll();
        if (Issued == Slots || ++Call != Samples[Issued]) return;
        Shapes[Issued] = {w,h,layers,indirect};
        const u32 base = Issued++ * Stride;
        vkCmdResetQueryPool(cmd, Pool, base, Count);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, Pool, base);
        Next = base + 1;
    }
    void Mark(VkCommandBuffer cmd)
    {
        if (Next) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, Pool, Next++);
    }
};
}
