// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanScanoutProbe.h"
#include "CaptureCopyTracker.h"
#include "GPU3D_Vulkan.h"
#include "NDS.h"
#include "Savestate.h"
#include "VulkanTestScene.h"
#include "GPU_ColorOp.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
using namespace melonDS;
namespace
{
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Vulkan wide frame: %s\n",why);return ok;}
using SceneMode = RendererSettings::WholeScene2DScaleMode;
bool Case(u32 width,u32 height,u32 scale,bool vblank,bool repair=false,
          std::optional<SceneMode> nativeMode={})
{
    const auto previous=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration Saved;~Restore(){WideMelon::ApplyConfiguration(Saved);}} restore{previous};
    auto configuration=previous;configuration.Width=width;configuration.Height=height;
    configuration.Target=WideMelon::Top;configuration.ExpandNarrowBorders=repair;
    WideMelon::ApplyConfiguration(configuration);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=&gpu.GetRenderer();
    auto* window=dynamic_cast<VulkanWindowSource*>(renderer);
    if (!window) return false;
    RendererSettings settings{};settings.ScaleFactor=scale;
    if (nativeMode)
    {
        settings.VulkanHighResolutionCapture = false;
        settings.VulkanSceneMode = *nativeMode;
        settings.VulkanFinalNativeUpscale = settings.VulkanFinal3DResolve = true;
        settings.WholeScene2D.FinalUpscaleRender3DNative = true;
    }
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B})
    {engine->Enabled=true;engine->ForcedBlank=false;engine->DispCnt=1u<<16;engine->LayerEnable=0;}
    gpu.GPU2D_A.DispCnt|=8;gpu.GPU2D_A.LayerEnable=1;
    if(repair)
    {
        auto& engine=gpu.GPU2D_A;engine.DispCnt|=1u<<13;
        engine.Win0Coords[0]=1;engine.Win0Coords[1]=255;engine.Win0Coords[2]=0;engine.Win0Coords[3]=192;
        engine.Win0Active=1;engine.WinCnt[0]=0x3F;engine.WinCnt[2]=0x3E;
    }
    gpu.WritePalette<u16>(0,0x7C00);gpu.WritePalette<u16>(0x400,0x03E0);
    melonDS::Polygon triangle{};Vertex vertices[3]{};TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    const s32 position[3][2]{{8,8},{8,s32(height)-8},{s32(width)-8,8}};
    for(u32 i=0;i<3;++i)for(u32 axis=0;axis<2;++axis)
    {
        const u32 native=axis?192:256,extent=axis?height:width;
        vertices[i].FinalPosition[axis]=position[i][axis]*native/extent;
        vertices[i].HiresPosition[axis]=position[i][axis]*16*native/extent;
        vertices[i].NativeSourceValid=true;
        vertices[i].NativeSourcePosition[axis]=position[i][axis]*16-s32(extent-native)*8;
    }
    renderer->Start3DRendering();
    int rasterWidth=0,rasterHeight=0;
    std::vector<u32> rasterPixels;
    const u32 rasterScale = nativeMode ? 1 : scale;
    if (!Check(renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Expanded3D,rasterWidth,rasterHeight,rasterPixels,nullptr,nullptr) &&
               rasterWidth == s32(width*rasterScale) && rasterHeight == s32(height*rasterScale),
               "expanded 3D raster must use the selected producer resolution")) return false;
    std::vector<u8> memory;for(u32 bank=0;bank<4;++bank)memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+0x20000);
    for(u32 line=0;line<192;++line)
    {
        gpu.VCount=line;renderer->DrawSprites(line);renderer->DrawScanline(line);
    }
    // Consume the old 3D image before a following frame replaces it. Exercise
    // both normal VBlank and the VCOUNT-skipped Start3DRendering route.
    gpu.VCount=192;
    if(vblank)renderer->VBlank();else renderer->Start3DRendering();
    gpu.GPU3D.RenderNumPolygons=0;gpu.GPU3D.RenderClearAttr1=(31u<<16)|31u<<5;
    renderer->Start3DRendering();renderer->SwapBuffers();
    void *top,*bottom;int w,h;
    if(!Check(renderer->GetPresentationFramebuffers(&top,&bottom,w,h)&&w==s32(width*scale)&&h==s32(height*scale),
        "completed presentation does not expose expanded extent"))return false;
    u32 redMargin=0;
    for(u32 y=0;y<u32(h);++y)for(u32 x=0;x<u32(w);++x)
    {
        const bool outside=x<(width-256)*scale/2||x>=(width+256)*scale/2||
            y<(height-192)*scale/2||y>=(height+192)*scale/2;
        if(outside)
        {
            const u32 color=static_cast<const u32*>(top)[y*w+x];
            redMargin+=((color>>16)&255)>200&&(color&0xFFFF)==0;
            if(!Check(static_cast<const u32*>(bottom)[y*w+x]==0xFF000000u,"unselected LCD has widened scenery"))return false;
        }
    }
    if(!Check(redMargin>20,"visible frame's red margin was overwritten by next green raster"))return false;
    std::vector<Vulkan::WindowPixels> sources;
    if(!Check(window->GetWindowPixels(sources)&&sources.size()==2&&sources[0].Buffer.buffer&&
        !sources[0].CPU&&sources[0].Width==u32(w)&&sources[1].Width==256*scale&&sources[1].Height==192*scale&&
        sources[1].RowStride==u32(w)&&sources[1].FirstPixel==u32(w*h)+(height-192)*scale/2*w+(width-256)*scale/2,
        "window output loses GPU residency or cropped LCD row pitch"))return false;
    if(scale==1)
    {
        void *nativeTop,*nativeBottom;if(!renderer->GetFramebuffers(&nativeTop,&nativeBottom))return false;
        u32 repaired=0;
        for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x)
        {
            const u32 actual=static_cast<const u32*>(top)[(y+(height-192)/2)*w+x+(width-256)/2];
            if(repair&&(x<2||x>=254))
            {
                repaired+=actual!=static_cast<const u32*>(nativeTop)[y*256+x];
                // Native RGB555 blue 31 becomes RGB6 62, then RGB8 251.
                if(x==0||x==255)if(!Check(static_cast<const u32*>(nativeTop)[y*256+x]==0xFF0000FBu,
                    "presentation repair changes masked native framebuffer"))
                {std::fprintf(stderr,"masked native %u,%u=%08x\n",x,y,static_cast<const u32*>(nativeTop)[y*256+x]);return false;}
                continue;
            }
            if(!Check(static_cast<const u32*>(top)[(y+(height-192)/2)*w+x+(width-256)/2]==static_cast<const u32*>(nativeTop)[y*256+x]&&
                static_cast<const u32*>(bottom)[(y+(height-192)/2)*w+x+(width-256)/2]==static_cast<const u32*>(nativeBottom)[y*256+x],
                "expanded presentation changes native center bytes"))return false;
        }
        if(repair&&!Check(repaired>20,"narrow-border integration fixture did not retain real fringe pixels"))return false;
    }
    for(u32 bank=0;bank<4;++bank)if(!Check(!std::memcmp(memory.data()+bank*0x20000,gpu.VRAM[bank],0x20000),"wide presentation changes guest VRAM"))return false;
    renderer->Reset();sources.clear();
    const bool resetFrame=window->GetWindowPixels(sources);
    if(!Check(!resetFrame,"reset republishes stale wide frame"))return false;
    std::printf("Wide frame %ux%u %ux vblank=%u: old raster retained, GPU views/crop/VRAM/reset passed\n",width,height,scale,vblank);
    return true;
}

