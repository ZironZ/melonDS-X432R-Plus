// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanScanoutPass.h"
#include "VulkanScanoutShader.h"

namespace melonDS
{
VulkanScanoutPass::~VulkanScanoutPass()
{
    const auto device = Context.GetDevice();
    if (Pending)
        vkDeviceWaitIdle(device);
    if (Command) vkFreeCommandBuffers(device, Context.GetCommandPool(), 1, &Command);
    if (Fence) vkDestroyFence(device, Fence, nullptr);
    if (Pool) vkDestroyDescriptorPool(device, Pool, nullptr);
    if (EmptyRasterView) vkDestroyImageView(device, EmptyRasterView, nullptr);
    if (EmptyRaster) vkDestroyImage(device, EmptyRaster, nullptr);
    if (EmptyRasterMemory) vkFreeMemory(device, EmptyRasterMemory, nullptr);
    Vulkan::DestroyBuffer(device, Output);
    Vulkan::DestroyBuffer(device, Upload);
    Vulkan::DestroyBuffer(device, DeviceInput);
}

VulkanScanoutPipelines::~VulkanScanoutPipelines()
{
    const auto device = Context.GetDevice();
    for (const auto& entry : Programs)
        vkDestroyPipeline(device, entry.second, nullptr);
    if (PipelineLayout) vkDestroyPipelineLayout(device, PipelineLayout, nullptr);
    if (SetLayout) vkDestroyDescriptorSetLayout(device, SetLayout, nullptr);
    if (Sampler) vkDestroySampler(device, Sampler, nullptr);
}

bool VulkanScanoutPipelines::Init()
{
    const auto device = Context.GetDevice();
    {
        // The extra binding is used only by cached Hybrid artwork. Basic
        // scanout must still run on devices with the four-buffer minimum.
        VkPhysicalDeviceProperties properties {};
        vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(), &properties);
        OrdinaryBinding = properties.limits.maxPerStageDescriptorStorageBuffers >= 5 &&
                          properties.limits.maxDescriptorSetStorageBuffers >= 5;
    }
    VkSamplerCreateInfo samplerInfo {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device, &samplerInfo, nullptr, &Sampler) != VK_SUCCESS)
        return false;

    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &Sampler},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &Sampler},
        {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo setInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 6 + OrdinaryBinding;
    setInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &SetLayout) != VK_SUCCESS)
        return false;
    VkPipelineLayoutCreateInfo layoutInfo {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &SetLayout;
    const VkPushConstantRange rasterAvailable {VK_SHADER_STAGE_COMPUTE_BIT, 0, 3*sizeof(u32)};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &rasterAvailable;
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &PipelineLayout) != VK_SUCCESS)
        return false;

    return true;
}

VkPipeline VulkanScanoutPipelines::Get(Variant variant)
{
    for (const auto& [key, pipeline] : Programs)
        if (key == variant) return pipeline;

    const char* name = variant.Program == VulkanScanoutProgram::Native ? "ScanoutNative" :
        variant.Program == VulkanScanoutProgram::CachedArtworkNoText ? "ScanoutArtworkNoText" :
        variant.Program == VulkanScanoutProgram::CachedArtwork ? "ScanoutEnhancedArtwork" :
        variant.Program == VulkanScanoutProgram::Spline36 ? "ScanoutEnhancedSpline36" : "ScanoutEnhanced";
    const auto shader = ScanoutShader(variant.Program, variant.SeparateLCD, variant.Supersample);
    const auto pipeline = Vulkan::CreateComputePipeline(Context, PipelineLayout, shader, name);
    if (!pipeline && variant.Program == VulkanScanoutProgram::CachedArtworkNoText)
    {
        // The full pipeline accepts the same inputs. Keep a single owner in Programs.
        variant.Program = VulkanScanoutProgram::CachedArtwork;
        return Get(variant);
    }
    if (pipeline) Programs.emplace_back(variant, pipeline);
    return pipeline;
}

