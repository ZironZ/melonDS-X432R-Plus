// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanTextureScaler.h"
#include "VulkanUpscaleShaders.h"
#include "VulkanTextureModelWorkspace.h"
#include "TextureReconstructionRules.h"
#include "Platform.h"
#include <algorithm>
#include <cstring>

namespace melonDS
{

VulkanTextureScaler::VulkanTextureScaler(const Vulkan::Context& context) : Context(context) {}

const Vulkan::Buffer& VulkanTextureScaler::GetOutput() const
{
    return UseModel ? Model->GetOutput() : Output;
}

u32 VulkanTextureScaler::GetRGBAOffset() const
{
    return UseModel ? Model->GetRGBAOffset() : Params.RGBAOffset;
}

VulkanTextureScaler::~VulkanTextureScaler()
{
    Model.reset();
    const auto device = Context.GetDevice();
    if (SplineAlphaPipeline) vkDestroyPipeline(device,SplineAlphaPipeline,nullptr);
    if (Pipeline) vkDestroyPipeline(device, Pipeline, nullptr);
    if (Layout) vkDestroyPipelineLayout(device, Layout, nullptr);
    if (Pool) vkDestroyDescriptorPool(device, Pool, nullptr);
    if (SetLayout) vkDestroyDescriptorSetLayout(device, SetLayout, nullptr);
    Vulkan::DestroyBuffer(device, Input);
    Vulkan::DestroyBuffer(device, Output);
}

bool VulkanTextureScaler::Init()
{
    const auto device = Context.GetDevice();
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    const VkDescriptorSetLayoutCreateInfo setInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        nullptr, 0, 2, bindings};
    if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &SetLayout) != VK_SUCCESS) return false;
    const VkPushConstantRange range {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Params)};
    const VkPipelineLayoutCreateInfo layoutInfo {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        nullptr, 0, 1, &SetLayout, 1, &range};
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &Layout) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize poolSize {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    const VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        nullptr, 0, 1, 1, &poolSize};
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &Pool) != VK_SUCCESS) return false;
    const VkDescriptorSetAllocateInfo alloc {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        nullptr, Pool, 1, &SetLayout};
    if (vkAllocateDescriptorSets(device, &alloc, &Set) != VK_SUCCESS) return false;
    Pipeline = Vulkan::CreateComputePipeline(Context, Layout, VulkanUpscaleShaders::TextureSpline36(),
        "TextureCacheSpline36");
    return Pipeline != VK_NULL_HANDLE;
}