bool RestoredScanout()
{
    const auto previous = WideMelon::CurrentConfiguration();
    struct Restore { WideMelon::Configuration Saved; ~Restore() { WideMelon::ApplyConfiguration(Saved); } } restore{previous};
    WideMelon::ApplyConfiguration({342, 192, WideMelon::Top});
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* vulkan = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!vulkan) return false;
    auto& renderer = *vulkan;
    RendererSettings settings{};
    settings.ScaleFactor = 2;
    renderer.SetRenderSettings(settings);
    gpu.GPU3D.SetEnabled(true, true);
    gpu.ScreensEnabled = gpu.ScreenSwap = gpu.GPU2D_A.Enabled = true;
    auto& engine = gpu.GPU2D_A;
    engine.ForcedBlank = false;
    engine.DispCnt = (1u << 16) | 0x108;
    engine.LayerEnable = 1;
    gpu.WritePalette<u16>(0, 0x03E0);
    const auto draw = [&](u32 begin, u32 end)
    {
        for (u32 y = begin; y < end; ++y)
        {
            gpu.VCount = y;
            renderer.DrawScanline(y);
        }
    };
    const auto finish = [&]() -> const u32*
    {
        gpu.VCount = 192;
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top, *bottom;
        int width, height;
        if (!renderer.GetPresentationFramebuffers(&top, &bottom, width, height) ||
            width != 684 || height != 384) return nullptr;
        return static_cast<const u32*>(top);
    };

    // Populate both slots. The second frame is an uninterrupted reference
    // with a green 2D band followed by live red 3D across the full width.
    gpu.GPU3D.RenderClearAttr1 = 0x001F03E0;
    renderer.Start3DRendering();
    draw(0, 192);
    if (!finish()) return false;
    gpu.GPU3D.RenderClearAttr1 = 0x001F001F;
    gpu.GPU3D.RenderFrameIdentical = false;
    renderer.Start3DRendering();
    const auto drawBand = [&]()
    {
        engine.LayerEnable = 0;
        draw(0, 32);
        engine.LayerEnable = 1;
    };
    drawBand();
    draw(32, 192);
    const auto* reference = finish();
    if (!Check(reference && (reference[342] & 0xFF00) > 0xE000 &&
               (reference[64 * 684] & 0xFF0000) > 0xE00000, "missing reference band or 3D margin")) return false;
    const std::vector<u32> expected(reference, reference + 684 * 384);
    gpu.VCount = 262;
    for (u32 split : {0u, 96u, 191u})
    {
        if (split)
        {
            drawBand();
            draw(32, split);
        }
        Savestate saved;
        gpu.DoSavestate(&saved);
        saved.Finish();
        if (saved.Error) return false;
        // Draw a different layer on the abandoned timeline.
        engine.LayerEnable = 0;
        draw(split, std::min(split + 6, 192u));
        Savestate loaded(saved.Buffer(), saved.Length(), false);
        gpu.DoSavestate(&loaded);
        if (!Check(!loaded.Error && renderer.HasPresentableFrame(), "load lost the completed LCD")) return false;
        if (!split) drawBand();
        draw(std::max(split, 32u), 192);
        const u32* top = finish();
        if (!Check(top != nullptr, "load lost expanded dimensions")) return false;
        const auto mismatch = std::mismatch(expected.begin(), expected.end(), top);
        if (mismatch.first == expected.end()) continue;
        const u32 i = mismatch.first - expected.begin();
        std::fprintf(stderr, "Wide load after %u rows at (%u,%u): got %08x, expected %08x\n",
                     split, i % 684, i / 684, top[i], expected[i]);
        return false;
    }
    return true;
}

bool BeforeFirstRaster()
{
    const auto previous=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration Saved;~Restore(){WideMelon::ApplyConfiguration(Saved);}} restore{previous};
    auto config=previous;config.Width=342;config.Height=192;config.Target=WideMelon::Both;
    WideMelon::ApplyConfiguration(config);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());if(!renderer)return false;
    RendererSettings settings{};settings.ScaleFactor=1;renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B})
    {engine->Enabled=true;engine->ForcedBlank=false;engine->DispCnt=1u<<16;engine->LayerEnable=0;}
    gpu.WritePalette<u16>(0,0x001F);gpu.WritePalette<u16>(0x400,0x03E0);
    for(u32 line=0;line<192;++line){gpu.VCount=line;renderer->DrawScanline(line);}
    renderer->VBlank();renderer->SwapBuffers();
    void *top,*bottom,*nativeTop,*nativeBottom;int width,height;
    if(!Check(renderer->GetPresentationFramebuffers(&top,&bottom,width,height)&&width==342&&height==192&&
        renderer->GetFramebuffers(&nativeTop,&nativeBottom),"2D-only initial frame does not publish a widened canvas"))return false;
    for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192;++y)for(u32 x=0;x<342;++x)
    {
        const u32 expected=x>=43&&x<299?static_cast<const u32*>(screen?nativeBottom:nativeTop)[y*256+x-43]:0xFF000000u;
        if(!Check(static_cast<const u32*>(screen?bottom:top)[y*342+x]==expected,
            "initial 2D scene is stretched or samples absent 3D"))return false;
    }
    std::puts("Wide frame before first raster: completed 2D centers exact, margins black, no stretched fallback");
    return true;
}

