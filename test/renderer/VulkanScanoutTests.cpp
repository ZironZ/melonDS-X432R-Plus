// SPDX-License-Identifier: GPL-3.0-or-later
#include "NativeLCDReference.h"
#include "VulkanScanoutProbe.h"
#include "VulkanPipelineCache.h"
#include "VulkanScanoutShader.h"
#include "GPU_VulkanScanout.h"
#include "NDS.h"
#include "VulkanTestScene.h"
#include "LiveAffineScene.h"
#include "DisplayCaptureLayout.h"
#include "GPU_ColorOp.h"
#include "WindowedAffineEdge.h"
#include "VulkanFinalUpscale.h"
#include "VulkanCuNNyShaders.h"
#include "VulkanMoviePresentation.h"
#include "WideMelon.h"
#include <algorithm>
#include <cstdio>
#include <vector>

namespace
{
using namespace melonDS;
using Pixels = std::vector<u32>;
struct Observation {
    Pixels lcd, feedback, presentation, retainedDisplay;
    std::vector<u16> bank, reads;
};

struct ReducedPresentation {
    VulkanScanoutRenderer::PresentationLimits limits;
    u32 scale;
    bool retained;
};

// RGB6 layer math rounds differently from physical master brightness.
u32 HalfLayerFade(u32 pixel,bool brighten)
{
    u32 result=0xff000000u;
    for (u32 shift:{0u,8u,16u})
    {
        const u32 c=(pixel>>(shift+2u))&63u;
        const u32 lit=brighten ? (c+64u)/2u : (c+1u)/2u;
        result|=((lit<<2u)|(lit>>4u))<<shift;
    }
    return result;
}

bool ReadLCD(Renderer& renderer, Pixels& pixels)
{
    void* top=nullptr;
    void* bottom=nullptr;
    if (!renderer.GetFramebuffers(&top,&bottom) || !top || !bottom) return false;
    for (const void* data : {top,bottom}) {
        auto* p=static_cast<const u32*>(data);
        pixels.insert(pixels.end(),p,p+256*192);
    }
    return true;
}

struct RestoreWideView
{
    WideMelon::Configuration Saved=WideMelon::CurrentConfiguration();
    ~RestoreWideView() { WideMelon::ApplyConfiguration(Saved); }
};

bool CheckWindowedAffineFilterInput(int viewWidth)
{
    RestoreWideView restore;
    WideMelon::ApplyConfiguration({viewWidth,192,WideMelon::Both});
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;

    auto& b=gpu.GPU2D_B;
    b.Enabled=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    b.DispCnt=(1u<<16)|(3u<<13)|(1u<<11)|1u;
    b.LayerEnable=8;
    b.BGCnt[3]=0x2100; // Wrapped 128-square tiled affine BG3, map at 0x800.
    b.BGRotA[1]=256;
    b.BGRotD[1]=256;
    b.Win1Coords[0]=32;
    b.Win1Coords[1]=224;
    b.Win0Coords[0]=104;
    b.Win0Coords[1]=152;
    b.WinCnt[0]=b.WinCnt[2]=0;
    b.WinCnt[1]=0x28; // BG3 and effects in WIN1, with WIN0 taking precedence.
    gpu.MapVRAM_CD(2,0x84);
    gpu.WritePalette<u16>(0x400,0x03e0);
    gpu.WritePalette<u16>(0x402,0x001f);
    gpu.WritePalette<u16>(0x404,0x7c00);
    for (u32 i=0;i<64;++i) gpu.WriteVRAM_BBG<u8>(i,1+(i/8)%2);
    for (u32 i=0;i<256;++i) gpu.WriteVRAM_BBG<u8>(0x800+i,0);

    const auto frame=[&](bool improved,Pixels& native,Pixels& image,Pixels* input=nullptr) {
        settings.WholeScene2D.HybridStrictAffineHighRes=improved;
        renderer.SetRenderSettings(settings);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            b.Win1Active=y>=32 && y<160;
            b.Win0Active=y>=64 && y<128;
            b.BGYRefInternal[1]=y*128+64;
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=viewWidth*2 || height!=384) return false;
        const auto* pixels=static_cast<const u32*>(bottom)+(width-512)/2;
        image.resize(512*height);
        for (int y=0;y<height;++y)
            std::copy_n(pixels+y*width,512,image.data()+y*512);
        return !input || (renderer.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::FinalUpscaleInputBottom,
                           width,height,*input) && width==256 && height==192);
    };

    Pixels native,plain,filteredNative,filtered,plainInput,filteredInput;
    if (!frame(false,native,plain,&plainInput) || !frame(true,filteredNative,filtered,&filteredInput) ||
        native!=filteredNative || plain==filtered)
    {
        std::fputs("Windowed affine filtering must affect only the enhanced LCD\n",stderr);
        return false;
    }
    // Leave room for the final filter's support around the admitted regions.
    for (u32 y=0;y<384;++y) for (u32 x=0;x<512;++x)
        if ((x<48 || x>=464 || y<48 || y>=336 || (x>=224 && x<288 && y>=144 && y<240)) &&
            plain[y*512+x]!=filtered[y*512+x])
        {
            std::fputs("Windowed affine filtering changed a masked region\n",stderr);
            return false;
        }

    const auto artwork = VulkanScanoutProbe::PresentationPipeline(renderer);
    // The sub-engine tile is static. Switching out of Hybrid replaces the
    // enhanced input buffer without advancing the guest VRAM revision.
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=false;
    Pixels unscaledNative,unscaled;
    if (!frame(true,unscaledNative,unscaled) || unscaledNative!=native ||
        unscaled[64*512+80]==unscaled[68*512+80])
    {
        std::fputs("Static BG lost after disabling screen upscaling\n",stderr);
        return false;
    }
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    const auto count = VulkanScanoutProbe::ScanoutPipelineCount(renderer);
    Pixels restoredNative,restored;
    if (!frame(true,restoredNative,restored) || restoredNative!=native || restored!=filtered)
    {
        std::fputs("Static BG changed after re-enabling Hybrid\n",stderr);
        return false;
    }

    if (!artwork || VulkanScanoutProbe::PresentationPipeline(renderer)!=artwork ||
        VulkanScanoutProbe::ScanoutPipelineCount(renderer)!=count)
    {
        std::fputs("Switching screen scaling rebuilt a warmed scanout pipeline\n",stderr);
        return false;
    }

    b.BlendCnt=0x00c8; // Darken BG3 where the window permits effects.
    b.EVY=8;
    Pixels effectNative,effect,filteredEffectNative,filteredEffect,effectInput,filteredEffectInput;
    if (!frame(false,effectNative,effect,&effectInput) ||
        !frame(true,filteredEffectNative,filteredEffect,&filteredEffectInput) ||
        effectNative!=filteredEffectNative || effectInput==filteredEffectInput)
    {
        std::fputs("Windowed affine filtering must affect only the enhanced darkened image\n",stderr);
        return false;
    }
    const auto rgb6=[](u32 color) { return (color>>2u)&0x003f3f3fu; };
    for (u32 y=0;y<192;++y) for (u32 x=0;x<256;++x)
    {
        const bool darken=x>=32 && x<224 && y>=32 && y<160 &&
            !(x>=104 && x<152 && y>=64 && y<128);
        const auto i=y*256+x;
        const auto expect=[&](u32 pixel) {
            const u32 color=rgb6(pixel);
            return darken ? (ColorBrightnessDown(color,8,7)&0x003f3f3fu) : color;
        };
        if (rgb6(effectInput[i])!=expect(plainInput[i]) ||
            rgb6(filteredEffectInput[i])!=expect(filteredInput[i]))
        {
            std::fprintf(stderr,"Windowed affine brightness equation or permissions differ at %u,%u\n",x,y);
            return false;
        }
    }

    b.BlendCnt=0;
    b.BGXRefInternal[1]=96;
    b.BGRotD[1]=0;
    for (u32 i=0;i<64;++i)
        gpu.WriteVRAM_BBG<u8>(i,WindowedAffineEdge::TileRows[i%16]);
    Pixels edgeNative,edgeFilteredNative;
    if (!frame(false,edgeNative,plain,&plainInput) ||
        !frame(true,edgeFilteredNative,filtered,&filteredInput) ||
        edgeNative!=edgeFilteredNative || !WindowedAffineEdge::Check(plainInput,filteredInput))
    {
        std::fputs("Windowed affine edge colours or native coverage differ\n",stderr);
        return false;
    }
    return true;
}

bool CheckEmpty3DAffineArtwork()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    renderer.SetRenderSettings(settings);

    auto& a=gpu.GPU2D_A;
    a.Enabled=a.OBJEnable=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    gpu.GPU3D.SetEnabled(true,true);
    gpu.MapVRAM_AB(0,0x81);
    gpu.MapVRAM_AB(1,0x82);
    gpu.WritePalette<u16>(0,0x03e0);
    gpu.WritePalette<u16>(0x202,0x001f);
    gpu.WritePalette<u16>(0x204,0x7c00);
    a.BGCnt[0]=1;
    a.BGCnt[2]=0x102;
    a.BGCnt[3]=0x203;
    for (u32 i=0;i<128;++i) gpu.WriteOAM<u16>(8*i,0x200);
    // Two overlapping transformed objects. A third, ordinary object can
    // be inside their reconstruction rectangle or far away from it.
    for (u32 i=0;i<3;++i)
    {
        gpu.WriteOAM<u16>(8*i,i==2 ? 46 : 0x300|40);
        gpu.WriteOAM<u16>(8*i+2,40+4*i);
        gpu.WriteOAM<u16>(8*i+4,i);
        for (u32 p=0;p<32;++p)
            gpu.WriteVRAM_AOBJ<u8>(32*i+p,p%4<=p/8 ? (i==0 ? 0x11 : 0x22) : 0);
    }
    gpu.WriteOAM<u16>(6,240);
    gpu.WriteOAM<u16>(14,64);
    gpu.WriteOAM<u16>(22,u16(-64));
    gpu.WriteOAM<u16>(30,240);
    const auto render=[&](u32 clear,u32 control) {
        gpu.GPU3D.RenderFrameIdentical=false;
        gpu.GPU3D.RenderClearAttr1=clear;
        gpu.GPU3D.RenderDispCnt=control;
        renderer.Start3DRendering();
    };
    const auto frame=[&](bool bg0,Pixels& native,Pixels& image) {
        a.LayerEnable=bg0 ? 29 : 28;
        a.DispCnt=(1u<<16)|(u32(a.LayerEnable)<<8)|16u|(bg0 ? 8u : 0u);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            if (y==80) gpu.WriteVRAM_ABG<u16>(0x1f000,bg0 ? 1 : 2);
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int w,h;
        native.clear();
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,w,h) ||
            w!=512 || h!=384) return false;
        image.assign(static_cast<u32*>(top),static_cast<u32*>(top)+w*h);
        return true;
    };
    Pixels guest,expected,native,actual;
    render(0,0);
    if (!frame(false,guest,expected)) return false;
    // Registers for the next frame cannot change the submitted image.
    gpu.GPU3D.RenderClearAttr1=0x001f001fu;
    if (!frame(true,native,actual) || native!=guest || actual!=expected ||
        !renderer.GetArtworkReconstructionCount() || !(renderer.GetOrdinarySpritePlanes()&1u))
        return std::fprintf(stderr,"Empty BG0 lost affine or ordinary artwork\n"),false;
    gpu.WriteOAM<u16>(18,200);
    if (!frame(true,native,actual) || renderer.GetOrdinarySpritePlanes())
        return std::fprintf(stderr,"Distant HUD forced a second sprite pass\n"),false;

    // An empty polygon list alone proves nothing about the clear image.
    render(0x001f001fu,0);
    gpu.GPU3D.RenderClearAttr1=0;
    if (!frame(true,native,actual) || native[0]==guest[0] || actual[0]==expected[0])
        return std::fprintf(stderr,"Visible clear discarded with empty polygon list\n"),false;
    for (u32 control:{1u<<14,1u<<7})
    {
        render(0,control);
        if (VulkanScanoutProbe::Raster(renderer).HasTransparentRaster()) return false;
    }
    return true;
}

// An ordinary HUD needs the completed-screen filter. Put a transformed
// affine tile well away from it, with a uniform backdrop between them.
bool CheckArtCNNBackdrop(GPU& gpu, VulkanScanoutRenderer& renderer, RendererSettings settings)
{
    auto& b=gpu.GPU2D_B;
    b.DispCnt=(1u<<16)|(1u<<12)|(1u<<11)|16u|1u;
    b.LayerEnable=24;
    b.BGCnt[3]=0x100; // Clamped 128-square tiled BG3 with map at 0x800.
    b.BGRotA[1]=b.BGRotD[1]=256;
    gpu.MapVRAM_CD(2,0x84);
    gpu.WritePalette<u16>(0x400,0x4210);
    gpu.WritePalette<u16>(0x402,0x001f);
    gpu.WritePalette<u16>(0x404,0x7c00);
    for (u32 i=0;i<64;++i) gpu.WriteVRAM_BBG<u8>(64+i,1+(i/8)%2);
    gpu.WriteVRAM_BBG<u8>(0x800+7*16+7,1);
    for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
    gpu.WriteOAM<u16>(0x400,100);
    gpu.WriteOAM<u16>(0x402,180);
    gpu.WriteOAM<u16>(0x404,0);

    std::array<int,4> patch{};
    const auto frame=[&](bool improve,Pixels& native,Pixels& image) {
        settings.WholeScene2D.HybridStrictAffineHighRes=improve;
        renderer.SetRenderSettings(settings);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            b.BGXRefInternal[1]=96;
            b.BGYRefInternal[1]=y*256+64;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        if (improve) patch=VulkanScanoutProbe::BlendedPatch(renderer,1);
        renderer.SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=512 || height!=384) return false;
        const auto* pixels=static_cast<const u32*>(bottom);
        image.assign(pixels,pixels+width*height);
        return true;
    };
    Pixels baseNative,base,native,enhanced;
    if (!frame(false,baseNative,base) || !frame(true,native,enhanced) || native!=baseNative)
        return std::fprintf(stderr,"Affine backdrop changed native scanout\n"),false;
    const auto [left,top,right,bottom]=patch;
    if (left<=0 || top<=0 || left>=56 || top>=56 || right<=64 || bottom<=64 || right>=180)
        return std::fprintf(stderr,"Expected a bounded ArtCNN blend around the tile\n"),false;
    bool changed=false;
    for (int y=0;y<384;++y) for (int x=0;x<512;++x)
    {
        const int i=y*512+x;
        if (base[i]==enhanced[i]) continue;
        // The outermost samples must exactly retain the completed filter.
        if (x<=2*left || x>=2*right-1 || y<=2*top || y>=2*bottom-1)
            return std::fprintf(stderr,"Affine tile changed exterior at %d,%d\n",x,y),false;
        if (x>=112 && x<128 && y>=112 && y<128) changed=true;
    }
    if (!changed) return std::fprintf(stderr,"Affine tile was not enhanced\n"),false;
    return true;
}

bool CheckAffineArtwork(RendererSettings::GLScaleAlgorithm algorithm)
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=algorithm;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    settings.WholeScene2D.HybridAffineSampling=RendererSettings::AffineSampling::OutputGrid;
    settings.WholeScene2D.HybridStrictAffineOpaqueAssemblies=false;
    auto& b=gpu.GPU2D_B;
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    b.Enabled=true;
    b.DispCnt=(1u<<16)|(1u<<12)|16u;
    b.LayerEnable=16;
    b.OBJEnable=true;
    gpu.MapVRAM_CD(3,0x84);
    gpu.WritePalette<u16>(0x400,0x03e0);
    gpu.WritePalette<u16>(0x602,0x001f);
    for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
    gpu.WriteOAM<u16>(0x400,0x300|248u);
    gpu.WriteOAM<u16>(0x402,20u);
    gpu.WriteOAM<u16>(0x404,0);
    gpu.WriteOAM<u16>(0x406,256);
    gpu.WriteOAM<u16>(0x40e,128);
    gpu.WriteOAM<u16>(0x416,u16(-128));
    gpu.WriteOAM<u16>(0x41e,256);
    for (u32 i=0;i<32;++i) gpu.WriteVRAM_BOBJ<u8>(i,i%4<=i/8 ? 0x11 : 0);
    const auto frame=[&](Pixels& native,Pixels& image,bool prefetched=false) {
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            if (y || !prefetched) renderer->DrawSprites(y);
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(*renderer,native) || !renderer->GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=512 || height!=384) return false;
        const auto* pixels=static_cast<const u32*>(bottom);
        image.assign(pixels,pixels+width*height);
        return true;
    };
    Pixels reference,plain,native,enhanced,againNative,again,loadedNative,loaded;
    settings.WholeScene2D.HybridStrictAffineHighRes=false;
    renderer->SetRenderSettings(settings);
    if (!frame(reference,plain)) return false;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    renderer->SetRenderSettings(settings);
    if (!frame(native,enhanced) || !frame(againNative,again)) return false;
    if (native!=reference || againNative!=native || enhanced==plain || again!=enhanced ||
        renderer->GetArtworkReconstructionCount()!=1)
    {
        std::fputs("Affine sprite reconstruction did not preserve native output and reuse unchanged artwork\n",stderr);
        return false;
    }
    gpu.VCount=262;
    renderer->PostSavestate(SavestateBoundary::Load);
    if (!frame(loadedNative,loaded,true) || loadedNative!=native || loaded!=enhanced)
    {
        std::fputs("Affine sprite scanout lost row zero after checkpoint load\n",stderr);
        return false;
    }
    // Call of Duty enables OBJ window without submitting a mask sprite.
    // Give the inside a different policy so this is an OAM participation
    // test, not simply a proof that the two permission registers match.
    b.DispCnt|=1u<<15;
    b.WinCnt[2]=0x3f;
    b.WinCnt[3]=0x2f;
    Pixels windowNative,window;
    if (!frame(windowNative,window) || windowNative!=native || window!=enhanced)
    {
        std::fputs("Unused OBJ window disabled affine sprite reconstruction\n",stderr);
        return false;
    }
    // Add a mask over the visible sprite. Only a few rows have an object
    // window, but none of the LCD may use the incompatible artwork route.
    gpu.WriteOAM<u16>(0x408,0x0800);
    gpu.WriteOAM<u16>(0x40a,20);
    gpu.WriteOAM<u16>(0x40c,0);
    if (!frame(windowNative,window) || windowNative==native)
    {
        std::fputs("OBJ window fixture did not mask any native sprite pixels\n",stderr);
        return false;
    }
    // An inert WIN0 additionally forces the same renderer and scaler onto
    // the unconditionally windowed route for the reference image.
    b.DispCnt|=1u<<13;
    Pixels windowFallbackNative,windowFallback;
    if (!frame(windowFallbackNative,windowFallback) || windowFallback!=window)
    {
        std::fputs("Affine reconstruction changed the active OBJ-window presentation fallback\n",stderr);
        return false;
    }
    gpu.WriteOAM<u16>(0x408,0x0200);
    // An unrelated ordinary sprite must retain the completed-screen filter.
    // Force the comparison onto that route with the inert WIN0 flag above.
    gpu.WriteOAM<u16>(0x420,100);
    gpu.WriteOAM<u16>(0x422,180);
    gpu.WriteOAM<u16>(0x424,0);
    // Like the retail HUD, the other LCD is displaying live 3D. Exercise
    // the final-filter base through the paired Hybrid compositor as well.
    gpu.GPU3D.SetEnabled(true,true);
    auto& a=gpu.GPU2D_A;
    a.Enabled=true;
    a.DispCnt=(1u<<16)|8u;
    a.LayerEnable=1;
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    renderer->Start3DRendering();
    Pixels hudBaseNative,hudBase,hudFixedNative,hudFixed;
    if (!frame(hudBaseNative,hudBase)) return false;
    b.DispCnt&=~(1u<<13);
    if (!frame(hudFixedNative,hudFixed) || hudFixedNative!=hudBaseNative || hudFixed==hudBase)
    {
        std::fputs("Unused OBJ window with ordinary UI did not enhance the affine sprite\n",stderr);
        return false;
    }
    for (u32 y=0;y<384;++y) for (u32 x=0;x<512;++x)
    {
        const u32 index=y*512+x;
        if (((y>=64 || x>=120) && hudFixed[index]!=hudBase[index]) ||
            (y<16 && x>=40 && x<72 && hudFixed[index]!=enhanced[index]))
        {
            std::fputs("Localized sprite enhancement changed the fixed HUD or the enhanced marker core\n",stderr);
            return false;
        }
    }
    // The bound is a property of the sprite and its companions, not of the
    // otherwise unused OBJ-window enable bit.
    b.DispCnt&=~(1u<<15);
    Pixels noWindowNative,noWindow;
    if (!frame(noWindowNative,noWindow) || noWindowNative!=hudFixedNative || noWindow!=hudFixed)
    {
        std::fputs("Localized sprite enhancement still depends on an unused OBJ window\n",stderr);
        return false;
    }
    // Cover more than half the LCD with the bounding box of two small
    // sprites. The first sprite must stay enhanced and the intervening
    // ordinary HUD must keep the completed-screen filter.
    gpu.WriteOAM<u16>(0x408,0x300|160u);
    gpu.WriteOAM<u16>(0x40a,210);
    Pixels pairNative,pair;
    if (!frame(pairNative,pair) || pairNative==noWindowNative) return false;
    for (int y=0;y<256;++y)
        if (!std::equal(pair.begin()+y*512,pair.begin()+(y+1)*512,noWindow.begin()+y*512))
        {
            std::fputs("Distant affine sprite changed stationary sprite or HUD filtering\\n",stderr);
            return false;
        }
    gpu.WriteOAM<u16>(0x408,0x200);
    if (RendererSettings::IsGLArtCNNAlgorithm(algorithm))
        return CheckArtCNNBackdrop(gpu,*renderer,settings);
    // The remaining supersampling and assembly fixtures use Spline36.
    if (algorithm!=RendererSettings::GLScaleAlgorithm::Spline36) return true;
    a.LayerEnable=0;
    a.DispCnt=0;
    gpu.GPU3D.SetEnabled(false,false);
    gpu.WriteOAM<u16>(0x420,0x0200);
    b.DispCnt&=~((1u<<15)|(1u<<13));
    const u64 beforeSupersample=renderer->GetArtworkReconstructionCount();
    settings.WholeScene2D.HybridAffineSampling=RendererSettings::AffineSampling::Supersample2x;
    renderer->SetRenderSettings(settings);
    Pixels supersampledNative,supersampled;
    if (!frame(supersampledNative,supersampled) || supersampledNative!=native || supersampled==enhanced ||
        renderer->GetArtworkReconstructionCount()!=beforeSupersample)
    {
        std::fputs("2x sprite supersampling must change only presentation and reuse reconstructed artwork\n",stderr);
        return false;
    }
    for (u32 y=0;y<384;++y) for (u32 x=0;x<512;++x)
        if ((y>=16 || x<40 || x>=72) && supersampled[y*512+x]!=enhanced[y*512+x])
        {
            std::fputs("2x sprite supersampling changed pixels outside the sprite bounds\n",stderr);
            return false;
        }
    // A moving affine marker and an ordinary HUD can share scanlines.
    // Four affine taps must keep the same filtered HUD and marker core.
    gpu.WriteOAM<u16>(0x420,0);
    const auto builds=renderer->GetOrdinarySpriteReconstructionCount();
    Pixels withHUDNative,withHUD;
    if (!frame(withHUDNative,withHUD)) return false;
    bool fractionalHUD=false;
    for (u32 y=0;y<16;++y)
    {
        for (u32 x=40;x<72;++x)
            if (withHUD[y*512+x]!=supersampled[y*512+x])
                return std::fprintf(stderr,"Ordinary HUD changed distant affine samples\n"),false;
        for (u32 x=360;x<376;++x)
        {
            const u32 color=withHUD[y*512+x];
            fractionalHUD|=(color&0xff0000u) && (color&0xff00u);
        }
    }
    if (!fractionalHUD || renderer->GetOrdinarySpriteReconstructionCount()!=builds+1)
        return std::fprintf(stderr,"Supersampling dropped ordinary HUD filtering\n"),false;
    gpu.WriteOAM<u16>(0x420,0x0200);
    settings.WholeScene2D.HybridAffineSampling=RendererSettings::AffineSampling::OutputGrid;
    // Neighboring members have distinct colors but share the same latched
    // transform and adjacent source tiles. Joining changes only filter taps.
    gpu.WriteOAM<u16>(0x400,0x310);
    gpu.WriteOAM<u16>(0x402,20);
    gpu.WriteOAM<u16>(0x404,8);
    gpu.WriteOAM<u16>(0x408,0x310);
    gpu.WriteOAM<u16>(0x40a,36);
    gpu.WriteOAM<u16>(0x40c,9);
    gpu.WriteOAM<u16>(0x406,128);
    gpu.WriteOAM<u16>(0x40e,0);
    gpu.WriteOAM<u16>(0x416,0);
    gpu.WriteOAM<u16>(0x41e,128);
    gpu.WritePalette<u16>(0x604,0x7c00);
    for (u32 i=0;i<32;++i)
    {
        gpu.WriteVRAM_BOBJ<u8>(8*32+i,0x11);
        gpu.WriteVRAM_BOBJ<u8>(9*32+i,0x22);
    }
    const u64 beforePair=renderer->GetArtworkReconstructionCount();
    Pixels isolatedNative,isolated,joinedNative,joined,repeatNative,repeat;
    settings.WholeScene2D.HybridStrictAffineConnectedSources=false;
    renderer->SetRenderSettings(settings);
    if (!frame(isolatedNative,isolated) || renderer->GetArtworkReconstructionCount()!=beforePair+2) return false;
    settings.WholeScene2D.HybridStrictAffineConnectedSources=true;
    renderer->SetRenderSettings(settings);
    if (!frame(joinedNative,joined) || !frame(repeatNative,repeat)) return false;
    if (joinedNative!=isolatedNative || repeatNative!=joinedNative || isolated==joined || repeat!=joined ||
        renderer->GetArtworkReconstructionCount()!=beforePair+3)
    {
        std::fputs("Connected affine sprites must share one cached product and preserve native ownership\n",stderr);
        return false;
    }
    // A red cutout covers an opaque green sprite in OAM order. Its partial
    // edge must admit the green sprite before the black screen background.
    settings.WholeScene2D.HybridStrictAffineConnectedSources=false;
    renderer->SetRenderSettings(settings);
    gpu.WritePalette<u16>(0x400,0);
    gpu.WritePalette<u16>(0x604,0x03e0);
    gpu.WriteOAM<u16>(0x400,0x320);
    gpu.WriteOAM<u16>(0x402,20);
    gpu.WriteOAM<u16>(0x404,16);
    gpu.WriteOAM<u16>(0x408,0x200);
    gpu.WriteOAM<u16>(0x40a,20);
    gpu.WriteOAM<u16>(0x40c,17);
    gpu.WriteOAM<u16>(0x406,256);
    gpu.WriteOAM<u16>(0x41e,256);
    for (u32 i=0;i<32;++i)
    {
        gpu.WriteVRAM_BOBJ<u8>(16*32+i,i%4<2 ? 0x11 : 0);
        gpu.WriteVRAM_BOBJ<u8>(17*32+i,0x22);
    }
    Pixels redNative,red,greenNative,green,mixedNative,mixed,controlNative,control;
    if (!frame(redNative,red)) return false;
    gpu.WriteOAM<u16>(0x400,0x200);
    gpu.WriteOAM<u16>(0x408,0x320);
    if (!frame(greenNative,green)) return false;
    gpu.WriteOAM<u16>(0x400,0x320);
    if (!frame(mixedNative,mixed)) return false;
    const u64 beforeAssembly=renderer->GetArtworkReconstructionCount();
    settings.WholeScene2D.HybridStrictAffineOpaqueAssemblies=true;
    renderer->SetRenderSettings(settings);
    Pixels assembledNative,assembled,againAssemblyNative,againAssembly;
    if (!frame(assembledNative,assembled) || !frame(againAssemblyNative,againAssembly) ||
        assembledNative!=mixedNative || againAssemblyNative!=mixedNative || assembled!=againAssembly ||
        renderer->GetArtworkReconstructionCount()!=beforeAssembly+1)
    {
        std::fputs("Nested sprites did not reuse one opaque assembly while preserving native order\n",stderr);
        return false;
    }
    settings.WholeScene2D.HybridStrictAffineHighRes=false;
    renderer->SetRenderSettings(settings);
    if (!frame(controlNative,control) || controlNative!=mixedNative) return false;
    u32 mixedEdges=0;
    for (size_t i=0;i<mixed.size();++i)
    {
        const int r=(red[i]>>18u)&63u, g=(green[i]>>10u)&63u;
        if (r==0 || r>=62 || g!=62) continue;
        ++mixedEdges;
        if (((mixed[i]>>18u)&63u)!=u32(r) ||
            std::abs(int((mixed[i]>>10u)&63u)-(62-r))>1)
        {
            std::fputs("A partial sprite edge did not admit the second sprite in OAM order\n",stderr);
            return false;
        }
    }
    if (!mixedEdges)
    {
        std::fputs("The overlapping affine sprite fixture did not produce any fractional samples\n",stderr);
        return false;
    }
    // Give the blue sprite the same cutout as the red one. It can only be
    // seen in fractional coverage, while the green sprite remains beneath both.
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineOpaqueAssemblies=false;
    renderer->SetRenderSettings(settings);
    gpu.WritePalette<u16>(0x622,0x7c00);
    gpu.WriteOAM<u16>(0x40c,0x1010);
    gpu.WriteOAM<u16>(0x410,0x320);
    gpu.WriteOAM<u16>(0x412,20);
    gpu.WriteOAM<u16>(0x414,17);
    Pixels tripleNative,triple;
    if (!frame(tripleNative,triple) || tripleNative!=mixedNative)
    {
        std::fputs("Three overlapping affine sprites changed native ownership\n",stderr);
        return false;
    }
    u32 tripleEdges=0;
    for (size_t i=0;i<triple.size();++i)
    {
        const int r=(red[i]>>18u)&63u, g=(green[i]>>10u)&63u;
        if (r<4 || r>58 || g!=62) continue;
        const float coverage=float(r)/62.0f;
        const int blue=int(62*coverage*(1.0f-coverage)+0.5f);
        const int back=int(62*(1.0f-coverage)*(1.0f-coverage)+0.5f);
        ++tripleEdges;
        if (((triple[i]>>18u)&63u)!=u32(r) || std::abs(int(triple[i]>>2u&63u)-blue)>2 ||
            std::abs(int(triple[i]>>10u&63u)-back)>2)
        {
            std::fputs("Three-way affine coverage lost an ordered sprite contribution\n",stderr);
            return false;
        }
    }
    if (!tripleEdges)
    {
        std::fputs("Three-way affine coverage exercised no partial edges\n",stderr);
        return false;
    }
    return true;
}

bool CheckAffineSpriteCoverageSupport()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::NNEDI3;
    settings.WholeScene2D.HybridStrictAffineHighRes=settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::NNEDI3;
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    auto& b=gpu.GPU2D_B;
    b.Enabled=b.OBJEnable=true;
    b.DispCnt=(1u<<16)|(1u<<12)|16u;
    b.LayerEnable=16;
    gpu.MapVRAM_CD(3,0x84);
    gpu.WritePalette<u16>(0x400,0x03e0);
    gpu.WritePalette<u16>(0x602,0x001f);
    for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
    gpu.WriteOAM<u16>(0x400,0x100|32);
    gpu.WriteOAM<u16>(0x402,20);
    gpu.WriteOAM<u16>(0x404,0);
    gpu.WriteOAM<u16>(0x406,192);
    gpu.WriteOAM<u16>(0x41e,256);
    for (u32 y=0;y<8;++y)
    {
        gpu.WriteVRAM_BOBJ<u8>(y*4+1,0x10);
        gpu.WriteVRAM_BOBJ<u8>(y*4+2,0x01);
    }
    for (u32 y=0;y<192;++y)
    {
        gpu.VCount=y;
        renderer->DrawSprites(y);
        renderer->DrawScanline(y);
    }
    renderer->VBlank();
    renderer->SwapBuffers();
    void *top,*bottom;
    int width,height;
    if (renderer->GetArtworkReconstructionCount()!=1 ||
        !renderer->GetPresentationFramebuffers(&top,&bottom,width,height) || width!=512 || height!=384) return false;
    const auto* image=static_cast<u32*>(bottom);
    bool partial=false;
    for (u32 x=40;x<56;++x)
    {
        const u32 phase=x-40;
        const int left=(512+192*int(2*phase+1))/1024;
        const bool a=left==3 || left==4, b=left+1==3 || left+1==4;
        // Only straddling taps can feather. Source opacity and DS order
        // stay intact in an empty or solid two-by-two neighborhood.
        const u32 rgb=image[70*width+x]&0xffffffu;
        if (a==b && rgb!=(a ? 0xfb0000u : 0x00fb00u))
        {
            std::fprintf(stderr,"Affine sprite coverage changed a unanimous native footprint at x=%u (RGB %06x)\n",x,rgb);
            return false;
        }
        partial|=a!=b && (rgb>>16u)!=0u && (rgb&0xff00u)!=0u;
    }
    return partial;
}

