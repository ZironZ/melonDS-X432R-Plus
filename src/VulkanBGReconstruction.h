// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <memory>
#include "VulkanArtworkPreparation.h"
#include "VulkanCuNNy.h"
#include "VulkanBGModelWorkspace.h"
#include "VulkanArtworkMask.h"
#include <set>
#include <tuple>
namespace melonDS
{
// CuNNy uses a fixed overlapping workspace; other networks grow a bounded
// full-map workspace to preserve their intermediate edge-clamping behavior.
// Cache allocation/pinning belongs to the native BG revision owner.
class VulkanBGReconstruction
{
public:
    static constexpr u32 Core=128,Halo=16,WorkSize=Core+2*Halo;
    static constexpr VkDeviceSize BudgetBytes=64*1024*1024;
    VulkanBGReconstruction(const Vulkan::Context& context,u32 scale,bool contour=false,RendererSettings::GLScaleAlgorithm algorithm=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,bool nativeRGB=false,bool premultipliedRGB=false):Context(context),Scale(scale),Contour(contour),Algorithm(algorithm),NeuralMask(neuralMask&&contour),MaskAlgorithm(maskAlgorithm),NativeRGB(nativeRGB),PremultipliedRGB(premultipliedRGB),Preparation(context){}
    ~VulkanBGReconstruction();
    bool Init(VkDescriptorBufferInfo native);
    bool NeedsExtent(u32 width,u32 height,bool modelRGB=false)const
    {const auto& map=NativeRGB&&modelRGB?ModelMap:WholeMap;
     return ((NativeRGB||Algorithm!=RendererSettings::GLScaleAlgorithm::CuNNy4x32)&&(!map||width+16>map->GetWidth()||height+16>map->GetHeight()))||
        (NeuralMask&&!PremultipliedRGB&&(!Mask||width+16>Mask->GetWidth()||height+16>Mask->GetHeight()));}
    bool EnsureExtent(u32 width,u32 height,bool modelRGB=false);
    void Record(VkCommandBuffer command,u32 nativeBase,u32 outputBase,u32 width,u32 height,bool clamp,u32 backdrop=~0u,bool modelRGB=false);
    VkDescriptorBufferInfo GetInfo()const{return {Output.Handle,0,Output.Size};}
    u64 GetPatchCount()const{return Patches;}
private:
    const Vulkan::Context& Context;
    const u32 Scale;
    const bool Contour;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    const bool NeuralMask;
    const RendererSettings::AffineAlphaReconstruction MaskAlgorithm;
    const bool NativeRGB,PremultipliedRGB;
    VkDescriptorBufferInfo Native{};
    std::unique_ptr<VulkanBGModelWorkspace> WholeMap,ModelMap;
    std::unique_ptr<VulkanArtworkMask> Mask;
    std::set<std::tuple<u32,u32,bool>> FailedExtents;
    VulkanArtworkPreparation Preparation;
    std::unique_ptr<VulkanCuNNy> Neural;
    Vulkan::Buffer Patch,Output;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Copy=VK_NULL_HANDLE;
    u64 Patches=0;
};
}
