// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef OGLRENDERER_ENABLED
#include "frontend/glad/glad.h"
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include "GPU_OpenGL.h"
#endif
#include "GPU3D_Vulkan.h"
#include "NDS.h"
#include "VulkanTestScene.h"
#include "WideMelon.h"
#include <cstdio>
#include <memory>
#include <cstring>
using namespace melonDS;
namespace
{
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Expanded Vulkan raster: %s\n",why);return ok;}
#ifdef OGLRENDERER_ENABLED
class ReferenceRenderer:public GLRenderer
{
public:
    explicit ReferenceRenderer(NDS& nds):GLRenderer(nds,true){}
    void Render3D(){Rend3D->RenderFrame();}
};
#endif
bool Case(const Vulkan::Context& context,u32 width,u32 height,u32 scale)
{
    const auto saved=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration State;~Restore(){WideMelon::ApplyConfiguration(State);}} restore{saved};
    auto wide=saved;wide.Width=width;wide.Height=height;wide.Method=WideMelon::Renderer;
    wide.ExpandNarrowBorders=false;WideMelon::ApplyConfiguration(wide);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU.GPU3D;
    std::vector<u8> vram(4*0x20000);
    for(u32 bank=0;bank<4;++bank)for(u32 i=0;i<0x20000;++i)
        nds->GPU.VRAM[bank][i]=vram[bank*0x20000+i]=u8(i*17u+bank*43u);
    VulkanRenderer3D raster(gpu,const_cast<Vulkan::Context&>(context));
    if(!raster.Init())return false;
    raster.SetRenderSettings(scale);raster.SetNativePresentationEnabled(true);
    melonDS::Polygon triangle{};Vertex vertices[3]{};TestScenes::SetTriangle(gpu,triangle,vertices);
    const s32 positions[3][2]{{8,8},{8,s32(height)-8},{s32(width)-8,8}};
    for(u32 i=0;i<3;++i)
    {
        vertices[i].FinalPosition[0]=positions[i][0]*256/width;
        vertices[i].FinalPosition[1]=positions[i][1]*192/height;
        vertices[i].HiresPosition[0]=positions[i][0]*16*256/width;
        vertices[i].HiresPosition[1]=positions[i][1]*16*192/height;
        vertices[i].NativeSourceValid=true;
        vertices[i].NativeSourcePosition[1]=positions[i][1]*16-s32(height-192)*8;
    }
    gpu.RenderDispCnt=0;gpu.RenderClearAttr1=0;gpu.RenderClearAttr2=0x7FFF;
#ifdef OGLRENDERER_ENABLED
    ReferenceRenderer reference(*nds);if(!reference.Init())return false;
    RendererSettings settings{};settings.ScaleFactor=scale;settings.HiresCoordinates=scale>1;
    reference.SetRenderSettings(settings);
    int current,total;while(reference.NeedsShaderCompile())reference.ShaderCompileStep(current,total);
#endif
    for(bool edges:{false,true})
    {
        gpu.RenderDispCnt=edges?1u<<5:0u;
        raster.RenderFrame();
        const auto expanded=raster.GetExpandedRasterImage();
        if(!Check(expanded&&expanded->View.width==width*scale&&expanded->View.height==height*scale&&
            expanded->Storage.Extent.width>=expanded->View.width&&expanded->Storage.Extent.height>=expanded->View.height&&
            expanded->NativeCenter.offset.x==s32((width-256)*scale/2)&&expanded->NativeCenter.offset.y==s32((height-192)*scale/2),
            "logical extent, padded storage or native-center view is incorrect"))return false;
        int w,h,nw,nh;std::vector<u32> pixels,native;
        if(!raster.ReadExpandedRasterRGBA(w,h,pixels)||!raster.ReadRasterRGBA(nw,nh,native))return false;
        if(!Check(w==s32(width*scale)&&h==s32(height*scale)&&nw==256*s32(scale)&&nh==192*s32(scale),
            "expanded/native readback exposes storage padding"))return false;
        for(int y=0;y<nh;++y)for(int x=0;x<nw;++x)
            if(!Check(native[y*nw+x]==pixels[(y+expanded->NativeCenter.offset.y)*w+x+expanded->NativeCenter.offset.x],
                "native image differs from expanded raster's exact center"))return false;
        if(scale==1)
        {
            const u32* guest=raster.ReadNativeRaster();if(!guest)return false;
            for(size_t p=0;p<native.size();++p)
            {
                u32 color=0;
                for(u32 shift=0;shift<24;shift+=8)color|=(((native[p]>>shift)&255u)>>2u)<<shift;
                if(!Check((guest[p]&0x003F3F3Fu)==color,"guest-native readback uses padded expanded stride"))return false;
            }
        }
        u32 marginPixels=0;
        for(int y=0;y<h;++y)for(int x=0;x<w;++x)
            if((x<expanded->NativeCenter.offset.x||x>=expanded->NativeCenter.offset.x+nw||
                y<expanded->NativeCenter.offset.y||y>=expanded->NativeCenter.offset.y+nh)&&(pixels[y*w+x]>>24))++marginPixels;
        if(!Check(marginPixels>100,"expanded raster contains no newly visible geometry"))return false;
#ifdef OGLRENDERER_ENABLED
        reference.Render3D();std::vector<u32> gl;int gw,gh;
        if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Expanded3D,gw,gh,gl)||gw!=w||gh!=h)return false;
        for(size_t i=0;i<pixels.size();++i)
            if(!Check((pixels[i]&0xFFFCFCFCu)==(gl[i]&0xFFFCFCFCu),"expanded raster differs from production OpenGL Compute"))
            {std::fprintf(stderr,"%ux%u scale=%u edges=%u pixel=%zu VK=%08x GL=%08x\n",width,height,scale,edges,i,pixels[i],gl[i]);return false;}
