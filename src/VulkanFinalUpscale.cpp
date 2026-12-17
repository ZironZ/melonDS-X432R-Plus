// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanFinalUpscale.h"
#include "LCDRouteShadow.h"
#include "VulkanUpscaleShaders.h"
#include "VulkanColorShader.h"
#include "VulkanNNEDI3.h"

#include <cassert>
#include <cstring>
#include <vector>

namespace melonDS
{
namespace
{

constexpr VkDeviceSize NativeScreenBytes = 256 * 192 * sizeof(u32);
constexpr u32 WorkgroupSize = 8;
using EndpointPasses = std::array<VkDispatchIndirectCommand, 5>; // four NNEDI3 stages and resolve

}

VulkanFinalUpscale::~VulkanFinalUpscale()
{
    VkDevice device = Context.GetDevice();
    if (SubmissionPending)
        vkDeviceWaitIdle(device);
    if (Commands[0])
        vkFreeCommandBuffers(device, Context.GetCommandPool(), CommandCount, Commands.data());
    if (InputCommands[0]) vkFreeCommandBuffers(device,Context.GetCommandPool(),InputCommands.size(),InputCommands.data());
    if (Fence) vkDestroyFence(device, Fence, nullptr);
    if (Preprocess) vkDestroyPipeline(device, Preprocess, nullptr);
    if (Pipeline) vkDestroyPipeline(device, Pipeline, nullptr);
    if (PostprocessBrightness) vkDestroyPipeline(device, PostprocessBrightness, nullptr);
    if (PipelineLayout) vkDestroyPipelineLayout(device, PipelineLayout, nullptr);
    if (DescriptorPool) vkDestroyDescriptorPool(device, DescriptorPool, nullptr);
    if (SetLayout) vkDestroyDescriptorSetLayout(device, SetLayout, nullptr);
    for (auto& buffer : Output)
        Vulkan::DestroyBuffer(device, buffer);
    for (auto& buffer : GPUOutput) Vulkan::DestroyBuffer(device,buffer);
    Vulkan::DestroyBuffer(device, EndpointDispatches);
    Vulkan::DestroyBuffer(device, EdgeInfo);
    Vulkan::DestroyBuffer(device, DeviceOutput);
    Vulkan::DestroyBuffer(device, DeviceInput);
    Vulkan::DestroyBuffer(device, Input);
}

bool VulkanFinalUpscale::Init(RendererSettings::GLScaleAlgorithm algorithm, VkDescriptorBufferInfo postprocessControls,
                             LCDEncoding lcdEncoding)
{
    const bool lateBrightness = postprocessControls.buffer != VK_NULL_HANDLE;
    if (lateBrightness && postprocessControls.range < 384 * 16) return false;
    // Only these filters have a verified constant response. Allocation failure
    // leaves the ordinary endpoint route available.
    using Filter = RendererSettings::GLScaleAlgorithm;
    const bool preservesEndpoints = algorithm == Filter::Spline36 || algorithm == Filter::XBRZ ||
                                   algorithm == Filter::NNEDI3 || algorithm == Filter::CuNNy4x32;
    if (lateBrightness && preservesEndpoints &&
        Vulkan::CreateHostBuffer(Context, EndpointDispatches, 2 * sizeof(EndpointPasses),
            VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
    {
        // CuNNy reuses native-size dispatch dimensions for all six feature passes.
        if (algorithm == Filter::NNEDI3) EndpointIntermediatePasses = Scale >= 4 ? 4 : 2;
        else if (algorithm == Filter::XBRZ || algorithm == Filter::CuNNy4x32) EndpointIntermediatePasses = 1;
        const EndpointPasses passes {{
            {32,24,0}, {32,48,0}, {64,48,0}, {64,96,0}, {u32(GetWidth()) / 8,u32(GetHeight()) / 8,0}
        }};
        auto* mapped = static_cast<EndpointPasses*>(EndpointDispatches.Mapped);
        std::memcpy(mapped, &passes, sizeof(passes));
        std::memcpy(mapped + 1, &passes, sizeof(passes));
    }
    const bool xbrz = algorithm == RendererSettings::GLScaleAlgorithm::XBRZ;
    const bool neural = VulkanNativeReconstruction::Supports(algorithm);
    const u32 descriptorCount = xbrz ? 3 : 2;
    VkDevice device = Context.GetDevice();
    constexpr VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (!Vulkan::CreateHostBuffer(Context, Input, 2 * NativeScreenBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
        !Vulkan::CreateDeviceBuffer(Context, DeviceInput, Input.Size, storage | VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
        !Vulkan::CreateDeviceBuffer(Context, DeviceOutput, 2 * ScaledScreenBytes(),
                                    storage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        return false;
    if (xbrz && !Vulkan::CreateDeviceBuffer(Context, EdgeInfo, Input.Size, storage))
        return false;
    for (auto& buffer : Output)
    {
        if (!Vulkan::CreateHostBuffer(Context, buffer, DeviceOutput.Size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
            return false;
    }
    for (auto& buffer : GPUOutput)
        if (!Vulkan::CreateDeviceBuffer(Context,buffer,DeviceOutput.Size,
            storage|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;

    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    std::vector<VkDescriptorSetLayoutBinding> activeBindings(bindings, bindings + descriptorCount);
    if (lateBrightness) activeBindings.push_back(bindings[3]);
    VkDescriptorSetLayoutCreateInfo setInfo {};
    setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    setInfo.bindingCount = u32(activeBindings.size());
    setInfo.pBindings = activeBindings.data();
    if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &SetLayout) != VK_SUCCESS)
        return false;

    VkPipelineLayoutCreateInfo pipelineLayoutInfo {};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    const VkPushConstantRange brightnessRange {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(u32)};
    if (lateBrightness)
    {
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &brightnessRange;
    }
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &SetLayout;
    if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &PipelineLayout) != VK_SUCCESS)
        return false;

    if (xbrz)
    {
        Preprocess = Vulkan::CreateComputePipeline(Context, PipelineLayout,
            VulkanUpscaleShaders::XbrzPreprocess(0, 2), "FinalNativeUpscaleXbrzPreprocess");
        if (!Preprocess)
            return false;
    }
    if (neural)
    {
        Neural = VulkanNativeReconstruction::Create(Context, Scale, algorithm);
        if (!Neural || !Neural->Init({DeviceInput.Handle, 0, DeviceInput.Size}, 0,
                          {DeviceOutput.Handle, 0, DeviceOutput.Size}))
            return false;
    }
    else
    {
        // Keep the Spline36 sample phases constant for the selected resolution.
        const VkSpecializationMapEntry scaleEntry {0, 0, sizeof(Scale)};
        const VkSpecializationInfo specialization {1, &scaleEntry, sizeof(Scale), &Scale};
        Pipeline = Vulkan::CreateComputePipeline(Context, PipelineLayout, VulkanUpscaleShaders::FinalNative(algorithm, Scale),
            xbrz ? "FinalNativeUpscaleXbrz" : "FinalNativeUpscaleSpline36", 0, xbrz ? nullptr : &specialization);
        if (!Pipeline)
            return false;
    }

    if (lateBrightness)
    {
        const std::string source = "#version 450\nconst uint Scale=" + std::to_string(Scale) +
            "u;\nconst uint PreserveFilteredColor=" + std::to_string(PreserveFilteredColor) +
            "u;\nconst bool ExpandShiftedRGB6=" + (lcdEncoding==LCDEncoding::ExpandShiftedRGB6 ? "true" : "false") +
            ";\n" + VulkanColorShader + R"(
layout(local_size_x=8,local_size_y=8) in;
layout(std430,binding=1) buffer Output {uint pixels[];} outputData;
layout(push_constant) uniform BrightnessParams {uint firstLCD;} params;
layout(std430,binding=3) readonly buffer Controls {uvec4 rows[384];} controls;
void main()
{
    uvec3 p=gl_GlobalInvocationID;
    uint row=(params.firstLCD+p.z)*192u+p.y/Scale,index=(p.z*192u*Scale+p.y)*256u*Scale+p.x;
    uint source=outputData.pixels[index],control=controls.rows[row].y;
    uvec3 channels=(uvec3(source)>>RGB6Shift)&255u;
    if ((control & 0x04000000u) != 0u && (control & PreserveFilteredColor) == 0u) {
        uint rgb=packed(channels.bgr>>2u,RGB6Shift);
        uint physical=brightnessBGRA(rgb,control);
        uint colorMask=ExpandShiftedRGB6 ? 0x00FFFFFFu : 0x00FCFCFCu;
        outputData.pixels[index]=(physical&colorMask)|(source&0xFF000000u);
    } else if (ExpandShiftedRGB6) {
        // Neutral and already-brightened input should not be requantized.
        // At RGB6 code positions this replicates the high bits; between
        // those positions preserve the low bits generated by the filter.
        channels=min(channels+(channels>>6u),uvec3(255u));
        outputData.pixels[index]=packed(channels,RGB6Shift)|(source&0xFF000000u);
    }
}
)";
        PostprocessBrightness = Vulkan::CreateComputePipeline(Context, PipelineLayout, source, "PostprocessingMasterBrightness");
        if (!PostprocessBrightness) return false;
    }
    const VkDescriptorPoolSize poolSize {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, u32(activeBindings.size())};
    VkDescriptorPoolCreateInfo poolInfo {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &DescriptorPool) != VK_SUCCESS)
        return false;

    VkDescriptorSetAllocateInfo setAlloc {};
    setAlloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    setAlloc.descriptorPool = DescriptorPool;
    setAlloc.descriptorSetCount = 1;
    setAlloc.pSetLayouts = &SetLayout;
    if (vkAllocateDescriptorSets(device, &setAlloc, &FilterSet) != VK_SUCCESS)
        return false;

    const VkDescriptorBufferInfo bufferInfo[] = {
        {DeviceInput.Handle, 0, DeviceInput.Size},
        {DeviceOutput.Handle, 0, DeviceOutput.Size},
        {EdgeInfo.Handle, 0, EdgeInfo.Size},
    };
    VkWriteDescriptorSet writes[3] {};
    for (u32 binding = 0; binding < descriptorCount; ++binding)
    {
        auto& write = writes[binding];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = FilterSet;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfo[binding];
    }
    vkUpdateDescriptorSets(device, descriptorCount, writes, 0, nullptr);
    if (lateBrightness)
    {
        const VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, FilterSet, 3, 0, 1,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &postprocessControls, nullptr};
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }

    VkCommandBufferAllocateInfo commandAlloc {};
    commandAlloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandAlloc.commandPool = Context.GetCommandPool();
    commandAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    CommandCount = PostprocessBrightness ? 8 : 4;
    commandAlloc.commandBufferCount = CommandCount;
    if (vkAllocateCommandBuffers(device, &commandAlloc, Commands.data()) != VK_SUCCESS)
        return false;
    commandAlloc.commandBufferCount = InputCommands.size();
    if (vkAllocateCommandBuffers(device,&commandAlloc,InputCommands.data()) != VK_SUCCESS ||
        !RecordInputCopy(InputCommands[0],{Input.Handle,0,Input.Size})) return false;

    for (u32 index = 0; index < CommandCount; ++index)
    {
        const u32 slot=index%4;
        const auto command = Commands[index];
        VkCommandBufferBeginInfo begin {};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        if (vkBeginCommandBuffer(command, &begin) != VK_SUCCESS)
            return false;
        RecordFilter(command);
        if (PostprocessBrightness && index < 4)
            RecordBrightness(command, 0, 2);
        const VkMemoryBarrier outputReady {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &outputReady, 0, nullptr, 0, nullptr);
        if (slot < Output.size()) {
        const VkBufferCopy download {0, 0, DeviceOutput.Size};
        vkCmdCopyBuffer(command, DeviceOutput.Handle, Output[slot].Handle, 1, &download);
        const VkMemoryBarrier hostReady {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &hostReady, 0, nullptr, 0, nullptr);
        } else {
            // Retain both completed slots for legitimate CPU consumers while
            // the shared neural-filter workspace starts producing another frame.
            const VkBufferCopy copy {0,0,DeviceOutput.Size};
            vkCmdCopyBuffer(command,DeviceOutput.Handle,GPUOutput[slot-2].Handle,1,&copy);
        }
        if (vkEndCommandBuffer(command) != VK_SUCCESS)
            return false;
    }

    VkFenceCreateInfo fenceInfo {};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    return vkCreateFence(device, &fenceInfo, nullptr, &Fence) == VK_SUCCESS;
}

void VulkanFinalUpscale::RecordBrightness(VkCommandBuffer command, u32 firstLCD, u32 layers) const
{
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &ready, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, PostprocessBrightness);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, PipelineLayout, 0, 1, &FilterSet, 0, nullptr);
    vkCmdPushConstants(command, PipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(firstLCD), &firstLCD);
    vkCmdDispatch(command, GetWidth() / WorkgroupSize, GetHeight() / WorkgroupSize, layers);
}

void VulkanFinalUpscale::RecordFilter(VkCommandBuffer command, u32 layers, VkDescriptorBufferInfo dispatches) const
{
    const VkMemoryBarrier reuse {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&reuse,0,nullptr,0,nullptr);
    // The preceding upload command can copy either coherent CPU input or a
    // retained GPU-native frame. Reconstruction itself is identical.
    const VkMemoryBarrier inputReady {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &inputReady, 0, nullptr, 0, nullptr);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, PipelineLayout, 0, 1, &FilterSet, 0, nullptr);
    if (Preprocess)
        VulkanUpscaleShaders::DispatchXbrzPreprocess(command, Preprocess, layers, dispatches);
    if (dispatches.buffer && Neural)
        Neural->RecordEndpoints(command, dispatches);
    else if (Neural)
        Neural->RecordSource(command, 0, 0, 0, 0, layers);
    else
    {
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, Pipeline);
        if (dispatches.buffer)
            vkCmdDispatchIndirect(command, dispatches.buffer, dispatches.offset + 4 * sizeof(VkDispatchIndirectCommand));
        else
            vkCmdDispatch(command, GetWidth() / WorkgroupSize, GetHeight() / WorkgroupSize, layers);
    }
}

