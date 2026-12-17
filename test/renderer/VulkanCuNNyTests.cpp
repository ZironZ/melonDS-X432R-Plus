// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "VulkanFinalUpscale.h"
#include "OBJReconstructionExtent.h"
#include "VulkanFilterInput.h"

#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif

using namespace melonDS;

namespace
{
#ifdef OGLRENDERER_ENABLED
bool ReadCuNNyGL(const std::vector<u32>& native, std::vector<u32>& pixels, int scale,
    int width=256,int height=192,bool pad=false,int sourceWidth=64,int sourceHeight=64,int padRadius=8,bool nativeLayer=false)
{
    QSurfaceFormat format;
    format.setVersion(4,3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;
    context.setFormat(format);
    if (!context.create())
    {
        std::puts("CuNNy OpenGL comparison skipped: no compute context");
        return false;
    }
    QOffscreenSurface surface;
    surface.setFormat(context.format());
    surface.create();
    if (!context.makeCurrent(&surface)) return false;
    auto* gl = context.extraFunctions();
    gl->initializeOpenGLFunctions();
    const auto source = [](const QString& name)
    {
        QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+'/'+name+".glsl");
        if (!file.open(QIODevice::ReadOnly)) return QByteArray {};
        auto shader = file.readAll();
        const auto version=shader.indexOf("#version");
        const auto end=shader.indexOf('\n',version);
        if (version < 0) return shader;
        if (end < 0) return QByteArray {};
        const auto directive=shader.mid(version,end-version+1);
        shader.remove(version,directive.size());
        shader.prepend(directive);
        return shader;
    };
    QOpenGLShaderProgram programs[11];
    const QString names[] = {"In", "Conv1", "Conv2", "Conv3", "Conv4", "OutShuffle"};
    for (int pass=0;pass<6;++pass)
        if (!programs[pass].addShaderFromSourceCode(QOpenGLShader::Compute,
                source("2DCuNNy4x32_"+names[pass]+"CS")) || !programs[pass].link()) return false;
    if (!programs[6].addShaderFromSourceCode(QOpenGLShader::Vertex,
        "#version 140\nsmooth out vec2 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
        "fTexcoord=p;gl_Position=vec4(p*2.-1.,0,1);}")) return false;
    const auto final = scale==2 && nativeLayer ? source("2DAlphaReplaceFS") : scale==2 ? QByteArray(
        "#version 140\nuniform sampler2D Source;smooth in vec2 fTexcoord;out vec4 oColor;"
        "void main(){oColor=vec4(texture(Source,fTexcoord).rgb,1.0);}") : source("2DSpline36FS");
    if (!programs[6].addShaderFromSourceCode(QOpenGLShader::Fragment,final) || !programs[6].link()) return false;
    if(nativeLayer)
        for(int pass=8;pass<11;++pass)
            if(!programs[pass].addShaderFromSourceCode(QOpenGLShader::Vertex,
                "#version 140\nsmooth out vec2 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);fTexcoord=p;gl_Position=vec4(p*2.-1.,0,1);}")||
                !programs[pass].addShaderFromSourceCode(QOpenGLShader::Fragment,source(pass==8?"2DRGBAToYUVAFS":pass==9?"2DSpline36FS":"2DAlphaReplaceFS"))||
                !programs[pass].link())return false;
    enum Texture { Native, Prepared, Work0, Work1, RGB, Output, YUVA, Alpha2x, Combined, Count };
    const int textureCount=nativeLayer?Count:Output+1;
    GLuint textures[Count],fb,vao;
    gl->glGenTextures(textureCount,textures);
    gl->glGenFramebuffers(1,&fb);
    gl->glGenVertexArrays(1,&vao);
    for (int i=0;i<textureCount;++i)
    {
        const int x=i==Native||i==Prepared||i==YUVA?1:i==Output?scale:i==RGB||i==Alpha2x||i==Combined?2:4;
        const int y=i==Native||i==Prepared||i==YUVA?1:i==Output?scale:2;
        gl->glBindTexture(GL_TEXTURE_2D,textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,i==Native||i==Prepared?GL_LINEAR:GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,i==Native||i==Prepared?GL_LINEAR:GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        gl->glTexImage2D(GL_TEXTURE_2D,0,i==Native||i==Prepared||i==Output?GL_RGBA8:GL_RGBA16F,
            width*x,height*y,0,GL_BGRA,GL_UNSIGNED_BYTE,i==Native?native.data():nullptr);
    }
    const auto bind=[&](int unit,int texture)
    {
        gl->glActiveTexture(GL_TEXTURE0+unit);
        gl->glBindTexture(GL_TEXTURE_2D,textures[texture]);
    };
    if(pad)
    {
        auto& shader=programs[7];
        if(!shader.addShaderFromSourceCode(QOpenGLShader::Vertex,
            "#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}"))return false;
        QByteArray code=source("2DTransparentRGBPadFS");
        code.replace("// SHARED_TRANSPARENT_RGB_PADDING",source("TransparentRGBPadding"));
        if(!shader.addShaderFromSourceCode(QOpenGLShader::Fragment,code)||!shader.link()||!shader.bind())return false;
        shader.setUniformValue("Source",0);shader.setUniformValue("uPadRadius",padRadius);
        gl->glUniform2i(shader.uniformLocation("uSourceSize"),sourceWidth,sourceHeight);
        bind(0,Native);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[Prepared],0);
        gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);gl->glViewport(0,0,width,height);gl->glDrawArrays(GL_TRIANGLES,0,3);
    }
    for (int pass=0;pass<6;++pass)
    {
        auto& shader=programs[pass];
        shader.bind();
        shader.setUniformValue("MAIN_size",float(width),float(height));
        shader.setUniformValue("MAIN_pt",1.0f/width,1.0f/height);
        shader.setUniformValue("MAIN_raw",1);
        shader.setUniformValue("MAIN_mul",1.0f,1.0f,1.0f,1.0f);
        // uWorkOrigin defaults to zero, as in a complete native-screen pass.
        for (const char* name : {"in", "conv1", "conv2", "conv3", "conv4"})
        {
            shader.setUniformValue((QByteArray(name)+"_raw").constData(),0);
            shader.setUniformValue((QByteArray(name)+"_pt").constData(),1.0f/(width*4),1.0f/(height*2));
        }
        bind(0,pass==0?(pad?Prepared:Native):Work0+(pass-1)%2);
        bind(1,pad?Prepared:Native);
        gl->glBindImageTexture(0,textures[pass==5?RGB:Work0+pass%2],0,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA16F);
        gl->glDispatchCompute((width+7)/8,(height+7)/8,1);
        gl->glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT|GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    if(nativeLayer)
    {
        const auto draw=[&](int program,int input,int target,int factor)
        {
            auto& shader=programs[program];shader.bind();shader.setUniformValue("Source",0);
            shader.setUniformValue("AlphaSource",1);shader.setUniformValue("uOutputSize",float(width*factor),float(height*factor));
            bind(0,input);bind(1,Alpha2x);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
            gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[target],0);
            gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);gl->glViewport(0,0,width*factor,height*factor);
            gl->glDrawArrays(GL_TRIANGLES,0,3);
        };
        draw(8,Native,YUVA,1);draw(9,YUVA,Alpha2x,2);
        if(scale!=2)draw(10,RGB,Combined,2);
    }
    programs[6].bind();
    programs[6].setUniformValue("Source",0);
    programs[6].setUniformValue("uOutputSize",float(width*scale),float(height*scale));
    programs[6].setUniformValue("uSourceShift",0.0f,0.0f);
    if(nativeLayer)programs[6].setUniformValue("AlphaSource",1);
    bind(0,nativeLayer&&scale!=2?Combined:RGB);
    if(nativeLayer)bind(1,Alpha2x);
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[Output],0);
    gl->glBindVertexArray(vao);
    gl->glDisable(GL_DITHER);
    gl->glViewport(0,0,width*scale,height*scale);
    gl->glDrawArrays(GL_TRIANGLES,0,3);
    pixels.resize(width*height*scale*scale);
    gl->glReadPixels(0,0,width*scale,height*scale,GL_BGRA,GL_UNSIGNED_BYTE,pixels.data());
    gl->glDeleteTextures(textureCount,textures);
    gl->glDeleteFramebuffers(1,&fb);
    gl->glDeleteVertexArrays(1,&vao);
    return gl->glGetError()==GL_NO_ERROR;
}

