// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanBitmapSources.h"
#include "VulkanArtworkReadback.h"
#include "NativeArtworkColor.h"
#include "VulkanScanoutBatch.h"
#include "VulkanOBJSources.h"
#include "VulkanRasterFixture.h"
#include "LayerCompositionRules.h"
#include "NDS.h"
#include <cmath>
#include <cstdio>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
bool ReconstructBGWithGL(const std::vector<melonDS::u32>&,melonDS::u32,melonDS::u32,melonDS::u32,bool,std::vector<melonDS::u32>&);
#endif
using namespace melonDS;
namespace
{
bool Check(bool ok,const char* message)
{if(!ok)std::fprintf(stderr,"Neural BG: %s\n",message);return ok;}
#ifdef OGLRENDERER_ENABLED
bool GLProduct(const std::vector<u32>& decoded,u32 width,u32 height,u32 scale,bool clamp,std::vector<u32>& reference)
{
    std::vector<u32> input(decoded.size());
    for(u32 p=0;p<decoded.size();++p)
    {
        const u32 color=EncodeNativeArtworkColor(decoded[p]);u32 rgba=color&0xFF000000;
        for(u32 shift:{0u,8u,16u}){const u32 c=(color>>shift)&255;rgba|=((c&63)*4+(c>>6))<<shift;}
        input[p]=(rgba&0xFF00FF00)|((rgba&255)<<16)|((rgba>>16)&255);
    }
    return ReconstructBGWithGL(input,width,height,scale,clamp,reference);
}
bool CompareGL(const std::vector<u32>& decoded,u32 width,u32 height,u32 scale,bool clamp,const std::vector<u32>& actual)
{
    std::vector<u32> reference;
    if(!GLProduct(decoded,width,height,scale,clamp,reference))return false;
    u32 max8=0,max6=0,differences=0;
    for(u32 p=0;p<actual.size();++p)for(u32 shift:{0u,8u,16u})
    {
        const u32 a=(actual[p]>>shift)&255,b=(reference[p]>>(16-shift))&255;
        max8=std::max(max8,u32(std::abs(s32(a)-s32(b))));
        const u32 error=std::abs(s32(a>>2)-s32(b>>2));max6=std::max(max6,error);differences+=a!=b;
        if(error>1){std::fprintf(stderr,"BG source scale=%u size=%ux%u clamp=%d xy=%u,%u channel=%u GL=%u VK=%u\n",
            scale,width,height,clamp,p%(width*scale),p/(width*scale),shift,b,a);return false;}
    }
    std::printf("Neural BG source scale=%u size=%ux%u clamp=%d: %zu pixels, %u changed RGB8 channels, max RGB8 error %u, max RGB6 error %u\n",
        scale,width,height,clamp,actual.size(),differences,max8,max6);return true;
}
#endif
bool SourceCases(const Vulkan::Context& context,u32 scale)
{
    VulkanBitmapSources cache(context,[]{return true;},scale);
    std::vector<u8> bytes(512*1024);NonStupidBitField<1024> all(0,1024);u64 count=0;
    for(auto extent:{std::array<u32,2>{128,128},{256,256},{512,256},{512,512}})
    {
        const u32 width=extent[0],height=extent[1];
        const ExtendedBitmapLayout layout{width,height,width==128?7u:width==256?8u:9u,0};
        for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)
        {
            const u16 color=u16(((x*7+y*3)&31)|(((x/3+y*11)&31)<<5)|(((x*13+y/5)&31)<<10)|(((x+y)%17)?0x8000:0));
            std::memcpy(bytes.data()+2*(y*width+x),&color,2);
        }
        cache.BeginLine(0);cache.ObserveMemory(0,bytes.data(),bytes.size(),all);
        const u32 base=cache.Find(0,layout);if(!Check(base!=VulkanBitmapSources::NoSource,"native map uploads"))return false;
        for(bool clamp:{false,true})
        {
            const u32 source=cache.RequestReconstruction(base,clamp);
            if(!Check(source!=VulkanBitmapSources::NoSource,"background product allocates"))return false;
            std::vector<u32> actual,repeated;
            if(!ReadReconstructedArtwork(context,cache,source,width*height*scale*scale,actual))return false;
            if(!Check(cache.GetReconstructionCount()==++count,"one chain per source/domain revision"))return false;
#ifdef OGLRENDERER_ENABLED
            VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),all);BitmapArtworkSnapshot snapshot;
            if(!snapshot.Decode(layout,memory)||!CompareGL(snapshot.GetPixels(),width,height,scale,clamp,actual))return false;
#endif
            const u64 patches=cache.GetPatchCount();
            if(!Check(cache.RequestReconstruction(base,clamp)==source,"warm source allocation is stable")||
                !ReadReconstructedArtwork(context,cache,source,width*height*scale*scale,repeated)||
                !Check(repeated==actual&&cache.GetReconstructionCount()==count&&cache.GetPatchCount()==patches,"warm source reruns inference"))return false;
        }
    }
    return true;
}
bool TiledSources(const Vulkan::Context& context)
{
    constexpr u32 scale=2;NonStupidBitField<1024> all(0,1024);
    for(u32 type=0;type<4;++type)for(bool extended:{false,true})
    {
        if(extended&&(type==0||type==2))continue;
        VulkanBitmapSources cache(context,[]{return true;},scale);std::vector<u8> bytes(512*1024);
        std::array<u16,65*256> palette{};for(u32 p=0;p<palette.size();++p)palette[p]=u16(p*719);
        for(u32 y=0;y<32;++y)for(u32 x=0;x<32;++x)
        {
            const u16 entry=u16(((x&1)<<10)|((y&1)<<11));
            if(type!=2)std::memcpy(bytes.data()+2*(y*32+x),&entry,2);
        }
        for(u32 p=0;p<64;++p)bytes[65536+p]=type==0?u8(0x10+(p%7)*0x11):u8(p%8);
        const TiledBGSourceLayout layout{256,256,type,extended?1u:0u,65536,0,0};
        cache.ObserveMemory(0,bytes.data(),bytes.size(),all);cache.ObservePalette(0,palette.data());
        if(extended)cache.ObserveExtendedPalette(0,0,palette.data()+256);
        const u32 first=cache.FindTiled(0,layout),product=cache.RequestReconstruction(first,false);
        std::vector<u32> original,changed,retained;
        if(!Check(product!=VulkanBitmapSources::NoSource,"tiled neural source allocates")||
            !ReadReconstructedArtwork(context,cache,product,256*256*scale*scale,original))return false;
#ifdef OGLRENDERER_ENABLED
        VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),all);TiledBGArtworkSnapshot snapshot;
        if(!snapshot.Decode(layout,memory,palette.data(),palette.size(),1)||!CompareGL(snapshot.GetPixels(),256,256,scale,false,original))return false;