// Called after the display owner has retired the previous use of the workspace.
// A prior miss predicts only whether a check is worthwhile. Only the current
// frame's GPU result can suppress a dispatch.
u32 VulkanFinalUpscale::SelectEndpointChecks(u32 screens)
{
    if (!CanCheckEndpoints()) return 0;
    u32 selected = 0;
    const auto* mapped = static_cast<const EndpointPasses*>(EndpointDispatches.Mapped);
    for (u32 screen = 0; screen < 2; ++screen)
    {
        if (!(screens & (1u << screen))) continue;
        if (EndpointResultPending[screen])
        {
            if (mapped[screen].back().z != 0) EndpointRetryDelay[screen] = 15;
            EndpointResultPending[screen] = false;
        }
        if (EndpointRetryDelay[screen]) --EndpointRetryDelay[screen];
        else selected |= 1u << screen;
    }
    return selected;
}

// Both endpoints go through the same per-LCD filter. The two layers of the
// existing workspace can hold black and white for one physical LCD instead
// of the two physical LCDs for one endpoint. Neither layer samples the other.
VkDescriptorBufferInfo VulkanFinalUpscale::RecordEndpointPair(VkCommandBuffer command, u32 screen,
    VkDescriptorBufferInfo black, VkDescriptorBufferInfo white, VkDescriptorBufferInfo endpointFlag)
{
    assert(screen < 2 && black.buffer == white.buffer);
    const VkMemoryBarrier before {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    const VkDeviceSize src = screen * NativeScreenBytes;
    const VkBufferCopy input[] {{black.offset + src, 0, NativeScreenBytes},
                                {white.offset + src, NativeScreenBytes, NativeScreenBytes}};
    vkCmdCopyBuffer(command, black.buffer, DeviceInput.Handle, 2, input);
    VkDescriptorBufferInfo dispatches {};
    if (endpointFlag.buffer)
    {
        dispatches = {EndpointDispatches.Handle, screen * sizeof(EndpointPasses), sizeof(EndpointPasses)};
        std::array<VkBufferCopy, 5> copies;
        for (u32 i = 0; i <= EndpointIntermediatePasses; ++i)
        {
            const u32 pass = i == EndpointIntermediatePasses ? 4 : i;
            copies[i] = {endpointFlag.offset, dispatches.offset + pass * sizeof(VkDispatchIndirectCommand) +
                         offsetof(VkDispatchIndirectCommand, z), sizeof(u32)};
        }
        vkCmdCopyBuffer(command, endpointFlag.buffer, dispatches.buffer, EndpointIntermediatePasses + 1, copies.data());
        EndpointResultPending[screen] = true;
        // Eligible filters preserve constant native inputs. On a miss the ordinary
        // filter overwrites both planes. No host read or queue wait is needed.
        const VkDeviceSize bytes = ScaledScreenBytes();
        vkCmdFillBuffer(command, DeviceOutput.Handle, 0, bytes, 0xFF000000u);
        vkCmdFillBuffer(command, DeviceOutput.Handle, bytes, bytes, 0xFFFCFCFCu);
        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
            0, 1, &ready, 0, nullptr, 0, nullptr);
    }
    RecordFilter(command, 2, dispatches);
    return {DeviceOutput.Handle,0,DeviceOutput.Size};
}