bool VulkanScanoutPass::Init(VulkanScanoutPipelines::Variant variant, size_t captureBytes, size_t deviceOutputBytes)
{
    constexpr auto storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const auto device = Context.GetDevice();
    if (!Vulkan::CreateHostBuffer(Context, Upload, captureBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ||
        !Vulkan::CreateDeviceBuffer(Context, DeviceInput, captureBytes, storage | VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
        !Vulkan::CreateDeviceBuffer(Context, Output, deviceOutputBytes,
                                    storage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        return false;

    Pipeline = Pipelines.Get(variant);
    if (!Pipeline)
        return false;

    {
        // Keep a valid descriptor for rows without a raster. The shader
        // bypasses the sampler and never reads the placeholder's pixels.
        VkImageCreateInfo image {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = VK_FORMAT_R32_UINT;
        image.extent = {1, 1, 1};
        image.mipLevels = image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (vkCreateImage(device, &image, nullptr, &EmptyRaster) != VK_SUCCESS) return false;
        VkMemoryRequirements requirements;
        vkGetImageMemoryRequirements(device, EmptyRaster, &requirements);
        u32 memoryType;
        if (!Context.FindMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memoryType)) return false;
        const VkMemoryAllocateInfo allocation {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, requirements.size, memoryType};
        if (vkAllocateMemory(device, &allocation, nullptr, &EmptyRasterMemory) != VK_SUCCESS ||
            vkBindImageMemory(device, EmptyRaster, EmptyRasterMemory, 0) != VK_SUCCESS)
            return false;
        const VkImageViewCreateInfo view {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0,
            EmptyRaster, VK_IMAGE_VIEW_TYPE_2D, image.format, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (vkCreateImageView(device, &view, nullptr, &EmptyRasterView) != VK_SUCCESS) return false;
    }

    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4u + Pipelines.OrdinaryBinding},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2u},
    };
    VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &Pool) != VK_SUCCESS)
        return false;
    const VkDescriptorSetAllocateInfo setAlloc {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, Pool, 1, &Pipelines.SetLayout};
    if (vkAllocateDescriptorSets(device, &setAlloc, &Set) != VK_SUCCESS)
        return false;

    const VkDescriptorBufferInfo buffers[] = {
        {DeviceInput.Handle, 0, DeviceInput.Size},
        {Output.Handle, 0, Output.Size},
    };
    VkWriteDescriptorSet writes[2] {};
    for (u32 binding = 0; binding < 2; ++binding)
        writes[binding] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Set, binding, 0, 1,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffers[binding], nullptr};
    vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    const VkCommandBufferAllocateInfo alloc {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr,
        Context.GetCommandPool(), VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    if (vkAllocateCommandBuffers(device, &alloc, &Command) != VK_SUCCESS)
        return false;
    const VkFenceCreateInfo fenceInfo {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return vkCreateFence(device, &fenceInfo, nullptr, &Fence) == VK_SUCCESS;
}

bool VulkanScanoutPass::SetScanoutPipeline(VulkanScanoutPipelines::Variant variant)
{
    if (!Wait()) return false;
    const auto replacement = Pipelines.Get(variant);
    if (!replacement) return false;
    Pipeline = replacement;
    return true;
}

bool VulkanScanoutPass::Submit(VkImageView raster, const CaptureTransfers& capture)
{
    const auto device = Context.GetDevice();
    if (!capture.UploadCount || !capture.ScanoutRows || Pending || vkResetCommandBuffer(Command, 0) != VK_SUCCESS)
        return false;
    const VkImageView rasterView = raster ? raster : EmptyRasterView;
    if (!rasterView) return false;
    const VkDescriptorImageInfo image {VK_NULL_HANDLE, rasterView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Set, 2, 0, 1,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image, nullptr, nullptr};
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    {
        const VkDescriptorImageInfo lcd {VK_NULL_HANDLE, capture.ScanoutLCDRaster ?
            capture.ScanoutLCDRaster : rasterView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorBufferInfo unused {DeviceInput.Handle, 0, DeviceInput.Size};
        const VkDescriptorBufferInfo sources[] {
            capture.ScanoutSource.buffer ? capture.ScanoutSource : unused,
            capture.ScanoutBackground.buffer ? capture.ScanoutBackground : unused,
            capture.OrdinarySprites.buffer ? capture.OrdinarySprites : unused,
        };
        const VkWriteDescriptorSet bindings[] {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Set, 3, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &sources[0], nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Set, 4, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &sources[1], nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Set, 5, 0, 1,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &lcd, nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Set, 6, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &sources[2], nullptr},
        };
        vkUpdateDescriptorSets(device, 3 + Pipelines.OrdinaryBinding, bindings, 0, nullptr);
    }

    const VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    if (vkBeginCommandBuffer(Command, &begin) != VK_SUCCESS)
        return false;
    if (!raster && !EmptyRasterReady)
    {
        const VkImageMemoryBarrier ready {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, EmptyRaster, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(Command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &ready);
    }
    const VkMemoryBarrier reuse {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(Command, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &reuse, 0, nullptr, 0, nullptr);
    vkCmdCopyBuffer(Command, Upload.Handle, DeviceInput.Handle, capture.UploadCount, capture.Upload);
    if (capture.RetainedCount)
    {
        // Scanout patches staged VRAM rows with their older device-owned values.
        const VkMemoryBarrier staged {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(Command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &staged, 0, nullptr, 0, nullptr);
        vkCmdCopyBuffer(Command, capture.RetainedSource ? capture.RetainedSource : Output.Handle,
                        DeviceInput.Handle, capture.RetainedCount, capture.Retained);
    }
    if (capture.CopySavedRows) capture.CopySavedRows(Command,DeviceInput.Handle);
    if (capture.VisualFeedbackCount)
        vkCmdCopyBuffer(Command, Output.Handle, DeviceInput.Handle, capture.VisualFeedbackCount, capture.VisualFeedback);
    const VkMemoryBarrier operandsReady {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(Command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &operandsReady, 0, nullptr, 0, nullptr);
    if (capture.PrepareScanoutSource) capture.PrepareScanoutSource(Command);
    vkCmdBindPipeline(Command, VK_PIPELINE_BIND_POINT_COMPUTE, Pipeline);
    {
        const u32 available[] {raster!=VK_NULL_HANDLE,capture.ScanoutLCDRaster!=VK_NULL_HANDLE,
                               capture.OrdinaryPlanes};
        vkCmdPushConstants(Command, Pipelines.PipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(available), available);
    }
    vkCmdBindDescriptorSets(Command, VK_PIPELINE_BIND_POINT_COMPUTE, Pipelines.PipelineLayout, 0, 1, &Set, 0, nullptr);
    vkCmdDispatch(Command, capture.ScanoutPhases, capture.ScanoutRows, 1);

    const VkMemoryBarrier toCopy {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_SHADER_WRITE_BIT, VkAccessFlags(VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT)};
    vkCmdPipelineBarrier(Command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &toCopy, 0, nullptr, 0, nullptr);
    if (capture.ReadbackTarget)
    {
        vkCmdCopyBuffer(Command, Output.Handle, capture.ReadbackTarget, 1, &capture.ReadbackRegion);
        const VkMemoryBarrier toHost {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(Command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &toHost, 0, nullptr, 0, nullptr);
    }
    if (vkEndCommandBuffer(Command) != VK_SUCCESS || vkResetFences(device, 1, &Fence) != VK_SUCCESS)
        return false;
    VkSubmitInfo submit {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &Command;
    Pending = vkQueueSubmit(Context.GetQueue(), 1, &submit, Fence) == VK_SUCCESS;
    if (Pending && !raster) EmptyRasterReady = true;
    return Pending;
}

bool VulkanScanoutPass::Wait()
{
    if (Pending && vkWaitForFences(Context.GetDevice(), 1, &Fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
        return false;
    Pending = false;
    return true;
}

}
