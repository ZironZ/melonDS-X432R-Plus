// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanScanoutBatch.h"
#include "GPU_ColorOp.h"
#include "LayerCompositionRules.h"
#include "VulkanOBJSources.h"
#include "VulkanArtworkReadback.h"
#include "NativeArtworkColor.h"
#include "PixelCenterSampling.h"
#include "NDS.h"
#include "OBJSourceDecoder.h"
#include "VulkanRasterFixture.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>
#include <utility>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif
using namespace melonDS;
#include "CaptureOBJGLReference.h"
#include "NativeOBJGLReference.h"
#include "CaptureBGGLReference.h"
int RunVulkanBGMosaicNativeTests();

namespace
{
u32 BGRA(u32 color)
{
    const u32 rgb=((color<<18)&0xFC0000)|((color<<2)&0xFC00)|((color>>14)&0xFC);
    return 0xFF000000|rgb|((rgb&0xC0C0C0)>>6);
}
bool Check(bool ok,const char* message)
{
    if (!ok) std::fprintf(stderr,"Layer composition: %s\n",message);
    return ok;
}

bool TestNativeOBJCache(const Vulkan::Context& context)
{
    u32 writes=0;
    auto sources=std::make_unique<VulkanOBJSources>(context,[&]{++writes;return true;});
    std::vector<u8> bytes(256*1024,0x11);
    std::array<u16,256> palette{};
    NonStupidBitField<1024> dirty(0,512);
    sources->ObserveMemory(0,bytes.data(),u32(bytes.size()),dirty,palette.data(),nullptr);
    const auto layout=OBJSourceLayout::Decode(0,0,0,16);
    std::array<u32,VulkanOBJSources::Capacity> sourceOffsets;
    for(u32 row=0;row<sourceOffsets.size();++row)
    {
        sources->BeginBatch(0);palette[1]=row+1;
        sources->ObservePalettes(0,palette.data(),nullptr);
        const u32 source=sources->Find(0,layout);
        if(!Check(source!=VulkanOBJSources::NoSource,"cache admits a distinct pinned artwork revision"))return false;
        sourceOffsets[row]=source;
        if(!Check(source==row*VulkanOBJSources::SlotPixels,"queued rows prevent artwork slot reuse"))return false;
        if(!Check(sources->Find(0,layout)==source,"unchanged artwork reuses its immutable revision"))return false;
        sources->PinRowSource(row,source);
    }
    sources->BeginBatch(0);palette[1]=600;sources->ObservePalettes(0,palette.data(),nullptr);
    if(!Check(sources->Find(0,layout)==VulkanOBJSources::NoSource,"a full pinned cache must fail instead of corrupting queued rows"))return false;
    sources->ClearRows(255,1);
    if(!Check(sources->Find(0,layout)==sourceOffsets[255],"only the retired row's source slot is eligible for reuse"))return false;
    sources->Reset();
    // Reset must force a fresh snapshot even if the dirty tracker reports no
    // writes; savestate loads can replace memory outside this renderer cache.
    dirty.Clear();bytes[0]=0x22;
    sources->ObserveMemory(0,bytes.data(),u32(bytes.size()),dirty,palette.data(),nullptr);
    if(!Check(sources->Find(0,layout)==0&&writes==sourceOffsets.size()+2,"reset retires sources and rebuilds a coherent artwork snapshot"))return false;
    std::puts("Native OBJ cache: exact reuse, 512 pinned revisions, exhaustion, retirement and reset passed");
    return true;
}

bool TestLargeNativeOBJCache(const Vulkan::Context& context)
{
    VulkanOBJSources sources(context,[]{return true;});
    std::vector<u8> bytes(256*1024,0x11);std::array<u16,256> palette{};palette[1]=31;
    sources.ObserveMemory(0,bytes.data(),bytes.size(),NonStupidBitField<1024>(0,512),palette.data(),nullptr);
    const auto small=OBJSourceLayout::Decode(0,0,0,16);auto large=small;
    large.Width=large.Height=128;large.Stride=512;
    const u32 source=sources.Find(0,large);
    if(!Check(source==0,"large source starts in an empty four-block range")||
       !Check(!sources.RequestReconstruction(source),"native-only source cache must not request a neural product")||
       !Check(sources.GetInfo().range==VkDeviceSize(sources.Capacity)*sources.SlotPixels*sizeof(u32),"larger sources increased native cache allocation"))return false;
    sources.PinRowSource(0,source);std::vector<u32> before,after;
    if(!ReadReconstructedArtwork(context,sources,source,128*128,before))return false;
    for(u32 p:before)if(!Check(p==EncodeNativeArtworkColor(0xFF00003Eu),"large source decoding or multi-block upload differs"))return false;
    for(u32 revision=0;revision<sources.Capacity+4;++revision){
        sources.BeginBatch(0);palette[1]=u16(100+revision);sources.ObservePalettes(0,palette.data(),nullptr);
        const u32 next=sources.Find(0,small);
        if(!Check(next!=sources.NoSource&&next>=4*sources.SlotPixels,"small-source churn overlaps a pinned large revision"))return false;
    }
    if(!ReadReconstructedArtwork(context,sources,source,128*128,after)||
       !Check(after==before,"queued large source bytes changed under cache pressure"))return false;
    sources.ClearRows(0,1);sources.BeginBatch(0);
    const u32 fresh=sources.Find(0,large);
    if(!Check(fresh==source,"released oldest multi-block range was not reused")||
       !ReadReconstructedArtwork(context,sources,fresh,128*128,after)||
       !Check(after!=before,"recycled multi-block source returned stale bytes"))return false;
    sources.Reset();sources.ObserveMemory(0,bytes.data(),bytes.size(),NonStupidBitField<1024>(0,512),palette.data(),nullptr);
    const u32 reset=sources.Find(0,large);std::vector<u32> resetPixels;
    if(!ReadReconstructedArtwork(context,sources,reset,128*128,resetPixels)||!Check(resetPixels==after,"reset changed a large source revision"))return false;
    std::puts("Large native OBJ cache: exact four-block uploads, unchanged budget, pinned churn, whole-revision reuse and reset passed");
    return true;
}

using TestScenes::RasterFixture;

// Use the order and integer blending block from the production GL compositor,
// with already-sampled operands. Sampling/provenance are tested independently.
#ifdef OGLRENDERER_ENABLED
bool RenderSampledLayersGL(const std::vector<u32>& operands,const std::vector<u32>& state,size_t count,
    std::vector<u32>& actual,const std::vector<float>* coverage=nullptr)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);
    if (!context.create()) return Check(false,"GL reference context unavailable");
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();
    if (!context.makeCurrent(&surface)) return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DCompositorFS.glsl");
    QFile rules(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/../LayerCompositionRules.h");
    if (!file.open(QIODevice::ReadOnly)||!rules.open(QIODevice::ReadOnly)) return false;
    auto original=file.readAll();original.replace("\r\n","\n");
    const auto begin=original.indexOf("    for (int prio = 3; prio >= 0; prio--)",original.indexOf("vec4 CompositeLayers"));
    const auto end=original.indexOf("    if (uSplit3DSemantics)",begin);
    if (begin<0||end<0) return false;
    const auto exposedBegin=original.indexOf("ivec4 ResolveExposedWinner(");
    const auto exposedEnd=original.indexOf("\nbool UseAffineConstantBackdropUnderlay",exposedBegin);
    const auto coverageBegin=original.indexOf("    // Cheap affine-BG presentation experiment.");
    // Extract only the BG coverage block. Following presentation stages can
    // depend on OBJ inputs which this BG reference deliberately does not bind.
    const QByteArray blockEnd = "\n    }\n";
    const auto coverageEnd = original.indexOf(blockEnd, coverageBegin);
    if(exposedBegin<0||exposedEnd<0||coverageBegin<0||coverageEnd<0)return false;
    QByteArray source="#version 430\n"+rules.readAll()+
        (coverage?"\nconst bool TestCoverage=true;\n":"\nconst bool TestCoverage=false;\n")+R"(
layout(std430,binding=0) readonly buffer Colors {uint colors[];};
layout(std430,binding=1) readonly buffer State {uint states[];};
layout(std430,binding=2) readonly buffer Coverage {float coverageData[];};
layout(location=0) out uint result;
int gBlendCnt,gBlendEffect;ivec3 gBlendCoef;
uniform uint TestWidth,TestCount;
const bool uUseEnhancedOBJPresentationCoverage=false;
// This fixture supplies enhanced text coverage and already sampled 3D.
// Match UseBilinearAffineBGPresentation below and the unsplit compositor.
const bool uBilinearAffineBGPresentation=false, uSplit3DSemantics=false;
const int uLayerFilterMode=0,LayerFilter_Spline36=1,DebugPath_FilteredOBJ=0,DebugPath_OBJ=0;
const bool uAffineSourceEnhancementOnly=false;
// Colors already contains sampled operands. There are no source texture
// bindings or neighboring scanlines in this order/effects reference.
const bool uWindowedAffineFilterInput=false;
#define WindowedAffineFilterInput(tex, rgb, line, layer, xpos) (rgb)
int LayerDebugPath(int bg){return 0;}
bool UseBilinearAffineBGPresentation(int bg){return false;}
bool UseAnyEnhancedTextBGPresentation(int bg){return TestCoverage;}
ivec4 ApplyBrightnessEffect(ivec4 color,int effect,int evy)
{
 if(effect==2)return color+(((ivec4(63)-color)*evy+8)>>4);
 if(effect==3)return color-((color*evy+7)>>4);
 return color;
}
)";
    source+=original.mid(exposedBegin,exposedEnd-exposedBegin);
    source+=R"(
