// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef OGLRENDERER_ENABLED
#include "frontend/glad/glad.h"
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include "GPU_OpenGL.h"
#include "GLTextureAF.h"
#include "GPU3D_TexcacheOpenGL.h"
#endif
#include "GPU3D_Vulkan.h"
#include "VulkanTextureAF.h"
#include "TextureSamplingTests.h"
#include <tuple>
#include "NDS.h"
#include "GPU3D_TextureSamplingPolicy.h"
#include "VulkanTextureScaler.h"
#include "VulkanTextureMipWorkspace.h"
#include "GPU3D_TextureMipPolicy.h"
#include "GPU3D_TexcacheDecode.h"
#include "VulkanTestScene.h"
#include "MovieDetector.h"
#include <cstdio>
#include <memory>
#include <cstring>
using namespace melonDS;
using namespace melonDS::TextureSamplingTests;
bool TestConnectedTextureAF(Vulkan::Context& context,Sampling sampling);
bool TestVulkanNativeFilterIntegration();
namespace {
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Texture inset: %s\n",why);return ok;}
// The cropped and unpadded neural regressions retain a separate exact oracle.
// Alpha and support are exact in both modes. Count errors on the artwork itself
// so an empty LCD cannot hide a missing feature.
bool CompareTextureRaster(const std::vector<u32>& actual,const std::vector<u32>& gl,
                          u32 maxChannel,u64 maxDifferent,u64 maxSum)
{
    u64 different=0,sum=0;u32 maximum=0;
    for(size_t i=0;i<gl.size();++i) {
        if((actual[i]>>24)!=(gl[i]>>24))return false;
        u32 error=0;
        for(int shift:{0,8,16}) {
            const u32 channel=std::abs(int((actual[i]>>shift)&252)-int((gl[i]>>shift)&252));
            sum+=channel;error=std::max(error,channel);
        }
        different+=error!=0;maximum=std::max(maximum,error);
    }
    if(different)std::printf("Displayed texture: %llu differing pixels, max RGB8 %u, summed RGB8 %llu, exact alpha\n",
        (unsigned long long)different,maximum,(unsigned long long)sum);
    return maximum<=maxChannel && different<=maxDifferent && sum<=maxSum;
}
bool ScaledMipProducts(Vulkan::Context& context)
{
    constexpr u32 width=32,height=32,scale=2;
    const u32 levels=TextureMipmapLevelCount(width*scale,height*scale,1);
    std::vector<u32> pixels(width*height);
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)
    {const int dx=int(x)-16,dy=int(y)-16;pixels[y*width+x]=0x0000FF00u|(dx*dx+dy*dy<144?0xFF000000u:0);}
    PadTransparentTextureRGBFast(width,height,pixels.data());
    VulkanTextureScaler scaler(context);VulkanTextureMipWorkspace mips(context);
    if(!scaler.Prepare(width,height,scale,pixels.data(),true,RendererSettings::GLScaleAlgorithm::Spline36,
        RendererSettings::TextureAlpha::Bilinear,TextureScalerOutput::Both)||
        !mips.Prepare(width*scale,height*scale,levels,scaler.GetOutput(),scaler.GetRGBAOffset()))return false;
    const auto product=mips.GetOutput().Handle;
    if(!Check(!mips.Prepare(0,height*scale,levels,scaler.GetOutput(),scaler.GetRGBAOffset())&&
        !mips.Prepare(width*scale,height*scale,levels+1,scaler.GetOutput(),scaler.GetRGBAOffset())&&
        mips.GetOutput().Handle==product,"rejected mip request retires the prepared GPU product"))return false;
    VkCommandBuffer command=VK_NULL_HANDLE;
    const VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    if(vkAllocateCommandBuffers(context.GetDevice(),&ai,&command)!=VK_SUCCESS)return false;
    const VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if(vkBeginCommandBuffer(command,&bi)!=VK_SUCCESS)return false;scaler.Record(command);mips.Record(command);
    const VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&command};
    if(vkEndCommandBuffer(command)!=VK_SUCCESS||vkQueueSubmit(context.GetQueue(),1,&si,VK_NULL_HANDLE)!=VK_SUCCESS||vkQueueWaitIdle(context.GetQueue())!=VK_SUCCESS)return false;
    Vulkan::Buffer host,base;
    if(!Vulkan::CreateHostBuffer(context,host,mips.GetOutput().Size,VK_BUFFER_USAGE_TRANSFER_DST_BIT)||!Vulkan::ReadbackBuffer(context,mips.GetOutput(),host)||
        !Vulkan::CreateHostBuffer(context,base,scaler.GetOutput().Size,VK_BUFFER_USAGE_TRANSFER_DST_BIT)||!Vulkan::ReadbackBuffer(context,scaler.GetOutput(),base))return false;
    bool ok=true;
#ifdef OGLRENDERER_ENABLED
    TexcacheOpenGLLoader loader(true);loader.SetFilterableSampling(true);loader.SetFilterableMipAlphaHandling(true);
    loader.SetScalingAlgorithm(RendererSettings::GLScaleAlgorithm::Spline36);loader.SetAlpha(RendererSettings::TextureAlpha::Bilinear);
    const GLuint texture=loader.GenerateTexture(width*scale,height*scale,1,scale);
    ok=loader.ProcessTextureGPUScaleToCacheLayer(width,height,scale,pixels.data(),outputFmt_RGB6A5,
        RGB6RepackPolicy::NativeRGB5Expansion,true,texture,0,nullptr,true,false,true);
    GLuint fb=0;glGenFramebuffers(1,&fb);glBindFramebuffer(GL_READ_FRAMEBUFFER,fb);
    for(u32 level=0;ok&&level<levels;++level)
    {
        const u32 w=std::max(1u,width*scale>>level),h=std::max(1u,height*scale>>level);
        std::vector<u32> expected(w*h);
        glFramebufferTextureLayer(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,texture,level,0);glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,expected.data());
        const auto* actual=level?reinterpret_cast<const u32*>(static_cast<const u8*>(host.Mapped)+mips.GetCopies()[level-1].bufferOffset):static_cast<const u32*>(base.Mapped);
        for(u32 p=0;p<expected.size();++p)if(actual[p]!=expected[p])
        {std::fprintf(stderr,"Scaled mip product level=%u xy=%u,%u VK=%08x GL=%08x\n",level,p%w,p/w,actual[p],expected[p]);ok=false;break;}
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER,0);glDeleteFramebuffers(1,&fb);loader.DeleteTexture(texture);
    ok=ok&&glGetError()==GL_NO_ERROR;
