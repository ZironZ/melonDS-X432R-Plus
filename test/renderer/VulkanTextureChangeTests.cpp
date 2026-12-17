// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU3D_Vulkan.h"
#include "TextureChangePolicy.h"
#include "VulkanTestScene.h"
#include "NDS.h"
#include <algorithm>
#include <cstdio>
#include <memory>
using namespace melonDS;
namespace
{
bool Check(bool ok,const char* message){if(!ok)std::fprintf(stderr,"Texture change: %s\n",message);return ok;}
bool Read(VulkanRenderer3D& renderer,std::vector<u32>& native,std::vector<u32>& enhanced)
{
    const auto* p=renderer.ReadNativeRaster();if(!p)return false;
    native.assign(p,p+256*192);int w=0,h=0;
    return renderer.ReadRasterRGBA(w,h,enhanced);
}
bool Run(Vulkan::Context& context,int scale,
    RendererSettings::GLScaleAlgorithm model=RendererSettings::GLScaleAlgorithm::Spline36)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_AB(1,0x8B);gpu.MapVRAM_E(4,0x83);
    bool referenceDirty=true;
    const auto write=[&](u32 seed){
        for(u32 i=0;i<64;++i)gpu.VRAM_A[i]=u8((i*7+seed)%32);
        // Independent filtered reference: store a nearest-enlarged copy as
        // actual guest texture bytes and sample it with normal gradient filtering.
        const int size=8*scale;
        for(int y=0;y<size;++y)for(int x=0;x<size;++x)
            gpu.VRAM_A[0x4000+y*size+x]=gpu.VRAM_A[(y/scale)*8+x/scale];
        for(int i=0;i<size*size;i+=512)gpu.VRAMDirty[0][(0x4000+i)/512]=true;
        auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);
        for(u32 i=0;i<32;++i)palette[i]=u16(((i+seed)&31)|(((i*7+seed)&31)<<5)|(((i*11+seed)&31)<<10));
        gpu.VRAMDirty[0][0]=true;gpu.VRAMDirty[4][0]=true;
        referenceDirty=true;
    };
    write(0);
    Vertex vertices[3]{};melonDS::Polygon polygon{};
    TestScenes::SetTriangle(gpu.GPU3D,polygon,vertices);
    for(auto& v:vertices)for(auto& c:v.FinalColor)c=511;
    vertices[1].TexCoords[1]=vertices[2].TexCoords[0]=8*16;
    polygon.TexParam=(4u<<26)|(1u<<29);
    gpu.GPU3D.RenderDispCnt=1;
    auto oracle=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);
    // A two-entry retention budget fits the native/enhanced working set only.
    auto candidate=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context,VulkanRenderer3D::TextureCacheLimits{4096,2});
    if(!oracle->Init()||!candidate->Init())return false;
    RendererSettings::TextureScalingSettings policy;policy.FrequentChangePolicy=true;
    RendererSettings::TextureFilterSettings filter;
    const auto configure=[&]{referenceDirty=true;candidate->SetRenderSettings(scale,false,true,
        model,RendererSettings::TextureAlpha::Bilinear,false,false,filter,policy);};
    configure();
    std::vector<u32> native,actual,expectedNative,nearest,reconstructed;
    const auto frame=[&](bool fallback){
        const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000),auxiliary(gpu.VRAM_B,gpu.VRAM_B+0x20000),
            palette(gpu.VRAM_E,gpu.VRAM_E+0x10000);
        candidate->RenderFrame();if(!Read(*candidate,native,actual))return false;
        if(referenceDirty)
        {
            oracle->Reset();oracle->SetRenderSettings(scale,false,false,model,
                RendererSettings::TextureAlpha::Bilinear,false,false,filter);
            oracle->RenderFrame();if(!Read(*oracle,expectedNative,nearest))return false;
            if(filter.Anisotropy>1)
            {
                const u32 param=polygon.TexParam;
                const u32 dimension=scale==2?1u:2u;
                polygon.TexParam=param|(0x4000/8)|(dimension<<20)|(dimension<<23);
                for(auto& vertex:vertices)for(auto& uv:vertex.TexCoords)uv*=scale;
                std::vector<u32> unusedNative;
                oracle->RenderFrame();
                if(!Read(*oracle,unusedNative,nearest))return false;
                polygon.TexParam=param;
                for(auto& vertex:vertices)for(auto& uv:vertex.TexCoords)uv/=scale;
            }
            oracle->SetRenderSettings(scale,false,true,model,
                RendererSettings::TextureAlpha::Bilinear,false,false,filter);
            oracle->RenderFrame();if(!Read(*oracle,expectedNative,reconstructed))return false;
            referenceDirty=false;
        }
        const auto stats=candidate->GetTextureCacheStats();
        const auto& expected=fallback?nearest:reconstructed;
        if(native!=expectedNative||actual!=expected)
        {
            const auto mismatch=std::mismatch(actual.begin(),actual.end(),expected.begin()).first;
            const auto index=size_t(mismatch-actual.begin());
            std::fprintf(stderr,"scale=%d filter=%d hot=%d fallback entries=%u uploads=%llu nativeExact=%d pixel=%zu actual=%08x expected=%08x\n",
                scale,filter.Anisotropy,int(fallback),unsigned(stats.FrequentFallbackEntries),
                static_cast<unsigned long long>(stats.FrequentFallbackUploads),int(native==expectedNative),index,
                index<actual.size()?actual[index]:0,index<expected.size()?expected[index]:0);
        }
        return Check(native==expectedNative && actual==expected,
            "changing/stable source selected the wrong pixels") &&
            Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A)&&std::equal(auxiliary.begin(),auxiliary.end(),gpu.VRAM_B)&&
                std::equal(palette.begin(),palette.end(),gpu.VRAM_E),
                "history/reconstruction changed guest texture or palette bytes") &&
            Check(stats.ChangeHistories<=2&&stats.Entries<=2,"source history/cache exceeded its retention bound");
    };
    if(!frame(false)||!Check(nearest!=reconstructed,"fixture must distinguish nearest from reconstruction"))return false;
    write(1);if(!frame(false))return false;
    write(2);if(!frame(false))return false;
    write(2);if(!frame(false))return false; // Identical dirty writes are not an invalidation.
    for(u32 i=0;i<3;++i)
    {
        gpu.VRAM_A[256+i]=u8(91+i);gpu.VRAMDirty[0][0]=true;
        if(!frame(false))return Check(false,"unrelated bytes in the same snapshot block must not demote stable artwork");
    }
    write(3);if(!frame(true))return false;
    write(4);if(!frame(true))return false;
    write(0);if(!frame(true))return false; // Returning nonresident source uses current, exact native texels.
    if(!frame(false)||!Check(candidate->GetTextureCacheStats().FrequentFallbackPromotions==1,
        "stable fallback failed to recover on the next frame"))return false;
    const auto uploads=candidate->GetTextureCacheStats().Uploads;
    for(u32 i=0;i<TextureChangeHistory::CooldownFrames+1;++i)if(!frame(false))return false;
    if(!Check(candidate->GetTextureCacheStats().Uploads==uploads&&candidate->GetTextureCacheStats().ChangeHistories==0,
        "stable textures rebuild or retain expired history"))return false;
    for(u32 seed=5;seed<8;++seed){write(seed);if(!frame(seed==7))return false;}
    policy.FrequentChangePolicy=false;configure();
    if(!frame(false)||!Check(candidate->GetTextureCacheStats().FrequentFallbackEntries==0&&
        candidate->GetTextureCacheStats().ChangeHistories==0,"disabling policy retained fallback state"))return false;
    policy.FrequentChangePolicy=true;configure();
    write(8);if(!frame(false))return false;
    // Compare the same fractional UV on the two grids. Interpolating
    // differently sized guest polygons would quantize the gradients differently.
    for(auto& vertex:vertices){vertex.TexCoords[0]=31;vertex.TexCoords[1]=49;}
    filter.Anisotropy=4;configure();
    candidate->Reset();
    for(u32 seed=9;seed<13;++seed){write(seed);if(!frame(seed==12))return false;}
    if(!Check(candidate->GetTextureCacheStats().FrequentFallbackEntries==1,
        "4x filtering must use native-detail reconstruction while the texture changes")||!frame(false)||
        !Check(candidate->GetTextureCacheStats().FrequentFallbackPromotions==1,
        "a stable filtered texture must recover its requested reconstruction"))return false;

    for(auto& vertex:vertices)vertex.TexCoords[0]=vertex.TexCoords[1]=0;
    vertices[1].TexCoords[1]=vertices[2].TexCoords[0]=8*16;

    // A scratch upload replaces a portrait between draws. No cache entry
    // survives long enough for ordinary next-frame promotion.
    filter.Anisotropy=1; configure(); candidate->Reset();
    for (u32 i=0; i<5; ++i)
    {
        write(1);
        if (!frame(false)) return Check(false,"repeated artwork remained on the fallback grid");
        write(20+i);
        gpu.GPU3D.RenderDispCnt=0;
        candidate->RenderFrame();
        gpu.GPU3D.RenderDispCnt=1;
    }

    // Deferral's age and the churn cooldown are independent requirements.
    filter.Anisotropy=1;configure();candidate->SetDeferredTextureScaling(true);candidate->Reset();
    if(!frame(true))return false;
    for(u32 seed=13;seed<16;++seed){write(seed);if(!frame(true))return false;}
    for(u32 i=0;i<TextureChangeHistory::CooldownFrames+1;++i)if(!frame(true))return false;
    if(!Check(candidate->GetTextureCacheStats().Promotions==0,"deferred promotion escaped hot-source cooldown"))return false;
    if(!frame(false)||!Check(candidate->GetTextureCacheStats().Promotions==1,
        "cooled stable source never completes deferred promotion"))return false;

    // Evicted identities must not alias later sources, even within one dirty page.
    candidate->SetDeferredTextureScaling(false);candidate->Reset();
    for(u32 source=0;source<12;++source)
    {
        polygon.TexParam=(4u<<26)|(1u<<29)|(source*8);
        for(u32 i=0;i<64;++i)gpu.VRAM_A[source*64+i]=u8((i*5+source)%32);
        gpu.VRAMDirty[0][source*64/512]=true;
        referenceDirty=true;
        if(!frame(false))return false;
        gpu.VRAM_A[source*64]^=3;gpu.VRAMDirty[0][source*64/512]=true;referenceDirty=true;
        if(!frame(false)||!Check(candidate->GetTextureCacheStats().ChangeHistories==std::min(source+1,2u),
            "bounded history must retain distinct genuinely changed sources"))return false;
    }
    for(u32 format:{1u,5u,6u,7u})
    {
        candidate->Reset();polygon.TexParam=format<<26;
        for(u32 seed=0;seed<4;++seed)
        {
            for(u32 i=0;i<64;++i)
                if(format==5)
                {
                    if(i<16)gpu.VRAM_A[i]=u8((i*7+seed)*0x55);
                    if(i<4)reinterpret_cast<u16*>(gpu.VRAM_B)[i]=u16(((i+seed)%4)<<14);
                }
                else if(format==7)reinterpret_cast<u16*>(gpu.VRAM_A)[i]=u16((i%3?0x8000:0)|((i*719+seed*37)&0x7FFF));
                else gpu.VRAM_A[i]=format==1?u8((((i+seed)%8)<<5)|((i*7+seed)%32)):
                    u8((((i+seed)%32)<<3)|((i+seed)%8));
            gpu.VRAMDirty[0][0]=true;if(format==5)gpu.VRAMDirty[1][0]=true;referenceDirty=true;
            if(!frame(seed==3))return false;
            if(seed==0&&!Check(nearest!=reconstructed,"material-alpha fixture must distinguish reconstruction"))return false;
            if(seed==0&&format!=7)
                for(u32 i=0;i<3;++i)
                {
                    gpu.VRAM_E[128+i]^=u8(3+i);gpu.VRAMDirty[4][0]=true;
                    if(!frame(false))return Check(false,"unused palette bytes must not demote unchanged artwork");
                }
        }
        if(!frame(false)||!Check(candidate->GetTextureCacheStats().FrequentFallbackUploads==1&&
            candidate->GetTextureCacheStats().FrequentFallbackPromotions==1,
            "material/direct-color fallback failed to recover exact native sampling"))return false;
    }
    std::printf("Texture change %dx model %u: current native/guest exact; burst/identical/returning sources, stable recovery, cooldown, policy/filter changes, deferral and bounded eviction passed\n",scale,u32(model));
    return true;
}

