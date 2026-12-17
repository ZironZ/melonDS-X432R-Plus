// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanNativeReconstruction.h"
#include "VulkanBitmapSources.h"
#include "NativeArtworkColor.h"
#include "OBJReconstructionExtent.h"
#include "WholeSceneScalePolicy.h"
#include "VulkanArtworkReadback.h"
#include <algorithm>
#include <cstdio>
#include <cmath>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
bool ReconstructBGWithGL(const std::vector<melonDS::u32>&,melonDS::u32,melonDS::u32,melonDS::u32,bool,std::vector<melonDS::u32>&);
#endif
using namespace melonDS;
namespace {
bool Check(bool ok,const char* message){if(!ok)std::fprintf(stderr,"Artwork model: %s\n",message);return ok;}
#ifdef OGLRENDERER_ENABLED
bool ReadArtworkFilter(const std::vector<u32>& native,std::vector<u32>& pixels,u32 width,u32 height,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,bool halfOutput=false)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    const bool spline=algorithm==RendererSettings::GLScaleAlgorithm::Spline36;
    const u32 passes=spline?1u:2u;
    QOpenGLShaderProgram programs[2];
    for(u32 i=0;i<passes;++i){
        QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+(spline?"/2DSpline36FS.glsl":i?"/2DXBRZ_FreescaleFS.glsl":"/2DXBRZ_PreprocessFS.glsl"));
        if(!file.open(QIODevice::ReadOnly))return false;auto code=file.readAll();
        const auto v=code.indexOf("#version"),e=code.indexOf('\n',v);const auto directive=code.mid(v,e-v+1);code.remove(v,directive.size());code.prepend(directive);
        if(!programs[i].addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}")||
            !programs[i].addShaderFromSourceCode(QOpenGLShader::Fragment,code)||!programs[i].link())return false;
    }
    GLuint textures[3],fb,vao;gl->glGenTextures(3,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    for(u32 i=0;i<3;++i){gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(GL_TEXTURE_2D,textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D,0,i==2&&halfOutput?GL_RGBA16F:GL_RGBA8,width*(i==2?scale:1),height*(i==2?scale:1),0,GL_RGBA,GL_UNSIGNED_BYTE,i?nullptr:native.data());}
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);
    for(u32 i=0;i<passes;++i){
        programs[i].bind();programs[i].setUniformValue("Source",0);
        if(spline)programs[i].setUniformValue("uBoundedCoverageAlpha",halfOutput);
        if(i||spline){programs[i].setUniformValue("InfoTex",1);programs[i].setUniformValue("uOutputSize",float(width*scale),float(height*scale));programs[i].setUniformValue("uBilinearAlpha",false);}
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[spline?2:i+1],0);
        gl->glViewport(0,0,width*((i||spline)?scale:1),height*((i||spline)?scale:1));gl->glDrawArrays(GL_TRIANGLES,0,3);
    }
    pixels.resize(width*height*scale*scale);gl->glReadPixels(0,0,width*scale,height*scale,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
    const bool ok=gl->glGetError()==GL_NO_ERROR;gl->glDeleteTextures(3,textures);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return ok;
}
bool ReadSimpleCoverage(const std::vector<u32>& native,std::vector<u32>& pixels,u32 width,u32 height,u32 scale,bool bilinear,bool nativeRGB=false){
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+(nativeRGB?"/2DAlphaReplaceFS.glsl":"/2DReconstructionAlphaFS.glsl"));if(!file.open(QIODevice::ReadOnly))return false;
    auto code=file.readAll();const auto version=code.indexOf("#version"),end=code.indexOf('\n',version);
    const auto directive=code.mid(version,end-version+1);code.remove(version,directive.size());code.prepend(directive);
    QOpenGLShaderProgram program;
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 140\nout vec2 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);fTexcoord=p;gl_Position=vec4(p*2.-1.,0,1);}")||
        !program.addShaderFromSourceCode(QOpenGLShader::Fragment,code)||!program.link()||!program.bind())return false;
    GLuint textures[2],fb,vao;gl->glGenTextures(2,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    for(u32 i=0;i<2;++i){gl->glBindTexture(GL_TEXTURE_2D,textures[i]);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D,0,i&&!nativeRGB?GL_RGBA16F:GL_RGBA8,width*(i?scale:1),height*(i?scale:1),0,GL_RGBA,GL_UNSIGNED_BYTE,i?nullptr:native.data());}
    gl->glBindTexture(GL_TEXTURE_2D,textures[0]);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[1],0);
    gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);program.setUniformValue("Source",0);if(nativeRGB)program.setUniformValue("AlphaSource",0);else{program.setUniformValue("uOutputSize",float(width*scale),float(height*scale));program.setUniformValue("uBilinear",bilinear);}
    gl->glViewport(0,0,width*scale,height*scale);gl->glDrawArrays(GL_TRIANGLES,0,3);
    pixels.resize(width*height*scale*scale);gl->glReadPixels(0,0,width*scale,height*scale,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
    const bool ok=gl->glGetError()==GL_NO_ERROR;gl->glDeleteTextures(2,textures);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return ok;
}
bool ReadArtCNN(const std::vector<u32>& native, std::vector<u32>& pixels,int width,int height,int scale,bool denoise)
{
    QSurfaceFormat format;
    format.setVersion(4, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;
    context.setFormat(format);
    if (!context.create())
    {
        std::puts("ArtCNN OpenGL comparison skipped: no compute context");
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
        QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR) + '/' + name + ".glsl");
        if (!file.open(QIODevice::ReadOnly)) return QByteArray {};
        auto shader = file.readAll();
        const auto start = shader.indexOf("#version");
        const auto end = shader.indexOf('\n', start);
        if (start < 0 || end < 0) return QByteArray {};
        const auto directive = shader.mid(start, end - start + 1);
        shader.remove(start, directive.size());
        shader.prepend(directive);
        return shader;
    };
    QOpenGLShaderProgram programs[11];
    const QString model = denoise ? "2DArtCNN_C4F16DN_" : "2DArtCNN_C4F16_";
    for (int i = 0; i < 11; ++i)
    {
        const bool compute = i >= 1 && i <= 8;
        const auto name = i == 0 ? QString("2DRGBAToYUVAFS") :
                          i <= 7 ? model + "Conv" + QString::number(i - 1) + "CS" :
                          i == 8 ? model + "DepthToSpaceCS" :
                          i == 9 ? QString("2DSpline36FS") : QString("2DArtCNN_YUVAToRGBA2xFS");
        auto& shader = programs[i];
        if (!compute && !shader.addShaderFromSourceCode(QOpenGLShader::Vertex,
            "#version 140\nsmooth out vec2 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
            "fTexcoord=p;gl_Position=vec4(p*2.-1.,0,1);}")) return false;
        if (!shader.addShaderFromSourceCode(compute ? QOpenGLShader::Compute : QOpenGLShader::Fragment, source(name)) ||
            !shader.link()) return false;
    }
    enum Texture { Native, YUVA, Conv0, Work0, Work1, Packed, Luma, Chroma, RGBA, Output, Count };
    GLuint textures[Count], fb, vao;
    gl->glGenTextures(Count, textures);
    gl->glGenFramebuffers(1, &fb);
    gl->glGenVertexArrays(1, &vao);
    for (int i = 0; i < Count; ++i)
    {
        const int factor = i == Output ? scale : i == Native || i == YUVA || i == Packed ? 1 : 2;
        gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, i == Native || i == Output ? GL_RGBA8 : GL_RGBA16F,
            width * factor, height * factor, 0, GL_RGBA, GL_UNSIGNED_BYTE, i == Native ? native.data() : nullptr);
    }
    gl->glBindFramebuffer(GL_FRAMEBUFFER, fb);
    gl->glBindVertexArray(vao);
    gl->glDisable(GL_DITHER);
    const auto bind = [&](int unit, Texture texture)
    {
        gl->glActiveTexture(GL_TEXTURE0 + unit);
        gl->glBindTexture(GL_TEXTURE_2D, textures[texture]);
    };
    const auto draw = [&](int program, Texture input, Texture target, int factor)
    {
        auto& shader = programs[program];
        shader.bind();
        shader.setUniformValue("Source", 0);
        shader.setUniformValue("uOutputSize", float(width * factor), float(height * factor));
        shader.setUniformValue("uSourceShift", 0.0f, 0.0f);
        bind(0, input);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[target], 0);
        gl->glViewport(0, 0, width * factor, height * factor);
        gl->glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    draw(0, Native, YUVA, 1);
    constexpr Texture inputs[] = {YUVA, Conv0, Work0, Work1, Work0, Work1, Work0, Packed};
    constexpr Texture targets[] = {Conv0, Work0, Work1, Work0, Work1, Work0, Packed, Luma};
    constexpr const char* names[] = {"LUMA", "conv2d", "conv2d_1", "conv2d_2", "conv2d_3", "conv2d_4", "conv2d_5", "conv2d_6"};
    for (int pass = 0; pass < 8; ++pass)
    {
        auto& shader = programs[pass + 1];
        shader.bind();
        shader.setUniformValue("LUMA_size", float(width), float(height));
        for (const char* name : names)
        {
            shader.setUniformValue((QByteArray(name) + "_raw").constData(), pass == 6 && !std::strcmp(name, "conv2d") ? 1 : 0);
            shader.setUniformValue((QByteArray(name) + "_mul").constData(), 1.0f);
        }
        bind(0, inputs[pass]);
        bind(1, Conv0);
        gl->glBindImageTexture(0, textures[targets[pass]], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        const int factor = pass == 7 ? 2 : 1;
        gl->glDispatchCompute((width * factor + 7) / 8, (height * factor + 7) / 8, 1);
        gl->glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    draw(9, YUVA, Chroma, 2);
    programs[10].bind();
    programs[10].setUniformValue("artcnn_luma", 1);
    programs[10].setUniformValue("uUseAlphaSource", 0);
    bind(1, Luma);
    draw(10, Chroma, scale == 2 ? Output : RGBA, 2);
    if (scale != 2) draw(9, RGBA, Output, scale);
    pixels.resize(width * height * scale * scale);
    gl->glReadPixels(0, 0, width * scale, height * scale, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    gl->glDeleteTextures(Count, textures);
    gl->glDeleteFramebuffers(1, &fb);
    gl->glDeleteVertexArrays(1, &vao);
    return gl->glGetError()==GL_NO_ERROR;
}
bool ReadNNEDI3(const std::vector<u32>& native,std::vector<u32>& pixels,int w,int h,int scale,bool alpha,bool nativeLayer=false,bool premultipliedRGB=false)
{
    QSurfaceFormat format;
    format.setVersion(4, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;
    context.setFormat(format);
    QOffscreenSurface surface;
    if (!context.create())
    {
        std::puts("NNEDI3 OpenGL comparison skipped: no compute context");
        return false;
    }
    surface.setFormat(context.format());
    surface.create();
    if (!context.makeCurrent(&surface))
        return Check(false, "NNEDI3 reference context becomes current");
    auto* gl = context.extraFunctions();
    gl->initializeOpenGLFunctions();
    const auto source = [](const char* name)
    {
        QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR) + '/' + name);
        if (!file.open(QIODevice::ReadOnly)) return QByteArray {};
        auto shader = file.readAll();
        const auto start = shader.indexOf("#version");
        const auto end = shader.indexOf('\n', start);
        if (start < 0 || end < 0) return QByteArray {};
        const auto directive = shader.mid(start, end - start + 1);
        shader.remove(start, directive.size());
        shader.prepend(directive);
        return shader;
    };
    QOpenGLShaderProgram vertical, horizontal, resolve;
    if (!Check(vertical.addShaderFromSourceCode(QOpenGLShader::Compute, source("2DNNEDI3_VerticalCS.glsl")) &&
               vertical.link() &&
               horizontal.addShaderFromSourceCode(QOpenGLShader::Compute, source("2DNNEDI3_HorizontalCS.glsl")) &&
               horizontal.link() &&
               resolve.addShaderFromSourceCode(QOpenGLShader::Vertex,
                   "#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
                   "gl_Position=vec4(p*2.-1.,0,1);}") &&
               resolve.addShaderFromSourceCode(QOpenGLShader::Fragment, source("2DSpline36FS.glsl")) &&
               resolve.link(), "OpenGL NNEDI3 reference kernels compile"))
        return false;

    const int width = w * scale, height = h * scale;
    GLuint textures[6], framebuffer, vao;
    gl->glGenTextures(6, textures);
    gl->glGenFramebuffers(1, &framebuffer);
    gl->glGenVertexArrays(1, &vao);
    const int widths[] = {w,w,w*2,w*2,w*4};
    const int heights[] = {h,h*2,h*2,h*4,h*4};
    for (int i = 0; i < 6; ++i)
    {
        gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, i == 0 || (i == 5 && !alpha) ? GL_RGBA8 : GL_RGBA16F,
                         i == 5 ? width : widths[i], i == 5 ? height : heights[i], 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, i == 0 ? native.data() : nullptr);
    }
    for (int pass = 0; pass < (scale >= 4 ? 4 : 2); ++pass)
    {
        auto& shader = pass & 1 ? horizontal : vertical;
        shader.bind();
        shader.setUniformValue("Source", 0);
        gl->glUniform2i(shader.uniformLocation("uSrcSize"), widths[pass], heights[pass]);
        gl->glUniform2i(shader.uniformLocation("uWorkOrigin"), 0, 0);
        shader.setUniformValue("uPredictAlpha", int(alpha||premultipliedRGB));
        shader.setUniformValue("uAlphaOnly", int(alpha));
        shader.setUniformValue("uBoundedCoverageAlpha", nativeLayer?0:1);
        shader.setUniformValue("uPremultiplyInput", int(premultipliedRGB&&pass==0));
        gl->glActiveTexture(GL_TEXTURE0);
        gl->glBindTexture(GL_TEXTURE_2D, textures[pass]);
        gl->glBindImageTexture(0, textures[pass + 1], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        gl->glDispatchCompute((widths[pass] + 7) / 8, (heights[pass] + 7) / 8, 1);
        gl->glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);

    }
    resolve.bind();
    resolve.setUniformValue("Source", 0);
    resolve.setUniformValue("uOutputSize", float(width), float(height));
    const float shift = scale >= 4 ? -1.5f : -0.5f;
    resolve.setUniformValue("uSourceShift", shift, shift);
    resolve.setUniformValue("uBoundedCoverageAlpha",nativeLayer?0:1);
    resolve.setUniformValue("uResolvePremultipliedRGB",premultipliedRGB);
    gl->glActiveTexture(GL_TEXTURE0);
    gl->glBindTexture(GL_TEXTURE_2D, textures[scale >= 4 ? 4 : 2]);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[5], 0);
    gl->glBindVertexArray(vao);
    gl->glDisable(GL_DITHER);
    gl->glViewport(0, 0, width, height);
    gl->glDrawArrays(GL_TRIANGLES, 0, 3);
    pixels.resize(width * height);
    if(alpha)
    {
        // Source masks remain RGBA16F in the compositor. Compare that field,
        // rather than implementation-specific glReadPixels float-to-byte conversion.
        std::vector<float> mask(width*height*4);
        gl->glReadPixels(0,0,width,height,GL_RGBA,GL_FLOAT,mask.data());
        for(u32 p=0;p<pixels.size();++p)pixels[p]=u32(std::lround(std::clamp(mask[p*4+3],0.0f,1.0f)*255.0f))<<24;
    }
    else gl->glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    gl->glDeleteVertexArrays(1, &vao);
    gl->glDeleteFramebuffers(1, &framebuffer);
    gl->glDeleteTextures(6, textures);
    return gl->glGetError()==GL_NO_ERROR;
}