bool CapturedBitmap(u32 width,u32 height,u32 scale,bool direct,bool objects=false,bool vramDisplaySource=false,
                    bool finalPostprocess=false,bool native3D=false)
{
    const auto previous=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration Saved;~Restore(){WideMelon::ApplyConfiguration(Saved);}} restore{previous};
    auto config=previous;config.Width=width;config.Height=height;config.Target=WideMelon::Both;config.ExpandNarrowBorders=false;
    WideMelon::ApplyConfiguration(config);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=&gpu.GetRenderer();
    auto* window=dynamic_cast<VulkanWindowSource*>(renderer);
    if (!window) return false;
    RendererSettings settings{};settings.ScaleFactor=scale;
    settings.VulkanHighResolutionCapture=true;
    settings.VulkanFinalNativeUpscale=finalPostprocess;
    settings.VulkanFinal3DResolve=finalPostprocess;
    settings.WholeScene2D.FinalUpscaleRender3DNative=native3D;
    renderer->SetRenderSettings(settings);
    const u32 bank=objects?3:2;
    gpu.ScreensEnabled=gpu.ScreenSwap=true;gpu.MapVRAM_CD(bank,0x80);
    for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B})
    {engine->Enabled=true;engine->ForcedBlank=false;engine->DispCnt=1u<<16;engine->LayerEnable=0;}
    gpu.GPU2D_A.DispCnt|=8;gpu.GPU2D_A.LayerEnable=1;
    if(vramDisplaySource)
    {
        gpu.MapVRAM_CD(3,0x80);
        gpu.GPU2D_A.DispCnt=(2u<<16)|(3u<<18)|8;
    }
    melonDS::Polygon triangle{};Vertex vertices[3]{};TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    gpu.GPU3D.RenderClearAttr1=(31u<<16)|(31u<<10);
    const s32 xy[3][2]{{8,8},{8,s32(height)-8},{s32(width)-8,8}};
    for(u32 i=0;i<3;++i)for(u32 axis=0;axis<2;++axis)
    {
        const s32 extent=axis?height:width,native=axis?192:256;
        vertices[i].FinalPosition[axis]=xy[i][axis]*native/extent;
        vertices[i].HiresPosition[axis]=xy[i][axis]*16*native/extent;
        vertices[i].NativeSourceValid=true;vertices[i].NativeSourcePosition[axis]=xy[i][axis]*16-(extent-native)*8;
    }
    renderer->Start3DRendering();std::vector<u16> expected;
    if(direct||vramDisplaySource){const auto* native=VulkanScanoutProbe::Raster(static_cast<VulkanScanoutRenderer&>(*renderer)).ReadNativeRaster();if(!native)return false;
        for(u32 i=0;i<256*192;++i)expected.push_back(PackCaptureColor(native[i]));}
    int ew,eh;std::vector<u32> expanded;
    if(!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Expanded3D,ew,eh,expanded,nullptr,nullptr))return false;
    // Native LCD sampling does not reduce the separate capture raster.
    const u32 sourceScale = scale;
    if (!Check(ew == s32(width*sourceScale) && eh == s32(height*sourceScale),
               "captured expanded 3D has the wrong source dimensions")) return false;
    gpu.CaptureCnt=(1u<<31)|(3u<<20)|(bank<<16)|(direct?1u<<24:0);
    gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
    for(u32 line=0;line<192;++line){gpu.VCount=line;renderer->DrawSprites(line);renderer->DrawScanline(line);}
    gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
    renderer->SyncVRAMCapture(bank,0,3,true,false);
    if(!expected.empty()&&!Check(!std::memcmp(expected.data(),gpu.VRAM[bank],expected.size()*2),"auxiliary capture changes native RGB555 guest pixels"))return false;
    std::vector<u8> guest;for(u32 b=0;b<4;++b)guest.insert(guest.end(),gpu.VRAM[b],gpu.VRAM[b]+0x20000);
    // Consume an identity bitmap after its source 3D image has been overwritten.
    gpu.MapVRAM_CD(bank,0x84);gpu.GPU2D_A.DispCnt=1u<<16;gpu.GPU2D_A.LayerEnable=0;
    auto& engine=gpu.GPU2D_B;engine.DispCnt=(1u<<16)|5u|(1u<<10);engine.LayerEnable=4;engine.BGCnt[2]=0x4084;
    engine.BGRotA[0]=engine.BGRotD[0]=256;engine.BGRotB[0]=engine.BGRotC[0]=0;
    if(objects)
    {
        engine.DispCnt=(1u<<16)|(1u<<12)|0x20;engine.LayerEnable=16;engine.OBJEnable=true;
        auto* oam=reinterpret_cast<u16*>(gpu.OAM+0x400);
        for(u32 i=0;i<128;++i)oam[i*4]=0x200;
        for(u32 y=0;y<3;++y)for(u32 x=0;x<4;++x)
        {
            const u32 i=y*4+x;oam[i*4]=0xC00|y*64;oam[i*4+1]=0xC000|x*64;oam[i*4+2]=0xF000|y*256+x*8;
        }
    }
    gpu.GPU3D.RenderNumPolygons=0;gpu.GPU3D.RenderClearAttr1=(31u<<16)|(31u<<5);renderer->Start3DRendering();
    for(bool invalidated:{false,true})
    {
        if(invalidated)renderer->NotifyVRAMWrite(bank,0,2,true);
        else renderer->NotifyVRAMWrite(bank,0x18000,2,true); // tail does not own capture pixels
        gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 line=0;line<192;++line)
        {
            gpu.VCount=line;engine.BGXRefInternal[0]=0;engine.BGYRefInternal[0]=line*256;
            renderer->DrawSprites(line);renderer->DrawScanline(line);
        }
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
        void *top,*bottom;int w,h;
        const u32 outputScale=scale;
        if(!renderer->GetPresentationFramebuffers(&top,&bottom,w,h)||w!=s32(width*outputScale)||h!=s32(height*outputScale))
        {std::fprintf(stderr,"Captured bitmap output extent %dx%d expected %ux%u scale=%u direct=%u invalidated=%u\n",w,h,width*outputScale,height*outputScale,scale,direct,invalidated);return false;}
        std::vector<Vulkan::WindowPixels> sources;
        if(!Check(window->GetWindowPixels(sources)&&sources.size()==2,
            "captured scene has no complete window source pair"))return false;
        for(u32 screen=0;screen<2;++screen)
            if(!Check(sources[screen].Buffer.buffer&&!sources[screen].CPU&&
                sources[screen].Width==u32(w)&&sources[screen].Height==u32(h)&&
                sources[screen].RowStride==u32(w)&&sources[screen].FirstPixel==screen*u32(w*h),
                "captured scene window path falls back to CPU or exposes a stale extent"))return false;
        for(u32 y=0;y<u32(h);++y)for(u32 x=0;x<u32(w);++x)
        {
            const bool margin=x<(width-256)*outputScale/2||x>=(width+256)*outputScale/2||y<(height-192)*outputScale/2||y>=(height+192)*outputScale/2;
            if(!margin)continue;
            const u32 value=static_cast<const u32*>(bottom)[y*w+x];
            const u32 rgb=(value&0xFF00FF00u)|((value&255u)<<16)|((value>>16)&255u);
            const u32 sourceX = (2*x+1)*sourceScale/(2*outputScale);
            const u32 sourceY = (2*y+1)*sourceScale/(2*outputScale);
            const u32 reference=invalidated?0xFF000000u:expanded[sourceY*ew+sourceX];
            if(!Check((rgb&0xFFFCFCFCu)==(reference&0xFFFCFCFCu),"capture-backed bitmap loses old margins or retains invalidated pixels"))
            {std::fprintf(stderr,"bitmap view=%ux%u scale=%u direct=%u invalidated=%u xy=%u,%u got=%08x expected=%08x\n",width,height,scale,direct,invalidated,x,y,rgb,reference);return false;}
        }
        if(outputScale==1)
        {
            void *nativeTop,*nativeBottom;if(!renderer->GetFramebuffers(&nativeTop,&nativeBottom))return false;
            for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x)
                if(!Check(static_cast<const u32*>(bottom)[(y+(height-192)/2)*w+x+(width-256)/2]==
                    static_cast<const u32*>(nativeBottom)[y*256+x],"wide capture changes native display center"))return false;
        }
        for(u32 bank=0;bank<4;++bank)if(!Check(!std::memcmp(guest.data()+bank*0x20000,gpu.VRAM[bank],0x20000),"captured-margin consumer writes guest VRAM"))return false;
    }
    std::printf("Wide %s capture %ux%u %ux direct=%u: old raster retained, native/guest exact, tail/write invalidation passed\n",objects?"OBJ":"bitmap",width,height,scale,direct);
    return true;
}

