// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU3D_Vulkan.h"
#include "WindowScanlineLatch.h"
#include "LayerCompositionRules.h"
#include "GPU_VulkanScanout.h"
#include "NDS.h"
#include <cstdio>
#include <cstring>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif
using namespace melonDS;
#include "OBJMosaicGLReference.h"
namespace {
bool Check(bool value,const char* message){if(!value)std::fprintf(stderr,"OBJ window: %s\n",message);return value;}
bool NativeParity()
{
    std::vector<u32> native;std::vector<u8> guest;
    for(bool enhanced:{false,true})
    {
        auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
        gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
        auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
        RendererSettings settings{};settings.ScaleFactor=enhanced?2:1;
        settings.VulkanHighResolutionCapture=enhanced;renderer.SetRenderSettings(settings);
        gpu.ScreensEnabled=gpu.ScreenSwap=true;gpu.MapVRAM_AB(0,0x82);gpu.MapVRAM_AB(1,0x80);gpu.MapVRAM_CD(2,0x81);
        auto& engine=gpu.GPU2D_A;engine.Enabled=engine.OBJEnable=true;engine.ForcedBlank=false;
        engine.DispCnt=(1u<<16)|0xF015;engine.LayerEnable=20;engine.BGCnt[2]=0x4080;
        engine.BGRotA[0]=engine.BGRotD[0]=256;engine.BGRotB[0]=engine.BGRotC[0]=0;
        engine.Win0Coords[0]=12;engine.Win0Coords[1]=15;engine.Win1Coords[0]=24;engine.Win1Coords[1]=20;
        engine.WinCnt[0]=4;engine.WinCnt[1]=32;engine.WinCnt[2]=0;engine.WinCnt[3]=36;
        engine.BlendCnt=4|(2u<<6);engine.EVY=8;
        auto* oam=reinterpret_cast<u16*>(gpu.OAM);for(u32 i=0;i<128;++i)oam[i*4]=0x200;
        oam[0]=0x2903;oam[1]=0x400A;oam[2]=0;
        const s16 matrix[]{160,64,-64,192};for(u32 c=0;c<4;++c)oam[3+c*4]=matrix[c];
        const auto layout=OBJSourceLayout::Decode(oam[0],oam[1],oam[2],engine.DispCnt);
        for(u32 y=0;y<16;++y)for(u32 x=0;x<16;++x)
            gpu.WriteVRAM_AOBJ<u8>(OBJSourceAddress(layout.Format,layout.Base,layout.Stride,x,y),(x+y)%3?1:0);
        auto* palette=reinterpret_cast<u16*>(gpu.Palette+0x200);palette[1]=0;
        auto* background=reinterpret_cast<u16*>(gpu.VRAM_C);
        for(u32 p=0;p<256*192;++p)background[p]=0x801F;
        for(u32 page=0;page<6;++page)gpu.VRAMDirty[2][page]=true;
        gpu.CaptureCnt=(1u<<31)|(1u<<16)|(3u<<20);gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y)
        {
            gpu.VCount=y;engine.BGXRefInternal[0]=0;engine.BGYRefInternal[0]=y*256;
            engine.Win0Active=engine.Win1Active=y<20?1:0;
            renderer.DrawSprites(y);palette[1]=y&1?0x7C00:0; // color cannot change mask support
            renderer.DrawScanline(y);
        }
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.SwapBuffers();
        void *top,*bottom;if(!renderer.GetFramebuffers(&top,&bottom))return false;
        std::vector<u32> output(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
        output.insert(output.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
        if(!enhanced){native=std::move(output);guest.assign(gpu.VRAM_B,gpu.VRAM_B+0x20000);continue;}
        if(!Check(output==native,"enhanced windows alter native framebuffer")||
            !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_B),"enhanced windows alter guest capture VRAM"))return false;
        int w,h;if(!Check(renderer.GetPresentationFramebuffers(&top,&bottom,w,h)&&w==512&&h==384,
            "window-only geometry did not produce enhanced presentation"))return false;
        int cw,ch;std::vector<u32> captured;
        if(!renderer.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,cw,ch,captured,nullptr,nullptr))return false;
        if(!Check(cw==w&&ch==h,"combined window re-capture size differs"))return false;
        for(u32 p=0;p<captured.size();++p)
        {
            const u32 c=static_cast<u32*>(top)[p],rgba=(c&0xFF00FF00u)|((c&255u)<<16)|((c>>16)&255u);
            if(!Check(rgba==captured[p],"combined window display/re-capture differ"))return false;
        }
    }
    std::puts("OBJ windows: native framebuffers and guest capture VRAM exact; unwindowed ordinary BG and palette timing preserved");
    return true;
}
// An independent spelling of the established GL compositor priority/effect
// equation, fed by the actual GL OBJ mask raster below.
u32 ReferenceColor(u32 permissions,u32 x,u32 y)
{
    u32 color=(permissions&4)?(x&1?0x00200020u:0x00002020u):0x00101010u;
    if((permissions&32)&&(permissions&4))
    {
        u32 result=0;
        for(u32 shift:{0u,8u,16u}){const u32 c=(color>>shift)&63;result|=(c+(((63-c)*8+8)>>4))<<shift;}
        color=result;
    }
    return color;
}
bool Cases(const Vulkan::Context& context,u32 scale)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x9010;engine.LayerEnable=20;
    gpu.MapVRAM_AB(0,0x82);auto* oam=reinterpret_cast<u16*>(gpu.OAM);
    const auto index=[](u32 x,u32 y){return ((x+y*3)%7&&((x^y)&3))?1u:0u;};
    const auto layout=OBJSourceLayout::Decode(0x2800,0x4000,0,engine.DispCnt);
    for(u32 y=0;y<16;++y)for(u32 x=0;x<16;++x)
        gpu.WriteVRAM_AOBJ<u8>(OBJSourceAddress(layout.Format,layout.Base,layout.Stride,x,y),index(x,y));
    auto* pal=reinterpret_cast<u16*>(gpu.Palette+0x200);pal[1]=0; // opaque black is a mask, too
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings{};settings.ScaleFactor=scale;settings.VulkanHighResolutionCapture=true;
    renderer.SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    gpu.MapVRAM_AB(1,0x81);gpu.MapVRAM_CD(2,0x80);
    engine.ForcedBlank=false;engine.DispCnt|=0x405;
    engine.BGCnt[2]=0x4084;engine.BGRotA[0]=engine.BGRotD[0]=256;
    engine.BGRotB[0]=engine.BGRotC[0]=0;
    engine.BlendCnt=4|(2u<<6);engine.EVY=8;
    *reinterpret_cast<u16*>(gpu.Palette)=0x2108;
    for(u32 p=0;p<256*192;++p)reinterpret_cast<u16*>(gpu.VRAM_B)[p]=(p&1)?0xc010:0x8210;
    for(u32 page=0;page<6;++page)gpu.VRAMDirty[1][page]=true;
    std::vector<u32> atlas(1024*512),empty(256*192*scale*scale);
    for(u32 sprite=0;sprite<2;++sprite)for(u32 y=0;y<16;++y)for(u32 x=0;x<16;++x)
        atlas[y*1024+sprite*64+x]=index(x,y)?0xFF000000u:0u;
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000);
    const u32 w=256*scale,h=192*scale,control=(3u<<20)|(2u<<16);
    for(u32 variant=0;variant<6;++variant)
    {
        for(u32 i=0;i<128;++i){oam[i*4]=0x200;oam[i*4+1]=oam[i*4+2]=oam[i*4+3]=0;}
        for(u32 i=0;i<2;++i){oam[i*4]=0x2800|3;oam[i*4+1]=0x4000|u16(10+i*6);}
        if(variant==1)oam[1]|=0x3000;
        if(variant==2||variant==3)
        {
            oam[0]|=variant==3?0x300:0x100;
            const s16 m[]{160,64,-64,192};for(u32 c=0;c<4;++c)oam[3+c*4]=m[c];
        }
        if(variant==4){oam[0]=0x2800|252;oam[1]=0x4000|508;}
        if(variant==5){oam[0]|=0x1000;engine.OBJMosaicSize[0]=7;} // OBJ-window mosaic is ignored
        else engine.OBJMosaicSize[0]=0;
        engine.WinCnt[0]=4;engine.WinCnt[1]=32;engine.WinCnt[2]=0;engine.WinCnt[3]=36;
        engine.DispCnt|=0x6000;engine.Win0Coords[0]=12;engine.Win0Coords[1]=15;
        engine.Win1Coords[0]=24;engine.Win1Coords[1]=20; // wrapped rectangle
        const auto savedOAM=std::vector<u16>(oam,oam+512);
        struct Window {u32 WinRegs,WinMask,WinPos[4],OBJWindowEnabled;};
        std::array<Window,192> rows{};
        gpu.CaptureCnt=control|(1u<<31);gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y)
        {
            gpu.VCount=y;engine.BGXRefInternal[0]=0;engine.BGYRefInternal[0]=y*256;
            engine.Win0Active=engine.Win1Active=y<20?1:0;
            LatchWindowScanline(rows[y],engine,0);
            renderer.DrawSprites(y);renderer.DrawScanline(y);
        }
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.SwapBuffers();
        int cw,ch;void *top,*bottom;
        if(!renderer.GetPresentationFramebuffers(&top,&bottom,cw,ch)||cw!=int(w)||ch!=int(h))return false;
        std::vector<u32> captured;
        if(!renderer.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank2,cw,ch,captured,nullptr,nullptr))return false;
        if(!Check(cw==int(w)&&ch==int(h),"re-capture extent differs"))return false;
        std::vector<u32> mask;
