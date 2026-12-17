// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanBitmapSources.h"
#include "VulkanArtworkReadback.h"
#include "CachedArtworkReference.h"
#include "VulkanCoverageProbe.h"
#include "LayerCompositionRules.h"
#include "GPU_ColorOp.h"
#include "NDS.h"
#include <cmath>
#include <cstdio>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
bool VulkanFractionalLayersGLReference(const std::vector<u32>&,const std::vector<u32>&,
    const std::vector<float>&,std::vector<u32>&);
#endif
using namespace melonDS;
namespace {
struct MaterialRow {
    struct Transform {s32 X,Y,A,B,C,D;} Bitmaps[4];
    u32 Priorities,Blend,Factors;
};
bool Check(bool ok,const char* what){if(!ok)std::fprintf(stderr,"Backdrop scene: %s\n",what);return ok;}
u32 Complete(u32 first,u32 second,const MaterialRow& row){
    const u32 intent=LayerColorEffect(first>>24,second>>24,0,0,row.Blend,(row.Blend>>6)&3,
        row.Factors&31,(row.Factors>>8)&31,(row.Factors>>16)&31,true);
    return Apply2DColorEffect(first,second,intent&7,(intent>>8)&31,(intent>>16)&31)&0x003F3F3F;
}
bool Scenes(const Vulkan::Context& context,u32 scale,bool mask){
    constexpr u32 size=128,lines=8,backdrop=62u<<16;
    TestScenes::CoverageProbe probe(context);if(!probe.Init())return false;
    std::vector<u8> bytes(512*1024);
    for(u32 y=0;y<size;++y)for(u32 x=0;x<size;++x){
        const u16 color=(x+y)%3?0x83E0:0;std::memcpy(bytes.data()+2*(y*size+x),&color,2);

    }
    u64 partial=0,glPixels=0;u32 maximum=0;
    for(bool clamp:{false,true}){
        VulkanBitmapSources reference(context,[]{return true;},scale,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,mask);
        reference.ObserveMemory(0,bytes.data(),bytes.size(),NonStupidBitField<1024>(0,1024));
        const u32 native=reference.Find(0,{size,size,7,0});std::vector<u32> source;
        if(!ReadReconstructedArtwork(context,reference,reference.RequestReconstruction(native,clamp,backdrop),size*size*scale*scale,source))return false;
        for(u32 transform=0;transform<3;++transform)for(u32 effect=0;effect<4;++effect){
            MaterialRow scene{};
            scene.Priorities=(1u<<2)|(2u<<6);scene.Blend=effect==0?0:effect==1?0xA8:effect==2?0xE8:0x2842;
            scene.Factors=8|(5<<8)|(7<<16);
            auto& bg=scene.Bitmaps[BGArtworkSlot(3)];bg.X=transform==0?-96:transform==1?-3*256-192:61*256+64;
            bg.Y=transform==1?-96:32*256+64;bg.A=bg.D=transform==2?181:256;bg.B=transform==2?-64:0;bg.C=transform==2?64:0;
            const auto text=[&](u32 x){return effect==3&&x%11<6?0x0200003Eu:0u;};
            const auto flags=[&](u32 x){return 32u|2u|(x%31<20?8u:0u);};
            std::vector<u32> glColors,glState,vkSampled;std::vector<float> glCoverage;
            for(u32 y=0;y<lines*scale;++y)for(u32 x=0;x<256*scale;++x){
                double sx=(bg.X+bg.A*(x+.5)/scale+bg.B*(y+.5)/scale)/256.;
                double sy=(bg.Y+bg.C*(x+.5)/scale+bg.D*(y+.5)/scale)/256.;
                if(!clamp){sx-=std::floor(sx/size)*size;sy-=std::floor(sy/size)*size;}
                // Independent bilinear finite-domain mask at native resolution.
                const s32 bx=std::floor(sx-.5),by=std::floor(sy-.5);const double fx=sx-.5-bx,fy=sy-.5-by;
                const auto inside=[](s32 a,s32 b){return a>=0&&b>=0&&a<s32(size)&&b<s32(size)?1.:0.;};
                double coverage=(inside(bx,by)*(1-fx)+inside(bx+1,by)*fx)*(1-fy)+
                    (inside(bx,by+1)*(1-fx)+inside(bx+1,by+1)*fx)*fy;
                if((x/scale)%31>=20)coverage=0;
                const u32 art=coverage>0?TestScenes::CachedBackgroundRGB(source,size,size,scale,sx,sy,clamp,true)|0x08000000u:0;
                const u32 textColor=text(x/scale),back=backdrop|0x20000000u;
                const u32 first=textColor?textColor:art?art:back,second=textColor?(art?art:back):art?back:0;
                const double c=textColor||!art?1:coverage;
                const u32 completed=Complete(first,second,scene),under=Complete(second,textColor&&art?back:0,scene);
                partial+=coverage>0&&coverage<1;
                probe.Begin(scene,true);
                probe.Layer(first,second,c);
                probe.Layer(second,textColor&&art?back:0,1.0);
                u32 expected=0;
                for(u32 shift:{0u,8u,16u}){
                    const double a=(under>>shift)&63,b=(completed>>shift)&63;
                    expected|=u32(std::clamp(std::floor(a+(b-a)*c+.5),0.,63.))<<shift;
                }
                probe.Expected.push_back(expected);
#ifdef OGLRENDERER_ENABLED
                if((x&7u)==0){glColors.insert(glColors.end(),{0,textColor,0,art,0,backdrop});
                    glState.insert(glState.end(),{scene.Priorities,scene.Blend,scene.Factors,flags(x/scale)});
                    glCoverage.insert(glCoverage.end(),{1.f,1.f,1.f,float(coverage)});}
#endif
            }
            if(!probe.Compare(maximum,&vkSampled))return false;
#ifdef OGLRENDERER_ENABLED
            std::vector<u32> gl;if(!VulkanFractionalLayersGLReference(glColors,glState,glCoverage,gl))return false;
            for(u32 p=0;p<gl.size();++p)for(u32 shift:{0u,8u,16u})
                if(!Check(std::abs(s32((gl[p]>>shift)&63)-s32((vkSampled[p]>>shift)&63))<=1,"production GL completed scene differs"))return false;
            glPixels+=gl.size();
#endif
        }
    }
    std::printf("Backdrop scenes scale=%u mask=%u: 24 transformed/domain/window/effect cases, %llu partial samples, %llu GL pixels, max RGB6=%u\n",scale,mask,(unsigned long long)partial,(unsigned long long)glPixels,maximum);
    return Check(partial!=0,"finite-domain edges must exercise partial coverage");
}
}
int RunVulkanBackdropSceneTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-backdrop-scenes";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(bool mask:{false,true})if(!Scenes(context,scale,mask))return 1;
    return 0;
}