void VulkanFinalUpscale::RecordEndpoints(VkCommandBuffer command, u32 screen,
    VkDescriptorBufferInfo black, VkDescriptorBufferInfo white,
    VkDescriptorBufferInfo blackOutput, VkDescriptorBufferInfo whiteOutput, VkDescriptorBufferInfo endpointFlag)
{
    RecordEndpointPair(command,screen,black,white,endpointFlag);
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &ready, 0, nullptr, 0, nullptr);
    const VkDeviceSize bytes = ScaledScreenBytes();
    const VkBufferCopy blackCopy {0, blackOutput.offset + screen * bytes, bytes};
    const VkBufferCopy whiteCopy {bytes, whiteOutput.offset + screen * bytes, bytes};
    vkCmdCopyBuffer(command, DeviceOutput.Handle, blackOutput.buffer, 1, &blackCopy);
    vkCmdCopyBuffer(command, DeviceOutput.Handle, whiteOutput.buffer, 1, &whiteCopy);
}

VkDescriptorBufferInfo VulkanFinalUpscale::RecordBitmap(VkCommandBuffer command, u32 screen, const u32* pixels)
{
    std::memcpy(Input.Mapped, pixels, NativeScreenBytes);
    const auto filtered = RecordFallbackRows(command, {Input.Handle, 0, Input.Size}, 0, std::bitset<192>().set());
    if (PostprocessBrightness) RecordBrightness(command, screen, 1);
    return {filtered.buffer, filtered.offset, ScaledScreenBytes()};
}