void main(){
 uint pixel=uint(gl_FragCoord.y)*TestWidth+uint(gl_FragCoord.x);if(pixel>=TestCount)discard;uint base=pixel*6u;
 uint config=pixel*4u;
 ivec4 gBGPrio=ivec4((uvec4(states[config])>>uvec4(0,2,4,6))&3u);
 gBlendCnt=int(states[config+1u]);gBlendEffect=(gBlendCnt>>6)&3;
 gBlendCoef=ivec3((uvec3(states[config+2u])>>uvec3(0,8,16))&31u);
 uint winsel=states[config+3u];
 bool gEnableOBJ=true;bool gEnable3D=(colors[base] & 0x40000000u)!=0u;
 vec4 layercol[6];
 for(uint l=0u;l<5u;++l){uint c=colors[base+l];
  float a=(c>>24u)==0u?0.0:1.0;
  if(TestCoverage&&l<4u&&a>0.0)a=coverageData[pixel*4u+l];
  if(l==0u&&gEnable3D)a=float(((c>>24u)&31u)*8u)/255.0;
  if(l==4u&&(c&0xC0000000u)==0xC0000000u)a=float(((c>>24u)&31u)*8u)/255.0;
  layercol[l]=vec4(vec3((uvec3(c)>>uvec3(0,8,16))&63u)*4.0/255.0,a);
 }
 uint obj=colors[base+4u];uint f=obj>>24u;
 ivec4 objflags=ivec4((f&128u)!=0u?((f&64u)!=0u?2:1):0,0,0,int((winsel>>8u)&3u));
 ivec4 col1=ivec4(0,0,0,32),col2=ivec4(0),col3=ivec4(0);
 uint back=colors[base+5u];col1.rgb=ivec3((uvec3(back)>>uvec3(0,8,16))&63u);
 int mask1=32,mask2=0,mask3=0,specialType=0,specialType2=0,debugPath1=0;
 float visualCoverage1=1.0,visualCoverage2=0.0,direct3DVisualCoverage=1.0;
 bool specialcase=false;vec4 objcoverage=vec4(1.0);
)";
    source+=original.mid(begin,end-begin);
    if(coverage)source+=original.mid(coverageBegin,coverageEnd+blockEnd.size()-coverageBegin);
    source+=R"(
 result=uint(col1.r)|(uint(col1.g)<<8u)|(uint(col1.b)<<16u);
})";
    QOpenGLShaderProgram program;
    if (!program.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 430\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}") ||
        !program.addShaderFromSourceCode(QOpenGLShader::Fragment,source)||!program.link()||!program.bind())
    {
        std::fprintf(stderr,"GL layer reference shader: %s\n",qPrintable(program.log()));
        return false;
    }
    const u32 width=std::min<u32>(count,1024),height=(count+width-1)/width;
    gl->glUniform1ui(program.uniformLocation("TestWidth"),width);gl->glUniform1ui(program.uniformLocation("TestCount"),u32(count));
    GLuint buffers[3],texture,fb,vao;
    gl->glGenBuffers(3,buffers);
    for(int i=0;i<2;++i){const auto& data=i?state:operands;gl->glBindBuffer(GL_SHADER_STORAGE_BUFFER,buffers[i]);
        gl->glBufferData(GL_SHADER_STORAGE_BUFFER,data.size()*4,data.data(),GL_STATIC_DRAW);gl->glBindBufferBase(GL_SHADER_STORAGE_BUFFER,i,buffers[i]);}
    if(coverage){gl->glBindBuffer(GL_SHADER_STORAGE_BUFFER,buffers[2]);
        gl->glBufferData(GL_SHADER_STORAGE_BUFFER,coverage->size()*sizeof(float),coverage->data(),GL_STATIC_DRAW);gl->glBindBufferBase(GL_SHADER_STORAGE_BUFFER,2,buffers[2]);}
    gl->glGenTextures(1,&texture);gl->glBindTexture(GL_TEXTURE_2D,texture);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_R32UI,int(width),int(height),0,GL_RED_INTEGER,GL_UNSIGNED_INT,nullptr);
    gl->glGenFramebuffers(1,&fb);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture,0);
    gl->glGenVertexArrays(1,&vao);gl->glBindVertexArray(vao);gl->glViewport(0,0,int(width),int(height));
    gl->glDrawArrays(GL_TRIANGLES,0,3);
    actual.resize(width*height);gl->glReadPixels(0,0,int(width),int(height),GL_RED_INTEGER,GL_UNSIGNED_INT,actual.data());
    actual.resize(count);
    const bool valid=gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteVertexArrays(1,&vao);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteTextures(1,&texture);gl->glDeleteBuffers(3,buffers);
    return Check(valid,"production OpenGL sampled-layer oracle failed");
}
bool CompareGL(const std::vector<u32>& operands,const std::vector<u32>& state,const std::vector<u32>& expected,
    std::vector<u32>* composed=nullptr)
{
    std::vector<u32> actual;
    if(!RenderSampledLayersGL(operands,state,expected.size(),actual))return false;
    if(composed)*composed=actual;
    return Check(actual==expected,"production OpenGL order/effects differ from Vulkan");
}

