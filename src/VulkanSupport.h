/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#ifndef VULKANSUPPORT_H
#define VULKANSUPPORT_H

#include <string>
#include <atomic>
#include <array>
#include <mutex>
#include <map>

#if defined(_WIN32) && !defined(VK_NO_PROTOTYPES)
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef _WIN32
#define VULKAN_ENTRY(name) extern PFN_##name name;
#include "VulkanEntryPoints.inc"
#undef VULKAN_ENTRY
#endif

#include "types.h"

namespace melonDS::Vulkan
{

class Context
{
public:
    Context() = default;
    ~Context();

    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    bool Init();
    enum class NeuralProgram { Vertical, Horizontal, ArtworkResolve, ScreenResolve };
    static constexpr u32 NeuralPushBytes = 4 * sizeof(u32);
    bool GetNNEDI3Layouts(VkDescriptorSetLayout& set, VkPipelineLayout& layout) const;
    VkPipeline GetNNEDI3Pipeline(NeuralProgram program) const;
    static constexpr u32 CuNNyArtworkPushBytes = 5 * sizeof(u32);
    bool GetCuNNyArtworkLayouts(VkDescriptorSetLayout& set, VkPipelineLayout& layout) const;
    VkPipeline GetCuNNyArtworkPipeline(u32 pass, u32 scale) const;
    PFN_vkCmdDispatchBase GetDispatchBase() const { return DispatchBase; }
    void Reset();

    [[nodiscard]] VkPhysicalDevice GetPhysicalDevice() const noexcept { return PhysicalDevice; }
    [[nodiscard]] VkDevice GetDevice() const noexcept { return Device; }
    [[nodiscard]] VkInstance GetInstance() const noexcept { return Instance; }
    [[nodiscard]] VkQueue GetQueue() const noexcept { return Queue; }
    [[nodiscard]] VkCommandPool GetCommandPool() const noexcept { return CommandPool; }
    [[nodiscard]] u32 GetQueueFamily() const noexcept { return QueueFamily; }
    [[nodiscard]] bool SupportsWindowPresentation() const noexcept { return WindowPresentation; }
    // Nonzero content identities survive resource/renderer recreation in this
    // context. A handle alone cannot prove that a derived GPU product is current.
    u64 NextContentRevision() const noexcept { return ContentRevision.fetch_add(1, std::memory_order_relaxed) + 1; }

    [[nodiscard]] bool FindMemoryType(u32 typeMask, VkMemoryPropertyFlags properties,
                                      u32& result) const noexcept;

private:
    mutable std::mutex NeuralMutex;
    mutable VkDescriptorSetLayout CuNNyArtworkSetLayout = VK_NULL_HANDLE;
    mutable VkPipelineLayout CuNNyArtworkLayout = VK_NULL_HANDLE;
    mutable std::map<std::pair<u32, u32>, VkPipeline> CuNNyArtworkPipelines;
    mutable VkDescriptorSetLayout NNEDI3SetLayout = VK_NULL_HANDLE;
    mutable VkPipelineLayout NNEDI3Layout = VK_NULL_HANDLE;
    mutable std::array<VkPipeline, 4> NNEDI3Pipelines{};

    VkInstance Instance = VK_NULL_HANDLE;
    VkPhysicalDevice PhysicalDevice = VK_NULL_HANDLE;
    VkDevice Device = VK_NULL_HANDLE;
    VkQueue Queue = VK_NULL_HANDLE;
    VkCommandPool CommandPool = VK_NULL_HANDLE;
    u32 QueueFamily = 0;
    bool WindowPresentation = false;
    PFN_vkCmdDispatchBase DispatchBase = nullptr;
    mutable std::atomic<u64> ContentRevision {0};
};

struct Buffer
{
    VkBuffer Handle = VK_NULL_HANDLE;
    VkDeviceMemory Memory = VK_NULL_HANDLE;
    VkDeviceSize Size = 0;
    void* Mapped = nullptr;
};

bool CreateHostBuffer(const Context& context, Buffer& buffer, VkDeviceSize size,
                      VkBufferUsageFlags usage, VkMemoryPropertyFlags preferred = 0);
bool CreateDeviceBuffer(const Context& context, Buffer& buffer, VkDeviceSize size, VkBufferUsageFlags usage);
void DestroyBuffer(VkDevice device, Buffer& buffer);
// Explicit, infrequent CPU consumer. The caller serializes the queue and keeps
// source alive; all preceding writes on that queue are made visible to the copy.
bool ReadbackBuffer(const Context& context, const Buffer& source, const Buffer& target,
                    VkDeviceSize offset=0,VkDeviceSize size=VK_WHOLE_SIZE,VkDeviceSize targetOffset=0);
bool CopyDeviceBuffer(const Context& context, const Buffer& source, const Buffer& target,
                      const VkBufferCopy& region);
bool HasBuiltinComputeShader(const std::string& source);
VkShaderModule CompileComputeShader(const Context& context, const std::string& shaderSource,
                                    const char* name);
VkShaderModule CompileShader(const Context& context, const std::string& shaderSource,
                             VkShaderStageFlagBits stage, const char* name);

VkPipeline CreateComputePipeline(const Context& context, VkPipelineLayout layout,
                                 const std::string& source, const char* name, VkPipelineCreateFlags flags = 0,
                                 const VkSpecializationInfo* specialization = nullptr);

// The caller retains ownership of the shader module.
VkPipeline CreateComputePipeline(VkDevice device, VkPipelineLayout layout, VkShaderModule module,
                                 VkPipelineCreateFlags flags, const VkSpecializationInfo* specialization);

// Extents affect arithmetic and workgroup layout. Keep the compiler's constant
// folding while sharing a single portable module across sizes and devices.
template<size_t N>
VkPipeline CreateSizedComputePipeline(VkDevice device, VkPipelineLayout layout, VkShaderModule module,
                                      const std::array<u32, N>& values)
{
    std::array<VkSpecializationMapEntry, N> entries{};
    for (u32 i = 0; i < N; ++i) entries[i] = {i, u32(i * sizeof(u32)), sizeof(u32)};
    const VkSpecializationInfo info{u32(N), entries.data(), sizeof(values), values.data()};
    return CreateComputePipeline(device, layout, module, 0, &info);
}

template<size_t N>
VkPipeline CreateSizedComputePipeline(const Context& context, VkPipelineLayout layout,
                                      const std::string& source, const char* name,
                                      const std::array<u32, N>& values)
{
    auto module = CompileComputeShader(context, source, name);
    if (!module) return VK_NULL_HANDLE;
    const auto pipeline = CreateSizedComputePipeline(context.GetDevice(), layout, module, values);
    vkDestroyShaderModule(context.GetDevice(), module, nullptr);
    return pipeline;
}

void CopyLCD(VkCommandBuffer command, VkDescriptorBufferInfo source, VkBuffer output, u32 screen);

const char* ResultName(VkResult result) noexcept;

}

#endif // VULKANSUPPORT_H
