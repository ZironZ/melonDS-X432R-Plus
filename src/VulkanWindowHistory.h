// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanSupport.h"
#include <array>
#include <vector>
namespace melonDS::Vulkan {
struct WindowHistorySampling
{
    std::array<u32,4> Offsets{};
    u32 Mode=0;
};
// Source-space history, independent of screen layout, emulation and WSI.
// The caller retires previous GPU use before Prepare/destruction. Cursor state
// advances only when Record is called, so skipped image acquisition is harmless.
class WindowHistory
{
public:
    WindowHistory(Context& context,VkDescriptorSetLayout sources):Ctx(context),SourceLayout(sources){}
    ~WindowHistory();
    void Begin(){for(auto& s:Sources)s.Prepared=false;}
    bool Prepare(u32 index,u32 width,u32 height,u32 first,u32 stride,u32 mode,u32 frame);
    VkDescriptorBufferInfo BufferInfo(u32 index,const VkDescriptorBufferInfo& fallback)const;
    void Record(VkCommandBuffer command,const std::vector<VkDescriptorSet>& sets);
    WindowHistorySampling Sampling(u32 index)const;
private:
    struct Source
    {
        Buffer Pixels;
        u32 Width=0,Height=0,First=0,Stride=0,Mode=0,Frame=0,LastFrame=0;
        u32 Slot=0,Stored=0,Slots=0;
        bool Prepared=false,Valid=false;
    };
    bool Init();
    Context& Ctx;
    VkDescriptorSetLayout SourceLayout;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pipeline=VK_NULL_HANDLE;
    VkDeviceSize MaxBytes=0;
    u32 MaxGroupsX=1;
    bool LoggedReady=false;
    std::array<Source,32> Sources;
};
}
