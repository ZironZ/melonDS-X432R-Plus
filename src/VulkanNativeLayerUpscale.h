// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanSupport.h"
#include "VulkanNativeLayerModel.h"
#include <optional>
namespace melonDS {
// Packed RGBA8 native top/second colors and the existing GL drawing-class metadata.
// This is scene reconstruction, before backend-specific final composition.
struct VulkanNativeLayerPixel { u32 Top,Second,Meta; };
// RGBA8 intermediate colors, metadata and coverage, matching GL storage.
struct VulkanReconstructedLayerPixel { u32 Top,Second,Meta,Coverage; };
class VulkanNativeLayerUpscale {
public:
    VulkanNativeLayerUpscale(const Vulkan::Context& context,u32 width,u32 height,u32 scale,u32 layers=2,
        RendererSettings::GLScaleAlgorithm algorithm=RendererSettings::GLScaleAlgorithm::Spline36)
        :Context(context),Width(width),Height(height),Scale(scale),Layers(layers),Algorithm(algorithm){}
    ~VulkanNativeLayerUpscale();
    VulkanNativeLayerUpscale(const VulkanNativeLayerUpscale&)=delete;
    VulkanNativeLayerUpscale& operator=(const VulkanNativeLayerUpscale&)=delete;
    bool Init(VkDescriptorBufferInfo native, bool ordinaryScene = false);
    bool InitForeground(VkDescriptorBufferInfo source);
    // Caller serializes scratch reuse/destruction with its pending consumers.
    void Record(VkCommandBuffer command,bool legacy,bool foreground=false)const;
    void RecordForeground(VkCommandBuffer command, std::optional<u32> plane = {}) const;
    void RecordPlane(VkCommandBuffer command,u32 plane,bool legacy)const;
    VkDescriptorBufferInfo GetInfo()const{return {Output.Handle,0,Output.Size};}
    VkDescriptorBufferInfo GetForegroundInfo()const{return {Foreground.Handle,0,Foreground.Size};}
    RendererSettings::GLScaleAlgorithm GetAlgorithm()const{return Algorithm;}
    u32 GetLayerCount()const{return Layers;}
    static bool PreservesUniformBackdrop(RendererSettings::GLScaleAlgorithm algorithm);
private:
    void RecordRange(VkCommandBuffer command,bool legacy,u32 firstLayer,u32 count)const;
    const Vulkan::Context& Context;
    const u32 Width,Height,Scale,Layers;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    std::unique_ptr<VulkanNativeLayerModel> Model;
    std::unique_ptr<VulkanNativeReconstruction> ForegroundModel;
    Vulkan::Buffer Output, Foreground;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pipeline=VK_NULL_HANDLE;
};
}