bool VulkanFinalUpscale::SupportsFallbackRows() const
{
    return Context.GetDispatchBase() && dynamic_cast<const VulkanNNEDI3*>(Neural.get());
}

VkDescriptorBufferInfo VulkanFinalUpscale::RecordFallbackRows(VkCommandBuffer command, VkDescriptorBufferInfo native,
                                                              u32 screen, const std::bitset<192>& rows) const
{
    assert(screen < 2 && native.range >= 2 * NativeScreenBytes);
    if (rows.any())
    {
        // Endpoints have finished using these same work planes and their output.
        const VkMemoryBarrier reuse {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
        constexpr auto stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        vkCmdPipelineBarrier(command, stages, stages, 0, 1, &reuse, 0, nullptr, 0, nullptr);
        const bool sparse = SupportsFallbackRows();
        const VkBufferCopy upload {native.offset + screen * NativeScreenBytes, sparse ? screen * NativeScreenBytes : 0, NativeScreenBytes};
        vkCmdCopyBuffer(command, native.buffer, DeviceInput.Handle, 1, &upload);
        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &ready, 0, nullptr, 0, nullptr);
        if (sparse)
            static_cast<const VulkanNNEDI3&>(*Neural).RecordScreenRows(command, screen, rows);
        else
        {
            // Single-LCD filters use the first workspace plane. Preserve the
            // physical LCD index expected by the selector for a lower-screen result.
            RecordFilter(command, 1);
            if (screen == 1)
            {
                const VkMemoryBarrier copyReady {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                    VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 1, &copyReady, 0, nullptr, 0, nullptr);
                const VkBufferCopy copy {0, ScaledScreenBytes(), ScaledScreenBytes()};
                vkCmdCopyBuffer(command, DeviceOutput.Handle, DeviceOutput.Handle, 1, &copy);
            }
        }
        const VkMemoryBarrier sampled {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &sampled, 0, nullptr, 0, nullptr);
    }
    return {DeviceOutput.Handle, 0, DeviceOutput.Size};
}