#endif
        cache.RecordRow(0,{first});cache.RetainReconstruction(0,first,false);cache.BeginLine(0);
        const u32 palBase=extended?256:0;palette[palBase+255]^=0x7FFF;
        if(extended)cache.ObserveExtendedPalette(0,0,palette.data()+256);else cache.ObservePalette(0,palette.data());
        if(!Check(cache.FindTiled(0,layout)==first&&cache.RequestReconstruction(first,false)==product,"unused palette changes should reuse neural products"))return false;
        palette[palBase+1]^=0x7FFF;
        if(extended)cache.ObserveExtendedPalette(0,0,palette.data()+256);else cache.ObservePalette(0,palette.data());
        const u32 second=cache.FindTiled(0,layout),next=cache.RequestReconstruction(second,false);
        if(!Check(second!=first&&next!=product,"used palette changes require immutable neural revision")||
            !ReadReconstructedArtwork(context,cache,next,original.size(),changed)||!Check(changed!=original,"used palette must reach neural output")||
            !ReadReconstructedArtwork(context,cache,product,original.size(),retained)||!Check(retained==original,"palette revision overwrites queued product"))return false;
        const u64 count=cache.GetReconstructionCount();cache.ObserveMemory(0,bytes.data(),bytes.size(),all);
        if(!Check(cache.FindTiled(0,layout)==second&&cache.RequestReconstruction(second,false)==next,"identical dirty rewrite should reuse neural product")||
            !ReadReconstructedArtwork(context,cache,next,original.size(),changed)||!Check(cache.GetReconstructionCount()==count,"dirty-only rewrite reruns inference"))return false;
        bytes[65536]^=0x11;cache.ObserveMemory(0,bytes.data(),bytes.size(),all);
        if(!Check(cache.FindTiled(0,layout)!=second,"tile revision must invalidate neural lookup"))return false;
    }
    // Largest admitted tiled source: four native blocks and the complete 4x
    // output budget. A repeated tile must preserve its phase across all 64 patches.
    VulkanBitmapSources cache(context,[]{return true;},4);std::vector<u8> bytes(512*1024);
    std::array<u16,256> palette{};for(u32 p=0;p<256;++p)palette[p]=u16(p*719);
    for(u32 p=0;p<64;++p)bytes[65536+p]=u8(p%8);
    cache.ObserveMemory(0,bytes.data(),bytes.size(),all);cache.ObservePalette(0,palette.data());
    const u32 small=cache.FindTiled(0,{128,128,2,0,65536,0,0});std::vector<u32> phase,large;
    if(!ReadReconstructedArtwork(context,cache,cache.RequestReconstruction(small,false),128*128*16,phase))return false;
    cache.BeginLine(0);const u32 base=cache.FindTiled(0,{1024,1024,2,0,65536,0,0});
    const u32 product=cache.RequestReconstruction(base,false);
    if(!Check(product!=VulkanBitmapSources::NoSource,"1024-square 4x map fits exact budget")||
        !ReadReconstructedArtwork(context,cache,product,1024*1024*16,large))return false;
    for(u32 y=0;y<4096;++y)for(u32 x=0;x<4096;++x)
        if(!Check(large[y*4096+x]==phase[(y%512)*512+x%512],"large-source neural patch phase differs"))return false;
    std::puts("Neural tiled BG: six formats/palette modes, immutable palette revisions, dirty-only reuse, tile invalidation, 1024-square 4x phase passed");return true;
}

