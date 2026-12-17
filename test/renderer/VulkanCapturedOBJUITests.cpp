// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU_VulkanScanout.h"
#include "NDS.h"
#include "VulkanTestScene.h"
#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>
using namespace melonDS;
namespace {
bool Check(bool value,const char* message){if(!value)std::fprintf(stderr,"Captured OBJ UI: %s\n",message);return value;}
u32 DisplayRGB6(u32 color){return ((color>>18)&63u)|((color>>2)&0x3F00u)|((color<<14)&0x3F0000u);}
bool Case(u32 scale,u32 consumer,RendererSettings::GLScaleAlgorithm model,u32 blocked=0,bool supersample=false,bool flip=false,bool transport=false,bool isolatedCapture=false,bool vramDisplay=false){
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
    settings.VulkanFinalUpscaleAlgorithm=model;
    settings.WholeScene2D.HybridStrictAffineHighRes=settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    if(supersample)settings.WholeScene2D.HybridAffineSampling=RendererSettings::AffineSampling::Supersample2x;
    renderer.SetRenderSettings(settings);gpu.ScreensEnabled=true;
    gpu.GPU2D_A.Enabled=gpu.GPU2D_B.Enabled=true;gpu.GPU3D.SetEnabled(true,true);
    const u32 bank=consumer?3:1;
    if(consumer)gpu.MapVRAM_CD(bank,0x80);else gpu.MapVRAM_AB(bank,0x80);
    for(u32 e=0;e<2;++e){auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
        engine.OBJEnable=false;engine.DispCnt=1u<<16;engine.LayerEnable=0;
        gpu.WritePalette<u16>(e*0x400,0x7C00);
        auto* oam=reinterpret_cast<u16*>(gpu.OAM)+e*512;for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    }
    gpu.GPU2D_A.DispCnt|=8u;gpu.GPU2D_A.LayerEnable=1;
    Vertex vertices[3]{};melonDS::Polygon triangle{};TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    renderer.Start3DRendering();gpu.CaptureCnt=(1u<<31)|(3u<<20)|(bank<<16);
    gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
    for(u32 y=0;y<192;++y){gpu.VCount=y;renderer.DrawSprites(y);renderer.DrawScanline(y);}
    gpu.StartScanline(192);nds->CancelEvent(Event_LCD);
    for(auto& vertex:vertices){vertex.FinalColor[0]=0;vertex.FinalColor[1]=511;}
    renderer.Start3DRendering();renderer.SwapBuffers();
    int width=0,height=0;std::vector<u32> captured;
    const auto readCapture=[&](std::vector<u32>& output){return renderer.ReadWholeScene2DDebugView(0,
        consumer?WholeScene2DDebugView::CaptureOutput256Bank3:WholeScene2DDebugView::CaptureOutput256Bank1,
        width,height,output,nullptr,nullptr);};
    if(!Check(readCapture(captured)&&width==s32(256*scale)&&height==s32(192*scale),"full source-A capture must have a resident fixed product"))return false;
    u32 red=0,green=0;for(u32 color:captured){red+=(color&255u)>((color>>8)&255u)+16u;green+=((color>>8)&255u)>(color&255u)+16u;}
    if(!Check(red>100&&green==0,"capture must retain the preceding red raster before the queued green producer"))return false;
    if(consumer)gpu.MapVRAM_CD(bank,0x84);else gpu.MapVRAM_AB(bank,0x82);
    gpu.MapVRAM_CD(2,consumer?0x84:0x81);
    gpu.GPU2D_A.DispCnt=gpu.GPU2D_B.DispCnt=1u<<16;gpu.GPU2D_A.LayerEnable=gpu.GPU2D_B.LayerEnable=0;
    auto& engine=consumer?gpu.GPU2D_B:gpu.GPU2D_A;
    engine.OBJEnable=true;engine.DispCnt=(1u<<16)|(1u<<12)|(1u<<8)|0x20u;engine.LayerEnable=17;
    if(isolatedCapture){
        engine.DispCnt &= ~(1u<<8);
        engine.LayerEnable = 1u<<4;
        engine.BlendCnt = vramDisplay ? (flip ? 0x00BC : 0x3B45) : 0x2F40;
        // Active OBJ brightness must be applied to the retained samples.
        if (blocked == 4) engine.BlendCnt = 0x00BC;
        engine.EVY = blocked == 4 ? 8 : 0;
    }
    if(vramDisplay)gpu.GPU2D_A.DispCnt=2u<<16;
    engine.BGCnt[0]=0x880;
    auto* oam=reinterpret_cast<u16*>(gpu.OAM)+consumer*512;
    // A capture can be tiled in screen order opposite to OAM order.
    for(u32 y=0;y<3;++y)for(u32 x=0;x<4;++x){const u32 i=y*4+(vramDisplay?3-x:x);
        oam[i*4]=y*64|0xC00u;oam[i*4+1]=x*64|0xC000u|(flip?0x1000u:0u);
        oam[i*4+2]=(y*8*32+x*8)|(2u<<10)|((blocked==2?7u:15u)<<12);
    }
    // A normal tall sprite in each strip makes the unsupported mixed-source
    // topology visible on every row, independently of bitmap capture opacity.
    if(blocked==1)for(u32 y=0;y<3;++y){const u32 i=12+y;
        oam[i*4]=y*64|0x8000u;oam[i*4+1]=200u|0xC000u;oam[i*4+2]=0;
    }
    if(blocked==3){engine.DispCnt|=1u<<13;engine.WinCnt[0]=engine.WinCnt[2]=0x3F;}
    const auto write8=[&](u32 a,u8 v){if(consumer)gpu.WriteVRAM_BBG<u8>(a,v);else gpu.WriteVRAM_ABG<u8>(a,v);};
    const auto write16=[&](u32 a,u16 v){if(consumer)gpu.WriteVRAM_BBG<u16>(a,v);else gpu.WriteVRAM_ABG<u16>(a,v);};
    for(u32 i=1;i<32;++i)gpu.WritePalette<u16>(consumer*0x400+i*2,u16((i*7%32)|((i*13%32)<<5)|((i*19%32)<<10)));
    for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x)write8(64+y*8+x,(x+y)%4?1+(x*11+y*7)%31:0);
    for(u32 y=16;y<18;++y)for(u32 x=17;x<21;++x)write16(0x4000+(y*32+x)*2,1);
    const u32 captureBank=consumer?1:0;
    if(transport)gpu.MapVRAM_AB(captureBank,0x80);
    std::vector<u32> nativeBase,base;std::vector<u8> guestBase;
    for(u32 variant=0;variant<3;++variant){
        settings.WholeScene2D.CaptureBacked=variant==1;renderer.SetRenderSettings(settings);
        const auto before=reconstructionCount();
        gpu.CaptureCnt=transport?((1u<<31)|(3u<<20)|(captureBank<<16)):0u;
        gpu.CaptureEnable=false;gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y){gpu.VCount=y;gpu.ScreenSwap=y<96;if(blocked==3)engine.Win0Active=1;
            renderer.DrawSprites(y);renderer.DrawScanline(y);}
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.Start3DRendering();renderer.SwapBuffers();
        if (transport) renderer.SyncVRAMCapture(captureBank,0,3,true,false);
        void *a,*b;if(!renderer.GetFramebuffers(&a,&b))return false;
        std::vector<u32> native(static_cast<u32*>(a),static_cast<u32*>(a)+256*192);
        native.insert(native.end(),static_cast<u32*>(b),static_cast<u32*>(b)+256*192);
        std::vector<u8> guest;for(u32 bank=0;bank<9;++bank){const u32 kb=bank<4?128:bank==4?64:bank<7?16:bank==7?32:16;
            guest.insert(guest.end(),gpu.VRAM[bank],gpu.VRAM[bank]+kb*1024);}
        if(!variant){nativeBase=native;guestBase=guest;}
        else if(!Check(native==nativeBase&&guest==guestBase,"reader changes native hardware output or guest VRAM"))return false;
        int w=0,h=0;if(!renderer.GetPresentationFramebuffers(&a,&b,w,h)||w!=s32(256*scale)||h!=s32(192*scale))return false;
        std::vector<u32> output(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);output.insert(output.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
        const bool reconstruct=variant==1&&!blocked&&!isolatedCapture;
        if(!Check((reconstructionCount()>before)==reconstruct,"only composed capture readers should reconstruct ordinary layers"))return false;
        std::vector<u32> retained;if(!Check(readCapture(retained)&&retained==captured,"reader or OBJ mapping destroys the retained capture epoch"))return false;
        if(!variant)base=output;
        else if((blocked&&blocked!=4)||variant==2){if(!Check(output==base,"fallback or reader A/B/A changes the established output"))return false;}
        else{
            u32 ui=0,checked=0;
            for(u32 y=128*scale;y<144*scale;++y)for(u32 x=136*scale;x<168*scale;++x){
                const u32 p=(consumer^(y/scale>=96))*w*h+y*w+x;ui+=output[p]!=base[p];}
            if(!isolatedCapture&&!Check(ui!=0,"current text UI has no actual reconstruction consumer"))return false;
            for(u32 y=0;y<u32(h);++y)for(u32 x=0;x<u32(w);++x){
                if(!isolatedCapture&&x>=104*scale&&x<200*scale&&y>=96*scale&&y<176*scale)continue;
                const u32 p=y*w+x,physical=consumer^(y/scale>=96),sx=flip?(x/(64*scale))*64*scale+64*scale-1-x%(64*scale):x;
                const auto source=captured[y*w+sx];
                const u32 rgb=(source>>2)&0x003F3F3Fu;
                const u32 expected=blocked==4 ? ((rgb+0x00404040u)>>1)&0x003f3f3fu : rgb;
                if(DisplayRGB6(output[physical*w*h+p])!=expected){
                    std::fprintf(stderr,"captured OBJ %ux engine=%u model=%u xy=%u,%u source=%08x output=%08x\n",scale,consumer,u32(model),x,y,source,output[physical*w*h+p]);
                    return Check(false,"captured bitmap RGB6 must bypass filtering and the queued current green raster");}
                ++checked;
            }
            if(!Check(checked>1000,"retained source detail fixture has no visible samples"))return false;
        }
    }
    std::printf("Captured OBJ UI %ux engine=%u model=%u guard=%u supersample=%u flip=%u transport=%u: full source-A epoch, 12 bitmap OAM pieces, current text, LCD swaps, native/all guest bytes and A/B/A\n",scale,consumer,u32(model),blocked,u32(supersample),u32(flip),u32(transport));
    return true;
}
}
int RunVulkanCapturedOBJUISettingsTests(){
    for(u32 scale:{2u,4u,5u})for(u32 consumer:{0u,1u})
        if(!Case(scale,consumer,RendererSettings::GLScaleAlgorithm::Spline36))return 1;
    for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3,
        RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!Case(2,0,model))return 1;
    for(u32 blocked=1;blocked<=3;++blocked)
        if(!Case(2,0,RendererSettings::GLScaleAlgorithm::Spline36,blocked))return 1;
    if(!Case(2,0,RendererSettings::GLScaleAlgorithm::Spline36,0,true)||
        !Case(2,1,RendererSettings::GLScaleAlgorithm::Spline36,0,false,true))return 1;
    return 0;
}
int RunVulkanCapturedOBJUITransportTests(){
    if(!Case(4,1,RendererSettings::GLScaleAlgorithm::Spline36,0,false,false,true,true))return 1;
    // The VRAM companion allows direct display of a contiguous retained row.
    // A flipped tile must still use the ordered compositor.
    if(!Case(4,1,RendererSettings::GLScaleAlgorithm::Spline36,4,false,false,true,true,true))return 1;
    for(bool flip:{false,true})
        if(!Case(4,1,RendererSettings::GLScaleAlgorithm::Spline36,0,false,flip,true,true,true))return 1;
    for(u32 scale:{2u,4u,5u})for(u32 consumer:{0u,1u})
        if(!Case(scale,consumer,RendererSettings::GLScaleAlgorithm::Spline36,0,false,false,true))return 1;
    return Case(2,0,RendererSettings::GLScaleAlgorithm::NNEDI3,0,false,false,true)?0:1;
}
int RunVulkanScanoutCapturedOBJUISettingsTests(){
    Vulkan::Context context;
    if (!context.Init()) return 77;
    using Algorithm=RendererSettings::GLScaleAlgorithm;
    for (u32 scale:{2u,4u}) for (u32 consumer:{0u,1u})
        if (!Case(scale,consumer,Algorithm::Spline36,0,false,false,true,false,false)) return 1;
    for (u32 blocked:{1u,2u,3u})
        if (!Case(2,1,Algorithm::Spline36,blocked,false,false,false,false,false)) return 1;
    for (bool flip:{false,true})
        if (!Case(4,1,Algorithm::Spline36,0,false,flip,true,true,true)) return 1;
    return Case(4,1,Algorithm::Spline36,4,false,false,true,true,true) ? 0 : 1;
}