bool CheckRepeatedMainBGWrites()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineHighRes=false;
    renderer.SetRenderSettings(settings);

    auto& a=gpu.GPU2D_A;
    a.Enabled=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    a.DispCnt=(1u<<16)|(1u<<8);
    a.LayerEnable=1;
    a.BGCnt[0]=4; // Every map cell uses tile zero at 0x4000.
    gpu.WritePalette<u16>(2,0x001f);
    gpu.WritePalette<u16>(4,0x03e0);
    gpu.WritePalette<u16>(6,0x7c00);
    const auto paint=[&](u32 value) {
        for (u32 i=0;i<32;i+=4) gpu.WriteVRAM_ABG<u32>(0x4000+i,value);
    };
    gpu.MapVRAM_AB(1,0x81);
    paint(0x33333333);
    gpu.MapVRAM_AB(1,0);
    gpu.MapVRAM_AB(0,0x81);
    paint(0x11111111);
    for (u32 y=0;y<192;++y)
    {
        gpu.VCount=y;
        // Repeated HBlank writes, including a transient edit restored before
        // scanout. The unchanged map and the tile occupy different blocks.
        if (y==32) paint(0x22222222);
        if (y<64) paint(0x11111111);
        if (y==64) paint(0x22222222);
        if (y==96)
        {
            // Another observer consumed the tile dirty bits. Only the map
            // rewrite below will still be dirty when the renderer runs.
            paint(0x11111111);
            auto dirty=gpu.VRAMDirty_ABG.DeriveState(gpu.VRAMMap_ABG,gpu);
            gpu.MakeVRAMFlat_ABGCoherent(dirty);
        }
        if (y==128)
        {
            gpu.MapVRAM_AB(0,0);
            gpu.MapVRAM_AB(1,0x81);
        }
        gpu.WriteVRAM_ABG<u16>(0,0);
        renderer.DrawSprites(y);
        renderer.DrawScanline(y);
        if (y==63 && !VulkanScanoutProbe::BatchedFromStart(renderer))
            return std::fprintf(stderr,"Identical main BG writes split scanout\n"),false;
    }
    renderer.VBlank();
    renderer.SwapBuffers();
    Pixels native;
    if (!ReadLCD(renderer,native)) return false;
    const u32 red=native[0], green=native[64*256], blue=native[128*256];
    if (red==green || red==blue || green==blue)
        return std::fprintf(stderr,"Main BG tile change or bank switch lost\n"),false;
    for (u32 y=0;y<192;++y)
    {
        const u32 expected=y<64 ? red : y<96 ? green : y<128 ? red : blue;
        for (u32 x=0;x<256;++x)
            if (native[y*256+x]!=expected)
                return std::fprintf(stderr,"Incorrect main BG sample at %u,%u\n",x,y),false;
    }
    return true;
}

bool CheckDeferredTextWrites(RendererSettings::GLScaleAlgorithm algorithm,
                             RendererSettings::AffineAlphaReconstruction alpha=RendererSettings::AffineAlphaReconstruction::Automatic,
                             int burstScale=0)
{
    const bool consecutive=burstScale!=0;
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=consecutive ? burstScale : 2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=algorithm;
    settings.WholeScene2D.HybridAffineAlpha=alpha;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    renderer.SetRenderSettings(settings);
    auto& b=gpu.GPU2D_B;
    b.Enabled=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    b.DispCnt=(1u<<16)|(1u<<8);
    b.LayerEnable=1;
    b.BGCnt[0]=4;
    gpu.MapVRAM_CD(2,0x84);
    gpu.WritePalette<u16>(0x400,0x03e0);
    gpu.WritePalette<u16>(0x402,0x001f);
    gpu.WritePalette<u16>(0x404,0x7c00);
    gpu.WriteVRAM_BBG<u16>(15*64,1); // Tile 1 is visible only on rows 120-127.
    const auto tileRow=[&](u32 index, bool painted) {
        gpu.WriteVRAM_BBG<u16>(0x4020 + 4 * index, painted ? (index & 1 ? 0x2121 : 0x1212) : 0);
    };
    const auto frame=[&](bool stream,Pixels& native,Pixels& enhanced) {
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            if (stream && consecutive && y>=120 && y<128)
                tileRow(y-120, true);
            if (stream && !consecutive && (y==40 || y==41 || y==42))
                gpu.WriteVRAM_BBG<u16>(0x4020,y==40 ? 0x1111 : y==41 ? 0 : 0x2222);
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=256*settings.ScaleFactor || height!=192*settings.ScaleFactor) return false;
        const auto* pixels=static_cast<const u32*>(bottom);
        enhanced.assign(pixels,pixels+width*height);
        return true;
    };
    if (consecutive)
    {
        Pixels blank, blankLCD, live, liveLCD;
        // One initial map, one strip batch and one final map. CuNNy needs
        // a wider neighbourhood, so every revision stays a full map.
        const u32 expected=algorithm==RendererSettings::GLScaleAlgorithm::CuNNy4x32 ? 9 : 3;
        if (!frame(false,blank,blankLCD) || !frame(true,live,liveLCD) ||
            live==blank || liveLCD==blankLCD || renderer.GetBackgroundReconstructionCount()!=expected)
        {
            std::fprintf(stderr,"Text burst %dx filter %d: expected %u reconstructions, got %llu\n",
                         burstScale,int(algorithm),expected,
                         static_cast<unsigned long long>(renderer.GetBackgroundReconstructionCount()));
            return false;
        }
        // Revisit each intermediate revision as a complete, stationary frame.
        // Its native and enhanced rows must match the streaming result. This
        // also detects a strip accidentally cached as a complete background.
        for (u32 n=1; n<=8; ++n)
        {
            for (u32 i=0;i<8;++i) tileRow(i, i<n);
            Pixels raw, lcd;
            if (!frame(false,raw,lcd)) return false;
            const u32 stride=256*burstScale*burstScale;
            const u32 y=119+n, start=(192+y)*256, high=y*stride;
            if (!std::equal(raw.begin()+start,raw.begin()+start+256,live.begin()+start) ||
                !std::equal(lcd.begin()+high,lcd.begin()+high+stride,liveLCD.begin()+high))
            {
                std::fprintf(stderr,"Historical text disagrees with its full source on row %u\n",y);
                return false;
            }
        }
        return true;
    }
    Pixels oldNative,oldLCD,native,lcd,referenceNative,referenceLCD;
    if (!frame(false,oldNative,oldLCD) || !frame(true,native,lcd) ||
        !frame(false,referenceNative,referenceLCD) ||
        native==oldNative || lcd==oldLCD || native!=referenceNative || lcd!=referenceLCD ||
        renderer.GetBackgroundReconstructionCount()!=2)
    {
        std::fprintf(stderr,"Off-band text changes must skip transient artwork and catch up before display (RGB %d, mask %d)\n",
                     int(algorithm),int(alpha));
        return false;
    }
    return true;
}

bool CheckBackgroundArtwork()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;

    auto& a=gpu.GPU2D_A;
    auto& b=gpu.GPU2D_B;
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    a.Enabled=b.Enabled=true;
    a.DispCnt=1u<<16;
    a.LayerEnable=1;
    a.BGCnt[0]=0x100; // 256-square text map at 0x800
    b.DispCnt=(1u<<16)|5u;
    b.LayerEnable=4;
    b.BGCnt[2]=0x2080; // wrapped 128-square indexed bitmap
    b.BGRotA[0]=b.BGRotD[0]=256;
    gpu.MapVRAM_AB(0,0x81);
    gpu.MapVRAM_CD(2,0x84);
    gpu.WritePalette<u16>(0,0x7c00);
    gpu.WritePalette<u16>(2,0x001f);
    gpu.WritePalette<u16>(4,0x03e0);
    gpu.WritePalette<u16>(0x400,0x03e0);
    gpu.WritePalette<u16>(0x402,0x7c00);
    gpu.WritePalette<u16>(0x404,0x001f);
    for (u32 byte=0;byte<32;++byte)
        gpu.WriteVRAM_ABG<u8>(byte,byte%4<2 ? 0x12 : 0x01);
    for (u32 row=0;row<128;++row)
        for (u32 x=0;x<128;++x)
            gpu.WriteVRAM_BBG<u8>(row*128+x,(x%8)<(row%8) ? 1 : (x%5)==0 ? 2 : 0);

    const auto frame=[&](Pixels& native,Pixels& image) {
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            b.BGXRefInternal[0]=64;
            b.BGYRefInternal[0]=y*256;
            renderer->DrawSprites(y);
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(*renderer,native) || !renderer->GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=512 || height!=384) return false;
        for (const void* screen : {top,bottom})
        {
            const auto* pixels=static_cast<const u32*>(screen);
            image.insert(image.end(),pixels,pixels+width*height);
        }
        return true;
    };
    const auto check=[](bool ok,const char* reason) {
        if (!ok) std::fprintf(stderr,"Cached scanout backgrounds: %s\n",reason);
        return ok;
    };
    Pixels reference,plain,native,enhanced,againNative,again;
    settings.WholeScene2D.HybridStrictAffineHighRes=false;
    renderer->SetRenderSettings(settings);
    if (!frame(reference,plain)) return false;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    renderer->SetRenderSettings(settings);
    if (!frame(native,enhanced) || !frame(againNative,again)) return false;
    const u32 area=512*384;
    if (!check(reference==native && native==againNative,"reconstruction changed the native LCD") ||
        !check(!std::equal(enhanced.begin(),enhanced.begin()+area,plain.begin()) &&
               !std::equal(enhanced.begin()+area,enhanced.end(),plain.begin()+area),
               "both text and bitmap artwork must reach the enhanced LCDs") ||
        !check(enhanced==again && renderer->GetBackgroundReconstructionCount()==2,"stable sources were reconstructed again")) return false;

    Pixels changedNative,changed,restoredNative,restored;
    gpu.WritePalette<u16>(0x402,0x7fff);
    if (!frame(changedNative,changed)) return false;
    if (!check(std::equal(enhanced.begin(),enhanced.begin()+area,changed.begin()) &&
               !std::equal(enhanced.begin()+area,enhanced.end(),changed.begin()+area) &&
               renderer->GetBackgroundReconstructionCount()==3,"a palette revision must update only its own LCD")) return false;
    gpu.WritePalette<u16>(0x402,0x7c00);
    if (!frame(restoredNative,restored) ||
        !check(restoredNative==native && restored==enhanced && renderer->GetBackgroundReconstructionCount()==3,
               "restoring a previous palette did not reuse its cached product")) return false;

    // A cacheable text overlay must not force an uncached title BG to
    // nearest-neighbor or block the unrelated bitmap on the other screen.
    a.LayerEnable|=2;
    a.BGCnt[1]=0x0285; // 8bpp text, separate character and map bases, behind BG0
    for (u32 byte=0;byte<64;++byte)
        gpu.WriteVRAM_ABG<u8>(0x4000+byte,byte%8<4 ? 1 : 2);
    Pixels layeredNative,layered,layeredReference,layeredPlain;
    if (!frame(layeredNative,layered)) return false;
    settings.WholeScene2D.HybridStrictAffineHighRes=false;
    renderer->SetRenderSettings(settings);
    return frame(layeredReference,layeredPlain) &&
        check(layeredNative==layeredReference && std::equal(layered.begin(),layered.begin()+area,layeredPlain.begin()),
              "a text overlay took over an LCD with an uncached lower text layer") &&
        check(std::equal(layered.begin()+area,layered.end(),enhanced.begin()+area),
              "routing a text overlay changed the other LCD's bitmap reconstruction");
}

// A direct bitmap and a grid of bitmap sprites can carry the same picture
// behind stationary tiled text. Neither the filter nor the guest LCD should
// depend on which storage the game chooses for the next video frame.
bool CheckBitmapTextHandoff()
{
    RestoreWideView restore;
    WideMelon::Configure(384,WideMelon::Both,288,true,false,true,4,3,150);
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;
    renderer.SetRenderSettings(settings);

    auto& b=gpu.GPU2D_B;
    b.Enabled=gpu.ScreensEnabled=true;
    gpu.ScreenSwap=false;
    gpu.MapVRAM_CD(2,0x84);
    gpu.MapVRAM_CD(3,0x84);
    b.BGCnt[0]=0x0c00;
    b.BGCnt[1]=0x0d01;
    b.BGCnt[2]=0x0e02;
    b.BGCnt[3]=0x0287; // 128x128 direct bitmap at 0x8000, behind the text.
    b.BGRotA[1]=b.BGRotD[1]=256;
    gpu.WritePalette<u16>(0x402,0x7fff);
    for (u32 i=0;i<32;++i) gpu.WriteVRAM_BBG<u8>(32+i,i%4<=i/8 ? 0x11 : 0);
    for (u32 x=0;x<16;++x) gpu.WriteVRAM_BBG<u16>(0x6800+64*10+x*2,1);
    auto* oam=reinterpret_cast<u16*>(gpu.OAM)+512;
    for (u32 i=0;i<128;++i) oam[i*4]=0x200;
    for (u32 i=0;i<4;++i)
    {
        oam[4*i]=0xc00u+(i/2)*64;
        oam[4*i+1]=0xc000u+(i%2)*64;
        oam[4*i+2]=0xfc00u+(i/2)*256+(i%2)*8;
    }
    for (u32 y=0;y<128;++y) for (u32 x=0;x<128;++x)
    {
        const u16 color=(x+y)%7 ? 0x801f : 0x83e0;
        gpu.WriteVRAM_BBG<u16>(0x8000+2*(128*y+x),color);
        gpu.WriteVRAM_BOBJ<u16>(2*(256*y+x),color);
    }

    enum class Page { Background, Sprites, Fractional, Reveal };
    bool batched=false;
    auto frame=[&](Page page,Pixels& native,Pixels& image) {
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            const bool sprites=page==Page::Sprites || (page==Page::Reveal && y<96);
            b.OBJEnable=sprites;
            b.LayerEnable=sprites ? 23 : 15;
            b.DispCnt=(1u<<16)|(b.LayerEnable<<8)|0x33;
            b.BGXRefInternal[1]=page==Page::Fractional && y==100 ? 64 : 0;
            b.BGYRefInternal[1]=y*256;
            if (page==Page::Reveal && y>=32 && y<64)
                gpu.WriteVRAM_BBG<u16>(0x8000+256*(y+64),0xfc00);
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
            if (page==Page::Reveal && y==95) batched=VulkanScanoutProbe::BatchedFromStart(renderer);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=768 || height!=576) return false;
        const auto* pixels=static_cast<const u32*>(top);
        image.assign(pixels,pixels+width*height);
        return true;
    };
    Pixels bg,bgLCD,obj,objLCD,zoom,zoomLCD,live,liveLCD;
    if (!frame(Page::Background,bg,bgLCD) || !frame(Page::Sprites,obj,objLCD) ||
        !frame(Page::Fractional,zoom,zoomLCD) || !frame(Page::Reveal,live,liveLCD)) return false;
    if (bg!=obj || bg!=zoom || bg[80*256]==bg[79*256] || bg[0]==bg[128])
        return std::fprintf(stderr,"Bitmap and OBJ native inputs do not match\n"),false;
    if (bgLCD!=objLCD || zoomLCD==bgLCD || !batched || live[96*256]==bg[96*256] || live[95*256]!=bg[95*256])
        return std::fprintf(stderr,"Bitmap handoff: stable filter %d, late transform %d, batched %d, reveal %d\n",
            bgLCD==objLCD,zoomLCD!=bgLCD,batched,live[96*256]!=bg[96*256]),false;
    return true;
}

bool CheckHiddenBackground(bool expanded)
{
    RestoreWideView restore;
    if (expanded) WideMelon::Configure(384,WideMelon::Both,288,true,false,true,4,3,150);
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;
    renderer.SetRenderSettings(settings);

    auto& b=gpu.GPU2D_B;
    gpu.ScreensEnabled=b.Enabled=true;
    gpu.ScreenSwap=false;
    b.DispCnt=(1u<<16)|3u;
    b.LayerEnable=8;
    b.BGCnt[3]=0x0305;
    b.BGRotD[1]=128;
    gpu.MapVRAM_CD(2,0x84);
    gpu.WritePalette<u16>(0x402,0x7c00);
    gpu.WritePalette<u16>(0x404,0x03e0);
    for (u32 i=0;i<64;++i) gpu.WriteVRAM_BBG<u8>(0x4000+i,i%8>=i/8 ? 1 : 2);

    const int width=expanded ? 768 : 512, height=expanded ? 576 : 384;
    const auto frame=[&](Pixels& image,u16 brightness,bool stream=false,u32 reveal=192) {
        gpu.MasterBrightnessB=brightness;
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            if (stream && (y==40 || y==88)) gpu.WriteVRAM_BBG<u8>(0x4000,y==40 ? 2 : 1);
            if (y==reveal) gpu.MasterBrightnessB=0;
            b.BGRotA[1]=y<reveal && reveal<192 ? 256 : 128;
            b.BGXRefInternal[1]=0;
            b.BGYRefInternal[1]=y*128;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int w,h;
        if (!renderer.GetPresentationFramebuffers(&top,&bottom,w,h) || w!=width || h!=height) return false;
        const auto* pixels=static_cast<const u32*>(top);
        image.assign(pixels,pixels+w*h);
        return true;
    };

    // Do not reconstruct transient versions. Warm the settled artwork once,
    // then reuse it even on the first, barely visible step of the fade.
    const auto before=renderer.GetBackgroundReconstructionCount();
    Pixels loading,quiet,fade,live;
    if (!frame(loading,0x8010,true) || renderer.GetBackgroundReconstructionCount()!=before ||
        !frame(quiet,0x8010) || quiet!=loading || renderer.GetBackgroundReconstructionCount()!=before+1 ||
        !frame(fade,0x800f) || fade==quiet || !frame(live,0) || live==fade ||
        renderer.GetBackgroundReconstructionCount()!=before+1)
    {
        std::fprintf(stderr,"Hidden BG preparation failed (expanded=%d)\n",expanded);
        return false;
    }

    // Change the palette without a quiet frame and switch transforms at
    // reveal. Compare the entire output, including the expanded margins.
    gpu.WritePalette<u16>(0x402,0x03ff);
    Pixels partial,reference;
    const int split=((height-384)/2+64*2)*width;
    if (!frame(partial,0x801f,false,64) || renderer.GetBackgroundReconstructionCount()!=before+2 ||
        !frame(reference,0) || reference==live ||
        !std::equal(partial.begin(),partial.begin()+split,quiet.begin()) ||
        !std::equal(partial.begin()+split,partial.end(),reference.begin()+split))
    {
        std::fprintf(stderr,"Hidden BG preparation changed the first visible rows (expanded=%d)\n",expanded);
        return false;
    }
    return true;
}

bool CheckLocalizedAffineBackground(RendererSettings::GLScaleAlgorithm algorithm)
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=algorithm;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    renderer.SetRenderSettings(settings);

    // Clamped BG3 with 22 x 12 occupied tiles. A quarter-texel offset
    // keeps the reconstruction active on both sides of each crossing.
    auto& b=gpu.GPU2D_B;
    b.Enabled=b.OBJEnable=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    b.DispCnt=(1u<<16)|(24u<<8)|16u|1u;
    b.LayerEnable=24;
    b.BGCnt[3]=0x5001;
    b.BGRotA[1]=b.BGRotD[1]=256;
    gpu.MapVRAM_CD(2,0x84);
    gpu.MapVRAM_CD(3,0x84);
    gpu.WritePalette<u16>(0x402,0x001f);
    gpu.WritePalette<u16>(0x404,0x03e0);
    gpu.WritePalette<u16>(0x602,0x7fff);
    for (int i=0;i<64;++i) gpu.WriteVRAM_BBG<u8>(64+i,1+(i%3==0));
    for (int y=0;y<12;++y) for (int x=0;x<22;++x)
        gpu.WriteVRAM_BBG<u8>(0x8000+y*32+x,1);
    for (int i=0;i<128;++i) gpu.WriteOAM<u16>(0x400+8*i,0x200);
    gpu.WriteOAM<u16>(0x400,80);
    gpu.WriteOAM<u16>(0x404,0);
    for (int i=0;i<32;++i) gpu.WriteVRAM_BOBJ<u8>(i,i%4<=i/8 ? 0x11 : 0);

    // Live 3D on the other LCD also exercises sparse Hybrid fallback.
    auto& a=gpu.GPU2D_A;
    a.Enabled=true;
    a.DispCnt=(1u<<16)|8u;
    a.LayerEnable=1;
    gpu.GPU3D.SetEnabled(true,true);
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    const auto frame=[&](int x,int hud,bool split,Pixels& image) {
        gpu.WriteOAM<u16>(0x402,hud);
        renderer.Start3DRendering();
        for (int y=0;y<192;++y)
        {
            gpu.VCount=y;
            const int shift=split ? (y<56 ? 80 : -110) : 0;
            b.BGXRefInternal[1]=64-(x+shift)*256;
            b.BGYRefInternal[1]=(y-14)*256;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        const auto patch=VulkanScanoutProbe::BlendedPatch(renderer,1);
        renderer.SwapBuffers();
        void *top,*bottom;
        int w,h;
        if (!renderer.GetPresentationFramebuffers(&top,&bottom,w,h) || w!=512 || h!=384) return false;
        const auto* pixels=static_cast<const u32*>(bottom);
        image.assign(pixels,pixels+w*h);
        if (patch[2]!=(split ? 256 : 194+x) || patch[3]!=128)
            return std::fprintf(stderr,"Affine BG patch ended at %d,%d for shift %d\n",patch[2],patch[3],x),false;
        return true;
    };
    for (int hud:{216,206})
    {
        // At x=-2 the padded BG reaches half the LCD. At x=-3 its guard
        // already intersects the closer OBJ guard. Neither moves the OBJ.
        Pixels base,other;
        if (!frame(-4,hud,false,base)) return false;
        for (int x:{-3,-2,0})
        {
            // A late position change puts the HUD inside the enclosing
            // box but outside the actual spans on these rows.
            if (!frame(x,hud,x==0,other) || base==other) return false;
            for (int y=152;y<184;++y)
                if (!std::equal(base.begin()+y*512+2*hud-8,base.begin()+y*512+2*hud+24,
                                other.begin()+y*512+2*hud-8))
                    return std::fprintf(stderr,"Moving affine BG changed fixed OBJ at %d, shift %d\n",hud,x),false;
        }
    }
    // With actual overlap, the ordered compositor must respect OBJ priority.
    Pixels front,behind;
    if (!frame(-2,132,false,front)) return false;
    gpu.WriteOAM<u16>(0x404,3u<<10);
    if (!frame(-2,132,false,behind) || front[164*512+266]==behind[164*512+266])
        return std::fprintf(stderr,"Affine BG patch ignored overlapping OBJ priority\n"),false;
    return true;
}

bool CheckIdentityAffineTileRouting()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;

    auto& b=gpu.GPU2D_B;
    gpu.ScreensEnabled=true;
    gpu.ScreenSwap=false; // Engine B drives the physical top LCD.
    b.Enabled=true;
    b.DispCnt=(1u<<16)|3u;
    b.LayerEnable=11;
    b.BGCnt[0]=0x0100; // Upper text BG with transparent cutouts.
    b.BGCnt[1]=0x0203; // Lower text BG, not directly upscaled by artwork scanout.
    b.BGCnt[3]=0x2305; // Wrapped extended tiled BG between them.
    b.BGRotA[1]=b.BGRotD[1]=256;
    gpu.MapVRAM_CD(2,0x84);
    gpu.WritePalette<u16>(0x402,0x7c00);
    gpu.WritePalette<u16>(0x404,0x03e0);
    gpu.WritePalette<u16>(0x406,0x001f);
    for (u32 row=0;row<32;++row)
        for (u32 x=0;x<32;++x)
            gpu.WriteVRAM_BBG<u16>(0x1000+(row*32+x)*2,1);
    for (u32 y=0;y<8;++y)
    {
        for (u32 x=0;x<4;++x)
        {
            gpu.WriteVRAM_BBG<u8>(y*4+x,x<y/2 ? 0x11 : 0);
            gpu.WriteVRAM_BBG<u8>(32+y*4+x,x<y/2 ? 0x22 : 0x33);
        }
        for (u32 x=0;x<8;++x)
            gpu.WriteVRAM_BBG<u8>(0x4000+y*8+x,x>=y && (x+y)%2==0 ? 3 : 0);
    }

    const auto frame=[&](bool fractionalRow,Pixels& native,Pixels& image,u32 rowStep=256) {
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            b.BGXRefInternal[1]=-8*256+(fractionalRow && y==80 ? 64 : 0);
            b.BGYRefInternal[1]=y*rowStep;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=512 || height!=384) return false;
        for (const void* lcd : {top,bottom})
        {
            const auto* pixels=static_cast<const u32*>(lcd);
            image.insert(image.end(),pixels,pixels+width*height);
        }
        return true;
    };
    Pixels native,plain,nativeFractional,plainFractional;
    renderer.SetRenderSettings(settings);
    if (!frame(false,native,plain) || !frame(true,nativeFractional,plainFractional)) return false;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    renderer.SetRenderSettings(settings);
    Pixels identity,identityLCD,transformed,transformedLCD,restored,restoredLCD;
    if (!frame(false,identity,identityLCD) || !frame(true,transformed,transformedLCD) ||
        !frame(false,restored,restoredLCD)) return false;
    if (identity!=native || identityLCD!=plain || restored!=native || restoredLCD!=plain)
    {
        std::fputs("Integer-scrolling affine tiles displaced normal LCD upscaling\n",stderr);
        return false;
    }
    if (transformed!=nativeFractional || transformedLCD==plainFractional ||
        !std::equal(transformedLCD.begin()+512*384,transformedLCD.end(),plainFractional.begin()+512*384))
    {
        std::fputs("Fractional affine tile row must retain artwork reconstruction on its own LCD only\n",stderr);
        return false;
    }
    // Present the same half-step scanline positions first with a matching
    // PD register, then with a whole-texel PD. The latter used to overshoot
    // and jump back at every row boundary. The last row has no safe lookahead.
    b.BGRotA[1]=128;
    b.BGRotD[1]=128;
    Pixels observedNative,observed;
    if (!frame(false,observedNative,observed,128)) return false;
    b.BGRotD[1]=256;
    Pixels overriddenNative,overridden;
    if (!frame(false,overriddenNative,overridden,128) ||
        !std::equal(observed.begin(),observed.begin()+512*382,overridden.begin()))
    {
        std::fputs("Affine artwork followed PD instead of adjacent latched scanline positions\n",stderr);
        return false;
    }
    // A darkened extended tile over a darkened, uniform backdrop should
    // filter like the same tile with the backdrop painted into its holes.
    b.LayerEnable=8;
    b.BGCnt[3]&=~0x2000u;
    b.BGRotD[1]=128;
    b.EVY=8;
    gpu.WritePalette<u16>(0x400,0x03e0);
    const auto tile=[&](u8 fill) {
        for (u32 y=0;y<8;++y)
            for (u32 x=0;x<8;++x)
                gpu.WriteVRAM_BBG<u8>(0x4000+y*8+x,x>=y ? 3 : fill);
    };
    // With no first target, alpha mode is inert even when every layer
    // is a second target. Palette-zero holes must not punch square gaps
    // into the filtered diagonal. Compare against an opaque painted copy.
    b.BlendCnt=0x3f40;
    tile(0);
    Pixels holesNative,holes,solidNative,solid;
    if (!frame(false,holesNative,holes,128)) return false;
    tile(2);
    if (!frame(false,solidNative,solid,128) || holesNative!=solidNative) return false;
    bool blendedEdge=false;
    for (u32 y=6;y<26;++y)
        for (u32 x=38;x<58;++x)
        {
            const u32 i=y*512+x;
            if (holes[i]!=solid[i])
            {
                std::fputs("Inert alpha left square holes in the affine backdrop\n",stderr);
                return false;
            }
            blendedEdge|=(holes[i]&0xff0000u) && (holes[i]&0xff00u);
        }
    if (!blendedEdge) return false;

    b.BlendCnt=0xe8;
    tile(0);
    Pixels darkNative,dark,paintedNative,painted;
    if (!frame(false,darkNative,dark,128)) return false;
    tile(2);
    if (!frame(false,paintedNative,painted,128) || darkNative!=paintedNative) return false;
    tile(0);
    b.BlendCnt=0xc8; // Only BG3 is darkened. Keep separate effect owners.
    Pixels splitNative,split;
    if (!frame(false,splitNative,split,128)) return false;
    bool mixed=false;
    for (u32 y=6;y<26;++y)
        for (u32 x=38;x<58;++x)
        {
            const u32 i=y*512+x;
            const auto red=[](u32 p) { return (p>>16u)&255u; };
            const auto green=[](u32 p) { return (p>>8u)&255u; };
            if (dark[i]!=painted[i] || (red(split[i]) && green(split[i])))
            {
                std::fprintf(stderr,"Affine backdrop at %u,%u: filtered %08x, painted %08x, separate %08x\n",
                    x,y,dark[i],painted[i],split[i]);
                return false;
            }
            mixed|=red(dark[i]) && green(dark[i]);
        }
    if (!mixed || (split[20*512+36]&0xffffffu)!=0x00fb00u || (dark[20*512+36]&0xffffffu)!=0x007d00u)
    {
        std::fputs("Affine backdrop lost filtered coverage or separate brightness targets\n",stderr);
        return false;
    }

    // While the map is pressed a text plane blends over both BG3 and
    // the backdrop. Transparent holes and painted backdrop texels must
    // still give the same filtered diagonal, including under the blend.
    b.LayerEnable=12;
    b.BGCnt[2]=0x0100;
    b.BlendCnt=0x2844;
    b.EVA=4;
    b.EVB=13;
    gpu.WritePalette<u16>(0x402,0x7c00);
    for (u32 i=0;i<32;++i) gpu.WriteVRAM_BBG<u8>(i,0x11);
    tile(0);
    Pixels pressNative,press,filledNative,filled,excludedNative,excluded;
    if (!frame(false,pressNative,press,128)) return false;
    tile(2);
    if (!frame(false,filledNative,filled,128) || pressNative!=filledNative) return false;
    tile(0);
    b.BlendCnt=0x0844; // Backdrop is no longer a second target.
    if (!frame(false,excludedNative,excluded,128) || pressNative==excludedNative) return false;
    bool smoothBlend=false;
    for (u32 y=6;y<26;++y)
        for (u32 x=38;x<58;++x)
        {
            const u32 i=y*512+x;
            if (press[i]!=filled[i])
            {
                std::fputs("Text blend lost the affine background's filtered edge\n",stderr);
                return false;
            }
            smoothBlend|=(press[i]&0xff0000u) && (press[i]&0xff00u) && (press[i]&255u);
        }
    if (!smoothBlend || (excluded[20*512+36]&0xffffffu)!=0x0000fbu) return false;

    // Isolate the outer edge of the translucent text layer. The previous
    // diagonal only exercises holes in its background. The two endpoints
    // here are green and the completed 4/13 blue-over-green blend.
    for (u32 i=0;i<64;++i) gpu.WriteVRAM_BBG<u8>(0x4000+i,2);
    for (u32 i=0;i<32;++i) gpu.WriteVRAM_BBG<u8>(i,(i&2) ? 0 : 0x11);
    b.BlendCnt=0x2844;
    Pixels edgeNative,edge,maskNative,mask;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    renderer.SetRenderSettings(settings);
    if (!frame(false,edgeNative,edge,128)) return false;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::NativeMask;
    renderer.SetRenderSettings(settings);
    if (!frame(false,maskNative,mask,128) || edgeNative!=maskNative) return false;
    const auto sample=[&](const Pixels& image,u32 x) { return image[20*512+x]&0xffffffu; };
    const u32 covered=sample(mask,36), clear=sample(mask,44);
    if (covered!=0x00cb41u || clear!=0x00fb00u || sample(edge,36)!=covered || sample(edge,44)!=clear ||
        sample(mask,39)!=covered || sample(mask,40)!=clear ||
        !(covered<sample(edge,39) && sample(edge,39)<sample(edge,40) && sample(edge,40)<clear))
    {
        std::fprintf(stderr,"Blended text edge: endpoints %06x/%06x, samples %06x %06x %06x %06x\n",
            covered,clear,sample(edge,36),sample(edge,39),sample(edge,40),sample(edge,44));
        return false;
    }
    return true;
}

