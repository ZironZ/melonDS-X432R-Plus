// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "GPU3D_Vulkan.h"

namespace melonDS
{
// Mirrors GL's three RGBA8 resolve products. Native guest rendering is separate.
struct VulkanNative3DProducts
{
    u32 Visual, Semantics, Compositor;
};

class VulkanNative3DResolve
{
public:
    struct Settings
    {
        RendererSettings::FinalUpscale3DDownsampleFilter Filter = RendererSettings::FinalUpscale3DDownsampleFilter::Area;
        u32 CoverageAware = 1, Representative = 0, Split = 1;
        // Native Stack's completed-screen comparison samples the native cell
        // center, independently of the presentation downsample preference.
        u32 NativeCenter = 0;
        bool operator==(const Settings& other) const
        { return Filter == other.Filter && CoverageAware == other.CoverageAware &&
            Representative == other.Representative && Split == other.Split && NativeCenter == other.NativeCenter; }
    };
    explicit VulkanNative3DResolve(const Vulkan::Context& context) : Context(context) {}
    ~VulkanNative3DResolve();
    VulkanNative3DResolve(const VulkanNative3DResolve&) = delete;
    VulkanNative3DResolve& operator=(const VulkanNative3DResolve&) = delete;
    bool Init();
    // Caller must complete prior descriptor/output users before changing source,
    // reusing these products, or destroying this owner.
    bool SetSource(const VulkanRenderer3D::RasterImage& source);
    // Explicit native-center view of a larger raster. Margin rendering and
    // presentation stay with their owners; filter taps clamp to this view.
    bool SetSource(const VulkanRenderer3D::RasterImage& source,VkRect2D nativeCenter);
    void Record(VkCommandBuffer command, const Settings& settings);
    // Reuse only this owner's unchanged three-plane product. The recorded
    // command must be submitted on Context's queue before subsequent users;
    // invalidate on abandoned/failed submissions. Unversioned sources never hit.
    bool RecordIfChanged(VkCommandBuffer command, const Settings& settings);
    void Invalidate() { ResolvedRevision = 0; }
    struct Stats { u64 Resolved = 0, Reused = 0; };
    Stats GetStats() const { return Counters; }
    VkDescriptorBufferInfo GetInfo() const { return {Output.Handle, 0, Output.Size}; }
private:
    const Vulkan::Context& Context;
    Vulkan::Buffer Output;
    VkSampler Sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkDescriptorSet Set = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkRect2D SourceView {};
    VulkanRenderer3D::RasterImage Source {};
    VkRect2D ResolvedView {};
    VkImageView ResolvedSource = VK_NULL_HANDLE;
    u64 ResolvedRevision = 0;
    Settings ResolvedSettings;
    Stats Counters;
};
}
