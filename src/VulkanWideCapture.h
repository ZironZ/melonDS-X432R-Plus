// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D_Vulkan.h"
#include "WideCaptureHistory.h"
#include "WideCaptureLayout.h"
#include "WideScenePlan.h"
namespace melonDS
{
struct VulkanWideCaptureSource
{
    VkDescriptorBufferInfo Pixels{};
    u32 Scale=1;
    VkDescriptorBufferInfo Policies{};
    u32 OverlapX=0,OverlapY=0,Slots=WideCaptureHistory::Slots;
};
// A bounded auxiliary GPU atlas. Captures never change guest VRAM or replace
// native center products. Queue/barrier ownership stays backend-specific.
class VulkanWideCapture
{
public:
    VulkanWideCapture(const Vulkan::Context& context,WideCaptureStorage storage):Context(context),Storage(storage){}
    ~VulkanWideCapture();
    bool Init();
    bool Store(WideCaptureHistory::Token token,const WideFramePlan& plan,
        const std::optional<VulkanRenderer3D::ExpandedRasterImage>& raster,WideCaptureHistory::Token sourceB={});
    bool CanUseFeedback(WideCaptureHistory::Token source)const;
    u64 GetPlanUploadCount()const{return PlanUploadCount;}
    bool Wait();
    VulkanWideCaptureSource GetSource()const{return {{Atlas.Handle,0,Atlas.Size},Storage.Scale,{PlanDevice.Handle,0,PlanDevice.Size},Storage.OverlapX,Storage.OverlapY,AllocatedSlots};}
    bool ReadSlot(u32 slot,std::vector<u32>& rgba);
    const WideCaptureStorage& GetStorage()const{return Storage;}
    u32 GetSlotCount()const{return AllocatedSlots;}
private:
    const Vulkan::Context& Context;
    const WideCaptureStorage Storage;
    Vulkan::Buffer Atlas,PlanUpload,PlanDevice;
    VkSampler Sampler=VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pipeline=VK_NULL_HANDLE;
    std::array<VkPipeline,2> FeedbackPipelines{};
    std::array<u64,WideCaptureHistory::Slots> StoredSerial{};
    std::array<bool,WideCaptureHistory::Slots> FeedbackCompatible{};
    // Visibility/repair provenance only. Capture-time colour policies remain
    // in Current/Captured[0..1]; unused engine-B entries carry these GPU proofs.
    std::array<std::array<std::array<u32,2>,448>,WideCaptureHistory::Slots> BorderPolicies{};
    u64 PlanUploadCount=0;
    u32 AllocatedSlots=0;
    VkCommandBuffer Command=VK_NULL_HANDLE;
    VkFence Fence=VK_NULL_HANDLE;
    bool Pending=false;
};
}
