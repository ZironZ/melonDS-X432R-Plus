// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanOBJReconstruction.h"
#include "WholeSceneScalePolicy.h"
#include "Platform.h"
#include <cassert>
namespace melonDS
{
// Each immutable product keeps its native allocation and lifetime. Large
// sources borrow four or nine existing output slots; only scratch/pipelines grow.
struct VulkanOBJReconstruction::Workspace
{
    Workspace(const Vulkan::Context& context,u32 scale,u32 extent):Context(context),Scale(scale),Extent(extent),Preparation(context){}
    bool Init(VkDescriptorBufferInfo native,VkDescriptorBufferInfo output,RendererSettings::GLScaleAlgorithm algorithm,bool neuralMask,RendererSettings::AffineAlphaReconstruction maskAlgorithm,bool nativeRGB,bool premultipliedRGB){
        if(!Preparation.Init(native,Extent,Extent,false,false,nativeRGB?1:CachedArtworkPaddingRadius(algorithm)))return false;
        VulkanReconstructionSource source{Extent,Extent,1,true,false};source.NativeArtworkRGB=nativeRGB;source.PremultipliedRGB=premultipliedRGB;source.PreserveAlpha=premultipliedRGB;
        Neural=VulkanNativeReconstruction::Create(Context,Scale,algorithm,source);
        if(!Neural||!Neural->Init(Preparation.GetInfo(),0,output))return false;
        if(neuralMask&&!premultipliedRGB){
            Mask=std::make_unique<VulkanArtworkMask>(Context,Scale,Extent,Extent,false,maskAlgorithm);
            if(!Mask->Init(native,output))return false;
        }
        return true;
    }
    void Record(VkCommandBuffer command,u32 slot,u32 width,u32 height){
        const u32 base=slot*64*64;
        Preparation.Record(command,base,width,height);
        Neural->RecordSource(command,0,base*Scale*Scale);
        if(Mask)Mask->Record(command,base,base*Scale*Scale,width,height,true);
    }
    const Vulkan::Context& Context;
    const u32 Scale,Extent;
    VulkanArtworkPreparation Preparation;
    std::unique_ptr<VulkanNativeReconstruction> Neural;
    std::unique_ptr<VulkanArtworkMask> Mask;
};
VulkanOBJReconstruction::VulkanOBJReconstruction(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,bool neuralMask,RendererSettings::AffineAlphaReconstruction maskAlgorithm,bool nativeRGB,bool premultipliedRGB)
    :Context(context),Scale(scale),Algorithm(algorithm),NeuralMask(neuralMask),MaskAlgorithm(maskAlgorithm),NativeRGB(nativeRGB),PremultipliedRGB(premultipliedRGB){}
VulkanOBJReconstruction::~VulkanOBJReconstruction()
{
    Wide.reset();Large.reset();Normal.reset();
    Vulkan::DestroyBuffer(Context.GetDevice(),Output);
}
bool VulkanOBJReconstruction::Init(VkDescriptorBufferInfo native,u32 capacity)
{
    if(Scale!=2&&Scale!=4)return false;
    if(PremultipliedRGB&&(NativeRGB||!NeuralMask||!UsePremultipliedArtworkRGB(true,Algorithm,MaskAlgorithm)))return false;
    if(!Vulkan::CreateDeviceBuffer(Context,Output,VkDeviceSize(capacity)*64*64*Scale*Scale*sizeof(u32),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    Native=native;Normal=std::make_unique<Workspace>(Context,Scale,64);
    return Normal->Init(native,GetInfo(),Algorithm,NeuralMask,MaskAlgorithm,NativeRGB,PremultipliedRGB);
}
bool VulkanOBJReconstruction::EnsureExtent(u32 width,u32 height)
{
    const u32 extent=OBJReconstructionExtent(width,height);
    if(!extent)return false;
    if(extent==64)return true;
    auto& attempted=extent==192?WideAttempted:LargeAttempted;
    auto& workspace=extent==192?Wide:Large;
    if(!attempted){
        attempted=true;auto next=std::make_unique<Workspace>(Context,Scale,extent);
        if(next->Init(Native,GetInfo(),Algorithm,NeuralMask,MaskAlgorithm,NativeRGB,PremultipliedRGB))workspace=std::move(next);
        else Platform::Log(Platform::LogLevel::Warn,"Vulkan: %u-square OBJ reconstruction workspace unavailable; retaining Spline36\n",extent);
    }
    return bool(workspace);
}
void VulkanOBJReconstruction::Record(VkCommandBuffer command,u32 slot,u32 width,u32 height)
{
    const u32 extent=OBJReconstructionExtent(width,height);
    auto* work=extent==192?Wide.get():extent==128?Large.get():Normal.get();assert(work);
    work->Record(command,slot,width,height);
}
}
