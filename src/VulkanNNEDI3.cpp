// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanNNEDI3.h"

#include <algorithm>
#include <cassert>


namespace melonDS
{
namespace
{
u32 NeuralFlags(const VulkanReconstructionSource& source)
{
    // Bit 0 selects packed native input for the first pass. Other passes read half floats.
    return (source.Artwork ? 2u : 0u) | (source.AlphaOnly ? 4u : 0u) |
        (source.AlphaOnly || (source.PreserveAlpha && !source.NativeLayerRGBA) ? 8u : 0u) |
        (source.Artwork && !source.NativeLayerRGBA ? 16u : 0u) |
        (source.PremultipliedRGB ? 32u : 0u) | (source.PreserveAlpha ? 64u : 0u) |
        (source.TextureRGBA8 ? 128u : 0u);
}
}

VulkanNNEDI3::VulkanNNEDI3(const Vulkan::Context& context, int scale,const VulkanReconstructionSource& source)
    : Context(context), Scale(std::clamp(scale, 2, RendererSettings::MaxVulkanRasterScale)),
      PassCount(Scale >= 4 ? 4 : 2),Source(source)
{
}

VulkanNNEDI3::~VulkanNNEDI3()
{
    const auto device = Context.GetDevice();
    if (Pool) vkDestroyDescriptorPool(device, Pool, nullptr);
    for (auto& buffer : Work)
        Vulkan::DestroyBuffer(device, buffer);
}

bool VulkanNNEDI3::PreparePipelines()
{
    static_assert(sizeof(Pass) == Vulkan::Context::NeuralPushBytes);
    if (!Context.GetNNEDI3Layouts(SetLayout, Layout))
        return false;

    using Program = Vulkan::Context::NeuralProgram;
    Pipelines[0] = Context.GetNNEDI3Pipeline(Program::Vertical);
    Pipelines[1] = Context.GetNNEDI3Pipeline(Program::Horizontal);
    Pipelines[2] = Context.GetNNEDI3Pipeline(Source.Artwork ? Program::ArtworkResolve : Program::ScreenResolve);
    return Pipelines[0] && Pipelines[1] && Pipelines[2];
}

bool VulkanNNEDI3::Init(VkDescriptorBufferInfo source, u32 nativeWordOffset, VkDescriptorBufferInfo output)
{
    if(!Source.Width||!Source.Height||Source.Width>1040||Source.Height>1040||!Source.Layers||Source.Layers>2)return false;
    if(!Source.Artwork&&(Source.Width!=256||Source.Height!=192||Source.Layers!=2||Source.AlphaOnly||Source.PreserveAlpha))return false;
    NativeWordOffset=nativeWordOffset;
    const auto device = Context.GetDevice();
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    const u32 workScale = PassCount == 4 ? 2 : 1;
    // Alpha-only passes use one half value in a uint word per texel. They
    // need no RGB scratch and no optional 16-bit storage-buffer feature.
    // RGB/combined passes retain their qualified packed RGBA16F stores.
    const VkDeviceSize pixelBytes=Source.AlphaOnly?sizeof(u32):2*sizeof(u32);
    for (u32 i = 0; i < Work.size(); ++i)
    {
        const VkDeviceSize pixels = VkDeviceSize(Source.Width * workScale) * (Source.Height * workScale) * Source.Layers * (i ? 2 : 1);
        if (pixels*2*pixelBytes>properties.limits.maxStorageBufferRange || !Vulkan::CreateDeviceBuffer(Context, Work[i], pixels * 2 * pixelBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
            return false;
    }

    if (!PreparePipelines()) return false;

    const VkDescriptorPoolSize poolSize {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * (PassCount + 1)};
    const VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        nullptr, 0, PassCount + 1, 1, &poolSize};
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &Pool) != VK_SUCCESS)
        return false;
    std::array<VkDescriptorSetLayout, 5> layouts;
    layouts.fill(SetLayout);
    const VkDescriptorSetAllocateInfo allocate {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        nullptr, Pool, PassCount + 1, layouts.data()};
    if (vkAllocateDescriptorSets(device, &allocate, Sets.data()) != VK_SUCCESS)
        return false;

    for (u32 i = 0; i <= PassCount; ++i)
    {
        const auto& previous = Work[(i - 1) & 1];
        const auto& target = Work[i & 1];
        const VkDescriptorBufferInfo buffers[] = {
            i == 0 ? source : VkDescriptorBufferInfo {previous.Handle, 0, previous.Size},
            i == PassCount ? output : VkDescriptorBufferInfo {target.Handle, 0, target.Size},
        };
        VkWriteDescriptorSet writes[2];
        for (u32 binding = 0; binding < 2; ++binding)
            writes[binding] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Sets[i], binding, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffers[binding], nullptr};
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);

    }
    return true;
}


