// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanMaskedEdgeSmoothing.h"
#include "VulkanScanoutProbe.h"
#include "VulkanArtworkReadback.h"
#include "NDS.h"
#include "OBJSourceLayout.h"
#include "LayerCompositionRules.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QFile>
#endif
using namespace melonDS;
namespace {
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Masked edges: %s\n",why);return ok;}
u32 SwapRB(u32 color){return (color&0xFF00FF00u)|((color&255u)<<16u)|((color>>16u)&255u);}
#ifdef OGLRENDERER_ENABLED
bool GL(const std::vector<u32>& rgba,const std::vector<u32>& mask,u32 scale,std::vector<u32>& output){
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DStrictAffineMaskedOBJMLAAFS.glsl");if(!file.open(QIODevice::ReadOnly))return false;
    auto body=file.readAll();const auto v=body.indexOf("#version"),e=body.indexOf('\n',v);auto version=body.mid(v,e-v+1);body.remove(v,version.size());body.prepend(version);
    QOpenGLShaderProgram program;
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}")||
       !program.addShaderFromSourceCode(QOpenGLShader::Fragment,body)||!program.link()||!program.bind())return false;
    GLuint textures[3],fb,vao;gl->glGenTextures(3,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    for(u32 i=0;i<3;++i){gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(GL_TEXTURE_2D,textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,256*scale,192*scale,0,GL_RGBA,GL_UNSIGNED_BYTE,i==0?rgba.data():i==1?mask.data():nullptr);}
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[2],0);
    gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);gl->glViewport(0,0,256*scale,192*scale);
    program.setUniformValue("FinalColorTex",0);program.setUniformValue("OBJMaskTex",1);program.setUniformValue("uScaleFactor",int(scale));program.setUniformValue("uDebugCoverage",false);
    gl->glDrawArrays(GL_TRIANGLES,0,3);output.resize(rgba.size());gl->glReadPixels(0,0,256*scale,192*scale,GL_RGBA,GL_UNSIGNED_BYTE,output.data());
    const bool ok=gl->glGetError()==GL_NO_ERROR;gl->glDeleteTextures(3,textures);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return ok;
}
#endif
u32 Bright(u32 color,u32 control){
    const u32 mode=(control>>14)&3,factor=std::min(control&31u,16u);u32 result=0xFF000000u;
    for(u32 shift:{0u,8u,16u}){u32 v=((color>>shift)&255u)>>2;
        if(mode==1)v+=((63-v)*factor)>>4;if(mode==2)v-=(v*factor+15)>>4;
        result|=((v<<2)|(v>>4))<<shift;}
    return result;
}
bool CompletedScene(const Vulkan::Context& context,u32 scale,u32 effect=0,bool background=false,bool combined=false,bool affine=false){
    const u32 width=256*scale,height=192*scale,pixels=width*height;
    std::vector<u32> base,unbrightened,nativeMask(pixels);
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings{};
    settings.ScaleFactor=scale;
    settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=settings.VulkanHighResolutionCapture=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    settings.WholeScene2D.HybridAffineSampling=RendererSettings::AffineSampling::OutputGrid;
    settings.WholeScene2D.HybridStrictAffineHighRes=settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
    settings.WholeScene2D.HybridStrictAffineTopTextBG=background;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    gpu.MapVRAM_AB(0,0x82);gpu.MapVRAM_AB(1,0x81);
    gpu.MapVRAM_CD(2,0x84);gpu.MapVRAM_CD(3,0x84);
    for(u32 i=0;i<2;++i){
        auto& engine=i?gpu.GPU2D_B:gpu.GPU2D_A;
        engine.Enabled=engine.OBJEnable=true;engine.ForcedBlank=false;
        engine.DispCnt=(1u<<16)|0x1010u|(background?256u:0u);
        engine.LayerEnable=16u|u32(background);
        engine.BGCnt[0]=0x101;engine.BGXPos[0]=engine.BGYPos[0]=4;
        engine.EVA=7;engine.EVB=9;engine.EVY=7;
        auto* oam=reinterpret_cast<u16*>(gpu.OAM+i*1024);
        for(u32 id=0;id<128;++id)oam[id*4]=0x200;
        if(!background||combined){
            oam[0]=affine?0x300|18:combined?26:20;oam[1]=affine?20:combined?24:20;
        }
        // Keep the source-enhancement route active in both A/B runs.
        oam[4]=0x100|48;oam[5]=78;
        oam[3]=affine?192:256;oam[7]=affine?64:128;oam[11]=affine?u16(-48):0;oam[15]=affine?192:256;
        gpu.WritePalette<u16>(i*1024,0x1198);gpu.WritePalette<u16>(i*1024+2,0x7ecf);
        gpu.WritePalette<u16>(i*1024+514,0x01bf);
    }
    for(u32 y=0;y<8;++y)for(u32 x=0;x<8;x+=2){
        const u8 value=(x<=y?1:0)|(x+1<=y?16:0);
        gpu.WriteVRAM_AOBJ<u8>(y*4+x/2,combined?17:value);gpu.WriteVRAM_BOBJ<u8>(y*4+x/2,combined?17:value);
        gpu.WriteVRAM_ABG<u8>(32+y*4+x/2,value);gpu.WriteVRAM_BBG<u8>(32+y*4+x/2,value);
    }
    gpu.WriteVRAM_ABG<u16>(0x800+2*(3*32+3),1);gpu.WriteVRAM_BBG<u16>(0x800+2*(3*32+3),1);
    const auto affineAt=[](double x,double y){
        const s32 sx=4+std::floor((192*(x-28)+64*(y-26))/256.0),sy=4+std::floor((-48*(x-28)+192*(y-26))/256.0);
        return x>=20&&x<36&&y>=18&&y<34&&sx>=0&&sy>=0&&sx<8&&sy<8;
    };
    std::vector<u32> inputs;
    for(u32 variant=0;variant<6;++variant){
        const bool enabled=(variant&1)!=0,broken=variant==2||variant==3,late=variant>=4;
        settings.WholeScene2D.HybridStrictAffineMaskedOBJMLAA=enabled||(variant==0&&scale!=5);
        renderer.SetRenderSettings(settings);
        const auto before=renderer.GetMaskedEdgeSmoothingCount();
        for(u32 y=0;y<192;++y){
            for(auto* e:{&gpu.GPU2D_A,&gpu.GPU2D_B}){
                e->DispCnt=(e->DispCnt&~0x2000u)|(broken&&y==24?0x2000u:0u);
                e->BlendCnt=background && y>=20 && y<28 ? 0x2041u : !background&&y>=24 ? (effect<<6)|16u : 0u;
            }
            gpu.MasterBrightnessA=gpu.MasterBrightnessB=late?((y<24?1u:2u)<<14)|7u:0u;
            gpu.VCount=y;renderer.DrawSprites(y);renderer.DrawScanline(y);
        }
        if(variant==0)VulkanScanoutProbe::KeepEdgeInputs(renderer);
        renderer.VBlank();renderer.SwapBuffers();
        void *top,*bottom;int w,h;
        if(!renderer.GetPresentationFramebuffers(&top,&bottom,w,h)||w!=int(width)||h!=int(height))return false;
        std::vector<u32> image(static_cast<u32*>(top),static_cast<u32*>(top)+pixels);
        if(!Check(!std::memcmp(top,bottom,pixels*4),"completed smoothing mixes LCD source engines"))return false;
        // GPU scanout reserves a semantic mask at 2x and 4x only.
        const bool available=scale==2 || scale==4;
        if(!Check(renderer.GetMaskedEdgeSmoothingCount()==before+u64(enabled&&!broken&&available),"final semantic pass admission/consumer count differs"))return false;
        if(variant==0){
            unbrightened=image;
            if(available){
                struct Input{VkDescriptorBufferInfo Source;
                    void RecordUploads(VkCommandBuffer){}
                    VkDescriptorBufferInfo GetReconstructedInfo(){return Source;}
                } probe{VulkanScanoutProbe::EdgeInputs(renderer)};
                if(!ReadReconstructedArtwork(renderer.GetContext(),probe,0,pixels,inputs))return false;
                unbrightened=inputs;
            }
            if(background&&!Check(image[21*scale*width+21*scale]!=image[0],
                "background fixture must publish its native contour before smoothing"))return false;
        }
        if(!enabled)base=image;
        else if(broken||!available){if(!Check(image==base,"incomplete ordinary source must retain the exact unsmoothed fallback"))return false;}
        else{
            if(!Check(image!=base,"shared final smoothing has no completed-image consumer"))return false;
#ifdef OGLRENDERER_ENABLED
            std::vector<u32> rgba(pixels),reference;
            for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){const u32 p=y*width+x;
                rgba[p]=(SwapRB(unbrightened[p])>>2u&0x003F3F3Fu)<<2u|0xFF000000u;
                const u32 nx=x/scale,ny=y/scale;nativeMask[p]=(!effect||background||ny<24)&&nx>=20&&nx<28&&ny>=20&&ny<28&&nx-20<=ny-20?0xFFFFFFFFu:0u;
            }
            if(combined){
                std::vector<u32> objectMask(pixels),backgroundMask=nativeMask,first;
                for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){const u32 p=y*width+x,nx=x/scale,ny=y/scale;
                    const bool object=nx>=24&&nx<32&&ny>=26&&ny<34;
                    objectMask[p]=object&&ny>=28?0xFFFFFFFFu:0u;
                    // The opaque 8x8 tile's bilinear footprint extends half
                    // a source pixel beyond its native bounds. Its fringe
                    // occludes text but cannot seed an OBJ smoothing pass.
                    const double sx=(x+.5)/scale,sy=(y+.5)/scale;
                    const bool footprint=sx>23.5&&sx<32.5&&sy>25.5&&sy<34.5;
                    if(affine?(affineAt(nx,ny)||affineAt(sx,sy)):footprint)backgroundMask[p]=0;
                }
                u32 errors=0;
                for(u32 i=0;i<pixels;++i){
                    const u32 owner=(!affine&&objectMask[i]?1u:0u)|(backgroundMask[i]?2u:0u);
                    if(owner!=inputs[i]>>24 && ++errors<=20){std::fprintf(stderr,"mask %ux at %u,%u wanted %u got %u\n",scale,i%width,i/width,owner,inputs[i]>>24);}
                }
                if(errors)return false;
                if(affine){if(!GL(rgba,backgroundMask,scale,reference))return false;}
                else if(!GL(rgba,objectMask,scale,first)||!GL(first,backgroundMask,scale,reference))return false;
            }else if(!GL(rgba,nativeMask,scale,reference))return false;
            for(u32 p=0;p<pixels;++p)for(u32 shift:{0u,8u,16u}){
                const u32 control=late?((p/width/scale<24?1u:2u)<<14)|7u:0u;
                const u32 expected=SwapRB(Bright(reference[p],control));
                if(std::abs(s32(((image[p]>>shift)&255u)>>2)-s32(((expected>>shift)&255u)>>2))>1)
                    std::fprintf(stderr,"Completed edge %ux variant=%u xy=%u,%u actual=%08x GL=%08x\n",scale,variant,p%width,p/width,image[p],expected);
                if(!Check(std::abs(s32(((image[p]>>shift)&255u)>>2)-s32(((expected>>shift)&255u)>>2))<=1,
                    "completed ordinary mask differs from the GL ownership/kernel reference"))return false;
            }
#endif
        }
    }
    std::printf("Completed masked edges %ux effect=%u BG=%u: semantic mask, actual consumer, complete-source rejection and GL final kernel pass\n",scale,effect,u32(background));
    return true;
}
bool Case(const Vulkan::Context& context,u32 scale,bool separate=false){
    Vulkan::Buffer controls,input;const auto device=context.GetDevice();
    const u32 width=256*scale,height=192*scale,pixels=width*height;
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(context.GetPhysicalDevice(),&properties);
    const VkDeviceSize offset=std::max<VkDeviceSize>(64,properties.limits.minStorageBufferOffsetAlignment),bytes=VkDeviceSize(pixels)*2*sizeof(u32);
    if(!Vulkan::CreateHostBuffer(context,controls,384*4*sizeof(u32),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
       !Vulkan::CreateHostBuffer(context,input,offset+bytes+64,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT))return false;
    auto* timing=static_cast<u32*>(controls.Mapped);std::fill_n(timing,384*4,0);
    const VkDescriptorBufferInfo source{input.Handle,offset,bytes};
    bool ok=true;u32 changed=0,orderedWitness=0;
    {
        VulkanMaskedEdgeSmoothing smoother(context,scale);
        ok=smoother.InitScanout({controls.Handle,0,controls.Size})&&smoother.BindSource(source);
        struct Product {VulkanMaskedEdgeSmoothing& Smoother;VkDescriptorBufferInfo Source;bool Late,Separate;u32 Screens=3;
            void RecordUploads(VkCommandBuffer cmd){Smoother.Record(cmd,Late,Separate,Screens);}
            VkDescriptorBufferInfo GetReconstructedInfo(){return Source;}} product{smoother,source,false,separate};
        for(u32 pattern=0;pattern<3&&ok;++pattern)for(bool late:{false,true}){
            product.Late=late;std::vector<u32> original(pixels*2),expected(pixels*2),actual;
            for(u32 y=0;y<192;++y)for(u32 physical=0;physical<2;++physical){
                const u32 engine=physical;
                product.Screens=pattern==2 ? 1u : 3u;
                timing[(physical*192+y)*4+1]=(((y/32+engine)%3)<<14)|((y/32)%3==2?16u:7u);
            }
            for(u32 engine=0;engine<2;++engine){
                std::vector<u32> rgba(pixels),mask(pixels),backgroundMask(pixels),reference;
                for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
                    const bool inside=pattern==0?x<width/2:(engine==0?x<32*scale+y/3:y<48*scale+x/4);
                    const bool background=separate&&!inside&&(y<72*scale+x/4);
                    const u32 rgb=background?((23+engine*3)<<2)|((52-engine*3)<<10)|((24+engine*8)<<18):inside?((47+engine*4)<<2)|((17+engine*7)<<10)|((9+engine*11)<<18):
                        ((6+engine*3)<<2)|((39-engine*5)<<10)|((52-engine*8)<<18);
                    const u32 p=y*width+x,physical=engine,index=physical*pixels+p;
                    rgba[p]=rgb|0xFF000000u;mask[p]=inside?0xFFFFFFFFu:0u;backgroundMask[p]=background?0xFFFFFFFFu:0u;
                    original[index]=SwapRB(rgb)|(separate?((inside?1u:background?2u:0u)<<24u):(inside?0xFF000000u:0u));
                }
#ifdef OGLRENDERER_ENABLED
                if(pattern==2&&engine==1)reference=rgba;
                else if(separate){
                    std::vector<u32> first,reverseFirst,reverse,united,unionMask(pixels);
                    if(!GL(rgba,mask,scale,first)||!GL(first,backgroundMask,scale,reference)||
                       !GL(rgba,backgroundMask,scale,reverseFirst)||!GL(reverseFirst,mask,scale,reverse)){ok=false;break;}
                    for(u32 p=0;p<pixels;++p)unionMask[p]=mask[p]|backgroundMask[p];
                    if(!GL(rgba,unionMask,scale,united)){ok=false;break;}
                    for(u32 p=0;p<pixels;++p)orderedWitness+=(reference[p]!=reverse[p])&&(reference[p]!=united[p]);
                }else if(!GL(rgba,mask,scale,reference)){ok=false;break;}
#else
                reference=rgba;
#endif
                for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){const u32 p=y*width+x,physical=engine,index=physical*pixels+p;
                    expected[index]=!(product.Screens&(1u<<physical)) ? original[index] : SwapRB(late?Bright(reference[p],timing[(physical*192+y/scale)*4+1]):reference[p]);}
            }
            std::memset(input.Mapped,0xA5,size_t(input.Size));std::memcpy(static_cast<u8*>(input.Mapped)+offset,original.data(),size_t(bytes));
            if(!ok||!ReadReconstructedArtwork(context,product,0,pixels*2,actual)){ok=false;break;}
            for(u32 p=0;p<actual.size()&&ok;++p){
                if(!(product.Screens&(1u<<(p/pixels)))){ok=Check(actual[p]==original[p],"inactive LCD was overwritten");continue;}
                if(!Check(actual[p]>>24==255,"temporary semantic alpha must not reach the published image")){ok=false;break;}
                if(!late&&pattern!=0)changed+=(actual[p]&0x00FFFFFFu)!=(original[p]&0x00FFFFFFu);
#ifdef OGLRENDERER_ENABLED
                for(u32 shift:{0u,8u,16u}){const u32 a=(actual[p]>>shift)&255u,b=(expected[p]>>shift)&255u;
                    const u32 error=std::abs(s32(late?a>>2:a)-s32(late?b>>2:b));
                    if(error>1){std::fprintf(stderr,"Masked edge GL %ux pattern=%u late=%u p=%u actual=%08x GL=%08x\n",scale,pattern,u32(late),p,actual[p],expected[p]);ok=false;break;}}
#endif
                if(pattern==0&&!separate&&!Check(actual[p]==expected[p],"uninterrupted axis edge must remain exact")){ok=false;break;}
            }
            const auto* raw=static_cast<const u8*>(input.Mapped);
            if(!Check(std::all_of(raw,raw+offset,[](u8 v){return v==0xA5;})&&std::all_of(raw+offset+bytes,raw+input.Size,[](u8 v){return v==0xA5;}),"bounded source view overwrites its guards"))ok=false;
        }
    }
    Vulkan::DestroyBuffer(device,input);Vulkan::DestroyBuffer(device,controls);
    if(ok)std::printf("Masked edge %ux: shared GL kernel, axis/diagonal/inactive masks, physical LCD selection, late brightness and bounded source view pass\n",scale);
#ifdef OGLRENDERER_ENABLED
    if(separate)ok=ok&&Check(orderedWitness>0,"ordered masks fixture must distinguish both reversed and union smoothing");
#endif
    return ok&&Check(changed>0,"diagonal mask has no smoothing consumer");
}
}
int RunVulkanMaskedEdgeSmoothingTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="masked-edges";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u,5u,10u})if(!Case(context,scale))return 1;
    for(u32 scale:{2u,4u})if(!CompletedScene(context,scale))return 1;
    if(!CompletedScene(context,2,2))return 1;
    return 0;
}
int RunVulkanMaskedBGSmoothingTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="masked-bg-edges";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(!Case(context,5,true))return 1;
    for(u32 scale:{2u,4u,5u})if(!CompletedScene(context,scale,1,true))return 1;
    return 0;
}

int RunVulkanCombinedEdgeSmoothingTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="combined-edges";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!Case(context,scale,true)||!CompletedScene(context,scale,1,true,true))return 1;
    return 0;
}
int RunVulkanAffineBGEdgeSmoothingTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="affine-bg-edges";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!CompletedScene(context,scale,1,true,true,true))return 1;
    return 0;
}
