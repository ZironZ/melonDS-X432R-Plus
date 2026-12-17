// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU_VulkanScanout.h"
#include "NDS.h"
#include "OBJSourceLayout.h"
#include "VulkanTestScene.h"
#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>
using namespace melonDS;
namespace {
bool Check(bool value,const char* message){if(!value)std::fprintf(stderr,"Captured UI: %s\n",message);return value;}
u32 DisplayRGB6(u32 color){return ((color>>18)&63u)|((color>>2)&0x3F00u)|((color<<14)&0x3F0000u);}
bool Case(u32 scale,u32 consumer,RendererSettings::GLScaleAlgorithm algorithm,u32 blocked=0,bool artwork=true,bool geometry=true,u16 quarterTurnStep=0){
    const bool endpoints=blocked==1 || blocked==2;
    const bool rejected=blocked&&!endpoints&&blocked!=5&&!(blocked==4&&!artwork);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=gpu.GetRenderer();
    const auto* scan=dynamic_cast<VulkanScanoutRenderer*>(&renderer);
    if (!scan) return false;
    const auto reconstructionCount=[&]{return scan->GetCaptureOverlayCount();};
    RendererSettings settings{};settings.ScaleFactor=scale;
    settings.VulkanHighResolutionCapture=true;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalUpscaleAlgorithm=algorithm;
    settings.WholeScene2D.HybridStrictAffineHighRes=geometry;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=artwork;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    if(blocked==4){settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::NNEDI3;
        settings.WholeScene2D.HybridNNEDI3PremultipliedRGB=true;}
    renderer.SetRenderSettings(settings);
    gpu.ScreensEnabled=true;gpu.GPU2D_A.Enabled=gpu.GPU2D_B.Enabled=true;
    gpu.GPU3D.SetEnabled(true,true);gpu.MapVRAM_CD(2,0x80);
    for(u32 e=0;e<2;++e){auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
        engine.OBJEnable=false;engine.DispCnt=1u<<16;engine.LayerEnable=0;
        gpu.WritePalette<u16>(e*0x400,0x7C00);
        auto* oam=reinterpret_cast<u16*>(gpu.OAM)+e*512;for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    }
    gpu.GPU2D_A.DispCnt|=8u;gpu.GPU2D_A.LayerEnable=1;
    Vertex vertices[3]{};melonDS::Polygon triangle{};TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    // Partial raw captures keep the established high-resolution producer.
    // Full source-A capture intentionally uses the shared native resolve.
    renderer.Start3DRendering();gpu.CaptureCnt=(1u<<31)|(1u<<24)|(2u<<16);
    gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
    for(u32 y=0;y<192;++y){gpu.VCount=y;renderer.DrawSprites(y);renderer.DrawScanline(y);}
    gpu.StartScanline(192);nds->CancelEvent(Event_LCD);
    // A different current 3D producer must not replace this retained epoch.
    for(auto& vertex:vertices){vertex.FinalColor[0]=0;vertex.FinalColor[1]=511;}
    renderer.Start3DRendering();renderer.SwapBuffers();
    int width=0,height=0;std::vector<u32> captured;
    const auto readCapture=[&](std::vector<u32>& output){return renderer.ReadWholeScene2DDebugView(0,
        WholeScene2DDebugView::CaptureOutput256Bank2,width,height,output,nullptr,nullptr);};
    if(!Check(readCapture(captured)&&width==s32(128*scale)&&height==s32(128*scale),"raw 3D capture must produce a resident enhanced epoch"))return false;
    u32 red=0,green=0;for(u32 color:captured){red+=(color&255u)>((color>>8)&255u)+16u;green+=((color>>8)&255u)>(color&255u)+16u;}
    if(!Check(red>100&&green==0,"capture must retain the preceding red raster before the queued green producer"))return false;
    const u32 captureWidth=width,captureHeight=height;
    gpu.MapVRAM_CD(2,consumer?0x84:0x81);gpu.MapVRAM_AB(1,0x82);gpu.MapVRAM_I(8,0x82);
    gpu.GPU2D_A.DispCnt=gpu.GPU2D_B.DispCnt=1u<<16;gpu.GPU2D_A.LayerEnable=gpu.GPU2D_B.LayerEnable=0;
    auto& engine=consumer?gpu.GPU2D_B:gpu.GPU2D_A;
    engine.OBJEnable=true;engine.DispCnt=(1u<<16)|5u|(1u<<10)|(1u<<12);engine.LayerEnable=20u;
    engine.BGCnt[2]=0x84;engine.BGRotA[0]=engine.BGRotD[0]=256;engine.BGRotB[0]=engine.BGRotC[0]=0;
    // Also target BG2 over backdrop so rows outside the OBJ still have
    // a possible blend. The retained red raster must be attenuated once.
    if(blocked==1){engine.BlendCnt=20u|0x40u|((4u|32u)<<8);engine.EVA=engine.EVB=8;}
    if(blocked==2){engine.DispCnt|=1u<<13;engine.WinCnt[0]=engine.WinCnt[2]=0x3F;}
    if(blocked==3){engine.BGCnt[2]|=0x40u;engine.BGMosaicSize[0]=engine.BGMosaicSize[1]=1;}
    if(blocked==5||blocked==7)gpu.MapVRAM_CD(3,0x80);
    if(blocked==7)gpu.MapVRAM_AB(0,0x80);
    if(blocked==6)gpu.MapVRAM_CD(3,0);
    auto* oam=reinterpret_cast<u16*>(gpu.OAM)+consumer*512;
    oam[0]=36u|0x2000u;oam[1]=40u|0x4000u;oam[2]=0;
    if (quarterTurnStep)
    {
        oam[0]|=0x100u;
        oam[3]=oam[15]=0;
        oam[7]=quarterTurnStep;
        oam[11]=u16(-quarterTurnStep);
        engine.BlendCnt=0xbfu;
        engine.EVY=0;
    }
    for(u32 i=1;i<256;++i)gpu.WritePalette<u16>(consumer*0x400+0x200+i*2,
        u16((i*7%32)|((i*13%32)<<5)|((i*19%32)<<10)));
    const auto layout=OBJSourceLayout::Decode(oam[0],oam[1],oam[2],engine.DispCnt);
    for(u32 y=0;y<layout.Height;++y)for(u32 x=0;x<layout.Width;++x){
        const u32 address=OBJSourceAddress(layout.Format,layout.Base,layout.Stride,x,y);
        const u8 value=(x+y)%5<3?1+(x*17+y*13)%254:0;
        if(consumer)gpu.WriteVRAM_BOBJ<u8>(address,value);else gpu.WriteVRAM_AOBJ<u8>(address,value);
    }
    std::vector<u32> nativeBase,base,selected;std::vector<u8> guestBase;
    for(u32 variant=0;variant<3;++variant){
        settings.WholeScene2D.CaptureBacked=variant==1;
        settings.WholeScene2D.HybridWindowEdgeAssist=settings.WholeScene2D.HybridTarget2AlphaBlendAssist=
            settings.WholeScene2D.HybridNativeEffectGuard=settings.WholeScene2D.HybridForeground2DBase=variant==1;
        renderer.SetRenderSettings(settings);
        const u64 before=reconstructionCount(),probes=scan->GetCaptureEndpointCount();
        gpu.CaptureCnt=blocked>=5?((1u<<31)|(3u<<20)|(3u<<16)):0u;
        gpu.CaptureEnable=false;gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        // The guest can change the request while the enhanced writer retains
        // its original destination. Two writable banks alone are insufficient.
        if(blocked==7)gpu.CaptureCnt&=~(3u<<16);
        for(u32 y=0;y<192;++y){gpu.VCount=y;gpu.ScreenSwap=y<96;
            if(blocked==2)engine.Win0Active=1;
            engine.BGXRefInternal[0]=0;engine.BGYRefInternal[0]=y*256;
            renderer.DrawSprites(y);renderer.DrawScanline(y);}
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.Start3DRendering();renderer.SwapBuffers();
        if (blocked>=5)
        {
            renderer.SyncVRAMCapture(0,0,3,true,false);
            renderer.SyncVRAMCapture(3,0,3,true,false);
        }
        void *a,*b;if(!renderer.GetFramebuffers(&a,&b))return false;
        std::vector<u32> native(static_cast<u32*>(a),static_cast<u32*>(a)+256*192);
        native.insert(native.end(),static_cast<u32*>(b),static_cast<u32*>(b)+256*192);
        std::vector<u8> guest;for(u32 bank=0;bank<9;++bank){const u32 kb=bank<4?128:bank==4?64:bank<7?16:bank==7?32:16;
            guest.insert(guest.end(),gpu.VRAM[bank],gpu.VRAM[bank]+kb*1024);}
        if(!variant){nativeBase=native;guestBase=guest;}
        else if(!Check(native==nativeBase&&guest==guestBase,"captured UI preference changes native hardware pixels or guest memory"))return false;
        int w=0,h=0;if(!renderer.GetPresentationFramebuffers(&a,&b,w,h)||w!=s32(256*scale)||h!=s32(192*scale))return false;
        std::vector<u32> output(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);output.insert(output.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
        if(!Check((reconstructionCount()>before)==(variant==1&&!rejected&&!endpoints),"capture preference must select the actual source consumer only when enabled and admitted"))return false;
        if(!Check((scan->GetCaptureEndpointCount()>probes)==(variant==1&&endpoints),
                  "blend/window rows must use the captured endpoint pair only when requested"))return false;
        std::vector<u32> retained;if(!Check(readCapture(retained)&&retained==captured,"reader preference/mapping must not destroy or rewrite the retained capture epoch"))return false;
        if(!variant)base=output;
        else if(rejected){if(!Check(output==base,"unsupported capture/UI state must preserve the established fallback"))return false;}
        else if(variant==1){
            selected=output;if(!Check(selected!=base,"captured UI preference has no presentation effect"))return false;
            u32 checked=0,edge=0,ui=0;
            for(u32 y=36*scale;y<52*scale;++y)for(u32 x=40*scale;x<56*scale;++x)
                ui+=output[consumer*w*h+y*w+x]!=base[consumer*w*h+y*w+x];
            // Admission is per scanline. A scaled sprite must retain the
            // fallback on its rows while the rest of the scene stays enhanced.
            const bool fractional = quarterTurnStep && quarterTurnStep!=256;
            if(!Check(fractional ? ui==0 : ui!=0,"captured UI selected the wrong sprite sampling path"))return false;
            for(u32 y=0;y<captureHeight;++y)for(u32 x=0;x<captureWidth;++x){
                if(fractional && y>=36*scale && y<52*scale) continue;
                if(x>=12*scale&&x<84*scale&&y<80*scale)continue;
                const u32 p=y*w+x,color=captured[y*captureWidth+x];if(!(color>>24))continue;
                const u32 physical=consumer^(y/scale>=96); // A is top before the split.
                const u32 original=(color>>2)&0x003F3F3Fu;
                // The blue backdrop is palette RGB555, expanded to 62,
                // while the red retained sample may reach 63.
                const u32 expected=blocked==1 ? (((original+0x3f0101u)>>1)&0x003f3f3fu) : original;
                if(DisplayRGB6(output[physical*w*h+p])!=expected){
                    std::fprintf(stderr,"capture scale=%u consumer=%u model=%u xy=%u,%u source=%08x display=%08x\n",scale,consumer,u32(algorithm),x,y,color,output[physical*w*h+p]);
                    return Check(false,"captured RGB6 detail must remain unfiltered and independent of the current green raster");}
                ++checked;const u32 nx=x/scale,ny=y/scale;
                for(u32 sy=0;sy<scale;++sy)for(u32 sx=0;sx<scale;++sx)
                    edge+=(captured[(ny*scale+sy)*captureWidth+nx*scale+sx]>>24)==0;
            }
            if(!Check(checked&&edge,"capture fixture must distinguish retained subpixel edges"))return false;
        }else if(!Check(output==base,"captured UI A/B/A retains stale reconstruction or source products"))return false;
    }
    std::printf("Captured UI %ux engine=%u model=%u guard=%u artwork=%u: fixed capture epoch/detail, queued green 3D, native/all guest bytes, LCD swaps and A/B/A\n",scale,consumer,u32(algorithm),blocked,u32(artwork));
    return true;
}
}
int RunVulkanCapturedUISettingsTests(){
    if(!Case(3,0,RendererSettings::GLScaleAlgorithm::Spline36,0,false,false))return 1;
    for(u32 scale:{2u,4u,5u})for(u32 consumer:{0u,1u})
        if(!Case(scale,consumer,RendererSettings::GLScaleAlgorithm::Spline36))return 1;
    for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3,
        RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!Case(2,0,model))return 1;
    for(u32 blocked=1;blocked<=5;++blocked)
        if(!Case(2,0,blocked==4?RendererSettings::GLScaleAlgorithm::NNEDI3:RendererSettings::GLScaleAlgorithm::Spline36,blocked))return 1;
    if(!Case(2,0,RendererSettings::GLScaleAlgorithm::Spline36,0,false)||
        !Case(2,1,RendererSettings::GLScaleAlgorithm::NNEDI3,4,false))return 1;
    return 0;
}
int RunVulkanCapturedUITransportTests(){
    for(u32 scale:{2u,4u,5u})for(u32 consumer:{0u,1u})
        if(!Case(scale,consumer,RendererSettings::GLScaleAlgorithm::Spline36,5))return 1;
    return Case(2,0,RendererSettings::GLScaleAlgorithm::NNEDI3,5)&&
        Case(2,0,RendererSettings::GLScaleAlgorithm::Spline36,6)&&
        Case(2,0,RendererSettings::GLScaleAlgorithm::Spline36,7)?0:1;
}
int RunVulkanScanoutCapturedUISettingsTests(){
    Vulkan::Context context;
    if (!context.Init()) return 77;
    using Algorithm=RendererSettings::GLScaleAlgorithm;
    for (u32 scale:{2u,3u,4u}) for (u32 consumer:{0u,1u})
        if (!Case(scale,consumer,Algorithm::Spline36,0,true,true)) return 1;
    // A one-to-one quarter turn preserves the grid. A scaled turn does not.
    for (u16 step : {256, 255})
        if (!Case(4,0,Algorithm::NNEDI3,0,true,true,step)) return 1;
    for (u32 blocked:{1u,2u,3u,5u,6u,7u})
        if (!Case(2,0,Algorithm::Spline36,blocked,true,true)) return 1;
    return 0;
}