#ifdef OGLRENDERER_ENABLED
        std::array<u32,192> zero{},widths{};if(variant==5)widths.fill(7);
        if(!OBJMosaicGLReference(scale,empty,oam,zero,widths,mask,&atlas))return false;
#endif
        u32 positive=0;
        for(u32 y=0;y<h;++y)for(u32 x=0;x<w;++x)
        {
            const u32 p=y*w+x,color=static_cast<const u32*>(top)[p];
            const u32 rgb=((color>>18)&63)|(((color>>10)&63)<<8)|(((color>>2)&63)<<16);
            if(!Check(rgb==((captured[p]>>2)&0x003F3F3Fu),"display and re-capture differ"))return false;
#ifdef OGLRENDERER_ENABLED
            const auto& row=rows[y/scale];
            const bool win0=InsideWindowRegion(x/scale,row.WinPos[0],row.WinPos[1],row.WinMask);
            const bool win1=InsideWindowRegion(x/scale,row.WinPos[2],row.WinPos[3],row.WinMask>>3);
            // Original GL precedence, independently of the new shared selector.
            u32 permissions=row.WinRegs;
            if(mask[p])permissions>>=8;
            if(win1)permissions=row.WinRegs>>16;
            if(win0)permissions=row.WinRegs>>24;
            const u32 expected=ReferenceColor(permissions&255,x/scale,y/scale);
            if(rgb!=expected){std::fprintf(stderr,"OBJ window %ux case=%u xy=%u,%u VK=%08x GL=%08x\n",scale,variant,x,y,rgb,expected);return false;}
            positive+=mask[p]!=0;
#endif
        }
#ifdef OGLRENDERER_ENABLED
        if(!Check(positive>20,"GL window fixture drew no mask"))return false;
#endif
        if(!Check(!std::memcmp(savedOAM.data(),oam,1024)&&!std::memcmp(guest.data(),gpu.VRAM_A,guest.size()),
            "enhancement changed OAM or guest source memory"))return false;
    }
    std::printf("OBJ windows %ux: union, flips, affine/double, wrapping, rectangle precedence and effects exact\n",scale);
    return true;
}
}
int RunVulkanOBJWindowTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="obj-window";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,3u,4u})if(!Cases(context,scale))return 1;
    return NativeParity()?0:1;
}
