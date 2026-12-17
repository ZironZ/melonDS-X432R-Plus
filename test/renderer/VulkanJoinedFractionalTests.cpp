// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanOBJSources.h"
#include "VulkanArtworkReadback.h"
#include "VulkanScanoutBatch.h"
#include "NDS.h"
#include <cmath>
#include <cstdio>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
bool ReconstructArtworkCoverageWithGL(const std::vector<melonDS::u32>&,melonDS::u32,melonDS::u32,melonDS::u32,melonDS::RendererSettings::AffineAlphaReconstruction,std::vector<melonDS::u32>&);
#endif
using namespace melonDS;
namespace {
bool Check(bool ok,const char* what){if(!ok)std::fprintf(stderr,"Joined fractional OBJ: %s\n",what);return ok;}
bool Case(const Vulkan::Context& context,u32 scale,u32 ox,u32 oy,u32 extent=16){
    const u32 canvas=extent>64?128:64,stride=extent/8*32;
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    gpu.MapVRAM_AB(0,0x82);engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=16;
    gpu.WritePalette<u16>(0x202,31);OBJSourceLayout layout{0,extent,extent,0,stride,0,false,true};
    std::vector<u8> bytes(256*1024);std::vector<u32> native(canvas*canvas);
    for(u32 y=0;y<extent;++y)for(u32 x=0;x<extent;++x){
        const bool present=(x>=ox&&x<ox+8&&y>=oy&&y<oy+8)?(x+y)%4<2:true;
        const u32 address=OBJSourceAddress(0,0,stride,x,y);bytes[address]|=u8(present?1u<<((x&1)*4):0);
        if(present)native[y*canvas+x]=0xFFFFFFFFu;
    }
    for(u32 i=0;i<extent*extent/2;++i)gpu.WriteVRAM_AOBJ<u8>(i,bytes[i]);
    std::array<u16,256> palette{};palette[1]=31;VulkanOBJSources reference(context,[]{return true;},scale,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true);
    reference.ObserveMemory(0,bytes.data(),bytes.size(),NonStupidBitField<1024>(0,512),palette.data(),nullptr);
    const u32 source=reference.Find(0,layout);std::vector<u32> product;
    if(!reference.RequestReconstruction(source)||!ReadReconstructedArtwork(context,reference,source*scale*scale,canvas*canvas*scale*scale,product))return false;
#ifdef OGLRENDERER_ENABLED
    std::vector<u32> gl;if(!ReconstructArtworkCoverageWithGL(native,canvas,canvas,scale,RendererSettings::AffineAlphaReconstruction::NNEDI3,gl))return false;
    for(u32 p=0;p<product.size();++p)if(!Check((product[p]>>24)==(gl[p]>>24),"cached mask differs from production GL NNEDI3"))return false;
#endif
    constexpr u32 lines=16,backdrop=62u<<16;
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init())return false;
    auto& frame=batch.Frame();
    frame.End=lines;frame.ArtworkMask=1;
    std::copy(bytes.begin(),bytes.end(),frame.MainOBJ);
    for(u32 y=0;y<lines;++y){
        auto& row=frame.Rows[y];row.CaptureWidth=256;
        auto& e=row.Engines[0];e.Layers=16;e.Display=engine.DispCnt;
        e.Palette[0]=31<<10;e.Palette[128]=31<<16;
        e.StackOptions=VulkanScanoutLayout::AffineArtworkCoverage;
        e.OBJBase=y;e.OBJCount=1;
        frame.Objects[y]={0,16,0,s32(y*128),128,0,0,128,8|(8<<16),
            OBJSourceAddress(0,0,stride,ox,oy),stride,0,0,0x10000020u,source,
            ox|(oy<<8)|(extent<<16)|(extent<<24)};
    }
    VulkanScanoutPass::CaptureTransfers t{};
    t.ScanoutSource=reference.GetReconstructedInfo();
    std::vector<u32> display,recaptured;
    if(!batch.Draw(t)||!batch.LCD(0,display)||!batch.Capture(lines,recaptured))return false;
    u32 partial=0,maximum=0;
    for(u32 y=0;y<lines*scale;++y)for(u32 x=0;x<16*scale;++x){
        const double sx=(x+.5)/(2*scale),sy=(y+.5)/(2*scale),px=(sx+ox)*scale-.5,py=(sy+oy)*scale-.5;
        const s32 bx=std::floor(px),by=std::floor(py);const double fx=px-bx,fy=py-by;
        const auto alpha=[&](s32 a,s32 b){
            return a<0||b<0||a>=s32(extent*scale)||b>=s32(extent*scale)?0.:double(product[b*canvas*scale+a]>>24)/255.;};
        double c=(alpha(bx,by)*(1-fx)+alpha(bx+1,by)*fx)*(1-fy)+(alpha(bx,by+1)*(1-fx)+alpha(bx+1,by+1)*fx)*fy;
        const s32 nx=std::floor(sx-.5)+ox,ny=std::floor(sy-.5)+oy;double lo=1,hi=0;
        for(s32 j=0;j<2;++j)for(s32 i=0;i<2;++i){s32 a=nx+i,b=ny+j;double n=a>=0&&b>=0&&a<s32(extent)&&b<s32(extent)&&native[b*canvas+a]?1.:0.;lo=std::min(lo,n);hi=std::max(hi,n);}
        c=std::clamp(c,lo,hi);partial+=c>0&&c<1;
        const u32 color=(product[u32((sy+oy)*scale)*canvas*scale+u32((sx+ox)*scale)]>>2)&0x003F3F3F;
        const u32 captured=recaptured[y*256*scale+x]&0x003f3f3fu;
        if(!Check(c>0 ? (captured&63u)>0 && (captured&0x3f0000u)==0 : captured==backdrop,
            "joined capture must use the winning operand before LCD coverage"))return false;
        const u32 d=display[y*256*scale+x],actual=((d>>18)&63)|((d>>2)&0x3F00)|((d<<14)&0x3F0000);
        for(u32 shift:{0u,8u,16u}){const double a=(backdrop>>shift)&63,b=(color>>shift)&63;
            const u32 expected=u32(std::clamp(std::floor(a+(b-a)*c+.5),0.,63.)),error=std::abs(s32(expected)-s32((actual>>shift)&63));maximum=std::max(maximum,error);
            if(error>1){std::fprintf(stderr,"scale=%u extent=%u origin=%u,%u xy=%u,%u coverage=%.6f expected=%u actual=%u\n",scale,extent,ox,oy,x,y,c,expected,(actual>>shift)&63);return Check(false,"joined alpha address differs beyond existing RGB6 bound");}
        }
    }
    std::printf("Joined fractional scale=%u extent=%u origin=%u,%u: %u partial samples, max RGB6=%u; re-capture exact\n",scale,extent,ox,oy,partial,maximum);
    return Check(partial!=0,"joined member must exercise partial mask samples");
}
}
int RunVulkanJoinedFractionalTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-joined-fractional";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(auto origin:{std::array<u32,2>{8,0},std::array<u32,2>{0,8},std::array<u32,2>{8,8}})
        if(!Case(context,scale,origin[0],origin[1]))return 1;
    for(u32 scale:{2u,4u})for(auto origin:{std::array<u32,2>{120,0},std::array<u32,2>{0,120},std::array<u32,2>{120,120}})
        if(!Case(context,scale,origin[0],origin[1],128))return 1;
    return 0;
}
