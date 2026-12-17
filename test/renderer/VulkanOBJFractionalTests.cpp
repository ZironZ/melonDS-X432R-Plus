// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanCoverageProbe.h"
#include "LayerCompositionRules.h"
#include "GPU_ColorOp.h"
#include "NDS.h"
#include "VulkanOBJSources.h"
#include "VulkanArtworkReadback.h"
#include "WholeSceneScalePolicy.h"
#include "OBJSourceDecoder.h"
#include "NativeArtworkColor.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
using namespace melonDS;
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
bool ReconstructOBJModelWithGL(const std::vector<u32>&,u32,u32,u32,RendererSettings::GLScaleAlgorithm,std::vector<u32>&,bool);
bool VulkanOBJFractionalGL(const std::vector<u32>&,u32,u32,const s32*,const s32*,std::vector<float>&);
bool VulkanFractionalLayersGLReference(const std::vector<u32>&,const std::vector<u32>&,const std::vector<float>&,std::vector<u32>&);
#endif
namespace {
bool Check(bool ok,const char* message){if(!ok)std::fprintf(stderr,"Fractional OBJ: %s\n",message);return ok;}
double Weight(double x){x=std::abs(x);if(x<1)return ((13./11*x-453./209)*x-3./209)*x+1;
    if(x<2)return ((-6./11*x+612./209)*x-1038./209)*x+540./209;
    if(x<3)return ((1./11*x-159./209)*x+434./209)*x-384./209;return 0;}
double Coverage(const std::vector<u32>& mask,double x,double y){
    if(x<0||y<0||x>=8||y>=8)return 0;
    const s32 bx=std::floor(x-.5),by=std::floor(y-.5);double sum=0,weights=0,minimum=1,maximum=0;
    const auto fetch=[&](s32 a,s32 b){return a>=0&&b>=0&&a<8&&b<8&&mask[b*8+a]?1.:0.;};
    for(s32 j=-2;j<=3;++j)for(s32 i=-2;i<=3;++i){const double w=Weight(bx+i-(x-.5))*Weight(by+j-(y-.5));sum+=fetch(bx+i,by+j)*w;weights+=w;}
    for(s32 j=0;j<2;++j)for(s32 i=0;i<2;++i){double a=fetch(bx+i,by+j);minimum=std::min(minimum,a);maximum=std::max(maximum,a);}
    return std::clamp(sum/weights,minimum,maximum);
}
u32 Complete(u32 a,u32 b,const TestScenes::SceneRow& row,bool effects){
    const auto mask=[](u32 c){u32 f=c>>24;return f&128?16u:f&64?1u:f;};
    u32 f=a>>24,special=f&128?(f&64?3:2):f&64?1:0;
    u32 e=LayerColorEffect(mask(a),mask(b),special,f&31,row.Blend,(row.Blend>>6)&3,
        row.Factors&31,(row.Factors>>8)&31,(row.Factors>>16)&31,effects);
    return Apply2DColorEffect(a,b,e&7,(e>>8)&31,(e>>16)&31)&0x003F3F3F;
}
bool Scenes(const Vulkan::Context& context,u32 scale,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,bool supersample=false,RendererSettings::GLScaleAlgorithm rgbAlgorithm=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool premultipliedRGB=false,u32 firstMaterialTag=16u,bool strictOutputGrid=false){
    const u32 sourceScale=CachedArtworkSourceScale(scale),density=supersample?2:1,geometryScale=scale*density;
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    gpu.MapVRAM_AB(0,0x82);engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=24;
    std::vector<u32> masks[3];for(auto& m:masks)m.resize(64);
    if(supersample || strictOutputGrid)for(u32 i=1;i<16;++i)gpu.WritePalette<u16>(0x200+i*2,(i*7%32)|((i*13%32)<<5)|((i*19%32)<<10));
    for(u32 i=0;i<3;++i){gpu.WritePalette<u16>(0x202+i*2,31u<<(i*5));
        for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x){// Point-sampled xBRZ needs reconstructed diagonal edges on both
            // overlapping operands; a straight binary edge has no fractional texels.
            bool opaque=i==0?(neuralMask&&maskAlgorithm==RendererSettings::AffineAlphaReconstruction::XBRZ?x+y<8:x<4):i==1?(x+y)%5<3:true;
            masks[i][y*8+x]=opaque?0xFFFFFFFFu:0;
            u32 address=i*32+y*4+x/2;u8 old=gpu.ReadVRAM_AOBJ<u8>(address);
            gpu.WriteVRAM_AOBJ<u8>(address,old|(opaque?(i+1+((supersample || strictOutputGrid)?(x%3)*3:0))<<((x&1)*4):0));
        }
    }
    TestScenes::CoverageProbe probe(context);if(!probe.Init())return false;
    std::unique_ptr<VulkanOBJSources> reference;std::vector<u32> products[3];
    if(neuralMask){
        reference=std::make_unique<VulkanOBJSources>(context,[]{return true;},sourceScale,rgbAlgorithm,true,maskAlgorithm,false,premultipliedRGB);
        std::vector<u8> memory(256*1024);std::copy_n(gpu.VRAM_A,128*1024,memory.begin());
        NonStupidBitField<1024> dirty(0,1024);std::vector<u16> extended(4096);
        reference->ObserveMemory(0,memory.data(),memory.size(),dirty,reinterpret_cast<const u16*>(gpu.Palette+0x200),extended.data());
    }
    for(u32 i=0;i<3;++i){auto layout=OBJSourceLayout::Decode(0,0,i,engine.DispCnt);
        if(neuralMask){
            const u32 base=reference->Find(0,layout);if(base==VulkanOBJSources::NoSource||!reference->RequestReconstruction(base)||
                !ReadReconstructedArtwork(context,*reference,base*sourceScale*sourceScale,64*64*sourceScale*sourceScale,products[i]))return false;
#ifdef OGLRENDERER_ENABLED
            if(premultipliedRGB){
                std::vector<u8> bytes(256*1024);std::copy_n(gpu.VRAM_A,128*1024,bytes.data());
                std::vector<u32> decoded(64),native(64*64),gl;
                DecodeOBJSource(layout,bytes.data(),0x3FFFF,reinterpret_cast<const u16*>(gpu.Palette+0x200),nullptr,decoded.data(),8);
                for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x){const u32 c=EncodeNativeArtworkColor(decoded[y*8+x]);u32 rgba=c&0xFF000000u;
                    for(u32 shift:{0u,8u,16u}){const u32 value=(c>>shift)&255u;rgba|=((value&63u)*4u+(value>>6u))<<shift;}
                    native[y*64+x]=(rgba&0xFF00FF00u)|((rgba&255u)<<16u)|((rgba>>16u)&255u);}
                if(!ReconstructOBJModelWithGL(native,8,8,sourceScale,rgbAlgorithm,gl,true))return false;
                for(auto& color:gl)color=(color&0xFF00FF00u)|((color&255u)<<16u)|((color>>16u)&255u);
                // Completed-scene expectations consume independent GL cached
                // RGBA, including its fractional alpha, rather than Vulkan data.
                products[i]=std::move(gl);
            }
#endif
        }
    }
    constexpr u32 lines=16;u64 partial=0,multiple=0;u32 maximum=0;
    const s32 matrices[][4]{{128,0,0,128},{-128,0,0,128},{91,-91,91,91}};
    const s32 origins[][2]{{0,0},{2048,0},{1024,-432}};
    for(u32 transform=0;transform<3;++transform){
    const auto* matrix=matrices[transform];const auto* origin=origins[transform];
    const auto position=[&](u32 x,u32 y){
        // Evaluate the rational pixel center before dividing. At odd output
        // scales, two rounded divisions can put an exact source boundary on
        // the wrong side of the native ownership test.
        const auto coordinate=[&](s32 o,s32 a,s32 b){
            return double(o*s32(2*geometryScale)+a*s32(2*x+1)+b*s32(2*y+1))/(512*geometryScale);
        };
        return std::array<double,2>{coordinate(origin[0],matrix[0],matrix[1]),coordinate(origin[1],matrix[2],matrix[3])};};
    std::vector<double> coverage[3];
    for(u32 i=0;i<3;++i){
        coverage[i].resize(lines*lines*geometryScale*geometryScale);
        for(u32 y=0;y<lines*geometryScale;++y)for(u32 x=0;x<lines*geometryScale;++x)
            {const auto p=position(x,y);coverage[i][y*lines*geometryScale+x]=Coverage(masks[i],p[0],p[1]);}
#ifdef OGLRENDERER_ENABLED
        std::vector<float> gl;
        if(!VulkanOBJFractionalGL(masks[i],geometryScale,lines,matrix,origin,gl))return false;
        for(u32 p=0;p<gl.size();++p)if(!Check(std::abs(gl[p]-coverage[i][p])<0.00001,"production GL/source coverage differs"))return false;
#endif
        if(neuralMask)for(u32 y=0;y<lines*geometryScale;++y)for(u32 x=0;x<lines*geometryScale;++x){
            const auto p=position(x,y);const double sx=p[0],sy=p[1],px=sx*sourceScale-.5,py=sy*sourceScale-.5;
            if(sx<0||sy<0||sx>=8||sy>=8){coverage[i][y*lines*geometryScale+x]=0;continue;}
            const s32 bx=std::floor(px),by=std::floor(py);const double fx=px-bx,fy=py-by;
            const auto alpha=[&](s32 a,s32 b){return a<0||b<0||a>=s32(8*sourceScale)||b>=s32(8*sourceScale)?0.:double(products[i][b*64*sourceScale+a]>>24)/255.;};
            double a=!UseLinearCachedArtworkAlpha(maskAlgorithm)?
                alpha(std::floor(sx*sourceScale),std::floor(sy*sourceScale)):
                (alpha(bx,by)*(1-fx)+alpha(bx+1,by)*fx)*(1-fy)+(alpha(bx,by+1)*(1-fx)+alpha(bx+1,by+1)*fx)*fy;
            const s32 nx=std::floor(sx-.5),ny=std::floor(sy-.5);double minimum=1,maximum=0;
            for(s32 j=0;j<2;++j)for(s32 k=0;k<2;++k){const s32 tx=nx+k,ty=ny+j;
                double n=tx>=0&&ty>=0&&tx<8&&ty<8&&masks[i][ty*8+tx]?1.:0.;minimum=std::min(minimum,n);maximum=std::max(maximum,n);}
            coverage[i][y*lines*geometryScale+x]=std::clamp(a,minimum,maximum);
        }
    }
    const u32 states=premultipliedRGB?15u:12u;
    for(u32 state=0;state<states;++state){
        const bool twoPartial=premultipliedRGB||(state&1), effects=state%3!=2;
        TestScenes::SceneRow row{};row.Priorities=(state%3)<<6;row.Factors=8|(5<<8)|(7<<16);
        row.Blend=state<3?0:state<6?(16|0x80):state<9?(16|0xC0):(8|0x40|(16<<8));
        if(state>=12)row.Blend=16u|0x40u|(8u<<8);
        std::vector<u32> glColors,glState,expectedScenes;
        for(u32 y=0;y<lines*scale;++y)for(u32 x=0;x<lines*scale;++x){
            for(u32 dy=0;dy<density;++dy)for(u32 dx=0;dx<density;++dx){
            const u32 p=(y*density+dy)*lines*geometryScale+x*density+dx;
            probe.Begin(row,effects);
            double accum[3]{},remaining=1;u32 fractional=0;
            const auto pos=position(x*density+dx,y*density+dy);const bool inside=pos[0]>=0&&pos[1]>=0&&pos[0]<8&&pos[1]<8;
            for(u32 i=0;i<4;++i){
                u32 obj=0;double c=1;
                if(i<3){if(!inside)continue;
                    const bool present=premultipliedRGB||i==0||i==1&&twoPartial?coverage[i][p]>0:masks[i][u32(pos[1])*8+u32(pos[0])]!=0;
                    if(!present)continue;
                    u32 rgb=62u<<(i*8);
                    if(neuralMask){
                        const bool linearRGB = (supersample || (strictOutputGrid && (premultipliedRGB||i==0||(i==1&&twoPartial)))) &&
                            rgbAlgorithm != RendererSettings::GLScaleAlgorithm::XBRZ;
                        if(!linearRGB)rgb=(products[i][u32(pos[1]*sourceScale)*64*sourceScale+u32(pos[0]*sourceScale)]>>2)&0x003F3F3Fu;
                        else{
                            const double px=pos[0]*sourceScale-.5,py=pos[1]*sourceScale-.5;
                            const s32 bx=std::floor(px),by=std::floor(py);const double fx=px-bx,fy=py-by;
                            // GL clamps RGB taps to this 8x8 artwork inside the 64-wide atlas slot.
                            const auto tap=[&](s32 tx,s32 ty,u32 shift){
                                tx=std::clamp(tx,0,s32(8*sourceScale-1));ty=std::clamp(ty,0,s32(8*sourceScale-1));
                                return double((products[i][ty*64*sourceScale+tx]>>shift)&255);
                            };
                            rgb=0;for(u32 shift:{0u,8u,16u}){
                                const double color=(tap(bx,by,shift)*(1-fx)+tap(bx+1,by,shift)*fx)*(1-fy)+
                                    (tap(bx,by+1,shift)*(1-fx)+tap(bx+1,by+1,shift)*fx)*fy;
                                rgb|=(u32(std::floor(color+.5))>>2)<<shift;
                            }
                        }
                    }
                    obj=((i==0?firstMaterialTag:16u)<<24u)|rgb;c=premultipliedRGB||i==0||i==1&&twoPartial?coverage[i][p]:1;
                }
                std::vector<std::pair<u32,u32>> candidates{{(state%3)*5+4,0x08091F0B},{26,0x20110503}};
                if(obj)candidates.emplace_back(i*5,obj);
                std::sort(candidates.begin(),candidates.end());
                if(candidates[0].second!=obj)c=1;
                const u32 completed=Complete(candidates[0].second,candidates[1].second,row,effects);
                expectedScenes.push_back(completed);
                probe.Layer(candidates[0].second,candidates[1].second,c);
#ifdef OGLRENDERER_ENABLED
                glColors.insert(glColors.end(),{0,0,0,0x08091F0B,obj,0x00110503});
                glState.insert(glState.end(),{row.Priorities,row.Blend,row.Factors,24u|(effects?32u:0u)|(i<3?i<<8:0)});
#endif
                if(c>0&&c<1){++partial;++fractional;}
                for(u32 channel=0;channel<3;++channel)accum[channel]+=remaining*c*((completed>>(channel*8))&63);
                remaining*=1-c;if(remaining<=0)break;
            }
            multiple+=fractional>1;
            u32 expected=0;
            for(u32 channel=0;channel<3;++channel)
                expected|=u32(std::clamp(std::floor(accum[channel]+.5),0.,63.))<<(8*channel);
            probe.Expected.push_back(expected);
            }
        }
        if(!probe.Compare(maximum))return false;
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> gl;std::vector<float> opaque(expectedScenes.size()*4,1);
        if(!VulkanFractionalLayersGLReference(glColors,glState,opaque,gl)||!Check(gl==expectedScenes,"production GL semantic scenes differ"))return false;
#endif
    }
    }
    std::printf("Fractional OBJ %ux neuralMask=%d: %u ordered/effect/flip/rotation scenes; %llu partial, %llu multiple-edge samples, max RGB6=%u\n",scale,neuralMask,3*(premultipliedRGB?15u:12u),(unsigned long long)partial,(unsigned long long)multiple,maximum);
    return Check(partial&&multiple,"fixtures must exercise multiple fractional winners");
}
}
int RunVulkanOBJFractionalTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-obj-fractional";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    return Scenes(context,2,true,RendererSettings::AffineAlphaReconstruction::Bilinear,false,
                  RendererSettings::GLScaleAlgorithm::Spline36,false,16u,true) &&
        Scenes(context,2)&&Scenes(context,4)&&Scenes(context,2,true)&&Scenes(context,4,true)&&
        Scenes(context,2,true,RendererSettings::AffineAlphaReconstruction::Spline36)&&Scenes(context,4,true,RendererSettings::AffineAlphaReconstruction::Spline36)?0:1;
}
int RunVulkanMaterialOBJCompositionTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-material-obj";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(u32 tag:{0x80u,0xC9u})
        if(!Scenes(context,scale,true,RendererSettings::AffineAlphaReconstruction::Bilinear,
            true,RendererSettings::GLScaleAlgorithm::Spline36,false,tag))return 1;
    return 0;
}