#endif
    Vulkan::DestroyBuffer(context.GetDevice(),host);Vulkan::DestroyBuffer(context.GetDevice(),base);
    vkFreeCommandBuffers(context.GetDevice(),context.GetCommandPool(),1,&command);
    if(ok)
    {
#ifdef OGLRENDERER_ENABLED
        std::puts("Scaled mip products: all levels exact against production OpenGL loader");
#else
        std::puts("Scaled mip products: GPU workspace and rejected-request controls passed (no GL oracle in this build)");
#endif
    }
    return ok;
}
bool FilteredCacheControls(Vulkan::Context& context)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_AB(1,0x8B);gpu.MapVRAM_E(4,0x83);
    for(u32 p=0;p<0x20000;++p){gpu.VRAM_A[p]=u8(p*37+(p>>5));gpu.VRAM_B[p]=0x80;}
    for(u32 p=0;p<0x2000;++p)gpu.VRAM_E[p]=u8(p*19);
    gpu.VRAMDirty[0].SetRange(0,256);gpu.VRAMDirty[1].SetRange(0,256);gpu.VRAMDirty[4].SetRange(0,128);
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000);
    VulkanRenderer3D raster(gpu.GPU3D,context);if(!raster.Init())return false;
    melonDS::Polygon triangle{};Vertex vertices[3]{};TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    vertices[1].TexCoords[1]=vertices[2].TexCoords[0]=128;
    for(auto& v:vertices)for(auto& c:v.FinalColor)c=511;
    gpu.GPU3D.RenderDispCnt=1;
    for(u32 format=1;format<=7;++format)
    {
        triangle.TexParam=(format<<26)|(1u<<29);raster.SetRenderSettings(2,false,true);
        raster.RenderFrame();const u32* n=raster.ReadNativeRaster();if(!n)return false;
        const std::vector<u32> native(n,n+256*192);
        for(u32 policy=0;policy<3;++policy)
        {
            RendererSettings::TextureFilterSettings filter;filter.Anisotropy=4;
            filter.MipDepth=policy==1?RendererSettings::TextureFilterMipDepth::Min8:RendererSettings::TextureFilterMipDepth::Full;
            filter.BinaryAlphaHandling=policy==2;
            RendererSettings::TextureScalingSettings sourcePolicy;sourcePolicy.NativeMipFloor=policy==2;
            raster.SetRenderSettings(2,false,true,RendererSettings::GLScaleAlgorithm::Spline36,
                RendererSettings::TextureAlpha::Bilinear,false,false,filter,sourcePolicy,true,true);
            raster.RenderFrame();n=raster.ReadNativeRaster();
            if(!Check(n&&std::equal(native.begin(),native.end(),n),"mips/filter policy changes native raster"))return false;
            int w,h;std::vector<u32> first,repeated;if(!raster.ReadRasterRGBA(w,h,first))return false;
            const auto uploads=raster.GetTextureCacheStats().Uploads;
            raster.RenderFrame();if(!raster.ReadRasterRGBA(w,h,repeated))return false;
            if(!Check(first==repeated&&raster.GetTextureCacheStats().Uploads==uploads,
                "filtered cache is unstable or reuploads a retained texture")||
                !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A),"filtered texture cache writes guest VRAM"))return false;
        }
    }
    std::puts("Filtered mip cache: all seven formats, mip-depth/native-floor/cutout policy, stable retained products and exact native/guest controls passed");
    return true;
}
#ifdef OGLRENDERER_ENABLED
class InsetReference:public GLRenderer {
public:
    explicit InsetReference(NDS& nds, bool compute=true):GLRenderer(nds,compute){}
    void Render(){Rend3D->RenderFrame();}
};
#endif
bool FilteredMovieArtwork(Vulkan::Context& context)
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.MapVRAM_AB(0, 0x83);
    constexpr u32 width = 32, height = 256;
    for (u32 i = 0; i < width * height; ++i)
        reinterpret_cast<u16*>(gpu.VRAM_A)[i] = 0x8000 | ((i * 7351u ^ (i >> 2) * 7937u) & 0x7fff);
    for (u32 offset = 0; offset < width * height * 2; offset += 512)
        gpu.VRAMDirty[0][offset / 512] = true;
    melonDS::Polygon p{};
    Vertex vertices[4]{};
    const int xy[4][2] = {{24,24},{24,48},{40,48},{40,24}};
    const int uv[4][2] = {{0,175},{0,182},{96,182},{96,175}};
    p.NumVertices = 4; p.VBottom = 2; p.FacingView = true; p.Attr = 31u << 16;
    constexpr u32 sheet = (7u << 26) | (5u << 23) | (2u << 20) | (3u << 16);
    p.TexParam = sheet;
    for (unsigned i = 0; i < 4; ++i)
    {
        p.Vertices[i] = &vertices[i]; p.FinalW[i] = 1024; p.FinalZ[i] = 0x400000;
        for (unsigned axis = 0; axis < 2; ++axis)
        {
            vertices[i].FinalPosition[axis] = xy[i][axis];
            vertices[i].HiresPosition[axis] = xy[i][axis] * 16;
            vertices[i].TexCoords[axis] = uv[i][axis] * 16;
        }
        for (auto& c : vertices[i].FinalColor) c = 511;
    }
    const MovieTextureAtlas atlas {sheet & 0x1ff0ffff, 128};
    using Gradients = MovieTextureAtlas::Gradients;
    const u32 band = atlas.ArtworkParam(p, 2, 32, Gradients::FragmentQuad, true);
    if (!Check(TextureHeight(band) == 128 && band == atlas.ArtworkParam(p, 2, 32, Gradients::CoveredSpans, true),
               "filtered artwork selects a smaller source")) return false;
    p.FinalW[1] = 640;
    if (!Check(atlas.ArtworkParam(p, 2, 32, Gradients::FragmentQuad, true) == sheet,
               "perspective helper derivatives require the original GL texture")) return false;
    if (!Check(atlas.ArtworkParam(p, 2, 32, Gradients::CoveredSpans, true) == band,
               "covered span derivatives retain the safe perspective band")) return false;
    p.FinalW[1] = 1024;
    gpu.GPU3D.RenderPolygonRAM[0] = &p;
    gpu.GPU3D.RenderNumPolygons = 1; gpu.GPU3D.RenderDispCnt = 1; gpu.GPU3D.RenderClearAttr2 = 0x7fff;
    RendererSettings settings{};
    settings.ScaleFactor = 2; settings.TextureScaling.Enabled = true;
    settings.TextureScaling.Algorithm = RendererSettings::GLScaleAlgorithm::NNEDI3;
    settings.TextureFilter.Smart2DFiltering = false;
    settings.TextureFilter.MipDepth = RendererSettings::TextureFilterMipDepth::Min32;
    auto compare = [&](Gradients gradients, auto render) {
        std::vector<u32> full, cropped, nearest, shifted;
        auto draw = [&](u32 descriptor, int anisotropy, std::vector<u32>& pixels) {
            p.TexParam = descriptor;
            settings.TextureFilter.Anisotropy = anisotropy;
            return render(pixels);
        };
        if (!draw(sheet, 1, nearest)) return false;
        for (int anisotropy : {2, 4, 8, 16})
        {
            if (!draw(sheet, anisotropy, full) || !draw(band, anisotropy, cropped) ||
                !Check(full == cropped, "filtered band differs from full-sheet rendering") ||
                !Check(full != nearest, "fixture must exercise filtering")) return false;
        }
        if (!draw(band + width / 4, 16, shifted) ||
            !Check(full != shifted, "fixture must exercise row addressing")) return false;

        p.TexParam = sheet;
        p.FinalW[1] = 640;
        for (unsigned i : {1u, 2u})
        {
            vertices[i].FinalPosition[0] += 3;
            vertices[i].HiresPosition[0] += 48;
        }
        const u32 tilted = atlas.ArtworkParam(p, 2, 32, gradients, true);
        if (!Check(tilted == (gradients == Gradients::CoveredSpans ? band : sheet),
                   "tilted draw selected the wrong filtering footprint") ||
            !draw(sheet, 4, full) || !draw(tilted, 4, cropped) ||
            !Check(full == cropped, "tilted band differs from full-sheet rendering")) return false;
        p.FinalW[1] = 1024;
        for (unsigned i : {1u, 2u})
        {
            vertices[i].FinalPosition[0] -= 3;
            vertices[i].HiresPosition[0] -= 48;
        }
        return true;
    };
    // Vary the UV footprint to cross mip levels, then return to the original
    // footprint. Compare the complete raster, including alpha and background.
    auto checkMipStability = [&](auto draw) {
        settings.WholeScene2D.Enabled = true;
        settings.WholeScene2D.Mode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        settings.TextureFilter.Anisotropy = 4;
        p.TexParam = sheet;
        std::array<std::vector<u32>,3> first;
        for (int step : {0,1,2,2,1,0}) {
            vertices[2].TexCoords[0] = vertices[3].TexCoords[0] = (24 << step) * 16;
            gpu.GPU3D.RenderFrameIdentical = false;
            std::vector<u32> frame;
            if (!draw(frame)) return false;
            if (first[step].empty()) first[step] = frame;
            else if (!Check(frame == first[step], "held or revisited mip changed colour")) return false;
        }
        vertices[2].TexCoords[0] = vertices[3].TexCoords[0] = 96 * 16;
        return Check(first[0] != first[2], "mip footprint sweep must change the image");
    };
    VulkanRenderer3D raster(gpu.GPU3D, context);
    auto vkDraw = [&](std::vector<u32>& pixels) {
        raster.SetRenderSettings(2, false, true, settings.TextureScaling.Algorithm,
            RendererSettings::TextureAlpha::Bilinear, false, false, settings.TextureFilter, settings.TextureScaling, true, true);
        raster.RenderFrame();
        int w, h;
        return raster.ReadRasterRGBA(w, h, pixels) && w == 512 && h == 384;
    };
    if (!raster.Init() || !compare(Gradients::CoveredSpans, vkDraw) || !checkMipStability(vkDraw)) return false;
#ifdef OGLRENDERER_ENABLED
    for (bool compute : {false, true})
    {
        InsetReference reference(*nds, compute);
        auto glDraw = [&](std::vector<u32>& pixels) {
            reference.SetRenderSettings(settings);
            int current, total;
            while (reference.NeedsShaderCompile()) reference.ShaderCompileStep(current, total);
            reference.Render();
            int w, h;
            return reference.ReadWholeScene2DDebugView(0, WholeScene2DDebugView::Direct3D, w, h, pixels) &&
                   w == 512 && h == 384;
        };
        if (!reference.Init() || !compare(compute ? Gradients::CoveredSpans : Gradients::FragmentQuad, glDraw) ||
            (compute && !checkMipStability(glDraw))) return false;
    }
#endif
    // A changing movie occupies the first half of the sheet. Its writes must
    // allow the artwork to earn quality. Writes inside the cached rows must
    // still trigger the ordinary frequent-change fallback.
    p.TexParam = band;
    raster.Reset();
    settings.TextureFilter.Anisotropy = 4;
    settings.TextureScaling.FrequentChangePolicy = true;
    raster.SetRenderSettings(2, false, true, settings.TextureScaling.Algorithm,
        RendererSettings::TextureAlpha::Bilinear, false, false, settings.TextureFilter, settings.TextureScaling);
    raster.SetDeferredTextureScaling(true);
    auto writeAndRender = [&](unsigned row) {
        const unsigned address = row * width * 2;
        ++gpu.VRAM_A[address];
        gpu.VRAMDirty[0][address / 512] = true;
        raster.RenderFrame();
        int w, h;
        std::vector<u32> pixels;
        return raster.ReadRasterRGBA(w, h, pixels);
    };
    for (unsigned frame = 0; frame < 20; ++frame)
        if (!writeAndRender(0)) return false;
    auto stats = raster.GetTextureCacheStats();
    if (!Check(stats.DeferredMisses > 0 && stats.Promotions == 1 && stats.FrequentFallbackUploads == 0,
               "changes outside the band prevented deferred promotion")) return false;
    raster.SetDeferredTextureScaling(false);
    for (unsigned frame = 0; frame < 5; ++frame)
        if (!writeAndRender(175)) return false;
    return Check(raster.GetTextureCacheStats().FrequentFallbackUploads > 0,
                 "changes inside the band bypassed the frequent-change policy");
}

bool CoordinatePrecisionCases(Vulkan::Context& context)
{
    auto nds=std::make_unique<NDS>(); nds->Reset();
    auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83); gpu.MapVRAM_E(4,0x83);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);
    for(int i=0;i<64;++i){
        gpu.VRAM_A[i]=u8(i+1);
        palette[i+1]=(i*7&31)|((i*11&31)<<5)|((i*3&31)<<10);
    }
    gpu.VRAMDirty[0][0]=true; gpu.VRAMDirty[4][0]=true;
    Vertex vertices[3]{}; melonDS::Polygon polygon{};
    TestScenes::SetTriangle(gpu.GPU3D,polygon,vertices);
    polygon.TexParam=(4u<<26)|(3u<<16); gpu.GPU3D.RenderDispCnt=1;
    polygon.FinalW[1]=640; polygon.FinalW[2]=1472;
    for(auto& v:vertices)for(auto& color:v.FinalColor)color=511;
    vertices[1].TexCoords[1]=1503; vertices[2].TexCoords[0]=1557;
    VulkanRenderer3D raster(gpu.GPU3D,context);
    if(!raster.Init())return false;
#ifdef OGLRENDERER_ENABLED
    InsetReference reference(*nds); if(!reference.Init())return false;
#endif
    RendererSettings settings{};settings.ScaleFactor=3;settings.TextureFilter.Anisotropy=1;
    std::vector<u32> baseline,native;
    for(unsigned mode:{3u,2u,1u,3u}){
        settings.HiresCoordinates=(mode&1)!=0;settings.HighPrecisionTextureCoordinates=(mode&2)!=0;
        raster.SetRenderSettings(3,false,false,RendererSettings::GLScaleAlgorithm::Spline36,
            RendererSettings::TextureAlpha::Bilinear,false,false,settings.TextureFilter,settings.TextureScaling,
            settings.HiresCoordinates,settings.HighPrecisionTextureCoordinates);
        raster.RenderFrame();
        int w,h;std::vector<u32> vk;
        if(!raster.ReadRasterRGBA(w,h,vk)||w!=768||h!=576)return false;
        const auto* raw=raster.ReadNativeRaster();if(!raw)return false;
        if(baseline.empty()){baseline=vk;native.assign(raw,raw+256*192);}
        if(!Check((baseline==vk)==(mode==3)&&std::equal(native.begin(),native.end(),raw),
            "geometry and perspective UV precision independently affect enhanced output and restore"))return false;
#ifdef OGLRENDERER_ENABLED
        reference.SetRenderSettings(settings);
        int current,total;while(reference.NeedsShaderCompile())reference.ShaderCompileStep(current,total);
        reference.Render();int gw,gh;std::vector<u32> gl;
        if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl)||gw!=w||gh!=h)return false;
        for(size_t i=0;i<vk.size();++i)if((vk[i]&0xFFFCFCFCu)!=(gl[i]&0xFFFCFCFCu)){
            std::fprintf(stderr,"Coordinate precision mode %u pixel %zu VK %08x GL %08x\n",mode,i,vk[i],gl[i]);return false;
        }