#ifdef OGLRENDERER_ENABLED
struct Scene {
    u32 Priorities=0x39,Blend=0x3F40|15,Factors=9|(7<<8)|(11<<16);
    struct Transform {s32 X,Y,A,B,C,D;};
    Transform Bitmaps[4];
};
u32 Compose(const u32* colors,const Scene& scene,u32 window)
{
    u32 first=5,second=5;
    const auto key=[&](u32 l){return LayerOrderKey(l,l==4?(window>>8)&3:(scene.Priorities>>(l*2))&3);};
    for(u32 l=0;l<5;++l)if(colors[l]&&(window&(1u<<l)))
    {
        if(first==5||key(l)<key(first)){second=first;first=l;}
        else if(second==5||key(l)<key(second))second=l;
    }
    const u32 f=colors[first]>>24,s=colors[second]>>24;
    const u32 effect=LayerColorEffect((f&128)?16:f,(s&128)?16:s,(f&128)?2:0,f&31,
        scene.Blend,(scene.Blend>>6)&3,scene.Factors&31,(scene.Factors>>8)&31,(scene.Factors>>16)&31,window&32);
    return Apply2DColorEffect(colors[first],colors[second],effect&7,(effect>>8)&31,(effect>>16)&31)&0x003F3F3F;
}
bool Scenes(const Vulkan::Context& context,u32 scale)
{
    std::array<std::vector<u32>,4> decoded,reference;
    std::vector<u8> bytes(512*1024);NonStupidBitField<1024> all(0,1024);
    for(u32 bg=0;bg<4;++bg)for(u32 y=0;y<256;++y)for(u32 x=0;x<256;++x)
    {
        const u16 color=u16(((x*3+bg*7)&31)|(((x+y*5+bg*11)&31)<<5)|(((x/3+y*7+bg*13)&31)<<10)|(((x+y*3+bg*5)%19)?0x8000:0));
        std::memcpy(bytes.data()+bg*131072+2*(y*256+x),&color,2);
    }
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init())return false;
    auto& frame=batch.Frame();frame.End=8;
    std::memcpy(frame.MainBG,bytes.data(),bytes.size());
    VulkanBitmapSources cache(context,[]{return true;},scale);
    cache.ObserveMemory(0,bytes.data(),bytes.size(),all);
    Scene scene;
    u32 sources[4];
    VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),all);
    for(u32 bg=0;bg<4;++bg)
    {
        cache.BeginLine(0);
        sources[bg]=cache.Find(0,{256,256,8,bg*131072});
        if(!Check(sources[bg]!=VulkanBitmapSources::NoSource,"scene native source"))return false;
        BitmapArtworkSnapshot snapshot;if(!snapshot.Decode({256,256,8,bg*131072},memory))return false;
        decoded[bg]=snapshot.GetPixels();
    }
    std::vector<u32> display;
    for(u32 domain=0;domain<2;++domain)
    {
        for(u32 bg=0;bg<4;++bg)if(!GLProduct(decoded[bg],256,256,scale,domain!=0,reference[bg]))return false;
        for(u32 mode=0;mode<3;++mode)
        {
            for(u32 bg=0;bg<4;++bg)
            {
                auto& r=scene.Bitmaps[BGArtworkSlot(bg)];
                r.X=(mode==0?127:mode==1?-3:125)*256+64;r.Y=(mode==1?-1:127)*256+128;
                r.A=mode==2?181:256;r.B=mode==2?-64:0;r.C=mode==2?64:0;r.D=mode==2?181:256;
            }
            const auto pixel=[](u32 x,u32 y){struct {u32 WindowPriority,OBJ;} p{};p.WindowPriority=32|((x/23+y)%5==0?10:15);p.OBJ=x%13?0:0x80002010;p.WindowPriority|=u32(x%4)<<8;return p;};
            cache.BeginLine(0);
            for(u32 y=0;y<frame.End;++y){
                auto& row=frame.Rows[y];row.CaptureWidth=256;
                auto& e=row.Engines[0];
                e.Display=0x19f00;e.Layers=31;e.Blend=scene.Blend;e.Factors=scene.Factors;
                e.Palette[0]=16|(4<<5)|(8<<10);e.Palette[128]=(8|(16<<5))<<16;
                e.WinRegs=47|(42<<8);e.OBJBase=y*128;e.OBJCount=0;
                // Object-window spans encode the repeating 23-pixel stencil.
                frame.MainOBJ[0]=0x11;
                for(u32 x=0;x<256;x+=23)if((x/23+y)%5==0)
                    frame.Objects[e.OBJBase+e.OBJCount++]={s32(x),s32(x+23),0,0,0,0,0,0,8|(8<<16),0,32,0,0,8,~0u,0};
                for(u32 bg=0;bg<4;++bg){
                    const auto& r=scene.Bitmaps[BGArtworkSlot(bg)];
                    const auto product=cache.RequestReconstruction(sources[bg],domain!=0);
                    if(product==VulkanBitmapSources::NoSource)return false;
                    e.Control[bg]=((scene.Priorities>>(2*bg))&3)|(domain?0:8192);
                    e.BG[bg]={VulkanScanoutLayout::DirectBitmap,256|(256<<16),bg*131072,0,0,product,
                        r.X+r.B*s32(y),r.Y+r.D*s32(y),r.A,r.C,r.B,r.D};
                }
            }
            VulkanScanoutPass::CaptureTransfers t{};
            t.ScanoutBackground=cache.GetReconstructedInfo();
            t.PrepareScanoutSource=[&](VkCommandBuffer cmd){cache.RecordUploads(cmd);};
            std::vector<u32> retained;
            if(!batch.Draw(t)||!batch.LCD(0,display)||!batch.Capture(frame.End,retained))return false;
            u32 maxError=0;
            for(u32 y=0;y<8*scale;++y)for(u32 x=0;x<256*scale;++x)
            {
                const auto p=pixel(x/scale,y/scale);u32 colors[6]={0,0,0,0,p.OBJ,0x20100820};
                for(u32 bg=0;bg<4;++bg)
                {
                    const auto& r=scene.Bitmaps[BGArtworkSlot(bg)];
                    const double px=(x+.5)/scale,py=(y+.5)/scale;
                    const double sx=(r.X+r.A*px+r.B*py)/256.,sy=(r.Y+r.C*px+r.D*py)/256.;
                    s32 nx=s32(std::floor(sx)),ny=s32(std::floor(sy));
                    if(domain&&(nx<0||ny<0||nx>=256||ny>=256))continue;
                    nx=(nx%256+256)%256;ny=(ny%256+256)%256;
                    if(!(decoded[bg][ny*256+nx]>>24))continue;
                    // Scanout bilinearly samples the independently reconstructed
                    // GL texture. DS coverage above remains a point sample.
                    const s32 size=256*scale;
                    const double tx=sx*scale-.5,ty=sy*scale-.5;
                    const s32 ix=std::floor(tx),iy=std::floor(ty);
                    const auto index=[&](s32 v){return domain?std::clamp(v,0,size-1):(v%size+size)%size;};
                    u32 c=0;
                    for(u32 shift:{0u,8u,16u}){
                        double sum=0;
                        for(int j=0;j<2;++j)for(int i=0;i<2;++i)
                            sum+=((reference[bg][index(iy+j)*size+index(ix+i)]>>shift)&255)*
                                (i?tx-ix:1-(tx-ix))*(j?ty-iy:1-(ty-iy));
                        c|=u32(std::round(sum))<<shift;
                    }
                    colors[bg]=((c>>18)&63)|((c>>2)&0x3F00)|((c<<14)&0x3F0000)|(1u<<(24+bg));
                }
                const u32 e=Compose(colors,scene,p.WindowPriority),d=display[y*256*scale+x],a=((d>>18)&63)|((d>>2)&0x3F00)|((d<<14)&0x3F0000);
                if(!Check((retained[y*256*scale+x]&0x003f3f3fu)==a,"neural combined re-capture changes displayed RGB6"))return false;
                for(u32 shift:{0u,8u,16u})maxError=std::max(maxError,u32(std::abs(s32((a>>shift)&63)-s32((e>>shift)&63))));
            }
            if(!Check(maxError<=1,"combined GL products/order/windows/blend differ")){std::fprintf(stderr,"scene scale=%u domain=%u mode=%u max=%u\n",scale,domain,mode,maxError);return false;}
        }
    }
    if(!Check(cache.GetReconstructionCount()==8,"warm transforms/rows/re-capture should reuse four products per domain"))return false;
    std::printf("Neural BG scenes scale=%u: four sources, wrap/clamp, patch/map seams, affine transforms, OBJ, windows/blend, exact RGB6 re-capture, warm reuse passed\n",scale);return true;
}
#endif