// Run the production capture shader after the independently checked GL scene.
// Compare RGB6 separately from the backends' different RGB8 expansion encodings.
bool CaptureGL(u32 width,u32 height,const std::vector<u32>& a,const std::vector<u32>& b,
    u32 mode,u32 eva,u32 evb,std::vector<u32>& result)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);
    if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();
    if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/CaptureFS.glsl");
    if(!file.open(QIODevice::ReadOnly))return false;
    QOpenGLShaderProgram program;
    const char* vertex="#version 140\nout vec4 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
        "fTexcoord=vec4(p,0,p.y);gl_Position=vec4(p*2.-1.,0,1);}";
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,vertex)||
        !program.addShaderFromSourceCode(QOpenGLShader::Fragment,file.readAll())||!program.link()||!program.bind())return false;
    struct alignas(16) Config
    {
        float InverseSize[2];int SourceA,SourceB,SourceBOffset,Mode,Weights[2];
        float Scroll[48][4];float SourceBColorFactor;
    } config{};
    static_assert(sizeof(Config)==816);
    config.InverseSize[0]=1.0f/width;config.InverseSize[1]=1.0f/height;
    config.Mode=mode;config.Weights[0]=eva;config.Weights[1]=evb;config.SourceBColorFactor=255;
    GLuint ubo,textures[3],fb,vao;
    gl->glGenBuffers(1,&ubo);gl->glBindBuffer(GL_UNIFORM_BUFFER,ubo);
    gl->glBufferData(GL_UNIFORM_BUFFER,sizeof(config),&config,GL_STATIC_DRAW);
    gl->glUniformBlockBinding(program.programId(),gl->glGetUniformBlockIndex(program.programId(),"ubCaptureConfig"),0);
    gl->glBindBufferBase(GL_UNIFORM_BUFFER,0,ubo);
    gl->glGenTextures(3,textures);
    for(int i=0;i<2;++i)
    {
        const GLenum target=i?GL_TEXTURE_2D_ARRAY:GL_TEXTURE_2D;
        gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(target,textures[i]);
        gl->glTexParameteri(target,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(target,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        if(i)gl->glTexImage3D(target,0,GL_RGBA8,width,height,1,0,GL_RGBA,GL_UNSIGNED_BYTE,b.data());
        else gl->glTexImage2D(target,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,a.data());
    }
    program.setUniformValue("InputTexA",0);program.setUniformValue("InputTexB",1);program.setUniformValue("uQuantizeRGB555",false);
    gl->glActiveTexture(GL_TEXTURE2);gl->glBindTexture(GL_TEXTURE_2D,textures[2]);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    gl->glGenFramebuffers(1,&fb);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[2],0);
    gl->glGenVertexArrays(1,&vao);gl->glBindVertexArray(vao);gl->glViewport(0,0,width,height);
    gl->glDrawArrays(GL_TRIANGLES,0,3);result.resize(width*height);
    gl->glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,result.data());
    const bool valid=gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteVertexArrays(1,&vao);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteTextures(3,textures);gl->glDeleteBuffers(1,&ubo);
    return Check(valid,"production GL capture shader failed");
}
#endif