bool TextCoverFrame(u32 width,u32 height,u32 scale,bool smallSource=false)
{
    const auto previous=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration Saved;~Restore(){WideMelon::ApplyConfiguration(Saved);}} restore{previous};
    auto config=previous;config.Width=width;config.Height=height;config.Target=WideMelon::Top;
    config.ExpandNarrowBorders=false;config.ExtendWindows=true;WideMelon::ApplyConfiguration(config);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());if(!renderer)return false;
    RendererSettings settings{};settings.ScaleFactor=scale;
    if(scale==2){settings.VulkanFinalNativeUpscale=true;settings.VulkanFinal3DResolve=true;}
    renderer->SetRenderSettings(settings);gpu.ScreensEnabled=gpu.ScreenSwap=true;
    if(smallSource)gpu.MapVRAM_E(4,0x81);else gpu.MapVRAM_AB(0,0x81);
    for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B})
    {engine->Enabled=true;engine->ForcedBlank=false;engine->DispCnt=1u<<16;engine->LayerEnable=0;}
    auto& engine=gpu.GPU2D_A;engine.DispCnt|=8;engine.LayerEnable=3;
    engine.BGCnt[0]=1;engine.BGCnt[1]=4;
    gpu.GPU3D.RenderNumPolygons=0;gpu.GPU3D.RenderClearAttr1=(31u<<16)|31u;
    gpu.GPU3D.RenderClearAttr2=0x7FFF;renderer->Start3DRendering();
    for(u32 scenario=0;scenario<10;++scenario)
    {
        engine.LayerEnable=scenario>=8?19:3;engine.OBJEnable=scenario>=8;
        auto* oam=reinterpret_cast<u16*>(gpu.OAM);
        for(u32 i=0;i<128;++i)oam[i*4]=0x200;
        if(scenario>=8){oam[0]=scenario==9?32:50;oam[1]=scenario==9?0:100;}
        gpu.WritePalette<u16>(2,0x7C00);gpu.WritePalette<u16>(4,0x001F);
        for(u32 row=0;row<32;++row)gpu.WriteVRAM_ABG<u16>(row*64,scenario==1?1:0);
        for(u32 offset=0;offset<64;offset+=4)gpu.WriteVRAM_ABG<u32>(0x4000+offset,offset<32?0x11111111:0);
        if(scenario==4)gpu.WriteVRAM_ABG<u8>(0x4000,0x12);
        gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            if(scenario==2&&(y==100||y==101))gpu.WritePalette<u16>(2,y==100?0x001F:0x7C00);
            if(scenario==3&&(y==100||y==101))gpu.WriteVRAM_ABG<u16>((100/8)*64,y==100?1:0);
            if((scenario==6&&(y==100||y==101))||(scenario==7&&y==100))
            {
                if(smallSource)gpu.MapVRAM_E(4,0x80);else gpu.MapVRAM_AB(0,0x80);
                if(scenario==6)gpu.WriteVRAM_LCDC<u16>((smallSource?0x06880000:0x06800000)+(100/8)*64,y==100?1:0);
                if(smallSource)gpu.MapVRAM_E(4,0x81);else gpu.MapVRAM_AB(0,0x81);
            }
            engine.BGCnt[1]=4|((scenario==5&&y==100)?2:0);
            renderer->DrawScanline(y);
        }
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
        void *top,*bottom,*nativeTop,*nativeBottom;int w,h;
        if(!renderer->GetPresentationFramebuffers(&top,&bottom,w,h)||!renderer->GetFramebuffers(&nativeTop,&nativeBottom))return false;
        if(!Check(w==s32(width*scale)&&h==s32(height*scale),"text cover changes output extent"))return false;
        for(u32 y=0;y<u32(h);++y)for(u32 x=0;x<u32(w);++x)
        {
            const s32 nx=s32(x/scale)-s32((width-256)/2),ny=s32(y/scale)-s32((height-192)/2);
            const bool outsideX=nx<0||nx>=256,outsideY=ny<0||ny>=192;
            if(!outsideX&&!outsideY)continue;
            u32 expected=0xFF0000F8u;
            // A missing cover keeps GL's ordinary red live-3D policy. At a
            // rectangular corner, differing horizontal/vertical policies have
            // no joint proof and remain black.
            if(scenario==1)
            {
                expected=(!outsideX&&nx>=8)?0xFF0000F8u:0xFFFC0000u;
                if(outsideX&&outsideY&&nx>=256)expected=0xFF000000u;
            }
            if(scenario>=2&&scenario<=4)expected=0xFFFC0000u;
            if(scenario==5&&ny==100)expected=0xFFFC0000u;
            if(scenario==6||scenario==7)expected=0xFFFC0000u;
            if(scenario==9&&nx<0&&!outsideY&&ny>=32&&ny<40)expected=0xFFFC0000u;
            if(!Check(static_cast<const u32*>(top)[y*w+x]==expected,"opaque text cover differs from proved GL perimeter behavior"))
            {std::fprintf(stderr,"cover %ux%u scale=%u scenario=%u xy=%u,%u got=%08x expected=%08x\n",width,height,scale,scenario,x,y,static_cast<const u32*>(top)[y*w+x],expected);return false;}
        }
        for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x)
        {
            u32 expected=0x000000F8u;
            if((scenario==1&&x<8)||((scenario==3||scenario==6)&&y==100&&x<8)||(scenario==5&&y==100))expected=0x00FC0000u;
            if((scenario==2&&y==100)||(scenario==4&&!(x&7)&&!(y&7)))expected=0x00F80000u;
            if(!Check((static_cast<const u32*>(nativeTop)[y*256+x]&0x00FCFCFCu)==expected,"text-cover proof changes native layer pixels"))return false;
        }
        std::vector<Vulkan::WindowPixels> sources;
        if(!Check(renderer->GetWindowPixels(sources)&&sources[0].Buffer.buffer&&!sources[0].CPU,
            "text covers lose GPU-resident window presentation"))return false;
    }
    std::printf("Wide text cover %ux%u %ux: uniform/hole/priority policies, palette/VRAM instability, native pixels and GPU window passed\n",width,height,scale);
    return true;
}

