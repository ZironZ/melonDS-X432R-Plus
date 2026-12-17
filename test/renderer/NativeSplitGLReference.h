// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#ifdef OGLRENDERER_ENABLED
#include "LayerCompositionShader.h"
#include <QGuiApplication>
#include <QOpenGLContext>
#include <QOffscreenSurface>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <vector>
inline bool CheckNativeSplitGLReference()
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    GLuint texture,fb,vao;gl->glGenTextures(1,&texture);gl->glBindTexture(GL_TEXTURE_2D,texture);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,256,192,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    gl->glGenFramebuffers(1,&fb);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture,0);
    gl->glGenVertexArrays(1,&vao);gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);gl->glViewport(0,0,256,192);
    std::vector<melonDS::u32> frozen(256*192),actual(frozen.size());
    const char* original=R"(
        bool direct3DTopBrightnessEffect = mask1 == (1 << 0) && (effect == 2 || effect == 3);
        if (mask1 == (1 << 0) && !direct3DTopBrightnessEffect)
        {
            vec4 mixed = mix(vec4(preEffectCol2), vec4(col1), Split3DCoverageWeight(visualCoverage1));
            col1 = ivec4(clamp(mixed + vec4(0.5), vec4(0.0), vec4(63.0)));
        }
        else if (mask2 == (1 << 8) && effect != 0)
        {
            vec4 mixed = mix(vec4(preEffectCol1), vec4(col1), Split3DCoverageWeight(visualCoverage2));
            col1 = ivec4(clamp(mixed + vec4(0.5), vec4(0.0), vec4(63.0)));
        }
)";
    bool ok=true;
    for(int sharpen=0;sharpen<2&&ok;++sharpen)for(int version=0;version<2&&ok;++version)
    {
        std::string fragment="#version 430\n"+melonDS::WithLayerCompositionRules("// SHARED_LAYER_COMPOSITION_RULES\n")+R"(
uniform bool uSharpenSplit3DCoverage;
layout(location=0)out vec4 color;
float Split3DCoverageWeight(float coverage){coverage=clamp(coverage,0.0,1.0);if(!uSharpenSplit3DCoverage)return coverage;return smoothstep(0.20,0.50,coverage);}
void main(){int x=int(gl_FragCoord.x),y=int(gl_FragCoord.y);
int mask1=x%3==0?1:16,mask2=x%3==1?256:512,effect=y%5;
ivec4 preEffectCol1=ivec4(x&63,y&63,(x*7+y*3)&63,0),preEffectCol2=ivec4(y&63,x&63,(x+y*5)&63,0);
ivec4 col1=ivec4((x*3+y)&63,(y*7+x)&63,(x+y*13)&63,0);
float visualCoverage1=float((x*17+y*3)&255)/255.0,visualCoverage2=float((x*7+y*11)&255)/255.0;
)";
        fragment+=version?"col1=ResolveSplit3DCoverage(preEffectCol1,preEffectCol2,col1,uint(mask1),uint(mask2>>8),uint(effect),visualCoverage1,visualCoverage2,uSharpenSplit3DCoverage);":original;
        fragment+="color=vec4(vec3(col1.rgb<<2)/255.0,1.0);}";
        QOpenGLShaderProgram program;
        ok=program.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 430\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}")&&
            program.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment.c_str())&&program.link()&&program.bind();
        if(!ok)break;
        program.setUniformValue("uSharpenSplit3DCoverage",bool(sharpen));gl->glDrawArrays(GL_TRIANGLES,0,3);
        gl->glReadPixels(0,0,256,192,GL_RGBA,GL_UNSIGNED_BYTE,(version?actual:frozen).data());
        ok=gl->glGetError()==GL_NO_ERROR&&(!version||actual==frozen);
    }
    gl->glDeleteTextures(1,&texture);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);
    return ok;
}
#endif
