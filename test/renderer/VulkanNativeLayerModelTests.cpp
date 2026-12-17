// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanNativeLayerUpscale.h"
#include "VulkanArtworkReadback.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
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
bool ReconstructNativeLayerModelWithGL(const std::vector<u32>&,u32,u32,u32,RendererSettings::GLScaleAlgorithm,std::vector<u32>&);
bool ReconstructNativeLayerCuNNyWithGL(const std::vector<u32>&,u32,u32,u32,std::vector<u32>&);
bool NativeLayerSplineWithGL(const std::vector<VulkanNativeLayerPixel>&,u32,u32,u32,u32,std::vector<VulkanReconstructedLayerPixel>&);
#endif
namespace
{
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Native layer model: %s\n",why);return ok;}
#ifdef OGLRENDERER_ENABLED
bool Guard(const std::vector<u32>& native,const std::vector<u32>& scaled,const std::vector<u32>& coverage,
           u32 width,u32 height,u32 scale,bool second,bool frozen,std::vector<u32>& output)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+(frozen?"/../../test/renderer/reference/2DNativeBoundaryGuardFS-before-native-model.glsl":"/2DNativeBoundaryGuardFS.glsl"));
    if(!file.open(QIODevice::ReadOnly))return false;
    auto code=file.readAll();const auto v=code.indexOf("#version"),e=code.indexOf('\n',v);const auto version=code.mid(v,e-v+1);code.remove(v,version.size());code.prepend(version);
    QOpenGLShaderProgram shader;
    if(!shader.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 140\nuniform vec2 OutputSize;smooth out vec4 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);fTexcoord=vec4(0,0,p*OutputSize);gl_Position=vec4(p*2.-1.,0,1);}")||
       !shader.addShaderFromSourceCode(QOpenGLShader::Fragment,code)||!shader.link()||!shader.bind())return false;
    shader.setUniformValue("OutputSize",float(width*scale),float(height*scale));shader.setUniformValue("uScaleFactor",int(scale));
    shader.setUniformValue("ScaledColorTex",0);shader.setUniformValue("NativeColorTex",1);shader.setUniformValue("UpscaledCoverageTex",2);shader.setUniformValue("uSecondLayer",second);
    GLuint textures[4],fb,vao;gl->glGenTextures(4,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    for(u32 i=0;i<4;++i){gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(GL_TEXTURE_2D,textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width*(i==1?1:scale),height*(i==1?1:scale),0,GL_RGBA,GL_UNSIGNED_BYTE,
            i==0?scaled.data():i==1?native.data():i==2?coverage.data():nullptr);}
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[3],0);
    gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);gl->glViewport(0,0,width*scale,height*scale);gl->glDrawArrays(GL_TRIANGLES,0,3);
    output.resize(scaled.size());gl->glReadPixels(0,0,width*scale,height*scale,GL_RGBA,GL_UNSIGNED_BYTE,output.data());
    const bool ok=gl->glGetError()==GL_NO_ERROR;gl->glDeleteTextures(4,textures);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return ok;
}
#endif
bool Case(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,bool strict,u32 layers=3)
{
    constexpr u32 width=32,height=24;
    const u32 size=width*height,enhanced=size*scale*scale;
    std::vector<VulkanNativeLayerPixel> input(size*layers);
    for(u32 z=0;z<layers;++z)for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
        auto& p=input[z*size+y*width+x];
        const u32 a=((x/4+y/3+z)%4)*85u;
        p.Top=((x*37+y*13+z*89)&255)|(((x*3+y*29)&255)<<8)|(((x*19+y*7)&255)<<16)|(a<<24);
        p.Second=((x*11+y*23)&255)|(((x*31+y*17+z*101)&255)<<8)|(((x*5+y*43)&255)<<16)|0xFF000000u;
        const u32 mask=1u<<((x/8+y/6+z)%4),other=1u<<((x/8+y/6+z+1)%4);
        p.Meta=mask|(other<<8)|((3u|(1u<<2)|(3u<<5))<<16)|(3u<<24);
    }
    Vulkan::Buffer native;if(!Vulkan::CreateHostBuffer(context,native,input.size()*sizeof(input[0]),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    std::memcpy(native.Mapped,input.data(),native.Size);bool ok=true;
    {
        VulkanNativeLayerUpscale model(context,width,height,scale,layers,algorithm),spline(context,width,height,scale,layers);
        ok=model.Init({native.Handle,0,native.Size})&&spline.Init({native.Handle,0,native.Size});
        struct Product {VulkanNativeLayerUpscale& Kernel;bool Legacy = false;void RecordUploads(VkCommandBuffer cmd){Kernel.Record(cmd,Legacy);}VkDescriptorBufferInfo GetReconstructedInfo(){return Kernel.GetInfo();}};
        Product m{model},s{spline};std::vector<u32> actual,base,repeat;
        if(ok)ok=ReadReconstructedArtwork(context,m,0,enhanced*layers*4,actual)&&ReadReconstructedArtwork(context,s,0,enhanced*layers*4,base);
        u64 changed=0;
        if(ok)for(u32 p=0;p<enhanced*layers;++p){
            if(!Check(actual[p*4+2]==base[p*4+2]&&actual[p*4+3]==base[p*4+3],"model changed class metadata/coverage")){ok=false;break;}
            changed+=actual[p*4]!=base[p*4]||actual[p*4+1]!=base[p*4+1];
        }
        if(ok)ok=Check(changed!=0,"model was not exercised")&&ReadReconstructedArtwork(context,m,0,actual.size(),repeat)&&Check(actual==repeat,"workspace reuse changes output");
#ifdef OGLRENDERER_ENABLED
        std::vector<VulkanReconstructedLayerPixel> glSpline;
        if(ok)ok=NativeLayerSplineWithGL(input,width,height,scale,layers,glSpline);
        u32 maxRGB6=0,maxA5=0;u64 changedCodes=0;
        for(u32 plane=0;plane<layers&&ok;++plane)for(u32 layer=0;layer<2&&ok;++layer){
            std::vector<u32> source(size),colors,coverage(enhanced),expected,frozen;
            for(u32 i=0;i<size;++i)source[i]=layer?input[plane*size+i].Second:input[plane*size+i].Top;
            for(u32 i=0;i<enhanced;++i)coverage[i]=glSpline[plane*enhanced+i].Coverage;
            ok=algorithm==RendererSettings::GLScaleAlgorithm::CuNNy4x32?
                ReconstructNativeLayerCuNNyWithGL(source,width,height,scale,colors):
                ReconstructNativeLayerModelWithGL(source,width,height,scale,algorithm,colors);
            if(ok)ok=Guard(source,colors,coverage,width,height,scale,layer,false,expected)&&Guard(source,colors,coverage,width,height,scale,layer,true,frozen)&&Check(expected==frozen,"shared guard changes OpenGL bytes");
            if(!ok)break;
            for(u32 i=0;i<enhanced;++i)for(u32 c=0;c<4;++c){
                const u32 shift=c<3?2:3;
                const u32 a=((actual[(plane*enhanced+i)*4+layer]>>(c*8))&255)>>shift,b=((expected[i]>>(c*8))&255)>>shift,diff=a>b?a-b:b-a;
                if(c<3)maxRGB6=std::max(maxRGB6,diff);else maxA5=std::max(maxA5,diff);changedCodes+=diff!=0;
                if((strict&&diff)||diff>1){std::fprintf(stderr,"model=%s scale=%u plane=%u layer=%u pixel=%u channel=%u Vulkan=%u GL=%u\n",VulkanNativeReconstruction::Name(algorithm),scale,plane,layer,i,c,a,b);ok=false;break;}
            }
        }
        if(ok)std::printf("Native RGBA layers %s %ux: %u guarded pixels, RGB6<=%u A5<=%u changedCodes=%llu, frozen GL guard exact\n",VulkanNativeReconstruction::Name(algorithm),scale,enhanced*layers*2,maxRGB6,maxA5,(unsigned long long)changedCodes);
#endif
        // Legacy filtering bypasses the boundary guard. Its output must still
        // carry the native class and full coverage for both color layers.
        if (ok) {
            m.Legacy = true;
            ok = ReadReconstructedArtwork(context, m, 0, actual.size(), repeat);
            for (u32 p = 0; ok && p < enhanced * layers; ++p)
                ok = Check(repeat[p*4+2] == base[p*4+2] && repeat[p*4+3] == 0xFF00FFFFu,
                    "legacy model pass changed native class or full coverage");
        }
        if(ok)std::printf("Native RGBA layers %s %ux: metadata/coverage exact, %llu changed model pixels, stable sequential %u-plane reuse\n",VulkanNativeReconstruction::Name(algorithm),scale,(unsigned long long)changed,layers);
    }
    Vulkan::DestroyBuffer(context.GetDevice(),native);return ok;
}
}
bool RunVulkanHighResolutionLayerModelChecks(const Vulkan::Context& context)
{
    for (auto algorithm : {RendererSettings::GLScaleAlgorithm::ArtCNN, RendererSettings::GLScaleAlgorithm::ArtCNNDN,
            RendererSettings::GLScaleAlgorithm::CuNNy4x32, RendererSettings::GLScaleAlgorithm::NNEDI3,
            RendererSettings::GLScaleAlgorithm::XBRZ})
        if (!Case(context,10,algorithm,false)) return false;
    return true;
}

int RunVulkanNativeLayerModelTests(bool strict)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-native-layer-models";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,3u,4u})for(auto algorithm:{RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,
        RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!Case(context,scale,algorithm,strict))return 1;
    for(u32 scale:{2u,4u})if(!Case(context,scale,RendererSettings::GLScaleAlgorithm::CuNNy4x32,strict,6))return 1;
    return 0;
}