bool CopiedFrame(u32 width,u32 height,u32 scale,u32 destinations=1u<<2,bool testText=false)
{
    const auto previous=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration Saved;~Restore(){WideMelon::ApplyConfiguration(Saved);}} restore{previous};
    auto config=previous;config.Width=width;config.Height=height;config.Target=WideMelon::Bottom;
    config.ExpandNarrowBorders=false;WideMelon::ApplyConfiguration(config);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=&gpu.GetRenderer();
    auto* window=dynamic_cast<VulkanWindowSource*>(renderer);
    if (!window) return false;
    RendererSettings settings{};settings.ScaleFactor=scale;
    settings.VulkanHighResolutionCapture=true;renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;gpu.MapVRAM_CD(2,0x80);
    for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B})
    {engine->Enabled=true;engine->ForcedBlank=false;engine->DispCnt=1u<<16;engine->LayerEnable=0;}
    auto& consumer=gpu.GPU2D_B;consumer.DispCnt=(1u<<16)|5u;consumer.LayerEnable=4;
    consumer.BGCnt[2]=0x4084;consumer.BGRotA[0]=256;
    consumer.BGRotB[0]=consumer.BGRotC[0]=consumer.BGRotD[0]=0;
    melonDS::Polygon triangle{};Vertex vertices[3]{};TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    gpu.GPU3D.RenderClearAttr1=(31u<<16)|(31u<<10);gpu.GPU3D.RenderClearAttr2=0x7FFF;
    const s32 xy[3][2]{{8,8},{8,s32(height)-8},{s32(width)-8,8}};
    for(u32 i=0;i<3;++i)for(u32 axis=0;axis<2;++axis)
    {
        const s32 extent=axis?height:width,native=axis?192:256;
        vertices[i].FinalPosition[axis]=xy[i][axis]*native/extent;
        vertices[i].HiresPosition[axis]=xy[i][axis]*16*native/extent;
        vertices[i].NativeSourceValid=true;vertices[i].NativeSourcePosition[axis]=xy[i][axis]*16-(extent-native)*8;
    }
    renderer->Start3DRendering();int ew,eh;std::vector<u32> expanded;
    if(!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Expanded3D,ew,eh,expanded,nullptr,nullptr))return false;
    const auto frame=[&](u32 control)
    {
        gpu.CaptureCnt=control;gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y){gpu.VCount=y;renderer->DrawScanline(y);}
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
    };
    const u32 capture=(1u<<31)|(3u<<20)|(2u<<16)|(1u<<24);
    frame(capture);
    CaptureCopyTracker tracker;
    constexpr u32 base=0x06840000, destination=0x02018000, bytes=CaptureCopyTracker::ImageBytes;
    const auto copy=gpu.ObserveCaptureCopy(tracker,base,destination,bytes);
    if(!Check(copy && copy->Bank==2 && copy->RAMOffset==0x18000 && copy->Data==nds->MainRAM+0x18000,
              "complete capture must resolve to the original bank and RAM destination"))return false;
    if(!Check(!gpu.ObserveCaptureCopy(tracker,base+2,destination,bytes) &&
              !gpu.ObserveCaptureCopy(tracker,base,destination,bytes-2) &&
              !gpu.ObserveCaptureCopy(tracker,base,destination+1,bytes) &&
              !gpu.ObserveCaptureCopy(tracker,0x06880000,destination,bytes),
              "partial, misaligned and out-of-range transfers are not full captures"))return false;
    // The fixture copies backing storage directly. Resolve pending native
    // capture just as the DMA bus would before reading the source bank.
    renderer->SyncVRAMCapture(2,0,3,true,false);
    constexpr u32 ram=0x18000;
    std::memcpy(nds->MainRAM+ram,gpu.VRAM[2],CaptureCopyTracker::ImageBytes);
    const std::vector<u8> original(nds->MainRAM+ram,nds->MainRAM+ram+CaptureCopyTracker::ImageBytes);
    renderer->NotifyDMA9Copy(0x06840000,0x02000000+ram,CaptureCopyTracker::ImageBytes);
    // Reuse the physical capture bank enough times to recycle ordinary slots.
    // A retained RAM copy must continue to own its original red GPU product.
    gpu.GPU3D.RenderNumPolygons=0;gpu.GPU3D.RenderClearAttr1=(31u<<16)|(31u<<5);renderer->Start3DRendering();
    for(u32 i=0;i<16;++i)frame(capture);
    renderer->SyncVRAMCapture(2,0,3,true,false);
    gpu.MapVRAM_CD(2,(destinations&(1u<<2))?0x84:0x80);
    if(destinations&(1u<<7))gpu.MapVRAM_H(7,0x81);
    testText &= destinations==(1u<<2);
    for(u32 failure=0;failure<(testText ? 10u : 7u);++failure)
    {
        if (failure==7)
        {
            // DMA rewrites the first row on every scanline. The companion's
            // map and 4bpp tiles live elsewhere in the same mapped memory.
            consumer.LayerEnable|=1u;
            consumer.BGCnt[0]=0x118;
            for (u32 address=0x18000;address<0x20000;address+=4) gpu.WriteVRAM_BBG<u32>(address,0);
        }
        std::vector<u8> guest;for(u32 b=0;b<4;++b)guest.insert(guest.end(),gpu.VRAM[b],gpu.VRAM[b]+0x20000);
        const std::vector<u8> small(gpu.VRAM[7],gpu.VRAM[7]+0x8000);
        if(failure==5)nds->MainRAM[ram+100*512]^=1; // CPU RAM edits have no tracker write barrier.
        gpu.CaptureCnt=0;gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y)
        {
            gpu.VCount=y;consumer.BGXRefInternal[0]=0;consumer.BGYRefInternal[0]=scale==2?64:0;
            const auto* row=nds->MainRAM+ram+y*512;
            for(u32 x=0;x<512;x+=4){u32 value;std::memcpy(&value,row+x,4);gpu.WriteVRAM_BBG<u32>(x,value);}
            if(!(failure==2&&y==100))renderer->NotifyDMA9Copy(0x02000000+ram+y*512,0x06200000,512);
            if(failure==1&&y==100)gpu.WriteVRAM_BBG<u16>(0,gpu.ReadVRAM_BBG<u16>(0)^1);
            if(failure==3&&y==100)consumer.BGCnt[2]^=1;
            if(failure==4&&y==100)renderer->NotifyCaptureBankMapping(2,0x84);
            if(failure==8&&y==100)gpu.WritePalette<u16>(0x402,0x03e0);
            if(failure==9&&y==100)
            {
                gpu.WriteVRAM_BBG<u16>(0x800,gpu.ReadVRAM_BBG<u16>(0x800)^1);
                guest[2*0x20000+0x800]^=1;
            }
            renderer->DrawScanline(y);
        }
        consumer.BGCnt[2]=0x4084;
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
        if(failure==5)nds->MainRAM[ram+100*512]^=1;
        void *top,*bottom,*nativeTop,*nativeBottom;int w,h;
        if(!renderer->GetPresentationFramebuffers(&top,&bottom,w,h))return false;
        const u32 outputScale=w/width;
        if(!Check(w==s32(width*scale)&&h==s32(height*scale),"copied frame loses its enhanced output scale"))return false;
        if(!renderer->GetFramebuffers(&nativeTop,&nativeBottom))return false;
        for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x)
        {
            u16 guestColor;std::memcpy(&guestColor,original.data()+(y*256+x)*2,2);
            if((failure==1||failure==5)&&y==100&&x==0)guestColor^=1;
            const u32 expected=((guestColor&31u)<<19)|(((guestColor>>5)&31u)<<11)|(((guestColor>>10)&31u)<<3);
            const u32 value=static_cast<const u32*>(nativeBottom)[y*256+x];
            if(!Check((value&0x00FCFCFCu)==expected,"RAM stream changes native bitmap samples"))return false;
        }
        for(u32 y=0;y<u32(h);++y)for(u32 x=0;x<u32(w);++x)
        {
            const s32 nx=s32(x)-s32((width-256)*outputScale/2),ny=s32(y)-s32((height-192)*outputScale/2);
            const bool center=nx>=0&&ny>=0&&nx<s32(256*outputScale)&&ny<s32(192*outputScale);
            const u32 value=static_cast<const u32*>(bottom)[y*w+x];
            if(!center)
            {
                const u32 old=expanded[y*w+x],reference=(failure&&failure!=6&&failure!=7)?0xFF000000u:
                    (old&0xFF00FF00u)|((old&255u)<<16)|((old>>16)&255u);
                if(!Check((value&0xFFFCFCFCu)==(reference&0xFFFCFCFCu),"copied frame loses retained margins or publishes an unproved row"))
                {
                    std::fprintf(stderr,"copied frame scale=%u target=%x text=%u case=%u %u,%u expected=%08x got=%08x\n",
                                 scale,destinations,testText,failure,x,y,reference,value);
                    return false;
                }
            }
            if(center&&outputScale==1&&!Check(value==static_cast<const u32*>(nativeBottom)[ny*256+nx],"copied margins change native center"))return false;
        }
        std::vector<Vulkan::WindowPixels> sources;
        if(!Check(window->GetWindowPixels(sources)&&sources.size()==2&&sources[1].Buffer.buffer&&!sources[1].CPU,
            "copied frame window source is not GPU resident"))return false;
        for(u32 b=0;b<4;++b)
        {
            const u32 offset=b==2&&(destinations&(1u<<2))?512:0;
            if(!Check(!std::memcmp(guest.data()+b*0x20000+offset,gpu.VRAM[b]+offset,0x20000-offset),
                "RAM-copy presentation writes unrelated guest VRAM"))return false;
        }
        const u32 smallOffset=(destinations&(1u<<7))?512:0;
        if(!Check(!std::memcmp(small.data()+smallOffset,gpu.VRAM[7]+smallOffset,0x8000-smallOffset),
            "RAM-copy presentation changes unrelated small-bank bytes"))return false;
    }
    std::printf("Wide RAM-copy frame %ux%u %ux: original GPU product survives 16 recaptures; byte/link/state/mapping failures reject margins\n",width,height,scale);
    return true;
}