bool CheckScanoutArtworkSmoothing(u32 scale,bool text)
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=scale;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=settings.VulkanHighResolutionCapture=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridAffineSampling=RendererSettings::AffineSampling::OutputGrid;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=text;
    auto& a=gpu.GPU2D_A;
    auto& b=gpu.GPU2D_B;
    gpu.ScreensEnabled=true;
    gpu.ScreenSwap=scale==2;
    a.Enabled=b.Enabled=true;
    a.DispCnt=1u<<16;
    b.DispCnt=(1u<<16)|(1u<<12)|16u;
    b.LayerEnable=16;
    b.OBJEnable=true;
    if (text)
    {
        b.LayerEnable|=1;
        b.BGCnt[0]=0x100;
        b.EVA=8;b.EVB=8;
        gpu.MapVRAM_CD(2,0x84);
        gpu.MapVRAM_AB(0,0x80);
        gpu.WritePalette<u16>(0x402,0x7fff);
        gpu.WriteVRAM_BBG<u16>(0x800+(10*32+16)*2,1);
        for (u32 y=0;y<8;++y)
            for (u32 x=0;x<8;x+=2)
                gpu.WriteVRAM_BBG<u8>(32+y*4+x/2,u8((x<=y ? 1u : 0u)|(x+1<=y ? 16u : 0u)));
    }
    gpu.MasterBrightnessB=0x4005;
    if (!text) gpu.MapVRAM_CD(2,0x80);
    gpu.MapVRAM_CD(3,0x84);
    gpu.WritePalette<u16>(0,0x7c00);
    gpu.WritePalette<u16>(0x400,0x03e0);
    gpu.WritePalette<u16>(0x602,0x001f);
    for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
    gpu.WriteOAM<u16>(0x400,32);
    gpu.WriteOAM<u16>(0x402,20);
    gpu.WriteOAM<u16>(0x404,0);
    // A separated affine companion witnesses ownership exclusion. It also
    // puts both settings through the same cached-artwork LCD route.
    gpu.WriteOAM<u16>(0x408,0x100|48u);
    gpu.WriteOAM<u16>(0x40a,78);
    gpu.WriteOAM<u16>(0x40c,0);
    gpu.WriteOAM<u16>(0x406,256);
    gpu.WriteOAM<u16>(0x40e,128);
    gpu.WriteOAM<u16>(0x416,0);
    gpu.WriteOAM<u16>(0x41e,256);
    for (u32 y=0;y<8;++y)
        for (u32 x=0;x<8;x+=2)
            gpu.WriteVRAM_BOBJ<u8>(y*4+x/2,u8((x<=y ? 1u : 0u)|(x+1<=y ? 16u : 0u)));

    const auto readCapture=[&](Pixels& captured) {
        int width,height;
        return renderer->ReadWholeScene2DDebugView(0,text ? WholeScene2DDebugView::CaptureOutput256Bank0 : WholeScene2DDebugView::CaptureOutput256Bank2,
            width,height,captured,nullptr,nullptr) && width==int(256*scale) && height==int(192*scale);
    };
    const auto frame=[&](Pixels& native,Pixels& image,Pixels& captured,bool unsafe=false) {
        const u32 bank=text ? 0u : 2u;
        gpu.CaptureCnt=(1u<<31)|(3u<<20)|(bank<<16);
        gpu.CaptureEnable=true;
        renderer->AllocCapture(bank,0,3);
        for (u32 y=0;y<192;++y)
        {
            // A single windowed row invalidates the whole-screen contour.
            b.DispCnt=(b.DispCnt&~(1u<<13)) | (unsafe && y==36 ? 1u<<13 : 0);
            b.BlendCnt=text && y>=80 && y<88 ? 0x2041u : 0;
            gpu.VCount=y;
            renderer->DrawSprites(y);
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(*renderer,native) || !renderer->GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=int(256*scale) || height!=int(192*scale)) return false;
        for (const void* screen : {top,bottom})
        {
            const auto* pixels=static_cast<const u32*>(screen);
            image.insert(image.end(),pixels,pixels+width*height);
        }
        renderer->SyncVRAMCapture(bank,0,3,true,false);
        return gpu.ReadVRAM_LCDC<u16>(0x06800000+bank*0x20000)==0xfc00 && readCapture(captured);
    };
    const auto check=[scale](bool passed,const char* reason) {
        if (!passed) std::fprintf(stderr,"Scanout sprite smoothing at %ux: %s\n",scale,reason);
        return passed;
    };
    Pixels native,plain,capture,smoothedNative,smoothed,smoothedCapture;
    renderer->SetRenderSettings(settings);
    if (!frame(native,plain,capture)) return false;
    settings.WholeScene2D.HybridStrictAffineMaskedOBJMLAA=true;
    renderer->SetRenderSettings(settings);
    Pixels retained;
    if (!check(readCapture(retained) && retained==capture,"enabling smoothing invalidated a retained capture")) return false;
    if (!frame(smoothedNative,smoothed,smoothedCapture)) return false;
    if (!check(renderer->GetMaskedEdgeSmoothingCount()==1 && smoothed!=plain,"ordinary mask has no presentation consumer") ||
        !check(native==smoothedNative && capture==smoothedCapture,"smoothing changed native presentation or retained capture"))
        return false;
    const u32 width=256*scale,height=192*scale,bLCD=scale==2 ? 1 : 0;
    bool spriteChanged=false,textChanged=false;
    for (u32 screen=0;screen<2;++screen)
        for (u32 y=0;y<height;++y)
            for (u32 x=0;x<width;++x)
            {
                const u32 index=(screen*height+y)*width+x;
                if (smoothed[index]==plain[index]) continue;
                const bool sprite=screen==bLCD && x+1>=20*scale && x<28*scale+1 && y+1>=32*scale && y<40*scale+1;
                const bool bg=text && screen==bLCD && x+1>=128*scale && x<136*scale+1 && y+1>=80*scale && y<88*scale+1;
                if (!check(sprite||bg,"smoothing escaped the visible sprite/text contours")) return false;
                spriteChanged|=sprite;
                textChanged|=bg;
            }
    if (!check(spriteChanged && (!text || textChanged),"the ordered smoothing passes did not reach both contours")) return false;
    Pixels unsafeNative,unsafe,unsafeCapture,restoredNative,restored,restoredCapture;
    if (!frame(unsafeNative,unsafe,unsafeCapture,true) ||
        !check(renderer->GetMaskedEdgeSmoothingCount()==1,"incomplete ownership reached the smoother")) return false;
    settings.WholeScene2D.HybridStrictAffineMaskedOBJMLAA=false;
    renderer->SetRenderSettings(settings);
    return frame(restoredNative,restored,restoredCapture) &&
        check(restoredNative==native && restored==plain && restoredCapture==capture,"disabling smoothing did not restore output");
}

bool CheckScanoutDiagnosticColors()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=gpu.GetRenderer();
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    auto& a=gpu.GPU2D_A;
    auto& b=gpu.GPU2D_B;
    a.Enabled=b.Enabled=true;
    a.DispCnt=b.DispCnt=1u<<16;
    gpu.MapVRAM_AB(0,0x80);
    gpu.WritePalette<u16>(0,0x001f);
    gpu.WritePalette<u16>(0x400,0x7c00);
    std::vector<u8> bank;
    const auto frame=[&](Pixels& native,Pixels& display,u32 scale) {
        gpu.CaptureCnt=(1u<<31)|(3u<<20);
        gpu.CaptureEnable=true;
        renderer.AllocCapture(0,0,3);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        renderer.SyncVRAMCapture(0,0,3,true,false);
        if (bank.empty()) bank.assign(gpu.VRAM_A,gpu.VRAM_A+128*1024);
        else if (!std::equal(bank.begin(),bank.end(),gpu.VRAM_A)) return false;
        if (!ReadLCD(renderer,native)) return false;
        void *top,*bottom;
        int width,height;
        if (!renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=int(256*scale) || height!=int(192*scale)) return false;
        for (const void* lcd:{top,bottom})
        {
            const auto* begin=static_cast<const u32*>(lcd);
            display.insert(display.end(),begin,begin+width*height);
        }
        return true;
    };
    using Mode=RendererSettings::WholeScene2DScaleMode;
    for (u32 scale:{1u,2u})
        for (auto mode:{Mode::HighResCompositor, Mode::FinalNativeUpscale, Mode::LegacyNativeUpscale,
                        Mode::ConservativeHybridUpscale, Mode::OverlayOperatorUpscale})
        {
            RendererSettings settings{};
            settings.ScaleFactor=scale;
            settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=settings.VulkanHighResolutionCapture=true;
            settings.VulkanSceneMode=mode;
            Pixels native, plain, tintedNative, tinted, restoredNative, restored;
            renderer.SetRenderSettings(settings);
            if (!frame(native,plain,scale)) return false;
            settings.WholeScene2D.DebugTint=true;
            renderer.SetRenderSettings(settings);
            if (!frame(tintedNative,tinted,scale) || tintedNative!=native ||
                plain[0]==tinted[0] || plain[256*192*scale*scale]==tinted[256*192*scale*scale])
            {
                std::fprintf(stderr,"Scanout %ux source diagnostics: did not color both LCDs independently of native output in mode %u\n",scale,u32(mode));
                return false;
            }
            settings.WholeScene2D.DebugTint=false;
            renderer.SetRenderSettings(settings);
            if (!frame(restoredNative,restored,scale) || restoredNative!=native || restored!=plain) return false;
        }
    return true;
}

bool CheckStreamedBitmapRows()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::NNEDI3;
    renderer.SetRenderSettings(settings);
    auto& b=gpu.GPU2D_B;
    b.Enabled=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    b.DispCnt=(1u<<16)|0x905;
    b.LayerEnable=9;
    b.BGCnt[0]=0x100;
    b.BGCnt[3]=0x4181; // Indexed bitmap below text, one row reused at 0x4000.
    b.BGRotA[1]=256;
    b.BGRotD[1]=1;
    gpu.MapVRAM_CD(2,0x84);
    gpu.WritePalette<u16>(0x402,0x001f);
    gpu.WritePalette<u16>(0x404,0x03e0);
    gpu.WritePalette<u16>(0x406,0x7c00);
    for (u32 y=0;y<192;++y)
    {
        gpu.VCount=y;
        b.BGYRefInternal[1]=y;
        for (u32 x=0;x<256;x+=4)
            gpu.WriteVRAM_BBG<u32>(0x4000+x,0x01010101u*(1+(y&1)));
        if (y==96)
            for (u32 row=0;row<8;++row) gpu.WriteVRAM_BBG<u8>(row*4,3);
        renderer.DrawSprites(y);
        renderer.DrawScanline(y);
        if (y==95 && !VulkanScanoutProbe::BatchedFromStart(renderer))
            return std::fprintf(stderr,"Streamed bitmap submitted per row\n"),false;
    }
    renderer.VBlank();
    renderer.SwapBuffers();
    Pixels native;
    if (!ReadLCD(renderer,native)) return false;
    const auto* lcd=native.data()+256*192;
    if (lcd[1]==lcd[257] || lcd[96*256]==lcd[96*256+1]) return false;
    for (u32 y=0;y<192;++y)
        if (lcd[256*y+1]!=lcd[256*(y&1)+1] || (y<96 && lcd[256*y]!=lcd[256*y+1]) ||
            (y>=96 && lcd[256*y]!=lcd[96*256])) return false;

    // One direct bitmap is displayed while the game decodes into another.
    // Changing the base without another VRAM write must expose the new bytes
    // immediately. A subsequent write to the visible page must also publish.
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;
    renderer.SetRenderSettings(settings);
    b.LayerEnable=8;
    b.DispCnt=(1u<<16)|0x805;
    b.BGRotD[1]=256;
    for (u32 y=0;y<128;++y) gpu.WriteVRAM_BBG<u16>(256*y,0x801f);
    for (u32 y=0;y<192;++y)
    {
        gpu.VCount=y;
        b.BGCnt[3]=y<64 ? 0x84 : 0x284;
        b.BGYRefInternal[1]=(y&127)<<8;
        if (y<64) gpu.WriteVRAM_BBG<u16>(0x8000+256*(64+y),0x83e0);
        if (y==96) gpu.WriteVRAM_BBG<u16>(0x8000+256*y,0xfc00);
        renderer.DrawSprites(y);
        renderer.DrawScanline(y);
        if (y==63 && !VulkanScanoutProbe::BatchedFromStart(renderer))
            return std::fprintf(stderr,"Inactive bitmap writes split scanout\n"),false;
    }
    renderer.VBlank();
    renderer.SwapBuffers();
    native.clear();
    if (!ReadLCD(renderer,native)) return false;
    lcd=native.data()+256*192;
    if (lcd[63*256]==lcd[64*256] || lcd[64*256]!=lcd[97*256] ||
        lcd[96*256]==lcd[97*256] || lcd[96*256]==lcd[63*256])
        return std::fprintf(stderr,"Bitmap base switch or visible write lost\n"),false;
    return true;
}

bool CheckCoveredBitmapWrites()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::NNEDI3;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;
    renderer.SetRenderSettings(settings);

    auto& a=gpu.GPU2D_A;
    a.Enabled=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    a.DispCnt=(1u<<16)|0xc05;
    a.LayerEnable=12;
    a.BGRotA[0]=a.BGRotA[1]=a.BGRotD[0]=a.BGRotD[1]=256;
    a.EVA=a.EVB=8;
    gpu.MapVRAM_AB(0,0x81);
    gpu.MapVRAM_AB(1,0x89);
    for (u32 p=0;p<0x20000;p+=4) gpu.WriteVRAM_ABG<u32>(p,0x801f801fu);
    gpu.WriteVRAM_ABG<u16>(81*512+128*2,0); // A single hole exposes BG3.

    // Compare writes during scanout with the same artwork ready at line
    // zero. Each reveal happens without a further write on the reveal row.
    auto frame=[&](bool stream,Pixels& native,Pixels& enhanced) {
        auto writeBlock=[&](u32 block) {
            for (u32 p=0;p<4096;p+=4)
                gpu.WriteVRAM_ABG<u32>(0x20000+block*4096+p,0x83e083e0u);
        };
        for (u32 p=0;p<0x20000;p+=4) gpu.WriteVRAM_ABG<u32>(0x20000+p,0xfc00fc00u);
        if (!stream) for (u32 block=0;block<32;++block) writeBlock(block);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            // Leave an opaque guard row above the LCD. At the actual
            // texture boundary the lower page can contribute immediately.
            a.BGYRefInternal[0]=a.BGYRefInternal[1]=(y+1)*256;
            a.BGCnt[2]=y<144 ? 0x4084 : 0x4085;
            a.BGCnt[3]=y<144 ? 0x4885 : 0x4884;
            a.BlendCnt=y==112 ? 0x0844 : 0;
            if (stream && y>=8 && y<20) writeBlock(y-8);         // Hole
            if (stream && y>=88 && y<92) writeBlock(12+y-88);    // Alpha blend
            if (stream && y>=116 && y<132) writeBlock(16+y-116); // Priority swap
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
            if (stream && y==78 && !VulkanScanoutProbe::BatchedFromStart(renderer))
                return std::fprintf(stderr,"Occluded page writes split scanout\n"),false;
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=512 || height!=384) return false;
        const auto* pixels=static_cast<const u32*>(top);
        enhanced.assign(pixels,pixels+width*height);
        return true;
    };
    Pixels streamed,scaled,ready,reference;
    if (!frame(true,streamed,scaled) || !frame(false,ready,reference))
        return std::fprintf(stderr,"Covered page readback failed\n"),false;
    const u32 front=ready[0],rear=ready[144*256],blend=ready[112*256];
    if (front==rear || ready[80*256+128]!=rear || ready[80*256+127]!=front ||
        blend==front || blend==rear)
        return std::fprintf(stderr,"Missing hole, blend or priority reveal\n"),false;
    if (streamed!=ready || scaled!=reference)
        return std::fprintf(stderr,"Hidden writes changed native or enhanced display\n"),false;
    return true;
}

bool CheckScanoutFragmentedRows()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=gpu.GetRenderer();
    gpu.ScreensEnabled=true;
    auto& a=gpu.GPU2D_A;
    auto& b=gpu.GPU2D_B;
    a.Enabled=b.Enabled=true;
    a.DispCnt=(1u<<16)|5u;
    a.LayerEnable=4;
    a.BGCnt[2]=0x6084;
    a.BGRotA[0]=a.BGRotD[0]=256;
    b.DispCnt=1u<<16;
    b.LayerEnable=1;
    b.BGCnt[0]=0x100;
    gpu.MapVRAM_AB(0,0x81);
    gpu.MapVRAM_CD(2,0x84);
    gpu.WritePalette<u16>(0x400,0x03e0);
    gpu.WritePalette<u16>(0x402,0x03e0);
    for (u32 i=0;i<32;++i) gpu.WriteVRAM_BBG<u8>(i,0x11);
    for (u32 y=0;y<256;++y)
        for (u32 x=0;x<256;++x)
            gpu.WriteVRAM_ABG<u16>((y*256+x)*2,((y+x)&1u)==0 ? 0x801f : 0xfc00);

    using Policy=RendererSettings::WholeScene2DFragmentationFallback;
    using Mode=RendererSettings::WholeScene2DScaleMode;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=Mode::FinalNativeUpscale;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    const auto frame=[&](Pixels& native,Pixels& image,bool change) {
        for (u32 y=0;y<192;++y)
        {
            gpu.ScreenSwap=y<96;
            gpu.VCount=y;
            a.BGXRefInternal[0]=0;
            a.BGYRefInternal[0]=y*256;
            a.BlendCnt=change ? y&1u : 0;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=512 || height!=384) return false;
        for (void* screen:{top,bottom})
        {
            const auto* begin=static_cast<const u32*>(screen);
            image.insert(image.end(),begin,begin+width*height);
        }
        return true;
    };
    Pixels nativeCurrent,current,nativeFinal,final;
    renderer.SetRenderSettings(settings);
    if (!frame(nativeCurrent,current,true)) return false;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    renderer.SetRenderSettings(settings);
    if (!frame(nativeFinal,final,true) || nativeFinal!=nativeCurrent || current==final) return false;
    const auto compare=[&](u32 threshold,bool change,const Pixels& base,const Pixels& replacement) {
        Pixels native,image;
        if (!frame(native,image,change) || native!=nativeFinal) return false;
        bool witnessed=false;
        for (u32 lcd=0;lcd<2;++lcd)
            for (u32 y=0;y<384;++y)
            {
                const u32 pos=(lcd*384+y)*512;
                const bool replaced=lcd==(y<192?0u:1u) && y/2>=threshold;
                for (u32 x=pos;x<pos+512;++x)
                {
                    const auto expected=replaced ? replacement[x] : base[x];
                    if (image[x]!=expected)
                    {
                        std::fprintf(stderr,"Scanout fragmentation: LCD %u row %u threshold %u expected %08x, got %08x\n",lcd,y,threshold,expected,image[x]);
                        return false;
                    }
                    witnessed|=replaced && replacement[x]!=base[x];
                }
            }
        return threshold>=192 || witnessed;
    };
    settings.WholeScene2D.FragmentationFallback=Policy::CurrentForSevere;
    renderer.SetRenderSettings(settings);
    if (!compare(63,true,final,current)) return false;
    for (u32 hold=0;hold<12;++hold)
        if (!compare(0,false,final,current)) return false;
    if (!compare(192,false,final,current)) return false;
    settings.WholeScene2D.FragmentationFallback=Policy::AutoCurrentForBitmap;
    renderer.SetRenderSettings(settings);
    if (!compare(7,true,final,current)) return false;

    settings.VulkanSceneMode=Mode::ConservativeHybridUpscale;
    settings.WholeScene2D.HybridStrictAffineHighRes=settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;
    settings.WholeScene2D.FragmentationFallback=Policy::Off;
    renderer.SetRenderSettings(settings);
    Pixels nativeHybrid,hybrid;
    if (!frame(nativeHybrid,hybrid,true) || nativeHybrid!=nativeFinal || hybrid==final) return false;
    settings.WholeScene2D.FragmentationFallback=Policy::FinalNative;
    renderer.SetRenderSettings(settings);
    if (!compare(7,true,hybrid,final)) return false;
    for (u32 hold=0;hold<12;++hold)
        if (!compare(0,false,hybrid,final)) return false;
    return compare(192,false,hybrid,final);
}

bool CheckFractionalBackground(bool affineCompanion=false,bool upperBackground=false)
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    if (!dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer())) return false;
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=false;

    auto& b=gpu.GPU2D_B;
    b.Enabled=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    b.DispCnt=(1u<<16)|(1u<<12)|16u|5u;
    b.LayerEnable=21;
    b.OBJEnable=true;
    b.BGCnt[0]=0x1005; // opaque text behind the indexed bitmap
    b.BGCnt[2]=0x0080;
    b.BGRotA[0]=b.BGRotD[0]=256;
    gpu.MapVRAM_CD(2,0x84);
    gpu.MapVRAM_CD(3,0x84);
    gpu.WritePalette<u16>(0x400,0x7fff);
    gpu.WritePalette<u16>(0x402,0x001f);
    gpu.WritePalette<u16>(0x404,0x7c00);
    if (upperBackground)
    {
        // The higher-priority affine BG is opaque on the right of these
        // same rows but transparent over the lower BG's diagonal contour.
        b.LayerEnable|=8;
        b.BGCnt[0]=0x1006;
        b.BGCnt[2]|=1;
        b.BGCnt[3]=0x0480;
        b.BGRotA[1]=b.BGRotD[1]=256;
        gpu.WritePalette<u16>(0x406,0x03ff);
        for (u32 row=0;row<32;++row)
            for (u32 x=72;x<112;++x) gpu.WriteVRAM_BBG<u8>(0x10000+row*128+x,3);
    }
    gpu.WritePalette<u16>(0x602,0x03e0);
    for (u32 row=0;row<32;++row)
        for (u32 x=0;x<=row;++x) gpu.WriteVRAM_BBG<u8>(row*128+x,1);
    for (u32 byte=0;byte<32;++byte) gpu.WriteVRAM_BBG<u8>(0x4000+byte,0x22);
    for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
    gpu.WriteOAM<u16>(0x400,8);
    gpu.WriteOAM<u16>(0x402,8);
    gpu.WriteOAM<u16>(0x404,0);
    if (affineCompanion)
    {
        b.BlendCnt=0x00bf; // Neutral DS brightness effect with every first target.
        b.EVY=0;
        gpu.WriteOAM<u16>(0x408,0x100|18u);
        gpu.WriteOAM<u16>(0x40a,52);
        gpu.WriteOAM<u16>(0x40c,0);
        gpu.WriteOAM<u16>(0x406,256);
        gpu.WriteOAM<u16>(0x40e,0);
        gpu.WriteOAM<u16>(0x416,0);
        gpu.WriteOAM<u16>(0x41e,256);
    }
    for (u32 byte=0;byte<32;++byte) gpu.WriteVRAM_BOBJ<u8>(byte,0x11);

    const auto frame=[&](RendererSettings::AffineAlphaReconstruction alpha,Pixels& native,Pixels& image) {
        settings.WholeScene2D.HybridAffineAlpha=alpha;
        renderer.SetRenderSettings(settings);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            b.BGXRefInternal[0]=0;
            b.BGYRefInternal[0]=y*256;
            b.BGXRefInternal[1]=0;
            b.BGYRefInternal[1]=y*256;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=512 || height!=384) return false;
        const auto* pixels=static_cast<const u32*>(bottom);
        image.assign(pixels,pixels+width*height);
        return true;
    };
    const auto check=[](bool passed,const char* reason) {
        if (!passed) std::fprintf(stderr,"Scanout fractional background: %s\n",reason);
        return passed;
    };
    using Alpha=RendererSettings::AffineAlphaReconstruction;
    Pixels native,binary,fractionalNative,fractional,restoredNative,restored;
    if (!frame(Alpha::NativeMask,native,binary) || !frame(Alpha::Bilinear,fractionalNative,fractional) ||
        !frame(Alpha::NativeMask,restoredNative,restored)) return false;
    if (!check(native==fractionalNative && restoredNative==native,"coverage changed the guest LCD") ||
        !check(restored==binary,"native mask setting did not restore binary coverage")) return false;
    const auto rgb=[&](u32 x,u32 y) { return fractional[y*512+x]&0xffffffu; };
    if (!check(rgb(80,40)==0x0000fbu && rgb(10,40)==0xfb0000u,"opaque and transparent plateaus lost their layers")) return false;
    if (upperBackground && !check(rgb(180,40)==0xfbfb00u,"higher affine BG lost its opaque ownership")) return false;
    for (u32 y=16;y<32;++y)
        for (u32 x=16;x<32;++x)
        {
            // The opaque interior must still fully hide the diagonal.
            // The bilinear sprite mask owns 3/4 of an edge and 9/16 of a
            // corner. Both layers behind it have zero green.
            const int edges=int(x==16 || x==31)+int(y==16 || y==31);
            const u32 mask=edges==1 ? (3*255+2)/4 : (9*255+8)/16;
            const u32 green6=(62*mask+127)/255;
            const u32 green8=(green6<<2)|(green6>>4);
            if (!check((binary[y*512+x]&0xffffffu)==0x00fb00u &&
                       (edges==0 ? rgb(x,y)==0x00fb00u : ((rgb(x,y)>>8)&255u)==green8),
                       "fractional background leaked through a higher-priority sprite")) return false;
        }
    for (u32 y=36;y<(affineCompanion ? 52u : 56u);++y)
        for (u32 x=y-2;x<y+4;++x)
            if (fractional[y*512+x]!=binary[y*512+x] && (rgb(x,y)&0xffu) && (rgb(x,y)>>16u))
                return true;
    return check(false,"no edge pixel combined the bitmap with its actual background underlay");
}

// Test cache admission without passing fabricated data to a Vulkan driver.
bool CheckPipelineCacheIdentity(VkPhysicalDeviceProperties gpu)
{
    const Vulkan::PipelineCacheIdentity original(gpu);
    const auto key = original.Key();
    auto sameKey = [&](const VkPhysicalDeviceProperties& props) {
        const auto other = Vulkan::PipelineCacheIdentity(props).Key();
        return key.Low == other.Low && key.High == other.High;
    };
    VkPipelineCacheHeaderVersionOne header{sizeof(header), VK_PIPELINE_CACHE_HEADER_VERSION_ONE,
                                            gpu.vendorID, gpu.deviceID, {}};
    std::memcpy(header.pipelineCacheUUID, gpu.pipelineCacheUUID, VK_UUID_SIZE);
    std::vector<u8> bytes(sizeof(header));
    std::memcpy(bytes.data(), &header, sizeof(header));
    if (!sameKey(gpu) || original.Accepts(bytes)) return false;
    bytes.push_back(1);
    if (!original.Accepts(bytes)) return false;
    // The Vulkan header has no driver version. A driver-only change must
    // select a separate disk key even if the UUID stays the same.
    auto changed = gpu;
    changed.driverVersion ^= 1;
    if (sameKey(changed)) return false;
    changed = gpu;
    changed.vendorID ^= 1;
    if (sameKey(changed) || Vulkan::PipelineCacheIdentity(changed).Accepts(bytes)) return false;
    changed = gpu;
    changed.deviceID ^= 1;
    if (sameKey(changed) || Vulkan::PipelineCacheIdentity(changed).Accepts(bytes)) return false;
    changed = gpu;
    changed.pipelineCacheUUID[0] ^= 1;
    if (sameKey(changed) || Vulkan::PipelineCacheIdentity(changed).Accepts(bytes)) return false;
    for (size_t i=0; i<sizeof(header); ++i)
    {
        bytes[i] ^= 1;
        if (original.Accepts(bytes)) return false;
        bytes[i] ^= 1;
    }
    return true;
}

