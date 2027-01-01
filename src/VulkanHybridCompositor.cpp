// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanHybridCompositor.h"
#include <algorithm>
#include <cassert>
#include <numeric>
#include "VulkanShaderPrograms.h"
namespace melonDS {
VulkanHybridCompositor::~VulkanHybridCompositor()
{
    const auto device=Context.GetDevice();
    if(Pipeline)vkDestroyPipeline(device,Pipeline,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    if(Sampler)vkDestroySampler(device,Sampler,nullptr);
    for(auto& product:Products)Vulkan::DestroyBuffer(device,product);
}
VkDescriptorBufferInfo VulkanHybridCompositor::GetInfo(Product product) const
{
    assert(product<ProductCount);
    return {Products[product].Handle,0,Products[product].Size};
}
bool VulkanHybridCompositor::Init(VkDescriptorBufferInfo layers,VkDescriptorBufferInfo controls,
    VkDescriptorBufferInfo metadata,VkDescriptorBufferInfo resolved3D,bool conservative,bool legacy,
    VkDescriptorBufferInfo foreground,VkDescriptorBufferInfo base)
{
    if(Scale<2||Scale>RendererSettings::MaxVulkanRasterScale)return false;
    Conservative=conservative;
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    LegacySupported=conservative&&legacy&&properties.limits.maxPerStageDescriptorStorageBuffers>=11&&
        properties.limits.maxDescriptorSetStorageBuffers>=11;
    const VkDeviceSize bytes=VkDeviceSize(256)*192*2*Scale*Scale*sizeof(u32);
    if(properties.limits.maxPerStageDescriptorStorageBuffers<10||properties.limits.maxDescriptorSetStorageBuffers<10||
        bytes>properties.limits.maxStorageBufferRange)return false;
    constexpr VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    for (u32 i = 0; i < (conservative ? ProductCount : 2u); ++i) {
        if ((i == Foreground && foreground.buffer) || (i == Base && base.buffer)) continue;
        if (i != White && !Vulkan::CreateDeviceBuffer(Context, Products[i], bytes, usage))
            return false;
    }
    // The optional tail holds two pre-brightness capture companions. Keep
    // ordinary Hybrid available on devices that can only fit the endpoints.
    if (conservative && bytes <= properties.limits.maxStorageBufferRange / 2 &&
        !Vulkan::CreateDeviceBuffer(Context, Products[White], 2 * bytes, usage))
        Vulkan::DestroyBuffer(Context.GetDevice(), Products[White]);
    if (!Products[White].Handle && !Vulkan::CreateDeviceBuffer(Context, Products[White], bytes, usage))
        return false;
    const auto device=Context.GetDevice();
    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.addressModeU=samplerInfo.addressModeV=samplerInfo.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if(vkCreateSampler(device,&samplerInfo,nullptr,&Sampler)!=VK_SUCCESS)return false;
    const u32 buffers = LegacySupported ? 11u : 10u;
    RasterRetentionSupported = CanStoreCaptureOverlay() &&
        properties.limits.maxPerStageDescriptorStorageBuffers > buffers &&
        properties.limits.maxDescriptorSetStorageBuffers > buffers;
    VkDescriptorSetLayoutBinding bindings[13];
    for(u32 i=0;i<10;++i)bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    bindings[10]={10,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,&Sampler};
    if(LegacySupported)bindings[11]={11,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    u32 bindingCount = buffers + 1;
    if (RasterRetentionSupported)
        bindings[bindingCount++] = {12,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,bindingCount,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,30*sizeof(u32)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,bindingCount-1},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1}};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,2,sizes};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo infos[]{GetInfo(Black),GetInfo(White),
        foreground.buffer ? foreground : GetInfo(conservative?Foreground:Black),
        base.buffer ? base : GetInfo(conservative?Base:Black),
        GetInfo(Black),metadata,resolved3D,layers,controls,GetInfo(Black)};
    VkWriteDescriptorSet writes[10];
    for(u32 i=0;i<10;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&infos[i],nullptr};
    vkUpdateDescriptorSets(device,10,writes,0,nullptr);
    if(LegacySupported){const auto placeholder=GetInfo(Black);
        const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,11,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&placeholder,nullptr};
        vkUpdateDescriptorSets(device,1,&write,0,nullptr);}
    const auto source = VulkanShaders::Hybrid(conservative, LegacySupported, RasterRetentionSupported);
    const VkSpecializationMapEntry entry {0,0,sizeof(Scale)};
    const VkSpecializationInfo size {1,&entry,sizeof(Scale),&Scale};
    const auto flags=Context.GetDispatchBase() ? VK_PIPELINE_CREATE_DISPATCH_BASE_BIT : 0;
    Pipeline = Vulkan::CreateComputePipeline(Context,Layout,source,"SharedHybridComposite",flags,&size);
    return Pipeline!=VK_NULL_HANDLE;
}
bool VulkanHybridCompositor::Bind(const VulkanRenderer3D::RasterImage& raster,VkDescriptorBufferInfo fallback,VkDescriptorBufferInfo output,
                                  const VkDescriptorBufferInfo* capture)
{
    if (capture && (!RasterRetentionSupported || !capture->buffer || capture->range != Products[Black].Size / 2)) return false;
    if(!raster.View||!((raster.Extent.width==256*Scale&&raster.Extent.height==192*Scale)||
        (raster.Extent.width==256&&raster.Extent.height==192))||!fallback.buffer||!output.buffer||
        fallback.range<Products[Black].Size||output.range<Products[Black].Size)return false;
    const VkDescriptorImageInfo image{VK_NULL_HANDLE,raster.View,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const auto placeholder = GetInfo(Black);
    const VkWriteDescriptorSet writes[]{
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,4,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&fallback,nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,9,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&output,nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,10,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&image,nullptr,nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,12,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,capture ? capture : &placeholder,nullptr}};
    vkUpdateDescriptorSets(Context.GetDevice(),RasterRetentionSupported ? 4 : 3,writes,0,nullptr);
    return true;
}
bool VulkanHybridCompositor::BindLegacyCandidate(VkDescriptorBufferInfo source)
{
    if(!LegacySupported||!source.buffer||source.range<Products[Black].Size)return false;
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,11,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&source,nullptr};
    vkUpdateDescriptorSets(Context.GetDevice(),1,&write,0,nullptr);LegacyBound=true;return true;
}
u32 VulkanHybridCompositor::RowsPerBand() const
{
    // Native and enhanced workgroup boundaries must both land on an integer
    // row, including odd enhancement scales.
    return 8u/std::gcd(8u,Scale);
}

