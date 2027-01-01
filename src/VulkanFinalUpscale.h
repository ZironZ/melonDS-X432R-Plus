// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VULKAN_FINAL_UPSCALE_H
#define VULKAN_FINAL_UPSCALE_H

#include <array>
#include <bitset>
#include <algorithm>
#include <memory>

#include "RendererSettings.h"
#include "VulkanSupport.h"
#include "VulkanShaderPrograms.h"
#include "VulkanNativeReconstruction.h"

namespace melonDS
{

class VulkanFinalUpscale
{
public:
    // LCD row control: neutral Postprocessing rows keep the scaler's full RGB precision.
    static constexpr u32 PreserveFilteredColor = VulkanShaders::PreserveFilteredColor;

    explicit VulkanFinalUpscale(const Vulkan::Context& context, int scale = 2)
        : Context(context), Scale(std::clamp(scale, 2, RendererSettings::MaxVulkanRasterScale)) {}
    int GetWidth() const { return 256 * Scale; }
    int GetHeight() const { return 192 * Scale; }
    ~VulkanFinalUpscale();

    VulkanFinalUpscale(const VulkanFinalUpscale&) = delete;
    VulkanFinalUpscale& operator=(const VulkanFinalUpscale&) = delete;

    // Optional latched uvec4 rows use the scene ABI: control/brightness in y.
    // This applies master brightness after reconstruction, as GL postprocessing does.
    // Scanout's final input carries shifted DS codes. Expand these only on
    // physical LCD output, never for internal endpoints or captured artwork.
    enum class LCDEncoding { KeepFilteredRange, ExpandShiftedRGB6 };
    bool Init(RendererSettings::GLScaleAlgorithm algorithm = RendererSettings::GLScaleAlgorithm::Spline36,
              VkDescriptorBufferInfo postprocessControls = {},
              LCDEncoding lcdEncoding = LCDEncoding::KeepFilteredRange);
    bool Render(int slot, const void* top, const void* bottom, bool readback = true);
    // Two packed native BGRA8 displays; avoids staging a GPU-produced frame
    // through CPU memory before reconstruction. Source must support transfer reads.
    // An optional ended producer command joins the input copy and final filter
    // in one submission. It uses Context's queue/pool and stays alive until Wait;
    // failed preparation/submission leaves it unsubmitted. The final fence then
    // retires the entire batch, including the producer's input readers.
    // If omittedLCD is 0 or 1, filter only the other LCD. For an omitted LCD
    // without a retained source the caller must supply its pixels before display.
    bool RenderGPU(int slot, VkDescriptorBufferInfo source, bool readback = true,
                   VkCommandBuffer producer = VK_NULL_HANDLE, bool applyBrightness = true,
                   VkDescriptorBufferInfo retainedLCD = {}, u32 omittedLCD = 2);
    // Filter one opaque plane without display brightness. Only plane zero
    // of GetGPUOutput(slot) belongs to this submission.
    bool RenderSingleGPU(int slot, VkDescriptorBufferInfo source);
    // Record a black/white endpoint pair in the caller's command buffer after
    // Wait(). Both native ranges are in one buffer. The display owner retires
    // its submission before the next frame can reuse the workspace.
    void RecordEndpoints(VkCommandBuffer command, u32 screen,
        VkDescriptorBufferInfo black, VkDescriptorBufferInfo white,
        VkDescriptorBufferInfo blackOutput, VkDescriptorBufferInfo whiteOutput,
        VkDescriptorBufferInfo endpointFlag = {});
    // Transient black/white planes. Consume before recording the next filter.
    VkDescriptorBufferInfo RecordEndpointPair(VkCommandBuffer command, u32 screen,
        VkDescriptorBufferInfo black, VkDescriptorBufferInfo white, VkDescriptorBufferInfo endpointFlag = {});
    bool CanCheckEndpoints() const { return EndpointDispatches.Mapped != nullptr; }
    u32 SelectEndpointChecks(u32 screens);
    // Like RecordFallbackRows, the caller waits before reuse. The source
    // is a single shifted BGRA bitmap and the result is ready for the LCD.
    VkDescriptorBufferInfo RecordBitmap(VkCommandBuffer command, u32 screen, const u32* pixels);
    bool SupportsFallbackRows() const;
    // Transient Hybrid input. Only the selected rows are valid until the next filter.
    VkDescriptorBufferInfo RecordFallbackRows(VkCommandBuffer command, VkDescriptorBufferInfo native,
                                               u32 screen, const std::bitset<192>& rows) const;
    // GPU-only frames can feed subsequent work on Context's queue immediately.
    // CPU reads, command/input reuse, and destruction must finish their producer.
    bool Wait();
    bool GetFramebuffers(int slot, void** top, void** bottom);
    VkDescriptorBufferInfo GetGPUOutput() const { return GetGPUOutput(CompletedSlot); }
    // GPU-only frames retain a separate product per slot. A frame submitted
    // for CPU readback has a transient GPU view only while it is current;
    // older CPU-only slots remain available through GetFramebuffers().
    VkDescriptorBufferInfo GetGPUOutput(int slot) const {
        if (slot < 0 || slot > 1 || CompletedSlot < 0 ||
            (!GPUOutputValid[slot] && (slot != CompletedSlot || !OutputValid[slot]))) return {};
        const auto& output = GPUOutputValid[slot] ? GPUOutput[slot] : DeviceOutput;
        return {output.Handle,0,output.Size};
    }

private:
    VkDescriptorSet FilterSet = VK_NULL_HANDLE;
    void RecordBrightness(VkCommandBuffer command, u32 firstLCD, u32 layers) const;
    void RecordFilter(VkCommandBuffer command, u32 layers = 2, VkDescriptorBufferInfo dispatches = {}) const;
    // Each LCD has separate indirect commands. The GPU writes only their Z words.
    Vulkan::Buffer EndpointDispatches;
    u32 EndpointIntermediatePasses = 0;
    std::array<bool, 2> EndpointResultPending {};
    std::array<u32, 2> EndpointRetryDelay {};
    bool RecordInputCopy(VkCommandBuffer command, VkDescriptorBufferInfo source);
    bool SubmitFrame(int slot, VkCommandBuffer upload, bool readback, VkCommandBuffer producer = VK_NULL_HANDLE,
                     bool applyBrightness = true, VkCommandBuffer finish = VK_NULL_HANDLE);
    VkDeviceSize ScaledScreenBytes() const { return VkDeviceSize(GetWidth()) * GetHeight() * sizeof(u32); }
    const Vulkan::Context& Context;
    const int Scale;
    std::unique_ptr<VulkanNativeReconstruction> Neural;
    Vulkan::Buffer Input;
    Vulkan::Buffer DeviceInput;
    Vulkan::Buffer DeviceOutput;
    Vulkan::Buffer EdgeInfo;
    std::array<Vulkan::Buffer, 2> Output {};
    std::array<Vulkan::Buffer, 2> GPUOutput {};
    // Optional second quartet keeps intermediate Hybrid endpoint images in the
    // pre-brightness domain while reusing the same reconstruction workspace.
    std::array<VkCommandBuffer, 8> Commands {};
    u32 CommandCount = 4;
    std::array<VkCommandBuffer,3> InputCommands {}; // CPU input, GPU input, single live LCD filter and retained LCD copy
    std::array<bool, 2> OutputValid {};
    std::array<bool, 2> GPUOutputValid {};
    int CompletedSlot = -1;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorPool DescriptorPool = VK_NULL_HANDLE;
    VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkPipeline Preprocess = VK_NULL_HANDLE;
    VkPipeline PostprocessBrightness = VK_NULL_HANDLE;
    VkFence Fence = VK_NULL_HANDLE;
    bool SubmissionPending = false;
};

}

#endif
