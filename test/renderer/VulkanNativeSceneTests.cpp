// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanLayerProbe.h"
#include "NativeSplitGLReference.h"
#include "VulkanNative3DResolve.h"
#include "VulkanArtworkReadback.h"
#include "GPU_ColorOp.h"
#include "LayerCompositionRules.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

using namespace melonDS;
namespace
{
using TestScenes::Pixels;
using TestScenes::SceneUpload;
using TestScenes::Controls;
using TestScenes::Expected;
using TestScenes::LayerProbe;
bool Check(bool ok, const char* message)
{
    if (!ok) std::fprintf(stderr, "Native scene: %s\n", message);
    return ok;
}

}

int RunVulkanNativeSceneTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="native-scene";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    if(!Check(CheckNativeSplitGLReference(),"shared split coverage changes frozen GL arithmetic"))return 1;
#endif
    Vulkan::Context context; if (!context.Init()) return 77;
    auto upload=std::make_unique<SceneUpload>(); auto controls=std::make_unique<Controls>();
    std::vector<VulkanNative3DProducts> raster(Pixels);
    const auto normalized=[](u32 color) { u32 out=0;
        for(u32 c=0;c<4;++c){const u32 divisor=c==3?31:63;out|=((((color>>(c*8))&divisor)*255+divisor/2)/divisor)<<(c*8);}return out; };
    for(u32 y=0;y<192;++y) for(u32 x=0;x<256;++x)
    {
        const u32 color=((x*7+y)&63)|(((y*11+x)&63)<<8)|(((x*3+y*5)&63)<<16)|(((x/7+y/3)&31)<<24);
        const u32 coverage=(x*19+y*23)&255;
        raster[y*256+x]={normalized(color)&0x00FFFFFFu|(coverage<<24),0,normalized(color)};
    }
    for(u32 row=0;row<384;++row)
    {
        auto& state=upload->Rows[row]; const u32 y=row%192;
        state.EnhancedMask=(row<192&&y%11!=0)?1:0;
        state.Priorities=(y/16)%4|(((y/16+1)%4)<<2)|(((y/16+2)%4)<<4)|(((y/16+3)%4)<<6);
        state.Backdrop=0x00100A04;state.Blend=63u|(63u<<8)|(((y/24)%4)<<6);
        const u32 brightness = (y & 1u) ? 8u : 0u;
        state.Factors=9u|(7u<<8)|(brightness<<16);
        controls->Rows[row]={~0u,y%29?1u<<26:0u,u32(y%17==0?-300:y%13==0?300:y%5==0?-7:3),0};
        for(u32 x=0;x<256;++x)
        {
            auto& pixel=upload->PixelsData[row*256+x];
            for(u32 bg=0;bg<4;++bg) pixel.BG[bg]=(x+y+bg)%5 ? ((1u<<bg)<<24)|((x+bg*11)&63)|(((y*3+bg)&63)<<8)|(((x+y*7)&63)<<16):0;
            if(x%31<17) pixel.OBJ=((x%3==0?16u:x%3==1?128u:200u)<<24)|0x001F2F13u;
            pixel.WindowPriority=(x%19?63u:46u)|(((x/23)%4)<<8);
            controls->Fallback[row*256+x]=0xFF123456u;
        }
    }
    Vulkan::Buffer layers, rows, products;
    if(!Vulkan::CreateHostBuffer(context,layers,sizeof(SceneUpload),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
        !Vulkan::CreateHostBuffer(context,rows,sizeof(Controls),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
        !Vulkan::CreateHostBuffer(context,products,raster.size()*sizeof(raster[0]),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return 1;
    std::memcpy(layers.Mapped,upload.get(),sizeof(SceneUpload));std::memcpy(rows.Mapped,controls.get(),sizeof(Controls));
    std::memcpy(products.Mapped,raster.data(),products.Size);
    bool ok=true;
    {
        LayerProbe probe{context};
        ok=probe.Init(layers,rows,products);
        std::vector<u32> actual;
        for(u32 flags=0;ok&&flags<4;++flags)
        {
            probe.Resolve=flags<<1;
            for(u32 endpoint=0;ok&&endpoint<3;++endpoint)
            {
                probe.Offset=endpoint*LayerProbe::Span;
                if(!ReadReconstructedArtwork(context,probe,0,Pixels*2,actual)){ok=false;break;}
                auto endpointRaster=raster;
                if(endpoint)for(auto& sample:endpointRaster)
                    sample.Compositor=(sample.Compositor&0xFF000000u)|(endpoint==2?0x00FFFFFFu:0u);
                for(u32 row=0;row<384&&ok;++row)for(u32 x=0;x<256;++x)
                {
                    const u32 expected=Expected(*upload,*controls,endpointRaster,x,row,bool(flags&1),bool(flags&2));
                    if(actual[row*256+x]!=expected){
                        std::fprintf(stderr,"Hybrid endpoint=%u flags=%u row=%u x=%u actual=%08x expected=%08x\n",
                            endpoint,flags,row,x,actual[row*256+x],expected);ok=false;break;
                    }
                }
            }
        }
        probe.Resolve=0;probe.Offset=LayerProbe::Span*3;
        if(ok)ok=ReadReconstructedArtwork(context,probe,0,Pixels*2*3,actual);
        // Independently reconstruct GL's back-to-front 2D prepass. A direct
        // BG0 contributes no color or ownership even when its RGB is opaque.
        for(u32 row=0;ok&&row<384;++row)for(u32 x=0;x<256;++x)
        {
            u32 first=upload->Rows[row].Backdrop|0x20000000u,second=0,p1=4,p2=4;
            const auto& state=upload->Rows[row];const auto& pixel=upload->PixelsData[row*256+x];
            for(int priority=3;priority>=0;--priority)
            {
                for(int bg=3;bg>=0;--bg)
                {
                    if(!(pixel.WindowPriority&(1u<<bg))||((state.Priorities>>(bg*2))&3u)!=u32(priority)||
                        (bg==0&&(state.EnhancedMask&1u)))continue;
                    const u32 color=pixel.BG[bg];
                    if(LayerTagSpecial(color>>24)==1||!(color>>24))continue;
                    second=first;p2=p1;first=color;p1=priority;
                }
                if((pixel.WindowPriority&16)&&((pixel.WindowPriority>>8)&3u)==u32(priority)&&(pixel.OBJ>>24))
                {second=first;p2=p1;first=pixel.OBJ;p1=priority;}
            }
            const auto rgba=[&](u32 color){
                const u32 tag=color>>24;
                return (normalized(color&0x003F3F3Fu)&0x00FFFFFFu)|
                    ((tag==0?0u:LayerTagSpecial(tag)==3?((tag&31u)*255u+15u)/31u:255u)<<24);
            };
            const u32 mask=LayerTagMask(first>>24),secondMask=LayerTagMask(second>>24),special=LayerTagSpecial(first>>24);
            const u32 effect=LayerColorEffect(mask,secondMask,special,(first>>24)&31u,state.Blend,(state.Blend>>6)&3u,
                state.Factors&31u,(state.Factors>>8)&31u,(state.Factors>>16)&31u,pixel.WindowPriority&32u)&7u;
            // The GL native prepass reports brighten/darken only when BLDY is nonzero.
            const bool inactiveBrightness = (effect == 2 || effect == 3) && ((state.Factors >> 16) & 31u) == 0;
            const u32 flags=(pixel.WindowPriority&1u)|((pixel.WindowPriority&32u)?2u:0u)|((inactiveBrightness?0u:effect)<<2u);
            std::array<u32,3> expected {rgba(first),rgba(second),mask|(secondMask<<8)|
                ((special|(p1<<2)|(p2<<5))<<16)|(flags<<24)};
            if(!(controls->Rows[row][1]&(1u<<26)))expected={0,0,0};
            for(u32 field=0;field<3;++field)if(actual[(row*256+x)*3+field]!=expected[field]){
                std::fprintf(stderr,"Hybrid 2D metadata row=%u x=%u field=%u actual=%08x expected=%08x\n",
                    row,x,field,actual[(row*256+x)*3+field],expected[field]);ok=false;break;
            }
        }
        // Switch a single corner pixel between pure 3D and backdrop, on
        // alternating LCDs, and finally restore the canonical pair on both.
        for (auto& row : upload->Rows) { row = {}; row.EnhancedMask = 1; }
        for (auto& pixel : upload->PixelsData) { pixel = {}; pixel.WindowPriority = 1; }
        for (auto& row : controls->Rows) row = {0, 1u << 26, 0, 0};
        std::fill(raster.begin(), raster.end(), VulkanNative3DProducts{~0u, 0, ~0u});
        std::memcpy(rows.Mapped, controls.get(), sizeof(Controls));
        std::memcpy(products.Mapped, raster.data(), products.Size);
        probe.Offset=LayerProbe::Span*6;
        for (u32 changed : {0u, 1u, 2u, 0u})
        {
            upload->PixelsData[Pixels - 1].WindowPriority = (changed & 1) ? 0 : 1;
            upload->PixelsData[Pixels * 2 - 1].WindowPriority = (changed & 2) ? 0 : 1;
            std::memcpy(layers.Mapped, upload.get(), sizeof(SceneUpload));
            const std::vector<u32> expected {(changed & 1) ? 2u : 0u, (changed & 2) ? 2u : 0u};
            if (ok) ok = ReadReconstructedArtwork(context, probe, 0, 2, actual) &&
                Check(actual == expected, "endpoint mismatch flags must include every pixel and reset per LCD");
        }
        // Demand may change LCDs between frames. Give every frame a different
        // backdrop and CPU fallback so a stale write or a stale read is visible.
        std::array<u32, 2> lastColor {}, lastFallback {};
        u32 level = 0;
        for (u32 mask : {3u, 1u, 2u, 0u, 3u})
        {
            ++level;
            const u32 backdrop = level * 0x010101u;
            const u32 native = 0xff000000u | (backdrop << 2);
            const u32 fallback = 0xfffcfcfcu - (backdrop << 2);
            for (auto& row : upload->Rows) { row = {}; row.Backdrop = backdrop; }
            for (auto& pixel : upload->PixelsData) pixel = {};
            for (u32 screen = 0; screen < 2; ++screen)
            {
                controls->Rows[screen * 192][1] = 0;
                controls->Fallback[screen * Pixels] = fallback;
                if (mask & (1u << screen)) { lastColor[screen] = native; lastFallback[screen] = fallback; }
            }
            std::memcpy(layers.Mapped, upload.get(), sizeof(SceneUpload));
            std::memcpy(rows.Mapped, controls.get(), sizeof(Controls));
            for (u32 endpoint = 0; ok && endpoint < 3; ++endpoint)
            {
                probe.Screens=mask;probe.Offset=endpoint*LayerProbe::Span;
                ok = ReadReconstructedArtwork(context, probe, 0, Pixels * 2, actual);
                for (u32 screen = 0; ok && screen < 2; ++screen)
                    ok = Check(actual[screen * Pixels] == (endpoint ? lastFallback[screen] : fallback) &&
                               actual[screen * Pixels + 256] == (endpoint ? lastColor[screen] : native),
                               "per-LCD endpoint demand changed the wrong native or endpoint product");
            }
            probe.Offset=3*LayerProbe::Span;
            if (ok) ok = ReadReconstructedArtwork(context, probe, 0, Pixels * 6, actual);
            for (u32 screen = 0; ok && screen < 2; ++screen)
                ok = Check(actual[screen * Pixels * 3] == 0 &&
                           actual[(screen * Pixels + 256) * 3] == (normalized(backdrop) | 0xff000000u),
                           "2D metadata must refresh even on LCDs without endpoints");
        }
    }
    Vulkan::DestroyBuffer(context.GetDevice(),products);Vulkan::DestroyBuffer(context.GetDevice(),rows);Vulkan::DestroyBuffer(context.GetDevice(),layers);
    if(ok)std::puts("Native scene: exact BG/OBJ/3D/fallback and Hybrid endpoint/2D ownership products, windows, ties, scroll/clipping, split coverage and material effects");
    return ok?0:1;
}
