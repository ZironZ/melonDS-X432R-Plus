// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanNative3DResolve.h"
#include "VulkanShaderPrograms.h"

namespace melonDS
{
VulkanNative3DResolve::~VulkanNative3DResolve()
{
    const auto device = Context.GetDevice();
    if (Pipeline) vkDestroyPipeline(device, Pipeline, nullptr);
    if (Layout) vkDestroyPipelineLayout(device, Layout, nullptr);
    if (Pool) vkDestroyDescriptorPool(device, Pool, nullptr);
    if (SetLayout) vkDestroyDescriptorSetLayout(device, SetLayout, nullptr);
    if (Sampler) vkDestroySampler(device, Sampler, nullptr);
    Vulkan::DestroyBuffer(device, Output);
}

bool VulkanNative3DResolve::Init()
{
    static_assert(sizeof(Settings) == 20 && sizeof(VulkanNative3DProducts) == 12);
    const auto device = Context.GetDevice();
    if (!Vulkan::CreateDeviceBuffer(Context, Output, 256 * 192 * sizeof(VulkanNative3DProducts),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;
    VkSamplerCreateInfo sampler {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device, &sampler, nullptr, &Sampler) != VK_SUCCESS) return false;
    const VkDescriptorSetLayoutBinding bindings[] {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &Sampler},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    const VkDescriptorSetLayoutCreateInfo si {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, bindings};
    if (vkCreateDescriptorSetLayout(device, &si, nullptr, &SetLayout) != VK_SUCCESS) return false;
    const VkPushConstantRange constants {VK_SHADER_STAGE_COMPUTE_BIT, 0, 8*sizeof(u32)};
    const VkPipelineLayoutCreateInfo li {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &SetLayout, 1, &constants};
    if (vkCreatePipelineLayout(device, &li, nullptr, &Layout) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize sizes[] {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    const VkDescriptorPoolCreateInfo pi {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 2, sizes};
    if (vkCreateDescriptorPool(device, &pi, nullptr, &Pool) != VK_SUCCESS) return false;
    const VkDescriptorSetAllocateInfo ai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, Pool, 1, &SetLayout};
    if (vkAllocateDescriptorSets(device, &ai, &Set) != VK_SUCCESS) return false;
    const auto info = GetInfo();
    const VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Set, 1, 0, 1,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &info, nullptr};
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    Pipeline = Vulkan::CreateComputePipeline(Context, Layout,
        VulkanShaders::Native3DResolve(), "Native3DResolve");
    return Pipeline != VK_NULL_HANDLE;
}

bool VulkanNative3DResolve::SetSource(const VulkanRenderer3D::RasterImage& source)
{
    return SetSource(source,{{0,0},source.Extent});
}
bool VulkanNative3DResolve::SetSource(const VulkanRenderer3D::RasterImage& source,VkRect2D nativeCenter)
{
    const auto extent=nativeCenter.extent;
    if (!source.View || extent.width < 256 || extent.height < 192 ||
        extent.width % 256 || extent.height % 192 ||
        extent.width / 256 != extent.height / 192 || extent.width > 256 * RendererSettings::MaxVulkanRasterScale ||
        nativeCenter.offset.x<0 || nativeCenter.offset.y<0 ||
        u32(nativeCenter.offset.x)>source.Extent.width || u32(nativeCenter.offset.y)>source.Extent.height ||
        extent.width>source.Extent.width-u32(nativeCenter.offset.x) ||
        extent.height>source.Extent.height-u32(nativeCenter.offset.y)) return false;
    const VkDescriptorImageInfo image {VK_NULL_HANDLE, source.View, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Set, 0, 0, 1,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image, nullptr, nullptr};
    if (Source.View != source.View)
        vkUpdateDescriptorSets(Context.GetDevice(), 1, &write, 0, nullptr);
    Source = source;
    SourceView=nativeCenter;
    return true;
}

bool VulkanNative3DResolve::RecordIfChanged(VkCommandBuffer command, const Settings& settings)
{
    if (Source.Revision && Source.Revision == ResolvedRevision && Source.View == ResolvedSource &&
        SourceView.offset.x == ResolvedView.offset.x && SourceView.offset.y == ResolvedView.offset.y &&
        SourceView.extent.width == ResolvedView.extent.width && SourceView.extent.height == ResolvedView.extent.height &&
        settings == ResolvedSettings)
    {
        ++Counters.Reused;
        return false;
    }
    Record(command, settings);
    return true;
}

void VulkanNative3DResolve::Record(VkCommandBuffer command, const Settings& settings)
{
    const VkMemoryBarrier reuse {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &reuse, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, Pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, Layout, 0, 1, &Set, 0, nullptr);
    const u32 params[] {u32(settings.Filter)|(settings.NativeCenter?256u:0u), settings.CoverageAware, settings.Representative, settings.Split,
        u32(SourceView.offset.x),u32(SourceView.offset.y),SourceView.extent.width,SourceView.extent.height};
    vkCmdPushConstants(command, Layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), params);
    vkCmdDispatch(command, 32, 24, 1);
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &ready, 0, nullptr, 0, nullptr);
    ResolvedRevision = Source.Revision;
    ResolvedSource = Source.View;
    ResolvedView = SourceView;
    ResolvedSettings = settings;
    ++Counters.Resolved;
}
}
