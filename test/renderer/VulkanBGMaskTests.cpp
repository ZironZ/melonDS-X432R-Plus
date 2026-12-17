// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanBitmapSources.h"
#include "VulkanArtworkReadback.h"
#include "LayerCompositionRules.h"
#include "NativeArtworkColor.h"
#include "NDS.h"
#include <cmath>
#include <cstdio>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif
using namespace melonDS;
#ifdef OGLRENDERER_ENABLED
#endif
namespace
{
bool Check(bool ok,const char* what){if(!ok)std::fprintf(stderr,"BG source mask: %s\n",what);return ok;}
#ifdef OGLRENDERER_ENABLED
bool MaskGL(const std::vector<u32>& native,u32 width,u32 height,u32 scale,bool clamp,std::vector<float>& result)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    const u32 pw=width+16,ph=height+16;std::vector<u32> mask(pw*ph);
    for(u32 y=0;y<ph;++y)for(u32 x=0;x<pw;++x)
    {
        s32 sx=s32(x)-8,sy=s32(y)-8;
        if(clamp&&(sx<0||sy<0||sx>=s32(width)||sy>=s32(height)))continue;
        sx=(sx%s32(width)+width)%width;sy=(sy%s32(height)+height)%height;
        mask[y*pw+x]=(native[sy*width+sx]>>24)?0xFFFFFFFFu:0;
    }
    QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DSpline36FS.glsl");if(!file.open(QIODevice::ReadOnly))return false;
    QOpenGLShaderProgram shader;
    if(!shader.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}")||
       !shader.addShaderFromSourceCode(QOpenGLShader::Fragment,file.readAll())||!shader.link()||!shader.bind())return false;
    GLuint textures[2],fb,vao;gl->glGenTextures(2,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    for(u32 i=0;i<2;++i)
    {
        gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(GL_TEXTURE_2D,textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D,0,i?GL_RGBA16F:GL_RGBA8,pw*(i?scale:1),ph*(i?scale:1),0,GL_RGBA,GL_UNSIGNED_BYTE,i?nullptr:mask.data());
    }
    shader.setUniformValue("Source",0);shader.setUniformValue("AlphaSource",0);shader.setUniformValue("uOutputSize",float(pw*scale),float(ph*scale));
    shader.setUniformValue("uSourceShift",0.f,0.f);shader.setUniformValue("uUseCoverageSource",false);shader.setUniformValue("uTransparentSourceAware",false);
    shader.setUniformValue("uBoundedCoverageAlpha",true);shader.setUniformValue("uResolvePremultipliedRGB",false);shader.setUniformValue("uBilinearAlpha",false);
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[1],0);
    gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);gl->glViewport(0,0,pw*scale,ph*scale);gl->glDrawArrays(GL_TRIANGLES,0,3);
    result.resize(width*height*scale*scale*4);gl->glReadPixels(8*scale,8*scale,width*scale,height*scale,GL_RGBA,GL_FLOAT,result.data());
    const bool ok=gl->glGetError()==GL_NO_ERROR;gl->glDeleteTextures(2,textures);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return ok;
}
#endif
bool Sources(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm=RendererSettings::GLScaleAlgorithm::CuNNy4x32)
{
    VulkanBitmapSources cache(context,[]{return true;},scale,true,algorithm);
    std::vector<u8> bytes(512*1024);NonStupidBitField<1024> dirty(0,1024);u64 count=0;u64 changedSupport=0;
    for(auto extent:{std::array<u32,2>{128,128},{256,256},{512,256}})
    {
        const u32 w=extent[0],h=extent[1];const ExtendedBitmapLayout layout{w,h,w==128?7u:w==256?8u:9u,0};
        for(u32 y=0;y<h;++y)for(u32 x=0;x<w;++x)
        {
            const bool present=((x+y*3)%7<4)^(x<4||y<4||x>w-5||y>h-5);
            const u16 color=u16(0x7FFF|(present?0x8000:0));std::memcpy(bytes.data()+2*(y*w+x),&color,2);
        }
        cache.BeginLine(0);cache.ObserveMemory(0,bytes.data(),bytes.size(),dirty);const u32 base=cache.Find(0,layout);
        VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),dirty);BitmapArtworkSnapshot snapshot;if(!snapshot.Decode(layout,memory))return false;
        for(bool clamp:{false,true})
        {
            const u32 product=cache.RequestReconstruction(base,clamp);std::vector<u32> actual,repeated;
            if(!Check(product!=VulkanBitmapSources::NoSource,"product allocation")||!ReadReconstructedArtwork(context,cache,product,w*h*scale*scale,actual))return false;
            if(!Check(cache.GetReconstructionCount()==++count,"one chain per source/domain"))return false;
#ifdef OGLRENDERER_ENABLED
            std::vector<float> reference;if(!MaskGL(snapshot.GetPixels(),w,h,scale,clamp,reference))return false;
#endif
            u32 maxAlpha=0;
            for(u32 y=0;y<h*scale;++y)for(u32 x=0;x<w*scale;++x)
            {
                const u32 p=y*w*scale+x,a=actual[p]>>24;
                changedSupport+=(a>=128)!=bool(snapshot.GetPixels()[(y/scale)*w+x/scale]>>24);
#ifdef OGLRENDERER_ENABLED
                const float expected=reference[p*4+3];
                maxAlpha=std::max(maxAlpha,u32(std::abs(s32(a)-s32(std::lround(expected*255)))));
                if((a>=128)!=(expected>=0.5f)){std::fprintf(stderr,"Mask scale=%u %ux%u clamp=%d xy=%u,%u GL=%.9f VK=%u\n",scale,w,h,clamp,x,y,expected,a);return false;}
#endif
            }
            if(!Check(maxAlpha<=1,"mask field exceeds one UNORM8 step"))return false;
            if(!ReadReconstructedArtwork(context,cache,cache.RequestReconstruction(base,clamp),actual.size(),repeated)||
                !Check(actual==repeated&&cache.GetReconstructionCount()==count,"warm mask reruns inference or changes"))return false;
#ifdef OGLRENDERER_ENABLED
            std::printf("BG mask scale=%u size=%ux%u clamp=%d: binary contour exact, max alpha8 difference %u\n",scale,w,h,clamp,maxAlpha);
#else
            std::printf("BG mask scale=%u size=%ux%u clamp=%d: Vulkan cache checks passed; no OpenGL oracle in this build\n",scale,w,h,clamp);
#endif
        }
    }
    std::printf("BG mask scale=%u: %llu changed-support samples; warm products exact\n",scale,static_cast<unsigned long long>(changedSupport));return true;
}
}
int RunVulkanBGMaskTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-mask-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(auto algorithm:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN})
        if(!Sources(context,2,algorithm)||!Sources(context,4,algorithm))return 1;
    return 0;
}