VulkanHybridCompositor::LCDRows VulkanHybridCompositor::CoverDispatchRows(LCDRows rows) const
{
    const u32 band=RowsPerBand();
    for (auto& lcd:rows)
    {
        if (!Context.GetDispatchBase()) lcd.set();
        if (lcd.none() || lcd.all() || band==1) continue;
        for (u32 first=0;first<lcd.size();first+=band)
        {
            bool intersects=false;
            for (u32 y=first;y<first+band;++y) intersects|=lcd.test(y);
            if (intersects)
                for (u32 y=first;y<first+band;++y) lcd.set(y);
        }
    }
    return rows;
}

void VulkanHybridCompositor::Record(VkCommandBuffer command,const Settings& settings, u32 liveMask, u32 previousMask, u32 parity,
                                    std::optional<u32> captureBackdrop, u32 retainPresentationMask, bool useLayerSpace) const
{
    assert(settings.Conservative==Conservative);
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    assert(!captureBackdrop || ((liveMask == 1u || liveMask == 2u) && !(previousMask & liveMask) && RasterRetentionSupported));
    // Suppressed 3D uses the regular layer-space overlay operator. Raw capture
    // overlays instead sample a presentation-space raster with premultiplied colour.
    const u32 overlayFlags = (settings.PaneScreens << 19) | (liveMask << 7) | (previousMask << 9) | (parity << 11) | (retainPresentationMask << 13) | (u32(useLayerSpace) << 15) |
                             (u32(settings.LiveAffineArtwork) << 18);
    const u32 flags=u32(settings.WindowEdgeAssist)|(u32(settings.Target2AlphaBlendAssist)<<1)|
        (u32(settings.NativeEffectGuard)<<2)|(u32(settings.Foreground2DBase)<<3)|(u32(settings.LegacyUnderlay)<<4)|(u32(settings.CleanLegacy&&LegacyBound)<<5)|(u32(settings.DebugTint)<<6)|overlayFlags|(u32(captureBackdrop.has_value())<<12);
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    std::array<u32,30> params {flags, captureBackdrop.value_or(0)};
    std::copy(settings.FinalRows.begin(),settings.FinalRows.end(),params.begin()+2);
    std::copy(settings.FilteredRows.begin(),settings.FilteredRows.end(),params.begin()+14);
    std::copy(settings.PaneBounds.begin(),settings.PaneBounds.end(),params.begin()+26);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),params.data());
    const auto dispatch=Context.GetDispatchBase();
    if (!dispatch || (settings.ReplacedRows[0].none() && settings.ReplacedRows[1].none()))
    {
        vkCmdDispatch(command,32*Scale,24*Scale,2);
        return;
    }
    const u32 band=RowsPerBand();
    for (u32 screen=0;screen<2;++screen)
        for (u32 y=0;y<192;)
        {
            const u32 first=y;
            y+=band;
            if (settings.ReplacedRows[screen].test(first)) continue;
            while (y<192 && !settings.ReplacedRows[screen].test(y)) y+=band;
            dispatch(command,0,first*Scale/8,screen,32*Scale,(y-first)*Scale/8,1);
        }
}
}