bool TestRecapture(const Vulkan::Context& context,u32 scale)
{
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init(VulkanScanoutProgram::Enhanced))return false;
    auto& frame=batch.Frame();
    // Source A is a changing backdrop. LCD brightness must not reach capture.
    for(u32 scenario=0;scenario<12;++scenario){
        const u32 mode=scenario<4?0:scenario<8?2:3;
        const u32 eva=mode==3?31:5,evb=mode==3?31:11;
        const u32 width=scenario%4?256:128;
        const u32 heights[]={128,64,128,192};
        frame.End=heights[scenario%4];
        const u32 start=((scenario+scenario/4)&3)*16384;
        const u32 count=width*frame.End*scale*scale;
        std::vector<u32> a(count),b(count),expected(count);
        for(u32 y=0;y<frame.End;++y){
            auto& row=frame.Rows[y];auto& e=row.Engines[0];
            row.CaptureWidth=width;
            row.CaptureOffset=VulkanScanoutLayout::LCDWords+65536+((start+width*y)&65535)/2;
            row.CaptureControl=(mode<<29)|eva|(evb<<8)|(2<<16)|((start/16384)<<18)|((scenario%4)<<20);
            e.Display=0x10000;e.Brightness=0x4010;
            e.Palette[0]=(y*719)&32767;
            const u32 first=UnpackCaptureColor(e.Palette[0]|32768);
            for(u32 x=0;x<width;++x){
                const u16 raw=u16((x+y*256)*619);
                if(!(x&1))row.SourceB[x/2]=raw;
                else row.SourceB[x/2]|=u32(raw)<<16;
                const u32 second=UnpackCaptureColor(raw);
                const u32 result=mode==0?first:UnpackCaptureColor(BlendCaptureColor(PackCaptureColor(first),
                    raw,std::min(eva,16u),std::min(evb,16u)));
                for(u32 dy=0;dy<scale;dy++)for(u32 dx=0;dx<scale;dx++){
                    u32 i=(y*scale+dy)*width*scale+x*scale+dx;
                    a[i]=(first<<2)|0xff000000u;b[i]=((second&0x003f3f3fu)<<2)|(second&0xff000000u);
                    expected[i]=result&0x003f3f3fu;
                }
            }
        }
        std::vector<u32> captured;
        if(!batch.Draw()||!batch.Capture(256,captured,2))return false;
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> gl;
        if(!CaptureGL(width*scale,frame.End*scale,a,b,mode,std::min(eva,16u),std::min(evb,16u),gl))return false;
#endif
        for(u32 i=0;i<count;++i){
            const u32 x=i%(width*scale),y=i/(width*scale),addr=(start+y/scale*width+x/scale)&65535;
            const u32 color=captured[(addr/256*scale+y%scale)*256*scale+addr%256*scale+x%scale];
            if(!Check((color&0x003f3f3fu)==expected[i]&&(color>>24)!=0,"capture wrapping, blend or brightness differs"))return false;
#ifdef OGLRENDERER_ENABLED
            if(!Check(((gl[i]>>2)&0x003f3f3fu)==expected[i]&&(gl[i]>>24)==255,"GL capture differs from CPU blend"))return false;
#endif
        }
    }
    return true;
}

