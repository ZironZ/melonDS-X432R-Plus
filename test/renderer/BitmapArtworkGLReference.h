// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "NativeArtworkColor.h"
#ifdef OGLRENDERER_ENABLED
#include "BGSourceShader.h"
// Production BG source prepass and BG2 affine transform. Filtered comparisons
// use the frozen compositor by default, independently of the shared extraction.
template<typename Transform>
inline bool BitmapArtworkGLReference(const std::vector<u8>& bytes, const ExtendedBitmapLayout& layout,
    const Transform& row, u32 scale, std::vector<u32>& sampled, const u16* palette = nullptr,
    const TiledBGSourceLayout* tiled = nullptr, bool filtered = false, bool noWrapTaps = true,
    bool frozenFilter = true, std::vector<float>* beforeQuantization = nullptr)
{
    QSurfaceFormat format; format.setVersion(4,3); format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context; context.setFormat(format); if (!context.create()) return false;
    QOffscreenSurface surface; surface.setFormat(context.format()); surface.create();
    if (!context.makeCurrent(&surface)) return false;
    auto* gl = context.extraFunctions(); gl->initializeOpenGLFunctions();
    QFile vs(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DLayerPreVS.glsl");
    QFile fs(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DLayerPreFS.glsl");
    QFile compositor(filtered && frozenFilter ? QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/../../test/renderer/reference/2DCompositorFS-before-shared-source-spline.glsl" :
        QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DCompositorFS.glsl");
    if (!vs.open(QIODevice::ReadOnly) || !fs.open(QIODevice::ReadOnly) || !compositor.open(QIODevice::ReadOnly)) return false;
    QOpenGLShaderProgram source;
    auto sourceFragment = QByteArray::fromStdString(WithBGSourceTexel(fs.readAll().toStdString()));
    sourceFragment.replace("#version 140", "#version 430");
    sourceFragment.replace("out vec4 oColor;", "layout(location=0) out vec4 oColor;");
    sourceFragment.replace("out vec4 oMeta;", "layout(location=1) out vec4 oMeta;");
    if (!source.addShaderFromSourceCode(QOpenGLShader::Vertex,vs.readAll()) ||
        !source.addShaderFromSourceCode(QOpenGLShader::Fragment,sourceFragment)) return false;
    source.bindAttributeLocation("vPosition",0);
    if (!source.link() || !source.bind()) return false;
    GLuint textures[5], buffers[2], vao, fb;
    gl->glGenTextures(5,textures); gl->glGenBuffers(2,buffers); gl->glGenVertexArrays(1,&vao);
    gl->glGenFramebuffers(1,&fb); gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    gl->glBindVertexArray(vao);
    const float vertices[] = {0,0, 1,0, 0,1, 0,1, 1,0, 1,1};
    gl->glBindBuffer(GL_ARRAY_BUFFER,buffers[0]); gl->glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    gl->glEnableVertexAttribArray(0); gl->glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,0,nullptr);
    std::array<s32,4+8*4> config {};
    config[0] = s32(bytes.size()/1024-1);
    config[4] = layout.Width; config[5] = layout.Height; config[6] = palette ? 4 : 5; config[9] = layout.MapOffset;
    if (tiled) { config[6]=tiled->Type; config[7]=tiled->PalOffset; config[8]=tiled->TileOffset; }
    gl->glBindBuffer(GL_UNIFORM_BUFFER,buffers[1]); gl->glBufferData(GL_UNIFORM_BUFFER,sizeof(config),config.data(),GL_STATIC_DRAW);
    gl->glBindBufferBase(GL_UNIFORM_BUFFER,0,buffers[1]);
    gl->glUniformBlockBinding(source.programId(),gl->glGetUniformBlockIndex(source.programId(),"ubBGConfig"),0);
    source.setUniformValue("uCurBG",0); source.setUniformValue("VRAMTex",0); source.setUniformValue("PalTex",4);
    gl->glActiveTexture(GL_TEXTURE4); gl->glBindTexture(GL_TEXTURE_2D,textures[4]);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    const u32 paletteRows = tiled && tiled->PalOffset ? 65 : 1;
    std::vector<float> colors(256*paletteRows*4);
    if (palette) for (u32 i=0;i<256*paletteRows;++i)
    {
        colors[i*4]=(palette[i]&31)/31.f; colors[i*4+1]=((palette[i]>>5)&31)/31.f;
        colors[i*4+2]=((palette[i]>>10)&31)/31.f; colors[i*4+3]=float(palette[i]>>15);
    }
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32F,256,paletteRows,0,GL_RGBA,GL_FLOAT,colors.data());
    gl->glActiveTexture(GL_TEXTURE0); gl->glBindTexture(GL_TEXTURE_2D,textures[0]);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_R8UI,1024,bytes.size()/1024,0,GL_RED_INTEGER,GL_UNSIGNED_BYTE,bytes.data());
    gl->glActiveTexture(GL_TEXTURE1); gl->glBindTexture(GL_TEXTURE_2D,textures[1]);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,row.Wrap?GL_REPEAT:filtered?GL_CLAMP_TO_BORDER:GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,row.Wrap?GL_REPEAT:filtered?GL_CLAMP_TO_BORDER:GL_CLAMP_TO_EDGE);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,layout.Width,layout.Height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[1],0);
    gl->glViewport(0,0,layout.Width,layout.Height); gl->glDrawArrays(GL_TRIANGLES,0,6);
    std::vector<u8> decoded(layout.Width*layout.Height*4);
    gl->glReadPixels(0,0,layout.Width,layout.Height,GL_RGBA,GL_UNSIGNED_BYTE,decoded.data());
    TiledBGArtworkSnapshot tiledSource;
    if (tiled)
    {
        VRAMUploadSnapshot memory;
        NonStupidBitField<1024> dirty(0,bytes.size()/512);
        memory.Observe(bytes.data(),u32(bytes.size()),dirty);
        if (!tiledSource.Decode(*tiled,memory,palette,256*paletteRows,1)) return false;
    }
    for (u32 p=0;p<layout.Width*layout.Height;++p)
    {
        u32 color=decoded[p*4+3]?0xFF000000u:0;
        for (u32 c=0;c<3;++c) color|=u32(decoded[p*4+c]*63.f/255.f+0.5f)<<(c*8);
        const u32 index=bytes[(layout.MapOffset+p)&(bytes.size()-1)];
        const u32 expected=tiled ? tiledSource.GetPixels()[p] : palette ? PackBGOBJColor(palette[index],0)|(index?0xFF000000u:0u) :
            ReadDirectBitmapColor(bytes.data(),layout.MapOffset+p*2,u32(bytes.size()-1));
        if (color!=expected) return false;
        if (filtered) for (u32 c=0;c<3;++c)
        {
            const u32 encoded=EncodeNativeArtworkColor(expected), value=(encoded>>(c*8))&255;
            if (decoded[p*4+c]!=((value&63)*4+(value>>6))) return false;
        }
    }
    auto original=compositor.readAll(); original.replace("\r\n","\n");
    if (filtered && !frozenFilter)
    {
        QFile weights(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/Spline36Weights.glsl"), filter(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/BGSourceSpline36.glsl"), coverage(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/BGSourceCoverage.glsl");
        if (!weights.open(QIODevice::ReadOnly)||!filter.open(QIODevice::ReadOnly)||!coverage.open(QIODevice::ReadOnly)) return false;
        original.replace("// SHARED_BG_SOURCE_SPLINE36",weights.readAll()+filter.readAll()+coverage.readAll());
    }
    const auto begin=original.indexOf("vec4 BG2CalcAndFetch(");
    const auto end=original.indexOf("vec4 BG3CalcAndFetch(",begin);
    if (begin<0 || end<0) return false;
    QByteArray fragment=R"(#version 430
uniform sampler2D sourceTex;
uniform sampler2DArray Capture128Tex, Capture256Tex;
uniform ivec2 origin, extent;
uniform ivec4 matrix;
uniform int scale, wrap;
uniform bool uLayerFilterNoWrap;
#ifdef PRODUCTION_BG_COORDINATES
smooth in vec4 fTexcoord;
#endif
const bool uBilinearAffineBGPresentation=false;
const int uScaleFactor=1;
#ifdef FROZEN_BG_TRANSFORM
#define Offset ivec2
#else
#define Offset ivec4
#endif
struct Scanline { Offset BGOffset[4]; ivec4 BGRotscale[2]; bvec4 BGMosaicEnable; };
struct BGConfig { int Type, MapOffset, TileOffset; ivec2 Size; bool Clamp; };
Scanline uScanline[1]; BGConfig uBGConfig[4]; int MosaicX=0;
vec4 BG2FetchFiltered(vec2 p,int line){
 if(wrap==0&&(any(lessThan(p,vec2(0)))||any(greaterThanEqual(p,vec2(extent)))))return vec4(0);
 return texture(sourceTex,p/vec2(extent));
}
layout(location=0) out vec4 color;
)";
    if (filtered)
    {
        const auto fbegin=original.indexOf("float Spline36Weight(");
        const auto coverage=original.indexOf("// BEGIN_SHARED_BG_COVERAGE",fbegin);
        const auto fend=coverage>=0?coverage:original.indexOf("ivec2 ResolveEnhancedLayerTexel(",fbegin);
        if (fbegin<0||fend<0) return false;
        const auto stub=fragment.indexOf("vec4 BG2FetchFiltered(");
        const auto stubEnd=fragment.indexOf("layout(location=0)",stub);
        auto body=original.mid(fbegin,fend-fbegin);
        if (!frozenFilter) { const auto guard=body.indexOf("#endif"); if(guard<0)return false; body.remove(guard,6); }
        fragment.replace(stub,stubEnd-stub,body+
            "\nvec4 BG2FetchFiltered(vec2 p,int line){return FetchLayerSpline36(sourceTex,p,extent,wrap==0,false,false,vec3(0));}\n");
    }
    // Current compositors keep the affine transform in a shared function.
    // Frozen shaders still contain the transform inside BG2CalcAndFetch.
    const auto affine=original.indexOf("vec2 AffineBGPosition(");
    if (affine>=0) {
        const auto close=original.indexOf("\n}",affine);
        if (close<0 || close>begin) return false;
        fragment+=original.mid(affine,close+2-affine)+"\n";
    } else fragment.replace("#version 430","#version 430\n#define FROZEN_BG_TRANSFORM");
    fragment+=original.mid(begin,end-begin);
    fragment+=R"(