#endif
    }
    return true;
}
bool AtlasCropCases(Vulkan::Context& context,bool sourceMips=false,bool nativeOnly=false,bool strict=false,
                    Sampling sampling=Sampling::Trilinear)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);palette[0]=0;palette[1]=31;palette[2]=31<<5;
    for(u32 y=0;y<64;++y)for(u32 x=0;x<64;++x)
    {
        const int dx=int(x%32)-16,dy=int(y%32)-16;
        gpu.VRAM_A[y*64+x]=dx*dx+dy*dy<100?((x/32)==(y/32)?1:2):0;
    }
    gpu.VRAMDirty[0][0]=true;gpu.VRAMDirty[4][0]=true;
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000);
    const std::vector<u8> guestPalette(gpu.VRAM_E,gpu.VRAM_E+0x10000);
    melonDS::Polygon polygons[2]{};Vertex vertices[2][4]{};
    for(u32 draw=0;draw<2;++draw)
    {
        auto& p=polygons[draw];p.NumVertices=4;p.VTop=0;p.VBottom=2;p.FacingView=true;p.Attr=31u<<16;
        p.TexParam=(4u<<26)|(3u<<20)|(3u<<23)|(1u<<29);
        const int xy[4][2]{{20,24},{20,30},{26,30},{26,24}},uv[4][2]{{8,8},{8,24},{24,24},{24,8}};
        for(u32 i=0;i<4;++i)
        {
            p.Vertices[i]=&vertices[draw][i];p.FinalW[i]=draw&&i>=2?640:1024;p.FinalZ[i]=0x400000;
            for(u32 axis=0;axis<2;++axis)
            {
                const int position=xy[i][axis]+(axis==0?int(draw)*8:0);
                vertices[draw][i].FinalPosition[axis]=position;vertices[draw][i].HiresPosition[axis]=position*16;
                vertices[draw][i].TexCoords[axis]=s16((uv[i][axis]+(axis==0?int(draw)*32:0))*16);
            }
            for(auto& c:vertices[draw][i].FinalColor)c=511;
        }
        gpu.GPU3D.RenderPolygonRAM[draw]=&p;
    }
    gpu.GPU3D.RenderNumPolygons=2;gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    VulkanRenderer3D raster(gpu.GPU3D,context);if(!raster.Init())return false;
#ifdef OGLRENDERER_ENABLED
    InsetReference reference(*nds);if(!reference.Init())return false;
#endif
    raster.RenderFrame();const auto* n=raster.ReadNativeRaster();if(!n)return false;
    const std::vector<u32> native(n,n+256*192);
    int nativeWidth,nativeHeight;std::vector<u32> nativeRGBA;
    if(nativeOnly&&!raster.ReadRasterRGBA(nativeWidth,nativeHeight,nativeRGBA))return false;
    u32 cases=0;
    for(u32 scale:nativeOnly?std::vector<u32>{1}:std::vector<u32>{2,3,4})for(bool scaling:{false,true})for(bool quality:{false,true})
    for(auto algorithm:sourceMips?std::vector{RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::GLScaleAlgorithm::CuNNy4x32,
        RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,
        RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ}:
        std::vector{RendererSettings::GLScaleAlgorithm::Spline36})
    {
        if(algorithm!=RendererSettings::GLScaleAlgorithm::Spline36 && algorithm!=RendererSettings::GLScaleAlgorithm::CuNNy4x32 &&
           (scale!=4 || !scaling || quality))continue;
        std::vector<u32> off;
        for(bool crop:{false,true,false})
        {
            Filter filter;
            Configure(filter,sampling);
            filter.MipmapAlphaHandling=true;
            filter.BinaryAlphaHandling=true;filter.TopologyAwareMipHandling=true;filter.MipmapSubrectHandling=crop;
            RendererSettings::TextureScalingSettings source;source.Enabled=scaling;source.QualityAlphaHandling=quality;source.SourceMips=sourceMips;
            const auto beforeSource=raster.GetTextureCacheStats().SourceMipUploads;
            raster.SetRenderSettings(scale,false,scaling,algorithm,
                RendererSettings::TextureAlpha::Bilinear,false,false,filter,source);
            raster.RenderFrame();n=raster.ReadNativeRaster();
            if(!Check(n&&std::equal(native.begin(),native.end(),n),"atlas cropping changes native raster"))return false;
            int w,h;std::vector<u32> actual;if(!raster.ReadRasterRGBA(w,h,actual))return false;
            if(nativeOnly&&!Check(w==256&&h==192&&actual!=nativeRGBA&&raster.GetScaledRasterImage().has_value(),
                "native filtering must publish a distinct filtered 1x display raster"))return false;
            if(!crop)
            {if(off.empty())off=actual;else if(!Check(off==actual,"crop-off transition did not restore original pixels"))return false;continue;}
            if(!Check(raster.GetTextureCacheStats().SubrectUploads>=2,"two atlas rectangles did not receive distinct retained products"))return false;
            if(sourceMips&&scaling&&scale!=3&&!Check(raster.GetTextureCacheStats().SourceMipUploads>beforeSource,
                "cropped source mips did not build independent source levels"))return false;
#ifdef OGLRENDERER_ENABLED
            RendererSettings settings{};settings.ScaleFactor=scale;settings.HiresCoordinates=settings.HighPrecisionTextureCoordinates=true;
            settings.TextureFilter=filter;settings.TextureScaling=source;settings.TextureScaling.Algorithm=algorithm;
            reference.SetRenderSettings(settings);
            int step,total;while(reference.NeedsShaderCompile())reference.ShaderCompileStep(step,total);reference.Render();
            int gw,gh;std::vector<u32> gl;if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl)||gw!=w||gh!=h)return false;
            const bool croppedNeural=sourceMips&&scale==4&&algorithm!=RendererSettings::GLScaleAlgorithm::Spline36&&scaling&&!strict;
            // The two cropped triangles cover 1108 pixels. A single RGB6 step
            // in up to one percent of that artwork leaves its silhouette exact.
            const u32 allowed=croppedNeural ? (algorithm==RendererSettings::GLScaleAlgorithm::CuNNy4x32 ? 1u : 11u) : 0u;
            if (sampling==Sampling::Hardware)
            {
                if (!CompareHardware("atlas",actual,gl,w)) return false;
                // The two cells use different palette entries. Both centers
                // must survive and select the right retained product.
                for (const auto* image : {&actual,&gl})
                {
                    const u32 left=(*image)[scale*(27*w+23)];
                    const u32 right=(*image)[scale*(27*w+31)];
                    if (!Check((left&0xff00ff00u)==0xff000000u && (left&0xfc) &&
                               (right&0xff0000ffu)==0xff000000u && (right&0xfc00),
                               "hardware AF lost or exchanged atlas cells")) return false;
                }
            }
            else if(!CompareTextureRaster(actual,gl,croppedNeural?4:0,allowed,4*allowed))return false;
#endif
            const auto uploads=raster.GetTextureCacheStats().Uploads;raster.RenderFrame();std::vector<u32> repeated;
            if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(actual==repeated&&uploads==raster.GetTextureCacheStats().Uploads,"atlas products change or reupload on reuse")||
                !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A)&&std::equal(guestPalette.begin(),guestPalette.end(),gpu.VRAM_E),
                    "atlas cropping writes guest texture/palette bytes"))return false;
            if (sourceMips && scaling && scale==4 && !quality && algorithm!=RendererSettings::GLScaleAlgorithm::Spline36)
            {
                const auto sourceOn=actual;
                source.SourceMips=false;
                raster.SetRenderSettings(scale,false,true,algorithm,RendererSettings::TextureAlpha::Bilinear,false,false,filter,source);
                raster.RenderFrame();
                if(!raster.ReadRasterRGBA(w,h,repeated))return false;
#ifdef OGLRENDERER_ENABLED
                settings.TextureScaling.SourceMips=false;
                reference.SetRenderSettings(settings);reference.Render();
                std::vector<u32> glOff;
                if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,glOff) ||
                    !CompareTextureRaster(repeated,glOff,0,0,0) ||
                    !Check((sourceOn!=repeated)==(gl!=glOff),"changing cropped mip construction must have Compute's effect"))return false;
                std::printf("4x cropped model %d source-mip A/B: GL changed=%d Vulkan changed=%d\n",int(algorithm),gl!=glOff,sourceOn!=repeated);
#endif
            }
            if(scaling&&scale==3){
                source.SourceMips=!sourceMips;
                raster.SetRenderSettings(scale,false,scaling,algorithm,
                    RendererSettings::TextureAlpha::Bilinear,false,false,filter,source);
                raster.RenderFrame();n=raster.ReadNativeRaster();
                if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(actual==repeated&&uploads==raster.GetTextureCacheStats().Uploads&&
                    n&&std::equal(native.begin(),native.end(),n),"unqualified source-mip variant changes fallback pixels or regenerates identical resources"))return false;
            }
            ++cases;
        }
    }
    if(!nativeOnly){
        RendererSettings settings{};
        settings.ScaleFactor=4;
        settings.HiresCoordinates=settings.HighPrecisionTextureCoordinates=true;
        auto& filter=settings.TextureFilter;
        Configure(filter,sampling);
        filter.MipmapSubrectHandling=true;filter.MipmapAlphaHandling=true;
        filter.BinaryAlphaHandling=true;
        auto& policy=settings.TextureScaling;
        policy.Enabled=true;policy.FrequentChangePolicy=true;policy.SourceMips=sourceMips;
        policy.Algorithm=RendererSettings::GLScaleAlgorithm::Spline36;
        raster.Reset();
        raster.SetRenderSettings(4,false,true,policy.Algorithm,RendererSettings::TextureAlpha::Bilinear,false,false,filter,policy);
#ifdef OGLRENDERER_ENABLED
        reference.SetRenderSettings(settings);
        int step,total;while(reference.NeedsShaderCompile())reference.ShaderCompileStep(step,total);
#endif
        for(u32 frame=0;frame<5;++frame){
            // Both atlas rectangles share a changing palette. The fifth draw
            // reuses the fourth palette so both variants can recover.
            palette[1]=u16(31u|(std::min(frame,3u)*6u<<5));
            gpu.VRAMDirty[4][0]=true;
            raster.RenderFrame();
            int w,h;std::vector<u32> actual;
            if(!raster.ReadRasterRGBA(w,h,actual))return false;
            const auto stats=raster.GetTextureCacheStats();
            if(frame==3&&!Check(stats.FrequentFallbackEntries==2,"both changing cropped atlas products must use the native-detail grid"))return false;
            if(frame==4&&!Check(stats.FrequentFallbackEntries==0&&stats.FrequentFallbackPromotions==2,"both stable cropped atlas products must recover"))return false;
#ifdef OGLRENDERER_ENABLED
            gpu.VRAMDirty[4][0]=true;
            reference.Render();
            int gw,gh;std::vector<u32> gl;
            if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl)||w!=gw||h!=gh)return false;
            if (sampling==Sampling::Hardware)
            {
                if (!CompareHardware("changing atlas",actual,gl,w)) return false;
                continue;
            }
            for(size_t i=0;i<actual.size();++i)if((actual[i]&0xFFFCFCFCu)!=(gl[i]&0xFFFCFCFCu)){
                std::fprintf(stderr,"Changing atlas frame=%u sourceMips=%u pixel=%zu VK=%08x GL=%08x\n",frame,sourceMips,i,actual[i],gl[i]);return false;
            }