#endif
        for(u32 bank=0;bank<4;++bank)
            if(!Check(std::memcmp(nds->GPU.VRAM[bank],vram.data()+bank*0x20000,0x20000)==0,"expanded raster modifies guest VRAM"))return false;
        std::printf("Expanded raster %ux%u %ux edges=%u: %u margin pixels, center exact, padded bounds excluded\n",width,height,scale,edges,marginPixels);
    }
    return true;
}

bool TransitionCase(const Vulkan::Context& context,u32 scale)
{
    const auto saved=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration State;~Restore(){WideMelon::ApplyConfiguration(State);}} restore{saved};
    constexpr u32 width=344,height=258;
    auto wide=saved;wide.Width=width;wide.Height=height;wide.ExpandNarrowBorders=false;
    WideMelon::ApplyConfiguration(wide);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU.GPU3D;
    VulkanRenderer3D raster(gpu,const_cast<Vulkan::Context&>(context));if(!raster.Init())return false;
    raster.SetRenderSettings(scale);
    melonDS::Polygon polygons[2]{};Vertex vertices[2][4]{};
    for(u32 p=0;p<2;++p)
    {
        auto& poly=polygons[p];poly.NumVertices=4;poly.VTop=0;poly.VBottom=2;
        poly.FacingView=true;poly.WideOrthographic=true;poly.Attr=31u<<16;
        const s32 left=p?210:0,right=p?256:40;
        // Counterclockwise in framebuffer coordinates, matching the raster fixture.
        const s32 xy[4][2]{{left,0},{left,192},{right,192},{right,0}};
        for(u32 i=0;i<4;++i)
        {
            auto& v=vertices[p][i];poly.Vertices[i]=&v;poly.FinalZ[i]=500;poly.FinalW[i]=4096;
            v.NativeSourceValid=true;v.Position[3]=4096;v.FinalColor[0]=511;
            for(u32 axis=0;axis<2;++axis)
            {
                const s32 extent=axis?height:width,native=axis?192:256;
                v.NativeSourcePosition[axis]=xy[i][axis]*16;
                v.FinalPosition[axis]=(xy[i][axis]+(extent-native)/2)*native/extent;
                // Invert the expanded integer projection upward so the authored
                // native outer edge still lands exactly on that raster edge.
                v.HiresPosition[axis]=((xy[i][axis]+(extent-native)/2)*16*native+extent-1)/extent;
            }
        }
        gpu.RenderPolygonRAM[p]=&poly;
    }
    gpu.RenderNumPolygons=2;gpu.RenderDispCnt=0;gpu.RenderClearAttr1=(31u<<16)|(31u<<10);gpu.RenderClearAttr2=0x7FFF;
