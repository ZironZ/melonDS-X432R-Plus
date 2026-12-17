// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#ifdef OGLRENDERER_ENABLED
#include "OBJGeometry.h"
#include "OBJSourceLayout.h"
#include "PixelCenterSamplingShader.h"
#include "OBJSourceSamplingShader.h"
#include "LayerCompositionShader.h"

// Run the production two-pass OBJ shaders and the original compositor latch.
// The colour-only final pass has no BLDCNT targets and a black backdrop.
static bool OBJMosaicGLReference(u32 scale,const std::vector<u32>& source,const u16* oam,
    const std::array<u32,192>& latchLines,const std::array<u32,192>& widths,std::vector<u32>& pixels,
    const std::vector<u32>* windowSource=nullptr,std::vector<u32>* rawFlags=nullptr)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile vs(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DSpriteVS.glsl"),fs(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DSpriteFS.glsl");
    if(!vs.open(QIODevice::ReadOnly)||!fs.open(QIODevice::ReadOnly))return false;
    auto fragment=fs.readAll();
    { QFile lib(QStringLiteral(VULKAN_TEST_SHADER_DIR) + "/CachedOBJArtwork.glsl");
      if (!lib.open(QIODevice::ReadOnly)) return false;
      fragment.replace("// CACHED_OBJ_ARTWORK", lib.readAll()); }
    // Preserve the pre-extraction vertical expression as an independent oracle.
    fragment.replace("coord.y = SpriteMosaicCoordinate(coord.y,ymin,line-mosline);",
        "float mosy=coord.y-(line-mosline);if(coord.y>=ymin)coord.y=max(mosy,ymin);");
    QOpenGLShaderProgram sprite;
    if(!sprite.addShaderFromSourceCode(QOpenGLShader::Vertex,vs.readAll())||
        !sprite.addShaderFromSourceCode(QOpenGLShader::Fragment,WithOBJSourceSampling(WithPixelCenterSampling(fragment.toStdString())).c_str()))return false;
    sprite.bindAttributeLocation("vPosition",0);sprite.bindAttributeLocation("vTexcoord",1);sprite.bindAttributeLocation("vSpriteIndex",2);
    using BindFrag=void(*)(GLuint,GLuint,const char*);
    const auto bind=reinterpret_cast<BindFrag>(context.getProcAddress("glBindFragDataLocation"));if(!bind)return false;
    bind(sprite.programId(),0,"oColor");bind(sprite.programId(),1,"oFlags");
    if(!sprite.link()||!sprite.bind())return false;
    std::vector<s32> config(4+32*4+128*16),vertices;
    for(u32 matrix=0;matrix<32;++matrix)for(u32 c=0;c<4;++c)config[4+matrix*4+c]=s16(oam[matrix*16+3+c*4]);
    u32 count=0;
    for(u32 i=0;i<128;++i)
    {
        const u16 a0=oam[i*4],a1=oam[i*4+1],a2=oam[i*4+2];const u32 type=(a0>>8)&3;
        if(type==2||((a0>>10)&3)!=(windowSource?2u:3u)||(!windowSource&&!(a2>>12)))continue;
        const auto size=OBJGeometry::Decode(a0,a1);const s32 x=s32(a1<<23)>>23,y=s32(a0&255)>=192?s32(a0&255)-256:a0&255;
        auto* s=config.data()+4+32*4+count*16;
        s[0]=x;s[1]=y;s[2]=(type&1)?0:bool(a1&0x1000);s[3]=(type&1)?0:bool(a1&0x2000);
        s[4]=size.Width;s[5]=size.Height;s[6]=size.BoundWidth;s[7]=size.BoundHeight;s[8]=3;s[9]=4;
        s[10]=1+(a2>>12);s[11]=OBJSourceLayout::Decode(a0,a1,a2,0x20).Base;
        s[12]=0;s[13]=(type&1)?(a1>>9)&31:-1;
        s[14]=(a2>>10)&3;s[15]=bool(a0&0x1000);
        if(windowSource){s[8]=2;s[9]=1;s[15]=0;}
        const auto quad=[&](s32 top){const s32 right=x+size.BoundWidth,bottom=top+size.BoundHeight;
            const s32 v[]{x,bottom,0,1,s32(count),right,top,1,0,s32(count),right,bottom,1,1,s32(count),
                x,bottom,0,1,s32(count),x,top,0,0,s32(count),right,top,1,0,s32(count)};
            vertices.insert(vertices.end(),std::begin(v),std::end(v));};
        quad(y);if(y<0)quad(y+256);++count;
    }
    const u32 w=256*scale,h=192*scale;
    GLuint buffers[4]{},textures[4]{},fb=0,vao=0,depth=0;
    gl->glGenBuffers(4,buffers);gl->glGenTextures(4,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    gl->glBindVertexArray(vao);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    for(u32 i=0;i<2;++i)
    {
        gl->glBindBuffer(GL_UNIFORM_BUFFER,buffers[i]);
        gl->glBufferData(GL_UNIFORM_BUFFER,i?sizeof(latchLines):config.size()*4,i?static_cast<const void*>(latchLines.data()):config.data(),GL_STATIC_DRAW);
        gl->glBindBufferBase(GL_UNIFORM_BUFFER,i,buffers[i]);
        gl->glUniformBlockBinding(sprite.programId(),gl->glGetUniformBlockIndex(sprite.programId(),i?"ubSpriteScanlineConfig":"ubSpriteConfig"),i);
    }
    std::vector<u32> rgba(w*256*scale);
    for(u32 i=0;i<source.size();++i)rgba[i]=((source[i]&0x003F3F3Fu)<<2)|(source[i]&0xFF000000u);
    gl->glActiveTexture(GL_TEXTURE1);gl->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[0]);
    gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    gl->glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,w,256*scale,1,0,GL_RGBA,GL_UNSIGNED_BYTE,rgba.data());
    sprite.setUniformValue("Capture256Tex",1);sprite.setUniformValue("Capture128Tex",1);
    sprite.setUniformValue("SpriteTex",0);sprite.setUniformValue("EnhancedSpriteTex",0);sprite.setUniformValue("AssembledSpriteTex",0);
    sprite.setUniformValue("uSpriteOutputScale",int(scale));
    gl->glActiveTexture(GL_TEXTURE0);gl->glBindTexture(GL_TEXTURE_2D,textures[3]);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,windowSource?1024:1,windowSource?512:1,0,GL_RGBA,GL_UNSIGNED_BYTE,
        windowSource?windowSource->data():nullptr);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    for(u32 i=0;i<2;++i)
    {
        gl->glBindTexture(GL_TEXTURE_2D,textures[1+i]);gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+i,GL_TEXTURE_2D,textures[1+i],0);
    }
    gl->glBindTexture(GL_TEXTURE_2D,textures[3]);
    gl->glGenRenderbuffers(1,&depth);gl->glBindRenderbuffer(GL_RENDERBUFFER,depth);gl->glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH_COMPONENT24,w,h);
    gl->glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_RENDERBUFFER,depth);
    const GLenum outputs[]{GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};gl->glDrawBuffers(2,outputs);
    gl->glViewport(0,0,w,h);gl->glClearColor(0,0,0,0);gl->glClearDepthf(1);gl->glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
    gl->glBindBuffer(GL_ARRAY_BUFFER,buffers[2]);gl->glBufferData(GL_ARRAY_BUFFER,vertices.size()*4,vertices.data(),GL_STATIC_DRAW);
    for(u32 i=0;i<3;++i){gl->glEnableVertexAttribArray(i);gl->glVertexAttribIPointer(i,i==2?1:2,GL_INT,20,reinterpret_cast<void*>((i==2?4:i*2)*4));}
    gl->glDisable(GL_DEPTH_TEST);gl->glDepthMask(GL_FALSE);gl->glColorMaski(0,GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE);
    gl->glColorMaski(1,GL_FALSE,GL_TRUE,GL_FALSE,GL_TRUE);sprite.setUniformValue("uRenderTransparent",true);
    gl->glDrawArrays(GL_TRIANGLES,0,vertices.size()/5);
    gl->glEnable(GL_DEPTH_TEST);gl->glDepthFunc(GL_LESS);gl->glDepthMask(GL_TRUE);
    gl->glColorMaski(0,GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);gl->glColorMaski(1,GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    if(windowSource){gl->glDisable(GL_DEPTH_TEST);gl->glColorMaski(1,GL_FALSE,GL_FALSE,GL_TRUE,GL_FALSE);}
    sprite.setUniformValue("uRenderTransparent",false);gl->glDrawArrays(GL_TRIANGLES,0,vertices.size()/5);
    std::vector<u32> colors(w*h),flags(w*h);
    gl->glReadBuffer(GL_COLOR_ATTACHMENT0);gl->glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,colors.data());
    gl->glReadBuffer(GL_COLOR_ATTACHMENT1);gl->glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,flags.data());
    if(rawFlags)*rawFlags=flags;
    // The original compositor loop, including transparent flags and BG priority.
    std::vector<u32> out(w*h);
    for(u32 y=0;y<h;++y)for(u32 x=0;x<w;++x)
    {
        u32 color=0,previousFlags=0;
        if(windowSource){const u32 i=widths[y/scale]?(y/scale*scale)*w+x/scale*scale:y*w+x;
            out[y*w+x]=(flags[i]&0x00FF0000u)!=0u;continue;}
        if(widths[y/scale])for(s32 p=s32(x/scale)-15;p<=s32(x/scale);++p)
        {
            if(p<0){color=0;previousFlags=0;continue;}
            const u32 index=(y/scale*scale)*w+p*scale,cur=flags[index];
            if(p%s32(widths[y/scale]+1)==0||!(cur&0xFF00)||!(previousFlags&0xFF00)||(cur>>24)<(previousFlags>>24))
            {color=colors[index];previousFlags=cur;}
        }
        else color=colors[y*w+x];
        out[y*w+x]=(color>>24)?((color>>2)&0x003F3F3Fu)|0xFF000000u:0u;
    }
    pixels=std::move(out);const bool ok=gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteRenderbuffers(1,&depth);gl->glDeleteBuffers(4,buffers);gl->glDeleteTextures(4,textures);
    gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return ok;
}
#endif