bool CheckOrderedBackgroundCoverage()
{
    using S=RendererSettings;
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    S settings {};
    constexpr int scale=4;
    settings.ScaleFactor=scale;
    settings.VulkanSceneMode=S::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=S::GLScaleAlgorithm::Spline36;
    auto& policy=settings.WholeScene2D;
    policy.HybridCleanLegacyCandidate=policy.HybridStrictAffineHighRes=true;
    policy.HybridStrictAffineSourceEnhancement=policy.HybridStrictAffineTopTextBG=true;
    policy.HybridStrictAffineOpaqueAssemblies=false;
    policy.HybridAffineAlpha=S::AffineAlphaReconstruction::Bilinear;
    policy.HybridAffineSampling=S::AffineSampling::OutputGrid;
    renderer.SetRenderSettings(settings);

    auto& a=gpu.GPU2D_A;
    a.Enabled=a.OBJEnable=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    a.DispCnt=(1u<<16)|16u|(31u<<8);
    a.LayerEnable=31;
    gpu.MapVRAM_AB(0,0x81);
    gpu.MapVRAM_AB(1,0x82);
    // The affine sprite admits the reconstructed stack. Sample to its left.
    for (int i=0;i<128;++i) gpu.WriteOAM<u16>(8*i,0x200);
    gpu.WriteOAM<u16>(0,0x100|70);
    gpu.WriteOAM<u16>(2,0x8000|112);
    gpu.WriteOAM<u16>(6,216);
    gpu.WriteOAM<u16>(14,40);
    gpu.WriteOAM<u16>(22,u16(-40));
    gpu.WriteOAM<u16>(30,216);
    gpu.WritePalette<u16>(0x202,0x7fff);
    for (int i=0;i<512;++i) gpu.WriteVRAM_AOBJ<u8>(i,(i+i/4)%3?0x11:0);
    // Four equal checkerboard masks over blue. Red wins the priority tie,
    // green is next and both black layers still obscure the backdrop.
    gpu.WritePalette<u16>(0,0x7c00);
    gpu.WritePalette<u16>(2,0x001f);
    gpu.WritePalette<u16>(4,0x03e0);
    for (int i=0;i<4;++i)
    {
        a.BGCnt[i]=((16+i)<<8)|(i/2);
        for (int k=0;k<32*24;++k) gpu.WriteVRAM_ABG<u16>(0x8000+2048*i+2*k,i+1);
        for (int k=0;k<32;++k) gpu.WriteVRAM_ABG<u8>(32*(i+1)+k,(i+1)<<((k/4%2)*4));
    }
    for (bool brighten:{false,true})
    {
        a.BlendCnt=brighten?0xbf:0;
        a.EVY=8;
        for (int y=0;y<192;++y)
        {
            gpu.VCount=y;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int w,h;
        if (!renderer.GetPresentationFramebuffers(&top,&bottom,w,h) || w!=256*scale || h!=192*scale) return false;
        const auto& row=VulkanScanoutProbe::Inputs(renderer).Rows[80].Engines[0];
        if (!(row.StackOptions&VulkanScanoutLayout::OrderedCoverage)) return false;
        // At equal coverage a, the red, green and blue weights must be
        // a, a*(1-a) and (1-a)^4. Account for rounding red to RGB6 by
        // testing the full interval of possible a values for that red.
        const int base=brighten?32:0, range=brighten?31:62;
        bool partial=false;
        for (int x=32*scale;x<40*scale;++x)
        {
            const u32 rgb=static_cast<const u32*>(top)[80*scale*w+x];
            const int r=int((rgb>>18)&63)-base, g=int((rgb>>10)&63)-base, b=int((rgb>>2)&63)-base;
            const double lo=std::max(0.0,(r-0.5)/range), hi=std::min(1.0,(r+0.5)/range);
            const auto green=[&](double a){return range*a*(1-a);};
            const auto blue=[&](double a){double t=(1-a)*(1-a);return range*t*t;};
            if (lo>hi || g+0.5<std::min(green(lo),green(hi)) || g-0.5>green(std::clamp(0.5,lo,hi)) ||
                b+0.5<blue(hi) || b-0.5>blue(lo))
                return std::fprintf(stderr,"Ordered BG coverage at %d (brighten %d): %d %d %d\n",x,brighten,r,g,b),false;
            partial|=r>0 && g>0 && b>0;
        }
        if (!partial) return false;
    }
    return true;
}

bool CheckIndependentPaneSprites()
{
    using S=RendererSettings;
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    S settings {};
    constexpr int scale=4;
    settings.ScaleFactor=scale;
    settings.VulkanSceneMode=S::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=S::GLScaleAlgorithm::Spline36;
    auto& policy=settings.WholeScene2D;
    policy.HybridCleanLegacyCandidate=true;
    policy.HybridStrictAffineHighRes=policy.HybridStrictAffineSourceEnhancement=true;
    policy.HybridAffineAlpha=S::AffineAlphaReconstruction::Bilinear;
    policy.HybridAffineSampling=S::AffineSampling::OutputGrid;
    renderer.SetRenderSettings(settings);

    TestScenes::SetupIndependentPaneSprites(gpu);
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    auto frame=[&](int x,int y,Pixels& icon) {
        gpu.WriteOAM<u16>(8,0x100|y);
        gpu.WriteOAM<u16>(10,0x8000|x);
        renderer.Start3DRendering();
        for (int line=0;line<192;++line)
        {
            gpu.VCount=line;
            renderer.DrawSprites(line);
            renderer.DrawScanline(line);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int w,h;
        if (!renderer.GetPresentationFramebuffers(&top,&bottom,w,h) || w!=256*scale || h!=192*scale) return false;
        icon.clear();
        for (int row=64*scale;row<96*scale;++row)
        {
            const auto* first=static_cast<const u32*>(top)+row*w+32*scale;
            icon.insert(icon.end(),first,first+32*scale);
        }
        return true;
    };
    Pixels reference,current;
    if (!frame(128,64,reference)) return false;
    // Cross the old width and area limits, then expose 3D in the gap.
    if (!frame(129,64,current) || current!=reference ||
        !frame(128,80,current) || current!=reference ||
        !frame(128,81,current) || current!=reference) return false;
    gpu.WriteVRAM_ABG<u16>(0x8000+2*(9*32+10),0);
    if (!frame(128,64,current) || current!=reference) return false;
    // Only the right icon loses its proof. The left must retain every pixel.
    constexpr u32 underOther=0x8000+2*(9*32+17);
    gpu.WriteVRAM_ABG<u16>(underOther,0);
    if (!frame(128,64,current) || current!=reference) return false;
    gpu.WriteVRAM_ABG<u16>(underOther,1);

    // A hole under the measured icon must still give the normal fallback.
    // Verify that the opaque control actually exercised enhancement.
    constexpr u32 underIcon=0x8000+2*(9*32+5);
    gpu.WriteVRAM_ABG<u16>(underIcon,0);
    Pixels hole;
    if (!frame(128,64,hole)) return false;
    // A hole under either end of an overlapping pair vetoes both icons.
    Pixels overlap;
    if (!frame(48,64,overlap)) return false;
    policy.HybridStrictAffineHighRes=policy.HybridStrictAffineSourceEnhancement=false;
    renderer.SetRenderSettings(settings);
    if (!frame(48,64,current) || current!=overlap ||
        !frame(128,64,current) || current!=hole) return false;
    gpu.WriteVRAM_ABG<u16>(underIcon,1);
    return frame(128,64,current) && current!=reference;
}

bool CheckAffineSpriteOverFractionalBackground()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    constexpr u32 scale=4, width=256*scale, height=192*scale;
    RendererSettings settings {};
    settings.ScaleFactor=scale;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    settings.WholeScene2D.HybridAffineSampling=RendererSettings::AffineSampling::OutputGrid;
    renderer->SetRenderSettings(settings);

    auto& b=gpu.GPU2D_B;
    b.Enabled=b.OBJEnable=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    b.DispCnt=(1u<<16)|(1u<<12)|16u|5u;
    b.LayerEnable=20;
    b.BGCnt[2]=0x0081; // Blue indexed affine BG, priority 1, over black.
    b.BGRotA[0]=b.BGRotD[0]=256;
    gpu.MapVRAM_CD(2,0x84);
    gpu.MapVRAM_CD(3,0x84);
    gpu.WritePalette<u16>(0x400,0);
    gpu.WritePalette<u16>(0x602,0x001f);
    for (u32 y=0;y<32;++y)
        for (u32 x=0;x<32;++x) gpu.WriteVRAM_BBG<u8>(128*y+x,1);
    for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
    gpu.WriteOAM<u16>(0x400,0x100|16u);
    gpu.WriteOAM<u16>(0x404,0); // Red affine OBJ, priority 0.
    gpu.WriteOAM<u16>(0x406,256);
    gpu.WriteOAM<u16>(0x41e,256);
    for (u32 byte=0;byte<32;++byte)
        gpu.WriteVRAM_BOBJ<u8>(byte,byte%4<2 ? 0x11 : 0);

    const auto frame=[&](u16 spriteX,u16 bgColor,Pixels& native,Pixels& image) {
        gpu.WriteOAM<u16>(0x402,spriteX);
        gpu.WritePalette<u16>(0x402,bgColor);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            b.BGXRefInternal[0]=0;
            b.BGYRefInternal[0]=y*256;
            renderer->DrawSprites(y);
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
        void *top,*bottom;
        int w,h;
        if (!ReadLCD(*renderer,native) || !renderer->GetPresentationFramebuffers(&top,&bottom,w,h) ||
            w!=width || h!=height) return false;
        const auto* pixels=static_cast<const u32*>(bottom);
        image.assign(pixels,pixels+width*height);
        return true;
    };
    Pixels bgNative,bg,objNative,obj,mixedNative,mixed,restoredNative,restored;
    // Move the sprite out of the witness, or set the BG color to black. Both
    // controls keep the same geometry path and isolate one color contribution.
    if (!frame(64,0x7c00,bgNative,bg) || !frame(28,0,objNative,obj) ||
        !frame(28,0x7c00,mixedNative,mixed) || !frame(28,0x7c00,restoredNative,restored)) return false;
    if (mixed!=restored || mixedNative!=restoredNative) return false;
    u32 overlap=0;
    for (u32 y=18*scale;y<22*scale;++y)
        for (u32 x=30*scale;x<34*scale;++x)
        {
            const u32 i=y*width+x;
            const int red=(obj[i]>>18u)&63u, blue=(bg[i]>>2u)&63u;
            if (red<=2 || red>=60 || blue<=2 || blue>=60) continue;
            ++overlap;
            const int mixedRed=(mixed[i]>>18u)&63u, mixedBlue=(mixed[i]>>2u)&63u;
            const int expectedBlue=(blue*(62-red)+31)/62;
            if (mixedRed!=red || std::abs(mixedBlue-expectedBlue)>1)
            {
                std::fprintf(stderr,"Scanout affine overlap at %u,%u: expected R=%d B=%d, got R=%d B=%d (BG alone B=%d)\n",
                    x,y,red,expectedBlue,mixedRed,mixedBlue,blue);
                return false;
            }
        }
    if (!overlap)
    {
        std::fputs("Scanout affine overlap exercised no coincident fractional BG/OBJ samples\n",stderr);
        return false;
    }
    return true;
}

bool CheckFractionalTextOverBlendedBackground(bool affineOverlap=false)
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=true;

    auto& b=gpu.GPU2D_B;
    b.Enabled=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    b.DispCnt=(1u<<16)|5u;
    b.LayerEnable=5;
    b.BGCnt[0]=0xf04; // 4bpp text tile at 0x4000, map at 0x7800, priority 0.
    b.BGCnt[2]=0x2081; // Wrapped indexed bitmap behind the title.
    b.BGRotA[0]=b.BGRotD[0]=256;
    b.BlendCnt=0x2044; // BG2 blends with the green backdrop. BG0 does not blend.
    b.EVA=b.EVB=8;
    gpu.MapVRAM_CD(2,0x84);
    gpu.WritePalette<u16>(0x400,0x03e0);
    gpu.WritePalette<u16>(0x402,0x001f);
    gpu.WritePalette<u16>(0x404,0x7c00);
    for (u32 byte=0;byte<128*128;++byte)
        gpu.WriteVRAM_BBG<u8>(byte,2);
    for (u32 y=0;y<8;++y)
        for (u32 x=0;x<8;x+=2)
            gpu.WriteVRAM_BBG<u8>(0x4000+y*4+x/2,u8((x<=y ? 1u : 0u)|(x+1<=y ? 16u : 0u)));
    if (affineOverlap)
    {
        // A red tilemap hides two overlapping paletted affine sprites. A
        // partial sign edge must reveal both, not just the first sprite or
        // the independently blended background underneath the stack.
        b.DispCnt|=(1u<<12)|16u;
        b.LayerEnable|=16;
        b.OBJEnable=true;
        gpu.MapVRAM_CD(3,0x84);
        gpu.WritePalette<u16>(0x400,0);
        gpu.WritePalette<u16>(0x404,0);
        gpu.WritePalette<u16>(0x602,0x03e0);
        gpu.WritePalette<u16>(0x604,0x7c00);
        for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
        gpu.WriteOAM<u16>(0x400,0x100);
        gpu.WriteOAM<u16>(0x402,0);
        gpu.WriteOAM<u16>(0x404,0x400);
        gpu.WriteOAM<u16>(0x408,0x100);
        gpu.WriteOAM<u16>(0x40a,0);
        gpu.WriteOAM<u16>(0x40c,0x401);
        gpu.WriteOAM<u16>(0x406,256);
        gpu.WriteOAM<u16>(0x40e,0);
        gpu.WriteOAM<u16>(0x416,0);
        gpu.WriteOAM<u16>(0x41e,256);
        for (u32 y=0;y<8;++y)
            for (u32 x=0;x<8;x+=2)
                gpu.WriteVRAM_BOBJ<u8>(y*4+x/2,u8((x<=y ? 1u : 0u)|(x+1<=y ? 16u : 0u)));
        for (u32 byte=32;byte<64;++byte) gpu.WriteVRAM_BOBJ<u8>(byte,0x22);
    }

    bool gradient=false;
    const auto frame=[&](RendererSettings::AffineAlphaReconstruction alpha,Pixels& native,Pixels& image,bool varyTransform=false) {
        settings.WholeScene2D.HybridAffineAlpha=alpha;
        renderer.SetRenderSettings(settings);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            if (gradient)
                gpu.WritePalette<u16>(0x400,y<176 ? u16(1+y/4) : u16(0x03e0));
            if (varyTransform) b.BGRotA[0]=(y&1u) ? 192 : 256;
            b.BGXRefInternal[0]=0;
            b.BGYRefInternal[0]=y*256;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=512 || height!=384) return false;
        const auto* pixels=static_cast<const u32*>(bottom);
        image.assign(pixels,pixels+width*height);
        return true;
    };
    using Alpha=RendererSettings::AffineAlphaReconstruction;
    Pixels native,binary,enhancedNative,enhanced;
    if (!frame(Alpha::NativeMask,native,binary) || !frame(Alpha::Bilinear,enhancedNative,enhanced)) return false;
    const auto check=[](bool passed,const char* reason) {
        if (!passed) std::fprintf(stderr,"Scanout text coverage: %s\n",reason);
        return passed;
    };
    if (!check(native==enhancedNative,"presentation coverage changed the native LCD")) return false;
    if (affineOverlap)
    {
        for (u32 y=2;y<13;++y)
            for (u32 x=2;x<13;++x)
            {
                const u32 base=binary[y*512+x]&0xffffffu, color=enhanced[y*512+x]&0xffffffu;
                const u32 red=color>>16u, green=(color>>8u)&255u, blue=color&255u;
                if (base==0xfb0000u && red && green && blue)
                    return true;
            }
        return check(false,"text edge lost one or both of the overlapping affine sprites");
    }
    if (!check(binary[11*512+3]==enhanced[11*512+3] && binary[3*512+11]==enhanced[3*512+11],
               "coverage changed the opaque or transparent plateau") ||
        !check((binary[11*512+3]&0xffffffu)==0xfb0000u && (binary[3*512+11]&0xffffffu)==0x007d7du,
               "fixture did not produce a red title over a green/blue blend")) return false;
    u32 edge=0;
    for (u32 y=2;y<13;++y)
        for (u32 x=2;x<13;++x)
        {
            const u32 base=binary[y*512+x]&0xffffffu, color=enhanced[y*512+x]&0xffffffu;
            if (base!=0xfb0000u || color==base) continue;
            const u32 green=(color>>8u)&255u, blue=color&255u;
            if ((color>>16u) && green && green==blue) ++edge;
        }
    if (!check(edge!=0,"text edge did not reveal the lower layer's completed alpha blend")) return false;

    // A changing backdrop is visible through BG2's blend, but the same
    // palette entry is transparent in BG0. Pinning a full tilemap per
    // band used to exhaust the cache and leave the last glyphs unfiltered.
    gradient=true;
    Pixels gradientNative,gradientBinary,gradientCheck,gradientImage;
    if (!frame(Alpha::NativeMask,gradientNative,gradientBinary) ||
        !frame(Alpha::Bilinear,gradientCheck,gradientImage)) return false;
    gradient=false;
    if (!check(gradientNative==gradientCheck && gradientNative!=native,
               "gradient changed native ownership or failed to reach the LCD") ||
        !check(gradientImage[3*512+11]!=enhanced[3*512+11],
               "reusing the glyphs froze the visible backdrop") ||
        !check(std::equal(gradientImage.begin()+352*512,gradientImage.end(),enhanced.begin()+352*512),
               "scanline backdrop revisions displaced the last filtered glyphs")) return false;

    // Move the red text tiles behind a transformed BG. BG1 alone blends
    // against the green backdrop, and a blue stripe on BG2 occludes it.
    b.DispCnt=(1u<<16)|2u;
    b.LayerEnable=6;
    b.BGCnt[1]=0xf07;
    b.BGCnt[2]=0x2101;
    b.BGRotA[0]=192;
    b.BlendCnt=0x2042;
    b.EVB=16;
    for (u32 i=0;i<64;++i) gpu.WriteVRAM_BBG<u8>(i,i>=48 ? 2 : 0);
    for (u32 i=0;i<256;++i) gpu.WriteVRAM_BBG<u8>(0x800+i,0);
    Pixels skyNative,sky,filteredNative,filtered;
    if (!frame(Alpha::NativeMask,skyNative,sky) || !frame(Alpha::Bilinear,filteredNative,filtered)) return false;
    if (!check(skyNative==filteredNative,"filtered backdrop changed the native LCD") ||
        !check((filtered[9*512+1]&0xffffffu)==0x7dfb00u && (filtered[512+11]&0xffffffu)==0x00fb00u,
               "text over backdrop changed the blend coefficients or transparent plateau") ||
        !check((filtered[13*512+3]&0xffffffu)==0x0000fbu,"backmost text leaked through the affine layer"))
        return false;
    bool partial=false;
    for (u32 y=2;y<10;++y)
        for (u32 x=2;x<12;++x)
        {
            const u32 index=y*512+x;
            const u32 red=(filtered[index]>>16)&255u;
            if (!check(red<=125 && (filtered[index]&0xffffu)==0xfb00u,
                       "text coverage must interpolate the completed blend with the backdrop")) return false;
            partial|=red>0 && red<125 && filtered[index]!=sky[index];
        }
    if (!check(partial,"blended text behind affine art still uses nearest sampling")) return false;

    // A competing second target invalidates the backdrop-only proof.
    b.BlendCnt|=0x0400;
    Pixels otherNative,other;
    if (!frame(Alpha::Bilinear,otherNative,other)) return false;
    if (!check(otherNative==skyNative && other==sky,"unproven text blend changed the backdrop")) return false;

    // The same tilemap on BG0 must keep its coverage even where BG2
    // crosses 1:1. Each row of the occluding stripe is constant in X.
    b.LayerEnable=5;
    b.BGCnt[0]=b.BGCnt[1];
    b.BlendCnt=0x2041;
    Pixels variedNative,varied;
    if (!frame(Alpha::Bilinear,variedNative,varied,true)) return false;
    if (!check(variedNative==filteredNative && varied==filtered,
               "blended text coverage depends on BG number or the other layer's scanline transform")) return false;

    // A normal OBJ ties BG0 at priority 3, so it is in front of the
    // blended tiles but behind the opaque stripe on the affine layer.
    gpu.MapVRAM_CD(3,0x84);
    gpu.WritePalette<u16>(0x602,0x7fff);
    for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
    gpu.WriteOAM<u16>(0x400,0);
    gpu.WriteOAM<u16>(0x402,0);
    gpu.WriteOAM<u16>(0x404,3u<<10);
    for (u32 y=0;y<8;++y)
        for (u32 x=0;x<8;x+=2)
            gpu.WriteVRAM_BOBJ<u8>(y*4+x/2,u8((x<=y ? 1u : 0u)|(x+1<=y ? 16u : 0u)));
    b.DispCnt|=1u<<12;
    b.LayerEnable|=16;
    b.OBJEnable=true;
    Pixels spriteNative,spriteBinary,smoothedNative,smoothed;
    if (!frame(Alpha::NativeMask,spriteNative,spriteBinary) ||
        !frame(Alpha::Bilinear,smoothedNative,smoothed)) return false;
    if (!check(spriteNative==smoothedNative,"ordinary OBJ filtering changed the native LCD") ||
        !check((smoothed[9*512+1]&0xffffffu)==0xfbfbfbu && (smoothed[13*512+3]&0xffffffu)==0x0000fbu,
               "ordinary OBJ lost priority or inherited the background blend")) return false;
    for (u32 y=2;y<10;++y)
        for (u32 x=2;x<12;++x)
        {
            const u32 index=y*512+x;
            const u32 blue=smoothed[index]&255u;
            if (blue>0 && blue<251 && smoothed[index]!=spriteBinary[index]) return true;
        }
    return check(false,"ordinary OBJ over a blended backdrop retained nearest coverage");
}

bool CheckStationaryTextStackOverDarkenedAffine(bool expanded)
{
    RestoreWideView restore;
    if (expanded) WideMelon::Configure(384,WideMelon::Both,288,true,false,true,4,3,150);
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    auto& b=gpu.GPU2D_B;
    b.Enabled=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    b.DispCnt=(1u<<16)|5u;
    b.LayerEnable=7;
    b.BGCnt[0]=0x0e04; // Text, tiles at 0x4000 and map at 0x7000.
    b.BGCnt[1]=0x0f08; // Same priority but behind BG0, tiles at 0x8000.
    b.BGCnt[2]=0x2081; // Wrapped indexed bitmap behind both UI planes.
    b.BGRotA[0]=b.BGRotD[0]=192;
    b.BlendCnt=0xc4; // Darken BG2 only.
    b.EVY=8;
    gpu.MapVRAM_CD(2,0x84);
    for (u32 byte=0;byte<128*128;++byte) gpu.WriteVRAM_BBG<u8>(byte,4);
    gpu.WritePalette<u16>(0x402,0x001f); // Red glyph.
    gpu.WritePalette<u16>(0x404,0x03e0); // Green button.
    gpu.WritePalette<u16>(0x406,0x7c00); // Blue button.
    gpu.WritePalette<u16>(0x408,0x7fff); // White background, then darkened.
    gpu.WriteVRAM_BBG<u16>(0x7000,1);
    gpu.WriteVRAM_BBG<u16>(0x7800,1);
    for (u32 y=0;y<8;++y)
        for (u32 x=0;x<8;x+=2)
        {
            gpu.WriteVRAM_BBG<u8>(0x4020+y*4+x/2,u8((x<=y ? 1u : 0u)|(x+1<=y ? 16u : 0u)));
            gpu.WriteVRAM_BBG<u8>(0x8020+y*4+x/2,x<=2 ? 0x22 : 0x33);
        }
    const auto frame=[&](bool text,Pixels& native,Pixels& scaled) {
        native.clear();
        settings.WholeScene2D.HybridStrictAffineTopTextBG=text;
        renderer->SetRenderSettings(settings);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            b.BGYRefInternal[0]=y*192u;
            renderer->DrawSprites(y);
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(*renderer,native) || !renderer->GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=(expanded ? 768 : 512) || height!=(expanded ? 576 : 384)) return false;
        const auto* pixels=static_cast<const u32*>(bottom);
        // Expanded view adds margins around the original filtered LCD.
        scaled.resize(512*384);
        pixels+=((height-384)/2)*width+(width-512)/2;
        for (u32 y=0;y<384;++y)
            std::copy_n(pixels+y*width,512,scaled.data()+y*512);
        return true;
    };
    Pixels native,binary,otherNative,enhanced;
    if (!frame(false,native,binary) || !frame(true,otherNative,enhanced)) return false;
    bool softenedGlyph=false, softenedButton=false;
    for (u32 y=2;y<14;++y)
        for (u32 x=2;x<14;++x)
        {
            const u32 base=binary[y*512+x]&0xffffffu, color=enhanced[y*512+x]&0xffffffu;
            const u32 r=color>>16u, g=(color>>8u)&255u, b=color&255u;
            if (base==0xfb0000u && r && (g || b)) softenedGlyph=true;
            if ((base==0x00fb00u || base==0x0000fbu) && !r && g && b) softenedButton=true;
        }
    if (!softenedGlyph || !softenedButton || native!=otherNative ||
        binary[30*512+30]!=enhanced[30*512+30] || (enhanced[30*512+30]&0xffffffu)!=0x7d7d7du)
    {
        std::fprintf(stderr,"Text stack lost glyph coverage (%d), button colour (%d) or independent darkening (%08x -> %08x)\n",
            softenedGlyph,softenedButton,binary[30*512+30],enhanced[30*512+30]);
        return false;
    }
    // Transparent corners of a lower button expose the darkened background,
    // even when an entirely transparent part of the glyph plane is in front.
    gpu.WriteVRAM_BBG<u16>(0x7802,2);
    for (u32 y=0;y<8;++y)
        for (u32 x=0;x<8;x+=2)
            gpu.WriteVRAM_BBG<u8>(0x8040+y*4+x/2,u8((x<=y ? 2u : 0u)|(x+1<=y ? 32u : 0u)));
    if (!frame(false,native,binary) || !frame(true,otherNative,enhanced) || native!=otherNative) return false;
    bool softEdge=false;
    for (u32 y=2;y<14;++y)
        for (u32 x=18;x<30;++x)
        {
            const u32 color=enhanced[y*512+x]&0xffffffu;
            const u32 r=color>>16u, g=(color>>8u)&255u, blue=color&255u;
            if (r && r<125 && r==blue && g>125 && g<251) softEdge=true;
        }
    if (!softEdge) return std::fprintf(stderr,"Lower text plane lost fractional coverage\n"),false;
    gpu.WriteVRAM_BBG<u16>(0x7802,0);
    // A stationary HUD over the scrolling, darkened map uses an ordinary
    // OBJ layer. Its first visible line also introduces the OBJ VRAM bank.
    gpu.MapVRAM_CD(3,0x84);
    b.DispCnt|=1u<<12;
    b.LayerEnable|=16;
    b.OBJEnable=true;
    for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
    const auto restoreHUD=[&]() {
        gpu.WritePalette<u16>(0x602,0x001f);
        gpu.WriteOAM<u16>(0x400,32);
        gpu.WriteOAM<u16>(0x402,24);
        gpu.WriteOAM<u16>(0x404,0);
        for (u32 y=0;y<8;++y)
            for (u32 x=0;x<8;x+=2)
                gpu.WriteVRAM_BOBJ<u8>(y*4+x/2,u8((x<=y ? 1u : 0u)|(x+1<=y ? 16u : 0u)));
    };
    restoreHUD();
    const auto initial=renderer->GetOrdinarySpriteReconstructionCount();
    const auto draw=[&](u32 builds) {
        if (!frame(true,otherNative,enhanced)) return false;
        const auto actual=renderer->GetOrdinarySpriteReconstructionCount()-initial;
        if (actual==builds) return true;
        std::fprintf(stderr,"Ordinary sprite reconstruction count %u, expected %u\n",unsigned(actual),builds);
        return false;
    };
    const auto pixel=[&](u32 x,u32 y) { return enhanced[y*512+x]&0xffffffu; };
    const auto hudCheck=[](bool passed,const char* reason) {
        if (!passed) std::fprintf(stderr,"Ordinary sprite layer: %s\n",reason);
        return passed;
    };
    if (!draw(1)) return false;
    bool softened=false;
    for (u32 y=64;y<80;++y)
        for (u32 x=48;x<64;++x)
        {
            const u32 color=pixel(x,y);
            softened|=(color>>16)>125 && (color>>16)<251 && (color&255u)>0;
        }
    if (!hudCheck(softened && pixel(52,75)==0xfb0000u,
        "missing coverage or opaque red interior")) return false;
    const auto original=otherNative;
    const auto first=enhanced;
    if (!draw(1) || !hudCheck(enhanced==first && otherNative==original,
        "unchanged HUD changed after reuse")) return false;
    if (expanded) return true;
    b.EVY=0;
    if (!draw(1) || !hudCheck(pixel(52,75)==0xfb0000u && pixel(70,75)==0xfbfbfbu,
        "background brightness changed the HUD")) return false;
    b.EVY=8;
    gpu.WritePalette<u16>(0x602,0x03e0);
    if (!draw(2) || !hudCheck(pixel(52,75)==0x00fb00u,
        "palette update missing")) return false;
    gpu.WriteOAM<u16>(0x402,40);
    if (!draw(3) || !hudCheck(pixel(52,75)==0x7d7d7du && pixel(84,75)==0x00fb00u,
        "OAM movement left stale pixels")) return false;
    for (u32 i=0;i<32;++i) gpu.WriteVRAM_BOBJ<u8>(i,0);
    if (!draw(4) || !hudCheck(pixel(84,75)==0x7d7d7du,
        "tile update missing")) return false;
    // Restore the original input with a binary mask. This must only
    // change presentation and must not require any new sprite plane.
    restoreHUD();
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::NativeMask;
    if (!draw(4) || !hudCheck(otherNative==original && enhanced!=first,
        "native mask or native LCD mismatch")) return false;

    // An affine icon can switch the whole display to layer reconstruction.
    // BG1's two-colour button is well outside the icon, behind a transparent
    // part of BG0. It must still receive the selected tile filter there.
    b.DispCnt=(1u<<16)|(1u<<12);
    b.LayerEnable=16|3;
    b.BlendCnt=0xff;
    b.EVY=1;
    gpu.WriteOAM<u16>(0x400,0x100|96);
    gpu.WriteOAM<u16>(0x402,160);
    gpu.WriteOAM<u16>(0x406,192);
    gpu.WriteOAM<u16>(0x40e,64);
    gpu.WriteOAM<u16>(0x416,u16(-64));
    gpu.WriteOAM<u16>(0x41e,192);
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    Pixels unfiltered,filtered,guest,repeat;
    if (!frame(false,guest,unfiltered) || !frame(true,otherNative,filtered) ||
        !hudCheck(guest==otherNative,"companion tile filter changed native pixels")) return false;
    bool filteredButton=false;
    for (u32 y=2;y<6;++y)
        for (u32 x=6;x<10;++x)
        {
            const u32 i=y*512+x, color=filtered[i]&0xffffffu;
            filteredButton|=filtered[i]!=unfiltered[i] && !(color>>16) && (color&0xff00u) && (color&255u);
        }
    if (!hudCheck(filteredButton,"distant affine sprite left the lower tile background unfiltered")) return false;
    bool partial=false;
    for (u32 y=2;y<14;++y)
        for (u32 x=2;x<14;++x)
        {
            const u32 color=filtered[y*512+x]&0xffffffu;
            partial|=(color>>16)!=0 && (color&0xffffu)!=0;
        }
    if (!hudCheck(partial,"tile outlines still use native coverage")) return false;
    b.EVY=16;
    if (!frame(true,otherNative,repeat) || !hudCheck(std::all_of(repeat.begin(),repeat.end(),
        [](u32 pixel) { return !(pixel&0xffffffu); }),"tile edge leaked colour at full darkening")) return false;
    b.EVY=1;
    gpu.WriteOAM<u16>(0x400,0x200);
    if (!frame(true,otherNative,repeat) || !hudCheck(otherNative!=guest,"affine sprite fixture is invisible")) return false;
    gpu.WriteOAM<u16>(0x400,0x100|96);
    if (!frame(true,otherNative,repeat) || !hudCheck(guest==otherNative && filtered==repeat,
        "tile background did not survive the affine sprite transition")) return false;

    // A front text panel crosses a lower-priority shadow. The shadow
    // must blend with the green tile before the red edge covers it.
    const auto lowerControl=b.BGCnt[1];
    b.BGCnt[1]|=3;
    b.BlendCnt=0x1f9f;
    b.EVY=0;
    b.EVA=b.EVB=8;
    gpu.WritePalette<u16>(0x604,0);
    for (u32 i=0;i<32;++i)
    {
        gpu.WriteVRAM_BOBJ<u8>(32+i,0x22);
        gpu.WriteVRAM_BBG<u8>(0x8040+i,0x22);
    }
    gpu.WriteVRAM_BBG<u16>(0x7800,2);
    if (!frame(true,guest,filtered)) return false;
    gpu.WriteOAM<u16>(0x408,0x400);
    gpu.WriteOAM<u16>(0x40a,64);
    gpu.WriteOAM<u16>(0x40c,0x401);
    if (!frame(true,otherNative,repeat)) return false;
    for (u32 y=2;y<14;++y)
        if (!hudCheck(std::equal(filtered.begin()+y*512+2,filtered.begin()+y*512+14,repeat.begin()+y*512+2),
            "distant translucent sprite changed the panel edge")) return false;
    gpu.WriteOAM<u16>(0x40a,0);
    if (!frame(false,guest,unfiltered) || !frame(true,otherNative,enhanced) ||
        !hudCheck(guest==otherNative,"shadow edge enhancement changed native pixels")) return false;
    bool shadowEdge=false;
    for (u32 y=3;y<13;++y)
        for (u32 x=3;x<13;++x)
        {
            const u32 p=filtered[y*512+x], q=pixel(x,y);
            const int r=(p>>16)&255, g=(p>>8)&255;
            if (r<20 || g<20) continue;
            shadowEdge=true;
            if (!hudCheck(int(q>>16)==r && std::abs(2*int((q>>8)&255)-g)<=6,
                "panel edge used a raw or double-blended shadow")) return false;
        }
    if (!hudCheck(shadowEdge && pixel(3,12)==0xfb0000u && pixel(12,3)==0x007d00u,
        "missing fractional edge, foreground, or half-strength shadow")) return false;
    // OBJ wins a tie. Its material applies to the red glyph too.
    gpu.WriteOAM<u16>(0x40c,1);
    if (!frame(true,otherNative,enhanced) || !hudCheck(pixel(3,12)==0x7d0000u,
        "front text incorrectly covered a same-priority shadow")) return false;
    gpu.WriteOAM<u16>(0x408,0x200);
    gpu.WriteVRAM_BBG<u16>(0x7800,1);
    b.BGCnt[1]=lowerControl;
    b.EVY=1;

    // A transformed icon elsewhere on the LCD must not change the filter
    // on a blended tile panel. Both backgrounds are second targets and
    // the red glyph blends with the button, never with OBJ.
    b.BlendCnt=0x0341;
    b.EVA=10;
    b.EVB=6;
    settings.WholeScene2D.HybridStrictAffineHighRes=false;
    if (!frame(true,guest,unfiltered)) return false;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    if (!frame(true,otherNative,filtered) || !hudCheck(guest==otherNative,
        "affine enhancement changed guest alpha composition")) return false;
    if (!hudCheck(std::equal(filtered.begin(),filtered.begin()+64*512,unfiltered.begin()),
        "affine icon changed the filtered BG-to-BG blend")) return false;
    bool changedIcon=false;
    for (u32 y=192;y<208;++y)
        for (u32 x=320;x<336;++x)
            changedIcon|=filtered[y*512+x]!=unfiltered[y*512+x];
    if (!hudCheck(changedIcon,"blended panel disabled affine icon enhancement")) return false;
    gpu.WriteOAM<u16>(0x400,0x200);
    if (!frame(true,otherNative,repeat) || !hudCheck(guest!=otherNative &&
        std::equal(filtered.begin(),filtered.begin()+64*512,repeat.begin()),
        "blended panel changed when the affine icon disappeared")) return false;

    // A grid-aligned affine sprite ends at row 14. Row 15 supplies the
    // transparent contour tap. The next blended panel starts at row 16.
    gpu.WriteOAM<u16>(0x400,0x100|7);
    gpu.WriteOAM<u16>(0x402,0);
    gpu.WriteOAM<u16>(0x406,256);
    gpu.WriteOAM<u16>(0x40e,0);
    gpu.WriteOAM<u16>(0x416,0);
    gpu.WriteOAM<u16>(0x41e,256);
    gpu.WriteVRAM_BBG<u16>(0x7080,1);
    gpu.WriteVRAM_BBG<u16>(0x7880,1);
    settings.WholeScene2D.HybridStrictAffineHighRes=false;
    if (!frame(true,guest,unfiltered)) return false;
    settings.WholeScene2D.HybridStrictAffineHighRes=true;
    if (!frame(true,otherNative,filtered) || !hudCheck(guest==otherNative &&
        !std::equal(filtered.begin()+14*512,filtered.begin()+30*512,unfiltered.begin()+14*512),
        "aligned affine icon lost enhancement or changed guest pixels")) return false;
    if (!hudCheck(std::equal(filtered.begin()+32*512,filtered.end(),unfiltered.begin()+32*512),
        "affine patch spilled onto the adjacent blended panel")) return false;
    gpu.WriteOAM<u16>(0x400,0x200);
    gpu.WriteVRAM_BBG<u16>(0x7080,0);
    gpu.WriteVRAM_BBG<u16>(0x7880,0);

    // A live 3D LCD runs the paired Hybrid compositor. The other LCD
    // has ordinary text over two blending tilemaps, with no affine art.
    // Fractional text coverage must not select a different final image.
    auto& a=gpu.GPU2D_A;
    gpu.GPU3D.SetEnabled(true,true);
    a.Enabled=true;
    a.DispCnt=0x10108;
    a.LayerEnable=1;
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    renderer->Start3DRendering();
    b.DispCnt=0x10f00;
    b.LayerEnable=15;
    b.BGCnt[2]=0x0202;
    b.BGCnt[3]=0x0303;
    b.BlendCnt=0x0844;
    for (u32 i=0;i<32;++i)
    {
        gpu.WriteVRAM_BBG<u8>(i,0x22);
        gpu.WriteVRAM_BBG<u8>(32+i,0x33);
    }
    for (u32 i=0;i<768;++i)
    {
        gpu.WriteVRAM_BBG<u16>(0x1000+2*i,0);
        gpu.WriteVRAM_BBG<u16>(0x1800+2*i,1);
    }
    if (!frame(false,guest,unfiltered) || !frame(true,otherNative,filtered) ||
        !hudCheck(renderer->GetHybridEndpointScreens()==1 && (renderer->GetHybridFallbackScreens()&2),
            "missing live 3D or completed 2D control") ||
        !hudCheck(guest==otherNative && filtered==unfiltered,
            "fractional text selected an unfiltered Hybrid companion LCD")) return false;
    return true;
}