void VulkanNNEDI3::Record(VkCommandBuffer command) const
{
    RecordSource(command,NativeWordOffset,0);
}
// Work backwards from selected output workgroups. Keep coordinates, LCD strides
// and edge clamping identical to full-frame reconstruction at every stage.
void VulkanNNEDI3::RecordScreenRows(VkCommandBuffer command, u32 screen, const std::bitset<192>& rows) const
{
    assert(!Source.Artwork && screen < 2 && Context.GetDispatchBase());
    constexpr int groupHeight = 8;
    constexpr int maxGroups = 192 * RendererSettings::MaxVulkanRasterScale / groupHeight;
    std::array<std::bitset<maxGroups>, 5> groups {};
    const int neuralScale = PassCount == 4 ? 4 : 2;
    const int outputScale = int(Scale);

    auto mark = [&](u32 pass, int first, int last, int height) {
        first = std::clamp(first, 0, height - 1);
        last = std::clamp(last, 0, height - 1);
        for (int g = first / groupHeight; g <= last / groupHeight; ++g)
            groups[pass].set(g);
    };
    for (int y = 0; y < 192; ++y)
        if (rows[y])
            mark(PassCount, y * outputScale, (y + 1) * outputScale - 1, 192 * outputScale);

    for (u32 pass = PassCount; pass > 0; --pass)
    {
        const bool resolve = pass == PassCount;
        const bool vertical = (pass % 2) == 0;
        const int height = resolve ? 192 * outputScale : 192 << ((pass + 1) / 2);
        for (int group = 0; group < height / groupHeight; ++group)
        {
            if (!groups[pass][group]) continue;
            int first = group * groupHeight, last = first + groupHeight - 1;
            if (resolve)
            {
                // Spline36 samples floor((y+.5)*neuralScale/Scale-neuralScale/2)
                // at offsets -2..+3. Round outwards at both ends.
                first = first * neuralScale / outputScale - neuralScale / 2 - 2;
                last = (last + 1) * neuralScale / outputScale - neuralScale / 2 + 3;
            }
            else
            {
                // Vertical predictor rows are [-1,+2], horizontal [-3,+4].
                first -= vertical ? 1 : 3;
                last += vertical ? 2 : 4;
            }
            // A preceding vertical invocation produces two rows.
            const int factor = pass % 2 ? 2 : 1;
            const int priorHeight = 192 << (pass / 2);
            mark(pass - 1, first / factor, last / factor, priorHeight);
        }
    }

    for (u32 pass = 0; pass <= PassCount; ++pass)
    {
        const bool resolve = pass == PassCount;
        const u32 width = resolve ? 256 * Scale : 256u << (pass / 2);
        const u32 height = resolve ? 192 * Scale : 192u << ((pass + 1) / 2);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, Pipelines[resolve ? 2 : pass % 2]);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, Layout, 0, 1, &Sets[pass], 0, nullptr);
        const Pass params = resolve ? Pass{256, 192, Scale << 8u, 0} :
            Pass{width, height, pass ? 0u : NativeWordOffset, pass ? 0u : 1u};
        vkCmdPushConstants(command, Layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), &params);
        for (u32 g = 0; g < height / groupHeight;)
        {
            if (!groups[pass][g]) { ++g; continue; }
            const u32 start = g++;
            while (g < height / groupHeight && groups[pass][g]) ++g;
            Context.GetDispatchBase()(command, 0, start, screen, width / 8, g - start, 1);
        }
        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &ready, 0, nullptr, 0, nullptr);
    }
}

void VulkanNNEDI3::RecordSource(VkCommandBuffer command,u32 inputOffset,u32 outputOffset,u32 width,u32 height,u32 layers) const
{
    RecordPasses(command, inputOffset, outputOffset, width, height, layers, {});
}

void VulkanNNEDI3::RecordEndpoints(VkCommandBuffer command, VkDescriptorBufferInfo dispatches) const
{
    RecordPasses(command, 0, 0, 256, 192, 2, dispatches);
}

void VulkanNNEDI3::RecordPasses(VkCommandBuffer command, u32 inputOffset, u32 outputOffset, u32 width, u32 height,
                                u32 layers, VkDescriptorBufferInfo dispatches) const
{
    layers = layers ? layers : Source.Layers;
    assert(layers <= Source.Layers);
    width=width?width:Source.Width;height=height?height:Source.Height;
    assert(width<=Source.Width&&height<=Source.Height);
    assert(Source.Artwork||(width==256&&height==192&&outputOffset==0));
    const u32 logicalWidth=width,logicalHeight=height;
    for(u32 i=0;i<=PassCount;++i)
    {
        vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,i==PassCount?Pipelines[2]:Pipelines[i&1]);
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Sets[i],0,nullptr);
        if(i<PassCount)
        {
            const Pass pass{width,height,i==0?inputOffset:0,NeuralFlags(Source) | (i==0?1u:0u)};
            vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(pass),&pass);
        }
        else
        {
            const Pass resolve{logicalWidth, logicalHeight, (Scale << 8u) | NeuralFlags(Source), outputOffset};
            vkCmdPushConstants(command, Layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(resolve), &resolve);
            width = logicalWidth * Scale;
            height = logicalHeight * Scale;
        }
        if (dispatches.buffer)
            vkCmdDispatchIndirect(command, dispatches.buffer, dispatches.offset +
                (i == PassCount ? 4 : i) * sizeof(VkDispatchIndirectCommand));
        else
            vkCmdDispatch(command, (width+7)/8, (height+7)/8, layers);
        if (i & 1) width *= 2; else height *= 2;
        const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    }
}

}
