// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <memory>
#include "VulkanNativeReconstruction.h"
#include "VulkanArtworkPreparation.h"
#include "VulkanArtworkMask.h"
#include "OBJReconstructionExtent.h"

namespace melonDS
{
// One bounded workspace, reused serially for immutable source revisions.
// Output slots share native artwork lifetimes and pinning; no second LRU.
class VulkanOBJReconstruction
{
public:
    VulkanOBJReconstruction(const Vulkan::Context& context, u32 scale,RendererSettings::GLScaleAlgorithm algorithm=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,bool nativeRGB=false,bool premultipliedRGB=false);
    ~VulkanOBJReconstruction();
    bool Init(VkDescriptorBufferInfo native, u32 capacity);
    // Caller completes pending commands before creating additional scratch.
    bool NeedsExtent(u32 width,u32 height)const
    {
        const u32 extent=OBJReconstructionExtent(width,height);
        return (extent==128&&!LargeAttempted)||(extent==192&&!WideAttempted);
    }
    bool EnsureExtent(u32 width,u32 height);
    void Record(VkCommandBuffer command, u32 slot, u32 width, u32 height);
    VkDescriptorBufferInfo GetInfo() const { return {Output.Handle, 0, Output.Size}; }
private:
    const Vulkan::Context& Context;
    const u32 Scale;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    const bool NeuralMask;
    const RendererSettings::AffineAlphaReconstruction MaskAlgorithm;
    const bool NativeRGB,PremultipliedRGB;
    struct Workspace;
    Vulkan::Buffer Output;
    VkDescriptorBufferInfo Native{};
    std::unique_ptr<Workspace> Normal,Large,Wide;
    bool LargeAttempted=false,WideAttempted=false;
};
}