void main(){
#ifdef PRODUCTION_BG_COORDINATES
 uScanline[0].BGOffset[2]=Offset(ivec4(origin+matrix.yw*int(floor(fTexcoord.y)),0,0));
#else
 uScanline[0].BGOffset[2]=Offset(ivec4(origin+matrix.yw*int(floor(gl_FragCoord.y/float(scale))),0,0));
#endif
 uScanline[0].BGRotscale[0]=matrix;
 uScanline[0].BGMosaicEnable=bvec4(false);
 uBGConfig[2].Type=5;uBGConfig[2].Size=extent;uBGConfig[2].Clamp=wrap==0;
#ifdef PRODUCTION_BG_COORDINATES
 vec2 coord=vec2(fTexcoord.x,fract(fTexcoord.y));
#else
 vec2 coord=vec2(gl_FragCoord.x/float(scale),fract(gl_FragCoord.y/float(scale)));
#endif
 color=BG2CalcAndFetch(coord,0);
})";
    QOpenGLShaderProgram sample;
    QByteArray sampleVertex="#version 430\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}";
    if (filtered)
    {
        QFile compositorVS(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DCompositorVS.glsl");
        if (!compositorVS.open(QIODevice::ReadOnly)) return false;
        sampleVertex=compositorVS.readAll();
        fragment.replace("#version 430","#version 430\n#define PRODUCTION_BG_COORDINATES");
    }
    if (!sample.addShaderFromSourceCode(QOpenGLShader::Vertex,sampleVertex) ||
        !sample.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment)) return false;
    sample.bindAttributeLocation("vPosition",0);
    if (!sample.link() || !sample.bind()) return false;
    if (filtered) sample.setUniformValue("uScaleFactor",int(scale));
    sample.setUniformValue("sourceTex",1); sample.setUniformValue("Capture128Tex",2); sample.setUniformValue("Capture256Tex",2);
    gl->glUniform2i(sample.uniformLocation("origin"),row.X,row.Y);
    gl->glUniform2i(sample.uniformLocation("extent"),layout.Width,layout.Height);
    gl->glUniform4i(sample.uniformLocation("matrix"),row.A,row.B,row.C,row.D);
    sample.setUniformValue("scale",int(scale)); sample.setUniformValue("wrap",int(row.Wrap));
    if (filtered) sample.setUniformValue("uLayerFilterNoWrap",noWrapTaps);
    const u32 width=256*scale,height=8*scale;
    const u32 targetHeight=filtered?192*scale:height;
    gl->glActiveTexture(GL_TEXTURE2); gl->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[2]);
    gl->glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,1,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    gl->glActiveTexture(GL_TEXTURE3); gl->glBindTexture(GL_TEXTURE_2D,textures[3]);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32F,width,targetHeight,0,GL_RGBA,GL_FLOAT,nullptr);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[3],0);
    gl->glViewport(0,0,width,targetHeight);
    if (filtered) { gl->glEnable(GL_SCISSOR_TEST); gl->glScissor(0,0,width,height); }
    gl->glDrawArrays(GL_TRIANGLES,0,filtered?6:3);
    std::vector<float> result(width*height*4); sampled.resize(width*height);
    gl->glReadPixels(0,0,width,height,GL_RGBA,GL_FLOAT,result.data());
    for (u32 p=0;p<sampled.size();++p)
    {
        sampled[p]=result[p*4+3]>0.5f?0xFF000000u:0;
        for (u32 c=0;c<3;++c) sampled[p]|=(filtered ? u32(result[p*4+c]*255.f)>>2 : u32(result[p*4+c]*63.f+0.5f))<<(c*8);
    }
    if(beforeQuantization)*beforeQuantization=std::move(result);
    const bool valid=gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteFramebuffers(1,&fb); gl->glDeleteVertexArrays(1,&vao);
    gl->glDeleteBuffers(2,buffers); gl->glDeleteTextures(5,textures);
    return valid;
}
#endif