bool TestCaptureOBJ(const Vulkan::Context& context, u32 scale)
{
    RasterFixture raster(context);if(!raster.Init(scale))return false;
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init(VulkanScanoutProgram::Enhanced))return false;
    const u32 width=256*scale,height=192*scale;
    std::vector<u32> source(width*height);
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)
        source[y*width+x]=(x+y)%5?0xFF000000|((x%32)*2)|(((y%32)*2)<<8)|0x00200000:0;
    if(!raster.Paint(source)||!batch.Seed(0,raster.Raster.View))return false;
    constexpr s16 transforms[][4]={{256,0,0,256},{-256,0,0,256},{0,-256,256,0},
        {128,0,0,128},{384,0,0,192},{256,128,0,256},{181,-181,181,181},
        {-192,64,128,320},{0,0,0,0},{32767,-32768,32767,32767}};
    for(bool doubled:{false,true})for(const auto& matrix:transforms)
    {
        const s32 bound=doubled?16:8;
        std::vector<u32> sampled(width*height),rear(width*height);
        for(u32 y=0;y<u32(bound)*scale;++y)for(u32 x=0;x<u32(bound)*scale;++x)
        {
            const s32 sx=(matrix[0]*(s32(2*x+1)-bound*s32(scale))+matrix[1]*(s32(2*y+1)-bound*s32(scale))+8*256*s32(scale))>>9;
            const s32 sy=(matrix[2]*(s32(2*x+1)-bound*s32(scale))+matrix[3]*(s32(2*y+1)-bound*s32(scale))+8*256*s32(scale))>>9;
            if(sx>=0&&sy>=0&&sx<s32(8*scale)&&sy<s32(8*scale))
            {
                sampled[y*width+x]=source[sy*width+sx];
                rear[y*width+x]=source[sy*width+sx+scale];
            }
        }
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> glSampled;
        if(!Check(CaptureOBJGLReference(scale,source,matrix,doubled,glSampled),"production OpenGL OBJ shaders execute"))return false;
        if(glSampled!=sampled)
        {
            const auto p=std::mismatch(glSampled.begin(),glSampled.end(),sampled.begin()).first-glSampled.begin();
            std::fprintf(stderr,"OBJ GL scale=%u double=%d matrix=%d,%d,%d,%d xy=%zu,%zu actual=%08x expected=%08x\n",
                scale,doubled,matrix[0],matrix[1],matrix[2],matrix[3],p%width,p/width,glSampled[p],sampled[p]);
            return Check(false,"OpenGL OBJ geometry/sampling differs from the exact affine oracle");
        }
        std::vector<u32> nativeSource(256*192), nativeExpected(width*height);
        for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x)
            nativeSource[y*256+x]=(x+y)%3?0xFF200000|(x*6)|((y*6)<<8):0;
        if(!CaptureOBJGLReference(scale,nativeSource,matrix,doubled,glSampled,1,0,0,true))return false;
        for(u32 y=0;y<u32(bound)*scale;++y)for(u32 x=0;x<u32(bound)*scale;++x)
        {
            const s32 nx=matrix[0]*(s32(2*x+1)-bound*s32(scale))+matrix[1]*(s32(2*y+1)-bound*s32(scale))+8*256*s32(scale);
            const s32 ny=matrix[2]*(s32(2*x+1)-bound*s32(scale))+matrix[3]*(s32(2*y+1)-bound*s32(scale))+8*256*s32(scale);
            if(nx>=0&&ny>=0&&nx<s32(8*512*scale)&&ny<s32(8*512*scale))
                nativeExpected[y*width+x]=nativeSource[(ny/(512*scale))*256+nx/(512*scale)];
        }
        if(!Check(glSampled==nativeExpected,"OpenGL native nearest OBJ differs from exact affine centers"))return false;
        const auto oldSpline=qgetenv("MELONDS_OBJ_SPLINE_REFERENCE");
        if(!oldSpline.isEmpty())
        {
            std::vector<u32> before,after;
            if(!CaptureOBJGLReference(scale,nativeSource,matrix,doubled,before,1,0,0,true,true,oldSpline.constData())||
               !CaptureOBJGLReference(scale,nativeSource,matrix,doubled,after,1,0,0,true,true))return false;
            if(!Check(before==after,"shared Spline36 extraction differs from the supplied pre-refactor OpenGL shader"))return false;
        }
#endif
        for(u32 scenario=0;scenario<4;++scenario)
        {
            auto& frame=batch.Frame();frame.End=16;
            const u32 underlay=scenario?0x1000003Eu:0u;
            const u32 owner=scenario==1?0:scenario==2?2:4;
            frame.MainOBJ[131072]=0x11;
            for(u32 y=0;y<frame.End;++y){
                auto& e=frame.Rows[y].Engines[0];
                e.Display=0x11000;e.Layers=16;e.OBJBase=y*128;e.OBJCount=0;e.Palette[128]=31<<16;
                std::fill_n(e.OBJMap,8,1u);
                for(u32 i=0;i<=4;++i){
                    if(i==owner&&scenario)
                        frame.Objects[e.OBJBase+e.OBJCount++]={0,256,0,0,0,0,0,0,8|(8<<16),131072,32,0,0,0x10000000u|(i<<8),~0u,0};
                    if(y<u32(bound)&&(i==1||i==3))
                        frame.Objects[e.OBJBase+e.OBJCount++]={0,bound,-bound/2*matrix[0]+(s32(y)-bound/2)*matrix[1]+1024,
                            -bound/2*matrix[2]+(s32(y)-bound/2)*matrix[3]+1024,matrix[0],matrix[2],matrix[1],matrix[3],
                            8|(8<<16),i-1,512,2,0,0xD0000020u|(i<<8),~0u,0};
                }
            }
            std::vector<u32> output;
            if(!batch.Draw()||!batch.Read(0,width*frame.End*scale,output))return false;
            for(u32 p=0;p<output.size();++p)
            {
                const u32 color=sampled[p]&&(scenario==0||owner>1)?sampled[p]:
                    rear[p]&&(scenario==0||owner>3)?rear[p]:underlay;
                if(output[p]!=BGRA(color))std::fprintf(stderr,"obj scale %u m %d,%d,%d,%d scenario %u xy %u,%u expected %08x actual %08x\n",
                    scale,matrix[0],matrix[1],matrix[2],matrix[3],scenario,p%width,p/width,BGRA(color),output[p]);
                if(!Check(output[p]==BGRA(color),"affine captured OBJ opacity, OAM order, or native underlay differs"))return false;
            }
        }
    }
