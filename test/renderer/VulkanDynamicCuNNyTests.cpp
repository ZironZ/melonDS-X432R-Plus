// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanCuNNy.h"
#include "VulkanArtworkReadback.h"
#include <algorithm>
#include <array>
#include <memory>
#include <vector>
#include <cstdio>
#include <cstring>
using namespace melonDS;
namespace {
struct View {
    std::unique_ptr<VulkanCuNNy> Model;
    Vulkan::Buffer Output;
    u32 Width,Height;
    void RecordUploads(VkCommandBuffer cmd){
        vkCmdFillBuffer(cmd,Output.Handle,0,VK_WHOLE_SIZE,0xDEADBEEFu);
        const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
        Model->RecordSource(cmd,17,31,Width,Height);
    }
    VkDescriptorBufferInfo GetReconstructedInfo(){return {Output.Handle,0,Output.Size};}
};
bool Check(bool ok,const char* what){if(!ok)std::fprintf(stderr,"Dynamic CuNNy: %s\n",what);return ok;}
bool Cases(const Vulkan::Context& context,u32 scale){
    Vulkan::Buffer input;const auto device=context.GetDevice();
    if(!Vulkan::CreateHostBuffer(context,input,(64*64+17)*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    bool ok=true;u32 maxError=0;u64 checked=0;
    {
        View dynamic{};dynamic.Model=std::make_unique<VulkanCuNNy>(context,scale,64,64,1,true,true);
        const auto bytes=(64*64*scale*scale+64)*4;
        if(!Vulkan::CreateDeviceBuffer(context,dynamic.Output,bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT)||
            !dynamic.Model->Init({input.Handle,0,input.Size},0,dynamic.GetReconstructedInfo()))ok=false;
        for(auto shape:{std::array<u32,2>{64,64},{8,32},{32,8},{16,16},{23,19},{64,64}}){
            if(!ok)break;const u32 width=shape[0],height=shape[1];
            auto* source=static_cast<u32*>(input.Mapped)+17;
            for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)
                source[y*width+x]=((x*71+y*37)&255)|(((x*23+y*89)&255)<<8)|(((x*97+y*11)&255)<<16)|(((x+y*3)%7?255u:0u)<<24);
            View fixed{};fixed.Width=dynamic.Width=width;fixed.Height=dynamic.Height=height;
            fixed.Model=std::make_unique<VulkanCuNNy>(context,scale,width,height,1,true);
            if(!Vulkan::CreateDeviceBuffer(context,fixed.Output,bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT)||
                !fixed.Model->Init({input.Handle,0,input.Size},0,fixed.GetReconstructedInfo()))ok=false;
            std::vector<u32> actual,expected,guarded,repeat;const u32 count=width*height*scale*scale;
            if(ok)ok=ReadReconstructedArtwork(context,dynamic,31,count,actual)&&ReadReconstructedArtwork(context,fixed,31,count,expected)&&
                ReadReconstructedArtwork(context,dynamic,31,count,repeat)&&Check(actual==repeat,"repeated view changes")&&
                ReadReconstructedArtwork(context,dynamic,0,bytes/4,guarded);
            if(ok)ok=Check(std::all_of(guarded.begin(),guarded.begin()+31,[](u32 c){return c==0xDEADBEEFu;})&&
                std::equal(actual.begin(),actual.end(),guarded.begin()+31)&&
                std::all_of(guarded.begin()+31+count,guarded.end(),[](u32 c){return c==0xDEADBEEFu;}),"logical view writes outside its output region");
            if(ok)for(u32 p=0;p<count;++p)for(u32 shift:{0u,8u,16u}){
                const u32 error=std::abs(s32((actual[p]>>shift)&255)-s32((expected[p]>>shift)&255));maxError=std::max(maxError,error);
                if(!Check(error<=1,"dynamic shape differs beyond one RGB8 step from its independently sized static model")){ok=false;break;}
                ++checked;
            }
            fixed.Model.reset();Vulkan::DestroyBuffer(device,fixed.Output);
        }
        dynamic.Model.reset();Vulkan::DestroyBuffer(device,dynamic.Output);
    }
    Vulkan::DestroyBuffer(device,input);
    if(ok)std::printf("Dynamic CuNNy %ux: %llu checked RGB channels, maximum error %u; grow/shrink/return/offset guards pass\n",scale,static_cast<unsigned long long>(checked),maxError);
    return ok;
}
}
int RunVulkanDynamicCuNNyTests(){Vulkan::Context context;if(!context.Init())return 77;return Cases(context,2)&&Cases(context,3)&&Cases(context,4)?0:1;}
