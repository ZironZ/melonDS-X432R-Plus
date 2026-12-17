// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D_Vulkan.h"
#include "WidePattern.h"
#include "WideScenePlan.h"
#include "VulkanWideCapture.h"
#include <optional>
#include <string>
namespace melonDS
{
// DS scene assembly belongs here, not in the generic window presenter. The
// center is an already completed image; only additional scenery uses policies.
// Caller completes window readers before destroying the owner. GPU producers,
// this component and its consumers submit on Context's queue.
class VulkanWidePresentation
{
public:
    VulkanWidePresentation(const Vulkan::Context& context,VkExtent2D view,u32 scale,u32 overlapX=0,u32 overlapY=0):Context(context),View(view),Scale(scale),OverlapX(overlapX),OverlapY(overlapY){}
    ~VulkanWidePresentation();
    bool Init();
    bool Render(u32 slot,const WideFramePlan& plan,const std::optional<VulkanRenderer3D::ExpandedRasterImage>& raster,
                VkDescriptorBufferInfo native,const void* top,const void* bottom,u32 targets,
                VulkanWideCaptureSource capture={}, const WidePatternRows* patterns=nullptr);
    bool Wait();
    VkDescriptorBufferInfo GetOutput(u32 slot)const;
    bool GetFramebuffers(u32 slot,void** top,void** bottom);
    u32 Width()const{return View.width*Scale;}
    u32 Height()const{return View.height*Scale;}
    u32 HorizontalOverlap()const{return OverlapX;}
    u32 VerticalOverlap()const{return OverlapY;}
    u64 GetNativeUploadCount()const{return NativeUploads;}
private:
    const Vulkan::Context& Context;
    const VkExtent2D View;
    const u32 Scale;
    const u32 OverlapX,OverlapY;
    VkDeviceSize ScreenBytes()const{return VkDeviceSize(Width())*Height()*sizeof(u32);}
    Vulkan::Buffer PlanUpload,PlanDevice,NativeUpload,NativeDevice;
    std::array<Vulkan::Buffer,2> Output{},Readback{};
    std::array<bool,2> Valid{},CPUValid{};
    VkSampler Sampler=VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    std::array<VkDescriptorSet,2> Sets{};
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pipeline=VK_NULL_HANDLE;
    VkPipeline NoRasterPipeline=VK_NULL_HANDLE;
    std::array<VkPipeline,2> CapturedPipelines{};
    VkCommandBuffer Command=VK_NULL_HANDLE;
    VkFence Fence=VK_NULL_HANDLE;
    bool Pending=false;
    u64 NativeUploads=0;
};
}