bool FeedbackFrame(u32 width,u32 height,u32 scale,bool self,bool blend,bool restart=false,bool dark=true)
{
    const auto previous=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration Saved;~Restore(){WideMelon::ApplyConfiguration(Saved);}} restore{previous};
    auto config=previous;config.Width=width;config.Height=height;config.Target=WideMelon::Top;
    config.ExpandNarrowBorders=false;WideMelon::ApplyConfiguration(config);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());if(!renderer)return false;
    RendererSettings settings{};settings.ScaleFactor=scale;
    settings.VulkanHighResolutionCapture=scale>1;
    if(restart&&scale==2){settings.VulkanFinalNativeUpscale=true;settings.VulkanFinal3DResolve=true;}
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;gpu.MapVRAM_CD(2,0x80);gpu.MapVRAM_CD(3,0x80);
    for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B})
    {engine->Enabled=true;engine->ForcedBlank=false;engine->DispCnt=1u<<16;engine->LayerEnable=0;}
    auto& engine=gpu.GPU2D_A;engine.DispCnt=(1u<<16)|(2u<<18);
    const auto frame=[&](u32 control)
    {
        gpu.CaptureCnt=control;gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y){gpu.VCount=y;renderer->DrawScanline(y);}
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
        if (control) renderer->SyncVRAMCapture((control>>16)&3,0,3,true,false);
    };
    gpu.GPU3D.RenderNumPolygons=0;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    gpu.GPU3D.RenderClearAttr1=(31u<<16)|31u;renderer->Start3DRendering();
    const auto* raster=VulkanScanoutProbe::Raster(*renderer).ReadNativeRaster();if(!raster)return false;
    const u32 oldColor=raster[0];const u16 oldGuest=PackCaptureColor(oldColor);
    if(restart)std::fill_n(reinterpret_cast<u16*>(gpu.VRAM[2]),256*192,oldGuest);
    else frame((1u<<31)|(3u<<20)|(2u<<16)|(1u<<24));
    gpu.GPU3D.RenderClearAttr1=(31u<<16)|(31u<<5);renderer->Start3DRendering();
    raster=VulkanScanoutProbe::Raster(*renderer).ReadNativeRaster();if(!raster)return false;const u16 a=PackCaptureColor(raster[0]);
    const u32 bank=self?2:3;u16 expected=blend?BlendCaptureColor(a,oldGuest,7,9):oldGuest;
    if(restart)
    {
        engine.DispCnt|=8;engine.LayerEnable=1;
        engine.BlendCnt=(3u<<6)|1u|(1u<<5);engine.EVY=dark?16:15;
        const u32 control=(1u<<31)|(3u<<20)|(bank<<16)|(2u<<29)|7u|(9u<<8);
        frame(control);
        if(dark)for(u32 i=0;i<256*192;++i)
            if(!Check(reinterpret_cast<const u16*>(gpu.VRAM[bank])[i]==BlendCaptureColor(0x8000,oldGuest,7,9),
                "auxiliary dark restart modifies ordinary guest feedback"))return false;
        const u16 priorGuest=reinterpret_cast<const u16*>(gpu.VRAM[bank])[0];
        expected=BlendCaptureColor(a,priorGuest,7,9);engine.BlendCnt=0;engine.EVY=0;
    }
    const u32 nativeColor=restart?(dark?UnpackCaptureColor(BlendCaptureColor(a,0x8000,7,9)):0):blend?UnpackCaptureColor(expected):oldColor;
    const u32 marginColor=0xFF000000u|((nativeColor&63u)<<18)|(((nativeColor>>8)&63u)<<10)|(((nativeColor>>16)&63u)<<2);
    if(!blend){engine.ForcedBlank=true;gpu.GPU3D.AbortFrame=true;}
    std::vector<u8> before;for(u32 b=0;b<4;++b)before.insert(before.end(),gpu.VRAM[b],gpu.VRAM[b]+0x20000);
    frame((1u<<31)|(3u<<20)|(bank<<16)|(restart?0:1u<<24)|((blend?2u:1u)<<29)|7u|(9u<<8));
    for(u32 i=0;i<256*192;++i)
        if(!Check(reinterpret_cast<const u16*>(gpu.VRAM[bank])[i]==expected,"wide feedback changes native RGB555 capture"))return false;
    for(u32 b=0;b<4;++b)
    {
        const u32 offset=b==bank?0x18000:0;
        if(!Check(!std::memcmp(before.data()+b*0x20000+offset,gpu.VRAM[b]+offset,0x20000-offset),
            "feedback capture writes outside its native destination"))return false;
    }
    engine.ForcedBlank=false;gpu.GPU3D.AbortFrame=false;engine.DispCnt=(2u<<16)|(bank<<18);
    std::vector<u8> guest;for(u32 b=0;b<4;++b)guest.insert(guest.end(),gpu.VRAM[b],gpu.VRAM[b]+0x20000);
    frame(0);void *top,*bottom,*nativeTop,*nativeBottom;int w,h;
    if(!renderer->GetPresentationFramebuffers(&top,&bottom,w,h)||w!=s32(width*scale)||h!=s32(height*scale))return false;
    if(!renderer->GetFramebuffers(&nativeTop,&nativeBottom))return false;
    for(u32 y=0;y<u32(h);++y)for(u32 x=0;x<u32(w);++x)
    {
        const s32 nx=s32(x)-s32((width-256)*scale/2),ny=s32(y)-s32((height-192)*scale/2);
        const bool center=nx>=0&&ny>=0&&nx<s32(256*scale)&&ny<s32(192*scale);
        if(!center&&!Check(static_cast<const u32*>(top)[y*w+x]==marginColor,"feedback margins lost or blended twice"))return false;
        if(center&&scale==1&&!Check(static_cast<const u32*>(top)[y*w+x]==static_cast<const u32*>(nativeTop)[ny*256+nx],"feedback changes native presentation center"))return false;
    }
    std::vector<Vulkan::WindowPixels> sources;
    if(!Check(renderer->GetWindowPixels(sources)&&sources.size()==2&&sources[0].Buffer.buffer&&!sources[0].CPU,
        "wide feedback window output loses GPU residency"))return false;
    for(u32 b=0;b<4;++b)if(!Check(!std::memcmp(guest.data()+b*0x20000,gpu.VRAM[b],0x20000),"feedback presentation writes guest VRAM"))return false;
    std::printf("Wide feedback frame %ux%u %ux self=%u blend=%u restart=%u dark=%u: margins, native RGB555/center, four guest banks and GPU window passed\n",width,height,scale,self,blend,restart,dark);
    return true;
}

