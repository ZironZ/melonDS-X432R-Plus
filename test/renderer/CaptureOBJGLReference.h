// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "NativeArtworkColor.h"

// Draw the real OpenGL sprite shaders, rather than duplicating their affine
// transform or texture lookup in an oracle. The input is one 8x8 captured OBJ.
#ifdef OGLRENDERER_ENABLED
static bool CaptureOBJGLReference(u32 scale, const std::vector<u32>& source,
    const s16* transform, bool doubled, std::vector<u32>& result,
    u32 sourceScale=0,s32 left=0,s32 top=0,bool nativeSource=false,
    bool spline=false,const char* fragmentPath=nullptr)
{
    if(!sourceScale)sourceScale=scale;
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();
    if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile vertex(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DSpriteVS.glsl");
    QFile fragment(fragmentPath?QString::fromUtf8(fragmentPath):QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DSpriteFS.glsl");
    QFile sampling(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/../PixelCenterSampling.h");
    QFile weights(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/Spline36Weights.glsl");
    QFile splineSource(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/OBJSourceSpline36.glsl");
    if(!vertex.open(QIODevice::ReadOnly)||!fragment.open(QIODevice::ReadOnly)||!sampling.open(QIODevice::ReadOnly)||
       !weights.open(QIODevice::ReadOnly)||!splineSource.open(QIODevice::ReadOnly))return false;
    auto fragmentSource=fragment.readAll();fragmentSource.replace("// SHARED_PIXEL_CENTER_SAMPLING",sampling.readAll());
    { QFile lib(QStringLiteral(VULKAN_TEST_SHADER_DIR) + "/CachedOBJArtwork.glsl");
      if (!lib.open(QIODevice::ReadOnly)) return false;
      fragmentSource.replace("// CACHED_OBJ_ARTWORK", lib.readAll()); }
    fragmentSource.replace("// SHARED_SPLINE36_WEIGHTS",weights.readAll());
    fragmentSource.replace("// SHARED_OBJ_SOURCE_SPLINE36",splineSource.readAll());
    QFile contour(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/OBJSourceContour.glsl");
    if (!contour.open(QIODevice::ReadOnly))return false;
    fragmentSource.replace("// SHARED_OBJ_SOURCE_CONTOUR",contour.readAll());
    QOpenGLShaderProgram program;
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,vertex.readAll())||
       !program.addShaderFromSourceCode(QOpenGLShader::Fragment,fragmentSource))return false;
    program.bindAttributeLocation("vPosition",0);program.bindAttributeLocation("vTexcoord",1);
    program.bindAttributeLocation("vSpriteIndex",2);
    if(!program.link()||!program.bind())return false;
    // std140: scalar padded to 16, 32 ivec4 matrices, 128 64-byte OAM entries.
    std::vector<s32> config(4+32*4+128*16);
    for(u32 i=0;i<4;++i)config[4+i]=transform[i];
    auto* obj=config.data()+4+32*4;
    obj[0]=left;obj[1]=top;
    obj[4]=obj[5]=8;obj[6]=obj[7]=doubled?16:8;
    obj[8]=3;obj[9]=nativeSource?2:4;obj[10]=16;obj[11]=0;obj[12]=0;obj[13]=0;
    std::array<s32,192> mosaic{};
    GLuint buffers[3],textures[3],fb,vao;
    gl->glGenBuffers(3,buffers);
    for(u32 i=0;i<2;++i)
    {
        gl->glBindBuffer(GL_UNIFORM_BUFFER,buffers[i]);
        gl->glBufferData(GL_UNIFORM_BUFFER,i?sizeof(mosaic):config.size()*4,i?static_cast<void*>(mosaic.data()):config.data(),GL_STATIC_DRAW);
        gl->glBindBufferBase(GL_UNIFORM_BUFFER,i,buffers[i]);
        gl->glUniformBlockBinding(program.programId(),gl->glGetUniformBlockIndex(program.programId(),i?"ubSpriteScanlineConfig":"ubSpriteConfig"),i);
    }
    program.setUniformValue("SpriteTex",0);program.setUniformValue("EnhancedSpriteTex",0);
    program.setUniformValue("AssembledSpriteTex",0);program.setUniformValue("Capture128Tex",1);program.setUniformValue("Capture256Tex",1);
    program.setUniformValue("uSpriteOutputScale",int(scale));
    program.setUniformValue("uSpriteFilterMode",spline?1:0);
    const u32 width=256*scale,height=192*scale;
    const u32 sourceWidth=256*sourceScale,sourceHeight=192*sourceScale;
    std::vector<u32> rgba(sourceWidth*256*sourceScale);
    for(u32 y=0;y<sourceHeight;++y)for(u32 x=0;x<sourceWidth;++x)
    {
        const u32 c=source[y*sourceWidth+x];
        rgba[y*sourceWidth+x]=((c&0x003F3F3F)<<2)|(c&0xFF000000);
    }
    gl->glGenTextures(3,textures);gl->glActiveTexture(GL_TEXTURE1);gl->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[0]);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,GL_REPEAT);gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,GL_REPEAT);
    gl->glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,sourceWidth,256*sourceScale,1,0,GL_RGBA,GL_UNSIGNED_BYTE,rgba.data());
    gl->glActiveTexture(GL_TEXTURE0);gl->glBindTexture(GL_TEXTURE_2D,textures[1]);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    if(nativeSource)
    {
        std::vector<float> artwork(1024*512*4);
        for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x)
        {
            const u32 c=source[y*sourceWidth+x];
            const u32 p=(y*1024+x)*4;
            for(u32 channel=0;channel<3;++channel)artwork[p+channel]=float((c>>(channel*8))&63)/63.f;
            artwork[p+3]=(c>>24)?1.f:0.f;
        }
        gl->glBindTexture(GL_TEXTURE_2D,textures[2]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        if (spline)
        {
            // The production source prepass stores RGB6/63 in RGBA8. Keep
            // older nearest geometry tests on their original float fixture.
            std::vector<u32> stored(1024*512);
            for (u32 y=0;y<8;++y) for (u32 x=0;x<8;++x)
            {
                const u32 c=source[y*sourceWidth+x], encoded=EncodeNativeArtworkColor(c);
                u32 value=c&0xFF000000u;
                for (u32 shift=0;shift<24;shift+=8)
                {
                    const u32 byte=(encoded>>shift)&255;
                    value|=((byte&63)*4+(byte>>6))<<shift;
                }
                stored[y*1024+x]=value;
            }
            gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,1024,512,0,GL_RGBA,GL_UNSIGNED_BYTE,stored.data());
        }
        else gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32F,1024,512,0,GL_RGBA,GL_FLOAT,artwork.data());
    }
    gl->glGenFramebuffers(1,&fb);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[1],0);
    gl->glGenVertexArrays(1,&vao);gl->glBindVertexArray(vao);
    const s32 bound=doubled?16:8;
    const s32 vertices[]={left,top,0,0,0, left+bound,top,1,0,0, left,top+bound,0,1,0,
        left,top+bound,0,1,0, left+bound,top,1,0,0, left+bound,top+bound,1,1,0};
    gl->glBindBuffer(GL_ARRAY_BUFFER,buffers[2]);gl->glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    for(u32 i=0;i<3;++i){gl->glEnableVertexAttribArray(i);gl->glVertexAttribIPointer(i,i==2?1:2,GL_INT,5*sizeof(s32),reinterpret_cast<void*>((i==2?4:i*2)*sizeof(s32)));}
    gl->glViewport(0,0,width,height);gl->glClearColor(0,0,0,0);gl->glClear(GL_COLOR_BUFFER_BIT);gl->glDrawArrays(GL_TRIANGLES,0,6);
    result.resize(width*height);gl->glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,result.data());
    for(auto& c:result)c=(c>>24)?((c>>2)&0x003F3F3F)|0xFF000000:0;
    const bool valid=gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteVertexArrays(1,&vao);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteTextures(3,textures);gl->glDeleteBuffers(3,buffers);
    return valid;
}
#endif
