// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#ifdef OGLRENDERER_ENABLED

// Execute the production GL BG2 transform/mosaic/capture-fetch function. The
// source is already an enhanced retained capture; no reconstruction is mocked.
inline bool CaptureBGMosaicGLReference(u32 scale,const std::vector<u32>& source,u32 size,
                                     s32 originX,s32 originY,bool wrap,std::vector<u32>& result,
                                     std::array<s32,4> matrix={256,0,0,256},bool forceMosaic=false,u32 sourceScale=0)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();
    if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DCompositorFS.glsl");
    if(!file.open(QIODevice::ReadOnly))return false;
    auto original=file.readAll();original.replace("\r\n","\n");
    const auto begin=original.indexOf("vec4 BG2CalcAndFetch(");
    const auto end=original.indexOf("vec4 BG3CalcAndFetch(",begin);
    if(begin<0||end<0)return false;
    QByteArray fragment=R"(#version 430
uniform sampler2DArray Capture128Tex, Capture256Tex;
uniform ivec2 origin;
uniform ivec4 transform;
uniform int groupSize, scale, wrap, mosaicEnabled;
const bool uBilinearAffineBGPresentation=false;
const int uScaleFactor=1;
struct Scanline { ivec4 BGOffset[4]; ivec4 BGRotscale[2]; bvec4 BGMosaicEnable; };
struct BGConfig { int Type, MapOffset, TileOffset; ivec2 Size; bool Clamp; };
Scanline uScanline[1]; BGConfig uBGConfig[4]; int MosaicX;
vec4 BG2FetchFiltered(vec2 p,int line){return vec4(0);}
layout(location=0) out vec4 color;
)";
    // Current compositors keep the affine transform in a shared function.
    // Frozen shaders still contain the transform inside BG2CalcAndFetch.
    const auto affine=original.indexOf("vec2 AffineBGPosition(");
    if (affine>=0) {
        const auto close=original.indexOf("\n}",affine);
        if (close<0 || close>begin) return false;
        fragment+=original.mid(affine,close+2-affine)+"\n";
    }
    fragment+=original.mid(begin,end-begin);
    fragment+=R"(
void main(){
 // Production passes the line origin and only the within-line Y phase.
 vec2 coord=gl_FragCoord.xy/float(scale);
 uScanline[0].BGOffset[2]=ivec4(origin+int(floor(coord.y))*transform.yw,0,0);
 uScanline[0].BGRotscale[0]=transform;
 uScanline[0].BGMosaicEnable=bvec4(false,false,mosaicEnabled!=0,false);
 uBGConfig[2].Type=8;uBGConfig[2].MapOffset=0;uBGConfig[2].TileOffset=0;
 uBGConfig[2].Size=ivec2(256);uBGConfig[2].Clamp=wrap==0;
 coord.y=fract(coord.y);
 MosaicX=int(floor(coord.x))%(groupSize+1);
 color=BG2CalcAndFetch(coord,0);
})";
    QOpenGLShaderProgram program;
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,
       "#version 430\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}")||
       !program.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment)||!program.link()||!program.bind())return false;
    const u32 width=256*scale,height=8*scale;
    const u32 textureWidth=256*(sourceScale?sourceScale:scale);
    std::vector<u32> bytes(textureWidth*textureWidth);
    for(size_t i=0;i<source.size();++i)bytes[i]=((source[i]&0x003F3F3Fu)<<2)|(source[i]&0xFF000000u);
    GLuint textures[2],fb,vao;gl->glGenTextures(2,textures);
    gl->glActiveTexture(GL_TEXTURE0);gl->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[0]);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,wrap?GL_REPEAT:GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,wrap?GL_REPEAT:GL_CLAMP_TO_EDGE);
    gl->glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,textureWidth,textureWidth,1,0,GL_RGBA,GL_UNSIGNED_BYTE,bytes.data());
    program.setUniformValue("Capture128Tex",0);program.setUniformValue("Capture256Tex",0);
    gl->glUniform2i(program.uniformLocation("origin"),originX,originY);program.setUniformValue("scale",int(scale));
    program.setUniformValue("groupSize",int(size));program.setUniformValue("wrap",int(wrap));
    program.setUniformValue("mosaicEnabled",int(forceMosaic||size>0));
    gl->glUniform4i(program.uniformLocation("transform"),matrix[0],matrix[1],matrix[2],matrix[3]);
    gl->glBindTexture(GL_TEXTURE_2D,textures[1]);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    gl->glGenFramebuffers(1,&fb);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[1],0);
    gl->glGenVertexArrays(1,&vao);gl->glBindVertexArray(vao);gl->glViewport(0,0,width,height);
    gl->glDrawArrays(GL_TRIANGLES,0,3);result.resize(width*height);
    gl->glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,result.data());
    const GLenum error=gl->glGetError();const bool valid=error==GL_NO_ERROR;
    if(!valid)std::fprintf(stderr,"BG mosaic OpenGL reference error: %x\n",unsigned(error));
    for(auto& pixel:result)pixel=((pixel>>2)&0x003F3F3Fu)|(pixel&0xFF000000u);
    gl->glDeleteVertexArrays(1,&vao);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteTextures(2,textures);
    return valid;
}
#endif
