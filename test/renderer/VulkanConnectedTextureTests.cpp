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
#include "TextureSamplingTests.h"
#include "NDS.h"
#include "VulkanTextureScaler.h"
#include "GPU3D_TexcacheMip.h"
#include <cstdio>
#include <memory>
using namespace melonDS;
using namespace melonDS::TextureSamplingTests;
namespace {
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Connected 3D textures: %s\n",why);return ok;}
#ifdef OGLRENDERER_ENABLED
class ConnectedReference:public GLRenderer {
public:
    explicit ConnectedReference(NDS& nds):GLRenderer(nds,true){}
    void Render(){Rend3D->RenderFrame();}
};
#endif
#ifdef OGLRENDERER_ENABLED
bool ProbeContextSource(Vulkan::Context& context,const TextureReconstructionGroup& group,const TextureVRAMView& vram,u32 scale)
{
    TextureReconstructionSourceWorkspace workspace;std::vector<u32> source;
    workspace.Assemble(group,vram,source);ExtendTextureReconstructionDomain(group.Width,group.Height,source,group.Domain);
    TextureMipPadTransparentRGB(group.Width,group.Height,source.data(),false);
    VulkanTextureScaler scaler(context);
    if(!scaler.Prepare(group.Width,group.Height,scale,source.data(),true,RendererSettings::GLScaleAlgorithm::Spline36,
        RendererSettings::TextureAlpha::Bilinear,TextureScalerOutput::Both))return false;
    VkCommandBuffer command=VK_NULL_HANDLE;
    const VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    if(vkAllocateCommandBuffers(context.GetDevice(),&ai,&command)!=VK_SUCCESS)return false;
    const VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if(vkBeginCommandBuffer(command,&bi)!=VK_SUCCESS)return false;scaler.Record(command);
    const VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&command};
    if(vkEndCommandBuffer(command)!=VK_SUCCESS||vkQueueSubmit(context.GetQueue(),1,&si,VK_NULL_HANDLE)!=VK_SUCCESS||vkQueueWaitIdle(context.GetQueue())!=VK_SUCCESS)return false;
    Vulkan::Buffer host;if(!Vulkan::CreateHostBuffer(context,host,scaler.GetOutput().Size,VK_BUFFER_USAGE_TRANSFER_DST_BIT)||
        !Vulkan::ReadbackBuffer(context,scaler.GetOutput(),host))return false;
    TexcacheOpenGLLoader loader(true);loader.SetScalingAlgorithm(RendererSettings::GLScaleAlgorithm::Spline36);
    loader.SetAlpha(RendererSettings::TextureAlpha::Bilinear);std::vector<u32> gl;
    bool ok=loader.ProcessTextureGPUScale(group.Width,group.Height,scale,source.data(),gl);
    if(!ok||gl.empty())
    {
        Vulkan::DestroyBuffer(context.GetDevice(),host);
        vkFreeCommandBuffers(context.GetDevice(),context.GetCommandPool(),1,&command);
        return false;
    }
    const auto* raw=static_cast<const u32*>(host.Mapped)+scaler.GetRGBAOffset();
    u32 changed=0,maximum=0,first=0;
    for(u32 i=0;ok&&i<gl.size();++i)for(u32 shift=0;shift<32;shift+=8)
    {
        const u32 delta=u32(std::abs(int((raw[i]>>shift)&255)-int((gl[i]>>shift)&255)));
        if(delta&&!changed)first=i;changed+=delta!=0;maximum=std::max(maximum,delta);
    }
    std::fprintf(stderr,"Context %ux raw source: %ux%u, %u different channels, max RGBA8 delta %u; first texel=%u,%u VK=%08x GL=%08x\n",
        scale,group.Width*scale,group.Height*scale,changed,maximum,first%(group.Width*scale),first/(group.Width*scale),raw[first],gl[first]);
    Vulkan::DestroyBuffer(context.GetDevice(),host);vkFreeCommandBuffers(context.GetDevice(),context.GetCommandPool(),1,&command);
    return ok&&maximum<=1;
}
#endif
bool ConnectedTextureCases(Vulkan::Context& context,int diagnosticContextScale,bool legacy,Sampling sampling)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);palette[0]=0;palette[1]=31<<5;palette[2]=31;
    gpu.VRAMDirty[4][0]=true;
    melonDS::Polygon polygons[3]{};Vertex vertices[3][4]{};
    for(u32 draw=0;draw<3;++draw)
    {
        auto& p=polygons[draw];p.NumVertices=4;p.VTop=0;p.VBottom=2;p.FacingView=true;p.Attr=31u<<16;
        const int xy[4][2]{{20,24},{20,32},{28,32},{28,24}},uv[4][2]{{0,0},{0,8},{8,8},{8,0}};
        for(u32 i=0;i<4;++i)
        {
            p.Vertices[i]=&vertices[draw][i];p.FinalW[i]=1024;p.FinalZ[i]=draw==2?0x500000:0x400000;
            for(u32 axis=0;axis<2;++axis)
            {
                const int position=xy[i][axis]+(axis==0?int(draw)*8:0);
                vertices[draw][i].FinalPosition[axis]=position;vertices[draw][i].HiresPosition[axis]=position*16;
                vertices[draw][i].TexCoords[axis]=s16((uv[i][axis]+(axis==0?(draw==2?8:int(draw)*16):0))*16);
            }
            for(auto& c:vertices[draw][i].FinalColor)c=511;
        }
        gpu.GPU3D.RenderPolygonRAM[draw]=&p;
    }
    gpu.GPU3D.RenderNumPolygons=2;gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    VulkanRenderer3D raster(gpu.GPU3D,context);if(!raster.Init())return false;
