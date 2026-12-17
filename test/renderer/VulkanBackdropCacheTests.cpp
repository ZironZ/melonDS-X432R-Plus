// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanBitmapSources.h"
#include "VulkanArtworkReadback.h"
#include <cstdio>
#include <cstring>
using namespace melonDS;
namespace {
bool Check(bool ok,const char* what){if(!ok)std::fprintf(stderr,"Backdrop cache: %s\n",what);return ok;}
bool Case(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm model,bool neuralMask){
    constexpr u32 size=128,blue=62u<<16,red=62u;
    VulkanBitmapSources cache(context,[]{return true;},scale,true,model,neuralMask);
    std::vector<u8> bytes(512*1024);const auto fill=[&](bool complete,u16 backdrop){
        for(u32 y=0;y<size;++y)for(u32 x=0;x<size;++x){
            u16 color=(x+y)%3?0x83E0:complete?backdrop:0;
            std::memcpy(bytes.data()+2*(y*size+x),&color,2);
        }
    };
    const auto observe=[&]{NonStupidBitField<1024> dirty(0,1024);cache.ObserveMemory(0,bytes.data(),bytes.size(),dirty);};
    fill(false,0);observe();cache.BeginLine(0);const ExtendedBitmapLayout layout{size,size,7,0};
    const u32 source=cache.Find(0,layout);if(source==cache.NoSource)return false;
    u32 a=cache.RequestReconstruction(source,false,blue),b=cache.RequestReconstruction(source,false,red);
    if(!Check(a!=cache.NoSource&&b!=cache.NoSource&&a!=b,"distinct backdrops need distinct products"))return false;
    cache.RecordRow(0,{source});cache.RetainReconstruction(0,source,false,blue);
    cache.RecordRow(1,{source});cache.RetainReconstruction(1,source,false,red);
    const u32 clamped=cache.RequestReconstruction(source,true,blue);
    if(!Check(clamped!=cache.NoSource&&clamped!=a&&clamped!=b,"domain policy needs its own product"))return false;
    cache.RecordRow(2,{source});cache.RetainReconstruction(2,source,true,blue);
    const u32 pixels=size*size*scale*scale;std::vector<u32> bluePixels,redPixels,clampedPixels,again,reference;
    if(!ReadReconstructedArtwork(context,cache,a,pixels,bluePixels)||!ReadReconstructedArtwork(context,cache,b,pixels,redPixels))return false;
    if(!Check(bluePixels!=redPixels,"backdrop color must affect source reconstruction"))return false;
    for(u32 p:bluePixels)if(!Check((p>>24)==255,"prepared product must carry domain opacity, not the original holes"))return false;
    if(!ReadReconstructedArtwork(context,cache,clamped,pixels,clampedPixels)||!Check(clampedPixels!=bluePixels,"clamp and wrap must exercise distinct borders"))return false;
    if(!Check(cache.GetReconstructionCount()==3,"one product per exact policy"))return false;
    if(!Check(cache.RequestReconstruction(source,false,blue)==a,"exact source/policy reuse"))return false;
    if(!ReadReconstructedArtwork(context,cache,a,pixels,again)||!Check(again==bluePixels&&cache.GetReconstructionCount()==3,"warm product changed or was regenerated"))return false;
    // Independent control: fill the native source's holes with the backdrop
    // before using the ordinary reconstruction path. Wrapping makes its whole
    // padded input identical, so all RGB and alpha output must match exactly.
    fill(true,0xFC00);observe();cache.BeginLine(0);const u32 complete=cache.Find(0,layout);
    if(!Check(complete!=cache.NoSource&&complete!=source,"queued native revision must stay immutable"))return false;
    u32 control=cache.RequestReconstruction(complete,false);
    if(control==cache.NoSource||!ReadReconstructedArtwork(context,cache,control,pixels,reference)||
        !Check(reference==bluePixels,"prepared source differs from independently completed opaque source"))return false;
    // Churn native revisions while queued old products remain pinned.
    for(u32 revision=0;revision<cache.Capacity+2;++revision){
        cache.BeginLine(0);u16 color=0x8000u|(revision&31u)|((revision&31u)<<5);
        std::memcpy(bytes.data(),&color,2);observe();if(cache.Find(0,layout)==cache.NoSource)return false;
    }
    if(!ReadReconstructedArtwork(context,cache,a,pixels,again)||!Check(again==bluePixels,"native revision churn overwrote a pinned product"))return false;
    cache.ClearRows(0,576);cache.BeginLine(0);
    u16 changed=0xFFFF;std::memcpy(bytes.data(),&changed,2);observe();const u32 recycled=cache.Find(0,layout);
    if(!Check(recycled==source,"fixture must recycle the oldest released native slot"))return false;
    const u64 before=cache.GetReconstructionCount();const u32 fresh=cache.RequestReconstruction(recycled,false,blue);
    if(fresh==cache.NoSource||!ReadReconstructedArtwork(context,cache,fresh,pixels,again)||
        !Check(cache.GetReconstructionCount()==before+1&&again!=bluePixels,"recycled source returned a stale backdrop product"))return false;
    cache.Reset();observe();cache.BeginLine(0);const u32 reset=cache.Find(0,layout);
    const u32 resetProduct=cache.RequestReconstruction(reset,false,blue);
    if(resetProduct==cache.NoSource||!ReadReconstructedArtwork(context,cache,resetProduct,pixels,reference)||
        !Check(reference==again&&cache.GetReconstructionCount()==1,"reset retains stale policies or changes reconstructed data"))return false;
    std::printf("Backdrop cached model=%s scale=%u neuralMask=%d: exact opaque-source control, immutable policies, pinned churn, slot reuse and reset passed\n",
        VulkanNativeReconstruction::Name(model),scale,neuralMask);
    return true;
}
}
int RunVulkanBackdropCacheTests(){
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(bool mask:{false,true})
        for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::ArtCNN})
            if(!Case(context,scale,model,mask))return 1;
    return 0;
}