bool CompareWithOpenGL(const std::vector<u32>& native,const u32* vulkan,int scale)
{
    std::vector<u32> pixels;
    if(!ReadCuNNyGL(native,pixels,scale))return false;
    u32 largest=0,different=0;
    for (u32 i=0;i<pixels.size();++i)
        for (u32 shift=0;shift<32;shift+=8)
        {
            const u32 delta=std::abs(int((pixels[i]>>shift)&255)-int((vulkan[i]>>shift)&255));
            largest=std::max(largest,delta);
            different+=delta>1;
        }
    std::printf("CuNNy parity %dx: max channel delta %u, channels outside tolerance %u\n",scale,largest,different);
    return different==0;
}
#endif
}

#ifdef OGLRENDERER_ENABLED
bool ReconstructNativeLayerCuNNyWithGL(const std::vector<u32>& rgba,u32 width,u32 height,u32 scale,std::vector<u32>& pixels)
{
    std::vector<u32> bgra(rgba.size());
    for(u32 p=0;p<rgba.size();++p)bgra[p]=(rgba[p]&0xFF00FF00u)|((rgba[p]&255u)<<16)|((rgba[p]>>16)&255u);
    if(!ReadCuNNyGL(bgra,pixels,scale,width,height,false,64,64,8,true))return false;
    for(u32& color:pixels)color=(color&0xFF00FF00u)|((color&255u)<<16)|((color>>16)&255u);
    return true;
}
bool ReconstructOBJWithGL(const std::vector<u32>& native,u32 width,u32 height,u32 scale,std::vector<u32>& pixels)
{
    const u32 extent=OBJReconstructionExtent(width,height);
    return ReadCuNNyGL(native,pixels,scale,extent,extent,true,width,height,6);
}
bool ReconstructOrdinaryOBJCuNNyWithGL(const std::vector<u32>& rgba,u32 scale,std::vector<u32>& pixels)
{
    std::vector<u32> bgra(rgba.size());
    for(u32 p=0;p<rgba.size();++p)bgra[p]=(rgba[p]&0xFF00FF00u)|((rgba[p]&255u)<<16)|((rgba[p]>>16)&255u);
    if(!ReadCuNNyGL(bgra,pixels,scale,256,192,true,256,192,6))return false;
    for(u32& color:pixels)color=(color&0xFF00FF00u)|((color&255u)<<16)|((color>>16)&255u);
    return true;
}
#endif