#ifdef OGLRENDERER_ENABLED
    ConnectedReference reference(*nds);if(!reference.Init())return false;
#endif
    u32 cases=0,changed=0;
    for(u32 sourceFormat:{4u,1u,6u})
    {
        const bool fractional=sourceFormat!=4;
        const u32 format=sourceFormat;
        for(auto& p:polygons)p.TexParam=(format<<26)|(2u<<20)|(2u<<23)|(1u<<29);
        for(u32 y=0;y<32;++y)for(u32 x=0;x<32;++x)
        {
            const bool authored=(x<8||(x>=16&&x<24))&&y<8;
            const u8 index=authored?(y>=2&&y<6?1:0):2;
            gpu.VRAM_A[y*32+x]=index|(fractional&&index?0x80:0);
        }
        gpu.VRAMDirty[0][0]=true;
        const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000),guestPalette(gpu.VRAM_E,gpu.VRAM_E+0x10000);
        raster.SetRenderSettings(1);raster.RenderFrame();const auto* n=raster.ReadNativeRaster();if(!n)return false;
        const std::vector<u32> native(n,n+256*192);
        for(u32 scale:{2u,3u,4u})for(bool filtered:{false,true})for(auto algorithm:
            legacy?std::vector{RendererSettings::GLScaleAlgorithm::Spline36}:
                std::vector{RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::GLScaleAlgorithm::CuNNy4x32})
        {
            std::vector<u32> off;
            const auto builds=raster.GetTextureCacheStats().ReconstructionUploads;
            for(bool connected:{false,true,false})
            {
                RendererSettings::TextureFilterSettings filter;
                if (filtered) Configure(filter,sampling);
                filter.Smart2DFiltering=filter.SpriteUVInset=true;
                filter.MipmapAlphaHandling=!legacy;filter.BinaryAlphaHandling=true;
                RendererSettings::TextureScalingSettings source;source.Enabled=true;source.ReconstructCompatible3D=connected;
                source.ReconstructCompatible3DEdgeContext=true;source.ReconstructCompatible3DFractionalAlpha=fractional;
                source.Algorithm=algorithm;
                source.LegacyAlphaHandling=legacy;
                raster.SetRenderSettings(scale,false,true,algorithm,RendererSettings::TextureAlpha::Bilinear,true,true,filter,source);
                raster.RenderFrame();n=raster.ReadNativeRaster();
                if(!Check(n&&std::equal(native.begin(),native.end(),n),"connected textures change native raster"))return false;
                int w,h;std::vector<u32> actual;if(!raster.ReadRasterRGBA(w,h,actual))return false;
                if(!connected)
                {if(off.empty())off=actual;else if(!Check(off==actual,"connected-texture off transition fails restoration"))return false;continue;}
                changed+=actual!=off;
                if(!Check(raster.GetTextureCacheStats().ReconstructionUploads>builds,"no connected texture product was built"))return false;
#ifdef OGLRENDERER_ENABLED
                RendererSettings settings{};settings.ScaleFactor=scale;settings.HiresCoordinates=settings.HighPrecisionTextureCoordinates=true;
                settings.TextureFilter=filter;settings.TextureScaling=source;
                reference.SetRenderSettings(settings);int step,total;
                while(reference.NeedsShaderCompile())reference.ShaderCompileStep(step,total);reference.Render();
                int gw,gh;std::vector<u32> gl;if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl)||gw!=w||gh!=h)return false;
                if (filtered && sampling==Sampling::Hardware)
                {
                    if (!CompareHardware("connected",actual,gl,w)) return false;
                }
                else
                {
                    for(u32 i=0;i<actual.size();++i)if((actual[i]&0xFFFCFCFCu)!=(gl[i]&0xFFFCFCFCu))
                    {std::fprintf(stderr,"Connected texture fractional=%u scale=%u filtered=%u algorithm=%u pixel=%u VK=%08x GL=%08x\n",
                        fractional,scale,filtered,u32(algorithm),i,actual[i],gl[i]);return false;}
                }
