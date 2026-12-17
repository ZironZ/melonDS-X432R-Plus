// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanArtworkPreparation.h"
#include "VulkanArtworkReadback.h"
#include "NativeArtworkColor.h"
#include <cmath>
#include <cstdio>
using namespace melonDS;
namespace {
struct PreparedRun {
    VulkanArtworkPreparation& Preparation;bool Clamp;u32 Backdrop;
    void RecordUploads(VkCommandBuffer command){Preparation.Record(command,0,16,16,-8,-8,Clamp,32,32,Backdrop);}
    VkDescriptorBufferInfo GetReconstructedInfo()const{return Preparation.GetInfo();}
};
u32 BackdropRGBA(u32 color){u32 out=0xFF000000;
    for(u32 shift:{0u,8u,16u})out|=u32(std::floor(double((color>>shift)&63)*255/63+.5))<<shift;
    return out;
}
}
int RunVulkanBackdropPreparationTests(){
    Vulkan::Context context;if(!context.Init())return 77;
    Vulkan::Buffer native;if(!Vulkan::CreateHostBuffer(context,native,16*16*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return 1;
    auto* source=static_cast<u32*>(native.Mapped);
    for(u32 y=0;y<16;++y)for(u32 x=0;x<16;++x)source[y*16+x]=(x+y)%3?EncodeNativeArtworkColor(0xFF003F00):0;
    VulkanArtworkPreparation preparation(context);
    bool ok=preparation.Init({native.Handle,0,native.Size},32,32,true);
    u32 checked=0;
    if(ok)for(bool clamp:{false,true})for(u32 backdrop:{~0u,0u,0x00191109u,0x003F0021u}){
        PreparedRun run{preparation,clamp,backdrop};std::vector<u32> pixels;
        if(!ReadReconstructedArtwork(context,run,0,32*32,pixels)){ok=false;break;}
        for(s32 y=0;y<32&&ok;++y)for(s32 x=0;x<32;++x){
            s32 sx=x-8,sy=y-8;
            if(!clamp){sx=(sx%16+16)%16;sy=(sy%16+16)%16;}
            const bool authored=sx>=0&&sy>=0&&sx<16&&sy<16&&(sx+sy)%3;
            const u32 actual=pixels[y*32+x];
            if(backdrop==~0u){
                ok=(actual>>24)==(authored?255u:0u)&&(!authored||actual==0xFF00FF00u);
            }else ok=actual==(authored?0xFF00FF00u:BackdropRGBA(backdrop));
            if(!ok){std::fprintf(stderr,"Backdrop prep clamp=%d policy=%08X xy=%d,%d authored=%d actual=%08X\n",clamp,backdrop,x,y,authored,actual);break;}
            ++checked;
        }
    }
    // The preparation destructor needs the context, not the source buffer.
    vkQueueWaitIdle(context.GetQueue());Vulkan::DestroyBuffer(context.GetDevice(),native);
    if(ok)std::printf("Backdrop source preparation: %u clamp/wrap/raw/precomposed texels exact; authored alpha and finite-domain holes verified\n",checked);
    return ok?0:1;
}