bool PrepareWithGL(const std::vector<u32>& input,u32 width,u32 height,std::vector<u32>& output,u32 radius=1){
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    const auto read=[](const char* name){QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+'/'+name+".glsl");if(!file.open(QIODevice::ReadOnly))return QByteArray{};return file.readAll();};
    QByteArray code=read("2DTransparentRGBPadFS");code.replace("// SHARED_TRANSPARENT_RGB_PADDING",read("TransparentRGBPadding"));
    // GLSL requires the version directive before the license preamble on this driver.
    const auto version=code.indexOf("#version"),end=code.indexOf('\n',version);const auto directive=code.mid(version,end-version+1);code.remove(version,directive.size());code.prepend(directive);
    QOpenGLShaderProgram shader;
    if(!shader.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}")||
       !shader.addShaderFromSourceCode(QOpenGLShader::Fragment,code)||!shader.link())return false;
    GLuint textures[2],fb,vao;gl->glGenTextures(2,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    for(u32 i=0;i<2;++i){gl->glBindTexture(GL_TEXTURE_2D,textures[i]);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,i?nullptr:input.data());}
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[1],0);
    gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);gl->glViewport(0,0,width,height);shader.bind();shader.setUniformValue("Source",0);shader.setUniformValue("uPadRadius",int(radius));gl->glUniform2i(shader.uniformLocation("uSourceSize"),width,height);
    gl->glActiveTexture(GL_TEXTURE0);gl->glBindTexture(GL_TEXTURE_2D,textures[0]);gl->glDrawArrays(GL_TRIANGLES,0,3);
    output.resize(width*height);gl->glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,output.data());
    gl->glDeleteTextures(2,textures);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return gl->glGetError()==GL_NO_ERROR;
}
bool ModelBGGL(const std::vector<u32>& native,u32 width,u32 height,u32 scale,bool clamp,RendererSettings::GLScaleAlgorithm algorithm,std::vector<u32>& output,bool premultipliedRGB=false){
    if(algorithm==RendererSettings::GLScaleAlgorithm::CuNNy4x32){
        const auto swap=[](u32 c){return (c&0xFF00FF00u)|((c&255u)<<16u)|((c>>16u)&255u);};
        std::vector<u32> bgra(native.size());std::transform(native.begin(),native.end(),bgra.begin(),swap);
        if(!ReconstructBGWithGL(bgra,width,height,scale,clamp,output))return false;
        std::transform(output.begin(),output.end(),output.begin(),swap);return true;
    }
    const u32 pw=width+16,ph=height+16;std::vector<u32> padded(pw*ph),prepared,full;
    for(u32 y=0;y<ph;++y)for(u32 x=0;x<pw;++x){
        s32 sx=s32(x)-8,sy=s32(y)-8;if(clamp&&(sx<0||sy<0||sx>=s32(width)||sy>=s32(height)))continue;
        sx=(sx%s32(width)+width)%width;sy=(sy%s32(height)+height)%height;padded[y*pw+x]=native[sy*width+sx];
    }
    if(!PrepareWithGL(padded,pw,ph,prepared,CachedArtworkPaddingRadius(algorithm,true)))return false;
    const bool ok=(algorithm==RendererSettings::GLScaleAlgorithm::XBRZ||algorithm==RendererSettings::GLScaleAlgorithm::Spline36)?ReadArtworkFilter(prepared,full,pw,ph,scale,algorithm):algorithm==RendererSettings::GLScaleAlgorithm::NNEDI3?ReadNNEDI3(prepared,full,pw,ph,scale,false,false,premultipliedRGB):ReadArtCNN(prepared,full,pw,ph,scale,algorithm==RendererSettings::GLScaleAlgorithm::ArtCNNDN);
    if(!ok)return false;output.resize(width*height*scale*scale);
    for(u32 y=0;y<height*scale;++y)std::copy_n(full.data()+(y+8*scale)*pw*scale+8*scale,width*scale,output.data()+y*width*scale);
    return true;
}

