// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D_Vulkan.h"
#include <array>
#include <bitset>
namespace melonDS {
// Private endpoint/foreground workspace. The display owner retires submissions
// and window readers; no endpoint becomes a guest capture or CPU native image.
class VulkanHybridCompositor
{
public:
    using LCDRows = std::array<std::bitset<192>,2>;
    enum Product : u32 { Black, White, Foreground, Base, ProductCount };
    struct Settings {
        bool WindowEdgeAssist = false, Target2AlphaBlendAssist = false;
        bool NativeEffectGuard = false, Foreground2DBase = false;
        bool StrictAffine = false, MaskedEdges = false;
        bool Conservative = true;
        bool CleanLegacy = false, SourceBoundaryGuard = false;
        bool DebugTint = false;
        bool LegacyUnderlay = false;
        bool LiveAffineArtwork = false;
        // Half-open native bounds on one certified LCD, empty by default.
        u32 PaneScreens = 0;
        std::array<u32,4> PaneBounds {};
        // Only fragmentation hands LCD encoding to the final filter. A
        // localized HUD patch still needs the normal Hybrid surroundings.
        std::array<u32,12> FinalRows {}, FilteredRows {};
        LCDRows ReplacedRows {};
        bool HasSameLayout(const Settings& other)const {
            return Conservative==other.Conservative&&CleanLegacy==other.CleanLegacy;
        }
    };
    VulkanHybridCompositor(const Vulkan::Context& context,u32 scale):Context(context),Scale(scale){}
    ~VulkanHybridCompositor();
    VulkanHybridCompositor(const VulkanHybridCompositor&) = delete;
    VulkanHybridCompositor& operator=(const VulkanHybridCompositor&) = delete;
    bool Init(VkDescriptorBufferInfo layers,VkDescriptorBufferInfo controls,VkDescriptorBufferInfo metadata,
              VkDescriptorBufferInfo resolved3D,bool conservative=true,bool legacy=false,
              VkDescriptorBufferInfo foreground={}, VkDescriptorBufferInfo base={});
    VkDescriptorBufferInfo GetInfo(Product product) const;
    // All previous descriptor users must be complete. Raw raster uses the
    // existing presentation lifetime, before its next 3D producer overwrites it.
    bool Bind(const VulkanRenderer3D::RasterImage& raster,VkDescriptorBufferInfo fallback,VkDescriptorBufferInfo output,
              const VkDescriptorBufferInfo* capture = nullptr);
    bool SupportsLegacyCandidate()const{return LegacySupported;}
    bool BindLegacyCandidate(VkDescriptorBufferInfo source);
    bool CanRetainRaster() const { return RasterRetentionSupported; }
    bool CanStoreCaptureOverlay() const { return Products[White].Size == 2 * Products[Black].Size; }
    // Expand the sampled source rows to the rows touched by dispatch. On a
    // device without dispatch-base the compositor needs both complete LCDs.
    LCDRows CoverDispatchRows(LCDRows rows) const;
    void Record(VkCommandBuffer command,const Settings& settings, u32 liveMask = 0, u32 previousMask = 0, u32 parity = 0,
                std::optional<u32> captureBackdrop = {}, u32 retainPresentationMask = 0, bool useLayerSpace = false) const;
private:
    u32 RowsPerBand() const;
    const Vulkan::Context& Context;
    const u32 Scale;
    bool Conservative = true;
    bool RasterRetentionSupported = false;
    bool LegacySupported = false, LegacyBound = false;
    std::array<Vulkan::Buffer,ProductCount> Products {};
    VkSampler Sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkDescriptorSet Set = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
};
}