#ifdef OGLRENDERER_ENABLED
    ReferenceRenderer reference(*nds);if(!reference.Init())return false;
    RendererSettings settings{};settings.ScaleFactor=scale;settings.HiresCoordinates=scale>1;
    reference.SetRenderSettings(settings);int current,total;
    while(reference.NeedsShaderCompile())reference.ShaderCompileStep(current,total);
#endif
    std::vector<u32> baseline;
    for(bool extend:{false,true})
    {
        WideMelon::ExtendWindows=extend;raster.RenderFrame();
        int w,h,nw,nh;std::vector<u32> pixels,native;
        if(!raster.ReadExpandedRasterRGBA(w,h,pixels)||!raster.ReadRasterRGBA(nw,nh,native))return false;
        if(!extend)baseline=native;
        else if(native!=baseline)
        {
            for(size_t i=0;i<native.size();++i)if(native[i]!=baseline[i])
            {std::fprintf(stderr,"Transition center scale=%u xy=%zu,%zu before=%08x after=%08x\n",scale,i%nw,i/nw,baseline[i],native[i]);break;}
            return Check(false,"solid transition extension changes native center");
        }
        if(!Check(((pixels[0]>>16)&255u)==(extend?0u:255u),"paired solid transition does not follow the outer canvas"))return false;
#ifdef OGLRENDERER_ENABLED
        reference.Render3D();std::vector<u32> gl;int gw,gh;
        if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Expanded3D,gw,gh,gl)||gw!=w||gh!=h)return false;
        for(size_t i=0;i<pixels.size();++i)
            if(!Check((pixels[i]&0xFFFCFCFCu)==(gl[i]&0xFFFCFCFCu),"solid transition raster differs from GL"))return false;