bool VulkanFinalUpscale::Render(int slot, const void* top, const void* bottom, bool readback)
{
    if (slot < 0 || slot > 1 || !Wait()) return false;
    auto* input = static_cast<u8*>(Input.Mapped);
    std::memcpy(input, top, NativeScreenBytes);
    std::memcpy(input + NativeScreenBytes, bottom, NativeScreenBytes);

    return SubmitFrame(slot,InputCommands[0],readback);
}

bool VulkanFinalUpscale::RenderGPU(int slot, VkDescriptorBufferInfo source, bool readback, VkCommandBuffer producer, bool applyBrightness,
                                   VkDescriptorBufferInfo retainedLCD, u32 omittedLCD)
{
    if (!source.buffer || source.range < Input.Size || source.offset%4 || slot < 0 || slot > 1) return false;

    if (!Wait()) return false;
    if (omittedLCD == 2 && !retainedLCD.buffer)
    {
        source.range = Input.Size;
        if (!RecordInputCopy(InputCommands[1], source)) return false;
        return SubmitFrame(slot, InputCommands[1], readback, producer, applyBrightness);
    }
    if (omittedLCD >= 2 || (retainedLCD.buffer ? retainedLCD.range != ScaledScreenBytes() : readback)) return false;

    // Single-LCD filters use workspace plane zero. Brightness and the final
    // copy still address the physical LCD selected by scanout.
    const u32 liveLCD = omittedLCD ^ 1u;
    source.offset += liveLCD * NativeScreenBytes;
    source.range = NativeScreenBytes;
    if (!RecordInputCopy(InputCommands[1], source)) return false;
    const auto finish = InputCommands[2];
    const VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    if (vkResetCommandBuffer(finish, 0) != VK_SUCCESS || vkBeginCommandBuffer(finish, &begin) != VK_SUCCESS)
        return false;
    RecordFilter(finish, 1);
    if (PostprocessBrightness && applyBrightness)
        RecordBrightness(finish, liveLCD, 1);
    Vulkan::CopyLCD(finish, {DeviceOutput.Handle, 0, ScaledScreenBytes()}, GPUOutput[slot].Handle, liveLCD);
    if (retainedLCD.buffer) Vulkan::CopyLCD(finish, retainedLCD, GPUOutput[slot].Handle, omittedLCD);
    if (vkEndCommandBuffer(finish) != VK_SUCCESS) return false;
    if (!SubmitFrame(slot, InputCommands[1], false, producer, applyBrightness, finish)) return false;
    if (auto* shadow = LCDRouteShadow::Current())
    {
        using S = LCDRouteShadow;
        if (retainedLCD.buffer)
            shadow->Select(S::Phase::FinalFilter, omittedLCD, 0, 192, {S::Source::RetainedLCD, S::Brightness::InSource,
                           S::Unknown, S::Unknown, 0, S::Replacement::PreviousLCD});
        shadow->Select(S::Phase::FinalFilter, liveLCD, 0, 192,
                       {S::Source::FilteredLCD, applyBrightness ? S::Brightness::Physical : S::Brightness::InSource});
    }
    if (!readback) return true;
    void* top;
    void* bottom;
    return GetFramebuffers(slot, &top, &bottom);
}