#endif
        }
    }
    if(nativeOnly){
        raster.SetRenderSettings(1);raster.RenderFrame();int w,h;std::vector<u32> restored;
        if(!raster.ReadRasterRGBA(w,h,restored)||!Check(restored==nativeRGBA&&!raster.GetScaledRasterImage(),
            "disabling native filtering did not restore the original single native raster"))return false;
    }
    std::printf("Atlas crop: %u scenes; simultaneous bounds, crop-off restoration, retained products and native/guest checks passed\n",cases);
    return cases==(nativeOnly?4u:sourceMips?28u:12u);
}
bool NativeCaptureReuse(Vulkan::Context& context)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);std::fill_n(reinterpret_cast<u16*>(gpu.VRAM_A),64*64,u16(0x801F));
    gpu.VRAMDirty[0].SetRange(0,256);const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000);
    melonDS::Polygon quad{};Vertex vertices[4]{};
    const s32 xy[4][2]{{16,16},{16,144},{144,144},{144,16}},uv[4][2]{{0,0},{0,64},{64,64},{64,0}};
    for(u32 v=0;v<4;++v){
        quad.Vertices[v]=&vertices[v];quad.FinalW[v]=1024;quad.FinalZ[v]=0x400000;
        for(u32 a=0;a<2;++a){vertices[v].FinalPosition[a]=xy[v][a];vertices[v].HiresPosition[a]=xy[v][a]*16;vertices[v].TexCoords[a]=uv[v][a]*16;}
        std::fill_n(vertices[v].FinalColor,3,511);
    }
    quad.NumVertices=4;quad.VTop=0;quad.VBottom=1;quad.FacingView=true;quad.Attr=31u<<16;
    quad.TexParam=(7u<<26)|(3u<<20)|(3u<<23);gpu.GPU3D.RenderPolygonRAM[0]=&quad;
    gpu.GPU3D.RenderNumPolygons=1;gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    Vulkan::Buffer product;
    if(!Vulkan::CreateHostBuffer(context,product,8192*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    const bool ok=[&]{
        VulkanRenderer3D raster(gpu.GPU3D,context);if(!raster.Init())return false;
        RendererSettings::TextureFilterSettings filter;filter.Anisotropy=4;
        raster.SetRenderSettings(1,true,false,RendererSettings::GLScaleAlgorithm::Spline36,
            RendererSettings::TextureAlpha::Bilinear,false,false,filter);
        VulkanCaptureTextureSource source;source.Scale=1;source.Pixels={product.Handle,0,product.Size};source.Pages[0]=0;
        raster.SetCaptureTextureSource(source);
        std::fill_n(static_cast<u32*>(product.Mapped),8192,0xFF003F00u);
        raster.RenderFrame();int w,h;std::vector<u32> green,blue;
        if(!raster.ReadRasterRGBA(w,h,green))return false;
        const auto greenRaster = raster.GetScaledRasterImage();
        const auto* n=raster.ReadNativeRaster();if(!n)return false;
        const std::vector<u32> native(n,n+256*192);const auto before=raster.GetRasterFrameStats(),display=raster.GetPresentationRasterFrameStats();
        // The prior display read finished the product's GPU consumers. Guest
        // texture bytes and geometry remain identical; only retained GPU RGB
        // changes. Native reuse must not accidentally reuse the display too.
        std::fill_n(static_cast<u32*>(product.Mapped),8192,0xFF3F0000u);
        gpu.GPU3D.RenderFrameIdentical=true;raster.RenderFrame();
        if(!raster.ReadRasterRGBA(w,h,blue))return false;
        const auto blueRaster = raster.GetScaledRasterImage();
        if (!Check(greenRaster && blueRaster && blueRaster->Revision != greenRaster->Revision,
            "capture-dependent foreground must see updated retained RGB")) return false;
        n=raster.ReadNativeRaster();const auto after=raster.GetRasterFrameStats(),nextDisplay=raster.GetPresentationRasterFrameStats();
        if(!Check(after.Rendered==before.Rendered&&after.Reused==before.Reused+1&&nextDisplay.Rendered==display.Rendered+1,
            "1x cache must reuse only native raster while rendering the capture-dependent display")||
            !Check(n&&std::equal(native.begin(),native.end(),n)&&std::equal(guest.begin(),guest.end(),gpu.VRAM_A),"native cache changes native/guest bytes")||
            !Check(green[32*256+32]==0xFF00FF00u&&blue[32*256+32]==0xFFFF0000u,"native reuse leaves stale GPU capture RGB"))return false;
        // A real guest-source change invalidates the native product despite
        // the identical-geometry hint. Retained display pixels remain separate.
        reinterpret_cast<u16*>(gpu.VRAM_A)[0]=0x83E0;gpu.VRAMDirty[0][0]=true;
        raster.RenderFrame();if(!raster.ReadNativeRaster())return false;
        if (!Check(raster.GetRasterFrameStats().Rendered == after.Rendered + 1,
            "guest texture changes did not invalidate native reuse")) return false;

        raster.SetRenderSettings(2);
        raster.RenderFrame();
        const auto first = raster.GetScaledRasterImage();
        raster.RenderFrame();
        const auto same = raster.GetScaledRasterImage();
        if (!Check(first && same && first->Revision && first->Revision == same->Revision,
            "unchanged guest-backed raster must retain its foreground input revision")) return false;
        reinterpret_cast<u16*>(gpu.VRAM_A)[0] = 0xFC00;
        gpu.VRAMDirty[0][0] = true;
        raster.RenderFrame();
        const auto changed = raster.GetScaledRasterImage();
        return Check(changed && changed->Revision != same->Revision,
            "editing the guest texture must invalidate the foreground input revision");
    }();
    Vulkan::DestroyBuffer(context.GetDevice(),product);
    if(ok)std::puts("Native 1x cache: native product reused, changed GPU capture displayed, native/guest bytes exact, guest-source invalidation rendered");
    return ok;
}

bool ManyAtlasVariants(Vulkan::Context& context)
{
    constexpr u32 count=2048;
    static_assert(count==std::tuple_size_v<decltype(melonDS::GPU3D::RenderPolygonRAM)>);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    std::fill_n(gpu.VRAM_A,128*128,u8(1));
    reinterpret_cast<u16*>(gpu.VRAM_E)[1]=0x03e0;gpu.VRAMDirty[0][0]=true;gpu.VRAMDirty[4][0]=true;
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000),palette(gpu.VRAM_E,gpu.VRAM_E+0x10000);
    std::vector<melonDS::Polygon> polygons(count);std::vector<std::array<Vertex,4>> vertices(count);
    for(u32 draw=0;draw<count;++draw)
    {
        auto& p=polygons[draw];p.NumVertices=4;p.VTop=0;p.VBottom=2;p.FacingView=true;p.Attr=31u<<16;
        p.TexParam=(4u<<26)|(4u<<20)|(4u<<23)|(1u<<29);
        const int xy[4][2]{{0,0},{0,3},{3,3},{3,0}},uv[4][2]{{0,0},{0,8},{8,8},{8,0}};
        for(u32 i=0;i<4;++i)
        {
            auto& v=vertices[draw][i];p.Vertices[i]=&v;p.FinalW[i]=1024;p.FinalZ[i]=0x400000;
            for(u32 axis=0;axis<2;++axis)
            {
                const int position=xy[i][axis]+int(axis?draw/64:draw%64)*4;
                v.FinalPosition[axis]=position;v.HiresPosition[axis]=position*16;
                v.TexCoords[axis]=s16((uv[i][axis]+int(axis?draw/64:draw%64))*16);
            }
            for(auto& c:v.FinalColor)c=511;
        }
        gpu.GPU3D.RenderPolygonRAM[draw]=&p;
    }
    gpu.GPU3D.RenderNumPolygons=count;gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7fff;
    VulkanRenderer3D raster(gpu.GPU3D,context);if(!raster.Init())return false;
    raster.RenderFrame();const auto* n=raster.ReadNativeRaster();if(!n)return false;
    const std::vector<u32> native(n,n+256*192);
    RendererSettings settings{};settings.ScaleFactor=2;settings.HiresCoordinates=settings.HighPrecisionTextureCoordinates=true;
    settings.TextureFilter.Anisotropy=4;settings.TextureFilter.MipmapAlphaHandling=true;
    settings.TextureFilter.MipmapSubrectHandling=true;settings.TextureFilter.BinaryAlphaHandling=true;
    settings.TextureScaling.Enabled=settings.TextureScaling.SourceMips=true;
    raster.SetRenderSettings(2,false,true,RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::TextureAlpha::Bilinear,
        false,false,settings.TextureFilter,settings.TextureScaling);
    raster.RenderFrame();n=raster.ReadNativeRaster();int w,h;std::vector<u32> actual;
    if(!Check(n&&std::equal(native.begin(),native.end(),n),"many atlas variants alter native raster")||
        !raster.ReadRasterRGBA(w,h,actual)||!Check(w==512&&h==384,"many-variant enhanced frame was dropped"))return false;
    const auto stats=raster.GetTextureCacheStats();
    if(!Check(stats.SubrectUploads>=count&&stats.SourceMipUploads>=count,"fixture did not draw 2048 distinct source-mip atlas variants"))return false;
#ifdef OGLRENDERER_ENABLED
    InsetReference reference(*nds);if(!reference.Init())return false;reference.SetRenderSettings(settings);
    int step,total;while(reference.NeedsShaderCompile())reference.ShaderCompileStep(step,total);reference.Render();
    int gw,gh;std::vector<u32> gl;
    if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl)||gw!=w||gh!=h)return false;
    for(u32 i=0;i<actual.size();++i)if((actual[i]&0xfffcfcfcu)!=(gl[i]&0xfffcfcfcu))
    {std::fprintf(stderr,"Many variants pixel=%u VK=%08x GL=%08x\n",i,actual[i],gl[i]);return false;}