#endif
struct Product {
    std::unique_ptr<VulkanNativeReconstruction> Model;
    Vulkan::Buffer Input,Output;
    u32 Width=0,Height=0;
    void RecordUploads(VkCommandBuffer command){
        vkCmdFillBuffer(command,Output.Handle,0,VK_WHOLE_SIZE,0xDEADBEEFu);
        const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
        Model->RecordSource(command,17,31,Width,Height);
    }
    VkDescriptorBufferInfo GetReconstructedInfo()const{return {Output.Handle,0,Output.Size};}
};
bool Cases(const Vulkan::Context& context,int scale,RendererSettings::GLScaleAlgorithm algorithm,bool alpha,u32 layers=1,bool nativeRGB=false,bool premultipliedRGB=false){
    const auto device=context.GetDevice();Product product;
    const auto cleanup=[&]{product.Model.reset();Vulkan::DestroyBuffer(device,product.Input);Vulkan::DestroyBuffer(device,product.Output);};
    if(!Vulkan::CreateHostBuffer(context,product.Input,(64*64*layers+17)*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
       !Vulkan::CreateDeviceBuffer(context,product.Output,(64*64*scale*scale*layers+64)*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT)){cleanup();return false;}
    VulkanReconstructionSource view{64,64,layers,true,alpha};view.NativeArtworkRGB=nativeRGB;view.PremultipliedRGB=premultipliedRGB;view.PreserveAlpha=premultipliedRGB;
    product.Model=VulkanNativeReconstruction::Create(context,scale,algorithm,view);
    if(!product.Model||!product.Model->Init({product.Input.Handle,0,product.Input.Size},(algorithm==RendererSettings::GLScaleAlgorithm::XBRZ||algorithm==RendererSettings::GLScaleAlgorithm::Spline36)?17:0,product.GetReconstructedInfo())){cleanup();return false;}
    bool ok=true;
    for(auto shape:{std::array<u32,2>{64,64},{23,19},{48,32},{23,19}}){
        product.Width=shape[0];product.Height=shape[1];const u32 plane=shape[0]*shape[1],count=plane*layers;
        std::vector<u32> native(count),actual,repeat;
        for(u32 layer=0;layer<layers;++layer)for(u32 y=0;y<shape[1];++y)for(u32 x=0;x<shape[0];++x){
            const bool opaque=(x+y*3)%11>2 && (x>2||y>3);
            const u32 a=opaque?255:0;
            native[layer*plane+y*shape[0]+x]=alpha?a*0x01010101u:((x*71+y*37+layer*31)&255)|(((x*23+y*89+layer*73)&255)<<8)|(((x*97+y*11+layer*17)&255)<<16)|(a<<24);
        }
        std::memcpy(static_cast<u32*>(product.Input.Mapped)+17,native.data(),count*4);
        if(!ReadReconstructedArtwork(context,product,31,count*scale*scale,actual)||
           !ReadReconstructedArtwork(context,product,31,count*scale*scale,repeat)||!Check(actual==repeat,"repeat view differs")){ok=false;break;}
        std::vector<u32> guarded;
        if(!ReadReconstructedArtwork(context,product,0,product.Output.Size/4,guarded)){ok=false;break;}
        if(!Check(std::all_of(guarded.begin(),guarded.begin()+31,[](u32 p){return p==0xDEADBEEF;})&&
            std::equal(actual.begin(),actual.end(),guarded.begin()+31)&&
            std::all_of(guarded.begin()+31+actual.size(),guarded.end(),[](u32 p){return p==0xDEADBEEF;}),"logical output exceeds bounded view")){ok=false;break;}
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> reference;
        for(u32 layer=0;layer<layers;++layer){
            std::vector<u32> input(native.begin()+layer*plane,native.begin()+(layer+1)*plane),output;
            if(!(nativeRGB?ReadSimpleCoverage(input,output,shape[0],shape[1],scale,false,true):(algorithm==RendererSettings::GLScaleAlgorithm::XBRZ||algorithm==RendererSettings::GLScaleAlgorithm::Spline36)?ReadArtworkFilter(input,output,shape[0],shape[1],scale,algorithm,alpha):algorithm==RendererSettings::GLScaleAlgorithm::NNEDI3?ReadNNEDI3(input,output,shape[0],shape[1],scale,alpha,false,premultipliedRGB):ReadArtCNN(input,output,shape[0],shape[1],scale,algorithm==RendererSettings::GLScaleAlgorithm::ArtCNNDN))){ok=false;break;}
            reference.insert(reference.end(),output.begin(),output.end());
        }
        if(!ok)break;
        if(nativeRGB&&!Check(actual==reference,"native cached RGBA differs from GL nearest copy")){ok=false;break;}
        u32 maximum=0,outside=0,support=0;
        if(premultipliedRGB){
            u32 alphaMaximum=0;
            for(u32 p=0;p<actual.size();++p){
                const u32 a=actual[p]>>24,b=reference[p]>>24;alphaMaximum=std::max(alphaMaximum,u32(std::abs(s32(a)-s32(b))));
                if(!Check(std::abs(s32(a)-s32(b))<=1&&((a>=128)==(b>=128)),"premultiplied NNEDI3 alpha or binary support differs from GL")){ok=false;break;}
            }
            if(!ok)break;
            std::printf("NNEDI3 premultiplied %ux %ux%u alpha8 max=%u; binary support exact\n",scale,shape[0],shape[1],alphaMaximum);
        }
        for(u32 p=0;p<actual.size();++p){
            for(u32 shift=alpha?24u:0u;shift< (alpha?32u:24u);shift+=8){
                const u32 error=std::abs(int((actual[p]>>shift)&255)-int((reference[p]>>shift)&255));
                maximum=std::max(maximum,error);outside+=error>1;
            }
            if(alpha&&((actual[p]>>24)>=128)!=((reference[p]>>24)>=128)){++support;std::printf("Alpha boundary xy=%u,%u GL=%u VK=%u\n",p/(1)%(shape[0]*scale),p/(shape[0]*scale),reference[p]>>24,actual[p]>>24);}
        }
        std::printf("Artwork %s alpha=%d %dx %ux%u: max8=%u outside-one=%u support-differences=%u\n",VulkanNativeReconstruction::Name(algorithm),alpha,scale,shape[0],shape[1],maximum,outside,support);
        if(!Check(!outside&&!support,"model exceeds existing one-channel-level bound")){ok=false;break;}
#endif
    }
    cleanup();return ok;
}
bool BackgroundRoles(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm){
    using Alpha=RendererSettings::AffineAlphaReconstruction;
    VulkanBitmapSources cache(context,[]{return true;},scale,true,algorithm,true,Alpha::Bilinear,true);
    constexpr u32 width=128,height=128;const u32 pixels=width*height*scale*scale;
    NonStupidBitField<1024> all(0,1024);std::vector<u8> bytes(512*1024);
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
        const u16 color=((x*7+y*3)&31)|(((x/3+y*11)&31)<<5)|(((x*13+y/5)&31)<<10)|((x+y)%7?0x8000:0);
        std::memcpy(bytes.data()+2*(y*width+x),&color,2);
    }
    cache.BeginLine(0);cache.ObserveMemory(0,bytes.data(),bytes.size(),all);
    const ExtendedBitmapLayout layout{width,height,7,0};const u32 source=cache.Find(0,layout);
    VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),all);BitmapArtworkSnapshot snapshot;
    if(!snapshot.Decode(layout,memory))return false;
    std::vector<u32> rgba(width*height);
    for(u32 p=0;p<rgba.size();++p){const u32 c=EncodeNativeArtworkColor(snapshot.GetPixels()[p]);rgba[p]=c&0xFF000000u;
        for(u32 shift:{0u,8u,16u}){const u32 v=(c>>shift)&255u;rgba[p]|=((v&63u)*4u+(v>>6u))<<shift;}}
    u64 expected=0;
    for(bool clamp:{false,true}){
        const u32 native=cache.RequestReconstruction(source,clamp),model=cache.RequestReconstruction(source,clamp,~0u,true);
        if(!Check(native!=~0u&&model!=~0u&&native!=model,"native/companion RGB policies alias one product"))return false;
        cache.RecordRow(clamp?1:0,{source});cache.RetainReconstruction(clamp?1:0,source,clamp);
        cache.RetainReconstruction(clamp?1:0,source,clamp,~0u,true);
        std::vector<u32> ordinary,affine,again;
        if(!ReadReconstructedArtwork(context,cache,native,pixels,affine)||!ReadReconstructedArtwork(context,cache,model,pixels,ordinary))return false;
        expected+=2;if(!Check(cache.GetReconstructionCount()==expected,"RGB roles must share the revision/product inference ledger"))return false;
        u32 changes=0;for(u32 p=0;p<pixels;++p){changes+=(affine[p]&0xFFFFFFu)!=(ordinary[p]&0xFFFFFFu);
            if(!Check((affine[p]>>24)==(ordinary[p]>>24),"RGB role changes independent Bilinear coverage"))return false;}
        if(!Check(changes>0,"ordinary companion RGB still inherits artwork-off nearest reconstruction"))return false;
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> gl;if(!ModelBGGL(rgba,width,height,scale,clamp,algorithm,gl))return false;
        for(u32 p=0;p<pixels;++p)for(u32 shift:{0u,8u,16u})
            if(!Check(std::abs(s32(((ordinary[p]>>shift)&255u)>>2)-s32(((gl[p]>>shift)&255u)>>2))<=1,
                "companion RGB differs from the actual GL screen model"))return false;
#endif
        if(!ReadReconstructedArtwork(context,cache,native,pixels,again)||!Check(again==affine,"companion workspace changes retained affine RGB"))return false;
        if(!Check(cache.RequestReconstruction(source,clamp)==native&&cache.RequestReconstruction(source,clamp,~0u,true)==model,
            "RGB role A/B/A loses stable source product identities")||!ReadReconstructedArtwork(context,cache,model,pixels,again)||
            !Check(again==ordinary&&cache.GetReconstructionCount()==expected,"warm RGB role reruns reconstruction"))return false;
    }
    std::printf("BG RGB roles %ux model=%s: GL screen RGB, independent Bilinear coverage, stable pinned products and warm A/B/A pass\n",scale,VulkanNativeReconstruction::Name(algorithm));
    return true;
}
bool Backgrounds(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm){
    auto cache=std::make_unique<VulkanBitmapSources>(context,[]{return true;},scale,true,algorithm);
    std::vector<u8> bytes(512*1024);NonStupidBitField<1024> all(0,1024);u64 count=0;
    for(auto shape:{std::array<u32,2>{128,128},{256,256},{512,256},{128,128}}){
        const u32 width=shape[0],height=shape[1];std::vector<u32> source(width*height);
        for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
            const u16 color=u16(((x*7+y*3)&31)|(((x/3+y*11)&31)<<5)|(((x*13+y/5)&31)<<10)|(((x+y)%17)?0x8000:0));
            std::memcpy(bytes.data()+2*(y*width+x),&color,2);
        }
        cache->BeginLine(0);cache->ObserveMemory(0,bytes.data(),bytes.size(),all);
        const ExtendedBitmapLayout layout{width,height,width==128?7u:width==256?8u:9u,0};const u32 base=cache->Find(0,layout);
        VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),all);BitmapArtworkSnapshot snapshot;if(!snapshot.Decode(layout,memory))return false;
        for(u32 p=0;p<source.size();++p){
            const u32 native=EncodeNativeArtworkColor(snapshot.GetPixels()[p]);source[p]=native&0xFF000000u;
            for(u32 shift:{0u,8u,16u}){const u32 c=(native>>shift)&255;source[p]|=((c&63)*4+(c>>6))<<shift;}
        }
        for(bool clamp:{false,true}){
            const u32 product=cache->RequestReconstruction(base,clamp);std::vector<u32> actual,repeat;
            if(!Check(product!=VulkanBitmapSources::NoSource,"full-map source allocation")||!ReadReconstructedArtwork(context,*cache,product,width*height*scale*scale,actual))return false;
            // Returning to a still-resident earlier revision is a cache hit.
            const u64 now=cache->GetReconstructionCount();if(!Check(now==count||now==count+1,"unexpected inference count"))return false;count=now;
#ifdef OGLRENDERER_ENABLED
            std::vector<u32> reference;if(!ModelBGGL(source,width,height,scale,clamp,algorithm,reference))return false;
            u32 maximum=0;for(u32 p=0;p<actual.size();++p)for(u32 shift:{0u,8u,16u})maximum=std::max(maximum,u32(std::abs(int(((actual[p]>>shift)&255)>>2)-int(((reference[p]>>shift)&255)>>2))));
            std::printf("BG model %s %ux %ux%u clamp=%d: max RGB6=%u\n",VulkanNativeReconstruction::Name(algorithm),scale,width,height,clamp,maximum);
            if(!Check(maximum<=1,"full-map model differs by more than one RGB6 level"))return false;
#endif
            if(!Check(cache->RequestReconstruction(base,clamp)==product,"warm source address")||!ReadReconstructedArtwork(context,*cache,product,actual.size(),repeat)||
                !Check(repeat==actual&&cache->GetReconstructionCount()==count,"warm inference repeat"))return false;
        }
    }
    return true;
}