#ifdef OGLRENDERER_ENABLED
    // Native pixel decomposition must also be exact near viewport edges, and
    // render/source grids may differ during a temporary presentation pass.
    const s16 matrix[4]={181,-181,181,181};
    for(u32 sourceScale:{2u,3u,4u})for(const auto position:{std::pair{-4,-4},std::pair{252,188}})
    {
        const u32 sw=256*sourceScale,sh=192*sourceScale;
        std::vector<u32> input(sw*sh);
        for(u32 y=0;y<sh;++y)for(u32 x=0;x<sw;++x)
            input[y*sw+x]=(x+y)%5?0xFF000000|((x%32)*2)|(((y%32)*2)<<8)|0x00200000:0;
        std::vector<u32> actual;
        if(!CaptureOBJGLReference(scale,input,matrix,true,actual,sourceScale,position.first,position.second))return false;
        for(s32 y=0;y<s32(height);++y)for(s32 x=0;x<s32(width);++x)
        {
            u32 expected=0;
            const s32 dx=x-position.first*s32(scale),dy=y-position.second*s32(scale);
            if(dx>=0&&dy>=0&&dx<s32(16*scale)&&dy<s32(16*scale))
            {
                const s32 nx=matrix[0]*(2*dx+1-16*s32(scale))+matrix[1]*(2*dy+1-16*s32(scale))+8*256*s32(scale);
                const s32 ny=matrix[2]*(2*dx+1-16*s32(scale))+matrix[3]*(2*dy+1-16*s32(scale))+8*256*s32(scale);
                if(nx>=0&&ny>=0&&nx<s32(8*512*scale)&&ny<s32(8*512*scale))
                    expected=input[(ny*sourceScale/(512*scale))*sw+nx*sourceScale/(512*scale)];
            }
            if(!Check(actual[y*width+x]==expected,"OpenGL exact captured OBJ differs with clipping or a different source grid"))return false;
        }
    }
#endif
    std::printf("Captured OBJ affine transforms, double bounds, subpixel alpha and OAM/native underlays passed (%ux)\n",scale);
    return true;
}

bool CheckMosaic(TestScenes::ScanoutBatch& batch,const std::vector<u32>& expected,s32 ox,s32 oy,
                 std::array<s32,4> m,bool wrap,u32 size,bool enabled)
{
    auto& frame=batch.Frame();frame.End=8;
    for(u32 y=0;y<frame.End;y++){
        auto& row=frame.Rows[y];row.CaptureWidth=256;row.CaptureOffset=VulkanScanoutLayout::LCDWords+65536+128*y;
        auto& e=row.Engines[0];e.Display=0x10400;e.Layers=4;e.Mosaic=size;
        std::fill_n(e.BGMap,8,1u);
        e.Control[2]=(wrap?8192:0)|(enabled?64:0);
        e.BG[2]={VulkanScanoutLayout::DirectBitmap,256|(256<<16),0,0,0,~0u,
            ox+m[1]*s32(y),oy+m[3]*s32(y),m[0],m[2],m[1],m[3]};
    }
    std::vector<u32> lcd,retained;
    if(!batch.Draw()||!batch.Read(0,expected.size(),lcd)||!batch.Capture(frame.End,retained,2))return false;
    for(size_t i=0;i<expected.size();i++)
        if(lcd[i]!=BGRA(expected[i])||(retained[i]&0x003f3f3fu)!=(expected[i]&0x003f3f3fu)){
            std::fprintf(stderr,"mosaic scale %u m %d,%d,%d,%d size %u enable %u p %zu expected %08x lcd %08x capture %08x\n",
                frame.Scale,m[0],m[1],m[2],m[3],size,enabled,i,BGRA(expected[i]),lcd[i],retained[i]);
            return false;
        }
    return true;
}