#endif
                const auto uploads=raster.GetTextureCacheStats().ReconstructionUploads;
                const auto hits=raster.GetTextureCacheStats().ReconstructionHits;raster.RenderFrame();std::vector<u32> repeated;
                if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(actual==repeated&&uploads==raster.GetTextureCacheStats().ReconstructionUploads&&
                    raster.GetTextureCacheStats().ReconstructionHits>hits,"connected texture product is rebuilt or changes on reuse"))return false;
                if(!fractional&&scale==2&&!filtered&&algorithm==RendererSettings::GLScaleAlgorithm::Spline36)
                {
                    const auto unused=gpu.VRAM_A[800],authored=gpu.VRAM_A[99];
                    gpu.VRAM_A[800]^=1;gpu.VRAMDirty[0][1]=true;raster.RenderFrame();
                    if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(repeated==actual&&
                        uploads==raster.GetTextureCacheStats().ReconstructionUploads,"unrelated atlas write invalidates assembled pixels"))return false;
                    gpu.VRAM_A[800]=unused;gpu.VRAM_A[99]=2;gpu.VRAMDirty[0][0]=true;gpu.VRAMDirty[0][1]=true;raster.RenderFrame();
                    if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(repeated!=actual&&
                        uploads+1==raster.GetTextureCacheStats().ReconstructionUploads,"authored write reuses a stale assembled product"))return false;
                    gpu.VRAM_A[99]=authored;gpu.VRAMDirty[0][0]=true;raster.RenderFrame();
                    if(!raster.ReadRasterRGBA(w,h,repeated)||!Check(repeated==actual&&
                        uploads+1==raster.GetTextureCacheStats().ReconstructionUploads,"restored authored bytes fail exact retained-product reuse"))return false;
                }
                if (!legacy && !fractional && algorithm==RendererSettings::GLScaleAlgorithm::Spline36)
                {
                    // Requesting source mips must only supersede reconstruction
                    // at the filtered power-of-two scales in this fixture.
                    const bool eligible=filtered && (scale==2 || scale==4);
                    const auto before=raster.GetTextureCacheStats();
                    source.SourceMips=true;
                    raster.SetRenderSettings(scale,false,true,algorithm,RendererSettings::TextureAlpha::Bilinear,true,true,filter,source);
                    raster.RenderFrame();
                    const auto after=raster.GetTextureCacheStats();
                    n=raster.ReadNativeRaster();
                    if (!Check(n && std::equal(native.begin(),native.end(),n),"source mips changed native pixels") ||
                        !raster.ReadRasterRGBA(w,h,repeated) ||
                        !Check(after.ReconstructionUploads==before.ReconstructionUploads,"source mips rebuilt reconstruction")) return false;
                    if (eligible)
                    {
                        if (!Check(repeated==off && after.ReconstructionHits==before.ReconstructionHits,
                                   "eligible source mips failed to bypass reconstruction")) return false;
                    }
                    else if (!Check(repeated==actual && after.ReconstructionHits>before.ReconstructionHits,
                                    "ineligible source mips interrupted reconstruction reuse")) return false;
#ifdef OGLRENDERER_ENABLED
                    settings.TextureScaling=source;
                    reference.SetRenderSettings(settings);
                    while(reference.NeedsShaderCompile())reference.ShaderCompileStep(step,total);
                    reference.Render();
                    if (!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl) || gw!=w || gh!=h) return false;
                    if (filtered && sampling==Sampling::Hardware)
                    {
                        if (!CompareHardware("source mip toggle",repeated,gl,w)) return false;
                    }
                    else if (!Check(std::equal(repeated.begin(),repeated.end(),gl.begin(),gl.end(),
                        [](u32 a,u32 b){return ((a^b)&0xfffcfcfcu)==0;}),"source mip toggle differs from Compute")) return false;