int RunVulkanXBRZOBJMaskFractionalTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-xbrz-obj-mask-fractional";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    return Scenes(context,2,false,RendererSettings::AffineAlphaReconstruction::XBRZ)&&Scenes(context,2,true,RendererSettings::AffineAlphaReconstruction::XBRZ)&&
        Scenes(context,4,true,RendererSettings::AffineAlphaReconstruction::XBRZ)?0:1;
}

int RunVulkanCachedOBJScaleTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-cached-obj-scale";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{3u,5u,6u,10u})if(!Scenes(context,scale,true))return 1;
    return 0;
}

int RunVulkanOBJSuperSamplingTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-obj-supersampling";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!Scenes(context,scale,true,RendererSettings::AffineAlphaReconstruction::Bilinear,true))return 1;
    return Scenes(context,2,true,RendererSettings::AffineAlphaReconstruction::XBRZ,true,RendererSettings::GLScaleAlgorithm::XBRZ)&&
        Scenes(context,4,true,RendererSettings::AffineAlphaReconstruction::Spline36,true,RendererSettings::GLScaleAlgorithm::Spline36)?0:1;
}

int RunVulkanPremultipliedOBJFractionalTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-premultiplied-obj-fractional";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    return Scenes(context,2,true,RendererSettings::AffineAlphaReconstruction::NNEDI3,false,RendererSettings::GLScaleAlgorithm::NNEDI3,true)&&
        Scenes(context,4,true,RendererSettings::AffineAlphaReconstruction::NNEDI3,true,RendererSettings::GLScaleAlgorithm::NNEDI3,true)?0:1;
}
