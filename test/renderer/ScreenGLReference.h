// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#ifdef OGLRENDERER_ENABLED
#include <array>
#include <QGuiApplication>
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include "../../src/frontend/qt_sdl/main_shaders.h"
#include "ScreenSharpen.h"

namespace melonDS
{
inline bool ScreenGLReference(const u32* pixels,u32 sourceWidth,u32 sourceHeight,u32 width,u32 height,
                              bool linear,float sharpen,std::vector<u32>& result,bool frozen=false,int ghost=0,
                              const std::array<std::vector<u32>,4>* temporal=nullptr,
                              const std::array<float,8>* corners=nullptr)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();
    if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QByteArray fragment=kScreenFS;
    if(frozen)
    {
        auto path=qEnvironmentVariable("MELONDS_SCREEN_SHADER_REFERENCE");
        if(path.isEmpty())path=QStringLiteral(SCREEN_SHADER_REFERENCE);
        QFile file(path);
        if(!file.open(QIODevice::ReadOnly))return false;
        fragment=file.readAll();
    }
    QOpenGLShaderProgram program;
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,kScreenVS)||
       !program.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment))return false;
    program.bindAttributeLocation("vPosition",0);program.bindAttributeLocation("vTexcoord",1);
    if(!program.link()||!program.bind())return false;
    GLuint textures[3],fb,vao;gl->glGenTextures(3,textures);
    gl->glActiveTexture(GL_TEXTURE0);gl->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[0]);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,linear?GL_LINEAR:GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,linear?GL_LINEAR:GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    gl->glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,sourceWidth,sourceHeight,1,0,GL_BGRA,GL_UNSIGNED_BYTE,pixels);
    std::vector<u32> history(sourceWidth*sourceHeight*8);
    for(u32 layer=0;layer<8;++layer)for(u32 p=0;p<sourceWidth*sourceHeight;++p)
        history[layer*sourceWidth*sourceHeight+p]=layer==2?pixels[p]:layer==6?0xff4080C0u:pixels[p]^0x00FFFFFFu;
    if(temporal)for(u32 frame=0;frame<4;++frame)
    {
        if((*temporal)[frame].size()!=sourceWidth*sourceHeight)return false;
        std::copy((*temporal)[frame].begin(),(*temporal)[frame].end(),history.begin()+frame*2*sourceWidth*sourceHeight);
    }
    gl->glActiveTexture(GL_TEXTURE1);gl->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[1]);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,linear?GL_LINEAR:GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,linear?GL_LINEAR:GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    gl->glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,sourceWidth,sourceHeight,8,0,GL_BGRA,GL_UNSIGNED_BYTE,history.data());
    program.setUniformValue("ScreenTex",0);program.setUniformValue("LCDGhostingHistoryTex",1);
    program.setUniformValue("uContentWidth",1.0f);program.setUniformValue("uContentHeight",1.0f);
    program.setUniformValue("uLCDGhostingMode",ghost);program.setUniformValue("uSharpenAmount",sharpen);
    gl->glUniform4i(program.uniformLocation("uLCDGhostingHistorySlots"),0,1,2,3);
    program.setUniformValue("uScreenSize",QVector2D(width,height));
    GLfloat transform[]={width/256.f,0,0,height/192.f,0,0};
    if(corners){
        const auto& c=*corners;
        transform[0]=(c[2]-c[0])/256.f;transform[1]=(c[3]-c[1])/256.f;
        transform[2]=(c[4]-c[0])/192.f;transform[3]=(c[5]-c[1])/192.f;
        transform[4]=c[0];transform[5]=c[1];
    }
    gl->glUniformMatrix2x3fv(program.uniformLocation("uTransform"),1,GL_TRUE,transform);
    gl->glBindTexture(GL_TEXTURE_2D,textures[2]);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    gl->glGenFramebuffers(1,&fb);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[2],0);
    gl->glGenVertexArrays(1,&vao);gl->glBindVertexArray(vao);gl->glViewport(0,0,width,height);
    gl->glClearColor(0,0,0,1);gl->glClear(GL_COLOR_BUFFER_BIT);
    const float vertices[]={0,0,0,0,0, 0,192,0,1,0, 256,192,1,1,0,
                            0,0,0,0,0, 256,192,1,1,0, 256,0,1,0,0};
    GLuint buffer;gl->glGenBuffers(1,&buffer);gl->glBindBuffer(GL_ARRAY_BUFFER,buffer);
    gl->glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    gl->glEnableVertexAttribArray(0);gl->glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,20,nullptr);
    gl->glEnableVertexAttribArray(1);gl->glVertexAttribPointer(1,3,GL_FLOAT,GL_FALSE,20,reinterpret_cast<void*>(8));
    gl->glDrawArrays(GL_TRIANGLES,0,6);result.resize(width*height);
    gl->glReadPixels(0,0,width,height,GL_BGRA,GL_UNSIGNED_BYTE,result.data());
    const bool valid=gl->glGetError()==GL_NO_ERROR;
    for(u32 y=0;y<height/2;++y)for(u32 x=0;x<width;++x)std::swap(result[y*width+x],result[(height-y-1)*width+x]);
    gl->glDeleteBuffers(1,&buffer);gl->glDeleteVertexArrays(1,&vao);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteTextures(3,textures);
    return valid;
}
}
#endif
