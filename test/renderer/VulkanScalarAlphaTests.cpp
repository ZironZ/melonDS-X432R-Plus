// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanNativeReconstruction.h"
#include "VulkanArtworkReadback.h"
#include <algorithm>
#include <cstdio>
#include <memory>
using namespace melonDS;
namespace {
struct Probe {
    std::unique_ptr<VulkanNativeReconstruction> Model;
    Vulkan::Buffer Output;
    u32 Width,Height;
    void RecordUploads(VkCommandBuffer command){
        vkCmdFillBuffer(command,Output.Handle,0,VK_WHOLE_SIZE,0xDEADBEEFu);
        const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
        Model->RecordSource(command,17,31,Width,Height);
    }
    VkDescriptorBufferInfo GetReconstructedInfo(){return {Output.Handle,0,Output.Size};}
};
bool Check(bool ok,const char* message){if(!ok)std::fprintf(stderr,"Scalar neural alpha: %s\n",message);return ok;}
bool Case(const Vulkan::Context& context,u32 width,u32 height,u32 layers){
    const u32 nativePixels=width*height,layerPixels=nativePixels*16,total=layerPixels*layers;
    Vulkan::Buffer input;const auto device=context.GetDevice();
    if(!Vulkan::CreateHostBuffer(context,input,VkDeviceSize(nativePixels*layers+17)*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    auto* words=static_cast<u32*>(input.Mapped);std::fill_n(words,17,0x12345678u);
    for(u32 layer=0;layer<layers;++layer)std::fill_n(words+17+layer*nativePixels,nativePixels,layer&1?0u:0xFF000000u);
    bool ok=true;
    {
        Probe probe{};probe.Width=width;probe.Height=height;
        probe.Model=VulkanNativeReconstruction::Create(context,4,RendererSettings::GLScaleAlgorithm::NNEDI3,{width,height,layers,true,true});
        ok=Check(Vulkan::CreateDeviceBuffer(context,probe.Output,VkDeviceSize(total+64)*4,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT)&&
            probe.Model&&probe.Model->Init({input.Handle,0,input.Size},17,probe.GetReconstructedInfo()),
            "padded 1024-map alpha must fit the standard storage-buffer range");
        std::vector<u32> actual;
        if(ok)ok=ReadReconstructedArtwork(context,probe,0,total+64,actual);
        if(ok)ok=Check(std::all_of(actual.begin(),actual.begin()+31,[](u32 v){return v==0xDEADBEEFu;})&&
            std::all_of(actual.begin()+31+total,actual.end(),[](u32 v){return v==0xDEADBEEFu;}),"output offset guards changed");
        for(u32 layer=0;ok&&layer<layers;++layer){
            const u32 expected=layer&1?0u:0xFFFFFFFFu;
            ok=Check(std::all_of(actual.begin()+31+layer*layerPixels,actual.begin()+31+(layer+1)*layerPixels,
                [expected](u32 v){return v==expected;}),"constant mask or packed-layer boundary differs");
        }
        probe.Model.reset();Vulkan::DestroyBuffer(device,probe.Output);
    }
    Vulkan::DestroyBuffer(device,input);
    if(ok)std::printf("Scalar neural alpha %ux%u, %u layers, 4x: %u exact pixels plus offset guards\n",width,height,layers,total);
    return ok;
}
}
int RunVulkanScalarAlphaTests(){Vulkan::Context context;if(!context.Init())return 77;return Case(context,1040,1040,1)&&Case(context,1040,520,2)?0:1;}
