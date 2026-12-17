// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanBitmapSources.h"
#include "VulkanArtworkReadback.h"
#include "CachedArtworkReference.h"
#include "WholeSceneScalePolicy.h"
#include "VulkanCoverageProbe.h"
#include "LayerCompositionRules.h"
#include "NativeArtworkColor.h"
#include "GPU_ColorOp.h"
#include "NDS.h"
#include <cmath>
#include <cstdio>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#endif
using namespace melonDS;
#ifdef OGLRENDERER_ENABLED
bool VulkanFractionalLayersGLReference(const std::vector<u32>& colors,const std::vector<u32>& state,
    const std::vector<float>& coverage,std::vector<u32>& actual);
#endif
namespace {
struct MaterialRow {
    struct Transform {s32 X,Y,A,B,C,D;} Bitmaps[4];
    u32 Priorities,Blend,Factors;
};
bool Check(bool ok,const char* what){if(!ok)std::fprintf(stderr,"Fractional BG: %s\n",what);return ok;}
u32 Mask(u32 color){const u32 f=color>>24;return f&128?16:f&64?1:f;}
u32 Special(u32 color){const u32 f=color>>24;return f&128?(f&64?3:2):f&64?1:0;}
u32 Complete(u32 first,u32 second,const MaterialRow& row,bool effects){
    const u32 f=row.Factors;
    const u32 intent=LayerColorEffect(Mask(first),Mask(second),Special(first),(first>>24)&31,row.Blend,(row.Blend>>6)&3,f&31,(f>>8)&31,(f>>16)&31,effects);
    return Apply2DColorEffect(first,second,intent&7,(intent>>8)&31,(intent>>16)&31)&0x003F3F3F;
}
u32 Mix(u32 underlay,u32 color,double coverage){
    u32 result=0;for(u32 shift:{0u,8u,16u}){
        const double a=(underlay>>shift)&63,b=(color>>shift)&63;
        result|=u32(std::clamp(std::floor(a+(b-a)*coverage+0.5),0.0,63.0))<<shift;
    }return result;
}
u32 Wrap(s32 value,u32 extent){return (value%s32(extent)+extent)%extent;}
double Coverage(const std::vector<u32>& source,const std::vector<u32>& native,u32 scale,double sx,double sy,bool clamp,bool linear=true){
    constexpr u32 width=128,height=128;const u32 ew=width*scale,eh=height*scale;
    double x=sx,y=sy;if(!clamp){x-=std::floor(x/width)*width;y-=std::floor(y/height)*height;}
    const double px=x*scale-0.5,py=y*scale-0.5;const s32 bx=std::floor(px),by=std::floor(py);
    const double fx=px-bx,fy=py-by;
    const auto alpha=[&](s32 tx,s32 ty){
        if(clamp&&(tx<0||ty<0||tx>=s32(ew)||ty>=s32(eh)))return 0.0;
        // The production row requests no wrapping between reconstruction taps;
        // scrolling still repeats the map's sample center before resolving taps.
        tx=std::clamp(tx,0,s32(ew)-1);ty=std::clamp(ty,0,s32(eh)-1);
        return double(source[ty*ew+tx]>>24)/255.0;
    };
    const double a=alpha(bx,by)*(1-fx)+alpha(bx+1,by)*fx,b=alpha(bx,by+1)*(1-fx)+alpha(bx+1,by+1)*fx;
    double coverage=linear?a*(1-fy)+b*fy:alpha(std::floor(x*scale),std::floor(y*scale));
    double minimum=1,maximum=0;
    const s32 nx=std::floor(x-0.5),ny=std::floor(y-0.5);
    for(s32 j=0;j<2;++j)for(s32 i=0;i<2;++i){
        const s32 tx=nx+i,ty=ny+j;double opacity=0;
        if(tx>=0&&ty>=0&&tx<s32(width)&&ty<s32(height))opacity=bool(native[ty*width+tx]>>24);
        minimum=std::min(minimum,opacity);maximum=std::max(maximum,opacity);
    }
    return std::clamp(coverage,minimum,maximum);
}
bool Scenes(const Vulkan::Context& context,u32 scale,bool neuralMask,RendererSettings::GLScaleAlgorithm model=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool colored=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3){
    const u32 sourceScale=CachedArtworkSourceScale(scale);
    TestScenes::CoverageProbe probe(context);if(!probe.Init())return false;
    constexpr u32 width=128,height=128,lines=8;std::vector<u8> bytes(512*1024);
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
        bool opaque=(x+y*3)%7<4;if(y>=32&&y<64&&x>=32&&x<96)opaque=x<64;
        const u16 rgb=colored?u16(((x*3+y*5)&31)|(((x*7+y*11)&31)<<5)|(((x*13+y*3)&31)<<10)):0x7FFF;
        const u16 color=rgb|(opaque?0x8000:0);std::memcpy(bytes.data()+2*(y*width+x),&color,2);
    }
    NonStupidBitField<1024> all(0,1024);VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),all);BitmapArtworkSnapshot native;
    if(!native.Decode({width,height,7,0},memory))return false;
    u64 partial=0,completedUnderlays=0,overlapping=0,rgbDiscriminators=0;u32 maximum=0;
    for(bool clamp:{false,true}){
        // Match the compositor's immutable source words exactly. Independent
        // GL RGB/mask oracles qualify their generation in the source tests;
        // this test isolates sampling, ordering and completed color effects.
        auto reference=std::make_unique<VulkanBitmapSources>(context,[]{return true;},sourceScale,true,model,neuralMask,maskAlgorithm);
        reference->ObserveMemory(0,bytes.data(),bytes.size(),all);const u32 rb=reference->Find(0,{width,height,7,0});
        std::vector<u32> source;if(!ReadReconstructedArtwork(context,*reference,reference->RequestReconstruction(rb,clamp),width*height*sourceScale*sourceScale,source))return false;
        for(u32 transform=0;transform<3;++transform)for(u32 state=0;state<7;++state){
            MaterialRow scene{};
            scene.Priorities=3u|(1u<<6)|(2u<<2);

            scene.Blend=state==1?0x148u:state==2?0x88u:state>=3?0x3F00u:0;scene.Factors=8|(8<<8)|(7<<16);
            auto& bg=scene.Bitmaps[1];
            bg.X=transform==0?-96:transform==1?-3*256-192:61*256+64;bg.Y=32*256+64;
            bg.A=transform==2?181:256;bg.B=transform==2?-64:0;bg.C=transform==2?64:0;bg.D=transform==2?181:256;
            scene.Bitmaps[3]=bg;scene.Bitmaps[3].X-=17*256;
            const u32 backdrop=0x20u,bg0=((state==3||state==6)?0x47000000u:0x01000000u)|0x00200000u,obj=state==4?0x80003F00u:0u;
            const bool effects=state!=4;
            for(u32 y=0;y<lines*scale;++y)for(u32 x=0;x<256*scale;++x){
                const double px=(x+.5)/scale,py=(y+.5)/scale;
                struct Operand{u32 Color,Key;double Coverage;};
                std::vector<Operand> operands{{backdrop|0x20000000u,26,1},{bg0,LayerOrderKey(0,3),1}};
                if(state==4)operands.push_back({obj,LayerOrderKey(4,2),1});
                double firstBG=0,secondBG=0;
                for(u32 layer:{3u,1u}){
                    if(layer==1&&state!=5)continue;
                    if(layer==3&&(x/scale)%31>=20)continue;
                    const auto& r=scene.Bitmaps[BGArtworkSlot(layer)];
                    const double sx=(r.X+r.A*px+r.B*py)/256.,sy=(r.Y+r.C*px+r.D*py)/256.;
                    double coverage=Coverage(source,native.GetPixels(),sourceScale,sx,sy,clamp,!neuralMask||maskAlgorithm!=RendererSettings::AffineAlphaReconstruction::XBRZ);
                    const s32 nx=std::floor(sx),ny=std::floor(sy);
                    if(state==1)coverage=(!clamp||(nx>=0&&ny>=0&&nx<s32(width)&&ny<s32(height)))&&bool(native.GetPixels()[Wrap(ny,height)*width+Wrap(nx,width)]>>24)?1:0;
                    if(layer==3)firstBG=coverage;else secondBG=coverage;
                    const u32 point=TestScenes::CachedBackgroundRGB(source,width,height,sourceScale,sx,sy,clamp,false),linear=TestScenes::CachedBackgroundRGB(source,width,height,sourceScale,sx,sy,clamp,true);
                    if(colored&&coverage>0){bool discriminator=false;
                        for(u32 shift:{0u,8u,16u})discriminator|=std::abs(s32((point>>shift)&63)-s32((linear>>shift)&63))>2;
                        rgbDiscriminators+=discriminator;
                    }
                    const u32 rgb=model==RendererSettings::GLScaleAlgorithm::XBRZ?point:linear;
                    if(coverage>0)operands.push_back({rgb|(1u<<(24+layer)),LayerOrderKey(layer,layer==3?1:2),coverage});
                }
                if(firstBG>0&&firstBG<1&&secondBG>0&&secondBG<1)++overlapping;
                std::sort(operands.begin(),operands.end(),[](const auto& a,const auto& b){return a.Key<b.Key;});
                const u32 first=operands[0].Color,second=operands.size()>1?operands[1].Color:0,third=operands.size()>2?operands[2].Color:0;
                const double coverage=operands[0].Coverage;
                const u32 underlay=Complete(second,third,scene,effects),completed=Complete(first,second,scene,effects);
                const u32 expected=Mix(underlay,completed,coverage);
                if(coverage>0&&coverage<1){++partial;if(Mix(second&0x003F3F3F,completed,coverage)!=expected)++completedUnderlays;}
                probe.Begin(scene,effects);
                probe.Layer(first,second,coverage);
                probe.Layer(second,third,1.0);
                probe.Expected.push_back(expected);
            }
            if(!probe.Compare(maximum))return false;
        }
    }
    std::printf("Fractional BG %ux neuralMask=%d: 42 affine/wrap/window/effect/3D material cases, %llu partial samples, %llu completed-underlay discriminators, %llu overlapping partial BG samples, max RGB6=%u\n",scale,neuralMask,static_cast<unsigned long long>(partial),static_cast<unsigned long long>(completedUnderlays),static_cast<unsigned long long>(overlapping),maximum);
    if(colored){std::printf("Cached BG RGB %s %ux: %llu point/linear discriminators\n",VulkanNativeReconstruction::Name(model),scale,(unsigned long long)rgbDiscriminators);
        if(!Check(rgbDiscriminators>0,"colored fixture must distinguish RGB placement beyond the rounding allowance"))return false;}
    return Check(partial&&completedUnderlays&&overlapping,"fixtures must distinguish partial coverage and completed underlays");
}