bool TestBGMosaic(const Vulkan::Context& context,u32 scale)
{
    RasterFixture raster(context);if(!raster.Init(scale))return false;
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init(VulkanScanoutProgram::Enhanced))return false;
    const u32 width=256*scale;
    std::vector<u32> source(width*192*scale);
    for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<width;++x)
        source[y*width+x]=(x+y)%7?0xFF000000u|((x%32)*2)|(((y%32)*2)<<8)|0x00200000u:0;
    if(!raster.Paint(source)||!batch.Seed(0,raster.Raster.View))return false;
    for(u32 size=0;size<16;++size)
    {
        const s32 originX=(s32(size%3)-1)*256,originY=256;
        const bool wrap=size==0||(size&1)!=0;
        std::vector<u32> expected(width*8*scale);
        for(u32 y=0;y<8*scale;++y)for(u32 x=0;x<width;++x)
        {
            s32 sx=originX/256+s32(x/scale)-(x/scale)%(size+1);
            if(wrap)sx=(sx+256)%256;
            expected[y*width+x]=sx>=0&&sx<256?source[((y/scale+1)*scale+(size?0:y%scale))*width+sx*scale+(size?0:x%scale)]:0;
        }
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> glSampled;
        if(!Check(CaptureBGMosaicGLReference(scale,source,size,originX,originY,wrap,glSampled),
            "production OpenGL capture-backed BG mosaic function executes")||
           !Check(glSampled==expected,"OpenGL BG mosaic differs from the exact admitted unit oracle"))return false;
#endif
        if(!CheckMosaic(batch,expected,originX,originY,{256,0,0,256},wrap,size,size!=0))return false;
    }
    return true;
}

bool TestAffineBGMosaic(const Vulkan::Context& context,u32 scale)
{
    RasterFixture raster(context);if(!raster.Init(scale))return false;
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init(VulkanScanoutProgram::Enhanced))return false;
    const u32 width=256*scale;
    std::vector<u32> source(width*192*scale);
    for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<width;++x)
        source[y*width+x]=(x+y)%7?0xFF000000u|((x%32)*2)|(((y%32)*2)<<8)|0x00200000u:0;
    if(!raster.Paint(source)||!batch.Seed(0,raster.Raster.View))return false;
    const std::array<s32,4> matrices[]{
        {256,0,0,256},{384,64,64,192},{-256,128,64,256},
        {0,-256,128,0},{128,-64,-64,384},{511,192,0,128}};
    u64 compared=0;
    for(u32 test=0;test<std::size(matrices);++test)for(bool wrap:{false,true})
    {
        const auto& m=matrices[test];
        const s32 ox=test&1?-129:128*256+129,oy=(m[2]<0?128:32)*256+127;
        const u32 size=test%3==0?0:test%3==1?2:15;
        std::vector<u32> expected(width*8*scale);
        for(u32 y=0;y<8*scale;++y)for(u32 x=0;x<width;++x)
        {
            // Independent of the shader's split native address and capture phase.
            const s32 blockX=s32((x/scale)/(size+1)*(size+1)), line=s32(y/scale);
            s32 sx=FloorAffineSample((ox+m[0]*blockX+m[1]*line)*s32(scale),256);
            s32 sy=FloorAffineSample((oy+m[2]*blockX+m[3]*line)*s32(scale),256);
            if(wrap){sx=WrapAffineSample(sx,width);sy=WrapAffineSample(sy,width);}
            expected[y*width+x]=sx>=0&&sx<s32(width)&&sy>=0&&sy<s32(192*scale)?source[sy*width+sx]:0;
        }
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> reference;
        if(!Check(CaptureBGMosaicGLReference(scale,source,size,ox,oy,wrap,reference,m,true),
            "production OpenGL affine mosaic reference executes")||
           !Check(reference==expected,"affine mosaic block origin differs from production GL"))return false;
#endif
        if(!CheckMosaic(batch,expected,ox,oy,m,wrap,size,true))return false;
        compared+=expected.size();
    }
    std::printf("Affine captured BG mosaic %ux: %llu exact GL-coordinate/LCD/re-capture pixels\n",scale,(unsigned long long)compared);
    return true;
}
}

#ifdef OGLRENDERER_ENABLED
bool VulkanLayersGLReference(const std::vector<u32>& colors, const std::vector<u32>& state,
                            const std::vector<u32>& expected)
{
    return CompareGL(colors, state, expected);
}
bool VulkanFractionalLayersGLReference(const std::vector<u32>& colors,const std::vector<u32>& state,
    const std::vector<float>& coverage,std::vector<u32>& actual)
{
    return RenderSampledLayersGL(colors,state,colors.size()/6,actual,&coverage);
}
#endif

int RunVulkanBGMosaicTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-mosaic-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,3u,4u})if(!TestBGMosaic(context,scale)||!TestAffineBGMosaic(context,scale))return 1;
    if(RunVulkanBGMosaicNativeTests()!=0)return 1;
    std::puts("Captured BG mosaic: all 15 widths, signed origins, clipping/wrapping, LCD and re-capture passed (2x/3x/4x)");
    return 0;
}

int RunVulkanLayersTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-layers-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,3u,4u})
        if(!TestCaptureOBJ(context,scale)||!TestRecapture(context,scale))return 1;
    std::puts("Captured OBJ, capture blending, sizes, wrapping and brightness exclusion passed");
    return 0;
}