#endif
    u32 colored=0;for(auto p:actual)colored+=(p&0x00fcfcfcu)!=0;
    if(!Check(colored>count*4,"many-variant frame contains no drawing"))return false;
    raster.RenderFrame();std::vector<u32> repeated;
    const bool ok=raster.ReadRasterRGBA(w,h,repeated)&&Check(actual==repeated&&raster.GetTextureCacheStats().Uploads==stats.Uploads,
        "many-variant retained frame changes or reuploads")&&
        Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A)&&std::equal(palette.begin(),palette.end(),gpu.VRAM_E),
            "many atlas variants alter guest texture/palette bytes");
    if(ok)std::puts("2048 distinct atlas/source-mip variants: enhanced frame, native/guest invariants and warm reuse passed");
    return ok;
}
bool TextureMarginCacheCases(Vulkan::Context& context)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);palette[1]=31<<5;
    std::fill_n(gpu.VRAM_A,3*64*64,u8(1));gpu.VRAMDirty[0][0]=true;gpu.VRAMDirty[4][0]=true;
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000),guestPalette(gpu.VRAM_E,gpu.VRAM_E+0x10000);
    melonDS::Polygon polygons[3]{};Vertex vertices[3][4]{};
    for(u32 draw=0;draw<3;++draw)
    {
        auto& p=polygons[draw];p.NumVertices=4;p.VTop=0;p.VBottom=2;p.FacingView=true;p.Attr=31u<<16;
        p.TexParam=(4u<<26)|(3u<<20)|(3u<<23)|(draw*512);
        const int xy[4][2]{{20,24},{20,30},{26,30},{26,24}},uv[4][2]{{8,8},{8,24},{24,24},{24,8}};
        for(u32 i=0;i<4;++i)
        {
            p.Vertices[i]=&vertices[draw][i];p.FinalW[i]=1024;p.FinalZ[i]=0x400000;
            for(u32 axis=0;axis<2;++axis)
            {
                const int position=xy[i][axis]+(axis==0?int(draw)*8:0);
                vertices[draw][i].FinalPosition[axis]=position;vertices[draw][i].HiresPosition[axis]=position*16;
                vertices[draw][i].TexCoords[axis]=s16(uv[i][axis]*16);
            }
            for(auto& c:vertices[draw][i].FinalColor)c=511;
        }
        gpu.GPU3D.RenderPolygonRAM[draw]=&p;
    }
    gpu.GPU3D.RenderNumPolygons=3;gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    VulkanRenderer3D raster(gpu.GPU3D,context);if(!raster.Init())return false;
    RendererSettings::TextureFilterSettings filter;filter.Anisotropy=4;filter.MipmapAlphaHandling=true;
    RendererSettings::TextureScalingSettings source;source.Enabled=true;
    auto settings=[&]{raster.SetRenderSettings(2,false,true,RendererSettings::GLScaleAlgorithm::Spline36,
        RendererSettings::TextureAlpha::Bilinear,false,false,filter,source);};
    settings();raster.RenderFrame();const auto* n=raster.ReadNativeRaster();if(!n)return false;
    const std::vector<u32> native(n,n+256*192);
    int w,h;std::vector<u32> expected;if(!raster.ReadRasterRGBA(w,h,expected))return false;
    source.EdgeExtendUnusedMargins=true;settings();raster.RenderFrame();std::vector<u32> actual;
    if(!raster.ReadRasterRGBA(w,h,actual)||!Check(actual==expected,"throttled margin fallback changes a uniform source")||
        !Check(raster.GetTextureCacheStats().MarginUploads==2&&raster.GetTextureCacheStats().MarginThrottled==1,
            "new margin products exceed the shared two-per-frame limit"))return false;
    raster.RenderFrame();if(!raster.ReadRasterRGBA(w,h,actual)||!Check(actual==expected&&raster.GetTextureCacheStats().MarginUploads==3,
        "throttled margin product is not admitted on the next frame"))return false;
    const auto uploads=raster.GetTextureCacheStats().Uploads;
    raster.RenderFrame();if(!raster.ReadRasterRGBA(w,h,actual)||!Check(raster.GetTextureCacheStats().Uploads==uploads,
        "margin cache hits regenerate products"))return false;
    // Vary one source's bounds until its retained group reaches GL's capacity.
    // Two filtered misses at capacity trigger the shared cooldown; old native
    // and full-sheet products remain usable throughout.
    gpu.GPU3D.RenderNumPolygons=1;
    for(u32 x=0;x<32;++x)
    {
        for(u32 i=0;i<4;++i)vertices[0][i].TexCoords[0]=s16((x+(i>=2?16:0))*16);
        raster.RenderFrame();if(!raster.ReadRasterRGBA(w,h,actual))return false;
        n=raster.ReadNativeRaster();
        if(!Check(n,"margin churn loses native raster"))return false;
    }
    auto stats=raster.GetTextureCacheStats();
    if(!Check(stats.MarginSuppressed>0&&stats.Evictions>0&&stats.Entries<=32,
        "changing margin bounds do not suppress/evict excess retained variants"))return false;
    // Return to the original three draws and disable extension. The exact
    // pre-extension image and native/guest data must still be available.
    for(u32 i=0;i<4;++i)vertices[0][i].TexCoords[0]=s16((i>=2?24:8)*16);
    gpu.GPU3D.RenderNumPolygons=3;source.EdgeExtendUnusedMargins=false;settings();raster.RenderFrame();
    n=raster.ReadNativeRaster();
    if(!raster.ReadRasterRGBA(w,h,actual)||!Check(actual==expected&&n&&std::equal(native.begin(),native.end(),n),
        "margin churn corrupts native/full-sheet restoration")||
        !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A)&&std::equal(guestPalette.begin(),guestPalette.end(),gpu.VRAM_E),
            "margin churn writes guest bytes"))return false;
    std::puts("Texture margin cache: per-frame admission, deferred retry, retained reuse, capacity/churn suppression and native/guest restoration passed");
    return true;
}
bool TextureMarginCases(Vulkan::Context& context)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);palette[0]=0;palette[1]=31;palette[2]=31<<5;
    // Poisoned unused margins distinguish extension from ordinary full-sheet
    // reconstruction. The union of both draws, not either draw alone, is green.
    for(u32 y=0;y<64;++y)for(u32 x=0;x<64;++x)
        gpu.VRAM_A[y*64+x]=(x>=8&&x<48&&y>=8&&y<32)?2:1;
    gpu.VRAMDirty[0][0]=true;gpu.VRAMDirty[4][0]=true;
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000),guestPalette(gpu.VRAM_E,gpu.VRAM_E+0x10000);
    melonDS::Polygon polygons[2]{};Vertex vertices[2][4]{};
    for(u32 draw=0;draw<2;++draw)
    {
        auto& p=polygons[draw];p.NumVertices=4;p.VTop=0;p.VBottom=2;p.FacingView=true;p.Attr=31u<<16;
        p.TexParam=(4u<<26)|(3u<<20)|(3u<<23)|(1u<<29);
        const int xy[4][2]{{20,24},{20,30},{26,30},{26,24}},uv[4][2]{{8,8},{8,24},{24,24},{24,8}};
        for(u32 i=0;i<4;++i)
        {
            p.Vertices[i]=&vertices[draw][i];p.FinalW[i]=draw&&i>=2?640:1024;p.FinalZ[i]=0x400000;
            for(u32 axis=0;axis<2;++axis)
            {
                const int position=xy[i][axis]+(axis==0?int(draw)*8:0);
                vertices[draw][i].FinalPosition[axis]=position;vertices[draw][i].HiresPosition[axis]=position*16;
                vertices[draw][i].TexCoords[axis]=s16((uv[i][axis]+(axis==0?int(draw)*24:int(draw)*8))*16);
            }
            for(auto& c:vertices[draw][i].FinalColor)c=511;
        }
        gpu.GPU3D.RenderPolygonRAM[draw]=&p;
    }
    gpu.GPU3D.RenderNumPolygons=2;gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    VulkanRenderer3D raster(gpu.GPU3D,context);if(!raster.Init())return false;
#ifdef OGLRENDERER_ENABLED
    InsetReference reference(*nds);if(!reference.Init())return false;
#endif
    raster.RenderFrame();const auto* n=raster.ReadNativeRaster();if(!n)return false;
    const std::vector<u32> native(n,n+256*192);
    u32 cases=0,changed=0;
    for(u32 scale:{2u,3u,4u})for(bool filtered:{false,true})for(auto algorithm:
        {RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::GLScaleAlgorithm::CuNNy4x32})
    for(bool sourceMips:{false,true})
    {
        if(sourceMips&&(!filtered||scale==3))continue;
        const auto marginUploads=raster.GetTextureCacheStats().MarginUploads;
        std::vector<u32> off;
        for(bool extend:{false,true,false})
        {
            RendererSettings::TextureFilterSettings filter;filter.Anisotropy=filtered?4:1;
            filter.MipmapAlphaHandling=true;filter.BinaryAlphaHandling=true;
            RendererSettings::TextureScalingSettings source;source.Enabled=true;source.EdgeExtendUnusedMargins=extend;
            source.SourceMips=sourceMips;
            raster.SetRenderSettings(scale,false,true,algorithm,RendererSettings::TextureAlpha::Bilinear,false,false,filter,source);
            raster.RenderFrame();n=raster.ReadNativeRaster();
            if(!Check(n&&std::equal(native.begin(),native.end(),n),"margin extension changes native raster"))return false;
            int w,h;std::vector<u32> actual;if(!raster.ReadRasterRGBA(w,h,actual))return false;
            if(!extend)
            {if(off.empty())off=actual;else if(!Check(off==actual,"extension-off fails to restore original product"))return false;continue;}
            changed+=actual!=off;
            if(!Check(raster.GetTextureCacheStats().MarginUploads>marginUploads,"no retained margin product was built"))return false;
#ifdef OGLRENDERER_ENABLED
            RendererSettings settings{};settings.ScaleFactor=scale;settings.HiresCoordinates=settings.HighPrecisionTextureCoordinates=true;
            settings.TextureFilter=filter;settings.TextureScaling=source;settings.TextureScaling.Algorithm=algorithm;
            reference.SetRenderSettings(settings);int step,total;
            while(reference.NeedsShaderCompile())reference.ShaderCompileStep(step,total);reference.Render();
            int gw,gh;std::vector<u32> gl;
            if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl)||gw!=w||gh!=h)return false;
            for(u32 i=0;i<actual.size();++i)if((actual[i]&0xFFFCFCFCu)!=(gl[i]&0xFFFCFCFCu))
            {std::fprintf(stderr,"Margin extension scale=%u filtered=%u algorithm=%u pixel=%u VK=%08x GL=%08x\n",scale,filtered,u32(algorithm),i,actual[i],gl[i]);return false;}
#endif
            const auto uploads=raster.GetTextureCacheStats().Uploads;raster.RenderFrame();std::vector<u32> repeated;
            if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(actual==repeated&&uploads==raster.GetTextureCacheStats().Uploads,
                "margin products change or reupload on reuse"))return false;
            ++cases;
        }
    }
    if(!Check(changed>0,"poisoned margin control never changes enhanced pixels")||
        !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A)&&std::equal(guestPalette.begin(),guestPalette.end(),gpu.VRAM_E),
            "margin extension writes guest bytes"))return false;
    std::printf("Texture margins: %u exact scenes, %u visibly changed controls; retained products, off restoration and native/guest checks passed\n",cases,changed);
    return cases==16;
}
#ifdef OGLRENDERER_ENABLED
// A single white texel on black makes the tap positions observable. The
// sampler is linear at LOD zero, so these are analytic bilinear weights,
// independent of the driver's implementation of anisotropy.
bool CheckManualFootprints()
{
    const auto source="#version 430\n"+TextureAF::ManualShader(4)+R"(
layout(local_size_x=1) in;
layout(binding=0) uniform sampler2DArray impulse;
layout(std430,binding=1) buffer OutputValues { float value[]; };
float sampleImpulse(vec2 x, vec2 y, bool inset)
{
    return ManualSample(impulse,vec3(3.5/8.,3.5/8.,0.),x/8.,y/8.,vec2(8.),
                        inset ? vec2(3.5/8.) : vec2(0.), inset ? vec2(6.5/8.) : vec2(0.)).r;
}
void main()
{
    vec2 y=vec2(0.,1.);
    value[0]=sampleImpulse(vec2(1.000001,0.),y,false);
    value[1]=sampleImpulse(vec2(2.000001,0.),y,false);
    value[2]=sampleImpulse(vec2(1.25,0.),y,false);
    value[3]=sampleImpulse(vec2(1.5,-1.5),vec2(0.),false);
    value[4]=sampleImpulse(vec2(-2.,0.),y,true);
    value[5]=sampleImpulse(vec2(0.),vec2(0.),false);
}
)";
    const char* text=source.c_str();
    const GLuint program=glCreateShaderProgramv(GL_COMPUTE_SHADER,1,&text);
    GLint linked=0;
    glGetProgramiv(program,GL_LINK_STATUS,&linked);
    if (!linked)
    {
        char message[1024]{};
        glGetProgramInfoLog(program,sizeof(message),nullptr,message);
        std::fprintf(stderr,"Manual AF probe link failure %s\n",message);
        glDeleteProgram(program);
        return false;
    }
    // The test owns a fresh GL context, before the first renderer is created.
    GLuint tex,buffer;
    glGenTextures(1,&tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY,tex);
    glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    u8 pixels[64]{};
    pixels[3*8+3]=255;
    glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_R8,8,8,1,0,GL_RED,GL_UNSIGNED_BYTE,pixels);
    constexpr float expected[]={1.f,0.5f,0.6875f,0.5f,0.75f,1.f};
    float values[std::size(expected)]{};
    glGenBuffers(1,&buffer);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER,1,buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER,sizeof(values),values,GL_STREAM_READ);
    glUseProgram(program);
    glDispatchCompute(1,1,1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER,0,sizeof(values),values);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(1,&buffer);
    glDeleteTextures(1,&tex);
    for (size_t i=0;i<std::size(values);++i)
    {
        // Allow one 8-bit interpolation step, including on rotated axes.
        if (std::abs(values[i]-expected[i])<=1.f/255.f) continue;
        std::fprintf(stderr,"Manual AF footprint %zu returned %f, expected %f\n",i,values[i],expected[i]);
        return false;
    }
    return Check(glGetError()==GL_NO_ERROR,"manual AF probe GL error");
}

