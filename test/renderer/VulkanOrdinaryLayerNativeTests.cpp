// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "NDS.h"
#include "VulkanScanoutProbe.h"
#include "DisplayCaptureLayout.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>
using namespace melonDS;
namespace {
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Ordinary native integration: %s\n",why);return ok;}
bool Case(u32 scale,bool postprocessing=false,RendererSettings::GLScaleAlgorithm algorithm=RendererSettings::GLScaleAlgorithm::Spline36,
          bool windows=false)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=&gpu.GetRenderer();
    auto* deviceScanout=dynamic_cast<VulkanScanoutRenderer*>(renderer);
    if (!deviceScanout) return false;
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    gpu.MapVRAM_AB(0,0x81);gpu.MapVRAM_AB(1,0x80);gpu.MapVRAM_CD(2,0x84);
    gpu.MapVRAM_E(4,0x82);gpu.MapVRAM_CD(3,0x84);
    for(u32 bank:{0u,2u}){
        std::memset(gpu.VRAM[bank],0,128*1024);
        for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x){
            const u32 index=(x+y)%5==0?0u:(x+y)%2+1u,offset=16384+y*4+x/2;
            gpu.VRAM[bank][offset]|=index<<((x%2)*4);
        }
        std::memset(gpu.VRAM[bank]+32768,0x33,32);
        gpu.VRAMDirty[bank].SetRange(0,256);
    }
    std::memset(gpu.VRAM_E,0x33,32);gpu.VRAMDirty[4].SetRange(0,128);
    std::memset(gpu.VRAM_D,0x33,32);gpu.VRAMDirty[3].SetRange(0,256);
    for(u32 engine=0;engine<2;++engine){
        for(u32 i=0;i<256;++i){gpu.WritePalette<u16>((engine?0x400:0)+i*2,i==1?0x001F:i==2?0x03E0:0x7C00);
            gpu.WritePalette<u16>((engine?0x600:0x200)+i*2,i==3?0x03FF:0);}
        auto* oam=reinterpret_cast<u16*>(gpu.OAM+(engine?0x400:0));
        for(u32 i=0;i<128;++i)oam[i*4]=0x0200;
        oam[0]=32;oam[1]=32;oam[2]=0;
        oam[4]=32|0x0400;oam[5]=48;oam[6]=0;
        if(windows){oam[8]=36|0x0800;oam[9]=36;oam[10]=0;}
    }
    std::vector<u32> baseline;std::vector<u8> guest;
    std::vector<u32> postScreens, postCapture;
    for (unsigned iteration = 0; iteration < (postprocessing ? 3u : 2u); ++iteration) {
        const bool enhanced = iteration != 0;
        RendererSettings settings{};settings.ScaleFactor=scale;settings.VulkanHighResolutionCapture=true;
        settings.VulkanOrdinaryLayerReconstruction=enhanced&&!postprocessing;
        settings.VulkanOrdinaryLayerAlgorithm=algorithm;
        settings.VulkanFinalNativeUpscale=postprocessing;
        settings.VulkanFinal3DResolve=enhanced&&postprocessing;
        if (iteration == 2) {
            // Final-screen filtering must be independent of Hybrid source settings.
            auto& policy = settings.WholeScene2D;
            policy.HybridStrictAffineHighRes = policy.HybridStrictAffineSourceEnhancement = true;
            policy.HybridStrictAffineConnectedSources = policy.HybridStrictAffineTopTextBG = true;
            policy.HybridAffineAlpha = RendererSettings::AffineAlphaReconstruction::NNEDI3;
        }
        renderer->SetRenderSettings(settings);
        std::memset(gpu.VRAM_B,0,128*1024);gpu.VRAMDirty[1].SetRange(0,256);
        for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B}){
            engine->Enabled=true;engine->ForcedBlank=false;engine->DispCnt=(1u<<16)|(1u<<12)|(1u<<13);
            engine->LayerEnable=19;engine->OBJEnable=true;engine->BGCnt[0]=4;engine->BGCnt[1]=0x109;
            engine->Win0Coords[0]=40;engine->Win0Coords[1]=80;engine->WinCnt[0]=63;engine->WinCnt[2]=62;
            if(windows){engine->DispCnt|=0x8000;engine->WinCnt[3]=45;}
        }
        renderer->Start3DRendering();gpu.CaptureCnt=(1u<<31)|(1u<<16)|(3u<<20);
        gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y){
            gpu.VCount=y;
            for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B}){
                engine->Win0Active=y>=24&&y<96;engine->BlendCnt=63u|(63u<<8)|(((y/24)%4)<<6);
                engine->EVA=engine->EVB=8;engine->EVY=7;engine->BGXPos[0]=y%5;engine->BGYPos[0]=0;
            }
            renderer->DrawSprites(y);renderer->DrawScanline(y);
        }
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
        renderer->SyncVRAMCapture(1,0,3,true,false);
        void *top,*bottom;if(!renderer->GetFramebuffers(&top,&bottom))return false;
        std::vector<u32> frame(static_cast<const u32*>(top),static_cast<const u32*>(top)+256*192);
        frame.insert(frame.end(),static_cast<const u32*>(bottom),static_cast<const u32*>(bottom)+256*192);
        std::vector<u8> memory;for(u32 bank:{0u,1u,2u,3u})memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+128*1024);
        if(!enhanced){baseline=std::move(frame);guest=std::move(memory);continue;}
        if(!Check(frame==baseline,"ordinary reconstruction changes native framebuffers")||
           !Check(memory==guest,"ordinary reconstruction changes guest VRAM"))return false;
        int width,height;if(!Check(renderer->GetPresentationFramebuffers(&top,&bottom,width,height)&&
            width==s32(256*scale)&&height==s32(192*scale),"ordinary reconstruction publishes enhanced screens"))return false;
        u32 changed[2]{};
        for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<u32(height);++y)for(u32 x=0;x<u32(width);++x){
            const u32 value=static_cast<const u32*>(screen?bottom:top)[y*width+x];
            changed[screen]+=((value>>2)&0x003F3F3Fu)!=((frame[screen*256*192+(y/scale)*256+x/scale]>>2)&0x003F3F3Fu);
            if(!Check(value>>24==255,"ordinary reconstruction changes LCD alpha"))return false;
        }
        if(!Check(changed[0]>0&&changed[1]>0,"native fixture must actually exercise ordinary reconstruction on both engines"))return false;
        if(postprocessing)
        {
            if(!Check(deviceScanout->GetFinalFilterScreens()!=0,"native postprocessing silently falls back"))return false;
            const auto* upper = static_cast<const u32*>(top);
            const auto* lower = static_cast<const u32*>(bottom);
            std::vector<u32> screens(upper, upper + width * height);
            screens.insert(screens.end(), lower, lower + width * height);
            std::vector<u32> retained;
            int cw, ch;
            if (!Check(renderer->ReadWholeScene2DDebugView(0, WholeScene2DDebugView::CaptureOutput256Bank1,
                    cw, ch, retained, nullptr, nullptr) && cw == width && ch == height,
                    "postprocessing must retain the enhanced capture")) return false;
            if (iteration == 1) {
                postScreens = std::move(screens);
                postCapture = std::move(retained);
            } else if (!Check(screens == postScreens && retained == postCapture,
                    "source artwork overrides changed completed-screen output or enhanced capture")) return false;
            std::printf("Postprocessing native integration %ux: both native framebuffers and four guest VRAM banks exact, both engines reconstructed\n",scale);
            continue;
        }
        std::vector<u32> captured;int cw,ch;
        if(!Check(deviceScanout->GetOrdinaryLayerReconstructionCount()>0 &&
            VulkanScanoutProbe::Algorithm(*deviceScanout)==algorithm,
            "ordinary model silently falls back"))return false;
        if(!Check(renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,cw,ch,captured,nullptr,nullptr)&&
            cw==width&&ch==height,"ordinary reconstruction publishes enhanced re-capture"))return false;
        const auto* lcd=static_cast<const u32*>(top);
        for(u32 p=0;p<captured.size();++p){const u32 rgb=captured[p]&0x00FFFFFFu,bgra=((rgb&255u)<<16)|(rgb&0xFF00u)|(rgb>>16);
            if(!Check(((lcd[p]>>2)&0x003F3F3Fu)==((bgra>>2)&0x003F3F3Fu),"ordinary LCD and re-capture differ before master brightness"))return false;}
        std::printf("Ordinary native integration %ux OBJwindow=%u: both framebuffers and four guest banks exact, both engines enhanced (%u/%u pixels), LCD/re-capture exact\n",scale,u32(windows),changed[0],changed[1]);
    }
    return true;
}
}
int RunVulkanOrdinaryLayerNativeTests(){
    for(u32 scale:{2u,4u})for(bool windows:{false,true})
        if(!Case(scale,false,RendererSettings::GLScaleAlgorithm::Spline36,windows))return 1;
    return 0;
}
int RunVulkanScanoutOrdinaryLayerTests(){
    Vulkan::Context context;
    if (!context.Init()) return 77;
    return RunVulkanOrdinaryLayerNativeTests();
}
int RunVulkanPostprocessingNativeTests(){return Case(2,true)&&Case(4,true)?0:1;}
int RunVulkanNeuralLayerNativeTests()
{
    for(u32 scale:{2u,4u})for(auto algorithm:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,
        RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,
        RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!Case(scale,false,algorithm))return 1;
    return 0;
}
