// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanWindowHistory.h"
#include "ScreenTemporalFilter.h"
#include "Platform.h"
#include <algorithm>
namespace melonDS::Vulkan {
namespace {
constexpr const char* CopySource=R"(
#version 450
layout(local_size_x=128)in;
layout(set=0,binding=0,std430)readonly buffer Input{uint pixels[];} inputData;
layout(set=0,binding=1,std430)writeonly buffer History{uint pixels[];} historyData;
layout(push_constant)uniform Parameters{uint width,height,first,stride,offset;} p;
void main(){uint i=gl_GlobalInvocationID.x+gl_GlobalInvocationID.y*gl_NumWorkGroups.x*128u;if(i>=p.width*p.height)return;
    historyData.pixels[p.offset+i]=inputData.pixels[p.first+(i/p.width)*p.stride+i%p.width];}
)";
struct Parameters{u32 Width,Height,First,Stride,Offset;};
}
WindowHistory::~WindowHistory()
{
    for(auto& s:Sources)DestroyBuffer(Ctx.GetDevice(),s.Pixels);
    if(Pipeline)vkDestroyPipeline(Ctx.GetDevice(),Pipeline,nullptr);
    if(Layout)vkDestroyPipelineLayout(Ctx.GetDevice(),Layout,nullptr);
}
bool WindowHistory::Init()
{
    if(Pipeline)return true;
    if(!Layout)
    {
        VkPhysicalDeviceProperties properties;vkGetPhysicalDeviceProperties(Ctx.GetPhysicalDevice(),&properties);
        MaxBytes=properties.limits.maxStorageBufferRange;
        MaxGroupsX=properties.limits.maxComputeWorkGroupCount[0];
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Parameters)};
        const VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SourceLayout,1,&push};
        if(vkCreatePipelineLayout(Ctx.GetDevice(),&info,nullptr,&Layout)!=VK_SUCCESS)return false;
    }
    Pipeline=CreateComputePipeline(Ctx,Layout,CopySource,"Window source history copy");
    return Pipeline!=VK_NULL_HANDLE;
}
bool WindowHistory::Prepare(u32 index,u32 width,u32 height,u32 first,u32 stride,u32 mode,u32 frame)
{
    if(index>=Sources.size()||mode>2)return false;
    auto& s=Sources[index];s.Prepared=true;s.First=first;s.Stride=stride;s.Frame=frame;
    if(!mode){s.Mode=0;s.Valid=false;s.Stored=0;return true;}
    const u32 slots=ScreenEffects::TemporalHistorySlots(mode);
    const u64 bytes=u64(width)*height*slots*4;
    if(!bytes||!Init()||bytes>MaxBytes)return false;
    if(s.Width!=width||s.Height!=height||s.Slots!=slots||s.Mode!=mode)
    {
        s.Valid=false;s.Stored=0;s.Slot=slots-1;
        if(bytes!=s.Pixels.Size)
        {
            DestroyBuffer(Ctx.GetDevice(),s.Pixels);
            if(!CreateDeviceBuffer(Ctx,s.Pixels,bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
        }
    }
    s.Width=width;s.Height=height;s.Slots=slots;s.Mode=mode;
    return true;
}
VkDescriptorBufferInfo WindowHistory::BufferInfo(u32 index,const VkDescriptorBufferInfo& fallback)const
{
    const auto& s=Sources[index];return s.Mode?VkDescriptorBufferInfo{s.Pixels.Handle,0,s.Pixels.Size}:fallback;
}
void WindowHistory::Record(VkCommandBuffer command,const std::vector<VkDescriptorSet>& sets)
{
    bool copied=false;
    for(u32 i=0;i<Sources.size();++i)
    {
        auto& s=Sources[i];if(!s.Prepared||!s.Mode||(s.Valid&&s.Frame==s.LastFrame))continue;
        if(ScreenEffects::TemporalFrameDiscontinuity(s.Valid,s.LastFrame,s.Frame))
        {s.Valid=false;s.Stored=0;s.Slot=s.Slots-1;}
        if(!copied)
        {
            const VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
                VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_HOST_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
            vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|
                VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&reuse,0,nullptr,0,nullptr);
            vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);copied=true;
        }
        const u32 slot=(s.Slot+1)%s.Slots;
        const Parameters push{s.Width,s.Height,s.First,s.Stride,slot*s.Width*s.Height};
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&sets[i],0,nullptr);
        vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(push),&push);
        const u32 groups=(s.Width*s.Height+127)/128,groupsX=std::min(groups,MaxGroupsX);
        vkCmdDispatch(command,groupsX,(groups+groupsX-1)/groupsX,1);
        s.Slot=slot;s.Stored=std::min(s.Stored+1,s.Slots);s.LastFrame=s.Frame;s.Valid=true;
        if(!LoggedReady&&s.Stored==s.Slots)
        {
            LoggedReady=true;
            Platform::Log(Platform::LogLevel::Info,"Vulkan window: GPU source temporal history ready (mode=%u, %ux%u)\n",s.Mode,s.Width,s.Height);
        }
    }
}
WindowHistorySampling WindowHistory::Sampling(u32 index)const
{
    const auto& s=Sources[index];WindowHistorySampling result;
    if(!s.Mode||s.Stored<s.Slots||!s.Valid)return result;
    result.Mode=s.Mode;
    for(u32 i=0;i<4;++i)result.Offsets[i]=((s.Slot+s.Slots-i-1)%s.Slots)*s.Width*s.Height;
    return result;
}
}