bool VulkanTextureScaler::Prepare(u32 width, u32 height, u32 scale, const u32* rgba, bool binaryAlpha,RendererSettings::GLScaleAlgorithm algorithm,RendererSettings::TextureAlpha alpha,TextureScalerOutput output, bool preserveTransparentRGB,
                                  TextureScaleInput input)
{
    const bool append = input == TextureScaleInput::Append;
    const bool retainRGBA = output == TextureScalerOutput::Both;
    if (!width || !height || width > 1024 || height > 1024 || scale < 2 ||
        scale > RendererSettings::MaxVulkanTextureScale || !rgba) return false;
    // Every alpha reconstruction preserves a fully opaque source. Avoid
    // allocating/reconstructing an unused mask; polygon alpha remains separate.
    if (alpha!=RendererSettings::TextureAlpha::Bilinear &&
        !TextureReconstruction::ColorSuppliesAlpha(algorithm,alpha) &&
        std::all_of(rgba,rgba+width*height,[](u32 color){return (color>>24)==255;}))
        alpha=RendererSettings::TextureAlpha::Bilinear;
    UseModel = false;
    UseSplineAlpha = alpha==RendererSettings::TextureAlpha::Spline36;
    if (VulkanNativeReconstruction::SupportsArtwork(algorithm)||alpha==RendererSettings::TextureAlpha::XBRZ||alpha==RendererSettings::TextureAlpha::NNEDI3)
    {
        if (!Model || !Model->Covers(width, height, scale, algorithm,alpha,retainRGBA))
        {
            if (append) return false;
            u32 workWidth = width, workHeight = height;
            if (Model && Model->Covers(0, 0, scale, algorithm,alpha))
            {
                workWidth = std::max(width, Model->GetWidth());
                workHeight = std::max(height, Model->GetHeight());
            }
            const auto allocate = [&](u32 w, u32 h) {
                const auto key = std::tuple{int(algorithm), scale, w, h,
                    VulkanTextureModelWorkspace::AlphaClass(alpha),retainRGBA};
                if (FailedModels.count(key)) return false;
                auto next = std::make_unique<VulkanTextureModelWorkspace>(Context,
                    scale, algorithm, w, h, alpha, retainRGBA);
                if (!next->Init())
                {
                    FailedModels.insert(key);
                    return false;
                }
                Model = std::move(next);
                return true;
            };
            // A wide and a tall source can each fit even if their union cannot.
            if (!allocate(workWidth,workHeight) &&
                ((width==workWidth && height==workHeight) || !allocate(width,height)))
                Platform::Log(Platform::LogLevel::Warn,
                    "Vulkan: cannot create %s texture workspace %ux%u at %ux (alpha %u); using Spline36 RGB/%s alpha for this source\n",
                    VulkanNativeReconstruction::Name(algorithm), width, height, scale,u32(alpha),
                    alpha==RendererSettings::TextureAlpha::Spline36?"Spline36":"bilinear");
        }
        if (Model && Model->Covers(width, height, scale, algorithm,alpha,retainRGBA))
        {
            Model->Prepare(width, height, input == TextureScaleInput::Host ? rgba : nullptr,
                           binaryAlpha, alpha, output, preserveTransparentRGB);
            Params.Width = width;
            Params.Height = height;
            UseModel = true;
            return true;
        }
    }
    if (append && (!Pipeline || (UseSplineAlpha && !SplineAlphaAttempted))) return false;
    if (!Pipeline && !Init()) return false;
    if (UseSplineAlpha && !SplineAlphaAttempted)
    {
        SplineAlphaAttempted = true;
        SplineAlphaPipeline = Vulkan::CreateComputePipeline(Context,Layout,
            VulkanUpscaleShaders::TextureSpline36(false),"TextureCacheSpline36Alpha");
        if (!SplineAlphaPipeline) Platform::Log(Platform::LogLevel::Warn,
            "Vulkan: Spline36 texture alpha unavailable; keeping bilinear alpha\n");
    }
    UseSplineAlpha = UseSplineAlpha && SplineAlphaPipeline;
    const VkDeviceSize sourceBytes = VkDeviceSize(width) * height * sizeof(u32);
    const VkDeviceSize outputBytes = sourceBytes * scale * scale * (retainRGBA ? 2 : 1);
    {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
        if(outputBytes>properties.limits.maxStorageBufferRange)return false;
    }
    if (append && (Input.Size < sourceBytes || Output.Size < outputBytes)) return false;
    if (Input.Size < sourceBytes)
    {
        Vulkan::DestroyBuffer(Context.GetDevice(), Input);
        if (!Vulkan::CreateHostBuffer(Context, Input, sourceBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
    }
    if (Output.Size < outputBytes)
    {
        Vulkan::DestroyBuffer(Context.GetDevice(), Output);
        if (!Vulkan::CreateDeviceBuffer(Context, Output, outputBytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;
    }
    if (input == TextureScaleInput::Host) std::memcpy(Input.Mapped, rgba, sourceBytes);
    Params = {width, height, scale, u32(binaryAlpha) | (retainRGBA && preserveTransparentRGB ? 2u : 0u) | (output == TextureScalerOutput::RGBA8 ? 4u : 0u),retainRGBA?width*height*scale*scale:0};
    if (append) return true;
    const VkDescriptorBufferInfo buffers[] = {
        {Input.Handle, 0, Input.Size}, {Output.Handle, 0, Output.Size},
    };
    VkWriteDescriptorSet writes[2] {};
    for (u32 i = 0; i < 2; ++i)
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Set, i, 0, 1,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffers[i], nullptr};
    vkUpdateDescriptorSets(Context.GetDevice(), 2, writes, 0, nullptr);
    return true;
}

void VulkanTextureScaler::RecordInput(VkCommandBuffer command, VkBuffer staging, VkDeviceSize offset) const
{
    // The preceding dispatch must finish reading this input before reuse.
    const VkMemoryBarrier copy{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &copy, 0, nullptr, 0, nullptr);
    const VkBufferCopy range{offset, 0, VkDeviceSize(Params.Width) * Params.Height * 4};
    vkCmdCopyBuffer(command, staging, UseModel ? Model->GetInput().Handle : Input.Handle, 1, &range);
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &ready, 0, nullptr, 0, nullptr);
}

void VulkanTextureScaler::Record(VkCommandBuffer command) const
{
    if (UseModel)
    {
        Model->Record(command);
        return;
    }
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &ready, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, UseSplineAlpha?SplineAlphaPipeline:Pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, Layout, 0, 1, &Set, 0, nullptr);
    vkCmdPushConstants(command, Layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Params), &Params);
    vkCmdDispatch(command, (Params.Width * Params.Scale + 7) / 8, (Params.Height * Params.Scale + 7) / 8, 1);
    const VkMemoryBarrier outputReady {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 1, &outputReady, 0, nullptr, 0, nullptr);
}

}
