// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU3D_Vulkan.h"
#include "GPU3D_Texture2DPolicy.h"
#include "NDS.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
using namespace melonDS;
namespace
{
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Vulkan native UI textures: %s\n",why);return ok;}
bool Case(Vulkan::Context& context,u32 scale,u32 format)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& g=gpu.GPU3D;
    VulkanRenderer3D renderer(g,context);if(!renderer.Init())return false;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    for(u32 i=0;i<64;++i)gpu.VRAM_A[i]=u8(format==1?1+(i%31)|(((i*3)%8)<<5):
        format==6?1+(i%7)|(((i*5)%32)<<3):i+1);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);
    for(u32 i=0;i<256;++i)palette[i]=u16(i*719);
    gpu.VRAMDirty[0].SetRange(0,1);gpu.VRAMDirty[4].SetRange(0,1);
    Vertex vertices[2][4]{};melonDS::Polygon polygons[2]{};
    constexpr s32 positions[4][2]={{0,0},{0,80},{80,80},{80,0}};
    for(u32 q=0;q<2;++q){auto& p=polygons[q];
        for(u32 i=0;i<4;++i){auto& v=vertices[q][i];
            v.FinalPosition[0]=positions[i][0]+20+100*q;v.FinalPosition[1]=positions[i][1]+20;
            v.HiresPosition[0]=v.FinalPosition[0]*16;v.HiresPosition[1]=v.FinalPosition[1]*16;
            v.TexCoords[0]=q?(i>=2?128:0):(i>=2?32:16);v.TexCoords[1]=i==1||i==2?128:0;
            std::fill_n(v.FinalColor,3,511);p.Vertices[i]=&v;p.FinalW[i]=1024;p.FinalZ[i]=0x400000;}
        p.NumVertices=4;p.VTop=0;p.VBottom=2;p.FacingView=true;p.Attr=31u<<16;p.TexParam=format<<26;
        g.RenderPolygonRAM[q]=&p;
    }
    g.RenderNumPolygons=2;g.RenderDispCnt=1;g.RenderClearAttr1=0;g.RenderClearAttr2=0x7FFF;
    if(!Check(IsStretchedTexture2DStrip(polygons[0])&&!IsStretchedTexture2DStrip(polygons[1]),"shared GL classifier fixture"))return false;
    const std::vector<u8> guestA(gpu.VRAM_A,gpu.VRAM_A+128*1024),guestE(gpu.VRAM_E,gpu.VRAM_E+64*1024);
    std::vector<u32> native,unscaled,enhanced,smart;u64 uploads=0;
    for(u32 mode=0;mode<4;++mode){
        renderer.SetRenderSettings(scale,false,mode!=0,RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::TextureAlpha::Bilinear,mode==2);
        renderer.RenderFrame();const auto* raw=renderer.ReadNativeRaster();if(!raw)return false;
        std::vector<u32> current(raw,raw+256*192),pixels;int w,h;
        if(!renderer.ReadRasterRGBA(w,h,pixels)||w!=s32(256*scale)||h!=s32(192*scale))return false;
        if(mode==0){native=current;unscaled=std::move(pixels);}
        else if(!Check(current==native,"sampling policy changes guest-native raster"))return false;
        if(mode==1){enhanced=std::move(pixels);uploads=renderer.GetTextureCacheStats().Uploads;}
        if(mode==2){smart=std::move(pixels);u32 fillChanges=0,artChanges=0;
            for(u32 i=0;i<smart.size();++i){const bool fill=i%w<110*scale;
                if(!Check(smart[i]==(fill?unscaled[i]:enhanced[i]),"same material merged native fill with enhanced artwork"))return false;
                fillChanges+=fill&&smart[i]!=enhanced[i];artChanges+=!fill&&smart[i]!=unscaled[i];}
            if(!Check(fillChanges&&artChanges&&renderer.GetTextureCacheStats().Native2DDraws>0,"fixture must exercise both sampling choices"))return false;
            std::printf("Smart native UI %ux format=%u: %u fill pixels restored, %u artwork pixels enhanced, mixed same-material draws exact\n",scale,format,fillChanges,artChanges);
        }
        if(mode==3&&!Check(pixels==enhanced,"toggling policy changes previous enhanced output"))return false;
        if(mode>=2&&!Check(renderer.GetTextureCacheStats().Uploads==uploads,"policy toggle duplicates native/enhanced texture resources"))return false;
        if(!Check(!std::memcmp(guestA.data(),gpu.VRAM_A,guestA.size())&&!std::memcmp(guestE.data(),gpu.VRAM_E,guestE.size()),"texture selection changes guest memory"))return false;
    }
    renderer.Reset();
    return Check(renderer.GetTextureCacheStats().Native2DDraws==0,"reset retains stale native UI draw statistics");
}
}
int RunVulkanTexture2DTests(){Vulkan::Context context;if(!context.Init())return 77;for(u32 scale:{2u,3u,4u})for(u32 format:{4u,1u,6u})if(!Case(context,scale,format))return 1;return 0;}
