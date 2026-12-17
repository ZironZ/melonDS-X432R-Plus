// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU3D_Vulkan.h"
#include "NDS.h"
#include "VulkanTestScene.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
using namespace melonDS;
namespace {
bool Check(bool ok,const char* message){if(!ok)std::fprintf(stderr,"Deferred texture: %s\n",message);return ok;}
void Write(GPU& gpu,u32 bank,u32 address,u16 value){std::memcpy(gpu.VRAM[bank]+address,&value,2);gpu.VRAMDirty[bank][address/512]=true;}
bool Read(VulkanRenderer3D& renderer,std::vector<u32>& native,std::vector<u32>& enhanced){
    const auto* p=renderer.ReadNativeRaster();if(!Check(p,"native raster unavailable"))return false;native.assign(p,p+256*192);
    int w,h;return Check(renderer.ReadRasterRGBA(w,h,enhanced),"enhanced raster unavailable");
}
bool Run(Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm model){
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    const u32 size=scale==5?64:8;
    const u32 secondSource=size*size*2;
    for(u32 y=0;y<size;++y)for(u32 x=0;x<size;++x){
        gpu.VRAM_A[y*size+x]=u8(0xE0|((x+y*3)&31));
        gpu.VRAM_A[secondSource+y*size+x]=u8((x*3+y*7)&31);
    }
    gpu.VRAMDirty[0][0]=true;
    for(u32 p=0;p<256;++p)Write(gpu,4,p*2,u16((p&31)|(((p*7)&31)<<5)|(((p*11)&31)<<10)));
    Vertex vertices[2][3]{};melonDS::Polygon polygons[2]{};
    for(u32 i=0;i<2;++i){
        TestScenes::SetTriangle(gpu.GPU3D,polygons[i],vertices[i]);
        for(auto& v:vertices[i])for(auto& c:v.FinalColor)c=511;
        if(i)for(auto& v:vertices[i]){v.FinalPosition[0]+=110;v.HiresPosition[0]+=110*16;}
        vertices[i][1].TexCoords[1]=vertices[i][2].TexCoords[0]=size*16;
        polygons[i].TexParam=(i?((4u<<26)|(secondSource/8)):(1u<<26)) | (scale==5?(3u<<20)|(3u<<23):0);
        gpu.GPU3D.RenderPolygonRAM[i]=&polygons[i];
    }
    gpu.GPU3D.RenderPolygonRAM[0]=&polygons[0];
    gpu.GPU3D.RenderNumPolygons=2;gpu.GPU3D.RenderDispCnt=1;
    auto reference=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);
    // Two native sources and their pending/promoted variants fill four slots.
    // A promotion must replace its key without reserving a fifth entry.
    auto deferred=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context,VulkanRenderer3D::TextureCacheLimits{u64(size)*size*scale*scale*2+2*size*size,4});
    if(!reference->Init()||!deferred->Init())return false;
    deferred->SetRenderSettings(scale,false,true,model);
    deferred->SetDeferredTextureScaling(true);
    // The frontend uses this native-only async path exclusively at scale 1;
    // enhanced presentation uses the separate scaled GPU compositor.
    reference->SetRenderSettings(scale);reference->RenderFrame();
    std::vector<u32> native,nearest,expectedNative,expected,actual;
    if(!Read(*reference,expectedNative,nearest))return false;
    reference->SetRenderSettings(scale,false,true,model);reference->RenderFrame();
    if(!Read(*reference,expectedNative,expected)||!Check(expected!=nearest,"fixture must change enhanced pixels"))return false;
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+secondSource+size*size),palette(gpu.VRAM_E,gpu.VRAM_E+512);
    for(u32 frame=0;frame<11;++frame){
        if(frame==4){u16 unchanged;std::memcpy(&unchanged,gpu.VRAM_E+2,2);Write(gpu,0,0x10000,0xFFFF);Write(gpu,4,0x4000,0x1234);Write(gpu,4,2,unchanged);}
        deferred->RenderFrame();if(!Read(*deferred,native,actual))return false;
        const auto stats=deferred->GetTextureCacheStats();const u32 promotions=frame<9?0:frame-8;
        if(!Check(native==expectedNative,"promotion changes native raster")||
           !Check(stats.Uploads==2+promotions&&stats.Promotions==promotions&&stats.PendingPromotions==2-promotions,
                  "stable source must queue after eight frames and promote one per following frame")||
           !Check(frame>=9||actual==nearest,"pending source must retain native sampling")||
           !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A)&&std::equal(palette.begin(),palette.end(),gpu.VRAM_E),"enhancement changes guest bytes"))return false;
    }
    if(!Check(actual==expected,"completed promotions differ from synchronous enhancement"))return false;
    if(scale==5&&!Check(deferred->GetTextureCacheStats().RetainedTexels>=2*320*320,"both promoted 64x64 images must retain 320x320 texels"))return false;
    const auto warm=deferred->GetTextureCacheStats().Uploads;
    deferred->RenderFrame();if(!Read(*deferred,native,actual)||!Check(actual==expected&&deferred->GetTextureCacheStats().Uploads==warm,"warm promoted resources rebuild"))return false;

    // The large-grid case covers the normal promotion lifecycle. The smaller
    // pair below additionally exercises shared dirty pages during invalidation.
    if(size==64) {
        std::puts("Deferred 64x64 textures promoted to distinct 320x320 resources and reused");
        return true;
    }

    // A used palette write on the exact queued-promotion boundary must cancel
    // the stale revision before any enhancement is submitted.
    deferred->Reset();for(u32 frame=0;frame<9;++frame){deferred->RenderFrame();if(!Read(*deferred,native,actual))return false;}
    Write(gpu,4,2,0x03E0);deferred->RenderFrame();
    // Two renderer instances share one emulated GPU in this fixture. Dirty
    // flags are consumed by the first observer; reset the independent oracle
    // so it decodes the current palette instead of retaining its old snapshot.
    reference->Reset();
    reference->SetRenderSettings(scale);reference->RenderFrame();
    if(!Read(*reference,expectedNative,nearest)||!Read(*deferred,native,actual))return false;
    auto stats=deferred->GetTextureCacheStats();
    if(!Check(stats.Promotions==0&&stats.Uploads==4&&stats.PendingPromotions==2,"changed palette must restart both pending revisions")||
       !Check(actual==nearest&&native==expectedNative,"stale queued enhancement escaped invalidation"))return false;
    // Turning deferral off is synchronous, not a permanent native fallback.
    deferred->SetDeferredTextureScaling(false);deferred->RenderFrame();
    reference->SetRenderSettings(scale,false,true,model);reference->RenderFrame();
    if(!Read(*reference,expectedNative,expected)||!Read(*deferred,native,actual)||
       !Check(actual==expected&&native==expectedNative&&deferred->GetTextureCacheStats().PendingPromotions==0,"disabling deferral must resolve pending variants"))return false;

    // Changing models while queued must not spend the budget on stale settings.
    deferred->Reset();deferred->SetDeferredTextureScaling(true);
    for(u32 frame=0;frame<9;++frame){deferred->RenderFrame();if(!Read(*deferred,native,actual))return false;}
    const auto next=model==RendererSettings::GLScaleAlgorithm::Spline36?RendererSettings::GLScaleAlgorithm::CuNNy4x32:RendererSettings::GLScaleAlgorithm::Spline36;
    deferred->SetRenderSettings(scale,false,true,next);deferred->RenderFrame();
    if(!Read(*deferred,native,actual)||!Check(actual==nearest&&deferred->GetTextureCacheStats().Promotions==0,"queued old model promoted after settings changed"))return false;
    deferred->SetDeferredTextureScaling(false);deferred->RenderFrame();reference->SetRenderSettings(scale,false,true,next);reference->RenderFrame();
    if(!Read(*reference,expectedNative,expected)||!Read(*deferred,native,actual)||!Check(actual==expected&&native==expectedNative,"new model promotion output"))return false;

    // Mip/alpha policy changes also invalidate queued resource intent.
    // A stale request must not promote the new key ahead of its stability age.
    for(u32 policy=0;policy<(model==RendererSettings::GLScaleAlgorithm::Spline36?4u:3u);++policy)
    {
        deferred->Reset();deferred->SetDeferredTextureScaling(true);
        RendererSettings::TextureFilterSettings filter;filter.Anisotropy=4;
        filter.MipmapAlphaHandling=policy==2;
        deferred->SetRenderSettings(scale,false,true,model,RendererSettings::TextureAlpha::Bilinear,false,false,filter);
        for(u32 frame=0;frame<9;++frame){deferred->RenderFrame();if(!Read(*deferred,native,actual))return false;}
        RendererSettings::TextureScalingSettings source;
        filter.MipmapAlphaHandling=policy!=3;filter.TopologyAwareMipHandling=policy==1;source.QualityAlphaHandling=policy==1;
        source.SourceMips=policy==2;
        source.LegacyAlphaHandling=policy==3;
        reference->SetRenderSettings(scale,false,false,model,RendererSettings::TextureAlpha::Bilinear,false,false,filter,source);
        reference->RenderFrame();if(!Read(*reference,expectedNative,nearest))return false;
        deferred->SetRenderSettings(scale,false,true,model,RendererSettings::TextureAlpha::Bilinear,false,false,filter,source);
        deferred->RenderFrame();
        const bool samePolicy=policy==2 && (scale&(scale-1))!=0;
        if(!Read(*deferred,native,actual)||!Check(native==expectedNative &&
            deferred->GetTextureCacheStats().Promotions==(samePolicy?1u:0u) && (samePolicy||actual==nearest),
            "promotion must follow effective mip policy and preserve the native image"))return false;
        deferred->SetDeferredTextureScaling(false);deferred->RenderFrame();
        reference->SetRenderSettings(scale,false,true,model,RendererSettings::TextureAlpha::Bilinear,false,false,filter,source);
        reference->RenderFrame();
        if(!Read(*reference,expectedNative,expected)||!Read(*deferred,native,actual)||
            !Check(actual==expected&&native==expectedNative,"mip/alpha policy change differs from synchronous enhancement"))return false;
    }
    deferred->Reset();deferred->SetDeferredTextureScaling(true);deferred->SetRenderSettings(scale,false,true,model);
    for(u32 frame=0;frame<9;++frame){deferred->RenderFrame();if(!Read(*deferred,native,actual))return false;}
    Write(gpu,0,0,0xE1E2);deferred->RenderFrame();reference->Reset();reference->SetRenderSettings(scale);reference->RenderFrame();
    if(!Read(*reference,expectedNative,nearest)||!Read(*deferred,native,actual))return false;
    stats=deferred->GetTextureCacheStats();
    if(!Check(stats.Promotions==0&&stats.PendingPromotions==2&&actual==nearest&&native==expectedNative,"queued source writes must cancel stale promotion"))return false;

    // Rewrite a direct-color texel just as the original revision becomes eligible.
    deferred->Reset();
    deferred->SetDeferredTextureScaling(true);
    gpu.GPU3D.RenderNumPolygons = 1;
    polygons[0].TexParam = 7u << 26;
    for (u32 i = 0; i < 64; ++i)
        Write(gpu, 0, i * 2, u16(0x8000 | ((i * 719) & 0x7FFF)));
    for (u32 frame = 0; frame <= 19; ++frame)
    {
        if (frame == 9)
            Write(gpu, 0, 0, 0x001F); // Change both color and opacity.
        polygons[0].TexPalette = frame; // Direct color has no palette dependency.
        deferred->RenderFrame();
        if (!Read(*deferred, native, actual)) return false;
        if (frame == 0 || frame == 9)
        {
            reference->Reset();
            reference->SetRenderSettings(scale);
            reference->RenderFrame();
            if (!Read(*reference, expectedNative, nearest)) return false;
            reference->SetRenderSettings(scale, false, true, model);
            reference->RenderFrame();
            if (!Read(*reference, expectedNative, expected) ||
                !Check(expected != nearest, "direct-color fixture needs distinct native and enhanced output")) return false;
        }
        stats = deferred->GetTextureCacheStats();
        const bool promoted = frame >= 18;
        if (!Check(stats.DeferredMisses == (frame < 9 ? 1u : 2u) &&
                   stats.Promotions == u32(promoted) && stats.PendingPromotions == u32(!promoted),
                   "direct-color rewrite must restart the stability window") ||
            !Check(native == expectedNative && actual == (promoted ? expected : nearest),
                   "direct-color native fallback or promoted pixels differ from reference")) return false;
    }
    std::printf("Deferred texture %ux RGB=%u: native and enhanced pixels, invalidation and promotion verified\n",scale,u32(model));
    return true;
}
}
int RunVulkanDeferredTextureTests(){Vulkan::Context context;if(!context.Init())return 77;return Run(context,2,RendererSettings::GLScaleAlgorithm::Spline36)&&Run(context,4,RendererSettings::GLScaleAlgorithm::CuNNy4x32)&&Run(context,5,RendererSettings::GLScaleAlgorithm::Spline36)&&Run(context,10,RendererSettings::GLScaleAlgorithm::Spline36)?0:1;}
