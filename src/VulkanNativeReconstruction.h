// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>

#include "RendererSettings.h"
#include "VulkanSupport.h"

namespace melonDS
{

struct VulkanReconstructionSource
{
    u32 Width=256,Height=192,Layers=2;
    bool Artwork=false,AlphaOnly=false;
    // CuNNy can opt into bounded texture views; existing screen/2D views stay fixed.
    bool DynamicViews=false;
    // Texture callers may retain alpha supplied by the selected color model.
    bool PreserveAlpha=false;
    // The decoded texture path resolves color and coverage to RGBA8 attachments.
    bool TextureRGBA8=false;
    // Native top/second RGBA uses GL's native-layer alpha interpolation;
    // opaque artwork and predicted material/cutout masks retain their policies.
    bool NativeLayerRGBA=false;
    // Strict-affine artwork-off still caches nearest prepared RGB; coverage
    // is reconstructed independently with the selected alpha policy.
    bool NativeArtworkRGB=false;
    bool PremultipliedRGB=false;
};

// Reconstruct opaque screens or bounded artwork views into packed output.
// Callers own the source, output, and command completion. Implementations
// retain their own intermediate planes and reuse the shared filter kernels.
class VulkanNativeReconstruction
{
public:
    virtual ~VulkanNativeReconstruction() = default;

    virtual bool Init(VkDescriptorBufferInfo source, u32 nativeWordOffset, VkDescriptorBufferInfo output) = 0;
    virtual void Record(VkCommandBuffer command) const = 0;

    // Artwork views may use a smaller logical shape than the allocated workspace.
    // CuNNy defaults to a fixed overlapping view; DynamicViews opts into bounded
    // views without rebuilding its pipelines. Other artwork models accept them.
    // A nonzero layer count dispatches only that prefix of the existing workspace.
    virtual void RecordSource(VkCommandBuffer command,u32 inputOffset,u32 outputOffset,
                              u32 width=0,u32 height=0,u32 layers=0) const = 0;

    // A full-screen endpoint pair may dispatch indirectly when its filter preserves
    // canonical black and white. The full filter is always a valid fallback.
    virtual void RecordEndpoints(VkCommandBuffer command, VkDescriptorBufferInfo) const { Record(command); }

    static bool Supports(RendererSettings::GLScaleAlgorithm algorithm);
    static bool SupportsArtwork(RendererSettings::GLScaleAlgorithm algorithm);
    static bool SupportsArtworkAlpha(RendererSettings::GLScaleAlgorithm algorithm);
    static const char* Name(RendererSettings::GLScaleAlgorithm algorithm);
    static std::unique_ptr<VulkanNativeReconstruction> Create(const Vulkan::Context& context, int scale,
                                                              RendererSettings::GLScaleAlgorithm algorithm,
                                                              const VulkanReconstructionSource& source = {});
};

}