bool ResolvedBlendScenes(const Vulkan::Context& context,u32 scale,bool neuralMask){
    TestScenes::CoverageProbe probe(context);if(!probe.Init())return false;
    constexpr u32 width=128,height=128,lines=8;std::vector<u8> bytes(512*1024);
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
        const bool opaque=(x+y*3)%7<4;const u16 color=u16(0x7FFF|(opaque?0x8000:0));
        std::memcpy(bytes.data()+2*(y*width+x),&color,2);
    }
    NonStupidBitField<1024> all(0,1024);VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),all);BitmapArtworkSnapshot native;
    if(!native.Decode({width,height,7,0},memory))return false;
    u64 partial=0,lateBlend=0,glPixels=0;u32 maximum=0;
    for(bool clamp:{false,true}){
        auto reference=std::make_unique<VulkanBitmapSources>(context,[]{return true;},scale,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,neuralMask);
        reference->ObserveMemory(0,bytes.data(),bytes.size(),all);const u32 rb=reference->Find(0,{width,height,7,0});
        std::vector<u32> source;if(!ReadReconstructedArtwork(context,*reference,reference->RequestReconstruction(rb,clamp),width*height*scale*scale,source))return false;
        for(u32 transform=0;transform<3;++transform)for(u32 state=0;state<8;++state){
            MaterialRow scene{};
            scene.Priorities=(1u<<2)|(2u<<6);
            scene.Blend=0x42u|((state==0?8u:state==1?32u:40u)<<8);
            if(state==4)scene.Blend|=8; // affine target 1 is outside the bounded text equation
            if(state==5)scene.Blend|=16u<<8; // OBJ is not an admitted target 2
            scene.Factors=8|(5<<8); // not complementary: early coverage gives a different answer
            const bool proof=HasResolvedTextBGAlphaBlend(10u,2u,8u,scene.Blend&63u,(scene.Blend>>8)&63u,1u,state==6);
            if(!Check(proof==(state<4||state==7),"resolved blend proof positive/negative fixture"))return false;

            auto& bg=scene.Bitmaps[BGArtworkSlot(1)];
            bg.X=transform==0?-96:transform==1?-3*256-192:61*256+64;bg.Y=32*256+64;
            bg.A=transform==2?181:256;bg.B=transform==2?-64:0;bg.C=transform==2?64:0;bg.D=transform==2?181:256;
            const u32 backdrop=0x00110B05u;const bool effects=state!=3;
            const auto bg3=[](u32 x){return x%11<6?0x08053A12u:0u;};
            const u32 objPriority=state==7?3u:0u;
            const auto obj=[&](u32 x){return (state==6||state==7)&&x%17<7?(state==6?0x80203F01u:0x10203F01u):0u;};
            const auto window=[&](u32 x){return (effects?32u:0u)|8u|((x%31<20)?2u:0u)|((state==6||state==7)?16u|(objPriority<<8):0u);};
            std::vector<u32> glColors,glState,vkSampled;std::vector<float> glCoverage;
            for(u32 y=0;y<lines*scale;++y)for(u32 x=0;x<256*scale;++x){
                const double px=(x+.5)/scale,py=(y+.5)/scale,sx=(bg.X+bg.A*px+bg.B*py)/256.,sy=(bg.Y+bg.C*px+bg.D*py)/256.;
                double coverage=Coverage(source,native.GetPixels(),scale,sx,sy,clamp);
                if(!proof){const s32 nx=std::floor(sx),ny=std::floor(sy);coverage=(!clamp||(nx>=0&&ny>=0&&nx<s32(width)&&ny<s32(height)))&&bool(native.GetPixels()[Wrap(ny,height)*width+Wrap(nx,width)]>>24)?1:0;}
                if((x/scale)%31>=20)coverage=0;
                const u32 text=coverage>0?TestScenes::CachedBackgroundRGB(source,width,height,scale,sx,sy,clamp,true)|0x02000000u:0;
                struct Operand{u32 Color,Key;double Coverage;};std::vector<Operand> operands{{backdrop|0x20000000u,26,1}};
                if(text)operands.push_back({text,LayerOrderKey(1,1),coverage});
                if(bg3(x/scale))operands.push_back({bg3(x/scale),LayerOrderKey(3,2),1});
                if(obj(x/scale))operands.push_back({obj(x/scale),LayerOrderKey(4,objPriority),1});
                std::sort(operands.begin(),operands.end(),[](const auto& a,const auto& b){return a.Key<b.Key;});
                const u32 first=operands[0].Color,second=operands.size()>1?operands[1].Color:0,third=operands.size()>2?operands[2].Color:0;
                const double c=operands[0].Coverage;const u32 completed=Complete(first,second,scene,effects),underlay=Complete(second,third,scene,effects),expected=Mix(underlay,completed,c);
                if(c>0&&c<1){++partial;const u32 early=(first&0xFF000000u)|Mix(second&0x003F3F3Fu,first&0x003F3F3Fu,c);lateBlend+=Complete(early,second,scene,effects)!=expected;}
                probe.Begin(scene,effects);
                probe.Layer(first,second,c);
                probe.Layer(second,third,1.0);
                probe.Expected.push_back(expected);
#ifdef OGLRENDERER_ENABLED
                if((x&7u)==0){glColors.insert(glColors.end(),{0,text,0,bg3(x/scale),obj(x/scale),backdrop});
                    glState.insert(glState.end(),{scene.Priorities,scene.Blend,scene.Factors,window(x/scale)});
                    glCoverage.insert(glCoverage.end(),{1.f,float(coverage),1.f,1.f});}
#endif
            }
            if(!probe.Compare(maximum,&vkSampled))return false;
#ifdef OGLRENDERER_ENABLED
            std::vector<u32> gl;if(!VulkanFractionalLayersGLReference(glColors,glState,glCoverage,gl))return false;
            for(u32 p=0;p<gl.size();++p)for(u32 shift:{0u,8u,16u})if(!Check(std::abs(s32((gl[p]>>shift)&63)-s32((vkSampled[p]>>shift)&63))<=1,"production GL completed coverage differs beyond existing interpolation bound"))return false;
            glPixels+=gl.size();
#endif
        }
    }
    std::printf("Resolved text blend %ux neuralMask=%d: 48 cases, %llu partial samples, %llu late-blend discriminators, %llu production GL pixels, max RGB6=%u\n",scale,neuralMask,(unsigned long long)partial,(unsigned long long)lateBlend,(unsigned long long)glPixels,maximum);
    return Check(partial&&lateBlend,"resolved blend fixtures must distinguish completing effects before coverage");
}
}
int RunVulkanBGFractionalTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-fractional-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;return Scenes(context,2,false)&&Scenes(context,4,false)&&Scenes(context,2,true)&&Scenes(context,4,true)&&
        ResolvedBlendScenes(context,2,false)&&ResolvedBlendScenes(context,4,false)&&ResolvedBlendScenes(context,2,true)&&ResolvedBlendScenes(context,4,true)?0:1;
}

int RunVulkanCachedBGScaleTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-cached-bg-scale";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    return Scenes(context,3,true)&&Scenes(context,10,true)?0:1;
}

int RunVulkanCachedBGPlacementTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-cached-bg-placement";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(auto model:{RendererSettings::GLScaleAlgorithm::Spline36,
        RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!Scenes(context,scale,true,model,true))return 1;
    for(u32 scale:{2u,4u})if(!Scenes(context,scale,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,RendererSettings::AffineAlphaReconstruction::Spline36))return 1;
    return 0;
}

int RunVulkanXBRZBGMaskPlacementTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-xbrz-bg-mask-placement";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(!Scenes(context,2,false,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,RendererSettings::AffineAlphaReconstruction::XBRZ))return 1;
    for(u32 scale:{2u,4u})for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!Scenes(context,scale,true,model,true,RendererSettings::AffineAlphaReconstruction::XBRZ))return 1;
    return 0;
}