#endif
        for(u32 p=0;p<2;++p)for(u32 i=0;i<4;++i)
            if(!Check(vertices[p][i].NativeSourcePosition[1]==(i==1||i==2?3072:0),"transition mutates DS vertex source"))return false;
        std::printf("Expanded solid transition %ux extend=%u: full GL comparison, native center exact\n",scale,extend);
    }
    return true;
}
bool CutoutCase(const Vulkan::Context& context,u32 width,u32 height,u32 scale)
{
    const auto saved=WideMelon::CurrentConfiguration();
    struct Restore{WideMelon::Configuration State;~Restore(){WideMelon::ApplyConfiguration(State);}} restore{saved};
    auto wide=saved;wide.Width=width;wide.Height=height;wide.Method=WideMelon::Renderer;
    wide.ExpandNarrowBorders=false;WideMelon::ApplyConfiguration(wide);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& owner=nds->GPU;auto& gpu=owner.GPU3D;
    owner.MapVRAM_AB(0,0x83);owner.MapVRAM_E(4,0x83);
    melonDS::Polygon polygon{};Vertex vertices[4]{};
    polygon.NumVertices=4;polygon.VTop=0;polygon.VBottom=2;polygon.FacingView=true;
    polygon.WideOrthographic=true;polygon.Translucent=true;polygon.Attr=31u<<16;polygon.TexParam=1u<<26;
    const s32 xy[4][2]{{0,0},{0,192},{256,192},{256,0}};
    for(u32 i=0;i<4;++i)
    {
        auto& v=vertices[i];polygon.Vertices[i]=&v;polygon.FinalZ[i]=500;polygon.FinalW[i]=4096;
        v.Position[3]=4096;v.NativeSourceValid=true;
        for(u32 c=0;c<3;++c)v.FinalColor[c]=511;
        for(u32 axis=0;axis<2;++axis)
        {
            const s32 extent=axis?height:width,native=axis?192:256;
            v.NativeSourcePosition[axis]=xy[i][axis]*16;
            v.FinalPosition[axis]=(xy[i][axis]+(extent-native)/2)*native/extent;
            v.HiresPosition[axis]=((xy[i][axis]+(extent-native)/2)*16*native+extent-1)/extent;
            v.TexCoords[axis]=xy[i][axis]?128:0;
        }
    }
    gpu.RenderPolygonRAM[0]=&polygon;gpu.RenderNumPolygons=1;gpu.RenderDispCnt=1;
    gpu.RenderClearAttr1=(31u<<16)|(31u<<5);gpu.RenderClearAttr2=0x7FFF;
    VulkanRenderer3D raster(gpu,const_cast<Vulkan::Context&>(context));if(!raster.Init())return false;
    raster.SetRenderSettings(scale);raster.SetNativePresentationEnabled(true);
#ifdef OGLRENDERER_ENABLED
    // Texture dirty/coherence state is owned by a GPU, so independent backends
    // need independent GPU owners when testing mutable source contents.
    auto referenceNDS=std::make_unique<NDS>();referenceNDS->Reset();auto& referenceGPU=referenceNDS->GPU;
    referenceGPU.MapVRAM_AB(0,0x83);referenceGPU.MapVRAM_E(4,0x83);
    referenceGPU.GPU3D.RenderPolygonRAM[0]=&polygon;referenceGPU.GPU3D.RenderNumPolygons=1;
    referenceGPU.GPU3D.RenderDispCnt=gpu.RenderDispCnt;referenceGPU.GPU3D.RenderClearAttr1=gpu.RenderClearAttr1;
    referenceGPU.GPU3D.RenderClearAttr2=gpu.RenderClearAttr2;
    ReferenceRenderer reference(*referenceNDS);if(!reference.Init())return false;
    RendererSettings settings{};settings.ScaleFactor=scale;settings.HiresCoordinates=scale>1;
    reference.SetRenderSettings(settings);int current,total;
    while(reference.NeedsShaderCompile())reference.ShaderCompileStep(current,total);
#endif
    for(bool uniform:{true,false})
    {
        for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x)owner.VRAM_A[y*8+x]=(x>=2&&x<6&&y>=2&&y<6)?0x01:0xE1;
        *reinterpret_cast<u16*>(owner.VRAM_E+2)=0;*reinterpret_cast<u16*>(owner.VRAM_E+4)=31;
        if(!uniform)owner.VRAM_A[0]=0xE2;
        owner.VRAMDirty[0][0]=true;owner.VRAMDirty[4][0]=true;
        const std::vector<u8> guestTexture(owner.VRAM_A,owner.VRAM_A+128*1024);
        const std::vector<u8> guestPalette(owner.VRAM_E,owner.VRAM_E+64*1024);
#ifdef OGLRENDERER_ENABLED
        std::memcpy(referenceGPU.VRAM_A,guestTexture.data(),guestTexture.size());
        std::memcpy(referenceGPU.VRAM_E,guestPalette.data(),guestPalette.size());
        referenceGPU.VRAMDirty[0][0]=true;referenceGPU.VRAMDirty[4][0]=true;
#endif
        std::vector<u32> nativeBaseline;
        for(bool extend:{false,true})
        {
            WideMelon::ExtendWindows=extend;raster.RenderFrame();
            int w,h,nw,nh;std::vector<u32> pixels,native;
            if(!raster.ReadExpandedRasterRGBA(w,h,pixels)||!raster.ReadRasterRGBA(nw,nh,native))return false;
            if(!extend)nativeBaseline=native;
            else if(!Check(native==nativeBaseline,"cutout margin copy changes native raster pixels"))return false;
            const u32 expected=uniform&&extend?0:0x0000FC00u;
            const s32 left=(width-256)*scale/2,top=(height-192)*scale/2;
            for(s32 y=0;y<h;++y)for(s32 x=0;x<w;++x)
                if(x<left||x>=left+256*s32(scale)||y<top||y>=top+192*s32(scale))
                    if(!Check((pixels[y*w+x]&0x00FCFCFCu)==expected,"cutout margins differ from closed-frame proof/fallback"))return false;
#ifdef OGLRENDERER_ENABLED
            reference.Render3D();int gw,gh;std::vector<u32> gl;
            if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Expanded3D,gw,gh,gl)||gw!=w||gh!=h)return false;
            for(size_t i=0;i<pixels.size();++i)
                if((pixels[i]&0xFFFCFCFCu)!=(gl[i]&0xFFFCFCFCu))
                {std::fprintf(stderr,"Cutout %ux%u scale=%u uniform=%u extend=%u xy=%zu,%zu vk=%08x gl=%08x\n",width,height,scale,uniform,extend,i%w,i/w,pixels[i],gl[i]);return Check(false,"cutout raster differs from GL");}
