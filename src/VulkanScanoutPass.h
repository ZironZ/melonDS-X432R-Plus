// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <vector>
#include "VulkanSupport.h"

namespace melonDS
{

enum class VulkanScanoutProgram;

// The two passes and every replacement use the same immutable sampler and
// layout. Only the shader variant changes. No frame data lives in this cache.
class VulkanScanoutPipelines
{
public:
    explicit VulkanScanoutPipelines(const Vulkan::Context& context) : Context(context) {}
    ~VulkanScanoutPipelines();
    VulkanScanoutPipelines(const VulkanScanoutPipelines&) = delete;
    VulkanScanoutPipelines& operator=(const VulkanScanoutPipelines&) = delete;
    bool Init();

    struct Variant
    {
        VulkanScanoutProgram Program;
        bool SeparateLCD = false;
        bool Supersample = false;
        bool operator==(const Variant& other) const
        {
            return Program == other.Program && SeparateLCD == other.SeparateLCD && Supersample == other.Supersample;
        }
    };

private:
    friend class VulkanScanoutPass;
    friend struct VulkanScanoutProbe;
    VkPipeline Get(Variant variant);
    const Vulkan::Context& Context;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
    VkSampler Sampler = VK_NULL_HANDLE;
    bool OrdinaryBinding = false;
    std::vector<std::pair<Variant, VkPipeline>> Programs;
};

class VulkanScanoutPass
{
public:
    explicit VulkanScanoutPass(VulkanScanoutPipelines& pipelines)
        : Pipelines(pipelines), Context(pipelines.Context) {}
    ~VulkanScanoutPass();
    VulkanScanoutPass(const VulkanScanoutPass&) = delete;
    VulkanScanoutPass& operator=(const VulkanScanoutPass&) = delete;

    bool Init(VulkanScanoutPipelines::Variant variant, size_t captureBytes, size_t deviceOutputBytes);
    bool SetScanoutPipeline(VulkanScanoutPipelines::Variant variant);
    void* CaptureInputs() { return Upload.Mapped; }
    struct CaptureTransfers
    {
        const VkBufferCopy* Upload;
        u32 UploadCount;
        const VkBufferCopy* Retained;
        u32 RetainedCount;
        u32 ScanoutRows = 0;
        u32 ScanoutPhases = 1;
        VkBuffer RetainedSource = VK_NULL_HANDLE;
        const VkBufferCopy* VisualFeedback = nullptr;
        u32 VisualFeedbackCount = 0;
        VkDescriptorBufferInfo ScanoutSource {};
        VkDescriptorBufferInfo ScanoutBackground {};
        VkDescriptorBufferInfo OrdinarySprites {};
        u32 OrdinaryPlanes = 0;
        VkImageView ScanoutLCDRaster = VK_NULL_HANDLE;
        std::function<void(VkCommandBuffer)> PrepareScanoutSource;
        std::function<void(VkCommandBuffer,VkBuffer)> CopySavedRows;
        VkBuffer ReadbackTarget = VK_NULL_HANDLE;
        VkBufferCopy ReadbackRegion {};
    };
    bool Submit(VkImageView raster, const CaptureTransfers& capture);
    VkDescriptorBufferInfo GetOutput() const { return {Output.Handle,0,Output.Size}; }
    VkDescriptorBufferInfo GetDeviceInputs() const { return {DeviceInput.Handle,0,DeviceInput.Size}; }
    const Vulkan::Buffer& OutputBuffer() const { return Output; }
    bool Wait();

private:
    friend struct VulkanScanoutProbe;
    VulkanScanoutPipelines& Pipelines;
    const Vulkan::Context& Context;
    Vulkan::Buffer Upload;
    Vulkan::Buffer DeviceInput;
    Vulkan::Buffer Output;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkDescriptorSet Set = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkImage EmptyRaster = VK_NULL_HANDLE;
    VkDeviceMemory EmptyRasterMemory = VK_NULL_HANDLE;
    VkImageView EmptyRasterView = VK_NULL_HANDLE;
    VkCommandBuffer Command = VK_NULL_HANDLE;
    VkFence Fence = VK_NULL_HANDLE;
    bool EmptyRasterReady = false;
    bool Pending = false;
};

}
