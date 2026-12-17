// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanWidePresentation.h"
#include "VulkanWideShaderPrograms.h"
#include <cstring>
namespace melonDS
{
VulkanWidePresentation::~VulkanWidePresentation()
{
    Wait();const auto device=Context.GetDevice();
    if(Fence)vkDestroyFence(device,Fence,nullptr);
    if(Command)vkFreeCommandBuffers(device,Context.GetCommandPool(),1,&Command);
    if(Pipeline)vkDestroyPipeline(device,Pipeline,nullptr);
    if(NoRasterPipeline)vkDestroyPipeline(device,NoRasterPipeline,nullptr);
    for(auto pipeline:CapturedPipelines)if(pipeline)vkDestroyPipeline(device,pipeline,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    if(Sampler)vkDestroySampler(device,Sampler,nullptr);
    for(auto* buffer:{&PlanUpload,&PlanDevice,&NativeUpload,&NativeDevice,&Output[0],&Output[1],&Readback[0],&Readback[1]})
        Vulkan::DestroyBuffer(device,*buffer);
}
bool VulkanWidePresentation::Init()
{
    static_assert(sizeof(WideFramePlan)==20480);
    if(Scale<1||Scale>RendererSettings::MaxVulkanRasterScale||View.width<256||View.width>768||View.height<192||View.height>768||
        View.width%2||View.height%2||OverlapX>2||OverlapY>2||
        (View.width==256&&OverlapX)||(View.height==192&&OverlapY))return false;
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(), &properties);
    if (2*ScreenBytes() > properties.limits.maxStorageBufferRange) return false;
    const auto device=Context.GetDevice();
    if(!Vulkan::CreateHostBuffer(Context,PlanUpload,sizeof(WideFramePlan)+sizeof(WidePatternRows),VK_BUFFER_USAGE_TRANSFER_SRC_BIT)||
       !Vulkan::CreateDeviceBuffer(Context,PlanDevice,sizeof(WideFramePlan)+sizeof(WidePatternRows),VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    for(auto& output:Output)if(!Vulkan::CreateDeviceBuffer(Context,output,ScreenBytes()*2,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.addressModeU=sampler.addressModeV=sampler.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if(vkCreateSampler(device,&sampler,nullptr,&Sampler)!=VK_SUCCESS)return false;
    const VkDescriptorSetLayoutBinding bindings[]{
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {2,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,&Sampler},
        {3,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {4,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {5,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,6,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,11*sizeof(u32)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,10},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2}};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,2,2,sizes};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetLayout layouts[]{SetLayout,SetLayout};
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,2,layouts};
    if(vkAllocateDescriptorSets(device,&ai,Sets.data())!=VK_SUCCESS)return false;
    const VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,Context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if(vkAllocateCommandBuffers(device,&ci,&Command)!=VK_SUCCESS||vkCreateFence(device,&fi,nullptr,&Fence)!=VK_SUCCESS)return false;
    Pipeline=Vulkan::CreateComputePipeline(Context,Layout,VulkanShaders::WidePresentation(true,false),"ExpandedScenePresentation");
    return Pipeline!=VK_NULL_HANDLE;
}
bool VulkanWidePresentation::Wait()
{
    if(!Pending)return true;
    if(vkWaitForFences(Context.GetDevice(),1,&Fence,VK_TRUE,UINT64_MAX)!=VK_SUCCESS)return false;
    Pending=false;return true;
}
bool VulkanWidePresentation::Render(u32 slot,const WideFramePlan& plan,const std::optional<VulkanRenderer3D::ExpandedRasterImage>& raster,
    VkDescriptorBufferInfo native,const void* top,const void* bottom,u32 targets,VulkanWideCaptureSource capture, const WidePatternRows* patterns)
{
    if(slot>1||!Wait())return false;
    if(raster&&(!raster->Storage.View||raster->View.width%View.width||raster->View.height%View.height||
        raster->View.width/View.width!=raster->View.height/View.height||raster->View.width/View.width<1||
        raster->View.width/View.width>RendererSettings::MaxVulkanRasterScale||raster->Storage.Extent.width<raster->View.width||
        raster->Storage.Extent.height<raster->View.height))return false;
    // Titles and 2D-only frames still need a centered completed image. This
    // specialization has no statically used image descriptor or dummy resource.
    const bool captured=capture.Pixels.buffer!=VK_NULL_HANDLE;
    if(captured&&(capture.Scale<1||capture.Scale>RendererSettings::MaxVulkanRasterScale||capture.OverlapX>2||capture.OverlapY>2||
        (View.width==256&&capture.OverlapX)||(View.height==192&&capture.OverlapY)||
        !capture.Slots||capture.Slots>WideCaptureHistory::Slots||!capture.Policies.buffer||
        capture.Policies.range<VkDeviceSize(sizeof(WideFramePlan))*capture.Slots||capture.Pixels.range<
        VkDeviceSize(WideCaptureStorage{View.width,View.height,capture.Scale,capture.OverlapX,capture.OverlapY}.Pixels())*capture.Slots*4))return false;
    if(captured)for(const auto& row:plan.Display)
        if((row[3]&WideSceneRow::CaptureMask)&&u32((row[3]>>WideSceneRow::CaptureShift)&15)>capture.Slots)return false;
    if(captured&&!CapturedPipelines[raster?1:0])
    {
        CapturedPipelines[raster?1:0]=Vulkan::CreateComputePipeline(Context,Layout,VulkanShaders::WidePresentation(bool(raster),true),"ExpandedCapturedScene");
        if(!CapturedPipelines[raster?1:0])return false;
    }
    if(!raster&&!captured&&!NoRasterPipeline)
    {
        NoRasterPipeline=Vulkan::CreateComputePipeline(Context,Layout,VulkanShaders::WidePresentation(false,false),"ExpandedSceneWithoutRaster");
        if(!NoRasterPipeline)return false;
    }
    const auto device=Context.GetDevice();const VkDeviceSize nativeBytes=VkDeviceSize(256)*192*Scale*Scale*sizeof(u32);
    const bool upload=!native.buffer;
    if(upload)
    {
        if(!top||!bottom)return false;
        if(!NativeUpload.Handle||!NativeDevice.Handle)
        {
            Vulkan::DestroyBuffer(device,NativeUpload);Vulkan::DestroyBuffer(device,NativeDevice);
            if(!Vulkan::CreateHostBuffer(Context,NativeUpload,nativeBytes*2,VK_BUFFER_USAGE_TRANSFER_SRC_BIT)||
               !Vulkan::CreateDeviceBuffer(Context,NativeDevice,nativeBytes*2,VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
        }
        std::memcpy(NativeUpload.Mapped,top,nativeBytes);std::memcpy(static_cast<u8*>(NativeUpload.Mapped)+nativeBytes,bottom,nativeBytes);
        native={NativeDevice.Handle,0,NativeDevice.Size};
    }
    if(native.range<nativeBytes*2)return false;
    std::memcpy(PlanUpload.Mapped,&plan,sizeof(plan));
    if (patterns)
        std::memcpy(static_cast<u8*>(PlanUpload.Mapped)+sizeof(plan),patterns->data(),sizeof(*patterns));
    const VkDescriptorBufferInfo buffers[]{{PlanDevice.Handle,0,PlanDevice.Size},native,{Output[slot].Handle,0,Output[slot].Size}};
    const VkDescriptorImageInfo image{VK_NULL_HANDLE,raster?raster->Storage.View:VK_NULL_HANDLE,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet writes[]{
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Sets[slot],0,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[0],nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Sets[slot],1,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[1],nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Sets[slot],3,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[2],nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Sets[slot],2,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&image,nullptr,nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Sets[slot],4,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&capture.Pixels,nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Sets[slot],5,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&capture.Policies,nullptr}};
    if(captured&&!capture.Policies.buffer)return false;
    if(captured&&!raster){writes[3]=writes[4];writes[4]=writes[5];}
    vkUpdateDescriptorSets(device,3+(raster?1:0)+(captured?2:0),writes,0,nullptr);
    if(vkResetCommandBuffer(Command,0)!=VK_SUCCESS)return false;
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if(vkBeginCommandBuffer(Command,&begin)!=VK_SUCCESS)return false;
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    VkBufferCopy copy{0,0,sizeof(plan)+(patterns ? sizeof(*patterns) : 0)};vkCmdCopyBuffer(Command,PlanUpload.Handle,PlanDevice.Handle,1,&copy);
    if(upload){copy.size=nativeBytes*2;vkCmdCopyBuffer(Command,NativeUpload.Handle,NativeDevice.Handle,1,&copy);}
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_HOST_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    const u32 params[]{raster?raster->View.width/View.width:1,targets|(patterns ? 4u : 0u),capture.Scale,capture.OverlapX,capture.OverlapY,capture.Slots,
        View.width,View.height,Scale,OverlapX,OverlapY};
    vkCmdBindPipeline(Command,VK_PIPELINE_BIND_POINT_COMPUTE,captured?CapturedPipelines[raster?1:0]:raster?Pipeline:NoRasterPipeline);
    vkCmdBindDescriptorSets(Command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Sets[slot],0,nullptr);
    vkCmdPushConstants(Command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),params);
    vkCmdDispatch(Command,(Width()+7)/8,(Height()+7)/8,2);
    barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,1,&barrier,0,nullptr,0,nullptr);
    if(vkEndCommandBuffer(Command)!=VK_SUCCESS||vkResetFences(device,1,&Fence)!=VK_SUCCESS)return false;
    const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&Command};
    if(vkQueueSubmit(Context.GetQueue(),1,&submit,Fence)!=VK_SUCCESS)return false;
    Pending=true;Valid[slot]=true;CPUValid[slot]=false;if(upload)++NativeUploads;return true;
}
VkDescriptorBufferInfo VulkanWidePresentation::GetOutput(u32 slot)const
{
    if(slot>1||!Valid[slot])return {};
    return{Output[slot].Handle,0,Output[slot].Size};
}
bool VulkanWidePresentation::GetFramebuffers(u32 slot,void** top,void** bottom)
{
    if(slot>1||!Valid[slot]||!Wait())return false;
    if(!CPUValid[slot])
    {
        if(!Readback[slot].Mapped&&!Vulkan::CreateHostBuffer(Context,Readback[slot],ScreenBytes()*2,VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_HOST_CACHED_BIT))return false;
        if(!Vulkan::ReadbackBuffer(Context,Output[slot],Readback[slot]))return false;
        CPUValid[slot]=true;
    }
    *top=Readback[slot].Mapped;*bottom=static_cast<u8*>(*top)+ScreenBytes();return true;
}
}
