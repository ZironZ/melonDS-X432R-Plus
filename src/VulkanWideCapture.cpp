// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanWideCapture.h"
#include "WideWindowPolicy.h"
#include "VulkanWideShaderPrograms.h"
#include <cstring>
namespace melonDS
{
VulkanWideCapture::~VulkanWideCapture()
{
    Wait();const auto device=Context.GetDevice();
    if(Fence)vkDestroyFence(device,Fence,nullptr);
    if(Command)vkFreeCommandBuffers(device,Context.GetCommandPool(),1,&Command);
    if(Pipeline)vkDestroyPipeline(device,Pipeline,nullptr);
    for(auto pipeline:FeedbackPipelines)if(pipeline)vkDestroyPipeline(device,pipeline,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    if(Sampler)vkDestroySampler(device,Sampler,nullptr);
    for(auto* buffer:{&Atlas,&PlanUpload,&PlanDevice})Vulkan::DestroyBuffer(device,*buffer);
}
bool VulkanWideCapture::Init()
{
    if(Storage.OverlapX>2||Storage.OverlapY>2||(Storage.Width==256&&Storage.OverlapX)||
        (Storage.Height==192&&Storage.OverlapY))return false;
    if(Storage.Scale<1||Storage.Scale>RendererSettings::MaxVulkanRasterScale||Storage.Width<256||Storage.Height<192||
        Storage.Width>768||Storage.Height>768||Storage.Width%2||Storage.Height%2||!Storage.Pixels())return false;
    const auto device=Context.GetDevice();
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    AllocatedSlots=Storage.SlotCapacity(properties.limits.maxStorageBufferRange,WideCaptureHistory::Slots);
    // Extra RAM-retention headroom must not reject a canvas that fitted the
    // previous nine-slot atlas. Reduced capacity uses the same bounded fallback.
    if(AllocatedSlots<WideCaptureHistory::BaseSlots)return false;
    const auto allocate=[&](){return Vulkan::CreateDeviceBuffer(Context,Atlas,VkDeviceSize(Storage.Pixels())*AllocatedSlots*4,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);};
    if(!allocate())
    {
        if(AllocatedSlots==WideCaptureHistory::BaseSlots)return false;
        Vulkan::DestroyBuffer(device,Atlas);AllocatedSlots=WideCaptureHistory::BaseSlots;
        if(!allocate())return false;
    }
    if(!Vulkan::CreateHostBuffer(Context,PlanUpload,sizeof(WideFramePlan),VK_BUFFER_USAGE_TRANSFER_SRC_BIT)||
       !Vulkan::CreateDeviceBuffer(Context,PlanDevice,sizeof(WideFramePlan)*WideCaptureHistory::Slots,VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.addressModeU=sampler.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if(vkCreateSampler(device,&sampler,nullptr,&Sampler)!=VK_SUCCESS)return false;
    const VkDescriptorSetLayoutBinding bindings[]{
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {2,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,&Sampler}};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,11*sizeof(u32)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1}};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,2,sizes};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,Context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if(vkAllocateCommandBuffers(device,&ci,&Command)!=VK_SUCCESS||vkCreateFence(device,&fi,nullptr,&Fence)!=VK_SUCCESS)return false;
    Pipeline=Vulkan::CreateComputePipeline(Context,Layout,VulkanShaders::WideCapture(true,false),"WideCaptureSourceA");
    return Pipeline!=VK_NULL_HANDLE;
}
bool VulkanWideCapture::Wait()
{
    if(!Pending)return true;
    if(vkWaitForFences(Context.GetDevice(),1,&Fence,VK_TRUE,UINT64_MAX)!=VK_SUCCESS)return false;
    Pending=false;return true;
}
bool VulkanWideCapture::CanUseFeedback(WideCaptureHistory::Token source)const
{
    return source&&source.Slot<AllocatedSlots&&StoredSerial[source.Slot]==source.Serial&&FeedbackCompatible[source.Slot];
}
bool VulkanWideCapture::Store(WideCaptureHistory::Token token,const WideFramePlan& plan,
    const std::optional<VulkanRenderer3D::ExpandedRasterImage>& raster,WideCaptureHistory::Token sourceB)
{
    const u32 mode=(token.Control>>29)&3;
    const bool usesA=!token.Feedback||(mode!=1&&(token.Control&31));
    if(!token||token.Slot>=AllocatedSlots||(token.Feedback&&(!CanUseFeedback(sourceB)||sourceB.Slot==token.Slot))||
        (usesA&&(!raster||raster->View.width!=Storage.Width*Storage.Scale||raster->View.height!=Storage.Height*Storage.Scale||
        !raster->Storage.View||raster->Storage.Extent.width<raster->View.width||
        raster->Storage.Extent.height<raster->View.height))||!Wait())return false;
    VkPipeline pipeline=Pipeline;
    if(token.Feedback)
    {
        auto& feedback=FeedbackPipelines[usesA?1:0];
        if(!feedback)
        {
            feedback=Vulkan::CreateComputePipeline(Context,Layout,VulkanShaders::WideCapture(usesA,true),"WideCaptureFeedback");
        }
        if(!feedback)return false;pipeline=feedback;
    }
    const bool overlap=Storage.OverlapX||Storage.OverlapY;
    const bool uploadPlan=usesA||overlap;
    std::array<std::array<u32,2>,448> borders{};
    if(uploadPlan)
    {
        auto& uploaded=*static_cast<WideFramePlan*>(PlanUpload.Mapped);
        uploaded=usesA?plan:WideFramePlan{};
        if(overlap)for(u32 edge=0;edge<448;++edge)for(u32 side=0;side<2;++side)
        {
            const u32 a=(token.Control&(1u<<24))?WideEdgeVisible:plan.Edges[edge].Current[side];
            const u32 b=sourceB?BorderPolicies[sourceB.Slot][edge][side]:0;
            const u32 visible=token.Feedback||Storage.Height>192?WideEdgeVisible:(a&3u);
            borders[edge][side]=visible|WideCaptureRepairBits(mode,token.Control&31,(token.Control>>8)&31,a,b);
            uploaded.Edges[edge].Current[side+2]=borders[edge][side];
        }
    }
    const VkDescriptorBufferInfo buffers[]{{Atlas.Handle,0,Atlas.Size},{PlanDevice.Handle,0,PlanDevice.Size}};
    const VkDescriptorImageInfo image{VK_NULL_HANDLE,usesA?raster->Storage.View:VK_NULL_HANDLE,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkWriteDescriptorSet writes[]{
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,0,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[0],nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,1,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[1],nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,2,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&image,nullptr,nullptr}};
    vkUpdateDescriptorSets(Context.GetDevice(),usesA?3:2,writes,0,nullptr);
    if(vkResetCommandBuffer(Command,0)!=VK_SUCCESS)return false;
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if(vkBeginCommandBuffer(Command,&begin)!=VK_SUCCESS)return false;
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_TRANSFER_WRITE_BIT};
    if(uploadPlan)
    {
        vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
        const VkBufferCopy copy{0,token.Slot*sizeof(plan),sizeof(plan)};vkCmdCopyBuffer(Command,PlanUpload.Handle,PlanDevice.Handle,1,&copy);
    }
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    const u32 parameters[]{token.Slot,token.Control,sourceB.Slot,
        Storage.Height==192&&!sourceB.Feedback&&!(sourceB.Control&(1u<<24)),
        Storage.Width,Storage.Height,Storage.Scale,Storage.StoredWidth(),Storage.StoredHeight(),Storage.OverlapX,Storage.OverlapY};
    vkCmdBindPipeline(Command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    vkCmdBindDescriptorSets(Command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(Command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(parameters),parameters);
    vkCmdDispatch(Command,(Storage.StoredWidth()+7)/8,(Storage.StoredHeight()+7)/8,1);
    barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,1,&barrier,0,nullptr,0,nullptr);
    if(vkEndCommandBuffer(Command)!=VK_SUCCESS||vkResetFences(Context.GetDevice(),1,&Fence)!=VK_SUCCESS)return false;
    const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&Command};
    if(vkQueueSubmit(Context.GetQueue(),1,&submit,Fence)!=VK_SUCCESS)return false;
    StoredSerial[token.Slot]=token.Serial;
    if(overlap)BorderPolicies[token.Slot]=borders;
    bool compatible=true;
    if(Storage.Height==192&&!token.Feedback&&!(token.Control&(1u<<24)))
        for(u32 y=0;y<192;++y)for(u32 side=0;side<2;++side)
            compatible=compatible&&plan.Edges[y].Current[side]&&plan.Edges[y].Captured[side];
    FeedbackCompatible[token.Slot]=compatible;
    PlanUploadCount+=uploadPlan;
    Pending=true;return true;
}
bool VulkanWideCapture::ReadSlot(u32 slot,std::vector<u32>& rgba)
{
    if(slot>=AllocatedSlots||!Wait())return false;
    Vulkan::Buffer host;
    const VkDeviceSize bytes=VkDeviceSize(Storage.Pixels())*4;
    if(!Vulkan::CreateHostBuffer(Context,host,bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT))return false;
    const bool read=Vulkan::ReadbackBuffer(Context,Atlas,host,slot*bytes,bytes);
    if(read){const auto* pixels=static_cast<const u32*>(host.Mapped);rgba.assign(pixels,pixels+Storage.Pixels());}
    Vulkan::DestroyBuffer(Context.GetDevice(),host);return read;
}
}