#ifdef OGLRENDERER_ENABLED
bool ReconstructBGWithGL(const std::vector<u32>& native,u32 width,u32 height,u32 scale,bool clamp,std::vector<u32>& pixels)
{
    const u32 pw=width+16,ph=height+16;
    std::vector<u32> padded(pw*ph),full;
    for(u32 y=0;y<ph;++y)for(u32 x=0;x<pw;++x)
    {
        s32 sx=s32(x)-8,sy=s32(y)-8;
        if(clamp&&(sx<0||sy<0||sx>=s32(width)||sy>=s32(height)))continue;
        sx=(sx%s32(width)+width)%width;sy=(sy%s32(height)+height)%height;
        padded[y*pw+x]=native[sy*width+sx];
    }
    if(!ReadCuNNyGL(padded,full,scale,pw,ph,true,pw,ph,1))return false;
    pixels.resize(width*height*scale*scale);
    for(u32 y=0;y<height*scale;++y)
        std::copy_n(full.data()+(y+8*scale)*pw*scale+8*scale,width*scale,pixels.data()+y*width*scale);
    return true;
}
#endif

bool RunVulkanCuNNyChecks(const Vulkan::Context& context,const std::vector<u32>& pattern, bool highResolution)
{
    for (int scale : highResolution ? std::vector<int>{5,10} : std::vector<int>{2,3,4})
    {
        VulkanFinalUpscale filter(context,scale);
        const std::vector<u32> neighbor(256*192,0xFF0044CC);
        if (!filter.Init(RendererSettings::GLScaleAlgorithm::CuNNy4x32) ||
                !TestScenes::FilterBothSlots(context,filter,pattern.data(),neighbor.data())) return false;
        void *top0,*bottom0,*top1,*bottom1;
        if (!filter.GetFramebuffers(0,&top0,&bottom0)||!filter.GetFramebuffers(1,&top1,&bottom1)) return false;
        const size_t bytes=size_t(256*192*scale*scale)*sizeof(u32);
        if (std::memcmp(top0,bottom1,bytes)||std::memcmp(bottom0,top1,bytes)||!std::memcmp(top0,bottom0,bytes)) return false;
#ifdef OGLRENDERER_ENABLED
        if (!CompareWithOpenGL(pattern,static_cast<const u32*>(top0),scale)) return false;
#endif
        const std::vector<u32> expected(static_cast<const u32*>(top0),static_cast<const u32*>(top0)+bytes/sizeof(u32));
        if (!filter.Render(0,pattern.data(),neighbor.data()) || !filter.GetFramebuffers(0,&top0,&bottom0) ||
            std::memcmp(expected.data(),top0,bytes)) return false;
    }
    return true;
}

int RunVulkanCuNNyTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;
    char name[]="vulkan-cunny-tests";
    char* argv[]={name,nullptr};
    QGuiApplication application(argc,argv);
#endif
    Vulkan::Context context;
    if (!context.Init()) return 77;
    std::vector<u32> pattern(256*192);
    for (u32 y=0;y<192;++y)
        for (u32 x=0;x<256;++x)
        {
            const u32 r=((x+3*y)&63)<<2;
            const u32 g=((x/8+y/8)&1)?248:0;
            const u32 b=x<=y?248:0;
            pattern[y*256+x]=0xFF000000|(r<<16)|(g<<8)|b;
        }
    return RunVulkanCuNNyChecks(context,pattern,false)?0:1;
}
