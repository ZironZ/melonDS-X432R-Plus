// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU_VulkanScanout.h"
#include "VulkanScanoutInput.h"
#include "GPU3D_Vulkan.h"
#include "VulkanScanoutPass.h"

namespace melonDS
{
// Inspect the actual scanout resources without deriving another renderer.
struct VulkanScanoutProbe
{
    static std::array<int,4> BlendedPatch(VulkanScanoutRenderer& renderer,u32 screen)
    {
        const auto patch=renderer.GetPresentationDemand().ArtworkPatch[screen];
        return {patch.Left,patch.Top,patch.Right,patch.Bottom};
    }

    static bool HasSpritePlanes(const VulkanScanoutRenderer& renderer) { return bool(renderer.SpritePlanes); }
    static VulkanMoviePresentation* Movies(VulkanScanoutRenderer& renderer) { return renderer.Movies.get(); }
    static const Vulkan::Context& Context(const VulkanScanoutRenderer& renderer) { return renderer.Context; }
    static VkPipeline PresentationPipeline(const VulkanScanoutRenderer& renderer)
    {
        return renderer.Presentation ? renderer.Presentation->Pipeline : VK_NULL_HANDLE;
    }
    static size_t ScanoutPipelineCount(const VulkanScanoutRenderer& renderer)
    {
        return renderer.ScanoutPipelines->Programs.size();
    }
    static VulkanRenderer3D& Raster(VulkanScanoutRenderer& renderer) { return renderer.Raster(); }
    static void StageSubBitmapCopy(VulkanScanoutRenderer& renderer,u32 bank,const u8* bytes)
    {
        // The synthetic scanlines bypass the core's capture allocation flags.
        // Seed the same provenance as a completed LCDC -> RAM -> sub BG DMA.
        auto& copies=renderer.CopiedCaptures;
        renderer.CopiedBanks[copies.Store(0,bytes)]=bank;
        copies.NoteCopy(0,0x06200000u,CaptureCopyTracker::ImageBytes);
    }
    static VkDescriptorBufferInfo DeviceInputs(const VulkanScanoutRenderer& renderer)
    {
        return renderer.Presentation->GetDeviceInputs();
    }
    static void KeepEdgeInputs(VulkanScanoutRenderer& renderer)
    {
        renderer.MaskedEdgeCandidates=renderer.MaskedBackgroundCandidates=0;
    }
    static VkDescriptorBufferInfo EdgeInputs(VulkanScanoutRenderer& renderer)
    {
        return {renderer.Presentation->GetOutput().buffer,renderer.MaskedEdgeOffset*sizeof(u32),VK_WHOLE_SIZE};
    }
    static const VulkanScanoutLayout::FrameInput& Inputs(VulkanScanoutRenderer& renderer)
    {
        return *static_cast<const VulkanScanoutLayout::FrameInput*>(renderer.Presentation->CaptureInputs());
    }
    static bool PendingCaptureChunk(const VulkanScanoutRenderer& r, u32 bank, u32 chunk)
    {
        return r.BatchWrites[bank].test(chunk);
    }
    static bool PreciseCaptureRow(const VulkanScanoutRenderer& r, u32 bank, u32 row)
    {
        return r.PrecisionCaptureRows[bank].test(row);
    }
    static bool EnhancedCaptureChunk(const VulkanScanoutRenderer& r, u32 bank, u32 chunk)
    {
        return r.EnhancedChunks[bank].test(chunk);
    }
    static bool BatchedFromStart(const VulkanScanoutRenderer& r) { return r.First==0; }
    static bool NativeLCD(const VulkanScanoutRenderer& r) { return r.Native3DForLCD; }
    static bool NativeStack(const VulkanScanoutRenderer& r) { return r.NativeStackProductsSlot == int(r.BackBuffer ^ 1); }
    static auto Algorithm(const VulkanScanoutRenderer& renderer) { return renderer.OrdinaryAlgorithm; }
};
}
