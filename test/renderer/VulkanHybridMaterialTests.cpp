// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU_VulkanScanout.h"
#include "NDS.h"
#include "OBJSourceLayout.h"
#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>
using namespace melonDS;
namespace {
bool Check(bool value,const char* message){if(!value)std::fprintf(stderr,"Hybrid material: %s\n",message);return value;}
// Compare both LCDs outside the 16x16 sprite, its overlapping companion
// and eight native pixels of filter support. Also check the old and new
// scanlines to either side of a vertical move.
bool SameBackground(const std::vector<u32>& a,const std::vector<u32>& b,u32 scale,bool moved)
{
    const u32 width=256*scale;
    if (a.size()!=b.size() || a.size()!=2*192*scale*width) return false;
    // Only the first sprite moves. Keep checking the stationary companion's
    // outer margin when comparing the old and new positions.
    const u32 right=(moved ? 48 : 52)*scale;
    for (u32 line=0;line<2*192*scale;++line)
    {
        const u32 y=line/scale%192;
        const auto first=a.begin()+line*width, other=b.begin()+line*width;
        if ((y>=32 && y<66) || (moved && y>=82 && y<114))
        {
            if (!std::equal(first,first+16*scale,other) ||
                !std::equal(first+right,first+width,other+right)) return false;
        }
        else if (!std::equal(first,first+width,other)) return false;
    }
    return true;
}

struct BackgroundControl { std::vector<u32> geometry, cached; };

bool Case(u32 scale,u32 kind,bool premultiplied=false,BackgroundControl* control=nullptr){
    const bool bitmapStack = kind == 8;
    const bool bitmap=kind==4||kind==5||kind==6||bitmapStack;
    const bool affine=kind!=2&&kind!=5;
    const bool affineBG=kind!=4&&kind!=7&&!bitmapStack;
    const bool companion=kind==3||bitmapStack;
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=gpu.GetRenderer();
    auto* deviceScanout=dynamic_cast<VulkanScanoutRenderer*>(&renderer);
    if (!deviceScanout) return false;
    gpu.MapVRAM_AB(0,0x81);gpu.MapVRAM_AB(1,0x82);gpu.MapVRAM_CD(2,0x84);gpu.MapVRAM_CD(3,0x80);gpu.MapVRAM_I(8,0x82);
    gpu.ScreensEnabled=true;
    for(u32 e=0;e<2;++e){auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
        engine.Enabled=engine.OBJEnable=true;
        engine.DispCnt=(1u<<16)|0x1140u|(affineBG?0x402u:0u);
        engine.LayerEnable=affineBG?21u:17u;engine.BGCnt[0]=0x183u;engine.BGCnt[2]=0x2006u;
        engine.BlendCnt=(1u<<6)|16u|((1u|4u|16u|32u)<<8);engine.EVA=7;engine.EVB=9;
        for(u32 i=1;i<256;++i){const u16 color=(i*7%32)|((i*13%32)<<5)|((i*19%32)<<10);
            gpu.WritePalette<u16>(e*0x400+i*2,color);gpu.WritePalette<u16>(e*0x400+0x200+i*2,color);}
        for(u32 i=0;i<1024;++i){if(e)gpu.WriteVRAM_BBG<u16>(0x800+i*2,64);else gpu.WriteVRAM_ABG<u16>(0x800+i*2,64);}
        for(u32 i=0;i<64;++i){if(e)gpu.WriteVRAM_BBG<u8>(0x1000+i,211);else gpu.WriteVRAM_ABG<u8>(0x1000+i,211);}
        for(u32 i=0;i<256;++i){if(e)gpu.WriteVRAM_BBG<u8>(i,i%8);else gpu.WriteVRAM_ABG<u8>(i,i%8);}
        for(u32 i=0;i<512;++i){const u8 value=(i+i/8)%5<2?0u:1u+(i*17)%254;
            if(e)gpu.WriteVRAM_BBG<u8>(0x4000+i,value);else gpu.WriteVRAM_ABG<u8>(0x4000+i,value);}
        auto* oam=reinterpret_cast<u16*>(gpu.OAM)+e*512;
        for(u32 i=0;i<128;++i)oam[i*4]=0x200;
        const u32 mode=kind==0?0u:bitmap?3u:1u;
        oam[0]=40u|(bitmap?0u:0x2000u)|(affine?0x100u:0u)|(mode<<10);
        oam[1]=24u|0x4000u;oam[2]=bitmap?8u<<12:0u;
        oam[3]=192;oam[7]=37;oam[11]=u16(-21);oam[15]=160;
        if(kind==3){oam[4]=42u|0x2000u;oam[5]=28u|0x4000u;oam[6]=32u|0x400u;}
        if(bitmapStack){oam[4]=42u|0xC00u;oam[5]=120u|0x4000u;oam[6]=32u|(8u<<12);}
        if (bitmapStack)
        {
            // Half-alpha red bitmap over a solid blue tile, separate
            // from the patterned ordinary and affine sprites.
            oam[8]=42u|0xC00u;oam[9]=160u|0x4000u;oam[10]=64u|(7u<<12);
            gpu.WritePalette<u16>(e*0x400+211*2,0x7c00);
            const auto src=OBJSourceLayout::Decode(oam[8],oam[9],oam[10],engine.DispCnt);
            for (u32 y=0;y<src.Height;++y) for (u32 x=0;x<src.Width;++x)
            {
                const auto addr=OBJSourceAddress(src.Format,src.Base,src.Stride,x,y);
                if(e)gpu.WriteVRAM_BOBJ<u16>(addr,0x801f);else gpu.WriteVRAM_AOBJ<u16>(addr,0x801f);
            }
        }
        for(u32 sprite=0;sprite<(companion?2u:1u);++sprite){
            const auto layout=OBJSourceLayout::Decode(oam[sprite*4],oam[sprite*4+1],oam[sprite*4+2],engine.DispCnt);
            for(u32 y=0;y<layout.Height;++y)for(u32 x=0;x<layout.Width;++x){
                const u32 address=OBJSourceAddress(layout.Format,layout.Base,layout.Stride,x,y);
                const bool present=(x+y*3+sprite)%7>=2;
                if(layout.Format==2){const u16 value=present?0x8000u|((x*7+y*3)%32)|(((x*13+y*5)%32)<<5)|(((x*3+y*19)%32)<<10):0;
                    if(e)gpu.WriteVRAM_BOBJ<u16>(address,value);else gpu.WriteVRAM_AOBJ<u16>(address,value);}
                else {const u8 value=present?1+(x*11+y*5+sprite*31)%254:0;
                    if(e)gpu.WriteVRAM_BOBJ<u8>(address,value);else gpu.WriteVRAM_AOBJ<u8>(address,value);}
            }
        }
    }
    std::vector<u32> native,base,geometry,cached;std::vector<u8> guest;
    const u16 originalAttr=reinterpret_cast<const u16*>(gpu.OAM)[0];
    for(u32 variant=0;variant<(premultiplied?6u:8u);++variant){
        const u64 prior=deviceScanout ? deviceScanout->GetOrdinaryLayerReconstructionCount() : 0;
        const bool moved = variant == 6;
        const bool restored = variant == 7;
        if (moved || restored)
            for (u32 engine = 0; engine < 2; ++engine)
                gpu.WriteOAM<u16>(engine*0x400, moved ? (originalAttr&0xff00u)|90u : originalAttr);
        RendererSettings settings{};settings.ScaleFactor=scale;
        settings.VulkanHighResolutionCapture=true;
        settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
        settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        settings.VulkanFinalUpscaleAlgorithm=premultiplied?RendererSettings::GLScaleAlgorithm::NNEDI3:RendererSettings::GLScaleAlgorithm::Spline36;
        auto& policy=settings.WholeScene2D;
        policy.HybridStrictAffineHighRes=variant!=0&&variant!=5;
        policy.HybridStrictAffineSourceEnhancement=variant==2||variant==3||moved||restored;
        policy.HybridStrictAffineTopTextBG=true;
        policy.HybridAffineAlpha=premultiplied?RendererSettings::AffineAlphaReconstruction::NNEDI3:RendererSettings::AffineAlphaReconstruction::Bilinear;
        policy.HybridNNEDI3PremultipliedRGB=premultiplied;
        policy.HybridAffineSampling=variant==3?RendererSettings::AffineSampling::Supersample2x:RendererSettings::AffineSampling::OutputGrid;
        renderer.SetRenderSettings(settings);
        gpu.CaptureCnt=(1u<<31)|(3u<<20)|(3u<<16);
        // Test guest writes during capture, then exercise LCD reconstruction
        // without the capture writer reserving part of the physical screen.
        const auto drawFrame = [&] {
            gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
            for(u32 y=0;y<192;++y){gpu.VCount=y;gpu.ScreenSwap=y<96;
                gpu.MasterBrightnessA=y<64?0:0x4004;gpu.MasterBrightnessB=y<96?0:0x8003;
                for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B}){
                    engine->BGXRefInternal[0]=93+s32(y)*37;engine->BGYRefInternal[0]=117+s32(y)*160;
                    engine->BGRotA[0]=192;engine->BGRotB[0]=37;engine->BGRotC[0]=-21;engine->BGRotD[0]=160;}
                renderer.DrawSprites(y);renderer.DrawScanline(y);
            }
            gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.SwapBuffers();
        };
        drawFrame();
        renderer.SyncVRAMCapture(3,0,3,true,false);
        gpu.CaptureCnt=0;
        if (!bitmapStack) drawFrame();
        if (bitmapStack && variant==2)
        {
            // No capture allocation or settings change separates these frames.
            // VBlank and SwapBuffers must finish this LCD exactly once per frame.
            const auto first=deviceScanout->GetOrdinaryLayerReconstructionCount();
            drawFrame();
            if (!Check(deviceScanout->GetOrdinaryLayerReconstructionCount()==first+1,
                "bitmap OBJ stack stopped updating without display capture")) return false;
            for (u32 e=0;e<2;++e) gpu.WriteOAM<u16>(e*0x400,0x200u);
            drawFrame();
            if (!Check(deviceScanout->GetOrdinaryLayerReconstructionCount()==first+1,
                "absent affine OBJ reused the previous frame's bitmap stack")) return false;
            for (u32 e=0;e<2;++e) gpu.WriteOAM<u16>(e*0x400,40u|0xD00u);
            drawFrame();
            if (!Check(deviceScanout->GetOrdinaryLayerReconstructionCount()==first+2,
                "bitmap OBJ stack did not resume when the affine sprite returned")) return false;
        }
        void *a,*b;
        if(!renderer.GetFramebuffers(&a,&b))return false;
        std::vector<u32> frame(static_cast<u32*>(a),static_cast<u32*>(a)+256*192);
        frame.insert(frame.end(),static_cast<u32*>(b),static_cast<u32*>(b)+256*192);
        std::vector<u8> memory;for(u32 bank=0;bank<9;++bank){const u32 kb=bank<4?128:bank==4?64:bank<7?16:bank==7?32:16;
            memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+kb*1024);}
        if(variant==0){native=frame;guest=memory;}
        else if(!moved&&!Check(frame==native&&memory==guest,"source/material presentation changes native or guest capture bytes"))return false;
        int w=0,h=0;if(!renderer.GetPresentationFramebuffers(&a,&b,w,h)||w!=s32(256*scale)||h!=s32(192*scale))return false;
        std::vector<u32> output(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);
        output.insert(output.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
        if (bitmapStack) {
            if (!Check((deviceScanout->GetOrdinaryLayerReconstructionCount()>prior)==policy.HybridStrictAffineHighRes,
                "scanout bitmap stacks must reconstruct both ordinary and affine materials")) return false;
            // Reusing the completed scene as the underlay blends red twice.
            const u32 sample=output[50*scale*w+168*scale];
            if (variant==2 && (sample&0xffffffu)!=0x7d007du)
                return std::fprintf(stderr,"Expected half-red over blue, got %08x\n",sample),false;
        } else if(!Check(deviceScanout->GetOrdinarySpriteReconstructionCount()==0,
                "material OBJ must retain the actual ordered semantic underlay"))return false;
        if (moved || restored)
        {
            if (moved && !Check(output!=cached && SameBackground(output,cached,scale,true),
                "vertical OBJ move must change only the sprite region")) return false;
            if (restored && !Check(output==cached,"restored OBJ did not restore the entire scene")) return false;
            continue;
        }
        if (control && affine && affineBG && (variant==1 || variant==2))
        {
            // Kind 0 has the same transformed background with a regular affine
            // OBJ. Compare both backgrounds at the same enhancement level.
            auto& reference=variant==1 ? control->geometry : control->cached;
            if (kind==0) reference=output;
            else if (!Check(SameBackground(output,reference,scale,false),
                "changing sprite material changed the distant affine background")) return false;
        }
        if (variant && !affineBG && !bitmapStack && !Check(SameBackground(output,base,scale,false),
            "affine material over text changed distant pixels")) return false;
        if(variant==0)base=output;
        else {
            // Both translucent and bitmap affine sprites use ordered coverage.
            // An ordinary sprite can still leave the affine BG as the only consumer.
            if(variant==1){geometry=output;if(!Check((output!=base)==affine,"unexpected material geometry ownership"))return false;}
            if(variant==2 && bitmap && affineBG && !Check(
                (deviceScanout->GetArtworkReconstructionCount()>0)==affine && deviceScanout->GetBackgroundReconstructionCount()>0,
                "bitmap geometry and background must reconstruct independently"))return false;
            if(variant==2){cached=output;if(!Check(output!=geometry,"material cached RGB has no presentation consumer"))return false;}
            // Ordered bitmap stacks have their own sampling path. The ordinary
            // artwork pass excludes active blends from supersampling.
            if(variant==3&&affine&&!Check((output!=cached)==bitmapStack,"incorrect supersampling ownership for blended material"))return false;
            if(variant==4&&!Check(output==geometry,"material source/sampling A/B/A does not restore geometry"))return false;
            if(variant==5&&!Check(output==base,"material geometry A/B/A does not restore basic Hybrid"))return false;
        }
    }
    std::printf("Shared Hybrid material %ux kind=%u affine=%u: native/all guest/capture exact, model/sampling/routing/brightness and A/B/A\n",scale,kind,u32(affine));
    return true;
}
}
int RunVulkanHybridMaterialSettingsTests(){
    for(u32 scale:{2u,4u})
    {
        BackgroundControl control;
        for(u32 kind=0;kind<8;++kind)if(!Case(scale,kind,false,&control))return 1;
    }
    return 0;
}
int RunVulkanBitmapOBJStackTests(){
    for (u32 scale : {2u,4u}) if (!Case(scale,8)) return 1;
    return 0;
}
int RunVulkanScanoutBitmapOBJStackTests(){
    Vulkan::Context context;
    if (!context.Init()) return 77;
    return RunVulkanBitmapOBJStackTests();
}
int RunVulkanHybridPremultipliedBlendSettingsTests(){
    for(u32 scale:{2u,4u})if(!Case(scale,0,true))return 1;
    return 0;
}