bool PromotionBudget(Vulkan::Context& context,bool largeFirst,int scale=4)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    Vertex vertices[3][3]{};melonDS::Polygon polygons[3]{};
    for(u32 source=0;source<3;++source)
    {
        TestScenes::SetTriangle(gpu.GPU3D,polygons[source],vertices[source]);
        const bool large=largeFirst&&source==0;
        const u32 address=source==0?0:0x8000+source*0x100,width=large?256:8,height=large?128:8;
        for(u32 i=0;i<width*height;++i)gpu.VRAM_A[address+i]=u8((i*7+source)%32);
        for(auto& v:vertices[source])
        {
            for(auto& c:v.FinalColor)c=511;
            v.FinalPosition[0]+=source*80;v.HiresPosition[0]+=source*80*16;
        }
        vertices[source][1].TexCoords[1]=height*16;vertices[source][2].TexCoords[0]=width*16;
        polygons[source].TexParam=(4u<<26)|(address/8)|(large?(5u<<20)|(4u<<23):0);
        gpu.GPU3D.RenderPolygonRAM[source]=&polygons[source];
    }
    gpu.GPU3D.RenderPolygonRAM[0]=&polygons[0];gpu.GPU3D.RenderNumPolygons=3;gpu.GPU3D.RenderDispCnt=1;
    gpu.VRAMDirty[0].SetRange(0,66);
    auto candidate=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context,VulkanRenderer3D::TextureCacheLimits{2*1024*1024,8});
    auto oracle=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);
    if(!candidate->Init()||!oracle->Init())return false;
    RendererSettings::TextureScalingSettings policy;policy.FrequentChangePolicy=true;
    candidate->SetRenderSettings(scale,false,true,RendererSettings::GLScaleAlgorithm::Spline36,
        RendererSettings::TextureAlpha::Bilinear,false,false,{},policy);
    std::vector<u32> native,enhanced,expectedNative,expected;
    const auto draw=[&]{
        const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000),palette(gpu.VRAM_E,gpu.VRAM_E+0x10000);
        candidate->RenderFrame();if(!Read(*candidate,native,enhanced))return false;
        oracle->Reset();oracle->SetRenderSettings(scale,false,true);oracle->RenderFrame();
        return Read(*oracle,expectedNative,expected)&&Check(native==expectedNative&&
            std::equal(guest.begin(),guest.end(),gpu.VRAM_A)&&std::equal(palette.begin(),palette.end(),gpu.VRAM_E),
            "promotion scheduling changed native/guest data");
    };
    for(u32 seed=0;seed<4;++seed)
    {
        auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);
        for(u32 i=0;i<32;++i)palette[i]=u16(((i+seed)&31)|(((i*7+seed)&31)<<5)|(((i*11+seed)&31)<<10));
        gpu.VRAMDirty[4][0]=true;
        if(!draw())return false;
    }
    if(!Check(candidate->GetTextureCacheStats().FrequentFallbackEntries==3,"all changing sources must exercise fallback"))return false;
    if(!draw())return false;
    auto stats=candidate->GetTextureCacheStats();const u32 promoted=largeFirst?1:2;
    if(!Check(stats.FrequentFallbackPromotions==promoted&&stats.FrequentFallbackEntries==3-promoted,
        "stable recovery exceeded source-count or source-texel budget"))return false;
    if(!draw()||!Check(candidate->GetTextureCacheStats().FrequentFallbackPromotions==3&&enhanced==expected,
        "remaining stable sources fail to recover exact full reconstruction"))return false;
    std::printf("Texture change %dx: three sources obey %s recovery budget; exact native/guest and final reconstruction\n",
        scale,largeFirst?"32K-texel":"two-per-frame");
    return true;
}
}
int RunVulkanTextureChangeTests(bool neuralOnly)
{
    Vulkan::Context context;if(!context.Init())return 77;
    if(neuralOnly)return Run(context,4,RendererSettings::GLScaleAlgorithm::CuNNy4x32)?0:1;
    return Run(context,2)&&Run(context,4)&&PromotionBudget(context,false)&&PromotionBudget(context,true)&&
        PromotionBudget(context,false,10)?0:1;
}