bool CheckIndependentNativePresentation()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.WholeScene2D.FinalUpscaleRender3DNative=true;
    settings.WholeScene2D.HybridStrictAffineHighRes=false;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    auto& a=gpu.GPU2D_A;
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    a.Enabled=true;
    a.DispCnt=(1u<<16)|8u;
    a.LayerEnable=1;
    gpu.MapVRAM_CD(2,0x80);
    gpu.GPU3D.SetEnabled(true,true);
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    for (auto& vertex : vertices) vertex.HiresPosition[0]+=5;
    const auto frame=[&](Pixels& native,Pixels& image) {
        renderer->Start3DRendering();
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
        void *top,*bottom;
        int width,height;
        if (!ReadLCD(*renderer,native) || !renderer->GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=512 || height!=384) return false;
        const auto* pixels=static_cast<const u32*>(top);
        image.assign(pixels,pixels+width*height);
        return true;
    };
    Pixels native,screen,retainedNative,retainedScreen;
    renderer->SetRenderSettings(settings);
    if (!frame(native,screen)) return false;
    settings.VulkanHighResolutionCapture=true;
    renderer->SetRenderSettings(settings);
    gpu.CaptureCnt=(1u<<31)|(3u<<20)|(2u<<16)|(1u<<24);
    gpu.CaptureEnable=true;
    renderer->AllocCapture(2,0,3);
    if (!frame(retainedNative,retainedScreen)) return false;
    if (native!=retainedNative || screen!=retainedScreen)
    {
        const auto check=[](const Pixels& expected,const Pixels& output,const char* name) {
            const auto result=std::mismatch(expected.begin(),expected.end(),output.begin());
            if (result.first!=expected.end())
                std::fprintf(stderr,"High-resolution capture changed %s at %zu (%08x -> %08x)\n",
                    name,size_t(result.first-expected.begin()),*result.first,*result.second);
        };
        check(native,retainedNative,"the native LCD");
        check(screen,retainedScreen,"the upscaled native 3D presentation");
        return false;
    }
    int width,height;
    Pixels captured;
    if (!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank2,
                                            width,height,captured,nullptr,nullptr) ||
        width!=512 || height!=384) return false;
    for (int y=0;y<height;y+=2)
        for (int x=0;x<width;x+=2)
            if (captured[y*width+x]!=captured[y*width+x+1] || captured[y*width+x]!=captured[(y+1)*width+x])
                return true;
    std::fputs("The native 3D LCD setting flattened the separate high-resolution capture\n",stderr);
    return false;
}

bool Run(bool useScanout, bool midRead, u32 size, bool composed, Observation& out, u32 scale = 1,
         const RendererSettings::GLScaleAlgorithm* finalFilter = nullptr,
         RendererSettings::WholeScene2DScaleMode mode = RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale,
         bool alignedCapture = false, const ReducedPresentation* reduced = nullptr)
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    if (useScanout) gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds,
        reduced ? reduced->limits : VulkanScanoutRenderer::PresentationLimits{}));
    else gpu.SetRenderer(std::make_unique<NativeLCDReference>(*nds));
    auto& renderer=gpu.GetRenderer();
    auto* scan=dynamic_cast<VulkanScanoutRenderer*>(&renderer);
    if (useScanout ? !scan : !dynamic_cast<NativeLCDReference*>(&renderer)) return false;
    if (scan && scan->HasPresentableFrame()) return false;
    RendererSettings settings {};
    settings.ScaleFactor=scale;
    settings.VulkanHighResolutionCapture=scale>1;
    if (finalFilter)
    {
        settings.VulkanSceneMode=mode;
        settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
        settings.VulkanFinalUpscaleAlgorithm=*finalFilter;
        settings.WholeScene2D.FinalUpscale3DCoverageAware=true;
        settings.WholeScene2D.FinalUpscale3DSplitSemantics=true;
        settings.WholeScene2D.CaptureBacked=true;
    }
    renderer.SetRenderSettings(settings);
    if (settings.ScaleFactor!=int(scale)) return false;
    const u32 outputScale=reduced ? reduced->scale : scale;
    const bool retain=reduced ? reduced->retained : scale>1;
    gpu.ScreensEnabled=true;
    gpu.ScreenSwap=true;
    gpu.GPU3D.SetEnabled(true,true);
    auto& a=gpu.GPU2D_A;
    auto& b=gpu.GPU2D_B;
    gpu.MapVRAM_AB(0,0x81); // main BG
    gpu.MapVRAM_CD(2,0x80); // captured bank C
    gpu.MapVRAM_CD(3,0x84); // sub BG
    a.Enabled=b.Enabled=true;
    a.DispCnt=(1u<<16)|8u|(1u<<13);
    b.DispCnt=1u<<16;
    a.LayerEnable=3;
    b.LayerEnable=1;
    a.Win0Coords[0]=16; a.Win0Coords[1]=80;
    a.WinCnt[0]=0x3f; a.WinCnt[2]=0x22;
    a.BGCnt[0]=0;
    a.BGCnt[1]=0x101; // text, transparent index zero, lower priority than 3D
    b.BGCnt[0]=0x180; // 8-bit text
    a.BlendCnt=0x0241;
    a.EVA=a.EVB=8;
    a.BlendAlpha=0x0808;
    gpu.WritePalette<u16>(0,0x7c00);
    gpu.WritePalette<u16>(2,0x03e0);
    gpu.WritePalette<u16>(4,0x4210);
    gpu.WritePalette<u16>(0x402,0x001f);
    for (u32 at=0;at<32;at+=2) gpu.WriteVRAM_ABG<u16>(at,0x1010);
    for (u32 at=0;at<64;at+=2) gpu.WriteVRAM_BBG<u16>(at,0x0100);
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    Vertex rightVertices[3] {};
    melonDS::Polygon rightTriangle=triangle;
    for (u32 i=0;i<3;++i)
    {
        rightVertices[i]=vertices[i];
        rightVertices[i].FinalPosition[0]+=128;
        rightVertices[i].HiresPosition[0]+=128*16;
        rightTriangle.Vertices[i]=&rightVertices[i];
    }
    gpu.GPU3D.RenderPolygonRAM[1]=&rightTriangle;
    gpu.GPU3D.RenderNumPolygons=2;
    renderer.Start3DRendering();
    const DisplayCaptureLayout layout{2,alignedCapture ? 0u : size==0 ? 1u : 3u,size};
    gpu.CaptureCnt=(1u<<31)|(composed ? 0u : (1u<<24))|(size<<20)|(layout.Start<<18)|(2u<<16);
    auto* words=reinterpret_cast<u16*>(gpu.VRAM[2]);
    std::fill_n(words,65536,u16(0x4567));
    gpu.StartScanline(0);
    nds->CancelEvent(Event_LCD);
    auto address=[&](u32 y,u32 x){return 0x06840000+layout.RowAddress(y)+2*x;};
    for (u32 y=0;y<192;++y) {
        gpu.VCount=y;
        a.Win0Active|=1;
        if (composed) {
            // The LCD switches away from regular display while source A keeps capturing it.
            if (y==16) a.DispCnt = (a.DispCnt & ~(3u<<16)) | (3u<<16);
            if (y==24) a.ForcedBlank = true;
            if (y==28) { a.ForcedBlank = false; a.Enabled = false; }
            if (y==32) { a.Enabled = true; a.DispCnt = (a.DispCnt & ~(3u<<16)) | (1u<<16); }
        }
        if (y==40) gpu.WritePalette<u16>(2,0x7fff);
        if (y==60) for (u32 at=0;at<32;at+=2) gpu.WriteVRAM_ABG<u16>(at,0x2222);
        if (y==70) gpu.MasterBrightnessA=0x4008;
        if (y==110) gpu.ScreenSwap=false;
        renderer.DrawSprites(y);
        renderer.DrawScanline(y);
        if (midRead && y==48) {
            out.reads.push_back(nds->ARM9Read16(address(40,34)));
            out.reads.push_back(nds->ARM9Read16(address(50,34)));
            nds->ARM9Write16(address(40,34),0x9669);
        }
    }
    gpu.CaptureEnable=false;
    renderer.VBlank();
    renderer.SwapBuffers();
    if (scan) {
        std::vector<Vulkan::WindowPixels> screens;
        if (!scan->HasPresentableFrame() || !scan->GetWindowPixels(screens) || screens.size()!=2 || !screens[0].Buffer.buffer ||
            !screens[1].Buffer.buffer || screens[0].CPU || screens[1].CPU || scan->LCDDownloads ||
            (!midRead && scan->CaptureDownloads)) return false;
    }
    if (!ReadLCD(renderer,out.lcd)) return false;
    if (scan && scale>1)
    {
        void* top=nullptr;
        void* bottom=nullptr;
        int width=0, height=0;
        if (!renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=256*int(outputScale) || height!=192*int(outputScale)) return false;
        const auto* pixels=static_cast<const u32*>(top);
        if (finalFilter) out.presentation.assign(pixels,pixels+width*height);
        bool variesWithinNativePixel=false;
        if (outputScale>1)
        {
            for (int y=0; y<height; y+=outputScale)
                for (int x=0; x<width; x+=outputScale)
                    variesWithinNativePixel |= pixels[y*width+x]!=pixels[(y+1)*width+x+1] ||
                        pixels[y*width+x]!=pixels[y*width+x+1] ||
                        pixels[y*width+x]!=pixels[(y+1)*width+x];
            if (!variesWithinNativePixel) { std::fputs("No subpixel coverage in presentation\n",stderr); return false; }
        }
        if (renderer.RetainCheckpointCapture()!=retain) {
            std::fputs("Unexpected enhanced capture checkpoint status\n",stderr);
            return false;
        }
    }

    // Consume bank C as LCD VRAM before asking for the guest copy.
    a.DispCnt=(2u<<16)|(2u<<18);
    gpu.MasterBrightnessA=size==3 ? 0x4008 : 0;
    gpu.ScreenSwap=true;
    // Re-arm the 128-wide capture while displaying the old 256-wide rows.
    // At row 127, the new half-row overlaps the second half of its LCD source.
    const bool overlap=size==0 && !midRead && !composed;
    if (overlap) {
        gpu.GPU3D.RenderClearAttr1=0x001f03e0;
        renderer.Start3DRendering();
        gpu.CaptureEnable=true;
        renderer.AllocCapture(2,layout.Start,size);
    }
    for(u32 y=0;y<192;++y) {
        gpu.VCount=y;
        renderer.DrawScanline(y);
    }
    renderer.VBlank(); renderer.SwapBuffers();
    if (!ReadLCD(renderer,out.feedback) || (scan && !midRead && scan->CaptureDownloads)) return false;
    auto readRetained=[&](bool sub,Pixels& image) {
        void* top=nullptr;
        void* bottom=nullptr;
        int width=0,height=0;
        if (!renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
            width!=256*int(outputScale) || height!=192*int(outputScale))
            return false;
        const auto* pixels=static_cast<const u32*>(sub ? bottom : top);
        for (u32 y=0;y<layout.Height();++y)
        {
            const u32 displayY=layout.RowAddress(y)/(256*sizeof(u16));
            if (displayY>=192) continue;
            const u32 first=(midRead && y==40) ? width/2 : 0;
            for (u32 phase=0;phase<outputScale;++phase)
            {
                const auto* row=pixels+(displayY*outputScale+phase)*width;
                image.insert(image.end(),row+first,row+width);
            }
        }
        return true;
    };
    if (scan && retain && size==3 && !readRetained(false,out.retainedDisplay)) return false;
    gpu.CaptureEnable=false;
    renderer.SyncVRAMCapture(2,layout.Start,size,true,false);
    out.bank.assign(words,words+65536);
    if (scan && (scan->RasterReadbackCopies() || !scan->CaptureDownloads)) return false;
    if (scan && !reduced && scale>1 && size==3 && !composed && mode==RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale)
    {
        // On the aligned case, keep another complete capture on Engine A
        // while Engine B reads the original bank through its bitmap BG.
        const bool dualRetained=alignedCapture && !midRead;
        if (dualRetained)
        {
            gpu.MapVRAM_CD(3,0x80);
            gpu.CaptureCnt=(1u<<31)|(1u<<29)|(3u<<20)|(3u<<16);
            gpu.StartScanline(0);
            nds->CancelEvent(Event_LCD);
            for (u32 y=0;y<192;++y)
            {
                gpu.VCount=y;
                renderer.DrawScanline(y);
            }
            renderer.VBlank();
            renderer.SwapBuffers();
            gpu.CaptureEnable=false;
        }
        // Remap the writer's bank into Engine B as a direct-color BG. The
        // receiving LCD must preserve the same owned samples as direct VRAM.
        gpu.MapVRAM_CD(2,0x84);
        a.DispCnt=dualRetained ? (2u<<16)|(3u<<18) : 1u<<16;
        a.LayerEnable=0;
        b.DispCnt=(1u<<16)|5u;
        b.LayerEnable=4;
        gpu.MasterBrightnessB=gpu.MasterBrightnessA;
        b.BGCnt[2]=0x4084u;
        b.BGRotA[0]=b.BGRotD[0]=256;
        b.BGRotB[0]=b.BGRotC[0]=0;
        b.BGXRefInternal[0]=0;
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            b.BGYRefInternal[0]=y*256;
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        Pixels bitmap;
        if (!readRetained(true,bitmap) || bitmap!=out.retainedDisplay)
        {
            std::fputs("Capture-backed bitmap did not retain the same LCD samples as direct VRAM\n",stderr);
            return false;
        }
        if (alignedCapture && !midRead)
        {
            Pixels direct;
            if (!readRetained(false,direct) || direct!=bitmap || scan->GetFinalFilterScreens())
            {
                std::fputs("Two retained LCDs did not preserve both capture images\n",stderr);
                return false;
            }
            // Use the same captured texels in reverse order. Both the X
            // coordinate and the retained subpixel phase must be mirrored.
            b.BGRotA[0]=-256;
            b.BGXRefInternal[0]=256*256;
            for (u32 y=0;y<192;++y)
            {
                gpu.VCount=y;
                b.BGYRefInternal[0]=y*256;
                renderer.DrawScanline(y);
            }
            renderer.VBlank(); renderer.SwapBuffers();
            Pixels mirrored;
            if (!readRetained(true,mirrored) || mirrored.size()!=bitmap.size()) return false;
            const u32 mirroredWidth=256*outputScale;
            bool asymmetric=false;
            for (u32 y=0;y<mirrored.size()/mirroredWidth;++y)
                for (u32 x=0;x<mirroredWidth;++x)
                {
                    const auto ref=bitmap[y*mirroredWidth+mirroredWidth-1-x];
                    if (mirrored[y*mirroredWidth+x]!=ref)
                    {
                        std::fputs("Transformed captured BG did not preserve the retained phase\n",stderr);
                        return false;
                    }
                    asymmetric|=ref!=bitmap[y*mirroredWidth+x];
                }
            if (!asymmetric) return false;
            b.BGRotA[0]=256;
            b.BGXRefInternal[0]=0;
            // Switch the same retained data to Engine B bitmap sprites.
            // Opaque bitmap OBJ recipes own the original subpixel samples.
            gpu.MapVRAM_CD(3,0x84);
            b.OBJEnable=true;
            b.LayerEnable=16u;
            b.DispCnt=(1u<<16)|(1u<<12)|0x20u;
            for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
            for (u32 y=0;y<3;++y) for (u32 x=0;x<4;++x)
            {
                const u32 addr=0x400+8*(y*4+x);
                gpu.WriteOAM<u16>(addr,0xc00u|y*64);
                gpu.WriteOAM<u16>(addr+2,0xc000u|x*64);
                gpu.WriteOAM<u16>(addr+4,0xf000u|y*256|x*8);
            }
            a.DispCnt=1u<<16;
            for (u32 y=0;y<192;++y)
            {
                gpu.VCount=y;
                renderer.DrawSprites(y);
                renderer.DrawScanline(y);
            }
            renderer.VBlank(); renderer.SwapBuffers();
            Pixels spriteCapture;
            if (!readRetained(true,spriteCapture) || spriteCapture!=bitmap)
            {
                std::fputs("Capture-backed sprites did not preserve the bitmap's LCD samples\n",stderr);
                return false;
            }
            // A normal text layer can occlude captured sprites. The other
            // scanlines still display the original retained subpixel samples.
            gpu.MapVRAM_CD(2,0x80);
            gpu.MapVRAM_H(7,0x81);
            b.LayerEnable=17;
            b.BGCnt[0]=0x180;
            gpu.WritePalette<u16>(0x402,0x03e0);
            for (u32 i=64;i<128;++i) gpu.WriteVRAM_BBG<u8>(i,1);
            gpu.WriteVRAM_BBG<u16>(0x800+(8*32+10)*2,1);
            for (u32 y=0;y<3;++y) for (u32 x=0;x<4;++x)
                gpu.WriteOAM<u16>(0x404+8*(y*4+x),0xf400u|y*256|x*8);
            const auto drawUIOverSprites=[&](bool affine=false) {
                for (u32 y=0;y<192;++y)
                {
                    gpu.VCount=y;
                    if (affine) b.BGYRefInternal[0]=y*256;
                    renderer.DrawSprites(y);
                    renderer.DrawScanline(y);
                }
                renderer.VBlank();
                renderer.SwapBuffers();
            };
            drawUIOverSprites();
            Pixels capturedSpritesWithText;
            const u32 width=256*scale;
            const u32 textCenter=68*scale*width+84*scale;
            if (!readRetained(true,capturedSpritesWithText) || scan->GetCaptureOverlayCount()!=1 ||
                capturedSpritesWithText[textCenter]==spriteCapture[textCenter] ||
                ((capturedSpritesWithText[textCenter]>>8)&255u)<240u)
            {
                std::fputs("Text over captured sprites did not reconstruct as a mixed capture route\n",stderr);
                return false;
            }
            for (u32 y=0;y<192*scale;++y)
                for (u32 x=0;x<width;++x)
                    if ((y<60*scale || y>=76*scale || x<76*scale || x>=92*scale) &&
                        capturedSpritesWithText[y*width+x]!=spriteCapture[y*width+x])
                    {
                        std::fputs("Mixed text affected captured sprite samples outside its footprint\n",stderr);
                        return false;
                    }
            gpu.MapVRAM_AB(1,0x80);
            gpu.CaptureEnable=true;
            gpu.CaptureCnt=(1u<<31)|(1u<<16)|(3u<<20);
            renderer.AllocCapture(1,0,3);
            drawUIOverSprites();
            renderer.SyncVRAMCapture(1,0,3,true,false);
            gpu.CaptureEnable=false;
            gpu.CaptureCnt=0;
            Pixels whileCapturing;
            if (!readRetained(true,whileCapturing) || whileCapturing!=capturedSpritesWithText ||
                scan->GetCaptureOverlayCount()!=2 || reinterpret_cast<const u16*>(gpu.VRAM[1])[128*256+240]!=0xfc00)
            {
                std::fputs("Concurrent outgoing capture changed the mixed LCD or guest RGB555\n",stderr);
                return false;
            }
            const u16 capturedBGControl=b.BGCnt[2];
            b.DispCnt=(b.DispCnt&~7u)|2u;
            b.LayerEnable=4u|16u;
            b.BGCnt[2]=0x100; // 128-square indexed affine tile map
            b.BGXRefInternal[0]=256;
            gpu.WriteVRAM_BBG<u8>(0x800+8*16+10,1);
            drawUIOverSprites(true);
            Pixels capturedSpritesWithAffine;
            if (!readRetained(true,capturedSpritesWithAffine) || scan->GetCaptureOverlayCount()!=3 ||
                ((capturedSpritesWithAffine[textCenter]>>8)&255u)<240u ||
                capturedSpritesWithAffine==capturedSpritesWithText)
            {
                std::fputs("Affine UI did not reconstruct over retained bitmap sprites\n",stderr);
                return false;
            }
            for (u32 y=0;y<192*scale;++y)
                for (u32 x=0;x<width;++x)
                    if ((y<60*scale || y>=76*scale || x<75*scale || x>=91*scale) &&
                        capturedSpritesWithAffine[y*width+x]!=spriteCapture[y*width+x])
                    {
                        std::fputs("Affine UI changed retained capture outside its footprint\n",stderr);
                        return false;
                    }
            // Reverse topology: the capture is bitmap OBJ, the green
            // artwork is BG2. Verify each independently before the mix.
            // Sample the red triangle interior, away from the transparent
            // backdrop, the patched row and the green artwork.
            const auto outside=(48*width+42)*scale;
            if (((spriteCapture[outside]>>16u)&255u)<240u || (spriteCapture[outside]&255u)>128u)
            {
                std::fputs("Expected an opaque red retained sample under half master brightness\n",stderr);
                return false;
            }
            for (u32 target:{4u,16u})
            {
                b.BlendCnt=0x80u|target;
                b.EVY=16;
                drawUIOverSprites(true);
                Pixels lit;
                if (!readRetained(true,lit) || scan->GetCaptureOverlayCount()!=(target==4u ? 4u : 5u) ||
                    lit[outside]!=(target==16u ? 0xffffffffu : spriteCapture[outside]) ||
                    lit[textCenter]!=(target==4u ? 0xffffffffu : capturedSpritesWithAffine[textCenter]))
                {
                    std::fprintf(stderr,"Brightness on captured OBJ target=%u scale=%u count=%llu BG=%08x from %08x UI=%08x from %08x\n",
                        target,scale,(unsigned long long)scan->GetCaptureOverlayCount(),
                        lit.empty()?0:lit[outside],spriteCapture[outside],lit.empty()?0:lit[textCenter],capturedSpritesWithAffine[textCenter]);
                    return false;
                }
            }
            b.BlendCnt=b.EVY=0;
            b.BGCnt[2]=capturedBGControl;
            b.BGXRefInternal[0]=0;
            gpu.MapVRAM_H(7,0);
            gpu.MapVRAM_CD(2,0x84);
            const u64 overlayStart=scan->GetCaptureOverlayCount();
            b.LayerEnable=4u|16u;
            b.DispCnt=(1u<<16)|(1u<<12)|5u;
            for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(0x400+8*id,0x200);
            gpu.WriteOAM<u16>(0x400,64);
            gpu.WriteOAM<u16>(0x402,80);
            gpu.WriteOAM<u16>(0x404,0);
            gpu.WritePalette<u16>(0x602,0x03e0);
            for (u32 byte=0;byte<32;++byte) gpu.WriteVRAM_BOBJ<u8>(byte,0x11);
            auto draw=[&]() {
                for (u32 y=0;y<192;++y)
                {
                    gpu.VCount=y;
                    b.BGYRefInternal[0]=y*256;
                    renderer.DrawSprites(y);
                    renderer.DrawScanline(y);
                }
                renderer.VBlank();
                renderer.SwapBuffers();
            };
            draw();
            const auto downloads=scan->LCDDownloads;
            std::vector<Vulkan::WindowPixels> screens;
            if (!scan->GetWindowPixels(screens) || screens.size()!=2 || screens[1].CPU ||
                scan->LCDDownloads!=downloads || scan->RasterReadbackCopies()) return false;
            Pixels mixed;
            if (!readRetained(true,mixed) || mixed.size()!=bitmap.size() || scan->GetCaptureOverlayCount()!=overlayStart+1)
            {
                std::fputs("The mixed captured bitmap and ordinary OBJ did not use the capture overlay\n",stderr);
                return false;
            }
            const auto center=(68*width+84)*scale;
            if (mixed[center]==bitmap[center] || ((mixed[center]>>8)&255u)<240u)
                return false;
            for (u32 y=0;y<192*scale;++y)
                for (u32 x=0;x<width;++x)
                    if ((y<60*scale || y>=76*scale || x<76*scale || x>=92*scale) &&
                        mixed[y*width+x]!=bitmap[y*width+x])
                    {
                        std::fputs("Reconstructing the OBJ changed the retained bitmap outside its footprint\n",stderr);
                        return false;
                    }
            // Neither upscaling the plain LCD nor the expensive fallback for
            // the captured LCD is needed when overlay covers it completely.
            if (scan->GetFinalFilterScreens()!=1u) return false;
            a.DispCnt=(1u<<16)|8u;
            a.LayerEnable=1;
            draw();
            Pixels mixedWithLive,live;
            const bool sparseDispatch=scan->GetContext().GetDispatchBase()!=nullptr;
            if (!readRetained(false,live) || !readRetained(true,mixedWithLive) || mixedWithLive!=mixed ||
                scan->GetCaptureOverlayCount()!=overlayStart+2 || scan->GetHybridEndpointScreens()!=1u ||
                scan->GetHybridFallbackScreens()!=(sparseDispatch ? 1u : 3u))
            {
                std::fputs("Hybrid still filtered a wholly replaced LCD, or changed its capture overlay\n",stderr);
                return false;
            }
            gpu.ScreenSwap=false;
            draw();
            Pixels mixedSwapped,liveSwapped;
            if (!readRetained(true,liveSwapped) || !readRetained(false,mixedSwapped) ||
                liveSwapped!=live || mixedSwapped!=mixed || scan->GetCaptureOverlayCount()!=overlayStart+3 ||
                scan->GetHybridEndpointScreens()!=2u || scan->GetHybridFallbackScreens()!=(sparseDispatch ? 2u : 3u))
            {
                std::fputs("Single-LCD Hybrid dispatch lost the physical LCD after a swap\n",stderr);
                return false;
            }
            gpu.ScreenSwap=true;
            // A surviving half-row still needs the complete filter context.
            gpu.WriteVRAM_BBG<u16>(40*512+68,0x83e0);
            draw();
            Pixels patched;
            Pixels liveAfter;
            if (!readRetained(false,liveAfter) || liveAfter!=live || !readRetained(true,patched) ||
                patched.size()!=mixed.size() || scan->GetCaptureOverlayCount()!=overlayStart+4 ||
                scan->GetHybridFallbackScreens()!=3u || scan->GetHybridEndpointScreens()!=1u)
                return false;
            for (u32 phase=0;phase<scale;++phase)
            {
                const auto left=(40*scale+phase)*width+width/2;
                if (!std::equal(patched.begin()+left,patched.begin()+left+width/2,mixed.begin()+left))
                {
                    std::fputs("A mixed capture lost the intact half after a guest bitmap write\n",stderr);
                    return false;
                }
            }
            gpu.MasterBrightnessB=0;
            draw();
            patched.clear();
            if (!readRetained(true,patched)) return false;
            u64 count=overlayStart+5;
            auto checkOverlay=[&](u32 control,u32 evy,bool expectOverlay,u32 ui,u32 bg) {
                b.BlendCnt=control;
                b.EVY=evy;
                draw();
                Pixels result;
                count+=expectOverlay;
                if (!readRetained(true,result) || scan->GetCaptureOverlayCount()!=count ||
                    (expectOverlay && (result[center]!=ui || result[outside]!=bg ||
                        (!evy && result!=patched))))
                {
                    std::fprintf(stderr,"Mixed capture BLDCNT=%04x EVY=%u overlay=%llu/%llu UI=%08x/%08x BG=%08x/%08x\n",
                        control,evy,(unsigned long long)scan->GetCaptureOverlayCount(),(unsigned long long)count,
                        result.empty()?0:result[center],ui,result.empty()?0:result[outside],bg);
                    return false;
                }
                return true;
            };
            const u32 ui=patched[center],bg=patched[outside];
            if (!checkOverlay(0x94u,0,true,ui,bg)) return false;
            for (u32 mode:{0x80u,0xc0u})
                for (u32 target:{4u,16u,20u})
                    if (!checkOverlay(mode|target,8,true,target&16u ? HalfLayerFade(ui,mode==0x80u) : ui,
                        target&4u ? HalfLayerFade(bg,mode==0x80u) : bg)) return false;

            // Missing source, missing destination, reversed priority, same
            // layer, then a real target pair with identity coefficients.
            b.EVA=b.EVB=8;
            for (u32 control:{0x0441u,0x0250u,0x1044u,0x0044u,0x0444u})
                if (!checkOverlay(control,0,true,ui,bg)) return false;
            b.EVA=16;
            b.EVB=0;
            if (!checkOverlay(0x0450u,0,true,ui,bg)) return false;
            b.EVA=b.EVB=8;
            // The same OBJ-over-BG pair now has real 8:8 coefficients.
            // Sprite rows need both endpoints. Targeting the backdrop as
            // well as BG2 extends the effect to the whole captured region.
            const u64 probes=scan->GetCaptureEndpointCount();
            b.BlendCnt=0x2450u;
            draw();
            Pixels blended;
            ++count;
            if (!readRetained(true,blended) || scan->GetCaptureOverlayCount()!=count ||
                scan->GetCaptureEndpointCount()!=probes+1 || blended[center]==ui || blended[outside]!=bg)
            {
                std::fputs("Active OBJ alpha did not preserve the partially reconstructed frame\n",stderr);
                return false;
            }
            if (!checkOverlay(0x2454u,0,false,0,0) || scan->GetCaptureEndpointCount()!=probes+2) return false;
        }
    }
    if (composed) {
        auto word = [&](u32 y, u32 x) { return out.bank[layout.RowAddress(y)/2+x]; };
        // These rows were displayed from FIFO. Black and white here are the
        // 2D engine power and forced-blank outputs, independent of LCD routing.
        if (word(24,8)!=0xffff || word(28,8)!=0x8000 || word(20,8)!=0xfc00)
            return false;
        return !midRead || (out.reads[1]==0x4567 && word(40,34)==0x9669);
    }
    return (!midRead || (out.reads[0]==0x801f && out.reads[1]==0x4567)) &&
           out.bank[layout.RowAddress(40)/2+34]==(midRead?0x9669:0x801f);
}