// A visible text background bordered by transparent rows outside the LCD.
bool TextLCDBoundaryCoverage(const Vulkan::Context& context)
{
    using namespace VulkanScanoutLayout;
    constexpr u32 scale=4, size=256, area=size*size*scale*scale;
    TestScenes::ScanoutBatch batch(context,scale);
    if (!batch.Init()) return false;
    auto& frame=batch.Frame();
    Vulkan::Buffer artwork;
    if (!Vulkan::CreateHostBuffer(context,artwork,area*sizeof(u32),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return false;
    // Tile zero is opaque and tile one is empty. The 192 visible rows
    // end at transparent padding on both sides of the vertical wrap.
    std::fill_n(frame.MainBG,64,1);
    for (u32 y=0;y<32;++y)
        for (u32 x=0;x<32;++x)
            if (y>=24 || x==8 || y==12) frame.MainBG[16384+2*(y*32+x)]=1;
    // Deliberately supply half coverage everywhere. The native footprint
    // should reject it on plateaus and preserve it at real internal edges.
    std::fill_n(static_cast<u32*>(artwork.Mapped),area,0x800000ffu);
    for (u32 y=0;y<192;++y)
    {
        auto& e=frame.Rows[y].Engines[0];
        e.Layers=4;
        e.Display=0x10400;
        e.Palette[0]=31<<10;
        e.StackOptions=4u<<FractionalBackgroundShift;
        e.BG[2]={Text8,size|(size<<16),16384,0,0,0,0,s32(y*256),256,0,0,256};
    }
    VulkanScanoutPass::CaptureTransfers transfers{};
    transfers.ScanoutBackground={artwork.Handle,0,artwork.Size};
    std::vector<u32> lcd;
    const bool ok=batch.Draw(transfers) && batch.LCD(0,lcd);
    Vulkan::DestroyBuffer(context.GetDevice(),artwork);
    if (!ok) return false;
    const auto at=[&](u32 x,u32 y){return lcd[y*size*scale+x]&0xffffffu;};
    const u32 solid=at(32,8),empty=at(68*scale,8),edge=at(32,96*scale-1);
    return Check(solid!=empty && edge!=solid && edge!=empty,"internal text edge keeps fractional coverage") &&
           Check(at(32,0)==solid && at(32,192*scale-1)==solid,"transparent padding darkened the LCD border") &&
           Check(at(68*scale,0)==empty && at(68*scale,192*scale-1)==empty,"transparent cutout filled at LCD border") &&
           Check(at(64*scale-1,0)==edge,"corner lost its horizontal coverage");
}

// Two aligned cutouts expose the backdrop on the same side of the edge.
// A differently coloured hidden page must not show through that fringe.
bool CoincidentBackgroundEdges(const Vulkan::Context& context)
{
    using namespace VulkanScanoutLayout;
    constexpr u32 scale=2, size=256, area=size*size*scale*scale;
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init())return false;
    auto& frame=batch.Frame();
    frame.End=6;
    Vulkan::Buffer artwork;
    if(!Vulkan::CreateHostBuffer(context,artwork,2*area*sizeof(u32),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    auto* pixels=static_cast<u32*>(artwork.Mapped);
    for(u32 page=0;page<2;++page)
    {
        // The two reconstructed pages have equal fractional alpha. Their
        // native masks match at x=8, diverge at 32 and face opposite ways at 64.
        std::fill_n(pixels+page*area,area,page ? 0x8000ff00u : 0x800000ffu);
        for(u32 y=0;y<2;++y)for(u32 x=0;x<size;++x)
        {
            const bool opaque=!page ? y==1 : x<24 ? y==1 : x<48 || y==0;
            const u16 value=opaque ? 0xffff : 0;
            std::memcpy(frame.MainBG+2*((page*size+y)*size+x),&value,sizeof(value));
        }
    }
    for(u32 y=0;y<frame.End;++y)
    {
        auto& e=frame.Rows[y].Engines[0];
        e.Layers=y==0 ? 4 : y==1 ? 8 : 12;
        e.Display=0x10005|(e.Layers<<8);
        e.Palette[0]=31<<10;
        e.StackOptions=12u<<FractionalBackgroundShift;
        e.Control[2]=y==3 ? 1 : 0;
        e.Control[3]=y==3 ? 0 : 1;
        if(y==4){e.Blend=0x0844;e.Factors=0x0808;}
        for(u32 page=0;page<2;++page)
            e.BG[2+page]={DirectBitmap,size|(size<<16),page*size*size*2,0,0,page*area,
                          0,128+(y==5 && page ? 32 : 0),256,0,0,256};
    }
    VulkanScanoutPass::CaptureTransfers transfers{};
    transfers.ScanoutBackground={artwork.Handle,0,artwork.Size};
    std::vector<u32> lcd;
    const bool ok=batch.Draw(transfers)&&batch.LCD(0,lcd);
    Vulkan::DestroyBuffer(context.GetDevice(),artwork);
    if(!ok)return false;
    const auto at=[&](u32 x,u32 y){return lcd[(y*size*scale+x)*scale]&0xffffffu;};
    return Check(at(8,0)!=at(8,1) && (at(8,0)&255u)!=0,"nonblack backdrop and distinct edge controls") &&
           Check(at(8,2)==at(8,0) && at(8,3)==at(8,1),"coincident bitmap edges expose hidden page") &&
           Check(at(32,2)!=at(32,0),"opaque lower layer disappeared") &&
           Check(at(64,2)!=at(64,0),"opposing edge mistaken for hidden page") &&
           Check(at(8,4)!=at(8,0),"active DS blend lost its second operand") &&
           Check(at(8,5)!=at(8,0),"offset edge mistaken for hidden page");
}

bool SpriteCoexistence(const Vulkan::Context& context,u32 scale,bool neuralOBJ)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=24;
    gpu.MapVRAM_AB(0,0x82);gpu.MapVRAM_AB(1,0x81);
    auto* oam=reinterpret_cast<u16*>(gpu.OAM);for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    for(u32 i=0;i<64;++i){oam[i*4]=u16(160+(i/32)*16);oam[i*4+1]=u16((i%32)*8);oam[i*4+2]=4;}
    for(u32 y=0;y<8;++y)for(u32 x=0;x<8;x+=2)
    {
        u8 value=0;for(u32 j=0;j<2;++j)if(y==0||y==7||x+j==0||x+j==7)value|=1u<<(j*4);
        gpu.WriteVRAM_AOBJ<u8>(4*32+y*4+x/2,value);
    }
    for(u32 y=0;y<256;++y)for(u32 x=0;x<256;++x)gpu.WriteVRAM_ABG<u16>((y*256+x)*2, u16(0x03E0|((x>=40&&x<214&&y>=60&&y<161)?0x8000:0)));
    TestScenes::RasterFixture raster(context);if(!raster.Init(scale)||!raster.Paint(std::vector<u32>(256*192*scale*scale,0x1F200000)))return false;
    gpu.WritePalette<u16>(0x202,31);
    std::vector<u32> reference;
    for(bool neuralBG:{false,true})
    {
        using Algorithm=RendererSettings::GLScaleAlgorithm;
        TestScenes::ScanoutBatch batch(context,scale);
        if(!batch.Init())return false;
        auto& frame=batch.Frame();
        std::memcpy(frame.MainOBJ,gpu.VRAM_A,128*1024);
        std::memcpy(frame.MainBG,gpu.VRAM_B,128*1024);
        VulkanOBJSources sprites(context,[]{return true;},scale,neuralOBJ?Algorithm::CuNNy4x32:Algorithm::Spline36);
        sprites.ObserveMemory(0,frame.MainOBJ,sizeof(frame.MainOBJ),NonStupidBitField<1024>(0,512),
            reinterpret_cast<const u16*>(gpu.Palette+512),nullptr);
        const auto source=sprites.Find(0,OBJSourceLayout::Decode(160,0,4,engine.DispCnt));
        if(!sprites.RequestReconstruction(source))return false;
        VulkanBitmapSources bg(context,[]{return true;},scale,false,neuralBG?Algorithm::CuNNy4x32:Algorithm::Spline36);
        bg.ObserveMemory(0,frame.MainBG,sizeof(frame.MainBG),NonStupidBitField<1024>(0,1024));
        const auto artwork=bg.RequestReconstruction(bg.Find(0,{256,256,8,0}),false);
        if(artwork==VulkanBitmapSources::NoSource)return false;
        for(u32 y=0;y<192;++y){
            ScanoutOBJPrefetch objects;objects.Latch(engine,oam,y);
            if(!Check(objects.Count==((y>=160&&y<168)||(y>=176&&y<184)?32u:0u),"sprite coexistence recipes admitted"))return false;
            auto& row=frame.Rows[y];row.RasterEnabled=1;
            auto& e=row.Engines[0];e.Layers=25;e.Display=engine.DispCnt|0x908;
            e.Control[0]=2;e.BG[0].Type=VulkanScanoutLayout::Raster3D;
            e.Control[3]=8193;e.Palette[128]=31<<16;
            e.BG[3]={VulkanScanoutLayout::DirectBitmap,256|(256<<16),0,0,0,artwork,0,s32(y*256),256,0,0,256};
            e.OBJBase=y*128;e.OBJCount=objects.Count;
            for(u32 i=0;i<objects.Count;++i){
                auto& o=frame.Objects[e.OBJBase+i];o=objects.Objects[i];o.Artwork=source;
            }
        }
        VulkanScanoutPass::CaptureTransfers t{};
        t.ScanoutBackground=bg.GetReconstructedInfo();t.ScanoutSource=sprites.GetReconstructedInfo();
        t.PrepareScanoutSource=[&](VkCommandBuffer cmd){sprites.RecordUploads(cmd);bg.RecordUploads(cmd);};
        std::vector<u32> output;
        if(!batch.Draw(t,raster.Raster.View)||!batch.LCD(0,output)||
            !Check((output[160*scale*256*scale]>>16&255)>200,"missing opaque sprite over background"))return false;
        if(!neuralBG){reference=output;continue;}
        for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x)
        {
            const u32 ny=y/scale;
            const bool row=(ny>=160&&ny<168)||(ny>=176&&ny<184);
            const bool owner=row&&((ny-160)%16==0||(ny-160)%16==7||(x/scale)%8==0||(x/scale)%8==7);
            if(owner&&output[y*256*scale+x]!=reference[y*256*scale+x])
            {std::fprintf(stderr,"Sprite coexist scale=%u neuralOBJ=%d xy=%u,%u reference=%08x actual=%08x\n",scale,neuralOBJ,x,y,reference[y*256*scale+x],output[y*256*scale+x]);return false;}
        }
    }
    std::printf("Neural BG and sampled OBJ coexistence scale=%u neuralOBJ=%d: sprite ownership/colors exact\n",scale,neuralOBJ);return true;
}

bool BudgetAndRevisions(const Vulkan::Context& context)
{
    constexpr u32 scale=4,pixels=512*512*scale*scale;
    VulkanBitmapSources cache(context,[]{return true;},scale);std::vector<u8> bytes(512*1024,0xFF);
    NonStupidBitField<1024> all(0,1024);cache.ObserveMemory(0,bytes.data(),bytes.size(),all);
    std::array<u32,4> bases{},products{};std::vector<u32> image;
    for(u32 i=0;i<4;++i)
    {
        cache.BeginLine(0);bases[i]=cache.Find(0,{512,512,9,i*128});products[i]=cache.RequestReconstruction(bases[i],false);
        if(!Check(products[i]!=VulkanBitmapSources::NoSource,"four enhanced BGs fit the bounded budget"))return false;
        cache.RecordRow(i,{bases[i]});cache.RetainReconstruction(i,bases[i],false);
        if(!ReadReconstructedArtwork(context,cache,products[i],pixels,image))return false;
    }
    cache.BeginLine(0);const u32 fifth=cache.Find(0,{512,512,9,1024});
    if(!Check(cache.RequestReconstruction(fifth,false)==VulkanBitmapSources::NoSource,"pinned enhanced products must not be overwritten"))return false;
    const u64 count=cache.GetReconstructionCount();std::vector<u32> retained;
    if(!ReadReconstructedArtwork(context,cache,products[3],pixels,retained)||!Check(retained==image&&cache.GetReconstructionCount()==count,"failed allocation changes an existing product"))return false;
    cache.ClearRows(0,4);cache.BeginLine(0);
    if(!Check(cache.RequestReconstruction(fifth,false)!=VulkanBitmapSources::NoSource,"retired products permit allocation"))return false;
    cache.Reset();if(!Check(cache.RequestReconstruction(fifth,false)==VulkanBitmapSources::NoSource,"reset rejects stale native handle"))return false;
    std::puts("Neural BG budget: four concurrent 4x maps, exhaustion, immutable output, retirement and reset passed");return true;
}
}
int RunVulkanBGReconstructionTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-reconstruction-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(!TextLCDBoundaryCoverage(context) || !CoincidentBackgroundEdges(context))return 1;
    if(!SourceCases(context,2)||!SourceCases(context,4)||!BudgetAndRevisions(context)||!TiledSources(context))return 1;
#ifdef OGLRENDERER_ENABLED
    if(!Scenes(context,2)||!Scenes(context,4))return 1;
#endif
    for(u32 scale:{2u,4u})for(bool neuralOBJ:{false,true})if(!SpriteCoexistence(context,scale,neuralOBJ))return 1;
    return 0;
}