bool VRAMReplacement()
{
    const auto previous=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration Saved;~Restore(){WideMelon::ApplyConfiguration(Saved);}} restore{previous};
    auto config=previous;config.Width=342;config.Height=192;config.Target=WideMelon::Top;WideMelon::ApplyConfiguration(config);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());if(!renderer)return false;
    RendererSettings settings{};settings.ScaleFactor=1;renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;gpu.MapVRAM_CD(2,0x80);
    gpu.GPU2D_A.Enabled=true;gpu.GPU2D_A.ForcedBlank=false;gpu.GPU2D_A.LayerEnable=0;
    gpu.GPU2D_B.Enabled=true;gpu.GPU2D_B.ForcedBlank=false;gpu.GPU2D_B.DispCnt=1u<<16;gpu.GPU2D_B.LayerEnable=0;
    gpu.GPU3D.RenderNumPolygons=0;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    const auto frame=[&](bool capture)
    {
        gpu.CaptureCnt=capture?(1u<<31)|(3u<<20)|(2u<<16)|(1u<<24):0;
        gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y){gpu.VCount=y;renderer->DrawScanline(y);}
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
    };
    gpu.GPU2D_A.DispCnt=1u<<16;gpu.GPU3D.RenderClearAttr1=(31u<<16)|31u;
    renderer->Start3DRendering();const auto* red=VulkanScanoutProbe::Raster(*renderer).ReadNativeRaster();if(!red)return false;
    const u32 redOutput=0xFF000000u|((red[0]&63u)<<18);frame(true); // first completed red capture
    gpu.GPU2D_A.DispCnt=(2u<<16)|(2u<<18);
    gpu.GPU3D.RenderClearAttr1=(31u<<16)|(31u<<5);renderer->Start3DRendering();
    const auto* green=VulkanScanoutProbe::Raster(*renderer).ReadNativeRaster();if(!green)return false;
    const u32 greenOutput=0xFF000000u|(((green[0]>>8)&63u)<<10);
    for(bool replace:{true,false})
    {
        frame(replace);void *top,*bottom;int w,h;
        if(!renderer->GetPresentationFramebuffers(&top,&bottom,w,h)||w!=342||h!=192)return false;
        const u32 expected=replace?redOutput:greenOutput;
        for(u32 y=0;y<192;++y)for(u32 x=0;x<342;++x)
        {
            if(x>=43&&x<299)continue;
            if(!Check(static_cast<const u32*>(top)[y*342+x]==expected,
                "same-bank replacement overwrites a pending VRAM display source"))return false;
        }
    }
    std::puts("Wide VRAM display: pending replacement keeps red margins; following frame uses completed green product");
    return true;
}
}
bool RunVulkanWideFrameTests()
{
    if (!RestoredScanout()) return false;
    if (!Case(256,258,1,false) || !Case(344,258,2,false)) return false;
    for (auto mode : {SceneMode::FinalNativeUpscale, SceneMode::ConservativeHybridUpscale, SceneMode::OverlayOperatorUpscale})
        if (!Case(342,192,4,true,false,mode)) return false;
    if (!Case(342,192,5,true,false,SceneMode::ConservativeHybridUpscale)) return false;
    if (!CapturedBitmap(342,192,5,true,false,false,true)) return false;
    if (!CapturedBitmap(384,288,2,false,false,false,true,true)) return false;
    if(!CapturedBitmap(342,192,1,false,false,true))return false;
    if(!CapturedBitmap(344,258,2,false,false,true))return false;
    if(!Case(342,192,1,true,true))return false;
    if(!TextCoverFrame(342,192,1)||!TextCoverFrame(344,258,2)||!TextCoverFrame(342,192,1,true))return false;
    if(!CopiedFrame(342,192,1)||!CopiedFrame(256,258,1)||!CopiedFrame(344,258,2))return false;
    if(!CopiedFrame(344,258,2,1u<<7)||!CopiedFrame(342,192,1,(1u<<2)|(1u<<7)))return false;
    if(!CopiedFrame(342,192,1,1u<<2,true)||!CopiedFrame(344,258,2,1u<<7,true))return false;
    if(!FeedbackFrame(342,192,1,true,true)||!FeedbackFrame(344,258,2,false,true)||
        !FeedbackFrame(256,258,2,true,false)||!FeedbackFrame(342,192,1,false,false))return false;
    if(!FeedbackFrame(256,258,1,true,true,true)||!FeedbackFrame(344,258,2,true,true,true)||
        !FeedbackFrame(344,258,1,true,true,true,false))return false;
    if(!VRAMReplacement())return false;
    if(!CapturedBitmap(342,192,1,true)||!CapturedBitmap(344,258,2,false))return false;
    if(!CapturedBitmap(344,258,2,true,true))return false;
    if(!CapturedBitmap(342,192,1,true,true)||!CapturedBitmap(344,258,2,false,true))return false;
    // Retained rectangular captures must survive final LCD postprocessing for both consumers.
    for(bool objects:{false,true})
        if(!CapturedBitmap(384,288,2,false,objects,false,true))return false;
    if(!BeforeFirstRaster())return false;
    for(bool vblank:{false,true})
        if(!Case(342,192,1,vblank)||!Case(344,258,2,vblank))return false;
    return true;
}
int RunVulkanWideFrameIntegrationTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return RunVulkanWideFrameTests()?0:1;
}