bool CheckCaptureDebugLayout()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=gpu.GetRenderer();
    if (!dynamic_cast<VulkanScanoutRenderer*>(&renderer)) return false;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanHighResolutionCapture=true;
    renderer.SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    auto& a=gpu.GPU2D_A;
    a.Enabled=true;
    a.DispCnt=1u<<16;
    gpu.MapVRAM_CD(2,0x80);
    const auto read=[&](Pixels& image,int& width,int& height) {
        return renderer.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank2,
            width,height,image,nullptr,nullptr);
    };
    for (u32 size:{0u,2u,3u})
    {
        const DisplayCaptureLayout layout {2,3,size};
        gpu.CaptureCnt=(1u<<31)|(size<<20)|(3u<<18)|(2u<<16);
        gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            gpu.WritePalette<u16>(0,y<64 ? 0x001f : y<128 ? 0x03e0 : 0x7c00);
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);
        renderer.SwapBuffers();
        Pixels image;
        int width=0,height=0;
        if (!read(image,width,height)||width!=int(layout.Width()*2)||height!=int(layout.Height()*2))
        {
            std::fprintf(stderr,"Scanout debug capture did not publish capture layout %u (%dx%d)\n",size,width,height);
            return false;
        }
        for (u32 y=0;y<u32(height);++y)
        {
            const u32 color=y<128 ? 0xff0000fbu : y<256 ? 0xff00fb00u : 0xfffb0000u;
            if (!std::all_of(image.begin()+y*width,image.begin()+(y+1)*width,[&](u32 pixel){return pixel==color;}))
                return false;
        }
        nds->ARM9Write16(0x06840000+layout.RowAddress(100),0x8421);
        if (read(image,width,height))
        {
            std::fputs("A guest VRAM write did not retire the affected captured debug product\n",stderr);
            return false;
        }
    }
    return true;
}

bool CheckEnhancedCaptureFeedbackRounding()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanHighResolutionCapture=true;
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=true;
    gpu.ScreenSwap=true;
    gpu.MapVRAM_CD(2,0x80);
    gpu.MapVRAM_CD(3,0x80);
    std::fill_n(reinterpret_cast<u16*>(gpu.VRAM[3]),65536,u16(0x8000));
    auto& engine=gpu.GPU2D_A;
    engine.Enabled=true;
    auto draw=[&]() {
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
    };
    auto blend=[&](u32 source,u32 dest,u16 backdrop) {
        gpu.WritePalette<u16>(0,backdrop);
        engine.DispCnt=(1u<<16)|(source<<18);
        gpu.CaptureCnt=(1u<<31)|(2u<<29)|(3u<<20)|(dest<<16)|(8u<<8)|8u;
        gpu.StartScanline(0);
        nds->CancelEvent(Event_LCD);
        draw();
    };
    blend(3,2,1);
    blend(2,3,0);
    gpu.CaptureEnable=false;
    engine.DispCnt=(2u<<16)|(3u<<18);
    draw();
    void* top=nullptr;
    void* bottom=nullptr;
    int width=0,height=0;
    if (!renderer->GetPresentationFramebuffers(&top,&bottom,width,height) || width!=512 || height!=384)
        return false;
    const auto* pixels=static_cast<const u32*>(top);
    // A 1:0 RGB555 average rounds to 1. Repeating half-weight feedback
    // preserves that red code.
    const u32 displayed=pixels[(height/2)*width+width/2];
    const u16 guest=nds->ARM9Read16(0x06860000);
    const u32 expected=0xff080000u;
    if (displayed!=expected || guest!=0x8001)
    {
        std::fprintf(stderr,"Enhanced capture feedback rounding: displayed=%08x guest=%04x\n",displayed,guest);
        return false;
    }
    return true;
}

bool CheckPostprocessCaptureResolve()
{
    constexpr u32 area=256*192;
    struct Products { Pixels live, companion, native; std::vector<u16> guest; };
    const auto run=[](bool native3D, Products& output, u32 mix=0u) {
        auto nds=std::make_unique<NDS>();
        nds->Reset();
        auto& gpu=nds->GPU;
        gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
        auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
        if (!renderer) return false;
        RendererSettings settings {};
        settings.ScaleFactor=4;
        settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale;
        settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=settings.VulkanHighResolutionCapture=true;
        settings.WholeScene2D.FinalUpscaleRender3DNative=native3D;
        renderer->SetRenderSettings(settings);
        gpu.ScreensEnabled=gpu.ScreenSwap=true;
        gpu.GPU3D.SetEnabled(true,true);
        auto& main=gpu.GPU2D_A;
        auto& sub=gpu.GPU2D_B;
        main.Enabled=sub.Enabled=true;
        main.DispCnt=(1u<<16)|8u;
        main.LayerEnable=1;
        sub.DispCnt=1u<<16;
        gpu.WritePalette<u16>(0,0x7c00);
        gpu.MapVRAM_CD(3,0x80);
        Vertex vertices[3] {};
        melonDS::Polygon triangle {};
        TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
        for (auto& vertex : vertices) vertex.HiresPosition[0]+=5;
        renderer->Start3DRendering();
        const auto frame=[&]() {
            for (u32 y=0;y<192;++y) {
                gpu.VCount=y;
                if (sub.LayerEnable==4) sub.BGYRefInternal[0]=y*256;
                renderer->DrawSprites(y);
                renderer->DrawScanline(y);
            }
            renderer->VBlank();
            renderer->SwapBuffers();
        };
        const auto topInput=[&](Pixels& pixels) {
            int w,h;
            return renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::FinalUpscaleInputTop,w,h,pixels) &&
                w==256 && h==192;
        };
        gpu.CaptureEnable=true;
        gpu.CaptureCnt=(1u<<31)|(3u<<20)|(3u<<16)|mix;
        renderer->AllocCapture(3,0,3);
        frame();
        if (!topInput(output.live)) return false;
        renderer->SyncVRAMCapture(3,0,3,true,false);
        const auto* bank=reinterpret_cast<const u16*>(gpu.VRAM[3]);
        output.guest.assign(bank,bank+area);

        // On the next frame Engine B owns the upper LCD and reads the
        // preceding capture through a 4x3 grid of opaque bitmap sprites.
        gpu.CaptureEnable=false;
        gpu.ScreenSwap=false;
        if (!native3D)
        {
            // Identity BG readers and bitmap OBJ readers must both display
            // the resolved source, while guest capture stays native.
            gpu.MapVRAM_CD(3,0x80);
            gpu.MapVRAM_CD(2,0x80);
            gpu.ScreenSwap=true;
            gpu.CaptureEnable=true;
            gpu.CaptureCnt=(1u<<31)|(3u<<20)|(2u<<16)|mix;
            renderer->AllocCapture(2,0,3);
            frame();
            gpu.CaptureEnable=false;
            gpu.ScreenSwap=false;
            gpu.MapVRAM_CD(2,0x84);
            sub.DispCnt=(1u<<16)|5u;
            sub.LayerEnable=4;
            sub.BGCnt[2]=0x4084;
            sub.BGRotA[0]=sub.BGRotD[0]=256;
            Pixels bitmap;
            frame();
            if (!topInput(bitmap) || bitmap!=output.live)
            {
                std::fputs("Postprocessing changed the resolved scene on bitmap handoff\n",stderr);
                return false;
            }
            gpu.WriteVRAM_BBG<u16>(0,0x83e0u);
            frame();
            if (!topInput(bitmap) || bitmap[0]!=0xff00f800u) return false;
            gpu.MapVRAM_CD(2,0x80);
        }
        gpu.MapVRAM_CD(3,0x84);
        sub.DispCnt=(1u<<16)|(1u<<12)|0x20u;
        sub.LayerEnable=16;
        sub.OBJEnable=true;
        auto* oam=reinterpret_cast<u16*>(gpu.OAM)+512;
        for (u32 i=0;i<128;++i) oam[i*4]=0x200;
        for (u32 y=0;y<3;++y) for (u32 x=0;x<4;++x) {
            auto* sprite=oam+4*(y*4+x);
            sprite[0]=y*64|0xc00u;
            sprite[1]=x*64|0xc000u;
            sprite[2]=(y*8*32+x*8)|(15u<<12);
        }
        frame();
        if (!topInput(output.companion) || !ReadLCD(*renderer,output.native)) return false;
        if (!native3D)
        {
            // A write to the mapped bank retires the retained source, not
            // just the changed pixel, until a new complete capture exists.
            gpu.WriteVRAM_BOBJ<u16>(0,0x83e0u);
            frame();
            Pixels retired;
            if (!topInput(retired) || retired==output.companion || retired[0]!=0xff00f800u)
            {
                std::fprintf(stderr,"Postprocessing retained stale capture after guest write: pixel=%08x\n",retired.empty()?0:retired[0]);
                return false;
            }
        }
        return true;
    };
    Products native, resolved;
    if (!run(true,native) || !run(false,resolved)) return false;
    for (u32 mix : {(2u<<29)|16u, (3u<<29)|31u})
    {
        Products blended;
        if (!run(false,blended,mix) || blended.guest!=resolved.guest ||
            blended.companion!=resolved.companion || blended.native!=resolved.native)
        {
            std::fprintf(stderr,"Full A capture mismatch in blend mode %u\n",mix>>29);
            return false;
        }
    }
    if (resolved.live==native.live || resolved.live!=resolved.companion ||
        resolved.companion==native.companion || resolved.guest!=native.guest || resolved.native!=native.native)
    {
        std::fprintf(stderr,"Postprocessing capture resolve: visible edge=%d handoff=%d new companion=%d native=%d guest=%d\n",
            resolved.live!=native.live,resolved.live==resolved.companion,resolved.companion!=native.companion,
            resolved.native==native.native,resolved.guest==native.guest);
        return false;
    }
    return true;
}

bool CheckLegacyFilteredCapture(RendererSettings::GLScaleAlgorithm algorithm, int viewWidth=256)
{
    RestoreWideView restore;
    WideMelon::ApplyConfiguration({viewWidth,192,WideMelon::Both});
    constexpr u32 scale=2,width=256,height=192,area=width*height;
    constexpr u32 control=(1u<<31)|(2u<<29)|(3u<<20)|0x0808u;
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    VulkanFinalUpscale oracle(renderer->GetContext(),scale);
    if (!oracle.Init(algorithm)) return false;
    RendererSettings settings {};
    settings.ScaleFactor=scale;
    settings.VulkanHighResolutionCapture=settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale;
    settings.VulkanFinalUpscaleAlgorithm=algorithm;
    settings.WholeScene2D.CaptureBacked=settings.WholeScene2D.LegacyFilteredCapture=true;
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    gpu.MapVRAM_AB(0,0x80);
    auto* guest=reinterpret_cast<u16*>(gpu.VRAM[0]);
    std::fill_n(guest,65536,u16(0x801f));
    auto& engine=gpu.GPU2D_A;
    engine.Enabled=true;
    Pixels input(area);
    std::vector<u16> expected(area*scale*scale,0x801f),native(area,0x801f);
    const auto rgba=[](u16 word) {
        u32 result=0xff000000u;
        for (u32 channel=0;channel<3;++channel)
        {
            const u32 rgb6=((word>>(channel*5))&31u)*2;
            result|=((rgb6<<2)|(rgb6>>4))<<(channel*8);
        }
        return result;
    };
    const auto rgb555=[](u32 bgra) {
        return u16(0x8000u|((bgra>>19)&31u)|((bgra>>6)&0x03e0u)|((bgra<<7)&0x7c00u));
    };
    bool changed=false;
    for (u32 frame=0;frame<3;++frame)
    {
        gpu.CaptureEnable=true;
        gpu.CaptureCnt=control;
        renderer->AllocCapture(0,0,3);
        for (u32 y=0;y<height;++y)
        {
            gpu.VCount=y;
            engine.DispCnt=(frame==2 && y==86 ? 1u : 2u)<<16;
            const u16 color=((y+frame)/3)%2 ? 0x6047u : 0x11b4u;
            gpu.WritePalette<u16>(0,color);
            const u32 bgra=0xff000000u|((color&31u)<<19u)|((color&0x03e0u)<<6u)|((color&0x7c00u)>>7u);
            std::fill_n(input.data()+y*width,width,bgra);
            for (u32 x=0;x<width;++x)
                native[y*width+x]=BlendCaptureColor(color|0x8000u,native[y*width+x],8,8);
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
        renderer->SyncVRAMCapture(0,0,3,true,false);
        if (renderer->GetFilteredCaptureCount()!=std::min(frame+1,2u) ||
            !std::equal(native.begin(),native.end(),guest))
        {
            std::fprintf(stderr,"Filtered capture route or guest RGB555 mismatch on frame %u\n",frame);
            return false;
        }
        int w,h;
        Pixels actual;
        if (!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank0,w,h,actual) ||
            w!=int(width*scale) || h!=int(height*scale)) return false;
        if (!oracle.Render(0,input.data(),input.data())) return false;
        void *filtered,*unused;
        if (!oracle.GetFramebuffers(0,&filtered,&unused)) return false;
        for (u32 p=0;p<actual.size();++p)
        {
            const u16 unfiltered=rgb555(input[p/(width*scale)/scale*width+(p%(width*scale))/scale]);
            const u16 source=frame<2 ? rgb555(static_cast<const u32*>(filtered)[p]) : unfiltered;
            const u16 blend=BlendCaptureColor(source,expected[p],8,8);
            changed|=blend!=BlendCaptureColor(unfiltered,expected[p],8,8);
            expected[p]=blend;
            if (actual[p]!=rgba(blend))
            {
                std::fprintf(stderr,"Filtered feedback frame %u pixel %u differs: %08x expected %08x\n",
                    frame,p,actual[p],rgba(blend));
                return false;
            }
        }
    }
    return changed;
}

bool CheckExpandedMovieTiming()
{
    RestoreWideView restore;
    WideMelon::ApplyConfiguration({342,192,WideMelon::Both});
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.CutsceneScaler=RendererSettings::CutsceneScalerIndex(RendererSettings::GLScaleAlgorithm::Spline36);
    renderer.SetRenderSettings(settings);
    auto* movies=VulkanScanoutProbe::Movies(renderer);
    if (!movies) return false;
    gpu.GPU2D_A.Enabled=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    gpu.GPU2D_A.DispCnt=1u<<16;
    // A selected movie behind an opaque backdrop still produces a pair of
    // LCDs. The first slot is reused on the third refresh, after playback.
    const std::vector<u16> picture(256*192,0x83e0);
    u32 center[3];
    for (int frame=0;frame<3;++frame)
    {
        gpu.WritePalette<u16>(0,frame ? 0x001f : 0x7c00);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            renderer.DrawScanline(y);
        }
        if (!frame && !movies->Select(0,{picture.data(),256,192,1},0,"display")) return false;
        renderer.VBlank();
        renderer.SwapBuffers();
        if (!frame && !movies->Ready[0] && !movies->Ready[1]) return false;
        void *top,*bottom;
        int w,h;
        if (!renderer.GetPresentationFramebuffers(&top,&bottom,w,h) || w!=684 || h!=384) return false;
        center[frame]=static_cast<const u32*>(top)[(h/2)*w+w/2];
    }
    if (center[0]==center[1] || center[1]!=center[2])
        return std::fprintf(stderr,"Stale expanded movie slot: %08x %08x %08x\n",
                            center[0],center[1],center[2]),false;
    return true;
}

bool CheckLiveSpriteHandoff(int width)
{
    RestoreWideView restore;
    WideMelon::ApplyConfiguration({width,192,WideMelon::Both});
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=settings.VulkanHighResolutionCapture=true;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.WholeScene2D.CaptureBacked=true;
    settings.WholeScene2D.HybridCleanLegacyCandidate=false;
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    gpu.GPU3D.SetEnabled(true,true);
    auto& a=gpu.GPU2D_A;
    a.Enabled=a.OBJEnable=true;
    gpu.MapVRAM_AB(0,0x82);
    for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(8*id,0x200);
    gpu.WriteOAM<u16>(0,80);
    gpu.WriteOAM<u16>(4,0);
    gpu.WritePalette<u16>(0x202,0x03e0);
    for (u32 y=0;y<8;++y)
        for (u32 x=0;x<4;++x)
            gpu.WriteVRAM_AOBJ<u8>(4*y+x,x*2>y ? 0 : x*2==y ? 1 : 0x11);
    // Map the bank at a nonzero BG base. Bank zero is not the source.
    a.BGCnt[2]=0x4884;
    a.BGRotA[0]=a.BGRotD[0]=256;
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    gpu.GPU3D.RenderClearAttr1=0x001f001fu;

    // A static toolbar, then a pointer that moves on a bitmap frame.
    // Both positions must match the corresponding live 3D presentation.
    Pixels images[5];
    renderer->Start3DRendering();
    for (u32 step=0;step<5;++step)
    {
        const bool reader=step!=0 && step!=3;
        gpu.WriteOAM<u16>(2,step<2 ? 120 : 144);
        gpu.MapVRAM_CD(2,reader ? 0x89 : 0x80);
        a.DispCnt=(1u<<16)|(1u<<12)|(reader ? 0x405u : 8u);
        a.LayerEnable=reader ? 20u : 17u;
        if (!reader)
        {
            gpu.CaptureEnable=true;
            gpu.CaptureCnt=(1u<<31)|(3u<<20)|(2u<<16);
            renderer->AllocCapture(2,0,3);
        }
        if (step==4)
            for (u32 y=76;y<=84;++y)
                for (u32 x=116;x<=124;++x) gpu.WriteVRAM_ABG<u16>(0x20000+(y*256+x)*2,0x83e0);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            a.BGYRefInternal[0]=y*256;
            renderer->DrawSprites(y);
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        gpu.CaptureEnable=false;
        // Queue the next live raster at line 215, before the buffer swap.
        if (step==2) renderer->Start3DRendering();
        renderer->SwapBuffers();
        void *top,*bottom;
        int w,h;
        if (!renderer->GetPresentationFramebuffers(&top,&bottom,w,h) || w!=width*2 || h!=384) return false;
        const auto* ptr=static_cast<const u32*>(top)+(w-512)/2;
        for (int y=0;y<h;++y)
            images[step].insert(images[step].end(),ptr+y*w,ptr+y*w+512);
    }
    if (images[0]!=images[1] || images[2]!=images[3] || images[0]==images[2] ||
        images[4][160*512+240]!=0xff00fb00u)
    {
        std::fprintf(stderr,"Live sprite handoff mismatch: width=%d static=%d moved=%d stale=%d edit=%08x\n",
            width,images[0]!=images[1],images[2]!=images[3],images[0]==images[2],images[4][160*512+240]);
        return false;
    }
    return true;
}

bool CheckLiveCaptureOverlay()
{
    using Frame = std::pair<Pixels,std::vector<u16>>;
    Pixels filtered,unfiltered,blocked,reference;
    auto run=[&](bool enabled,bool improvedRotation,std::array<Frame,7>& frames) {
        auto nds=std::make_unique<NDS>();
        nds->Reset();
        auto& gpu=nds->GPU;
        gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
        auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
        if (!renderer) return false;
        RendererSettings settings {};
        settings.ScaleFactor=2;
        settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=settings.VulkanHighResolutionCapture=true;
        settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        settings.WholeScene2D.CaptureBacked=enabled;
        settings.WholeScene2D.HybridStrictAffineHighRes=improvedRotation;
        settings.WholeScene2D.HybridCleanLegacyCandidate=true;
        settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
        renderer->SetRenderSettings(settings);
        gpu.ScreensEnabled=true;
        gpu.GPU3D.SetEnabled(true,true);
        auto& a=gpu.GPU2D_A;
        auto& b=gpu.GPU2D_B;
        a.Enabled=b.Enabled=a.OBJEnable=true;
        a.DispCnt=(1u<<16)|(1u<<12)|8u;
        a.LayerEnable=17u;
        gpu.MapVRAM_AB(0,0x82);
        for (u32 id=0;id<128;++id) gpu.WriteOAM<u16>(8*id,0x200);
        gpu.WriteOAM<u16>(0,80);
        gpu.WriteOAM<u16>(2,120);
        gpu.WriteOAM<u16>(4,0);
        gpu.WritePalette<u16>(0x202,0x03e0);
        for (u32 i=0;i<32;++i) gpu.WriteVRAM_AOBJ<u8>(i,0x11);
        // A second, transformed OBJ with a diagonal edge and a transparent
        // half. Keep the ordinary OBJ above as a control for the same row.
        gpu.WriteOAM<u16>(8,0x300|80);
        gpu.WriteOAM<u16>(10,152);
        gpu.WriteOAM<u16>(12,1);
        gpu.WriteOAM<u16>(6,174);
        gpu.WriteOAM<u16>(14,65);
        gpu.WriteOAM<u16>(22,u16(-65));
        gpu.WriteOAM<u16>(30,174);
        for (u32 y=0;y<8;++y)
            for (u32 x=0;x<4;++x)
                gpu.WriteVRAM_AOBJ<u8>(32+y*4+x,x*2>y ? 0 : x*2==y ? 1 : 0x11);
        b.BGCnt[2]=0x4084;
        b.BGRotA[0]=b.BGRotD[0]=256;
        Vertex vertices[3] {};
        melonDS::Polygon triangle {};
        TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
        Pixels previous;
        // Repeat the C reader after a frame which neither captures C nor
        // writes a presentation companion. Then edit C before a second
        // delayed read. No stale presentation may hide the guest write.
        for (u32 step=0;step<frames.size()+4;++step)
        {
            const auto legacyBefore=renderer->GetCleanLegacyCount();
            const bool delayed=step>=4 && step<8;
            const bool gap=delayed && !(step&1u);
            const u32 i=step<4 ? step : delayed ? 3 : step-4;
            // On frame 4 a second affine object enters halfway down the
            // first one. A whole-frame fallback must keep the upper half too.
            gpu.WriteOAM<u16>(32,i==4 ? 0x100|88 : 0x200);
            gpu.WriteOAM<u16>(34,156);
            gpu.WriteOAM<u16>(36,0);
            const u32 bank=2+(i&1u), reader=bank^1u;
            gpu.MapVRAM_CD(bank,0x80);
            gpu.MapVRAM_CD(reader,0x84);
            gpu.ScreenSwap=(i&1u)==0;
            b.DispCnt=(1u<<16)|(i ? 5u : 0u);
            b.LayerEnable=i ? 4u : 0u;
            // Only C maps to sub BG. D at MST=4 is sub OBJ, so only
            // odd frames can read the prior bitmap. Invalidate the last one.
            if (i==5 || step==7) gpu.WriteVRAM_BBG<u16>(16,0x83e0);
            gpu.MasterBrightnessB=i==1 ? 0x4008u : 0u;
            gpu.GPU3D.RenderClearAttr1=0x001f0000u|(i&1u ? 0x7c00u : 0x001fu);
            renderer->Start3DRendering();
            gpu.CaptureEnable=!gap;
            gpu.CaptureCnt=gap ? 0 : (1u<<31)|(3u<<20)|(bank<<16);
            if (!gap) renderer->AllocCapture(bank,0,3);
            for (u32 y=0;y<192;++y)
            {
                gpu.VCount=y;
                // Brighten the producer, then darken its isolated reader.
                // OBJ wins ties, so BG0 cannot blend over it. A selected
                // backdrop, however, forces 3D alpha even at EVA:EVB=16:0.
                a.BlendCnt=i==6 && y==75 ? 0x2041u : i==5 ? 0x1041u : 0x00bfu;
                a.EVA=16;
                a.EVB=0;
                b.BlendCnt=i==1 ? 0x1044u : 0x00ffu;
                a.EVY=i==2 ? 8 : 0;
                b.EVY=i==3 && y>=48 ? 8 : 0;
                b.BGYRefInternal[0]=y*256;
                renderer->DrawSprites(y);
                renderer->DrawScanline(y);
                if (i==1 && y==90)
                {
                    renderer->SyncVRAMCapture(bank,0,3,false,false);
                    frames[i].second.push_back(reinterpret_cast<const u16*>(gpu.VRAM[bank])[88*256+100]);
                }
            }
            renderer->VBlank();
            renderer->SwapBuffers();
            gpu.CaptureEnable=false;
            if (gap) continue;
            if (renderer->GetLiveCaptureOverlayScreens()!=(enabled && i<6 ? 1u<<(i&1u) : 0u) ||
                renderer->GetPreviousCaptureOverlayScreens()!=(enabled && step!=7 && (i==1 || i==3) ? 1u<<((i&1u)^1u) : 0u) ||
                (enabled && i<6 && (renderer->GetCleanLegacyCount()!=legacyBefore ||
                    (renderer->GetHybridFallbackScreens()&(1u<<(i&1u))))))
            {
                std::fprintf(stderr,"Live capture step=%u enabled=%d live=%u previous=%u fallback=%u legacy=%llu\n",
                    step,enabled,renderer->GetLiveCaptureOverlayScreens(),renderer->GetPreviousCaptureOverlayScreens(),
                    renderer->GetHybridFallbackScreens(),(unsigned long long)renderer->GetCleanLegacyCount());
                return false;
            }
            if (step==7) continue;
            if (enabled && (i==0 || i==4))
            {
                void *top,*bottom;
                int w,h;
                if (!renderer->GetPresentationFramebuffers(&top,&bottom,w,h) || w!=512 || h!=384) return false;
                auto& region=i==4 ? (improvedRotation ? blocked : reference) : (improvedRotation ? filtered : unfiltered);
                const auto* ptr=static_cast<const u32*>(top);
                for (int y=156;y<196;++y)
                    region.insert(region.end(),ptr+y*w+300,ptr+y*w+340);
            }
            if (enabled && i<=3)
            {
                void *top,*bottom;
                int w,h;
                if (!renderer->GetPresentationFramebuffers(&top,&bottom,w,h) || w!=512 || h!=384) return false;
                const auto* pixels=static_cast<const u32*>(top);
                if (i==2)
                {
                    const auto* live=static_cast<const u32*>(top);
                    previous.assign(live,live+w*h);
                    if ((previous[168*w+248]&0x00ffffffu)!=0x0082ff82u)
                    {
                        std::fprintf(stderr,"Live OBJ brightness missing: %08x\n",previous[168*w+248]);
                        return false;
                    }
                }
                else if (i==3)
                {
                    const auto* reader=static_cast<const u32*>(top);
                    for (u32 p=0;p<previous.size();++p)
                        if (reader[p]!=(p<96u*w ? previous[p] : HalfLayerFade(previous[p],false)))
                        {
                            std::fprintf(stderr,"Isolated reader brightness mismatch at %u: %08x from %08x\n",p,reader[p],previous[p]);
                            return false;
                        }
                }
                else if (!i)
                {
                    previous.assign(pixels,pixels+w*h);
                    for (const u32 pixel : previous)
                        if ((pixel&0x00030303u)!=((pixel>>6u)&0x00030303u))
                        {
                            std::fputs("Hybrid LCD did not expand RGB6 to the full byte range\n",stderr);
                            return false;
                        }
                }
                else for (u32 p=0;p<previous.size();++p)
                {
                    u32 expected=0xff000000u;
                    for (u32 shift:{0u,8u,16u})
                    {
                        const u32 rgb=(previous[p]>>(shift+2u))&63u;
                        const u32 lit=rgb+((63u-rgb)*8u>>4u);
                        expected|=((lit<<2u)|(lit>>4u))<<shift;
                    }
                    if (pixels[p]!=expected)
                    {
                        std::fputs("Retained live overlay lost identity or applied brightness in the wrong phase\n",stderr);
                        return false;
                    }
                }
            }
            if (!ReadLCD(*renderer,frames[i].first)) return false;
            renderer->SyncVRAMCapture(bank,0,3,true,false);
            const auto* captured=reinterpret_cast<const u16*>(gpu.VRAM[bank]);
            frames[i].second.insert(frames[i].second.end(),captured,captured+256*192);
        }
        return true;
    };
    std::array<Frame,7> native,accelerated,rotation;
    if (!run(false,false,native) || !run(true,false,accelerated) || !run(true,true,rotation)) return false;
    if (filtered.empty() || filtered==unfiltered || blocked.empty() || blocked!=reference)
    {
        std::fprintf(stderr,"Live affine overlay missing or partially applied across an overlap (same=%d blocked=%d)\n",
            filtered==unfiltered,blocked!=reference);
        return false;
    }
    if (native!=accelerated || native!=rotation)
    {
        std::fputs("Live capture presentation changed native LCDs or guest RGB555 capture\n",stderr);
        return false;
    }
    return true;
}

