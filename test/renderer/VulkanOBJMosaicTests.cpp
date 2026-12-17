// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanScanoutProbe.h"
#include "VulkanRasterFixture.h"
#include "GPU_VulkanScanout.h"
#include "WindowScanlineLatch.h"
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
bool Check(bool ok,const char* message){if(!ok)std::fprintf(stderr,"OBJ mosaic: %s\n",message);return ok;}
bool NativeParity()
{
    std::vector<u8> guest;std::vector<u32> native;
    for(u32 scale:{2u,3u})for(bool windows:{false,true})for(bool enhanced:{false,true})
    {
        auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
        gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
        auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());if(!renderer)return false;
        RendererSettings settings{};settings.ScaleFactor=enhanced?scale:1;
        settings.VulkanHighResolutionCapture=enhanced;renderer->SetRenderSettings(settings);
        gpu.ScreensEnabled=gpu.ScreenSwap=true;
        gpu.MapVRAM_AB(0,0x82);gpu.MapVRAM_AB(1,0x80);gpu.MapVRAM_CD(3,0x84);
        auto* oam=reinterpret_cast<u16*>(gpu.OAM);
        for(u32 engine=0;engine<2;++engine)
        {
            auto& unit=engine?gpu.GPU2D_B:gpu.GPU2D_A;
            unit.Enabled=unit.OBJEnable=true;unit.ForcedBlank=false;
            unit.DispCnt=(1u<<16)|0x1010|(windows?0x8000u:0u);unit.LayerEnable=16;
            auto* entries=oam+engine*512;
            for(u32 i=0;i<128;++i)entries[i*4]=0x200;
            entries[0]=0x3300;entries[1]=0;entries[2]=0;
            if(windows)
            {
                entries[16]=0x0802;entries[17]=2;entries[18]=0;
                unit.WinCnt[2]=0;unit.WinCnt[3]=16;
            }
            const s16 matrix[]{128,64,-64,192};for(u32 c=0;c<4;++c)entries[3+c*4]=matrix[c];
        }
        gpu.CaptureCnt=(1u<<31)|(1u<<16)|(3u<<20);
        gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y)
        {
            for(u32 i=0;i<64;++i){gpu.WriteVRAM_AOBJ<u8>(i,1);gpu.WriteVRAM_BOBJ<u8>(i,1);}
            for(auto* unit:{&gpu.GPU2D_A,&gpu.GPU2D_B})
            {unit->OBJMosaicSize[0]=y%16;unit->OBJMosaicLine=y-y%3;}
            gpu.VCount=y;renderer->DrawSprites(y);
            for(u32 i=0;i<64;++i){gpu.WriteVRAM_AOBJ<u8>(i,2);gpu.WriteVRAM_BOBJ<u8>(i,2);}
            for(u32 engine=0;engine<2;++engine)
            {
                auto* palette=reinterpret_cast<u16*>(gpu.Palette+(engine?0x600:0x200));
                palette[1]=(y&1)?0x1F:0x3E0;palette[2]=0x7C00;
            }
            renderer->DrawScanline(y);
        }
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
        void *top,*bottom;if(!renderer->GetFramebuffers(&top,&bottom))return false;
        std::vector<u32> frames(static_cast<const u32*>(top),static_cast<const u32*>(top)+256*192);
        frames.insert(frames.end(),static_cast<const u32*>(bottom),static_cast<const u32*>(bottom)+256*192);
        if(!enhanced){native=std::move(frames);guest.assign(gpu.VRAM_B,gpu.VRAM_B+0x20000);continue;}
        if(!Check(frames==native,"mosaic enhancement changes native framebuffers")||
            !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_B),"mosaic enhancement changes guest capture VRAM"))return false;
        int w,h;if(!Check(renderer->GetPresentationFramebuffers(&top,&bottom,w,h)&&w==int(256*scale)&&h==int(192*scale),
            "ordinary affine mosaic geometry fell back instead of drawing enhanced"))return false;
        int cw,ch;std::vector<u32> captured;
        if(!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,cw,ch,captured,nullptr,nullptr))return false;
        if(!Check(cw==w&&ch==h,"ordinary mosaic re-capture extent differs"))return false;
        for(u32 i=0;i<captured.size();++i)
        {
            const u32 color=static_cast<const u32*>(top)[i];
            const u32 rgba=(color&0xFF00FF00u)|((color&255u)<<16)|((color>>16)&255u);
            if(!Check(rgba==captured[i],"ordinary mosaic display, palette timing and re-capture disagree"))return false;
        }
    }
    std::puts("OBJ mosaic 2x/3x: ordinary source prefetch, palette timing, with/without OBJ windows, native framebuffers and all guest capture bytes exact");
    return true;
}
bool Cases(const Vulkan::Context& context,u32 scale)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1020;engine.LayerEnable=16;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings{};settings.ScaleFactor=scale;settings.VulkanHighResolutionCapture=true;
    renderer.SetRenderSettings(settings);gpu.ScreensEnabled=gpu.ScreenSwap=true;
    engine.ForcedBlank=false;
    gpu.GPU3D.SetEnabled(true,true);
    gpu.GPU3D.RenderClearAttr2=0x7fffu;
    renderer.Start3DRendering();
    auto& raster=VulkanScanoutProbe::Raster(renderer);
    const auto target=raster.GetScaledRasterImage();
    if(!target||!raster.WaitForRendering())return false;
    TestScenes::RasterFixture upload(renderer.GetContext());
    const u32 w=256*scale,h=192*scale;
    std::vector<u32> source(w*h);
    for(u32 y=0;y<h;++y)for(u32 x=0;x<w;++x)
        source[y*w+x]=(x+y*3)%7?0xFF000000u|((x*6)&62)|(((y*10)&62)<<8)|((((x+y)*2)&62)<<16):0u;
    if(!upload.PaintImage(*target,source))return false;
    const auto frame=[&](u32 control,auto line){
        gpu.CaptureCnt=control|(1u<<31);gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y)
        {
            gpu.VCount=y;line(y);
            renderer.DrawScanline(y);
        }
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.SwapBuffers();
    };
    gpu.MapVRAM_AB(0,0x80);gpu.MapVRAM_CD(2,0x80);
    frame((3u<<20)|(1u<<24),[&](u32 y){renderer.DrawSprites(y);});
    int sw,sh;std::vector<u32> seed;
    if(!renderer.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank0,sw,sh,seed,nullptr,nullptr))return false;
    if(sw!=int(w)||sh!=int(h)||seed.size()!=source.size())return false;
    for(u32 i=0;i<source.size();++i)
        if(((seed[i]>>2)&0x3f3f3f)!=(source[i]&0x3f3f3f)||bool(seed[i]>>24)!=bool(source[i]>>24))
        {std::fprintf(stderr,"seed %u %08x source %08x\n",i,seed[i],source[i]);return false;}
    gpu.MapVRAM_AB(0,0x82);
    auto* oam=reinterpret_cast<u16*>(gpu.OAM);
    for(u32 variant=0;variant<8;++variant)
    {
        for(u32 i=0;i<128;++i){oam[i*4]=0x200;oam[i*4+1]=oam[i*4+2]=oam[i*4+3]=0;}
        for(u32 i=0;i<3;++i)
        {
            oam[i*4]=u16(0xC00|((i==1?5:2)&255)|(i!=1?0x1000:0));
            oam[i*4+1]=u16(0x4000|3+i*2);oam[i*4+2]=u16(0xF000|((2-i)<<10)|(i*2));
        }
        if(variant==1)oam[1]|=0x3000; // both non-affine flips
        if(variant==2||variant==3)
        {
            oam[0]|=variant==3?0x300:0x100;
            oam[3]=128;oam[7]=64;oam[11]=u16(-64);oam[15]=192;
        }
        if(variant==4){oam[0]=(oam[0]&0xFF00)|252;oam[1]=508;}
        if(variant==5)
        {
            // A high-index, low-priority transparent flag contributor must
            // participate even when it does not win the opaque colour pass.
            oam[12]=0x1C02;oam[13]=3;oam[14]=0xFC00|6;
        }
        const bool mixedWindow=variant>=6;
        engine.DispCnt=(1u<<16)|0x1020|(mixedWindow?0x8000u:0u);
        std::vector<u32> windowAtlas;
        if(mixedWindow)
        {
            // An ordinary/affine window shares horizontal mosaic flag latches
            // with retained capture colour sprites. Its own mosaic bit is
            // ignored; an opaque black palette entry still supplies support.
            oam[16]=0x3804|(variant==7?0x100:0);oam[17]=0x4006;oam[18]=0x200;
            const s16 matrix[]{160,64,-64,192};
            for(u32 c=0;c<4;++c)oam[3+c*4]=matrix[c];
            const auto layout=OBJSourceLayout::Decode(oam[16],oam[17],oam[18],engine.DispCnt);
            windowAtlas.resize(1024*512);
            for(u32 y=0;y<16;++y)for(u32 x=0;x<16;++x)
            {
                const u8 index=(x+y*3)%7&&((x^y)&3)?1:0;
                gpu.WriteVRAM_AOBJ<u8>(OBJSourceAddress(layout.Format,layout.Base,layout.Stride,x,y),index);
                windowAtlas[y*1024+x]=index?0xff000000u:0u;
            }
            engine.WinCnt[2]=0;engine.WinCnt[3]=16;
        }
        std::array<u16,512> savedOAM;std::copy_n(oam,512,savedOAM.begin());
        if(variant==2||variant==3)
        {
            engine.OBJMosaicSize[0]=3;engine.OBJMosaicLine=2;
            ScanoutOBJPrefetch sprites;sprites.Latch(engine,oam,4);
            if(!Check(sprites.Count && !sprites.Indices[0] && (sprites.Objects[0].Flags&36)==36,
                "affine mosaic missing from scanout prefetch"))return false;
        }
        std::vector<u8> guest(gpu.VRAM[0],gpu.VRAM[0]+0x20000);
        std::array<u32,192> latchLines{},widths{};
        frame((3u<<20)|(2u<<16),[&](u32 y){
            widths[y]=variant==0?0:y%16;latchLines[y]=y-y%3;
            engine.OBJMosaicSize[0]=widths[y];engine.OBJMosaicLine=y;
            renderer.DrawSprites(y);
            engine.OBJMosaicLine=latchLines[y];
        });
        void *top,*bottom;int cw,ch;
        if(!renderer.GetPresentationFramebuffers(&top,&bottom,cw,ch)||cw!=int(w)||ch!=int(h))return false;
        std::vector<u32> product;
        if(!renderer.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank2,cw,ch,product,nullptr,nullptr))return false;
        if(!Check(cw==int(w)&&ch==int(h),"recapture extent changed"))return false;
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> gl,flags,window;
        if(!OBJMosaicGLReference(scale,source,oam,latchLines,widths,gl,nullptr,mixedWindow?&flags:nullptr))return false;
        if(mixedWindow)
        {
            std::array<u32,192> zero{};
            if(!OBJMosaicGLReference(scale,source,oam,zero,zero,window,&windowAtlas))return false;
        }