#endif
            if(!Check(!std::memcmp(owner.VRAM_A,guestTexture.data(),guestTexture.size())&&
                !std::memcmp(owner.VRAM_E,guestPalette.data(),guestPalette.size()),"cutout extension changes guest VRAM"))return false;
            for(u32 i=0;i<4;++i)for(u32 axis=0;axis<2;++axis)
                if(!Check(vertices[i].NativeSourcePosition[axis]==xy[i][axis]*16,"cutout mutates guest vertices"))return false;
        }
    }
    std::printf("Expanded cutout %ux%u %ux: GL/native/guest parity and nonuniform-source rejection passed\n",width,height,scale);
    return true;
}
}
static int ExpandedRasterTests(bool cutoutsOnly)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="expanded-raster";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext gl;gl.setFormat(format);if(!gl.create())return 77;
    QOffscreenSurface surface;surface.setFormat(gl.format());surface.create();if(!gl.makeCurrent(&surface))return 77;
    if(!gladLoadGLLoader([](const char* name)->void*{return reinterpret_cast<void*>(QOpenGLContext::currentContext()->getProcAddress(name));}))return 1;
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(cutoutsOnly)
    {
        for(const auto dimensions:{std::array<u32,3>{342,192,1},{342,192,2},{344,258,2}})
            if(!CutoutCase(context,dimensions[0],dimensions[1],dimensions[2]))return 1;
    }
    else
    {
        for(const auto dimensions:{std::array<u32,3>{342,192,1},{342,192,2},{256,258,1},{344,258,2},{384,288,3}})
            if(!Case(context,dimensions[0],dimensions[1],dimensions[2]))return 1;
        // Feed the same custom-aspect/FOV resolver used by both frontends into
        // GPU storage/centre/crop checks, including a maximum 300% field and a
        // tall view. These are extent checks, not game-specific camera proofs.
        for(const auto view:{std::array<u32,4>{16,9,150,4},{4,3,300,1},{1,2,100,2}})
        {
            const auto extent=WideMelon::ResolveCustomView(view[0],view[1],view[2]);
            if(!Check(extent.Valid,"custom aspect/FOV fixture is unsupported")||
                !Case(context,extent.Width,extent.Height,view[3]))return 1;
        }
        for(u32 scale:{1u,2u})if(!TransitionCase(context,scale))return 1;
    }
    return 0;
}
int RunVulkanExpandedRasterTests(){return ExpandedRasterTests(false);}
int RunVulkanWideCutoutTests(){return ExpandedRasterTests(true);}