bool VulkanFinalUpscale::RenderSingleGPU(int slot,VkDescriptorBufferInfo source)
{
    if (!source.buffer || source.range<NativeScreenBytes || source.offset%4 || slot<0 || slot>1 || !Wait())
        return false;
    source.range=NativeScreenBytes;
    if (!RecordInputCopy(InputCommands[1],source)) return false;
    const auto finish=InputCommands[2];
    const VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,
        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
    if (vkResetCommandBuffer(finish,0)!=VK_SUCCESS || vkBeginCommandBuffer(finish,&begin)!=VK_SUCCESS) return false;
    RecordFilter(finish,1);
    Vulkan::CopyLCD(finish,{DeviceOutput.Handle,0,ScaledScreenBytes()},GPUOutput[slot].Handle,0);
    if (vkEndCommandBuffer(finish)!=VK_SUCCESS) return false;
    return SubmitFrame(slot,InputCommands[1],false,VK_NULL_HANDLE,false,finish);
}

bool VulkanFinalUpscale::RecordInputCopy(VkCommandBuffer command, VkDescriptorBufferInfo source)
{
    if (vkResetCommandBuffer(command,0) != VK_SUCCESS) return false;
    VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (vkBeginCommandBuffer(command,&begin) != VK_SUCCESS) return false;
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    const VkBufferCopy upload {source.offset, 0, source.range};
    vkCmdCopyBuffer(command,source.buffer,DeviceInput.Handle,1,&upload);
    return vkEndCommandBuffer(command) == VK_SUCCESS;
}