bool CheckComputeSamplerAndMipIsolation()
{
    GLuint samplers[18];
    glGenSamplers(18,samplers);
    GLfloat cap=1.f;
    const bool supported=OpenGL::HasSamplerAnisotropy();
    if (supported) glGetFloatv(0x84FF,&cap);
    bool valid=true;
    for (int requested : {1,0,2,4,8,16,32,0,1})
    {
        RendererSettings::TextureFilterSettings settings{};
        settings.Anisotropy=requested;
        OpenGL::ConfigureComputeSamplers(samplers,settings);
        for (int i=0;i<18;++i)
        {
            GLfloat actual=1.f;
            if (supported) glGetSamplerParameterfv(samplers[i],0x84FE,&actual);
            valid &= actual==(i<9 ? std::min(float(std::max(1,requested)),cap) : 1.f);
        }
        GLint filter=0;
        glGetSamplerParameteriv(samplers[0],GL_TEXTURE_MIN_FILTER,&filter);
        valid &= filter==(requested!=1 ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST);
    }
    glDeleteSamplers(18,samplers);
    if (!Check(valid && glGetError()==GL_NO_ERROR,"Compute sampler cap or reset")) return false;

    TexcacheOpenGLLoader loader(true);
    loader.SetFilterableSampling(true);
    loader.SetFilterableMipAlphaHandling(true);
    const GLuint texture=loader.GenerateTexture(64,64,2,1);
    std::vector<u32> red(4096,0xff0000ffu), green(4096,0xff00ff00u), pixels(2048);
    for (u32 custom : {0u,1u})
    {
        // Reuse an already queued layer for a custom chain before flushing.
        loader.UploadTexture(texture,64,64,custom,green.data());
        loader.UploadTextureLevel(texture,64,64,custom,0,green.data());
        loader.UploadTextureLevel(texture,32,32,custom,1,red.data());
        loader.UploadTexture(texture,64,64,1-custom,green.data());
        loader.FlushPendingMipmaps();
        glBindTexture(GL_TEXTURE_2D_ARRAY,texture);
        glGetTexImage(GL_TEXTURE_2D_ARRAY,1,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
        for (u32 i=0;i<1024;++i)
            valid &= pixels[custom*1024+i]==red[i] && pixels[(1-custom)*1024+i]==green[i];
    }
    loader.DeleteTexture(texture);
    return Check(valid && glGetError()==GL_NO_ERROR,"custom mip overwritten or ordinary sibling missing");
}
#endif

// Removing the second polygon must expose the original custom mip unchanged.
bool MixedTextureMipArray(Vulkan::Context& context)
{
#ifdef OGLRENDERER_ENABLED
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.MapVRAM_AB(0, 0x83);
    gpu.MapVRAM_E(4, 0x83);
    reinterpret_cast<u16*>(gpu.VRAM_E)[1] = 0x03E0;
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x)
            gpu.VRAM_A[y * 32 + x] = (x % 4 == 0 || y % 4 == 0);
    gpu.VRAMDirty[0][0] = true;
    gpu.VRAMDirty[4][0] = true;

    melonDS::Polygon polygons[2]{};
    Vertex vertices[2][3]{};
    for (int i = 0; i < 2; ++i)
    {
        TestScenes::SetTriangle(gpu.GPU3D, polygons[i], vertices[i]);
        polygons[i].TexParam = (4u << 26) | (2u << 20) | (2u << 23);
        for (int j = 0; j < 3; ++j)
        {
            auto& v = vertices[i][j];
            for (int axis = 0; axis < 2; ++axis)
            {
                const int side = j == (axis ? 1 : 2);
                v.FinalPosition[axis] = 24 + side * 8 + (axis ? 0 : i * 16);
                v.HiresPosition[axis] = v.FinalPosition[axis] * 16;
                v.TexCoords[axis] = side * 32 * 16;
            }
            for (auto& c : v.FinalColor) c = 511;
        }
    }
    polygons[0].TexParam |= 1u << 29;
    gpu.GPU3D.RenderPolygonRAM[0] = &polygons[0];
    gpu.GPU3D.RenderPolygonRAM[1] = &polygons[1];
    gpu.GPU3D.RenderDispCnt = 1;

    VulkanRenderer3D raster(gpu.GPU3D, context);
    InsetReference reference(*nds);
    if (!raster.Init() || !reference.Init()) return false;
    RendererSettings settings{};
    settings.ScaleFactor = 2;
    settings.HiresCoordinates = settings.HighPrecisionTextureCoordinates = true;
    settings.TextureFilter.Anisotropy = 4;
    settings.TextureFilter.MipmapAlphaHandling = true;
    settings.TextureScaling.Enabled = true;
    settings.TextureScaling.Algorithm = RendererSettings::GLScaleAlgorithm::Spline36;
    raster.SetRenderSettings(2, false, true, settings.TextureScaling.Algorithm,
        RendererSettings::TextureAlpha::Bilinear, false, false, settings.TextureFilter, settings.TextureScaling);
    reference.SetRenderSettings(settings);
    int step, total;
    while (reference.NeedsShaderCompile()) reference.ShaderCompileStep(step, total);

    std::vector<u32> isolated;
    for (int count : {1, 2, 1})
    {
        gpu.GPU3D.RenderNumPolygons = count;
        raster.RenderFrame();
        reference.Render();
        int w, h, gw, gh;
        std::vector<u32> actual, golden;
        if (!raster.ReadRasterRGBA(w, h, actual) ||
            !reference.ReadWholeScene2DDebugView(0, WholeScene2DDebugView::Direct3D, gw, gh, golden) ||
            w != gw || h != gh || !CompareTextureRaster(actual, golden, 0, 0, 0))
            return false;
        if (isolated.empty()) isolated = golden;
        else if (count == 1 && !Check(isolated == golden, "sibling upload changed the retained cutout"))
            return false;
    }
#endif
    return true;
}

bool NativeAlphaMipCases(Vulkan::Context& context,bool scaled=false,bool sourceMips=false,bool alphaAware=true,u32 overrides=0,bool legacy=false,bool strict=false,
                         Sampling sampling=Sampling::Trilinear)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_AB(1,0x8B);gpu.MapVRAM_E(4,0x83);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);palette[0]=0;palette[1]=0x03E0;palette[2]=0x001F;gpu.VRAMDirty[4][0]=true;
    melonDS::Polygon p{};Vertex vertices[4]{};p.NumVertices=4;p.VTop=0;p.VBottom=2;p.FacingView=true;p.Attr=31u<<16;
    const int xy[4][2]{{20,24},{20,28},{24,28},{24,24}},uv[4][2]{{0,0},{0,512},{512,512},{512,0}};
    for(u32 i=0;i<4;++i){p.Vertices[i]=&vertices[i];p.FinalW[i]=1024;p.FinalZ[i]=0x400000;
        for(u32 c=0;c<2;++c){vertices[i].FinalPosition[c]=xy[i][c];vertices[i].HiresPosition[c]=xy[i][c]*16;vertices[i].TexCoords[c]=uv[i][c];}
        for(auto& c:vertices[i].FinalColor)c=511;}
    gpu.GPU3D.RenderPolygonRAM[0]=&p;gpu.GPU3D.RenderNumPolygons=1;gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    VulkanRenderer3D raster(gpu.GPU3D,context);if(!raster.Init())return false;
#ifdef OGLRENDERER_ENABLED
    InsetReference reference(*nds);if(!reference.Init())return false;