bool CheckHybridLCDHandoff(int width)
{
    RestoreWideView restore;
    WideMelon::ApplyConfiguration({width,192,WideMelon::Both});
    // Engine A draws 3D + tiled BG + OBJ. On the next frame engine B
    // displays that capture while A draws a different scene on the other LCD.
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=settings.VulkanHighResolutionCapture=true;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridCleanLegacyCandidate=true;
    settings.WholeScene2D.CaptureBacked=true;
    renderer.SetRenderSettings(settings);
    gpu.ScreensEnabled=true;
    gpu.GPU3D.SetEnabled(true,true);
    auto& a=gpu.GPU2D_A;
    auto& b=gpu.GPU2D_B;
    a.Enabled=b.Enabled=a.OBJEnable=true;
    a.DispCnt=0x11308;
    a.LayerEnable=19;
    a.BGCnt[0]=3;
    a.BGCnt[1]=0x100;
    gpu.MapVRAM_AB(0,0x82);
    gpu.MapVRAM_AB(1,0x81);
    for (u32 i=0;i<256;++i) gpu.WriteOAM<u16>(8*i,0x200);
    gpu.WriteOAM<u16>(0,80);
    gpu.WriteOAM<u16>(2,120);
    gpu.WriteOAM<u16>(4,0);
    gpu.WritePalette<u16>(0x202,0x03e0);
    gpu.WritePalette<u16>(2,0x7fff);
    for (u32 i=0;i<32;++i)
    {
        gpu.WriteVRAM_AOBJ<u8>(i,0x11);
        gpu.WriteVRAM_ABG<u8>(32+i,0x11);
    }
    gpu.WriteVRAM_ABG<u16>(0x800+2*(32*3+5),1);
    b.BGCnt[2]=0x4084;
    b.BGRotA[0]=b.BGRotD[0]=256;
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);

    enum class Change { None, Flip, Gap, Write, Shift, Fade, Master, Overlay, Settings, Inactive, EmptyBG, MappedBG,
                        Hidden, InFront, Hold,
                        Darken, Split, DifferentFactor, DifferentMode, LastRow, FirstStep };
    Pixels neutral;
    const auto check=[&](bool sprites,Change change) {
        const u32 bank=sprites ? 3 : 2;
        Pixels live;
        for (u32 phase=0;phase<2;++phase)
        {
            const u32 dst=bank^phase;
            gpu.MapVRAM_CD(dst,0x80);
            gpu.MapVRAM_CD(dst^1u,0x84);
            gpu.ScreenSwap=!phase;
            const bool tiled=phase && sprites;
            b.OBJEnable=tiled || (phase && change==Change::Overlay);
            b.LayerEnable=!phase ? 0u : tiled ? 16u : b.OBJEnable ? 20u : 4u;
            // An enabled direct bitmap with no sub BG VRAM is transparent.
            // Mapping even one page prevents the OBJ-only reuse proof.
            if (tiled && (change==Change::EmptyBG || change==Change::MappedBG))
            {
                b.LayerEnable|=4u;
                if (change==Change::MappedBG) gpu.MapVRAM_H(7,0x81);
            }
            b.DispCnt=0x10025|(b.LayerEnable<<8);
            b.BlendCnt=phase && change==Change::Fade ? 0xc4 :
                phase && change==Change::Inactive ? (sprites ? 0x2050 : 0x84) : 0;
            b.EVY=change==Change::Inactive ? 0 : 8;
            gpu.MasterBrightnessB=phase && change==Change::Inactive ? 0x8000 : 0;
            gpu.MasterBrightnessA=!phase && change==Change::Master ? 0x4008 : 0;
            if (tiled)
            {
                // Deliberately reverse OAM order within each strip.
                for (u32 i=0;i<12;++i)
                {
                    const u32 x=3-i%4,y=i/4,addr=0x400+i*8;
                    gpu.WriteOAM<u16>(addr,i==5 && change==Change::Gap ? 0x200 : (y*64|0xc00));
                    gpu.WriteOAM<u16>(addr+2,x*64|0xc000|(i==5 && change==Change::Flip ? 0x1000 : 0));
                    gpu.WriteOAM<u16>(addr+4,0xf000|(change==Change::InFront ? 0x400 : 0)|(y*256+x*8));
                }
                // A later indexed sprite straddles two bitmap pieces. At
                // equal priority both pieces hide it. A higher priority
                // sprite must keep the ordinary scanout path.
                const bool extra=change==Change::Hidden || change==Change::InFront;
                gpu.WriteOAM<u16>(0x460,extra ? 44 : 0x200);
                gpu.WriteOAM<u16>(0x462,61);
                gpu.WriteOAM<u16>(0x464,0);
            }
            if (phase && change==Change::Write) gpu.WriteVRAM_BBG<u16>(0,0x83e0);
            if (phase && change==Change::Settings) renderer.SetRenderSettings(settings);
            gpu.GPU3D.RenderClearAttr1=0x001f0000u|(phase ? 0x7c00u : 0x1fu);
            renderer.Start3DRendering();
            gpu.CaptureEnable=true;
            gpu.CaptureCnt=(1u<<31)|(3u<<20)|(dst<<16);
            renderer.AllocCapture(dst,0,3);
            for (u32 y=0;y<192;++y)
            {
                gpu.VCount=y;
                // Alternate engines while varying each LCD independently.
                if (change>=Change::Darken)
                {
                    gpu.MasterBrightnessA=change==Change::Split && y<80 ? 0x4004 : 0x8004;
                    gpu.MasterBrightnessB=gpu.MasterBrightnessA;
                    if (change==Change::DifferentFactor || (change==Change::LastRow && y==191))
                        gpu.MasterBrightnessB=0x8005;
                    if (change==Change::DifferentMode) gpu.MasterBrightnessB=0x4004;
                    if (change==Change::FirstStep) gpu.MasterBrightnessA=0;
                }
                b.BGXRefInternal[0]=change==Change::Shift && y==80 ? 256 : 0;
                b.BGYRefInternal[0]=y*256;
                renderer.DrawSprites(y);
                renderer.DrawScanline(y);
            }
            renderer.VBlank();
            renderer.SwapBuffers();
            gpu.CaptureEnable=false;
            void *top,*bottom;
            int w,h;
            if (!renderer.GetPresentationFramebuffers(&top,&bottom,w,h) || w!=512 || h!=384) return false;
            const auto* pixels=static_cast<const u32*>(top);
            if (!phase) live.assign(pixels,pixels+w*h);
            else if (change==Change::Master || change>=Change::Darken)
            {
                // Start with the neutral filtered scene. Applying master to
                // the already faded producer would lose colour and detail.
                for (int i=0;i<w*h;++i)
                {
                    const int line=i/w/2;
                    const bool brighten=change==Change::DifferentMode || (change==Change::Split && line<80);
                    const int factor=change==Change::Master ? 0 :
                        (change==Change::DifferentFactor || (change==Change::LastRow && line==191)) ? 5 : 4;
                    u32 expected=0xff000000;
                    for (int shift=0;shift<24;shift+=8)
                    {
                        const int c=(neutral[i]>>(shift+2))&63;
                        const int value=brighten ? c+((63-c)*factor)/16 : c-(c*factor+15)/16;
                        expected|=((value<<2)|(value>>4))<<shift;
                    }
                    if (pixels[i]!=expected)
                    {
                        std::fprintf(stderr,"Hybrid brightness sprites=%d change=%d line=%d expected=%08x got=%08x\n",
                            sprites,int(change),line,expected,pixels[i]);
                        return false;
                    }
                }
            }
            else if (std::equal(live.begin(),live.end(),pixels)!=
                     (change==Change::None || change==Change::Inactive || change==Change::EmptyBG ||
                      change==Change::Hidden || change==Change::Hold))
            {
                std::fprintf(stderr,"Hybrid LCD handoff failed: sprites=%d change=%d\n",sprites,int(change));
                return false;
            }
            if (!phase && change==Change::None) neutral=live;
            if (phase && change==Change::Hold)
            {
                // Stop producing new captures. Both independent banks must
                // retain their own filtered image beyond a buffer rotation.
                const auto* other=static_cast<const u32*>(bottom);
                Pixels held(other,other+w*h);
                const u32 display=a.DispCnt;
                a.DispCnt=(2u<<16)|(dst<<18);
                for (int frame=0;frame<6;++frame)
                {
                    if (frame==5) gpu.WriteVRAM_LCDC<u16>(0x06800000+dst*0x20000,0x83e0);
                    for (u32 y=0;y<192;++y)
                    {
                        gpu.VCount=y;
                        gpu.MasterBrightnessA=frame==3 && y==191 ? 0x4010 : 0;
                        b.BGYRefInternal[0]=y*256;
                        renderer.DrawSprites(y);
                        renderer.DrawScanline(y);
                    }
                    renderer.VBlank();
                    renderer.SwapBuffers();
                    if (!renderer.GetPresentationFramebuffers(&top,&bottom,w,h) || w!=512 || h!=384 ||
                        !std::equal(live.begin(),live.end(),static_cast<const u32*>(top)) ||
                        std::equal(held.begin(),held.end(),static_cast<const u32*>(bottom))!=(frame!=3 && frame!=5))
                        return std::fprintf(stderr,"Held Hybrid LCD mismatch, sprites=%d frame=%d\n",sprites,frame),false;
                }
                a.DispCnt=display;
            }
        }
        return true;
    };
    if (width==256)
    {
        for (Change change:{Change::None,Change::Inactive,Change::Flip,Change::Gap,Change::Hidden,
                            Change::InFront,Change::Hold,Change::EmptyBG,Change::MappedBG})
            if (!check(true,change)) return false;
        gpu.MapVRAM_H(7,0);
        for (Change change:{Change::None,Change::Inactive,Change::Write,Change::Shift,Change::Fade,Change::Master,
                            Change::Overlay,Change::Settings,Change::Hold})
            if (!check(false,change)) return false;
        for (Change change:{Change::Darken,Change::Split,Change::DifferentFactor,Change::DifferentMode,Change::LastRow,Change::FirstStep})
            for (bool sprites:{false,true})
                if (!check(sprites,change)) return false;
    }
    gpu.MasterBrightnessB=0;
    // Now A displays an old capture while writing the next one. Each LCD
    // alternates direct VRAM display with either a BG or twelve bitmap OBJ.
    // Only one producer has a menu. A one-pixel mosaic cell must not veto
    // filtering, and showing the old frame must not modify the new capture.
    a.LayerEnable=17;
    a.BlendCnt=0x0f40;
    b.BlendCnt=0x2f40;
    gpu.MasterBrightnessA=0;
    for (u32 i=0;i<12;++i)
    {
        const u32 x=i%4,y=i/4,addr=0x400+i*8;
        gpu.WriteOAM<u16>(addr,y*64|0xc00);
        gpu.WriteOAM<u16>(addr+2,x*64|0xc000);
        gpu.WriteOAM<u16>(addr+4,0xf000|(y*256+x*8));
    }
    // Expanded view adds separate margins. Inspect the original LCD area
    // on both the bitmap reader and the following direct display.
    enum class Clip { TransparentRaster, None, EmptyText, OpaqueText, Sprite, FadedTiles };
    gpu.GPU3D.RenderClearAttr1=0;
    renderer.Start3DRendering();
    for (Clip clip : {Clip::TransparentRaster,Clip::None,Clip::EmptyText,Clip::OpaqueText,Clip::Sprite,Clip::FadedTiles})
    for (u32 menuBank : {2u,3u})
    {
        renderer.SetRenderSettings(settings);
        // A same-priority sprite wins over BG0 even on transparent 3D.
        // Queue the next clear at VBlank, never twice in the same frame.
        const bool transparent=clip==Clip::TransparentRaster;
        a.BGCnt[0]=transparent ? 0 : 3;
        // The window starts on the left edge of a green sprite. Denying
        // an empty text tile should leave the edge filtered. Real clipping
        // of a tile or of the sprite itself must keep the exact boundary.
        // A tiled dialogue box with a zero-strength layer effect still
        // needs the reader's real master brightness on alternating LCDs.
        const bool tiles=clip==Clip::FadedTiles;
        const bool window=clip!=Clip::None && !transparent && !tiles;
        a.LayerEnable=tiles ? 3u : window ? 19u : 17u;
        a.BlendCnt=tiles ? (menuBank==2 ? 0xbf : 0xff) : window ? 0x0342 : 0x0f40;
        a.EVY=0;
        a.WinCnt[0]=clip==Clip::Sprite ? 0x2f : 0x31;
        a.WinCnt[2]=0x3f;
        a.Win0Coords[0]=clip==Clip::Sprite ? 124 : 120;
        a.Win0Coords[1]=180;
        gpu.WriteVRAM_ABG<u16>(0x800+2*(32*10+15),clip==Clip::OpaqueText ? 1 : 0);
        Pixels saved;
        for (u32 phase=0;phase<3;++phase)
        {
            const u32 dst=menuBank^(phase&1u);
            gpu.MapVRAM_CD(dst,0x80);
            gpu.MapVRAM_CD(dst^1u,0x84);
            gpu.ScreenSwap=phase!=1;
            b.OBJEnable=dst==2;
            b.LayerEnable=b.OBJEnable ? 16u : 4u;
            b.DispCnt=0x10025|(b.LayerEnable<<8);
            b.BGXRefInternal[0]=0;
            a.DispCnt=(tiles ? 0x20308 : window ? 0x23308 : 0x21108)|(dst<<18);
            if (tiles) gpu.WriteVRAM_ABG<u16>(0x800+2*(32*10+15),phase ? 0 : 1);
            gpu.WriteOAM<u16>(0,phase ? 0x200 : 0x1000|80);
            gpu.CaptureEnable=true;
            gpu.CaptureCnt=0xc0300010u|(dst<<16);
            renderer.AllocCapture(dst,0,3);
            for (u32 y=0;y<192;++y)
            {
                gpu.VCount=a.OBJMosaicLine=y;
                a.Win0Active=window;
                if (tiles)
                {
                    // Producer, identity reader and direct display have
                    // independent LCD controls. Split inside the glyph.
                    const u16 master=y<84 ? 0x4004 : 0x8002;
                    gpu.MasterBrightnessA=phase==2 ? master : 0x8008;
                    gpu.MasterBrightnessB=phase==1 ? master : 0;
                }
                b.BGYRefInternal[0]=y*256;
                renderer.DrawSprites(y);
                renderer.DrawScanline(y);
            }
            renderer.VBlank();
            gpu.CaptureEnable=false;
            // As in GPU::StartHBlank at line 215, queue the next raster
            // while the current LCD still owns its presentation slot.
            const bool nextTransparent=phase==2 && transparent && menuBank==2;
            gpu.GPU3D.RenderClearAttr1=nextTransparent ? 0 : 0x001f0000u|(phase==2 ? 0x1fu : 0x7c00u);
            renderer.Start3DRendering();
            renderer.SwapBuffers();
            void *top,*bottom;
            int w=0,h=0;
            if (!renderer.GetPresentationFramebuffers(&top,&bottom,w,h) || w!=width*2 || h!=384)
                return std::fprintf(stderr,"Expected captured LCD %dx384, got %dx%d\n",width*2,w,h),false;
            const auto* pixels=static_cast<const u32*>(top)+(w-512)/2;
            if (phase==1)
            {
                for (int y=0;y<h;++y) saved.insert(saved.end(),pixels+y*w,pixels+y*w+512);
                bool filtered=false;
                for (int y=160;y<176;++y)
                    for (int x=236;x<244;++x)
                    {
                        const u32 green=(pixels[y*w+x]>>8)&255u;
                        filtered|=green>10 && green<240;
                    }
                const auto green=[&](int x){return (pixels[168*w+x]>>8)&255u;};
                // Check this edge specifically. The top and bottom edges
                // can still be filtered when the left edge is pixelated.
                bool correct=filtered && green(248)>=240;
                if (clip==Clip::EmptyText)
                    correct&=green(239)>10 && green(240)<240;
                if (clip==Clip::OpaqueText)
                    correct&=green(239)<=10 && green(240)>=240;
                if (clip==Clip::Sprite)
                    correct=green(247)>=240 && green(248)<=10;
                // Palette white is 31 << 1 in RGB6. Darkening by 2/16
                // leaves 54 (219), brightening by 4/16 leaves 62 (251).
                if (tiles)
                    correct=green(239)>0 && green(240)<green(248) && green(248)==219 &&
                        ((pixels[166*w+248]>>8)&255u)==251 && ((pixels[166*w+230]>>8)&255u)==60;
                if (!correct)
                {
                    std::fprintf(stderr,"Hidden capture bank %u clip %u, edge=%u/%u center=%u/%u\n",
                                 menuBank,unsigned(clip),green(239),green(240),green(247),green(248));
                    return false;
                }
            }
            if (phase==2)
            {
                for (int y=0;y<h;++y)
                    if (!std::equal(saved.begin()+y*512,saved.begin()+(y+1)*512,pixels+y*w))
                    {
                        std::fprintf(stderr,"Direct display and bitmap reader disagree on bank %u, row %d, width %d\n",
                                     menuBank,y,width);
                        return false;
                    }
                renderer.SyncVRAMCapture(dst,0,3,true,false);
                if (reinterpret_cast<const u16*>(gpu.VRAM[dst])[84*256+124]==(tiles ? 0xffff : 0x83e0))
                {
                    std::fputs("Menu leaked into the next capture\n",stderr);
                    return false;
                }
            }
        }
    }
    return true;
}

bool CheckTiledCaptureDisplay()
{
    // A hidden source-A scene produces a new image every other display.
    // BG1 is in front of a translucent BG0, which blends with the backdrop.
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=settings.VulkanHighResolutionCapture=true;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.CaptureBacked=true;
    renderer.SetRenderSettings(settings);
    auto& a=gpu.GPU2D_A;
    gpu.ScreensEnabled=gpu.ScreenSwap=a.Enabled=true;
    gpu.GPU3D.SetEnabled(true,true);
    gpu.MapVRAM_AB(0,0x80);
    gpu.MapVRAM_AB(1,0x81);
    a.DispCnt=0x20308;
    a.LayerEnable=3;
    a.BGCnt[0]=2;
    a.BGCnt[1]=0x101;
    a.BlendCnt=0x2040;
    gpu.WritePalette<u16>(0,0x7c00);
    gpu.WritePalette<u16>(2,0x03e0);
    for (u32 i=0;i<32;++i) gpu.WriteVRAM_ABG<u8>(32+i,0x11);
    gpu.GPU3D.RenderClearAttr1=0x0010001fu;
    gpu.GPU3D.RenderClearAttr2=0x7fffu;
    // The opening selects A+B with weights 16 and 0. Direct source A
    // leaves the second feedback plane for a RAM copy. Compare each LCD
    // against its own capture mode, since only the blend rounds to RGB555.
    constexpr u32 opening=0xc0300010u,direct=0x80300000u;
    auto frame=[&](u32 control,bool tile,Pixels& image,bool latePriority=false,u16 tileColor=0x83e0) {
        gpu.WriteVRAM_ABG<u16>(0x800+2*(32*10+15),tile ? 1 : 0);
        renderer.Start3DRendering();
        gpu.CaptureEnable=control!=0;
        gpu.CaptureCnt=control;
        if (control) renderer.AllocCapture(0,0,3);
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            // A late change behind BG0 invalidates the whole foreground proof,
            // even when the changed row happens to contain transparent tiles.
            a.BGCnt[1]=latePriority && y==191 ? 0x103 : 0x101;
            gpu.GPU2D_B.BGYRefInternal[0]=y*256;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        gpu.CaptureEnable=false;
        void *top,*bottom;
        int w,h;
        if (!renderer.GetPresentationFramebuffers(&top,&bottom,w,h) || w!=512 || h!=384) return false;
        const auto* pixels=static_cast<const u32*>(top);
        image.assign(pixels,pixels+w*h);
        if (control)
        {
            renderer.SyncVRAMCapture(0,0,3,true,false);
            const auto* vram=reinterpret_cast<const u16*>(gpu.VRAM[0]);
            // Alpha 16 gives 17/32 red and 15/32 blue, reduced to RGB555.
            constexpr u16 backdrop=0x8000u|(14u<<10)|16u;
            for (u32 y=0;y<192;++y)
                for (u32 x=0;x<256;++x)
                    if (vram[256*y+x]!=(tile && x/8==15 && y/8==10 ? tileColor : backdrop))
                        return std::fprintf(stderr,"Unexpected guest capture %04x at %u,%u\n",vram[256*y+x],x,y),false;
        }
        return true;
    };
    Pixels initial,held,repeated,replacing,empty,edited,writing;
    if (!frame(opening,true,initial) || !frame(0,false,held) || !frame(0,false,repeated) ||
        !frame(opening,false,replacing) || !frame(0,true,empty)) return false;
    const auto green=[](const Pixels& image,u32 x) {return (image[168*512+x]>>8)&255u;};
    if (held!=repeated || held!=replacing || green(held,239)<10 || green(held,240)>245 ||
        green(held,248)<245 || green(empty,248)>10 || held[0]!=empty[0])
        return std::fprintf(stderr,"Tiled capture edge %u/%u, centre %u->%u, repeat %d, replace %d\n",
            green(held,239),green(held,240),green(held,248),green(empty,248),held==repeated,held==replacing),false;
    // LCD brightness must not become part of a bank's cached picture.
    Pixels faded,restored;
    if (!frame(opening,true,writing)) return false;
    gpu.MasterBrightnessA=0x8008;
    if (!frame(0,false,faded)) return false;
    gpu.MasterBrightnessA=0;
    if (!frame(0,false,restored) || restored!=held || green(faded,239)==0 ||
        green(faded,240)>=green(faded,248) || green(faded,248)>130)
        return std::fprintf(stderr,"Lost pre-master capture during fade or release\n"),false;

    // A display-only switch must not evict the other bank's companion.
    gpu.MapVRAM_CD(3,0x80);
    a.DispCnt|=3u<<18;
    if (!frame(0,false,initial)) return false;
    a.DispCnt&=~(3u<<18);
    if (!frame(0,false,restored) || restored!=held)
        return std::fprintf(stderr,"Lost tiled capture across LCDC bank switch\n"),false;
    gpu.WriteVRAM_LCDC<u16>(0x06800000+2*(150*256+8),0x801f);
    if (!frame(0,false,edited) || green(edited,239)!=green(held,239) ||
        green(edited,240)!=green(held,240) || edited[300*512+16]==held[300*512+16])
        return std::fprintf(stderr,"A distant LCDC edit lost the edge or hid the write\n"),false;
    if (!frame(opening,false,replacing) || !frame(0,true,empty)) return false;
    // Overwrite one tile in LCDC, leaving the rest of the bank intact.
    // Check its flat interior independently of the fallback filter kernel.
    for (u32 y=80;y<88;++y)
        for (u32 x=120;x<128;++x)
            gpu.WriteVRAM_LCDC<u16>(0x06800000+2*(y*256+x),0x83e0);
    if (!frame(0,false,edited)) return false;
    if (green(edited,248)<245 || edited[0]!=empty[0])
        return std::fprintf(stderr,"Capture after LCDC edit: centre %08x, background %08x -> %08x\n",
            edited[168*512+248],empty[0],edited[0]),false;
    // Changing only EVY must not turn a real layer effect into a no-op.
    // Check the guest pixels in frame() as well as the retained LCD edge.
    a.BlendCnt=0x20c2;
    a.EVY=0;
    if (!frame(direct,true,writing) || !frame(0,false,restored) || green(restored,239)<10 ||
        green(restored,240)>245 || green(restored,248)<245)
        return std::fprintf(stderr,"Zero-strength darkening disabled tiled capture filtering\n"),false;
    a.EVY=16;
    if (!frame(direct,true,writing,false,0x8000) || !frame(0,false,restored) ||
        (restored[168*512+248]&0xffffffu))
        return std::fprintf(stderr,"Active darkening lost on captured tiles\n"),false;
    a.EVY=0;
    a.BlendCnt=0x2040;
    Pixels rejected;
    if (!frame(direct,true,writing,true) || !frame(0,false,rejected)) return false;
    if (green(rejected,239)!=0 || green(rejected,240)<245)
        return std::fprintf(stderr,"A late priority change reused the tiled foreground\n"),false;
    // When the sub engine presents a RAM copy of the same bank, neither
    // view should get a filtered companion that the other cannot retain.
    auto& sub=gpu.GPU2D_B;
    gpu.MapVRAM_CD(2,0x84);
    sub.Enabled=true;
    sub.DispCnt=0x10405;
    sub.LayerEnable=4;
    sub.BGCnt[2]=0x4084;
    sub.BGRotA[0]=256;
    sub.BGRotD[0]=0; // The game supplies the source row on each line.
    for (u32 off=0;off<CaptureCopyTracker::ImageBytes;off+=2)
        gpu.WriteVRAM_BBG<u16>(off,reinterpret_cast<const u16*>(gpu.VRAM[0])[off/2]);
    VulkanScanoutProbe::StageSubBitmapCopy(renderer,0,gpu.VRAM[0]);
    Pixels copied;
    if (!frame(direct,true,writing) || !frame(0,false,copied) || copied!=rejected)
        return std::fprintf(stderr,"A copied capture received a screen-local tiled foreground\n"),false;
    return true;
}

bool CheckDisplayModeBrightness()
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=gpu.GetRenderer();
    RendererSettings settings {};
    settings.ScaleFactor=4;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::NNEDI3;
    gpu.ScreensEnabled=gpu.ScreenSwap=gpu.GPU2D_A.Enabled=true;
    gpu.GPU2D_A.LayerEnable=0;
    gpu.MapVRAM_AB(0,0x80);
    using Mode=RendererSettings::WholeScene2DScaleMode;
    for (Mode mode:{Mode::ConservativeHybridUpscale,Mode::FinalNativeUpscale})
    for (u32 direct:{2u,3u})
    {
        settings.VulkanSceneMode=mode;
        renderer.SetRenderSettings(settings);
        // Switch from a uniform graphics backdrop to identical VRAM or
        // FIFO pixels during a fade. No visible seam belongs at the switch.
        for (u32 brightness:{0x8010u,0x4010u,0x8008u})
        {
            const u16 color=brightness==0x4010 ? 0 : 0x7fff;
            gpu.MasterBrightnessA=brightness;
            gpu.WritePalette<u16>(0,color);
            for (u32 i=0;i<256*192;++i) gpu.WriteVRAM_LCDC<u16>(0x06800000+i*2,color);
            std::fill_n(gpu.DispFIFOBuffer,256,color);
            for (u32 y=0;y<192;++y)
            {
                gpu.VCount=y;
                gpu.GPU2D_A.DispCnt=(y<35 ? 1u : direct)<<16;
                renderer.DrawSprites(y);
                renderer.DrawScanline(y);
            }
            renderer.VBlank();
            renderer.SwapBuffers();
            Pixels native;
            void *top,*bottom;
            int w,h;
            if (!ReadLCD(renderer,native) || !renderer.GetPresentationFramebuffers(&top,&bottom,w,h) ||
                w!=1024 || h!=768) return false;
            const auto* pixels=static_cast<const u32*>(top);
            // Half-dark white is RGB6 31, expanded to 125. Checking the
            // level also catches applying the fade twice on both sides.
            const u32 expected=brightness==0x4010 ? 0xffffffu : brightness==0x8010 ? 0u : 0x7d7d7du;
            const auto flat=[expected](const u32* p,u32 n) {
                return std::all_of(p,p+n,[expected](u32 c){return (c&0xffffffu)==expected;});
            };
            if (!flat(native.data(),256*192) || !flat(pixels,w*h))
                return std::fprintf(stderr,"Brightness seam mode %u display %u master %x: native %08x/%08x enhanced %08x/%08x/%08x\n",
                    unsigned(mode),direct,brightness,native[0],native[35*256],pixels[0],pixels[140*w],pixels[180*w]),false;
        }
    }
    return true;
}