#endif
        u32 colored=0,clipped=0;
        for(u32 y=0;y<h;++y)for(u32 x=0;x<w;++x)
        {
            const u32 pixel=y*w+x,actual=static_cast<const u32*>(top)[pixel];
            const u32 rgb=((actual>>18)&63)|(((actual>>10)&63)<<8)|(((actual>>2)&63)<<16);
            colored+=rgb!=0;
            const u32 captured=(product[pixel]>>2)&0x003F3F3Fu;
            if(!Check(rgb==captured,"display and high-resolution re-capture differ"))return false;
#ifdef OGLRENDERER_ENABLED
            u32 expected=gl[pixel]&0x003F3F3Fu;
            if(mixedWindow)
            {
                bool inside=window[pixel]!=0;
                if(widths[y/scale])
                {
                    u32 previousFlags=0;inside=false;
                    // Original GL compositor flag latch. The window bit moves
                    // with the colour latch, including transparent contributors.
                    for(int p=std::max(0,int(x/scale)-15);p<=int(x/scale);++p)
                    {
                        const u32 i=(y/scale*scale)*w+p*scale,cur=flags[i];
                        if(p%int(widths[y/scale]+1)==0||!(cur&0xff00)||!(previousFlags&0xff00)||(cur>>24)<(previousFlags>>24))
                        {previousFlags=cur;inside=window[i]!=0;}
                    }
                }
                if(!inside){clipped+=expected!=0;expected=0;}
            }
            if(rgb!=expected)
            {
                std::fprintf(stderr,"OBJ mosaic scale=%u case=%u xy=%u,%u VK=%08x GL=%08x\n",scale,variant,x,y,rgb,expected);
                return false;
            }
#endif
        }
        if(!Check(colored>10,"fixture did not draw mosaic sprites")||
            !Check(!std::memcmp(savedOAM.data(),oam,1024),"enhancement mutated OAM")||
            !Check(!std::memcmp(guest.data(),gpu.VRAM[0],guest.size()),"enhancement mutated guest VRAM"))return false;
#ifdef OGLRENDERER_ENABLED
        if(mixedWindow&&!Check(clipped>10,"combined window did not clip coloured mosaic pixels"))return false;
#endif
    }
    engine.OBJMosaicLine=20;engine.OBJMosaicSize[0]=3;
    ScanoutOBJPrefetch invalid;invalid.Latch(engine,oam,4);
    if(!Check(invalid.Count && invalid.Objects[0].Y==0,
        "out-of-range mosaic source must use the native first row"))return false;
    std::printf("OBJ mosaic %ux: 8 ordered capture scenes, widths 1..16, latched Y, flips, wrap, mixed windows and affine/double bounds passed\n",scale);
    return true;
}
}
int RunVulkanOBJMosaicTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="obj-mosaic";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,3u,4u})if(!Cases(context,scale))return 1;
    return NativeParity()?0:1;
}