#endif
    u32 cases=0;
    // Keep identical sampler modes together: rebuilding the raster resources
    // between every quality-policy case needlessly dominates this regression.
    for(bool filtered:legacy?std::vector{false,true}:std::vector{true})
    for(u32 sourceCase=0;sourceCase<(overrides?4u:3u);++sourceCase)
    {
        const u32 size=sourceCase==2?(scaled?128:1024):32;
        // Alpha-off binary artwork also magnifies the top mip, so its cutout
        // preparation cannot accidentally pass via native-level LOD alone.
        const int edge=overrides&&sourceCase==3?48:!alphaAware&&sourceCase==2?160:4;
        if(overrides)for(u32 i=0;i<4;++i)for(u32 axis=0;axis<2;++axis)
            vertices[i].TexCoords[axis]=uv[i][axis]?size*16:0;
        for(u32 i=0;i<4;++i)for(u32 axis=0;axis<2;++axis)
        {
            const int position=(axis?24:20)+((axis?(i==1||i==2):(i>=2))?edge:0);
            vertices[i].FinalPosition[axis]=position;vertices[i].HiresPosition[axis]=position*16;
        }
        const u32 format=sourceCase==2?2:(sourceMips&&sourceCase==1?1:4),exponent=sourceCase==2?(scaled?4:7):2;
        p.TexParam=(format<<26)|(exponent<<20)|(exponent<<23)|(1u<<29);
        std::vector<u8> bytes(size*size/(format==2?4:1));
        for(u32 y=0;y<size;++y)for(u32 x=0;x<size;++x)
        {
            const int dx=int(x%32)-16,dy=int(y%32)-16;
            const bool opaque=(sourceCase==1||sourceCase==3)?((x&3)==1&&(y&3)==1):dx*dx+dy*dy<144;
            if(format==2)bytes[(y*size+x)/4]|=u8(opaque)<<((x&3)*2);
            else if(sourceMips&&sourceCase==0)bytes[y*size+x]=1+((x/4+y/4)&1);
            else if(sourceMips&&sourceCase==1)bytes[y*size+x]=(4u<<5)|1u;
            else bytes[y*size+x]=opaque;
        }
        for(u32 i=0;i<bytes.size();++i)gpu.VRAM[i/0x20000][i%0x20000]=bytes[i];
        gpu.VRAMDirty[0].SetRange(0,256);gpu.VRAMDirty[1].SetRange(0,256);
        const std::vector<u8> guestA(gpu.VRAM_A,gpu.VRAM_A+0x20000),guestB(gpu.VRAM_B,gpu.VRAM_B+0x20000);
        raster.SetRenderSettings(2);raster.RenderFrame();const auto* n=raster.ReadNativeRaster();if(!n)return false;
        const std::vector<u32> native(n,n+256*192);
        if(sourceMips&&sourceCase==0&&alphaAware&&!overrides)
        {
            // GL ignores source scaling at 3x. Active full-sheet overrides are
            // covered separately against GL, rather than requiring a fallback.
            {
                const u32 controlScale=3;
                Filter filter;
                Configure(filter,sampling);
                filter.MipmapAlphaHandling=true;
                RendererSettings::TextureScalingSettings policy;
                raster.SetRenderSettings(controlScale,false,true,RendererSettings::GLScaleAlgorithm::Spline36,
                    RendererSettings::TextureAlpha::Bilinear,false,false,filter,policy);
                raster.RenderFrame();int w,h;std::vector<u32> off,on;
                if(!raster.ReadRasterRGBA(w,h,off))return false;
                const auto stats=raster.GetTextureCacheStats();policy.SourceMips=true;
                raster.SetRenderSettings(controlScale,false,true,RendererSettings::GLScaleAlgorithm::Spline36,
                    RendererSettings::TextureAlpha::Bilinear,false,false,filter,policy);
                raster.RenderFrame();n=raster.ReadNativeRaster();
                if(!raster.ReadRasterRGBA(w,h,on)||!Check(on==off&&raster.GetTextureCacheStats().Uploads==stats.Uploads&&
                    raster.GetTextureCacheStats().SourceMipUploads==stats.SourceMipUploads,
                    "source mip no-op/fallback changes pixels or regenerates a cached product")||
                    !Check(n&&std::equal(native.begin(),native.end(),n),"source mip fallback changes native raster"))return false;
            }
        }
        auto scales=scaled?(sourceMips?std::vector<u32>{2,4}:std::vector<u32>{2,3,4}):std::vector<u32>{2};
        if(scaled && sourceMips && !legacy && !overrides && !alphaAware && sourceCase==0)scales.push_back(8);
        for(u32 scale:scales)
        for(auto algorithm:scaled?std::vector{RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::GLScaleAlgorithm::CuNNy4x32}:
            std::vector{RendererSettings::GLScaleAlgorithm::Spline36})
        for(bool quality:{false,true})
        {
            Filter filter;
            if (filtered) Configure(filter,sampling);
            filter.MipmapAlphaHandling=alphaAware;
            filter.BinaryAlphaHandling=true;filter.TopologyAwareMipHandling=!sourceMips&&sourceCase==1;
            if(overrides){filter.TopologyAwareMipHandling=(overrides&1)!=0;filter.MipmapSubrectHandling=(overrides&2)!=0;}
            RendererSettings::TextureScalingSettings sourcePolicy;sourcePolicy.QualityAlphaHandling=quality;
            sourcePolicy.SourceMips=sourceMips;
            sourcePolicy.LegacyAlphaHandling=legacy;
            std::vector<u32> downsampled;
            if(sourceMips&&filtered&&(sourceCase==0||(!alphaAware&&sourceCase==2))&&scale==2&&algorithm==RendererSettings::GLScaleAlgorithm::Spline36&&!quality)
            {
                auto control=sourcePolicy;control.SourceMips=false;
                raster.SetRenderSettings(scale,false,scaled,algorithm,RendererSettings::TextureAlpha::Bilinear,false,false,filter,control);
                raster.RenderFrame();int w,h;if(!raster.ReadRasterRGBA(w,h,downsampled))return false;
            }
            raster.SetRenderSettings(scale,false,scaled,algorithm,
                RendererSettings::TextureAlpha::Bilinear,false,false,filter,sourcePolicy);
            const auto before=raster.GetTextureCacheStats().AlphaMipUploads;
            const auto beforeSource=raster.GetTextureCacheStats().SourceMipUploads;
            raster.RenderFrame();n=raster.ReadNativeRaster();if(!Check(n&&std::equal(native.begin(),native.end(),n),"alpha-aware mips alter native raster"))return false;
            std::vector<u32> actual;int w,h;if(!raster.ReadRasterRGBA(w,h,actual))return false;
            const bool built=raster.GetTextureCacheStats().AlphaMipUploads>before;
            if(sourceMips&&filtered&&!Check(!built,"alpha mips overrode the requested source chain"))return false;
            if(!sourceMips&&alphaAware&&filtered&&!Check(sourceCase==1?!built:built,"alpha-aware/topology fallback admission differs"))return false;
            if(sourceMips&&filtered&&!Check(raster.GetTextureCacheStats().SourceMipUploads>beforeSource,
                "native-source mip policy did not create a retained product"))return false;
            const bool legacyActive=legacy;
            if(legacy&&!Check(raster.GetTextureCacheStats().LegacyAlphaUploads>0,
                "legacy alpha admission or padded fallback differs"))return false;
            if(!downsampled.empty()&&!Check(sourceCase==0?downsampled!=actual:downsampled==actual,
                "source mips must change the minified pattern while preserving the identical magnified top"))return false;
#ifdef OGLRENDERER_ENABLED
            RendererSettings settings{};settings.ScaleFactor=scale;settings.HiresCoordinates=settings.HighPrecisionTextureCoordinates=true;
            settings.TextureFilter=filter;settings.TextureScaling=sourcePolicy;settings.TextureScaling.Enabled=scaled;
            settings.TextureScaling.Algorithm=algorithm;reference.SetRenderSettings(settings);
            int step,total;while(reference.NeedsShaderCompile())reference.ShaderCompileStep(step,total);reference.Render();
            int gw,gh;std::vector<u32> gl;if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl)||gw!=w||gh!=h)return false;
            // Only the unpadded alpha-aware mip fixture retains RGB differences.
            // The ordinary magnified cutout and its silhouette match exactly.
            const bool unpaddedMip = legacy && alphaAware && !strict;
            const bool neuralMip = unpaddedMip && algorithm == RendererSettings::GLScaleAlgorithm::CuNNy4x32;
            const bool filteredMip = unpaddedMip && filtered && scale == 3;
            const u32 maxChannel = neuralMip ? 12 : filteredMip ? 8 : 0;
            if (sampling==Sampling::Hardware)
            {
                // The fragmented source is below the binary cutoff at every pixel.
                if (!CompareHardware("scaled mips",actual,gl,w,sourceCase!=1)) return false;
                if (sourceCase!=1)
                {
                    const size_t center=scale*(26*w+22);
                    if (!Check((actual[center]&gl[center]&0xfc00)!=0,
                               "hardware AF lost the green center of the cutout")) return false;
                }
            }
            else if (!CompareTextureRaster(actual, gl, maxChannel, maxChannel ? 2 : 0, maxChannel * 2))
            {
                std::fprintf(stderr, "Texture mip raster differs: model=%u scale=%u source=%u filtered=%d alphaAware=%d quality=%d\n",
                    static_cast<u32>(algorithm), scale, sourceCase, filtered, alphaAware, quality);
                return false;
            }
#endif
            const auto uploads=raster.GetTextureCacheStats().Uploads;raster.RenderFrame();std::vector<u32> repeated;
            if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(actual==repeated&&raster.GetTextureCacheStats().Uploads==uploads,
                "native alpha mip cache reuploads or changes retained pixels")||
                !Check(std::equal(guestA.begin(),guestA.end(),gpu.VRAM_A)&&std::equal(guestB.begin(),guestB.end(),gpu.VRAM_B),
                "native alpha mip chain writes guest source bytes"))return false;
            if(legacyActive&&sourceCase==2&&scale==2&&!quality&&!filtered)
            {
                auto padded=sourcePolicy;padded.LegacyAlphaHandling=false;
                raster.SetRenderSettings(scale,false,true,algorithm,RendererSettings::TextureAlpha::Bilinear,false,false,filter,padded);
                raster.RenderFrame();
                if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(actual!=repeated,
                    "legacy magnified cutout must exercise a different unpadded edge"))return false;
                const auto paddedUploads=raster.GetTextureCacheStats().Uploads;
                raster.SetRenderSettings(scale,false,true,algorithm,RendererSettings::TextureAlpha::Bilinear,false,false,filter,sourcePolicy);
                raster.RenderFrame();
                if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(actual==repeated&&raster.GetTextureCacheStats().Uploads==paddedUploads,
                    "legacy/padded keys must retain their distinct reusable products"))return false;
            }
            if(!alphaAware&&filtered&&sourceCase==0&&scale==2&&algorithm==RendererSettings::GLScaleAlgorithm::Spline36&&!quality)
            {
                filter.TopologyAwareMipHandling=filter.MipmapSubrectHandling=true;
                raster.SetRenderSettings(scale,false,true,algorithm,RendererSettings::TextureAlpha::Bilinear,false,false,filter,sourcePolicy);
                raster.RenderFrame();n=raster.ReadNativeRaster();
                if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(actual==repeated&&uploads==raster.GetTextureCacheStats().Uploads&&
                    n&&std::equal(native.begin(),native.end(),n),"inactive alpha-mip overrides change source mips or regenerate identical resources"))return false;
            }
            ++cases;
        }
    }
    std::printf("%s mips: %u scenes, padding/source policy and retained cache controls passed%s\n",
        sourceMips?"Native-source":scaled?"Scaled alpha":"Native alpha",cases,
#ifdef OGLRENDERER_ENABLED
        " (GL raster comparison)"
#else
        " (native/guest invariants, no GL oracle)"
#endif
    );
    return cases==(legacy?(sourceMips?48:72):overrides?32:sourceMips?(alphaAware?24:28):scaled?36:6);
}
// At level zero the inset should keep linear filtering within the red cell.
// When minified, the odd-aligned cell has green neighbours baked into the
// full sheet's first mip. Only the isolated mip chain is required to stay red.
bool SpriteAtlasEdges(Vulkan::Context& context,Sampling sampling)
{
    auto nds=std::make_unique<NDS>();nds->Reset();
    auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);
    palette[1]=31;palette[2]=31<<5;
    for (int y=0;y<16;++y) for (int x=0;x<16;++x)
        gpu.VRAM_A[y*16+x]=(x>=3 && x<11 && y>=3 && y<11) ? 1 : 2;
    gpu.VRAMDirty[0][0]=true;gpu.VRAMDirty[4][0]=true;
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+256);
    melonDS::Polygon p{};
    Vertex v[4]{};
    p.NumVertices=4;p.VBottom=2;p.FacingView=true;p.Attr=31u<<16;
    p.TexParam=(4u<<26)|(1u<<20)|(1u<<23);
    gpu.GPU3D.RenderPolygonRAM[0]=&p;gpu.GPU3D.RenderNumPolygons=1;
    gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7fff;
    VulkanRenderer3D raster(gpu.GPU3D,context);
    if (!raster.Init()) return false;
#ifdef OGLRENDERER_ENABLED
    InsetReference reference(*nds);
    if (!reference.Init()) return false;
