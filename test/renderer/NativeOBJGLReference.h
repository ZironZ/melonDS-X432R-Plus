// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "OBJSourceDecoder.h"

// Compare the CPU artwork decoder with the production OpenGL source pass.
// Address arithmetic also has independent, explicit boundary policy tests.
#ifdef OGLRENDERER_ENABLED
static bool TestNativeOBJSourceGL()
{
    QSurfaceFormat format; format.setVersion(4,3); format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context; context.setFormat(format); if (!context.create()) return false;
    QOffscreenSurface surface; surface.setFormat(context.format()); surface.create();
    if (!context.makeCurrent(&surface)) return false;
    auto* gl=context.extraFunctions(); gl->initializeOpenGLFunctions();
    QFile vs(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DSpritePreVS.glsl");
    QFile fs(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DSpritePreFS.glsl");
    QFile shared(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/../OBJSourceLayout.h");
    if (!vs.open(QIODevice::ReadOnly)||!fs.open(QIODevice::ReadOnly)||!shared.open(QIODevice::ReadOnly)) return false;
    auto fragment=fs.readAll(); fragment.replace("// SHARED_OBJ_SOURCE_LAYOUT",shared.readAll());
    QOpenGLShaderProgram program;
    if (!program.addShaderFromSourceCode(QOpenGLShader::Vertex,vs.readAll())||
        !program.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment)) return false;
    program.bindAttributeLocation("vPosition",0); program.bindAttributeLocation("vSpriteIndex",1);
    if (!program.link()||!program.bind()) return false;
    GLuint buffers[2],textures[3],fb,vao;
    gl->glGenBuffers(2,buffers); gl->glGenTextures(3,textures);
    gl->glGenVertexArrays(1,&vao); gl->glBindVertexArray(vao);
    const s32 vertices[]={0,0,0, 1,0,0, 0,1,0, 0,1,0, 1,0,0, 1,1,0};
    gl->glBindBuffer(GL_ARRAY_BUFFER,buffers[1]); gl->glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    for (u32 i=0;i<2;++i) {
        gl->glEnableVertexAttribArray(i);
        gl->glVertexAttribIPointer(i,i?1:2,GL_INT,3*sizeof(s32),reinterpret_cast<void*>(i?2*sizeof(s32):0));
    }
    program.setUniformValue("VRAMTex",0); program.setUniformValue("PalTex",1);
    gl->glUniformBlockBinding(program.programId(),gl->glGetUniformBlockIndex(program.programId(),"ubSpriteConfig"),0);
    gl->glBindBufferBase(GL_UNIFORM_BUFFER,0,buffers[0]);
    std::array<u16,256> palette;
    std::array<u16,4096> extended;
    std::vector<float> colors(17*256*4);
    const auto setColor=[&](u32 index,u16 color) {
        colors[index*4]=(color&31)/31.f; colors[index*4+1]=((color>>5)&31)/31.f;
        colors[index*4+2]=((color>>10)&31)/31.f; colors[index*4+3]=float(color>>15);
    };
    for (u32 i=0;i<palette.size();++i) { palette[i]=u16(i*719+0x8000); setColor(i,palette[i]); }
    for (u32 i=0;i<extended.size();++i) { extended[i]=u16(i*97+31); setColor(256+i,extended[i]); }
    gl->glActiveTexture(GL_TEXTURE1); gl->glBindTexture(GL_TEXTURE_2D,textures[1]);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32F,256,17,0,GL_RGBA,GL_FLOAT,colors.data());
    gl->glActiveTexture(GL_TEXTURE2); gl->glBindTexture(GL_TEXTURE_2D,textures[2]);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32F,1024,512,0,GL_RGBA,GL_FLOAT,nullptr);
    gl->glGenFramebuffers(1,&fb); gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[2],0);
    gl->glViewport(0,0,1024,512);
    bool valid=true; u32 cases=0;
    for (u32 byteSize:{128u*1024,256u*1024}) {
        std::vector<u8> bytes(byteSize);
        for (u32 i=0;i<byteSize;++i) bytes[i]=u8((i*37)^(i>>7)^(i>>14));
        gl->glActiveTexture(GL_TEXTURE0); gl->glBindTexture(GL_TEXTURE_2D,textures[0]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D,0,GL_R8UI,1024,byteSize/1024,0,GL_RED_INTEGER,GL_UNSIGNED_BYTE,bytes.data());
        for (u16 attr0:{u16(0),u16(0x2000),u16(0xC00),u16(0x6000),u16(0x8C00)})
        for (u16 attr1:{u16(0),u16(0x4000),u16(0xC000)})
        for (u32 control:{0u,16u,16u|(3u<<20),1u<<31,16u|(1u<<31),0x20u,0x40u,0x40u|(1u<<22)}) {
            constexpr u16 attr2=0xFFFF;
            const auto source=OBJSourceLayout::Decode(attr0,attr1,attr2,control);
            if (!source.Valid) continue;
            std::vector<s32> config(4+32*4+128*16);
            config[0]=byteSize/1024-1;
            auto* obj=config.data()+4+32*4;
            obj[4]=source.Width; obj[5]=source.Height; obj[9]=source.Format;
            obj[10]=source.Format==0?source.PaletteBase:source.ExtendedPalette?source.PaletteBase/256+1:0;
            obj[11]=source.Base; obj[12]=source.Stride;
            gl->glBindBuffer(GL_UNIFORM_BUFFER,buffers[0]);
            gl->glBufferData(GL_UNIFORM_BUFFER,config.size()*4,config.data(),GL_STREAM_DRAW);
            gl->glDrawArrays(GL_TRIANGLES,0,6);
            std::vector<float> actual(source.Width*source.Height*4);
            gl->glReadPixels(0,0,source.Width,source.Height,GL_RGBA,GL_FLOAT,actual.data());
            std::vector<u32> expected(source.Width*source.Height);
            DecodeOBJSource(source,bytes.data(),byteSize-1,palette.data(),extended.data(),expected.data(),source.Width);
            for (u32 p=0;p<expected.size();++p) {
                u32 color=actual[p*4+3]>0.5f?0xFF000000:0;
                for (u32 c=0;c<3;++c) color|=u32(actual[p*4+c]*63.f+0.5f)<<(c*8);
                if (color!=expected[p]) {
                    std::fprintf(stderr,"Native OBJ source: case %u pixel %u GL %08x CPU %08x\n",cases,p,color,expected[p]);
                    valid=false; break;
                }
            }
            ++cases;
        }
    }
    valid=valid&&gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteFramebuffers(1,&fb); gl->glDeleteVertexArrays(1,&vao);
    gl->glDeleteBuffers(2,buffers); gl->glDeleteTextures(3,textures);
    std::printf("Native OBJ source decoding: %u production OpenGL cases checked\n",cases);
    return valid;
}
#endif