bool VulkanFinalUpscale::SubmitFrame(int slot, VkCommandBuffer upload, bool readback, VkCommandBuffer producer, bool applyBrightness, VkCommandBuffer finish)
{
    const auto device = Context.GetDevice();
    if (vkResetFences(device, 1, &Fence) != VK_SUCCESS)
        return false;

    VkSubmitInfo submit {};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    const u32 brightnessOffset = PostprocessBrightness && !applyBrightness ? 4 : 0;
    const VkCommandBuffer filter = finish ? finish : Commands[(readback ? slot : slot+2)+brightnessOffset];
    const VkCommandBuffer commands[] = {producer, upload, filter};
    submit.commandBufferCount = producer ? 3 : 2;
    submit.pCommandBuffers = commands + (producer ? 0 : 1);
    if (vkQueueSubmit(Context.GetQueue(), 1, &submit, Fence) != VK_SUCCESS)
        return false;
    SubmissionPending = true;
    OutputValid[slot] = readback;
    GPUOutputValid[slot] = !readback;
    CompletedSlot = slot;
    return !readback || Wait();
}

bool VulkanFinalUpscale::Wait()
{
    if (SubmissionPending && vkWaitForFences(Context.GetDevice(), 1, &Fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
        return false;
    SubmissionPending = false;
    return true;
}

bool VulkanFinalUpscale::GetFramebuffers(int slot, void** top, void** bottom)
{
    if (slot < 0 || slot > 1 || !Wait()) return false;
    if (!OutputValid[slot]) {
        if (!GPUOutputValid[slot] || !Vulkan::ReadbackBuffer(Context,GPUOutput[slot],Output[slot])) return false;
        OutputValid[slot] = true;
    }
    auto* pixels = static_cast<u8*>(Output[slot].Mapped);
    *top = pixels;
    *bottom = pixels + ScaledScreenBytes();
    return true;
}

}