bool CheckFlatCaptureBrightnessRelease()
{
    constexpr u32 width=256,height=192,area=width*height,scale=2;
    constexpr u32 white=0xffffffffu, flatCapture=0xfffbfbfbu;
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=scale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=settings.VulkanHighResolutionCapture=true;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.CaptureBacked=true;
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    gpu.GPU3D.SetEnabled(true,true);
    auto& main=gpu.GPU2D_A;
    auto& sub=gpu.GPU2D_B;
    main.Enabled=sub.Enabled=true;
    main.DispCnt=(1u<<16)|8u;
    main.LayerEnable=1u;
    sub.BGCnt[2]=0x4084u;
    sub.BGRotA[0]=sub.BGRotD[0]=256;
    const auto frame=[&](bool split,Pixels& raw,Pixels& lcd) {
        for (u32 y=0;y<height;++y)
        {
            gpu.VCount=y;
            if (split) gpu.MasterBrightnessB=y<100u ? 0x4010u : 0u;
            sub.BGYRefInternal[0]=y*256u;
            renderer->DrawSprites(y);
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
        raw.clear();
        void *top,*bottom;
        int w,h;
        if (!ReadLCD(*renderer,raw) || !renderer->GetPresentationFramebuffers(&top,&bottom,w,h) ||
            w!=width*scale || h!=height*scale) return false;
        const auto* pixels=static_cast<const u32*>(bottom);
        lcd.assign(pixels,pixels+w*h);
        return true;
    };
    Pixels raw,lcd;
    const auto capture=[&](u32 rgb) {
        gpu.MapVRAM_CD(2,0x80);
        gpu.GPU3D.RenderNumPolygons=0;
        gpu.GPU3D.RenderClearAttr1=0x001f0000u|rgb;
        gpu.GPU3D.RenderClearAttr2=0x7fffu;
        renderer->Start3DRendering();
        sub.DispCnt=1u<<16;
        sub.LayerEnable=0;
        gpu.CaptureEnable=true;
        gpu.CaptureCnt=(1u<<31)|(3u<<20)|(2u<<16);
        renderer->AllocCapture(2,0,3);
        if (!frame(false,raw,lcd)) return false;
        gpu.CaptureEnable=false;
        gpu.MapVRAM_CD(2,0x84);
        sub.DispCnt=(1u<<16)|5u;
        sub.LayerEnable=4u;
        return true;
    };
    const auto all=[](const Pixels& pixels,u32 color) {
        return std::all_of(pixels.begin(),pixels.end(),[&](u32 pixel) { return pixel==color; });
    };
    if (!capture(0x7fffu) || !frame(true,raw,lcd) || raw[area]!=white || raw.back()!=flatCapture || !all(lcd,white) ||
        !frame(false,raw,lcd) || raw[area]!=flatCapture || !all(lcd,white) ||
        !frame(false,raw,lcd) || !all(lcd,flatCapture))
    {
        std::fputs("Flat capture failed to hold the physical endpoint for exactly one extra handoff\n",stderr);
        return false;
    }
    const u32 edited=160*width;
    gpu.WriteVRAM_BBG<u16>(edited*sizeof(u16),0x801fu);
    if (!frame(true,raw,lcd) || all(lcd,white) || raw[area+edited]!=0xfffb0000u || raw.back()!=flatCapture)
    {
        std::fputs("Edited capture incorrectly reused the flat endpoint proof\n",stderr);
        return false;
    }
    if (!capture(0x03e0u) || !frame(true,raw,lcd) || raw[area]!=white || raw.back()==flatCapture || all(lcd,white))
    {
        std::fputs("Nonwhite capture incorrectly replaced by a full-screen endpoint\n",stderr);
        return false;
    }
    return true;
}

bool CheckLayerReconstructionRoutes(bool cleanLegacySupported)
{
    auto nds=std::make_unique<NDS>();
    nds->Reset();
    auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor=2;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.WholeScene2D.HybridCleanLegacyCandidate=true;
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled=true;
    gpu.GPU3D.SetEnabled(true,true);
    auto& a=gpu.GPU2D_A;
    a.Enabled=gpu.GPU2D_B.Enabled=true;
    a.DispCnt=(1u<<16)|8u;
    a.LayerEnable=1;
    gpu.GPU2D_B.DispCnt=1u<<16;
    gpu.WritePalette<u16>(0,0x7c00);
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    renderer->Start3DRendering();
    auto frame=[&](bool mainOnTop,bool split,bool objWindow) {
        const auto downloads=renderer->LCDDownloads;
        for (u32 y=0;y<192;++y)
        {
            gpu.VCount=y;
            gpu.ScreenSwap=mainOnTop ^ (split && y>=96);
            a.DispCnt=(1u<<16)|8u|((objWindow && y==48) ? (1u<<15) : 0u);
            renderer->DrawSprites(y);
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
        std::vector<Vulkan::WindowPixels> screens;
        return renderer->GetWindowPixels(screens) && screens.size()==2 &&
            screens[0].Width==512 && screens[1].Width==512 && renderer->LCDDownloads==downloads && !renderer->RasterReadbackCopies();
    };
    if (cleanLegacySupported && !(frame(false,false,false) && renderer->GetCleanLegacyCount()==1 &&
        frame(true,false,false) && renderer->GetCleanLegacyCount()==2 &&
        frame(true,true,false) && renderer->GetCleanLegacyCount()==2 &&
        frame(true,false,true) && renderer->GetCleanLegacyCount()==2))
    {
        std::fputs("Clean Hybrid candidate disagreed with physical LCD routing or OBJ-window admission\n",stderr);
        return false;
    }

    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::OverlayOperatorUpscale;
    renderer->SetRenderSettings(settings);
    if (cleanLegacySupported && !(frame(true,false,false) && renderer->GetHybridEndpointScreens()==1u && renderer->GetHybridFallbackScreens()==2u &&
        frame(false,false,false) && renderer->GetHybridEndpointScreens()==2u && renderer->GetHybridFallbackScreens()==1u &&
        frame(true,true,false) && renderer->GetHybridEndpointScreens()==3u && renderer->GetHybridFallbackScreens()==3u))
    {
        std::fputs("Overlay mode did not follow per-row demand across LCD swaps\n",stderr);
        return false;
    }

    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::LegacyNativeUpscale;
    settings.WholeScene2D.ForegroundOverlay=true;
    renderer->SetRenderSettings(settings);
    gpu.MapVRAM_AB(0,0x81);
    a.LayerEnable=3;
    a.BGCnt[0]=1;
    a.BGCnt[1]=0x100;
    gpu.WritePalette<u16>(2,0x03e0);
    for (u32 i=0;i<32;i+=4) gpu.WriteVRAM_ABG<u16>(i,0x1111);
    if (!frame(true,false,false) || renderer->GetNativeStackForegroundCount()!=1)
    {
        std::fputs("Native Stack did not reconstruct an admitted 2D foreground\n",stderr);
        return false;
    }
    using View=WholeScene2DDebugView;
    for (const auto view : {View::NativeTopColor,View::NativeSecondColor,View::NativeMeta,
                            View::UpscaledTopColor,View::UpscaledSecondColor,View::UpscaledMeta,View::UpscaledCoverage})
    {
        Pixels top,bottom;
        int width,height;
        const int scale=view==View::NativeTopColor || view==View::NativeSecondColor || view==View::NativeMeta ? 1 : 2;
        if (!renderer->ReadWholeScene2DDebugView(0,view,width,height,top,nullptr,nullptr) ||
            width!=256*scale || height!=192*scale ||
            !renderer->ReadWholeScene2DDebugView(1,view,width,height,bottom,nullptr,nullptr) ||
            bottom.size()!=top.size())
        {
            std::fputs("Native Stack diagnostic did not publish both completed LCD operands\n",stderr);
            return false;
        }
        if (view==View::NativeTopColor && (top.front()!=0xff00fb00u || bottom.front()==top.front()))
        {
            std::fputs("Native Stack diagnostic lost physical LCD routing\n",stderr);
            return false;
        }
    }
    a.BlendCnt=0x0241;
    a.EVA=a.EVB=8;
    if (!frame(true,false,false) || renderer->GetNativeStackForegroundCount()!=1)
    {
        std::fputs("Native Stack admitted a foreground that needs to blend with 3D\n",stderr);
        return false;
    }
    return true;
}
}

int RunVulkanScanoutTests()
{
    Vulkan::Context context;
    if (!context.Init()) return 77;
    VkPhysicalDeviceProperties properties {};
    vkGetPhysicalDeviceProperties(context.GetPhysicalDevice(), &properties);
    if (!CheckPipelineCacheIdentity(properties))
    {
        std::fputs("Vulkan pipeline cache compatibility checks failed\n", stderr);
        return 1;
    }
    for (const auto [scale,band] : {std::pair{2u,4u},std::pair{3u,8u},std::pair{4u,2u},std::pair{8u,1u}})
    {
        VulkanHybridCompositor compositor(context,scale);
        VulkanHybridCompositor::LCDRows requested;
        requested[0].set(9);
        const auto covered=compositor.CoverDispatchRows(requested);
        if (context.GetDispatchBase() ?
            (covered[0].count()!=band || !covered[0].test(9) || covered[1].any()) :
            (!covered[0].all() || !covered[1].all()))
        {
            std::fputs("Hybrid dispatch did not cover the requested native rows\n",stderr);
            return 1;
        }
    }
    if (!CheckRepeatedMainBGWrites() || !CheckBitmapTextHandoff()) return 1;
    for (int i=0;i<=int(RendererSettings::GLScaleAlgorithm::CuNNy4x32);++i)
        if (!CheckDeferredTextWrites(RendererSettings::GLScaleAlgorithm(i))) return 1;
    for (int scale : {2,4})
        for (int i=0;i<=int(RendererSettings::GLScaleAlgorithm::CuNNy4x32);++i)
            if (!CheckDeferredTextWrites(RendererSettings::GLScaleAlgorithm(i),
                    RendererSettings::AffineAlphaReconstruction::Automatic,scale)) return 1;
    // 3x output uses 2x cached sources.
    if (!CheckDeferredTextWrites(RendererSettings::GLScaleAlgorithm::ArtCNN,
                                 RendererSettings::AffineAlphaReconstruction::Automatic,3)) return 1;
    if (!CheckDeferredTextWrites(RendererSettings::GLScaleAlgorithm::XBRZ,
                                 RendererSettings::AffineAlphaReconstruction::NNEDI3)) return 1;
    {
        auto scene = std::make_unique<NDS>();
        scene->Reset();
        scene->GPU.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*scene));
        if (!TestScenes::CheckLiveAffineLayers(scene->GPU, false))
        {
            std::fputs("Live 3D affine companion stability failed\n", stderr);
            return 1;
        }
    }
    if (!CheckBackgroundArtwork() || !CheckIdentityAffineTileRouting()) return 1;
    for (auto algorithm:{RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::GLScaleAlgorithm::NNEDI3})
        if (!CheckLocalizedAffineBackground(algorithm)) return 1;
    if (!CheckHiddenBackground(false) || !CheckHiddenBackground(true)) return 1;
    for (int i=0;i<=int(RendererSettings::GLScaleAlgorithm::CuNNy4x32);++i)
        if (!CheckAffineArtwork(RendererSettings::GLScaleAlgorithm(i)))
            return std::fprintf(stderr,"Affine artwork failed for filter %d\n",i),1;
    if (!CheckAffineSpriteCoverageSupport()) return 1;
    for (u32 scale:{2u,4u})
        for (bool text:{false,true})
            if (!CheckScanoutArtworkSmoothing(scale,text)) return 1;
    if (!CheckOrderedBackgroundCoverage()) { std::fputs("Ordered BG coverage test failed\n",stderr); return 1; }
    if (!CheckFractionalBackground() || !CheckFractionalBackground(true) || !CheckFractionalBackground(true,true)) return 1;
    if (!CheckIndependentPaneSprites()) return std::fprintf(stderr,"Independent Hybrid pane sprites failed\n"),1;
    if (!CheckAffineSpriteOverFractionalBackground()) return 1;
    if (!CheckFractionalTextOverBlendedBackground() || !CheckFractionalTextOverBlendedBackground(true)) return 1;
    if (!CheckStationaryTextStackOverDarkenedAffine(false) ||
        !CheckStationaryTextStackOverDarkenedAffine(true)) return 1;
    if (!CheckStreamedBitmapRows()) { std::fprintf(stderr,"Streamed bitmap row test failed\n"); return 1; }
    if (!CheckCoveredBitmapWrites()) { std::fprintf(stderr,"Covered bitmap write test failed\n"); return 1; }
    if (!CheckDisplayModeBrightness()) { std::fprintf(stderr,"Display mode brightness test failed\n"); return 1; }
    if (!CheckEmpty3DAffineArtwork()) { std::fprintf(stderr,"Transparent 3D artwork test failed\n"); return 1; }
    if (!CheckScanoutFragmentedRows()) return 1;
    if (!CheckScanoutDiagnosticColors()) return 1;
    if (!CheckEnhancedCaptureFeedbackRounding()) return 1;
    if (!CheckCaptureDebugLayout()) return 1;
    if (!CheckPostprocessCaptureResolve()) return 1;
    if (!CheckLegacyFilteredCapture(RendererSettings::GLScaleAlgorithm::Spline36) ||
        !CheckLegacyFilteredCapture(RendererSettings::GLScaleAlgorithm::Spline36,342) ||
        !CheckLegacyFilteredCapture(RendererSettings::GLScaleAlgorithm::ArtCNN)) return 1;
    const bool layerProducts=properties.limits.maxPerStageDescriptorStorageBuffers>=11 &&
        properties.limits.maxDescriptorSetStorageBuffers>=11;
    if (!CheckLayerReconstructionRoutes(layerProducts) ||
        (layerProducts && (!CheckIndependentNativePresentation() || !CheckExpandedMovieTiming() ||
            !CheckWindowedAffineFilterInput(256) || !CheckWindowedAffineFilterInput(342)))) return 1;
    if (layerProducts && (!CheckLiveSpriteHandoff(256) || !CheckLiveSpriteHandoff(342) || !CheckLiveCaptureOverlay() ||
        !CheckHybridLCDHandoff(256) || !CheckHybridLCDHandoff(342) ||
        !CheckTiledCaptureDisplay() || !CheckFlatCaptureBrightnessRelease())) return 1;
    for (auto size : {0u,1u,2u,3u}) {
        for (bool composed : {false,true}) {
            for (bool midRead : {false,true}) {
                Observation reference, actual;
                if (!Run(false,midRead,size,composed,reference)) {std::fprintf(stderr,"Invalid scanout reference size=%u midRead=%d composed=%d\n",size,midRead,composed);return 1;}
                if (!Run(true,midRead,size,composed,actual)) {std::fprintf(stderr,"Invalid GPU scanout size=%u midRead=%d composed=%d\n",size,midRead,composed);return 1;}
                auto equal=[&](const auto& a,const auto& b,const char* product) {
                    if (a.size()!=b.size()) return false;
                    auto diff=std::mismatch(a.begin(),a.end(),b.begin(),b.end());
                    if(diff.first==a.end() && diff.second==b.end())return true;
                    std::fprintf(stderr,"%s size=%u midRead=%d composed=%d at %zu reference=%x actual=%x\n",product,size,
                        midRead,composed,size_t(diff.first-a.begin()),unsigned(*diff.first),unsigned(*diff.second));
                    return false;
                };
                if (!equal(reference.lcd,actual.lcd,"LCD") || !equal(reference.feedback,actual.feedback,"VRAM LCD") ||
                    !equal(reference.bank,actual.bank,"bank") || reference.reads!=actual.reads) return 1;
            }
        }
    }
    Observation native, enhanced;
    const bool nativeOK=Run(true,true,3,false,native);
    const bool enhancedOK=Run(true,true,3,false,enhanced,2);
    if (!nativeOK || !enhancedOK || native.bank!=enhanced.bank || native.reads!=enhanced.reads || native.lcd!=enhanced.lcd)
    {
        std::fprintf(stderr,"Enhanced scanout failed (native=%d enhanced=%d bank=%d reads=%d LCD=%d)\n",
                     nativeOK,enhancedOK,native.bank==enhanced.bank,native.reads==enhanced.reads,native.lcd==enhanced.lcd);
        return 1;
    }
    const auto spline=RendererSettings::GLScaleAlgorithm::Spline36;
    const auto xbrz=RendererSettings::GLScaleAlgorithm::XBRZ;
    Observation splineFrame, xbrzFrame;
    for (const auto filter : {&spline,&xbrz})
    {
        auto& frame=filter==&spline ? splineFrame : xbrzFrame;
        if (!Run(true,true,3,false,frame,2,filter) || native.lcd!=frame.lcd || native.bank!=frame.bank ||
            native.reads!=frame.reads || native.feedback!=frame.feedback)
        {
            std::fprintf(stderr,"GPU final filter %d changed the native LCD or guest capture\n",int(*filter));
            return 1;
        }
    }
    if (splineFrame.presentation==xbrzFrame.presentation)
    {
        std::fputs("Final screen scaler selection did not affect the GPU presentation\n",stderr);
        return 1;
    }
    if (enhanced.retainedDisplay.empty() || enhanced.retainedDisplay!=xbrzFrame.retainedDisplay)
    {
        std::fputs("A guest write to one half of a capture row dropped the intact enhanced half\n",stderr);
        return 1;
    }
    for (bool aligned : {false,true})
    {
        Observation retained, filteredRetained;
        if (!Run(true,false,3,false,retained,2,nullptr,RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale,aligned) ||
            !Run(true,false,3,false,filteredRetained,2,&xbrz,RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale,aligned) ||
            retained.retainedDisplay.empty() || retained.retainedDisplay!=filteredRetained.retainedDisplay)
        {
            std::fprintf(stderr,"Final filter replaced already enhanced VRAM display rows (aligned=%d)\n",aligned);
            return 1;
        }
    }
    using SceneMode=RendererSettings::WholeScene2DScaleMode;
    constexpr VkDeviceSize MiB=1024*1024;
    const ReducedPresentation compactHybrid{{16*MiB,~0u},4,false};
    const ReducedPresentation lowerScale{{8*MiB,~0u},3,false};
    const ReducedPresentation nativeOnly{{2*MiB,~0u},1,false};
    const ReducedPresentation fewerBindings{{VK_WHOLE_SIZE,4},2,true};
    Observation limitedBindings;
    if (!Run(true,true,3,false,limitedBindings,2,&spline,SceneMode::ConservativeHybridUpscale,false,&fewerBindings) ||
        limitedBindings.presentation!=splineFrame.presentation || limitedBindings.retainedDisplay!=splineFrame.retainedDisplay ||
        limitedBindings.bank!=native.bank || limitedBindings.reads!=native.reads ||
        limitedBindings.lcd!=native.lcd || limitedBindings.feedback!=native.feedback)
    {
        std::fputs("Low-binding Vulkan device did not retain final screen upscaling and capture\n",stderr);
        return 1;
    }
    for (const auto* reduced : {&compactHybrid,&lowerScale,&nativeOnly})
    {
        Observation frame;
        if (!Run(true,true,3,false,frame,4,&spline,SceneMode::ConservativeHybridUpscale,false,reduced) ||
            frame.bank!=native.bank || frame.reads!=native.reads || frame.lcd!=native.lcd || frame.feedback!=native.feedback)
        {
            std::fprintf(stderr,"Scanout presentation fallback to %ux changed native LCD or guest capture\n",reduced->scale);
            return 1;
        }
    }
    for (const auto mode : {SceneMode::OverlayOperatorUpscale,SceneMode::ConservativeHybridUpscale,SceneMode::LegacyNativeUpscale})
    {
        Observation frame;
        if (!Run(true,true,3,false,frame,2,&spline,mode) || native.lcd!=frame.lcd || native.bank!=frame.bank ||
            native.reads!=frame.reads || native.feedback!=frame.feedback || frame.presentation==splineFrame.presentation)
        {
            std::fprintf(stderr,"Scanout presentation mode %d did not compose a distinct GPU image with unchanged guest capture\n",int(mode));
            return 1;
        }
    }
    Observation mixedCapture;
    if (!Run(true,false,3,false,mixedCapture,2,&spline,SceneMode::ConservativeHybridUpscale,true)) return 1;

    // Verify per-device movie pipeline warmup gating and zero pre-detection buffer allocation.
    {
        RendererSettings offSettings{};
        offSettings.ScaleFactor = 2;
        offSettings.VulkanSceneMode = SceneMode::ConservativeHybridUpscale;
        offSettings.VulkanFinalNativeUpscale = true;
        offSettings.VulkanFinalUpscaleAlgorithm = RendererSettings::GLScaleAlgorithm::Spline36;
        offSettings.CutsceneScaler = 0;

        auto ndsOff = std::make_unique<NDS>();
        VulkanScanoutRenderer offRenderer(*ndsOff);
        if (!offRenderer.Init()) return 1;
        offRenderer.SetRenderSettings(offSettings);
        const auto& offCtx = VulkanScanoutProbe::Context(offRenderer);
        if (offCtx.HasCachedCutsceneCompositePipeline() ||
            offCtx.HasCachedTextureRepackPipeline(true) ||
            offCtx.HasCachedTextureRepackPipeline(false) ||
            VulkanScanoutProbe::Movies(offRenderer) != nullptr)
        {
            std::fputs("Movie pipeline warmup ran while CutsceneScaler was disabled\n", stderr);
            return 1;
        }

        auto autoSettings = offSettings;
        autoSettings.CutsceneScaler = RendererSettings::CutsceneAuto;
        auto ndsAuto = std::make_unique<NDS>();
        VulkanScanoutRenderer autoRenderer(*ndsAuto);
        if (!autoRenderer.Init()) return 1;
        autoRenderer.SetRenderSettings(autoSettings);
        const auto& autoCtx = VulkanScanoutProbe::Context(autoRenderer);
        auto* movies = VulkanScanoutProbe::Movies(autoRenderer);
        if (!autoCtx.HasCachedCutsceneCompositePipeline() ||
            !autoCtx.HasCachedTextureRepackPipeline(true) ||
            autoCtx.HasCachedTextureRepackPipeline(false) ||
            autoCtx.HasCachedArtCNNPipeline(1, 2, false, true, false, true) ||
            autoCtx.HasCachedArtCNNPipeline(1, 2, false, false, false, false) ||
            !movies || movies->Output(0).buffer != VK_NULL_HANDLE || movies->Output(1).buffer != VK_NULL_HANDLE)
        {
            std::fputs("Movie pipeline warmup did not match Spline36 gating or allocated movie buffers eagerly\n", stderr);
            return 1;
        }

        // Verify ArtCNN warmup warms selected screen + cutscene/texture pipelines without warming ArtCNNDN conv passes.
        auto artSettings = autoSettings;
        artSettings.ScaleFactor = 4;
        artSettings.VulkanFinalUpscaleAlgorithm = RendererSettings::GLScaleAlgorithm::ArtCNN;
        artSettings.TextureScaling.Enabled = true;
        artSettings.TextureScaling.Algorithm = RendererSettings::GLScaleAlgorithm::ArtCNN;
        auto ndsArt = std::make_unique<NDS>();
        VulkanScanoutRenderer artRenderer(*ndsArt);
        if (!artRenderer.Init()) return 1;
        artRenderer.SetRenderSettings(artSettings);
        const auto& artCtx = VulkanScanoutProbe::Context(artRenderer);
        auto* artMovies = VulkanScanoutProbe::Movies(artRenderer);
        if (!artCtx.HasCachedCutsceneCompositePipeline() ||
            !artCtx.HasCachedTextureRepackPipeline(false) ||
            !artCtx.HasCachedArtCNNPipeline(0, 4, false, true, false, true) ||
            !artCtx.HasCachedArtCNNPipeline(11, 4, false, true, false, true) ||
            !artCtx.HasCachedArtCNNPipeline(0, 4, false, false, false, false) ||
            !artCtx.HasCachedArtCNNPipeline(11, 4, false, false, false, false) ||
            artCtx.HasCachedArtCNNPipeline(1, 4, true, true, false, true) ||
            artCtx.HasCachedArtCNNPipeline(1, 4, true, false, false, false) ||
            !artMovies || artMovies->Output(0).buffer != VK_NULL_HANDLE || artMovies->Output(1).buffer != VK_NULL_HANDLE)
        {
            std::fputs("ArtCNN warmup did not populate expected screen and movie/texture pipelines cleanly\n", stderr);
            return 1;
        }
        // Pass 9 is shared between ArtCNN and ArtCNNDN and between textureRGBA8=false/true;
        // Pass 1 is model-specific, while passes 0/10/11 are shared across ArtCNN/ArtCNNDN.
        if (artCtx.GetArtCNNPipeline(9, 4, false, true, false, true) !=
            artCtx.GetArtCNNPipeline(9, 4, true, true, false, false))
        {
            std::fputs("Expected ArtCNN pass 9 to share cached pipeline across denoise and textureRGBA8 flags\n", stderr);
            return 1;
        }
        if (artCtx.GetArtCNNPipeline(11, 4, false, true, false, true) !=
            artCtx.GetArtCNNPipeline(11, 4, true, true, false, true))
        {
            std::fputs("Expected ArtCNN pass 11 to share cached pipeline across denoise flag\n", stderr);
            return 1;
        }

        using Key = Vulkan::ArtworkPipelineKey;
        using Alpha = RendererSettings::AffineAlphaReconstruction;
        using Algorithm = RendererSettings::GLScaleAlgorithm;
        const auto& helpers = VulkanScanoutProbe::Raster(offRenderer).WarmupArtwork;
        if (!helpers.empty()) return 1;
        auto artwork = offSettings;
        artwork.VulkanFinal3DResolve = true;
        artwork.WholeScene2D.HybridStrictAffineHighRes = true;
        artwork.WholeScene2D.HybridStrictAffineSourceEnhancement = true;
        artwork.WholeScene2D.HybridAffineAlpha = Alpha::NNEDI3;
        artwork.VulkanFinalUpscaleAlgorithm = Algorithm::NNEDI3;
        offRenderer.SetRenderSettings(artwork);
        const auto checkHelpers = [&](std::vector<Key> expected) {
            if (VulkanScanoutProbe::HasSpritePlanes(offRenderer) || helpers.size() != expected.size()) return false;
            for (auto key : expected)
                if (std::find(helpers.begin(), helpers.end(), key) == helpers.end()) return false;
            std::vector<Vulkan::Context::PipelineWarmupJob> missing;
            offCtx.CollectArtworkWarmupJobs(expected, missing);
            const bool ready = missing.empty();
            offCtx.CommitWarmupJobs(missing);
            return ready;
        };
        if (!checkHelpers({Key::Padding(false,false,8), Key::Padding(false,true), Key::Mask(false,2,Alpha::NNEDI3),
                           Key::OrdinaryOBJ(2), Key::Padding(true,false), Key::Padding(true,true),
                           Key::Mask(true,2,Alpha::NNEDI3), Key::MapCopy(2,false)}))
        {
            std::fputs("Hybrid sprite/background helpers were not warmed without sprite buffers\n", stderr);
            return 1;
        }
        // Changing only artwork settings must not require a new 3D raster.
        artwork.WholeScene2D.HybridNNEDI3PremultipliedRGB = true;
        offRenderer.SetRenderSettings(artwork);
        if (!checkHelpers({Key::Padding(false,false,8), Key::OrdinaryOBJ(2), Key::Padding(true,false), Key::MapCopy(2,false)}))
            return 1;
        artwork.WholeScene2D.HybridNNEDI3PremultipliedRGB = false;
        artwork.VulkanFinalUpscaleAlgorithm = Algorithm::CuNNy4x32;
        artwork.WholeScene2D.HybridAffineAlpha = Alpha::Bilinear;
        offRenderer.SetRenderSettings(artwork);
        if (!checkHelpers({Key::Padding(false,false,6), Key::Mask(false,2,Alpha::Bilinear), Key::OrdinaryOBJ(2),
                           Key::Padding(true,false), Key::Mask(true,2,Alpha::Bilinear)}))
            return 1;
        artwork.WholeScene2D.HybridAffineAlpha = Alpha::NativeMask;
        offRenderer.SetRenderSettings(artwork);
        if (!checkHelpers({Key::Padding(false,false,6), Key::Padding(true,false)})) return 1;

        artwork.VulkanHighResolutionCapture = false;
        artwork.WholeScene2D.FinalUpscaleRender3DNative = true;
        artwork.VulkanFinalUpscaleAlgorithm = Algorithm::Spline36;
        artwork.WholeScene2D.HybridStrictAffineTopTextBG = false;
        artwork.WholeScene2D.HybridStrictAffineSourceEnhancement = false;
        offRenderer.SetRenderSettings(artwork);
        if (!checkHelpers({Key::Padding(false,false)})) return 1;
        artwork.WholeScene2D.HybridStrictAffineTopTextBG = true;
        offRenderer.SetRenderSettings(artwork);
        if (!checkHelpers({Key::Padding(false,false), Key::Padding(true,false,3), Key::MapCopy(2,false)})) return 1;

        Vulkan::Context lifecycleCtx;
        if (!lifecycleCtx.Init()) return 1;
        std::vector<Vulkan::Context::PipelineWarmupJob> jobs;
        const auto ordinary = Key::OrdinaryOBJ(2);
        const auto copy = Key::MapCopy(4,false);
        lifecycleCtx.CollectArtworkWarmupJobs({ordinary,copy,ordinary}, jobs);
        if (jobs.size() != 2) return 1;
        jobs.front().Compile(lifecycleCtx);
        const auto warmedSprite = jobs.front().Pipeline;
        lifecycleCtx.CommitWarmupJobs(jobs); // Simulate failure of the copy job.
        const auto recoveredCopy = lifecycleCtx.GetArtworkPipeline(copy);
        if (!warmedSprite || lifecycleCtx.GetArtworkPipeline(ordinary).Pipeline != warmedSprite ||
            !recoveredCopy.Pipeline || lifecycleCtx.GetArtworkPipeline(copy).Pipeline != recoveredCopy.Pipeline ||
            lifecycleCtx.GetArtworkPipeline(Key::MapCopy(2,false)).Pipeline == recoveredCopy.Pipeline)
            return 1;
        lifecycleCtx.CollectCuNNyHalfWarmupJobs(false, jobs);
        lifecycleCtx.CollectCuNNyHalfWarmupJobs(true, jobs);
        if (!jobs.empty())
        {
            std::fputs("CuNNy FP16 warmup ran without opt-in\n", stderr);
            return 1;
        }
        lifecycleCtx.CollectMovieWarmupJobs(
            RendererSettings::CutsceneScalerIndex(RendererSettings::GLScaleAlgorithm::Spline36), 2, jobs);
        if (jobs.size() != 2)
        {
            std::fputs("Unexpected warmup job count for Spline36 cutscene mode\n", stderr);
            return 1;
        }
        for (auto& job : jobs)
            job.Pipeline = Vulkan::CreateComputePipeline(lifecycleCtx, job.Layout, job.Module, job.Flags, nullptr);
        lifecycleCtx.CommitWarmupJobs(jobs);
        if (!lifecycleCtx.HasCachedCutsceneCompositePipeline() || !lifecycleCtx.HasCachedTextureRepackPipeline(true))
        {
            std::fputs("Warmup commit did not populate context cache\n", stderr);
            return 1;
        }
        // Verify ArtCNN warmup job deduplication and Reset() cleanup.
        lifecycleCtx.CollectArtCNNWarmupJobs(2, false, true, false, true, jobs);
        lifecycleCtx.CollectArtCNNWarmupJobs(2, false, true, false, true, jobs);
        if (jobs.size() != 11)
        {
            std::fputs("Unexpected deduplicated ArtCNN warmup job count for 2x\n", stderr);
            return 1;
        }
        for (auto& job : jobs)
            job.Pipeline = Vulkan::CreateComputePipeline(lifecycleCtx, job.Layout, job.Module, job.Flags, nullptr);
        lifecycleCtx.CommitWarmupJobs(jobs);
        if (!lifecycleCtx.HasCachedArtCNNPipeline(0, 2, false, true, false, true) ||
            !lifecycleCtx.HasCachedArtCNNPipeline(10, 2, false, true, false, true))
        {
            std::fputs("ArtCNN warmup commit did not populate context cache\n", stderr);
            return 1;
        }
        lifecycleCtx.Reset();
        if (lifecycleCtx.HasCachedCutsceneCompositePipeline() ||
            lifecycleCtx.HasCachedTextureRepackPipeline(true) ||
            lifecycleCtx.HasCachedArtCNNPipeline(0, 2, false, true, false, true))
        {
            std::fputs("Context::Reset did not clear cached movie and ArtCNN pipelines\n", stderr);
            return 1;
        }
        // A device restart can change precision. Simulate one rejected warmup
        // pipeline and require only that pass to recover on first use.
        lifecycleCtx.RequestCNNHalf = true;
        if (!lifecycleCtx.Init()) return 1;
        lifecycleCtx.CollectArtworkWarmupJobs({ordinary,copy}, jobs);
        if (jobs.size() != 2) return 1;
        for (auto& job : jobs) job.Compile(lifecycleCtx);
        lifecycleCtx.CommitWarmupJobs(jobs);
        lifecycleCtx.CollectArtCNNWarmupJobs(2, false, true, false, true, jobs);
        VkPipeline warmed = VK_NULL_HANDLE;
        for (auto& job : jobs)
        {
            if (job.ArtCNNKey.Pass == 1) continue;
            job.Pipeline = Vulkan::CreateComputePipeline(lifecycleCtx, job.Layout, job.Module, job.Flags, nullptr);
            if (job.ArtCNNKey.Pass == 0) warmed = job.Pipeline;
        }
        lifecycleCtx.CommitWarmupJobs(jobs);
        if (!warmed || lifecycleCtx.GetArtCNNPipeline(0, 2, false, true, false, true) != warmed ||
            lifecycleCtx.HasCachedArtCNNPipeline(1, 2, false, true, false, true))
        {
            std::fputs("ArtCNN failed warmup affected other passes or survived device reset\n", stderr);
            return 1;
        }
        const auto recovered = lifecycleCtx.GetArtCNNPipeline(1, 2, false, true, false, true);
        if (!recovered || lifecycleCtx.GetArtCNNPipeline(1, 2, false, true, false, true) != recovered)
        {
            std::fputs("ArtCNN failed warmup pass was not recovered and cached\n", stderr);
            return 1;
        }
        if (lifecycleCtx.GetCutsceneCompositePipeline() == VK_NULL_HANDLE ||
            lifecycleCtx.GetTextureRepackPipeline(true) == VK_NULL_HANDLE ||
            lifecycleCtx.GetArtCNNPipeline(0, 2, true, false, false, false) == VK_NULL_HANDLE)
        {
            std::fputs("Lazy movie or ArtCNN pipeline creation failed after Context::Reset\n", stderr);
            return 1;
        }
        // Both layout variants must be deduplicated and cached independently.
        for (bool nativeLayer : {false, true})
        {
            lifecycleCtx.CollectCuNNyHalfWarmupJobs(nativeLayer, jobs);
            lifecycleCtx.CollectCuNNyHalfWarmupJobs(nativeLayer, jobs);
        }
        if (jobs.size() != (lifecycleCtx.SupportsCNNHalf() ? 12u : 0u))
        {
            std::fputs("Unexpected CuNNy screen/layer warmup count\n", stderr);
            return 1;
        }
        if (lifecycleCtx.SupportsCNNHalf())
        {
            VkPipeline warmedHalf[2][6]{};
            for (auto& job : jobs)
            {
                if (job.Target != Vulkan::Context::PipelineWarmupJob::Kind::CuNNyHalf ||
                    job.Key0 >= 2 || job.Key1 >= 6) return 1;
                // Simulate failure of the layer input pass only.
                if (job.Key0 == 1 && job.Key1 == 0) continue;
                job.Pipeline = Vulkan::CreateComputePipeline(lifecycleCtx, job.Layout, job.Module, job.Flags, nullptr);
                warmedHalf[job.Key0][job.Key1] = job.Pipeline;
            }
            lifecycleCtx.CommitWarmupJobs(jobs);
            for (bool nativeLayer : {false, true})
            {
                for (u32 pass = 0; pass < 6; ++pass)
                {
                    const auto pipeline = lifecycleCtx.GetCuNNyHalfPipeline(nativeLayer, pass);
                    if (!pipeline || (pipeline != warmedHalf[nativeLayer][pass] && !(nativeLayer && pass == 0)) ||
                        pipeline != lifecycleCtx.GetCuNNyHalfPipeline(nativeLayer, pass))
                    {
                        std::fputs("CuNNy half warmup reuse or per-pass recovery failed\n", stderr);
                        return 1;
                    }
                }
                lifecycleCtx.CollectCuNNyHalfWarmupJobs(nativeLayer, jobs);
                if (!jobs.empty()) return 1;
            }
        }
        // FP16 warms all six convolutions from the disk cache even in builds
        // without a shader pack. The FP32 resolve still needs the pack to warm.
        const bool packed = Vulkan::HasBuiltinComputeShader(VulkanCuNNyShaders::Pass(0, 2, 1, 1, true, false));
        if (packed || lifecycleCtx.SupportsCNNHalf())
        {
            lifecycleCtx.CollectMovieWarmupJobs(
                RendererSettings::CutsceneScalerIndex(RendererSettings::GLScaleAlgorithm::CuNNy4x32), 4, jobs);
            VkPipeline artwork[7]{};
            for (auto& job : jobs)
            {
                job.Pipeline = Vulkan::CreateComputePipeline(lifecycleCtx, job.Layout, job.Module, job.Flags, nullptr);
                if (job.Target == Vulkan::Context::PipelineWarmupJob::Kind::CuNNyArtwork && job.Key0 < 7)
                    artwork[job.Key0] = job.Pipeline;
            }
            lifecycleCtx.CommitWarmupJobs(jobs);
            const u32 expectedPasses = packed ? 7 : 6;
            for (u32 pass = 0; pass < expectedPasses; ++pass)
            {
                if (!artwork[pass] || lifecycleCtx.GetCuNNyArtworkPipeline(pass, 4) != artwork[pass] ||
                    (pass < 6 && lifecycleCtx.GetCuNNyArtworkPipeline(pass, 2) != artwork[pass]))
                {
                    std::fprintf(stderr, "CuNNy warmup missed artwork pass %u (FP16 %d)\n", pass, lifecycleCtx.SupportsCNNHalf());
                    return 1;
                }
            }
        }
        lifecycleCtx.Reset();
        if (lifecycleCtx.GetPipelineCache() != VK_NULL_HANDLE)
        {
            std::fputs("Vulkan pipeline cache survived device reset\n", stderr);
            return 1;
        }
        if (lifecycleCtx.GetCuNNyHalfPipeline(false, 0) || lifecycleCtx.GetCuNNyHalfPipeline(true, 0))
        {
            std::fputs("CuNNy FP16 pipelines survived device reset\n", stderr);
            return 1;
        }
    }
    std::puts("GPU scanout: both LCDs, text/3D priority, windows, palette/tile changes, brightness, swap, direct and composed capture, wrapping, GPU VRAM display and mid-capture ARM9 access exact");
    return 0;
}