int RunVulkanFilteredOBJTests(bool exact)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-filtered-obj-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.GPU2D_A.Enabled=true;
    gpu.MapVRAM_AB(0,0x82);
    std::array<u16,256> palette {};
    for (u32 i=0;i<256;++i) { palette[i]=u16(i*719);gpu.WritePalette<u16>(0x200+i*2,palette[i]); }
    for (u32 i=0;i<64;++i)gpu.WriteVRAM_AOBJ<u8>(i,i%5?u8(i+1):0);
    const auto layout=OBJSourceLayout::Decode(0x2000,0,0,16);
    std::vector<u32> source(256*192),artwork(64);
    DecodeOBJSource(layout,gpu.VRAM_A,0x3FFFF,palette.data(),nullptr,artwork.data(),8);
    for (u32 y=0;y<8;++y)std::copy_n(artwork.data()+y*8,8,source.data()+y*256);
    constexpr s16 matrices[][4]={{256,0,0,256},{-256,0,0,256},{0,-256,256,0},{128,0,0,128},
        {384,0,0,192},{256,128,0,256},{181,-181,181,181},{-192,64,128,320},{0,0,0,0}};
    u64 different=0,compared=0,boundaryTies=0;u32 maxError=0;
    for(u32 scale:{2u,4u})
    {
        TestScenes::ScanoutBatch batch(context,scale);
        if(!batch.Init(VulkanScanoutProgram::Spline36))return 1;
        auto& frame=batch.Frame();frame.End=16;frame.FilterOBJ=1;
        std::memcpy(frame.MainOBJ,gpu.VRAM_A,64);
        for(bool doubled:{false,true})for(const auto& m:matrices)
        {
            const s32 bound=doubled?16:8;
            for(u32 y=0;y<frame.End;++y){
                auto& e=frame.Rows[y].Engines[0];e.Display=0x11000;e.Layers=16;
                e.Palette[0]=1|(3<<5)|(5<<10);
                std::memcpy(e.Palette+128,palette.data(),512);
                e.OBJBase=y*128;e.OBJCount=y<u32(bound);
                frame.Objects[e.OBJBase]={0,bound,-bound/2*m[0]+(s32(y)-bound/2)*m[1]+1024,
                    -bound/2*m[2]+(s32(y)-bound/2)*m[3]+1024,m[0],m[2],m[1],m[3],
                    8|(8<<16),0,64,1,0,0x10000020u,~0u,0};
            }
            std::vector<u32> actual;
            if(!batch.Draw()||!batch.Read(0,frame.End*256*scale*scale,actual))return 1;
#ifdef OGLRENDERER_ENABLED
            std::vector<u32> gl;
            if(!CaptureOBJGLReference(scale,source,m,doubled,gl,1,0,0,true,true))return 1;
            for(u32 p=0;p<actual.size();++p)
            {
                const s32 x=p%(256*scale),y=p/(256*scale),den=512*scale;
                const s32 nx=m[0]*(2*x+1-bound*s32(scale))+m[1]*(2*y+1-bound*s32(scale))+8*256*s32(scale);
                const s32 ny=m[2]*(2*x+1-bound*s32(scale))+m[3]*(2*y+1-bound*s32(scale))+8*256*s32(scale);
                const bool inside=x<bound*s32(scale)&&y<bound*s32(scale)&&nx>=0&&ny>=0&&nx<8*den&&ny<8*den;
                const bool opaque=inside&&(source[(ny/den)*256+nx/den]>>24)!=0;
                if(opaque!=bool(gl[p]>>24))
                {
                    // A canonical center on a texel boundary can interpolate
                    // to its other side in GL. Retain the strict integer
                    // ownership oracle and report these GL differences.
                    const bool tie=nx>=0&&ny>=0&&nx<=8*den&&ny<=8*den&&(!(nx%den)||!(ny%den));
                    if(!Check(tie,"filtered OBJ GL coverage differs away from a proven boundary tie"))return 1;
                    ++boundaryTies;
                }
                if(!opaque) { if(!Check(actual[p]==BGRA(0x000A0602),"filtered OBJ changes canonical transparency/coverage"))return 1;continue; }
                if(!(gl[p]>>24)) { if(!Check(actual[p]!=BGRA(0x000A0602),"filtered OBJ loses an opaque canonical owner"))return 1;continue; }
                const u32 color=(((actual[p]>>18)&63))|(((actual[p]>>10)&63)<<8)|(((actual[p]>>2)&63)<<16);
                bool mismatch=false;
                for(u32 s:{0u,8u,16u})
                {
                    const u32 a=(color>>s)&63,b=(gl[p]>>s)&63,error=a>b?a-b:b-a;
                    maxError=std::max(maxError,error);mismatch|=error!=0;
                    // At half-texel support boundaries GL can choose the
                    // neighboring six-tap window. Its min/max clamp includes
                    // zero-weight taps, so those ties can differ by two steps.
                    const bool supportTie=!(nx%(den/2))||!(ny%(den/2));
                    if(error>(supportTie?2u:1u))
                    {
                        std::fprintf(stderr,"OBJ filter scale=%u double=%d matrix=%d,%d,%d,%d xy=%u,%u GL=%08x VK=%08x delta=%u\n",
                            scale,doubled,m[0],m[1],m[2],m[3],p%(256*scale),p/(256*scale),gl[p],color,error);
                        Check(false,"filtered OBJ exceeds the documented numerical bounds against OpenGL");return 1;
                    }
                }
                ++compared;different+=mismatch;
            }
#endif
        }
    }
    std::printf("Filtered OBJ: %llu opaque comparisons, %llu small color differences, max RGB6 error %u; %llu GL boundary ties; canonical ownership exact\n",
        static_cast<unsigned long long>(compared),static_cast<unsigned long long>(different),maxError,static_cast<unsigned long long>(boundaryTies));
    return exact&&(different||boundaryTies)?1:0;
}

int RunVulkanOBJSourceTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-obj-source-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
    if(!TestNativeOBJSourceGL())return 1;
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    return TestNativeOBJCache(context)&&TestLargeNativeOBJCache(context)?0:1;
}
