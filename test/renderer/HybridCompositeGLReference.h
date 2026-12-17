// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
// Same immutable inputs exercise the frozen GL selector, current GL wrapper,
// and Vulkan storage/image adapter. No guest execution or image tolerance here.
class HybridCompositeGLReference {
    QOpenGLContext Context;
    QOffscreenSurface Surface;
    QOpenGLExtraFunctions* GL=nullptr;
    QOpenGLShaderProgram Programs[2];
    GLuint Textures[11]{},FB=0,VAO=0,Rows=0;
    u32 Scale=0;
public:
    ~HybridCompositeGLReference(){if(!GL)return;Context.makeCurrent(&Surface);
        GL->glDeleteBuffers(1,&Rows);GL->glDeleteTextures(11,Textures);
        GL->glDeleteFramebuffers(1,&FB);GL->glDeleteVertexArrays(1,&VAO);}
    template<class Row>
    bool Init(u32 scale,const std::array<std::vector<u32>,10>& inputs,const TestScenes::SceneInputs<Row>& scene,
              const TestScenes::Controls& controls,bool conservative=true)
    {
        Scale=scale;QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
        Context.setFormat(format);if(!Context.create())return false;
        Surface.setFormat(Context.format());Surface.create();if(!Context.makeCurrent(&Surface))return false;
        GL=Context.extraFunctions();GL->initializeOpenGLFunctions();
        const char* names[]{"OverlayBlackTex","OverlayWhiteTex","Direct3DTexture","NativeMetaTex","NativeTopColorTex",
            "HybridForegroundTex","HybridNativeFallbackTex","NativeRole3DTex","Hybrid2DBaseTex","HybridLegacyCandidateTex"};
        std::array<u32,52*192> rows{};
        for(u32 y=0;y<192;++y){auto* row=rows.data()+y*52;const auto& state=scene.Rows[y];
            row[0]=controls.Rows[y][2];
            for(u32 bg=0;bg<4;++bg)row[40+bg]=(state.Priorities>>(bg*2))&3u;
            row[45]=(state.EnhancedMask&1u)!=0;row[46]=state.Blend;row[47]=(state.Blend>>6)&3u;
            for(u32 c=0;c<3;++c)row[48+c]=(state.Factors>>(c*8))&31u;
        }
        GL->glGenBuffers(1,&Rows);GL->glBindBuffer(GL_UNIFORM_BUFFER,Rows);
        GL->glBufferData(GL_UNIFORM_BUFFER,sizeof(rows),rows.data(),GL_STATIC_DRAW);GL->glBindBufferBase(GL_UNIFORM_BUFFER,0,Rows);
        for(u32 version=0;version<2;++version){
            QFile file(version?QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DOverlayCompositeFS.glsl":
                QStringLiteral(VULKAN_TEST_REFERENCE_DIR)+"/HybridCompositeBaseline.glsl");
            if(!file.open(QIODevice::ReadOnly))return false;
            auto& program=Programs[version];
            if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,
                "#version 140\nsmooth out vec2 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);fTexcoord=p;gl_Position=vec4(p*2.-1.,0,1);}")||
                !program.addShaderFromSourceCode(QOpenGLShader::Fragment,file.readAll())||!program.link()||!program.bind())return false;
            const GLuint block=GL->glGetUniformBlockIndex(program.programId(),"ubScanlineConfig");
            GLint bytes=0;GL->glGetActiveUniformBlockiv(program.programId(),block,GL_UNIFORM_BLOCK_DATA_SIZE,&bytes);
            if(bytes!=sizeof(rows))return false;GL->glUniformBlockBinding(program.programId(),block,0);
            for(u32 i=0;i<10;++i)program.setUniformValue(names[i],int(i));
            program.setUniformValue("uConservativeHybrid",conservative);program.setUniformValue("uScaleFactor",int(scale));
        }
        GL->glGenTextures(11,Textures);
        for(u32 i=0;i<11;++i){
            GL->glActiveTexture(GL_TEXTURE0+(i<10?i:0));GL->glBindTexture(GL_TEXTURE_2D,Textures[i]);
            const bool native=i==3||i==4||i==7||(i==2&&inputs[i].size()==256*192);const u32 s=native?1:scale;
            GL->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);GL->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            GL->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,256*s,192*s,0,GL_RGBA,GL_UNSIGNED_BYTE,i<10?inputs[i].data():nullptr);
        }
        GL->glActiveTexture(GL_TEXTURE0);GL->glBindTexture(GL_TEXTURE_2D,Textures[0]);
        GL->glGenFramebuffers(1,&FB);GL->glBindFramebuffer(GL_FRAMEBUFFER,FB);
        GL->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,Textures[10],0);
        GL->glGenVertexArrays(1,&VAO);GL->glBindVertexArray(VAO);GL->glDisable(GL_DITHER);
        GL->glViewport(0,0,256*scale,192*scale);return GL->glGetError()==GL_NO_ERROR;
    }
    bool Render(u32 version,u32 flags,std::vector<u32>& output){
        if(!Context.makeCurrent(&Surface))return false;auto& program=Programs[version];if(!program.bind())return false;
        program.setUniformValue("uHybridWindowEdgeAssist",bool(flags&1));
        program.setUniformValue("uHybridTarget2AlphaBlendAssist",bool(flags&2));
        program.setUniformValue("uHybridNativeEffectGuard",bool(flags&4));
        program.setUniformValue("uHybridForeground2DBase",bool(flags&8));
        program.setUniformValue("uLegacyUnderlayEndpoint",bool(flags&16));
        program.setUniformValue("uHybridLegacyCandidate",bool(flags&32));
        program.setUniformValue("uDebugTintBySource",bool(flags&64));
        GL->glDrawArrays(GL_TRIANGLES,0,3);output.resize(256*192*Scale*Scale);
        GL->glReadPixels(0,0,256*Scale,192*Scale,GL_RGBA,GL_UNSIGNED_BYTE,output.data());
        return GL->glGetError()==GL_NO_ERROR;
    }
};
#endif