#endif
                }
                ++cases;
            }
        }
        if(!fractional)
        {
            gpu.GPU3D.RenderNumPolygons=3;
            TextureReconstructionPlanCache planner;
            const std::vector<melonDS::Polygon*> inputs{&polygons[0],&polygons[1],&polygons[2]};
            const auto& plan=planner.Get(inputs,true,false);
            if(!Check(plan.Groups.size()==1&&!plan.Groups[0].ContextSpans.empty(),"cross-depth edge donor was not admitted"))return false;
            // Keep strict 3x/4x cases available as separate numerical diagnostics.
            for(u32 scale:diagnosticContextScale?std::vector<u32>{u32(diagnosticContextScale)}:std::vector<u32>{2})
            {
                std::vector<u32> off,nativeDonor;
                for(bool edge:{false,true,false})
                {
                    RendererSettings::TextureFilterSettings filter;
                    RendererSettings::TextureScalingSettings source;source.Enabled=true;source.ReconstructCompatible3D=true;
                    source.ReconstructCompatible3DEdgeContext=edge;
                    raster.SetRenderSettings(scale,false,true,RendererSettings::GLScaleAlgorithm::Spline36,
                        RendererSettings::TextureAlpha::Bilinear,true,true,filter,source);
                    raster.RenderFrame();int w,h;std::vector<u32> actual;if(!raster.ReadRasterRGBA(w,h,actual))return false;
                    const auto* n=raster.ReadNativeRaster();if(!n)return false;
                    if(nativeDonor.empty())nativeDonor.assign(n,n+256*192);
                    else if(!Check(std::equal(nativeDonor.begin(),nativeDonor.end(),n),"edge context changes native depth/geometry"))return false;
                    if(!edge)
                    {if(off.empty())off=actual;else if(!Check(off==actual,"edge context fails off restoration"))return false;continue;}
                    if(!Check(actual!=off,"admitted donor never changes reconstructed pixels"))return false;
#ifdef OGLRENDERER_ENABLED
                    RendererSettings settings{};settings.ScaleFactor=scale;settings.HiresCoordinates=settings.HighPrecisionTextureCoordinates=true;
                    settings.TextureScaling=source;settings.TextureFilter=filter;settings.TextureFilter.SpriteUVInset=true;
                    settings.TextureFilter.Smart2DFiltering=true;reference.SetRenderSettings(settings);int step,total;
                    while(reference.NeedsShaderCompile())reference.ShaderCompileStep(step,total);reference.Render();
                    int gw,gh;std::vector<u32> gl;if(!reference.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,gw,gh,gl)||gw!=w||gh!=h)return false;
                    for(u32 i=0;i<actual.size();++i)if((actual[i]&0xFFFCFCFCu)!=(gl[i]&0xFFFCFCFCu))
                    {ProbeContextSource(context,plan.Groups[0],{gpu.VRAMFlat_Texture,gpu.VRAMFlat_TexPal},scale);
                        std::fprintf(stderr,"Connected edge context scale=%u pixel=%u VK=%08x GL=%08x\n",scale,i,actual[i],gl[i]);return false;}
#endif
                }
            }
            gpu.GPU3D.RenderNumPolygons=2;
        }
        if(!Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A)&&std::equal(guestPalette.begin(),guestPalette.end(),gpu.VRAM_E),
            "connected texture reconstruction writes guest bytes"))return false;
    }
    std::printf("Connected 3D textures: %u scenes, %u changed controls; exact native/guest and retained cache checks passed\n",cases,changed);
    return Check(cases==(legacy?18:36)&&changed>0,"connected fixture did not exercise changed enhanced output");
}
}
int RunVulkanConnectedTextureTests(int diagnosticContextScale,bool legacy)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="connected-textures";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext gl;gl.setFormat(format);if(!gl.create())return 77;
    QOffscreenSurface surface;surface.setFormat(gl.format());surface.create();if(!gl.makeCurrent(&surface))return 77;
    if(!gladLoadGL())return 77;
#endif
#ifndef OGLRENDERER_ENABLED
    if(diagnosticContextScale)return 77;
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    return ConnectedTextureCases(context,diagnosticContextScale,legacy,Sampling::Trilinear)?0:1;
}

bool TestConnectedTextureAF(Vulkan::Context& context,Sampling sampling)
{
    return ConnectedTextureCases(context,0,false,sampling);
}
