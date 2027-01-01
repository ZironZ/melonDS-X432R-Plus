// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ComputeTextureSamplers.h"
#include "TextureAF.h"

namespace melonDS::OpenGL
{
inline GLuint ProbeProgram(bool compute)
{
    GLuint program = glCreateProgram();
    auto attach = [&](GLenum type, const std::string& source) {
        GLuint shader = glCreateShader(type);
        const char* text = source.c_str();
        glShaderSource(shader, 1, &text, nullptr);
        glCompileShader(shader);
        glAttachShader(program, shader);
        glDeleteShader(shader);
    };
    if (compute) attach(GL_COMPUTE_SHADER, TextureAF::ComputeSource(false));
    else
    {
        attach(GL_VERTEX_SHADER, R"(#version 140
void main() {
    gl_Position=vec4(gl_VertexID==1 ? 3.0 : -1.0,gl_VertexID==2 ? 3.0 : -1.0,0,1);
})");
        attach(GL_FRAGMENT_SHADER, std::string("#version 140\nuniform sampler2DArray probeTex;\n") +
            TextureAF::Samples + "\nout vec4 color; void main(){color=sampleAF(ivec2(gl_FragCoord.xy));}");
    }
    glLinkProgram(program);
    GLint linked=0;
    glGetProgramiv(program,GL_LINK_STATUS,&linked);
    if (linked) return program;
    glDeleteProgram(program);
    return 0;
}

inline TextureAF::Result ProbeAF(bool compute, float level)
{
    using namespace TextureAF;
    const GLuint program = ProbeProgram(compute);
    if (!program) return Result::Inconclusive;
    GLint oldProgram, active, bound, oldSampler=0, pack, unpack;
    glGetIntegerv(GL_CURRENT_PROGRAM,&oldProgram);
    glGetIntegerv(GL_ACTIVE_TEXTURE,&active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY,&bound);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING,&pack);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING,&unpack);
    glBindBuffer(GL_PIXEL_PACK_BUFFER,0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
    const GLenum stores[] = {GL_UNPACK_ALIGNMENT,GL_UNPACK_ROW_LENGTH,GL_UNPACK_IMAGE_HEIGHT,
        GL_UNPACK_SKIP_PIXELS,GL_UNPACK_SKIP_ROWS,GL_UNPACK_SKIP_IMAGES,GL_PACK_ALIGNMENT,
        GL_PACK_ROW_LENGTH,GL_PACK_SKIP_ROWS,GL_PACK_SKIP_PIXELS};
    GLint saved[10];
    for (int i=0;i<10;++i)
    {
        glGetIntegerv(stores[i],&saved[i]);
        glPixelStorei(stores[i],i==0 || i==6 ? 1 : 0);
    }
    if (glBindSampler)
    {
        glGetIntegerv(GL_SAMPLER_BINDING,&oldSampler);
        glBindSampler(0,0);
    }
    GLuint tex;
    glGenTextures(1,&tex);
    constexpr auto target = GL_TEXTURE_2D_ARRAY;
    glBindTexture(target,tex);
    glTexParameteri(target,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(target,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameterf(target,0x84fe,level);
    for (int i=0;i<Levels;++i)
        glTexImage3D(target,i,GL_RGBA8,Size>>i,Size>>i,2,0,GL_RGBA,GL_UNSIGNED_BYTE,Mip(i).data());
    glUseProgram(program);
    Output out{};
    if (compute)
    {
        GLint buffer, indexed;
        GLint64 start, size;
        glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING,&buffer);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING,1,&indexed);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START,1,&start);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE,1,&size);
        GLuint ssbo, sampler;
        glGenSamplers(1,&sampler);
        glSamplerParameteri(sampler,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR);
        glSamplerParameteri(sampler,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glSamplerParameterf(sampler,0x84fe,level);
        glBindSampler(0,sampler);
        glGenBuffers(1,&ssbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER,1,ssbo);
        glBufferData(GL_SHADER_STORAGE_BUFFER,sizeof(out),out.data(),GL_STREAM_READ);
        glDispatchCompute(Width/8,Height/8,1);
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER,0,sizeof(out),out.data());
        if (indexed && size>0) glBindBufferRange(GL_SHADER_STORAGE_BUFFER,1,indexed,start,size);
        else glBindBufferBase(GL_SHADER_STORAGE_BUFFER,1,indexed);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER,buffer);
        glDeleteBuffers(1,&ssbo);
        glDeleteSamplers(1,&sampler);
    }
    else
    {
        GLint draw,read,vao,rb,viewport[4];
        GLboolean mask[4];
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
        glGetIntegerv(GL_RENDERBUFFER_BINDING,&rb);
        glGetIntegerv(GL_VIEWPORT,viewport);
        glGetBooleani_v(GL_COLOR_WRITEMASK,0,mask);
        const GLenum caps[]={GL_SCISSOR_TEST,GL_DEPTH_TEST,GL_STENCIL_TEST,GL_CULL_FACE,
                             GL_RASTERIZER_DISCARD,GL_COLOR_LOGIC_OP,GL_DITHER};
        GLboolean enabled[7];
        for(int i=0;i<7;++i){enabled[i]=glIsEnabled(caps[i]);glDisable(caps[i]);}
        const bool blend=glIsEnabledi(GL_BLEND,0);
        glDisablei(GL_BLEND,0);
        glColorMaski(0,true,true,true,true);
        GLuint fbo,color,array;
        glGenVertexArrays(1,&array);
        glBindVertexArray(array);
        glGenFramebuffers(1,&fbo);
        glBindFramebuffer(GL_FRAMEBUFFER,fbo);
        glGenRenderbuffers(1,&color);
        glBindRenderbuffer(GL_RENDERBUFFER,color);
        glRenderbufferStorage(GL_RENDERBUFFER,GL_RGBA8,Width,Height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_RENDERBUFFER,color);
        if(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE)
        {
            glViewport(0,0,Width,Height);
            glDrawArrays(GL_TRIANGLES,0,3);
            glReadPixels(0,0,Width,Height,GL_RGBA,GL_UNSIGNED_BYTE,out.data());
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
        glBindFramebuffer(GL_READ_FRAMEBUFFER,read);
        glBindVertexArray(vao);
        glBindRenderbuffer(GL_RENDERBUFFER,rb);
        glDeleteVertexArrays(1,&array);
        glDeleteRenderbuffers(1,&color);
        glDeleteFramebuffers(1,&fbo);
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);
        glColorMaski(0,mask[0],mask[1],mask[2],mask[3]);
        if(blend) glEnablei(GL_BLEND,0);
        for(int i=0;i<7;++i) if(enabled[i]) glEnable(caps[i]);
    }
    glUseProgram(oldProgram);
    glDeleteProgram(program);
    glBindTexture(target,bound);
    glDeleteTextures(1,&tex);
    if(glBindSampler) glBindSampler(0,oldSampler);
    for(int i=0;i<10;++i) glPixelStorei(stores[i],saved[i]);
    glBindBuffer(GL_PIXEL_PACK_BUFFER,pack);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER,unpack);
    glActiveTexture(active);
    return Evaluate(out);
}

inline int SelectAF(const TextureAF::Filter& filter, bool compute, float& level)
{
    level=0;
    if (!filter.Filtered()) return 0;
    GLfloat limit=1;
    if (HasSamplerAnisotropy()) glGetFloatv(0x84ff,&limit);
    const float requested=std::min(limit,float(filter.MaxAnisotropy()));
    std::string key = compute ? "GL Compute" : "GL Classic";
    for (GLenum field : {GL_VENDOR,GL_RENDERER,GL_VERSION})
        if (auto value=glGetString(field)) key+=" "+std::string(reinterpret_cast<const char*>(value));
    int taps=TextureAF::Select(filter,limit,key,[&]{return ProbeAF(compute,requested);});
    if (limit>1) level=taps ? 1 : requested;
    return taps;
}
}