#ifdef OGLRENDERER_ENABLED
bool ReadCoverage(const std::vector<u32>& mask,std::vector<u32>& output,u32 width,u32 height,u32 scale,RendererSettings::AffineAlphaReconstruction algorithm){
    using Alpha=RendererSettings::AffineAlphaReconstruction;
    if(algorithm==Alpha::NativeMask||algorithm==Alpha::Bilinear)return ReadSimpleCoverage(mask,output,width,height,scale,algorithm==Alpha::Bilinear);
    return algorithm==Alpha::NNEDI3?ReadNNEDI3(mask,output,width,height,scale,true):
        ReadArtworkFilter(mask,output,width,height,scale,algorithm==Alpha::XBRZ?RendererSettings::GLScaleAlgorithm::XBRZ:RendererSettings::GLScaleAlgorithm::Spline36,true);
}
#endif
bool BackgroundNeuralMasks(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,bool premultipliedRGB=false,bool strictBinary=false)
{
    auto cache=std::make_unique<VulkanBitmapSources>(context,[]{return true;},scale,true,algorithm,true,maskAlgorithm,false,premultipliedRGB);
    auto colors=std::make_unique<VulkanBitmapSources>(context,[]{return true;},scale,false,algorithm);
    NonStupidBitField<1024> all(0,1024);std::vector<u8> bytes(512*1024);u32 maxAlpha=0;u64 binaryDifferences=0;u64 checked=0;
    for(auto extent:{std::array<u32,2>{128,128},{256,256},{512,256},{128,128}}){
        const auto [width,height]=extent;
        for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
            const bool opacity=(x+y*3)%11<5||(x>=31&&x<97&&y>=41&&y<109);
            const u16 color=u16(((x*7+y*3)&31)|(((x/3+y*11)&31)<<5)|(((x*13+y/5)&31)<<10)|(opacity?0x8000:0));
            std::memcpy(bytes.data()+2*(y*width+x),&color,2);
        }
        cache->BeginLine(0);colors->BeginLine(0);
        cache->ObserveMemory(0,bytes.data(),bytes.size(),all);colors->ObserveMemory(0,bytes.data(),bytes.size(),all);
        const ExtendedBitmapLayout layout{width,height,width==128?7u:width==256?8u:9u,0};
        const u32 base=cache->Find(0,layout),colorBase=colors->Find(0,layout);
        VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),all);BitmapArtworkSnapshot decoded;
        if(!Check(decoded.Decode(layout,memory),"mask test requires a supported DS bitmap layout"))return false;
        for(bool clamp:{false,true}){
            const u32 product=cache->RequestReconstruction(base,clamp),colorProduct=colors->RequestReconstruction(colorBase,clamp);
            std::vector<u32> actual,referenceRGB,repeat;
            if(!Check(product!=VulkanBitmapSources::NoSource,"neural mask product allocation")||
                !ReadReconstructedArtwork(context,*cache,product,width*height*scale*scale,actual)||
                !ReadReconstructedArtwork(context,*colors,colorProduct,actual.size(),referenceRGB))return false;
#ifdef OGLRENDERER_ENABLED
            const u32 pw=width+16,ph=height+16;std::vector<u32> mask(pw*ph),reference;
            for(u32 y=0;y<ph;++y)for(u32 x=0;x<pw;++x){
                s32 sx=s32(x)-8,sy=s32(y)-8;
                if(clamp&&(sx<0||sy<0||sx>=s32(width)||sy>=s32(height)))continue;
                sx=(sx%s32(width)+width)%width;sy=(sy%s32(height)+height)%height;
                mask[y*pw+x]=(decoded.GetPixels()[sy*width+sx]>>24)?0xFFFFFFFFu:0;
            }
            if(!ReadCoverage(mask,reference,pw,ph,scale,maskAlgorithm))return false;
            if(premultipliedRGB){
                std::vector<u32> rgba(width*height);
                for(u32 p=0;p<rgba.size();++p){const u32 native=EncodeNativeArtworkColor(decoded.GetPixels()[p]);rgba[p]=native&0xFF000000u;
                    for(u32 shift:{0u,8u,16u}){const u32 c=(native>>shift)&255u;rgba[p]|=((c&63u)*4u+(c>>6u))<<shift;}}
                if(!ModelBGGL(rgba,width,height,scale,clamp,algorithm,referenceRGB,true))return false;
            }
#endif
            for(u32 y=0;y<height*scale;++y)for(u32 x=0;x<width*scale;++x){
                const u32 p=y*width*scale+x;
                if(!premultipliedRGB){if(!Check((actual[p]&0x00FFFFFFu)==(referenceRGB[p]&0x00FFFFFFu),"mask reconstruction changes cached RGB"))return false;}
#ifdef OGLRENDERER_ENABLED
                else for(u32 shift:{0u,8u,16u})if(!Check(std::abs(s32(((actual[p]>>shift)&255u)>>2)-s32(((referenceRGB[p]>>shift)&255u)>>2))<=1,"premultiplied BG source differs from GL RGB6"))return false;
#endif
#ifdef OGLRENDERER_ENABLED
                const u32 a=actual[p]>>24,b=premultipliedRGB?referenceRGB[p]>>24:reference[(y+8*scale)*pw*scale+x+8*scale]>>24;
                maxAlpha=std::max(maxAlpha,u32(std::abs(s32(a)-s32(b))));binaryDifferences+=(a>=128)!=(b>=128);
                if(!Check(std::abs(s32(a)-s32(b))<=1&&((premultipliedRGB&&!strictBinary)||((a>=128)==(b>=128))),"independent mask differs from GL bytes or binary contour")){std::fprintf(stderr,"BG mask scale=%u extent=%ux%u clamp=%d xy=%u,%u GL=%u VK=%u premult=%d\n",scale,width,height,clamp,x,y,b,a,premultipliedRGB);return false;}
#endif
                ++checked;
            }
            const u64 count=cache->GetReconstructionCount();
            if(!Check(cache->RequestReconstruction(base,clamp)==product,"neural mask warm address")||
                !ReadReconstructedArtwork(context,*cache,product,actual.size(),repeat)||
                !Check(repeat==actual&&cache->GetReconstructionCount()==count,"neural mask warm rerun or overwrite"))return false;
        }
    }
    if(premultipliedRGB)std::printf("Premultiplied fractional alpha: %llu half-threshold diagnostic differences\n",static_cast<unsigned long long>(binaryDifferences));
    std::printf("BG independent mask %s %ux: %llu pixels, max alpha8=%u; qualified coverage/RGB/warm reuse/growth passed\n",
        VulkanNativeReconstruction::Name(algorithm),scale,static_cast<unsigned long long>(checked),maxAlpha);
    return true;
}