#endif
    for (bool magnify:{true,false})
    for (bool flip:{false,true})
    {
        const int edge=magnify ? 8 : 2;
        for (int i=0;i<4;++i)
        {
            p.Vertices[i]=&v[i];p.FinalW[i]=1024;p.FinalZ[i]=0x400000;
            const bool right=i>=2, bottom=i==1 || i==2;
            v[i].FinalPosition[0]=20+edge*right;
            v[i].FinalPosition[1]=24+edge*bottom;
            for (int axis=0;axis<2;++axis) v[i].HiresPosition[axis]=16*v[i].FinalPosition[axis];
            v[i].TexCoords[0]=16*((right!=flip)?11:3);
            v[i].TexCoords[1]=16*(bottom?11:3);
            for (auto& c:v[i].FinalColor) c=511;
        }
        std::vector<u32> control,native;
        // The inset protects level zero. Smaller mips may already contain
        // neighbour colors, so measure that case separately.
        for (bool inset:{false,true,false})
        {
            Filter filter;
            Configure(filter,sampling);
            filter.MipmapAlphaHandling=true;
            filter.SpriteUVInset=inset;
            raster.SetRenderSettings(2,false,false,RendererSettings::GLScaleAlgorithm::Spline36,
                RendererSettings::TextureAlpha::Bilinear,false,filter.SpriteUVInset,filter);
            raster.RenderFrame();
            const u32* n=raster.ReadNativeRaster();
            if (!n) return false;
            if (native.empty()) native.assign(n,n+256*192);
            if (!Check(std::equal(native.begin(),native.end(),n),"sprite inset changed native pixels")) return false;
            std::vector<u32> image;
            int w,h;
            if (!raster.ReadRasterRGBA(w,h,image) || w!=512 || h!=384) return false;
#ifdef OGLRENDERER_ENABLED
            if (magnify)
            {
                RendererSettings settings{};
                settings.ScaleFactor=2;
                settings.HiresCoordinates=settings.HighPrecisionTextureCoordinates=true;
                settings.TextureFilter=filter;
                reference.SetRenderSettings(settings);
                int step,total;
                while (reference.NeedsShaderCompile()) reference.ShaderCompileStep(step,total);
                reference.Render();
                std::vector<u32> gl;
                int gw,gh;
                if (!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl) ||
                    gw!=w || gh!=h || !CompareTextureRaster(image,gl,0,0,0)) return false;
            }
#endif
            int green=0;
            for (int y=48;y<48+2*edge;++y) for (int x=40;x<40+2*edge;++x)
            {
                const u32 pixel=image[y*w+x];
                green+=(pixel&0xfc00)!=0;
                if (!Check((pixel>>24)==0xff,"sprite lost coverage")) return false;
                if (magnify && inset && !Check((pixel&0xfffcfcfcu)==0xff0000fcu,
                                      "protected sprite lost coverage or sampled its neighbour")) return false;
            }
            if (inset)
            {
                if (!magnify) std::printf("Atlas minified inset only, flipped=%d, %d of %d pixels contain neighbour green\n",
                                          flip,green,4*edge*edge);
            }
            else if (control.empty())
            {
                control=image;
                if (magnify && !Check(green>0,"unclamped control never sampled the neighbour")) return false;
                std::printf("Atlas %s, flipped=%d, %d of %d pixels contain neighbour green\n",
                            magnify ? "inset off" : "minified inset off",flip,green,4*edge*edge);
            }
            else if (!Check(control==image,"toggle failed to restore the original samples")) return false;
        }
    }
    return Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A),"sprite inset modified guest bytes");
}

bool Cases(Vulkan::Context& context,bool filtered,bool strictMulticolor=false)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    for(u32 p=0;p<64;++p)gpu.VRAM_A[p]=u8(p+1);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);
    for(u32 p=0;p<256;++p)palette[p]=(p*3&31)|((p*7&31)<<5)|((p*11&31)<<10);
    // An exact cross-API integration control isolates mip creation, bindings,
    // cache transitions and filter/material execution from implementation-
    // dependent UNORM reduction/interpolation. The multicolor diagnostic below
    // retains its original strict comparison and known one-level failure.
    if(filtered&&!strictMulticolor)for(u32 p=0;p<256;++p)palette[p]=0x03E0;
    gpu.VRAMDirty[0][0]=true;gpu.VRAMDirty[4][0]=true;
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000);
    melonDS::Polygon polygon{};Vertex vertices[4]{};
    polygon.NumVertices=4;polygon.VTop=0;polygon.VBottom=2;polygon.FacingView=true;
    polygon.Attr=31u<<16;polygon.TexParam=4u<<26;
    const int xy[4][2]{{20,24},{20,56},{52,56},{52,24}};
    const s16 uv[4][2]{{32,32},{32,96},{96,96},{96,32}};
    for(u32 i=0;i<4;++i)
    {
        polygon.Vertices[i]=&vertices[i];polygon.FinalW[i]=1024;polygon.FinalZ[i]=0x400000;
        for(u32 axis=0;axis<2;++axis){vertices[i].FinalPosition[axis]=xy[i][axis];
            vertices[i].HiresPosition[axis]=xy[i][axis]*16;vertices[i].TexCoords[axis]=uv[i][axis];}
        for(auto& c:vertices[i].FinalColor)c=511;
    }
    if(filtered)for(u32 i=0;i<4;++i)for(u32 axis=0;axis<2;++axis)
    {
        const s32 origin=axis?24:20;
        vertices[i].FinalPosition[axis]=origin+(xy[i][axis]-origin)/8;
        vertices[i].HiresPosition[axis]=vertices[i].FinalPosition[axis]*16;
        vertices[i].TexCoords[axis]=s16((uv[i][axis]-32)*2);
    }
    gpu.GPU3D.RenderPolygonRAM[0]=&polygon;gpu.GPU3D.RenderNumPolygons=1;
    gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    VulkanRenderer3D raster(gpu.GPU3D,context);if(!raster.Init())return false;
#ifdef OGLRENDERER_ENABLED
    InsetReference reference(*nds);if(!reference.Init())return false;
#endif
    std::vector<u32> native;u32 changed=0;
    for(u32 scale:{2u,4u})for(bool inset:{false,true,false})
    {
        RendererSettings::TextureFilterSettings filter;filter.Anisotropy=filtered?4:1;
        raster.SetRenderSettings(scale,false,true,RendererSettings::GLScaleAlgorithm::Spline36,
            RendererSettings::TextureAlpha::Bilinear,false,inset,filter);
        raster.RenderFrame();const u32* n=raster.ReadNativeRaster();if(!n)return false;
        if(native.empty())native.assign(n,n+256*192);
        if(!Check(std::equal(native.begin(),native.end(),n),"presentation inset alters native raster"))return false;
        std::vector<u32> vk;int w,h;if(!raster.ReadRasterRGBA(w,h,vk))return false;
        if(!Check(w==int(256*scale)&&h==int(192*scale),"inset changed raster extent"))return false;
        static std::vector<u32> off;
        if(inset)changed+=vk!=off;else off=vk;
#ifdef OGLRENDERER_ENABLED
        RendererSettings settings{};settings.ScaleFactor=scale;settings.HiresCoordinates=true;
        settings.HighPrecisionTextureCoordinates=true;settings.TextureScaling.Enabled=true;
        settings.TextureScaling.Algorithm=RendererSettings::GLScaleAlgorithm::Spline36;
        settings.TextureFilter.SpriteUVInset=inset;
        settings.TextureFilter.Anisotropy=filtered?4:1;reference.SetRenderSettings(settings);
        int current,total;while(reference.NeedsShaderCompile())reference.ShaderCompileStep(current,total);
        reference.Render();int gw,gh;std::vector<u32> gl;
        if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl)||gw!=w||gh!=h)return false;
        for(size_t p=0;p<vk.size();++p)if((vk[p]&0xFFFCFCFCu)!=(gl[p]&0xFFFCFCFCu))
        {
            std::fprintf(stderr,"Texture inset %ux enabled=%u pixel=%zu VK=%08x GL=%08x\n",scale,inset,p,vk[p],gl[p]);
            return false;
        }
#endif
        if(!Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A),"inset alters guest texture source"))return false;
    }
    if(filtered)return Check(raster.GetTextureCacheStats().MipUploads>0,"filtered resource control generated no mip chain");
    return Check(changed==2,"both enhanced scales must exercise changed atlas-edge samples");
}
}
int RunVulkanTextureInsetTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="texture-inset";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext gl;gl.setFormat(format);if(!gl.create())return 77;
    QOffscreenSurface surface;surface.setFormat(gl.format());surface.create();if(!gl.makeCurrent(&surface))return 77;
    if(!gladLoadGL())return 77;
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    return CoordinatePrecisionCases(context)&&Cases(context,false)&&SpriteAtlasEdges(context,Sampling::Trilinear)?0:1;
}
int RunVulkanTextureMipTests(bool strictMulticolor)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="texture-mips";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext gl;gl.setFormat(format);if(!gl.create())return 77;
    QOffscreenSurface surface;surface.setFormat(gl.format());surface.create();if(!gl.makeCurrent(&surface))return 77;
    if(!gladLoadGL())return 77;
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    return Cases(context,true,strictMulticolor)&&(strictMulticolor||(FilteredCacheControls(context)&&FilteredMovieArtwork(context)))?0:1;
}
int RunVulkanTextureAlphaMipTests(int mode)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="native-alpha-mips";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext gl;gl.setFormat(format);if(!gl.create())return 77;
    QOffscreenSurface surface;surface.setFormat(gl.format());surface.create();if(!gl.makeCurrent(&surface))return 77;
    if(!gladLoadGL())return 77;
    if (mode==1 && !CheckComputeSamplerAndMipIsolation()) return 1;
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if (mode==15 || mode==16)
    {
#ifndef OGLRENDERER_ENABLED
        return 77;
#else
        const Sampling sampling=mode==15 ? Sampling::Manual : Sampling::Hardware;
        if (sampling==Sampling::Manual &&
            (!CheckManualFootprints() || !SpriteAtlasEdges(context,sampling))) return 1;
        if (sampling==Sampling::Hardware)
        {
            GLfloat limit=1;
            if (OpenGL::HasSamplerAnisotropy()) glGetFloatv(0x84ff,&limit);
            const float vkLevel=std::min(4.f,context.MaxSamplerAnisotropy());
            const float glLevel=std::min(4.f,limit);
            std::printf("Requested 4x AF, Vulkan %.1fx, Compute %.1fx\n",vkLevel,glLevel);
            if (vkLevel<=1 || glLevel<=1) return 77;
            if (!CheckComputeSamplerAndMipIsolation() ||
                !Check(Vulkan::AFProbe(context).Run(vkLevel)==TextureAF::Result::Passed,
                       "Vulkan hardware AF gradient or layer probe failed") ||
                !Check(OpenGL::ProbeAF(true,glLevel)==TextureAF::Result::Passed,
                       "Compute hardware AF gradient or layer probe failed")) return 1;
        }
        return AtlasCropCases(context,false,false,false,sampling) &&
               NativeAlphaMipCases(context,true,false,true,0,false,false,sampling) &&
               TestConnectedTextureAF(context,sampling) ? 0 : 1;
#endif
    }
    if(mode==2)return AtlasCropCases(context)?0:1;
    if(mode==3)return NativeAlphaMipCases(context,true,true)?0:1;
    if(mode==4)return TextureMarginCases(context)&&TextureMarginCacheCases(context)?0:1;
    if(mode==5)return NativeAlphaMipCases(context,true,true,false)?0:1;
    if(mode==6)return NativeAlphaMipCases(context,true,true,true,1)&&
        NativeAlphaMipCases(context,true,true,true,2)&&NativeAlphaMipCases(context,true,true,true,3)?0:1;
    if(mode==7||mode==13)return AtlasCropCases(context,true,false,mode==13)?0:1;
    if(mode==14)return NativeAlphaMipCases(context,true,false,true,0,true,true)?0:1;
    if(mode==8)return ManyAtlasVariants(context)?0:1;
    if(mode==9)return AtlasCropCases(context,false,true)&&NativeCaptureReuse(context)&&TestVulkanNativeFilterIntegration()?0:1;
    if(mode==10)return NativeAlphaMipCases(context,true,false,false,0,true)?0:1;
    if(mode==11)return NativeAlphaMipCases(context,true,false,true,0,true)?0:1;
    if(mode==12)return NativeAlphaMipCases(context,true,true,false,0,true)?0:1;
    if (mode==1) return ScaledMipProducts(context) && MixedTextureMipArray(context) &&
        NativeAlphaMipCases(context,true) ? 0 : 1;
    return NativeAlphaMipCases(context)?0:1;
}