bool WorkspaceRollback(const Vulkan::Context& context,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3)
{
    Vulkan::Buffer native;
    if(!Vulkan::CreateHostBuffer(context,native,128*128*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    std::fill_n(static_cast<u32*>(native.Mapped),128*128,0xFF030201u);
    bool ok=false;
    {
        VulkanBGReconstruction model(context,2,neuralMask,RendererSettings::GLScaleAlgorithm::NNEDI3,neuralMask,maskAlgorithm);
        struct Product {
            VulkanBGReconstruction& Model;
            void RecordUploads(VkCommandBuffer cmd){Model.Record(cmd,0,0,128,128,true);}
            VkDescriptorBufferInfo GetReconstructedInfo(){return Model.GetInfo();}
        } product{model};
        std::vector<u32> original,afterFailure,afterGrowth;
        ok=model.Init({native.Handle,0,native.Size})&&model.EnsureExtent(128,128)&&
            ReadReconstructedArtwork(context,product,0,256*256,original)&&
            Check(!model.EnsureExtent(2048,128)&&!model.EnsureExtent(2048,128),"unsupported workspace must not be admitted")&&
            Check(!model.NeedsExtent(128,128),"failed growth retires the working extent")&&
            ReadReconstructedArtwork(context,product,0,256*256,afterFailure)&&Check(afterFailure==original,"failed growth changes the working source")&&
            model.EnsureExtent(256,256)&&ReadReconstructedArtwork(context,product,0,256*256,afterGrowth)&&
            Check(afterGrowth==original,"smaller logical map changes after workspace growth");
    }
    Vulkan::DestroyBuffer(context.GetDevice(),native);
    if(ok)std::puts("BG workspace: rejected growth retains byte-exact output; later growth and smaller logical reuse pass");
    return ok;
}

}
#ifdef OGLRENDERER_ENABLED
bool ReconstructOrdinaryOBJCuNNyWithGL(const std::vector<u32>& rgba,u32 scale,std::vector<u32>& pixels);
bool ReconstructResolvedOBJWithGL(const std::vector<u32>& rgba,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,
    RendererSettings::AffineAlphaReconstruction alpha,std::vector<u32>& output,bool premultipliedRGB)
{
    std::vector<u32> prepared,coverage;
    if(!PrepareWithGL(rgba,256,192,prepared,CachedArtworkPaddingRadius(algorithm)))return false;
    bool ok;
    if(algorithm==RendererSettings::GLScaleAlgorithm::CuNNy4x32)ok=ReconstructOrdinaryOBJCuNNyWithGL(rgba,scale,output);
    else if(algorithm==RendererSettings::GLScaleAlgorithm::Spline36||algorithm==RendererSettings::GLScaleAlgorithm::XBRZ)
        ok=ReadArtworkFilter(prepared,output,256,192,scale,algorithm);
    else if(algorithm==RendererSettings::GLScaleAlgorithm::NNEDI3)ok=ReadNNEDI3(prepared,output,256,192,scale,false,false,premultipliedRGB);
    else ok=ReadArtCNN(prepared,output,256,192,scale,algorithm==RendererSettings::GLScaleAlgorithm::ArtCNNDN);
    if(!ok)return false;
    if(!premultipliedRGB){
        // Production GL reconstructs a binary mask, not the artwork RGB;
        // xBRZ's classifier must see the same black/white RGB signal too.
        std::vector<u32> binary(rgba.size());
        for(u32 p=0;p<rgba.size();++p)binary[p]=(rgba[p]>>24)?0xFFFFFFFFu:0u;
        if(!ReadCoverage(binary,coverage,256,192,scale,alpha))return false;
        for(u32 p=0;p<output.size();++p)output[p]=(output[p]&0x00FFFFFFu)|(coverage[p]&0xFF000000u);
    }
    return true;
}
bool ReconstructArtworkCoverageWithGL(const std::vector<u32>& mask,u32 width,u32 height,u32 scale,
    RendererSettings::AffineAlphaReconstruction algorithm,std::vector<u32>& output)
{return ReadCoverage(mask,output,width,height,scale,algorithm);}

bool ReconstructNativeLayerModelWithGL(const std::vector<u32>& native,u32 width,u32 height,u32 scale,
    RendererSettings::GLScaleAlgorithm algorithm,std::vector<u32>& output)
{
    if(algorithm==RendererSettings::GLScaleAlgorithm::NNEDI3)return ReadNNEDI3(native,output,width,height,scale,false,true);
    if(algorithm==RendererSettings::GLScaleAlgorithm::XBRZ||algorithm==RendererSettings::GLScaleAlgorithm::Spline36)return ReadArtworkFilter(native,output,width,height,scale,algorithm);
    return ReadArtCNN(native,output,width,height,scale,algorithm==RendererSettings::GLScaleAlgorithm::ArtCNNDN);
}
bool ReconstructOBJModelWithGL(const std::vector<u32>& native,u32 width,u32 height,u32 scale,
    RendererSettings::GLScaleAlgorithm algorithm,std::vector<u32>& output,bool premultipliedRGB)
{
    const u32 extent=OBJReconstructionExtent(width,height);
    std::vector<u32> rgba(native.size()),prepared;
    for(u32 p=0;p<native.size();++p)rgba[p]=(native[p]&0xFF00FF00u)|((native[p]&255u)<<16u)|((native[p]>>16u)&255u);
    // The cleared workspace contains no present samples outside the decoded
    // source; use the production model-dependent hidden-RGB footprint.
    if(!PrepareWithGL(rgba,extent,extent,prepared,CachedArtworkPaddingRadius(algorithm)))return false;
    const bool ok=(algorithm==RendererSettings::GLScaleAlgorithm::XBRZ||algorithm==RendererSettings::GLScaleAlgorithm::Spline36)?ReadArtworkFilter(prepared,output,extent,extent,scale,algorithm):algorithm==RendererSettings::GLScaleAlgorithm::NNEDI3?ReadNNEDI3(prepared,output,extent,extent,scale,false,false,premultipliedRGB):
        ReadArtCNN(prepared,output,extent,extent,scale,algorithm==RendererSettings::GLScaleAlgorithm::ArtCNNDN);
    for(u32& color:output)color=(color&0xFF00FF00u)|((color&255u)<<16u)|((color>>16u)&255u);
    return ok;
}
#endif
int RunVulkanArtworkModelTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-artwork-models";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(!WorkspaceRollback(context)||!WorkspaceRollback(context,true))return 1;
    for(u32 scale:{2u,4u})for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3})
        if(!BackgroundNeuralMasks(context,scale,model))return 1;
    for(int scale:{2,4})for(auto algorithm:{RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN}){
        if(!Cases(context,scale,algorithm,false)||!Backgrounds(context,scale,algorithm))return 1;
        if(algorithm==RendererSettings::GLScaleAlgorithm::NNEDI3&&!Cases(context,scale,algorithm,true))return 1;
    }
    return 0;
}

int RunVulkanXBRZArtworkTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-xbrz-artwork";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!Cases(context,scale,RendererSettings::GLScaleAlgorithm::XBRZ,false)||
        !Cases(context,scale,RendererSettings::GLScaleAlgorithm::XBRZ,false,2)||
        !Backgrounds(context,scale,RendererSettings::GLScaleAlgorithm::XBRZ)||
        !BackgroundNeuralMasks(context,scale,RendererSettings::GLScaleAlgorithm::XBRZ))return 1;
    return 0;
}

int RunVulkanXBRZMaskTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-xbrz-masks";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(!WorkspaceRollback(context,true,RendererSettings::AffineAlphaReconstruction::XBRZ))return 1;
    for(u32 scale:{2u,4u})for(auto rgb:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3})
        if(!BackgroundNeuralMasks(context,scale,rgb,RendererSettings::AffineAlphaReconstruction::XBRZ))return 1;
    return 0;
}

int RunVulkanSplineArtworkTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-spline-artwork";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!Cases(context,scale,RendererSettings::GLScaleAlgorithm::Spline36,false)||
        !Cases(context,scale,RendererSettings::GLScaleAlgorithm::Spline36,false,2)||
        !Backgrounds(context,scale,RendererSettings::GLScaleAlgorithm::Spline36))return 1;
    return 0;
}

int RunVulkanSplineMaskTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-spline-masks";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(!WorkspaceRollback(context,true,RendererSettings::AffineAlphaReconstruction::Spline36))return 1;
    for(u32 scale:{2u,4u}){
        if(!Cases(context,scale,RendererSettings::GLScaleAlgorithm::Spline36,true)||
            !Cases(context,scale,RendererSettings::GLScaleAlgorithm::Spline36,true,2))return 1;
        for(auto rgb:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3})
            if(!BackgroundNeuralMasks(context,scale,rgb,RendererSettings::AffineAlphaReconstruction::Spline36))return 1;
    }
    return 0;
}

int RunVulkanSimpleMaskTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-simple-masks";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(auto alpha:{RendererSettings::AffineAlphaReconstruction::NativeMask,RendererSettings::AffineAlphaReconstruction::Bilinear}){
        if(!WorkspaceRollback(context,true,alpha))return 1;
        for(u32 scale:{2u,4u})if(!BackgroundNeuralMasks(context,scale,RendererSettings::GLScaleAlgorithm::NNEDI3,alpha))return 1;
    }
    return 0;
}

int RunVulkanNativeArtworkRGBTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-native-artwork-rgb";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!Cases(context,scale,RendererSettings::GLScaleAlgorithm::XBRZ,false,2,true))return 1;
    return 0;
}
int RunVulkanBackgroundRGBRoleTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-rgb-roles";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    using A=RendererSettings::GLScaleAlgorithm;
    for(u32 scale:{2u,4u})for(auto model:{A::Spline36,A::CuNNy4x32,A::NNEDI3,A::ArtCNN,A::ArtCNNDN,A::XBRZ})
        if(!BackgroundRoles(context,scale,model))return 1;
    return 0;
}

int RunVulkanPremultipliedArtworkTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-premultiplied-artwork";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!Cases(context,scale,RendererSettings::GLScaleAlgorithm::NNEDI3,false,1,false,true))return 1;
    return 0;
}

int RunVulkanPremultipliedBGTests(bool strictBinary){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-premultiplied-bg";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!BackgroundNeuralMasks(context,scale,RendererSettings::GLScaleAlgorithm::NNEDI3,
        RendererSettings::AffineAlphaReconstruction::NNEDI3,true,strictBinary))return 1;
    return 0;
}
