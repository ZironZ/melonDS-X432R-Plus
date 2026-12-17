// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanNativeLayerUpscale.h"
#include "VulkanNativeLayerResolve.h"
#include "VulkanArtworkReadback.h"
#include "VulkanLayerProbe.h"
#include "VulkanScanoutBatch.h"
#include "LayerCompositionRules.h"
#include "GPU_ColorOp.h"
#include "VulkanRasterFixture.h"
#include "RendererDebug.h"
#include <array>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOpenGLContext>
#include <QOffscreenSurface>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif
using namespace melonDS;
int RunVulkanOrdinaryLayerNativeTests();
#ifdef OGLRENDERER_ENABLED
bool VulkanLayersGLReference(const std::vector<u32>& colors,const std::vector<u32>& state,const std::vector<u32>& expected);
#endif
namespace {
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Native layer upscale: %s\n",why);return ok;}
constexpr u32 ForegroundCandidate=1u<<30;
constexpr u32 SecondPlane=1u<<20; // GL control, stripped before uploading scanout rows
template<class Row>
VulkanNativeLayerPixel NativeReference(const DisplayCaptureLayerPixel& pixel,
    const Row& row)
{
    u32 first=row.Backdrop|0x20000000u,second=0,p1=4,p2=4;
    const auto insert=[&](u32 color,u32 priority){second=first;p2=p1;first=color;p1=priority;};
    // Follow production GL prepass's back-to-front walk, independently of
    // the Vulkan/shared front-to-back key insertion.
    for(int priority=3;priority>=0;--priority)
    {
        for(int bg=3;bg>=0;--bg)
            if((pixel.WindowPriority&(1u<<bg))&&((row.Priorities>>(bg*2))&3u)==u32(priority)&&
                !(row.EnhancedMask&BGArtworkMask(bg))&&!(bg==0&&(row.EnhancedMask&1))&&
                (pixel.BG[bg]>>24)&&LayerTagSpecial(pixel.BG[bg]>>24)!=1)
                insert(pixel.BG[bg],priority);
        if((pixel.WindowPriority&16)&&!(row.EnhancedMask&16)&&(pixel.OBJ>>24)&&
            ((pixel.WindowPriority>>8)&3u)==u32(priority))insert(pixel.OBJ,priority);
    }
    const u32 tag=first>>24,tag2=second>>24,mask=LayerTagMask(tag),mask2=LayerTagMask(tag2),special=LayerTagSpecial(tag);
    const u32 effect=LayerColorEffect(mask,mask2,special,tag&31,row.Blend,(row.Blend>>6)&3,
        row.Factors&31,(row.Factors>>8)&31,(row.Factors>>16)&31,pixel.WindowPriority&32)&7;
    const u32 flags=(pixel.WindowPriority&1)|((pixel.WindowPriority&32)?2u:0u)|(effect<<2);
    const auto rgba=[](u32 color){const u32 tag=color>>24;
        u32 rgba=0;for(u32 c=0;c<3;++c)rgba|=((((color>>(c*8))&63u)*255u+31u)/63u)<<(c*8);
        return rgba|((!tag?0u:LayerTagSpecial(tag)==3?((tag&31)*255u+15u)/31u:255u)<<24);};
    return {rgba(first),rgba(second),mask|(mask2<<8)|((special|(p1<<2)|(p2<<5))<<16)|(flags<<24)};
}
template<class Row>
void PopulateScene(u32 screen,u32 y,Row& row,DisplayCaptureLayerPixel* pixels)
{
    row={};row.Backdrop=0x00100804;row.Priorities=(y/24)%4|(((y/24+1)%4)<<2)|
        (((y/24+2)%4)<<4)|(((y/24+3)%4)<<6);
    row.Blend=63u|(63u<<8)|(((y/24)%4)<<6);row.Factors=8u|(8u<<8)|(7u<<16);
    for(u32 x=0;x<256;++x)
    {
        auto& p=pixels[x];p={};
        p.BG[0]=(x+y)%7?0x01000000u|((x/2+y/2+screen)&1?0x003E00u:0x00003Eu):0;
        p.BG[1]=0x02000000u|(((x/3+y/3)&1)?0x3E0000u:0x003E3Eu);
        p.BG[2]=(x+y)%5?0x04000000u|((x*7+y*3)&63u)|(((y*9)&63u)<<8):0;
        p.BG[3]=0x08000000u|((x*11)&63u)|(((y*5+screen*7)&63u)<<16);
        if(x>=32&&x<96&&y>=24&&y<72){const u32 tag=x<48?16u:x<64?128u:200u;p.OBJ=(tag<<24)|0x001E0E20u;}
        p.WindowPriority=((x/32)%3==0?63u:(x/32)%3==1?62u:47u)|(((x/24)%4)<<8);
        if(y%17==0)p.WindowPriority&=~32u;
    }
}
#ifdef OGLRENDERER_ENABLED
bool Reference(const std::vector<VulkanNativeLayerPixel>& input,u32 width,u32 height,u32 scale,u32 layers,bool legacy,
               std::vector<VulkanReconstructedLayerPixel>& output,const QString& shaderPath){
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();QFile file(shaderPath);if(!file.open(QIODevice::ReadOnly))return false;
    auto code=file.readAll();const auto v=code.indexOf("#version"),e=code.indexOf('\n',v);const auto version=code.mid(v,e-v+1);code.remove(v,version.size());code.prepend(version);
    QOpenGLShaderProgram program;
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 140\nuniform vec2 OutputSize;smooth out vec4 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);fTexcoord=vec4(0,0,p*OutputSize);gl_Position=vec4(p*2.-1.,0,1);}")||
       !program.addShaderFromSourceCode(QOpenGLShader::Fragment,code))return false;
    const char* names[]{"oTopColor","oSecondColor","oMeta","oCoverage"};
    using BindFrag=void(*)(GLuint,GLuint,const char*);
    auto bindFrag=reinterpret_cast<BindFrag>(context.getProcAddress("glBindFragDataLocation"));if(!bindFrag)return false;
    for(u32 i=0;i<4;++i)bindFrag(program.programId(),i,names[i]);
    if(!program.link()||!program.bind())return false;
    program.setUniformValue("OutputSize",float(width*scale),float(height*scale));program.setUniformValue("uScaleFactor",int(scale));program.setUniformValue("uLegacyFilterBehavior",legacy);
    program.setUniformValue("NativeTopColorTex",0);program.setUniformValue("NativeSecondColorTex",1);program.setUniformValue("NativeMetaTex",2);
    GLuint textures[7],fb,vao;gl->glGenTextures(7,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    for(u32 i=0;i<7;++i){gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(GL_TEXTURE_2D,textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width*(i<3?1:scale),height*(i<3?1:scale),0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);}
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);
    const GLenum attachments[]{GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1,GL_COLOR_ATTACHMENT2,GL_COLOR_ATTACHMENT3};
    for(u32 i=0;i<4;++i)gl->glFramebufferTexture2D(GL_FRAMEBUFFER,attachments[i],GL_TEXTURE_2D,textures[i+3],0);
    gl->glDrawBuffers(4,attachments);gl->glViewport(0,0,width*scale,height*scale);
    output.resize(width*height*scale*scale*layers);std::vector<u32> plane(width*height),pixels(width*height*scale*scale);
    for(u32 layer=0;layer<layers;++layer){
        for(u32 i=0;i<3;++i){for(u32 p=0;p<plane.size();++p){const auto& v=input[layer*plane.size()+p];plane[p]=i==0?v.Top:i==1?v.Second:v.Meta;}
            gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(GL_TEXTURE_2D,textures[i]);gl->glTexSubImage2D(GL_TEXTURE_2D,0,0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,plane.data());}
        gl->glDrawArrays(GL_TRIANGLES,0,3);
        for(u32 i=0;i<4;++i){gl->glReadBuffer(attachments[i]);gl->glReadPixels(0,0,width*scale,height*scale,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
            for(u32 p=0;p<pixels.size();++p){auto& v=output[layer*pixels.size()+p];if(i==0)v.Top=pixels[p];else if(i==1)v.Second=pixels[p];else if(i==2)v.Meta=pixels[p];else v.Coverage=pixels[p];}}
    }
    const bool ok=gl->glGetError()==GL_NO_ERROR;gl->glDeleteTextures(7,textures);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return ok;
}
template<class Row>
bool ResolveReference(const std::vector<VulkanReconstructedLayerPixel>& products,
    const std::vector<Row>& rows,u32 scale,std::vector<u32>& result,const std::vector<u32>* direct=nullptr,bool perRow=false,const std::vector<u32>* completed=nullptr,const std::vector<u32>* foreground=nullptr,bool debugTint=false)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DNativeResolveFS.glsl");if(!file.open(QIODevice::ReadOnly))return false;
    auto original=file.readAll();original.replace("\r\n","\n");
    const auto begin=original.indexOf("    if (uUseForegroundOverlay)"),orderBegin=original.indexOf("int SourceRank("),orderEnd=original.indexOf("vec3 DebugTintColor(");
    if(begin<0||orderBegin<0||orderEnd<orderBegin)return false;
    QByteArray fragment=R"(#version 430
uniform sampler2D UpscaledTopColorTex,UpscaledSecondColorTex,UpscaledMetaTex,UpscaledCoverageTex,UpscaledExactFinalTex,Direct3DTexture;
uniform bool uDirectEnabled,uUseExactFinalFallback,uForegroundEnabled;
#define uUseForegroundOverlay (uForegroundEnabled && (row.w&2u)!=0u)
uniform int uScaleFactor;
layout(std430,binding=0) readonly buffer State {uvec4 rows[];} state;
layout(location=0) out vec4 oColor;
    uniform bool uDebugTintBySource;
    const bool uNativeExactOutput=false;
ivec4 QuantizeColor(vec4 color){return ivec4(color*255.0)>>ivec4(2,2,2,3);}
vec4 FetchDirect3D(ivec2 coord){return texelFetch(Direct3DTexture,coord,0);}
)";
    const auto tintEnd=original.indexOf("#ifndef VULKAN_NATIVE_LAYER_RESOLVE",orderEnd);
    if(tintEnd<orderEnd)return false;
    fragment+=original.mid(orderBegin,tintEnd-orderBegin);
    fragment+=R"(
void main(){
 ivec2 coord=ivec2(gl_FragCoord.xy);uvec4 row=state.rows[coord.y/uScaleFactor];
 ivec4 gRowBGPrio=ivec4((uvec4(row.x)>>uvec4(0,2,4,6))&3u);bool gRowEnable3D=uDirectEnabled&&(row.w&1u)!=0u;
 int gRowBlendCnt=int(row.y),gRowBlendEffect=(gRowBlendCnt>>6)&3;
 ivec3 gRowBlendCoef=ivec3((uvec3(row.z)>>uvec3(0,8,16))&31u);
)";
    // This stand-alone GL resolver supplies its own direct texture and no
    // split-coverage input. Leave the GL color/effect equations untouched.
    fragment+="#define VULKAN_NATIVE_LAYER_RESOLVE\n";
    fragment+=original.mid(begin);
    // Each GL engine texture has its own 192-line neighborhood. The test packs
    // both routed LCDs into one image; remap neighboring metadata to the same
    // logical engine across the fixture's scanline swaps.
    fragment.replace("ivec2 metaSize = textureSize(UpscaledMetaTex, 0);","ivec2 metaSize = ivec2(256,192)*uScaleFactor;");
    fragment.replace("clamp(coord + (ivec2(x, y) * uScaleFactor),","clamp(ivec2(coord.x,coord.y%(192*uScaleFactor)) + (ivec2(x,y)*uScaleFactor),");
    fragment.replace("texelFetch(UpscaledMetaTex, sampleCoord, 0)",
        "texelFetch(UpscaledMetaTex,ivec2(sampleCoord.x,sampleCoord.y+int(((state.rows[sampleCoord.y/uScaleFactor].w^row.w)&4u)!=0u)*192*uScaleFactor),0)");
    QOpenGLShaderProgram program;
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 430\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}")||
        !program.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment)||!program.link()||!program.bind()){
        std::fprintf(stderr,"GL reference shader: %s\n",program.log().toUtf8().constData());return false;}
    const u32 width=256*scale,height=384*scale;
    std::vector<u32> plane(products.size()),states(rows.size()*4);
    for(u32 i=0;i<rows.size();++i){states[i*4]=rows[i].Priorities;states[i*4+1]=rows[i].Blend;states[i*4+2]=rows[i].Factors;
        states[i*4+3]=u32(!perRow||(rows[i].EnhancedMask&1u))|((rows[i].EnhancedMask&ForegroundCandidate)?2u:0u)|
            ((rows[i].EnhancedMask&SecondPlane)?4u:0u);}
    GLuint textures[7],fb,vao,stateBuffer;gl->glGenTextures(7,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);gl->glGenBuffers(1,&stateBuffer);
    gl->glBindBuffer(GL_SHADER_STORAGE_BUFFER,stateBuffer);gl->glBufferData(GL_SHADER_STORAGE_BUFFER,states.size()*4,states.data(),GL_STATIC_DRAW);gl->glBindBufferBase(GL_SHADER_STORAGE_BUFFER,0,stateBuffer);
    const char* names[]{"UpscaledTopColorTex","UpscaledSecondColorTex","UpscaledMetaTex","UpscaledCoverageTex"};
    for(u32 i=0;i<7;++i){
        gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(GL_TEXTURE_2D,textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        if(i<4)for(u32 p=0;p<plane.size();++p){const auto& v=products[p];plane[p]=i==0?v.Top:i==1?v.Second:i==2?v.Meta:v.Coverage;}
        if(i==4)for(u32 p=0;p<plane.size();++p){
            const u32 color=direct?(*direct)[p%direct->size()]:0;u32 rgba=0;
            for(u32 c=0;c<3;++c)rgba|=((((color>>(c*8))&63u)*255u+31u)/63u)<<(c*8);
            plane[p]=rgba|(((((color>>24)&31u)*255u+15u)/31u)<<24);
        }
        if(i==6)for(u32 p=0;p<plane.size();++p){const u32 bgra=completed?(*completed)[p]:0u;
            const u32 row=(p/(256*scale))/scale;
            plane[p]=foreground&&(rows[row].EnhancedMask&ForegroundCandidate)?(*foreground)[p]:
                (bgra&0xFF00FF00u)|((bgra&255u)<<16)|((bgra>>16)&255u);}
        gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,i!=5?plane.data():nullptr);
        if(i<4)program.setUniformValue(names[i],int(i));
    }
    program.setUniformValue("uScaleFactor",int(scale));program.setUniformValue("uDirectEnabled",direct!=nullptr);program.setUniformValue("Direct3DTexture",4);
    program.setUniformValue("uUseExactFinalFallback",completed!=nullptr);program.setUniformValue("UpscaledExactFinalTex",6);
    program.setUniformValue("uForegroundEnabled",foreground!=nullptr);
    program.setUniformValue("uDebugTintBySource",debugTint);
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[5],0);
    gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);gl->glViewport(0,0,width,height);gl->glDrawArrays(GL_TRIANGLES,0,3);
    result.resize(products.size());gl->glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,result.data());
    const bool ok=gl->glGetError()==GL_NO_ERROR;gl->glDeleteTextures(7,textures);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);gl->glDeleteBuffers(1,&stateBuffer);return ok;
}

#endif
bool Cases(const Vulkan::Context& context,u32 width,u32 height,u32 scale,bool strict){
    constexpr u32 layers=2;std::vector<VulkanNativeLayerPixel> input(width*height*layers);
    Vulkan::Buffer native;if(!Vulkan::CreateHostBuffer(context,native,input.size()*sizeof(input[0]),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    bool ok=true;
    {
        VulkanNativeLayerUpscale kernel(context,width,height,scale,layers);
        ok=kernel.Init({native.Handle,0,native.Size});u64 partial=0,compared=0;
        for(u32 pattern=0;ok&&pattern<3;++pattern){
            for(u32 z=0;z<layers;++z)for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
                const u32 signature=pattern?((x/3+y/5+z)%5):0;
                const u32 mask=1u<<signature,second=signature==4?1u:32u;
                auto& p=input[(z*height+y)*width+x];
                const u32 alpha=pattern==2?((x+y)%7?255u:0u):255u;
                p.Top=((x*37+y*13+z*89)&255)|(((x*3+y*29)&255)<<8)|(((x*19+y*7)&255)<<16)|(alpha<<24);
                p.Second=((x*11+y*23)&255)|(((x*31+y*17+z*101)&255)<<8)|(((x*5+y*43)&255)<<16)|0xFF000000u;
                const u32 special=pattern?signature%4:0,prio=pattern?signature%4:1;
                p.Meta=mask|(second<<8)|((special|(prio<<2)|(4u<<5))<<16)|((3u|((x%5)<<2))<<24);
            }
            std::memcpy(native.Mapped,input.data(),native.Size);
            for(bool legacy:{false,true}){
                struct Product {VulkanNativeLayerUpscale& Kernel;bool Legacy;void RecordUploads(VkCommandBuffer cmd){Kernel.Record(cmd,Legacy);}VkDescriptorBufferInfo GetReconstructedInfo(){return Kernel.GetInfo();}} product{kernel,legacy};
                std::vector<u32> words,repeat;
                if(!ReadReconstructedArtwork(context,product,0,width*height*scale*scale*layers*4,words)){ok=false;break;}
#ifdef OGLRENDERER_ENABLED
                std::vector<VulkanReconstructedLayerPixel> reference,original;
                const QString shader=QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DNativeUpscaleFS.glsl";
                if(!Reference(input,width,height,scale,layers,legacy,reference,shader)){ok=false;break;}
                {
                    const char* overridePath=std::getenv("MELONDS_NATIVE_LAYER_REFERENCE_SHADER");
                    const QString frozen=overridePath?QString::fromUtf8(overridePath):
                        QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/../../test/renderer/reference/2DNativeUpscaleFS-before-shared-native-layer.glsl";
                    if(!Reference(input,width,height,scale,layers,legacy,original,frozen)||
                       !Check(original.size()==reference.size()&&std::memcmp(original.data(),reference.data(),original.size()*sizeof(original[0]))==0,"GL resource-wrapper refactor changes output")){ok=false;break;}
                }
                if(!Check(words.size()*4==reference.size()*sizeof(reference[0]),"reference extent")){ok=false;break;}
                const auto* expected=reinterpret_cast<const u32*>(reference.data());
                u32 maxColor6=0,maxAlpha5=0,maxCoverage=0;u64 changed=0;
                for(u32 i=0;i<words.size();++i){
                    const bool color=i%4<2;
                    const u32 wanted=color?((expected[i]>>2)&0x003F3F3Fu)|((expected[i]>>3)&0x1F000000u):expected[i];
                    const u32 actual=color?((words[i]>>2)&0x003F3F3Fu)|((words[i]>>3)&0x1F000000u):words[i];
                    if(strict&&actual!=wanted){
                        std::fprintf(stderr,"native layers %ux%u scale=%u pattern=%u legacy=%d word=%u actual=%08x GL=%08x\n",width,height,scale,pattern,legacy,i,actual,wanted);
                        ok=Check(false,"native-layer consumer codes differ from GL");break;
                    }
                    if(i%4==2){if(!Check(actual==wanted,"drawing-class metadata differs from GL")){ok=false;break;}continue;}
                    for(u32 channel=0;channel<4;++channel){
                        const u32 a=(actual>>(channel*8))&255,b=(wanted>>(channel*8))&255,diff=a>b?a-b:b-a;
                        if(i%4==3)maxCoverage=std::max(maxCoverage,diff);
                        else if(channel<3)maxColor6=std::max(maxColor6,diff);
                        else maxAlpha5=std::max(maxAlpha5,diff);
                        changed+=diff!=0;
                    }
                }
                std::printf("Native layer comparison %ux%u scale=%u pattern=%u legacy=%d: RGB6=%u A5=%u coverage8=%u changedChannels=%llu\n",
                    width,height,scale,pattern,legacy,maxColor6,maxAlpha5,maxCoverage,(unsigned long long)changed);
                // Explicitly approved numerical contract. The strict CLI above
                // retains exact consumer-code comparison as a separate diagnostic.
                if(!Check(maxColor6<=1&&maxAlpha5<=1&&maxCoverage<=1,"approved numerical contract exceeded"))ok=false;
                if(!ok)break;
#endif
                for(u32 z=0;z<layers;++z)for(u32 y=0;y<height*scale;++y)for(u32 x=0;x<width*scale;++x){
                    const u32 p=((z*height*scale+y)*width*scale+x)*4;
                    if(!Check(words[p+2]==input[(z*height+y/scale)*width+x/scale].Meta,"metadata identity or layer stride")){ok=false;break;}
                    if(legacy&&!Check(words[p+3]==0xFF00FFFFu,"legacy coverage is not opaque")){ok=false;break;}
                    partial+=(words[p+3]&255u)!=255u||((words[p+3]>>8)&255u)!=255u;++compared;
                }
                if(!ok||!ReadReconstructedArtwork(context,product,0,words.size(),repeat)||!Check(repeat==words,"scratch reuse changes output")){ok=false;break;}
            }
        }
        ok=ok&&Check(partial>0,"class-boundary coverage must be exercised");
        if(ok)std::printf("Native layers %ux%u %ux: %llu pixels, approved GL numerical bounds, preserved metadata, %llu partial class samples and stable reuse\n",width,height,scale,(unsigned long long)compared,(unsigned long long)partial);
    }
    Vulkan::DestroyBuffer(context.GetDevice(),native);return ok;
}
bool PrepassScene(const Vulkan::Context& context,bool windows=false,bool logicalEngines=false)
{
    TestScenes::LayerFrame frame(context,2);
    if(!frame.Init())return false;
    constexpr u32 area=TestScenes::Pixels;
    const u32 variants=windows?2:1;
    // Two physical LCD planes per dispatch. Repeat the first for the
    // engine-A capture position with independent source colours.
    for(u32 variant=0;variant<variants;++variant)for(u32 capture=0;capture<2;++capture){
        std::vector<VulkanNativeLayerPixel> expected(2*area);
        for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192;++y){
            const u32 index=screen*192+y,engine=capture?2:screen^(logicalEngines&&y>=24);
            TestScenes::SceneRow row{};
            std::array<DisplayCaptureLayerPixel,256> line;
            PopulateScene(engine,y,row,line.data());
            row.EnhancedMask=((y/16)%2?5u:0u)|((y/32)%2?16u:0u);
            auto* target=frame.Line(index,row,0,y%19!=0);
            for(u32 x=0;x<256;++x){
                auto pixel=line[x];
                if(windows){
                    u32 permissions=variant?62:47;
                    if(x<128||x>=224)permissions=51;
                    if(x>=40&&x<80)permissions=63;
                    pixel.WindowPriority=(pixel.WindowPriority&~255u)|permissions;
                }
                if(y%19)expected[index*256+x]=NativeReference(pixel,row);
                // Ordinary scanout receives only the non-enhanced layers.
                target[x]=line[x];
                if(windows){
                    const u32 mask=SelectWindowPermissions(47u|(62u<<8)|(51u<<16)|(63u<<24),
                        InsideWindowRegion(x,40,80,2),InsideWindowRegion(x,128,224,5),variant!=0);
                    target[x].WindowPriority=(target[x].WindowPriority&~255u)|mask;
                }
                if(row.EnhancedMask&4u)target[x].BG[2]=0;
                if(row.EnhancedMask&16u)target[x].OBJ=0;
            }
        }
        std::vector<u32> actual;
        const auto select=[&]{
            frame.Select.Offset=3*TestScenes::LayerProbe::Span;
            return ReadReconstructedArtwork(context,frame.Select,0,6*area,actual);
        };
        if(!select()||!Check(!std::memcmp(expected.data(),actual.data(),actual.size()*4),
            "scanout layer colours/classes differ from independent GL-order oracle"))return false;
        if(!logicalEngines||capture)continue;
        const auto old=actual;
        const auto changed=[&](u32 planes){
            if(!select())return false;
            u32 dirty=0;
            for(u32 i=0;i<2;++i)if(std::memcmp(old.data()+i*3*area,actual.data()+i*3*area,12*area))dirty|=1u<<i;
            return Check(dirty==planes,"row changes crossed physical LCDs");
        };
        auto& pixel=static_cast<TestScenes::SceneUpload*>(frame.Scene.Mapped)->PixelsData[256+64];
        const auto original=pixel;
        pixel={};
        if(!changed(1))return false;
        pixel=original;
        if(!changed(0))return false;
        auto& controls=*static_cast<TestScenes::Controls*>(frame.Timing.Mapped);
        controls.Rows[1][1]=0;if(!changed(1))return false;
        controls.Rows[193][1]=0;if(!changed(3))return false;
        controls.Rows[1][1]=1u<<26;if(!changed(2))return false;
        controls.Rows[193][1]=1u<<26;if(!changed(0))return false;
    }
    return true;
}

bool CompleteStackResolve(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,u32 planes,bool legacy,bool foreground=false)
{
    using Scene=TestScenes::SceneUpload;
    Vulkan::Buffer input,controls,output,rowsGPU;const auto device=context.GetDevice();
    const u32 pixels=49152,scaled=pixels*scale*scale,count=std::min(planes,2u);
    if(!Vulkan::CreateHostBuffer(context,input,sizeof(Scene),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
        !Vulkan::CreateHostBuffer(context,rowsGPU,384*16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
        !Vulkan::CreateHostBuffer(context,controls,sizeof(TestScenes::Controls),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
        !Vulkan::CreateDeviceBuffer(context,output,scaled*2ull*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    auto& data=*new(input.Mapped) Scene{};auto* states=static_cast<u32*>(controls.Mapped);std::memset(states,0,controls.Size);
    std::vector<VulkanNativeLayerPixel> native(count*pixels);
    for(u32 physical=0;physical<2;++physical)for(u32 y=0;y<192;++y){
        const u32 engine=physical,row=physical*192+y;auto& r=data.Rows[row];
        PopulateScene(engine^(y>=24),y,r,data.PixelsData.data()+row*256);
        r.EnhancedMask=(engine?SecondPlane:1u)|2u|4u|8u|16u|64u;
        if(foreground&&engine==0&&y%5)r.EnhancedMask|=ForegroundCandidate;
        if(engine==0&&y%3)r.EnhancedMask|=1u<<28;
        auto* compact=static_cast<u32*>(rowsGPU.Mapped)+row*4;
        compact[0]=(r.EnhancedMask&~SecondPlane)|2u;
        compact[1]=r.Priorities;compact[2]=r.Blend;compact[3]=r.Factors;
        states[row*4+1]=0x04000000u|((y%3)<<14)|(y%17);
        if(engine<count){auto full=r;full.EnhancedMask=engine?0u:1u;
            for(u32 x=0;x<256;++x)native[engine*pixels+y*256+x]=NativeReference(data.PixelsData[row*256+x],full);}
    }
    bool ok=true;
    {
        TestScenes::RasterFixture raster(context);std::vector<u32> direct(scaled);
        for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x)
            direct[y*256*scale+x]=(x+y*3)%11<3?0u:(((x+y)%31+1)<<24)|((x*7+y*5)&63u)|(((x*3+y*11)&63u)<<8)|(((x*13+y*2)&63u)<<16);
        TestScenes::LayerProbe probe{context};probe.Screens=TestScenes::LayerProbe::MetadataOnly;
        // The metadata/foreground pass consumes only the 2D contributors.
        // Keep live BG0 in the resolve flags, with zero raster samples here.
        VulkanNativeLayerUpscale stack(context,256,192,scale,planes,algorithm);
        VulkanNativeLayerResolve resolve(context,scale);
        ok=raster.Init(scale)&&raster.Paint(direct)&&
            probe.Init(input,controls,controls)&&stack.Init(probe.Metadata())&&
            (!foreground||stack.InitForeground(probe.Foreground()))&&
            resolve.Init(stack.GetInfo(),{rowsGPU.Handle,0,rowsGPU.Size},{controls.Handle,0,controls.Size},{output.Handle,0,output.Size},planes)&&
            resolve.BindRaster(raster.Raster);
        if(ok&&foreground)ok=resolve.BindForeground(stack.GetForegroundInfo());
        struct Product {TestScenes::LayerProbe& Probe;bool BuildForeground;VulkanNativeLayerUpscale& Stack;VulkanNativeLayerResolve* Resolve;VkDescriptorBufferInfo Output;
            u32 Count,Mode=0;bool Legacy,Only=false,Brightness=false,Completed=false,Foreground=false,DebugTint=false;
            void RecordUploads(VkCommandBuffer cmd){if(Mode==0){Probe.RecordUploads(cmd);Stack.Record(cmd,Legacy,BuildForeground);}if(Mode==2)Resolve->Record(cmd,Only,Brightness,Completed,Foreground,DebugTint);}
            VkDescriptorBufferInfo GetReconstructedInfo(){return Mode==0?Probe.Metadata():Mode==1?Stack.GetInfo():Mode==3?Probe.Foreground():Mode==4?Stack.GetForegroundInfo():Output;}
        } product{probe,foreground,stack,&resolve,{output.Handle,0,output.Size},count,0,legacy};
        std::vector<u32> actual,words;
        ok=ok&&ReadReconstructedArtwork(context,product,0,count*pixels*3,actual)&&
            Check(!std::memcmp(actual.data(),native.data(),actual.size()*4),"complete native source excludes enhanced operands or mixes engines");
        std::vector<u32> foregroundLogical,foregroundPhysical;
        if(ok&&foreground){
            product.Mode=3;ok=ReadReconstructedArtwork(context,product,0,count*pixels,actual);
            for(u32 engine=0;engine<count&&ok;++engine)for(u32 y=0;y<192&&ok;++y)for(u32 x=0;x<256&&ok;++x){
                const auto& n=native[engine*pixels+y*256+x];const auto& r=data.Rows[engine*192+y];
                const u32 effect=(n.Meta>>26)&7u,special=(n.Meta>>16)&3u;
                u32 wanted=0;
                if((n.Meta&255u)!=32u){wanted=0xFF000000u;
                    for(u32 c=0;c<3;++c){u32 color=(n.Top>>(c*8+2))&63u,second=(n.Second>>(c*8+2))&63u;
                        if(effect==1u){const u32 eva=special==3u?(n.Top>>27):r.Factors&31u,evb=special==3u?16u-eva:(r.Factors>>8)&31u;
                            color=std::min(63u,(color*eva+second*evb+8u)>>4);}
                        const u32 amount=(r.Factors>>16)&31u;
                        if(effect==2u)color+=((63u-color)*amount+8u)>>4;
                        if(effect==3u)color-=(color*amount+7u)>>4;
                        wanted|=color<<(c*8+2);
                    }
                }
                ok=Check(actual[engine*pixels+y*256+x]==wanted,"completed 2D foreground differs from independent native material/color equations");
            }
            product.Mode=4;ok=ok&&ReadReconstructedArtwork(context,product,0,count*scaled,foregroundLogical);
            foregroundPhysical=foregroundLogical;
        }
        product.Mode=1;ok=ok&&ReadReconstructedArtwork(context,product,0,count*scaled*4,words);
#ifdef OGLRENDERER_ENABLED
        std::vector<VulkanReconstructedLayerPixel> physical(scaled*2);
        if(ok)for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192*scale;++y){
            if(screen>=count)continue;
            std::memcpy(physical.data()+screen*scaled+y*256*scale,words.data()+(screen*scaled+y*256*scale)*4,256*scale*16);
        }
        std::vector<TestScenes::SceneRow> rows(data.Rows.begin(),data.Rows.begin()+384);
        std::vector<u32> reference;
        ok=ok&&ResolveReference(physical,rows,scale,reference,&direct,true);
#endif
        u32 maximum=0;
        for(bool only:{false,true}){
            if(!ok)break;product.Mode=2;product.Only=only;
            ok=ReadReconstructedArtwork(context,product,0,scaled*2,actual);
            for(u32 p=0;p<actual.size()&&ok;++p){
                const u32 row=(p/scaled)*192+(p%scaled)/(256*scale)/scale;
                const bool enabled=((data.Rows[row].EnhancedMask&SecondPlane)==0u||planes>1)&&
                    (!only||(data.Rows[row].EnhancedMask&(1u<<28)));
                if(!enabled){ok=Check(actual[p]==0xFF000000u,"inactive clean candidate reads another engine or stale output");continue;}
                ok=Check((actual[p]>>24)==255u,"native resolve publishes presentation alpha");
#ifdef OGLRENDERER_ENABLED
                for(u32 c=0;c<3;++c){const u32 a=(actual[p]>>((2-c)*8+2))&63u,b=(reference[p]>>(c*8+2))&63u;
                    maximum=std::max(maximum,u32(std::abs(s32(a)-s32(b))));}
#endif
            }
        }
        ok=ok&&Check(maximum<=1,"shared native resolve exceeds established GL RGB6 bound");
        if(ok){
            std::vector<u32> normal,tinted,restored;product.Only=false;
            ok=ReadReconstructedArtwork(context,product,0,scaled*2,normal);product.DebugTint=true;
            ok=ok&&ReadReconstructedArtwork(context,product,0,scaled*2,tinted)&&
                Check(tinted!=normal,"native stack source diagnostic must change the actual resolve");
#ifdef OGLRENDERER_ENABLED
            ok=ok&&ResolveReference(physical,rows,scale,reference,&direct,true,nullptr,nullptr,true);
            for(u32 p=0;p<tinted.size()&&ok;++p){
                const u32 row=(p/scaled)*192+(p%scaled)/(256*scale)/scale;
                if(count==1&&(data.Rows[row].EnhancedMask&SecondPlane))continue;
                for(u32 c=0;c<3;++c)ok=ok&&Check(std::abs(s32((tinted[p]>>((2-c)*8+2))&63u)-
                    s32((reference[p]>>(c*8+2))&63u))<=1,"source diagnostic differs from the actual GL resolver");
            }
#endif
            product.DebugTint=false;
            ok=ok&&ReadReconstructedArtwork(context,product,0,scaled*2,restored)&&
                Check(restored==normal,"native stack diagnostic A/B/A retains stale colors");
        }
        if(ok&&planes==2){
            product.Only=false;product.Completed=false;
            std::vector<u32> baseline,selected,again,completed(scaled*2);
            ok=ReadReconstructedArtwork(context,product,0,scaled*2,baseline);
            for(u32 p=0;p<completed.size();++p)completed[p]=0xFF000000u|((p*17u)&255u)|(((p/7u*13u)&255u)<<8u)|(((p/11u*23u)&255u)<<16u);
            Vulkan::Buffer exact;
            ok=ok&&Vulkan::CreateHostBuffer(context,exact,completed.size()*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            if(ok){std::memcpy(exact.Mapped,completed.data(),exact.Size);
                ok=resolve.BindCompletedScreen({exact.Handle,0,exact.Size});product.Completed=true;
                ok=ok&&ReadReconstructedArtwork(context,product,0,scaled*2,selected)&&
                    Check(selected!=baseline,"completed-screen semantic fixture never selects its distinct product");
#ifdef OGLRENDERER_ENABLED
                ok=ok&&ResolveReference(physical,rows,scale,reference,&direct,true,&completed);
                for(u32 p=0;p<selected.size()&&ok;++p)for(u32 c=0;c<3;++c)
                    ok=ok&&Check(std::abs(s32((selected[p]>>((2-c)*8+2))&63u)-s32((reference[p]>>(c*8+2))&63u))<=1,
                        "completed-screen branch differs from the actual GL semantic resolver");
#endif
                product.Completed=false;
                ok=ok&&ReadReconstructedArtwork(context,product,0,scaled*2,again)&&
                    Check(again==baseline,"completed-screen comparison A/B/A retains a stale semantic product");
                // Retire the optional input before its allocation is destroyed.
                ok=ok&&resolve.BindCompletedScreen({output.Handle,0,output.Size});
            }
            Vulkan::DestroyBuffer(device,exact);
        }
        if(ok&&foreground){
            product.Mode=2;product.Only=false;product.Completed=false;
            std::vector<u32> baseline,selected,again;
            ok=ReadReconstructedArtwork(context,product,0,scaled*2,baseline);product.Foreground=true;
            ok=ok&&ReadReconstructedArtwork(context,product,0,scaled*2,selected)&&
                Check(selected!=baseline,"completed foreground fixture never selects its distinct alpha/color product");
#ifdef OGLRENDERER_ENABLED
            ok=ok&&ResolveReference(physical,rows,scale,reference,&direct,true,nullptr,&foregroundPhysical);
            for(u32 p=0;p<selected.size()&&ok;++p)for(u32 c=0;c<3;++c)
                ok=ok&&Check(std::abs(s32((selected[p]>>((2-c)*8+2))&63u)-s32((reference[p]>>(c*8+2))&63u))<=1,
                    "completed foreground differs from the actual GL foreground resolver");
#endif
            product.Foreground=false;ok=ok&&ReadReconstructedArtwork(context,product,0,scaled*2,again)&&
                Check(again==baseline,"completed foreground A/B/A retains stale colors or alpha");
        }
        // A fresh 2D consumer must never require a bound raster descriptor.
        VulkanNativeLayerResolve only2D(context,scale);
        ok=ok&&only2D.Init(stack.GetInfo(),{rowsGPU.Handle,0,rowsGPU.Size},{controls.Handle,0,controls.Size},
            {output.Handle,0,output.Size},planes)&&only2D.BindNoRaster();
        product.Resolve=&only2D;product.Only=false;
#ifdef OGLRENDERER_ENABLED
        ok=ok&&ResolveReference(physical,rows,scale,reference,nullptr,true);
#endif
        std::vector<u32> unbright;
        for(bool bright:{false,true}){
            if(!ok)break;product.Brightness=bright;
            ok=ReadReconstructedArtwork(context,product,0,scaled*2,actual);
            if(!bright)unbright=actual;
            for(u32 p=0;p<actual.size()&&ok;++p){
                const u32 row=(p/scaled)*192+(p%scaled)/(256*scale)/scale;
                if(count==1&&(data.Rows[row].EnhancedMask&SecondPlane))continue;
                const u32 control=states[row*4+1],factor=control&31u,mode=(control>>14)&3u;
                for(u32 c=0;c<3;++c){
                    u32 code=(unbright[p]>>(c*8+2))&63u;
                    if(bright){if(mode==1)code+=((63-code)*factor)>>4;
                        if(mode==2)code-=(code*factor+15)>>4;
                        ok=ok&&Check(((actual[p]>>(c*8))&255u)==((code<<2)|(code>>4)),"native stack master brightness applied more than once");}
#ifdef OGLRENDERER_ENABLED
                    else ok=ok&&Check(std::abs(s32(code)-s32((reference[p]>>((2-c)*8+2))&63u))<=1,"2D native stack differs from shared GL resolve");
#endif
                }
            }
        }
        if(ok)std::printf("Complete native stack %ux model=%u planes=%u legacy=%u: exact native metadata, physical routing, shared GL resolve maxRGB6=%u and candidate isolation\n",scale,u32(algorithm),planes,u32(legacy),maximum);
    }
    Vulkan::DestroyBuffer(device,rowsGPU);Vulkan::DestroyBuffer(device,output);Vulkan::DestroyBuffer(device,controls);Vulkan::DestroyBuffer(device,input);return ok;
}
bool FilteredScene(const Vulkan::Context& context,u32 scale,bool live=false)
{
    TestScenes::RasterFixture raster(context);std::vector<u32> source;
    if(live){
        if(!raster.Init(scale))return false;source.resize(256*192*scale*scale);
        for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x)
            source[y*256*scale+x]=(x+y)%7?((12u+x%20)<<24)|((x*7+y*11)&63u)|(((x*13+y*17)&63u)<<8)|(((x*19+y*5)&63u)<<16):0u;
        if(!raster.Paint(source))return false;
    }
    TestScenes::LayerFrame frame(context,scale);
    if(!frame.Init(live?&raster.Raster:nullptr))return false;
    std::vector<VulkanNativeLayerPixel> input(256*192*2);
    std::vector<TestScenes::SceneRow> rows(384);
    for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192;++y){
        auto& row=rows[screen*192+y];std::array<DisplayCaptureLayerPixel,256> pixels;PopulateScene(screen,y,row,pixels.data());if(live)row.EnhancedMask=1;
        auto* target=frame.Line(screen*192+y,row,y/48==3?0x8007u:0u);
        std::copy(pixels.begin(),pixels.end(),target);
        for(u32 x=0;x<256;++x)input[(screen*192+y)*256+x]=NativeReference(pixels[x],row);
    }
    std::vector<u32> output;
    if(!frame.Render(output))return false;
    u64 compared=0,changed=0;u32 maximum=0;
#ifdef OGLRENDERER_ENABLED
    std::vector<VulkanReconstructedLayerPixel> filtered;std::vector<u32> reference;
    if(!Reference(input,256,192,scale,2,false,filtered,QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DNativeUpscaleFS.glsl")||
       !ResolveReference(filtered,rows,scale,reference,live?&source:nullptr))return false;
#endif
    for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x){
        const u32 value=output[(screen*192*scale+y)*256*scale+x];
        if(!Check(value>>24==255,"ordinary filtering changes LCD alpha"))return false;
#ifdef OGLRENDERER_ENABLED
        u32 wanted=reference[(screen*192*scale+y)*256*scale+x];
        for(u32 c=0;c<3;++c){
            u32 rgb=(wanted>>(c*8+2))&63;
            if((y/scale)/48==3)rgb=rgb-((rgb*7+15)>>4);
            const u32 got=(value>>((2-c)*8+2))&63;
            const u32 delta=got>rgb?got-rgb:rgb-got;maximum=std::max(maximum,delta);changed+=delta!=0;
        }
#endif
        ++compared;
    }
    if(!Check(maximum<=1,"complete native-layer GL resolve exceeds approved RGB6 difference"))return false;
    std::printf("Ordinary filtered scene %ux live3D=%u: %llu GL-resolve pixels, maxRGB6=%u differingChannels=%llu; windows/materials/effects/brightness\n",
        scale,u32(live),(unsigned long long)compared,maximum,(unsigned long long)changed);
    return true;
}

u32 CompleteColors(const u32* colors,const TestScenes::SceneRow& row,u32 windows)
{
    NativeLayerPair pair{colors[5],0,26,27};
    for(u32 layer=0;layer<5;++layer)if(windows&(1u<<layer))
        pair=InsertNativeLayer(pair,colors[layer],layer,layer==4?(windows>>8)&3:(row.Priorities>>(layer*2))&3);
    const u32 tag=pair.First>>24,tag2=pair.Second>>24;
    const u32 effect=LayerColorEffect(LayerTagMask(tag),LayerTagMask(tag2),LayerTagSpecial(tag),tag&31,
        row.Blend,(row.Blend>>6)&3,row.Factors&31,(row.Factors>>8)&31,(row.Factors>>16)&31,windows&32);
    return Apply2DColorEffect(pair.First,pair.Second,effect&7,(effect>>8)&31,(effect>>16)&31)&0x003F3F3Fu;
}
bool WindowFilteredScene(const Vulkan::Context& context,u32 scale,bool samePermissions=false)
{
    TestScenes::RasterFixture raster(context);
    if(!raster.Init(scale))return false;
    const u32 width=256*scale,height=192*scale,size=width*height;
    std::vector<u32> mask(size),native(256*192);
    // The source's subpixel holes deliberately disagree with the native
    // WindowPriority below. A native-selected stack cannot pass this scene.
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)
        mask[y*width+x]=(x+y*3)%7<4?0x1F000020u:0u;
    if(!raster.Paint(mask))return false;
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init()||!batch.Seed(2,raster.Raster.View))return false;
    std::vector<TestScenes::SceneRow> rows(384);
    std::vector<DisplayCaptureLayerPixel> pixels(384*256);
    std::vector<VulkanNativeLayerPixel> input(6*256*192);
    for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192;++y)
    {
        auto& row=rows[screen*192+y];auto* line=pixels.data()+(screen*192+y)*256;
        PopulateScene(screen,y,row,line);
        for(u32 variant=0;variant<2;++variant)for(u32 x=0;x<256;++x){
            auto pixel=line[x];u32 permissions=variant&&!samePermissions?62u:47u;
            if(x<128||x>=224)permissions=51u;
            if(x>=40&&x<80)permissions=63u;
            pixel.WindowPriority=(pixel.WindowPriority&~255u)|permissions;
            input[((variant*3+screen)*192+y)*256+x]=NativeReference(pixel,row);
        }
    }
    // Resolve the two counterfactual stacks separately, then use a
    // retained OBJ window to select between them at subpixel resolution.
    TestScenes::LayerFrame layers(context,scale);
    if(!layers.Init())return false;
    std::vector<u32> productsLCD[2];
    for(u32 variant=0;variant<(samePermissions?1u:2u);++variant){
        for(u32 i=0;i<384;++i){
            auto* target=layers.Line(i,rows[i]);
            for(u32 x=0;x<256;++x){
                const u32 permissions=SelectWindowPermissions(47u|(62u<<8)|(51u<<16)|(63u<<24),
                    InsideWindowRegion(x,40,80,2),InsideWindowRegion(x,128,224,5),variant!=0);
                target[x]=pixels[i*256+x];
                target[x].WindowPriority=(target[x].WindowPriority&~255u)|permissions;
            }
        }
        if(!layers.Render(productsLCD[variant]))return false;
    }
    std::vector<u32> displayed;
    for(u32 screen=0;screen<2;++screen){
        for(u32 variant=0;variant<(samePermissions?1u:2u);++variant){
            std::vector<u32> rgb(size);
            for(u32 p=0;p<size;++p){
                const u32 c=productsLCD[variant][screen*size+p];
                rgb[p]=0x1f000000u|((c>>18)&63u)|((c>>2)&0x3f00u)|((c<<14)&0x3f0000u);
            }
            if(!raster.Paint(rgb)||!batch.Seed(variant,raster.Raster.View))return false;
        }
        auto& frame=batch.Frame();
        for(u32 y=0;y<192;++y){
            auto& row=frame.Rows[y];row.CaptureWidth=256;
            row.CaptureOffset=VulkanScanoutLayout::LCDWords+3*32768+y*128;
            auto& e=row.Engines[0];e.Layers=28;e.Display=0x19c00;
            e.WinRegs=4u|((samePermissions?4u:8u)<<8)|(4u<<24);
            e.WinPos[0]=128;e.WinPos[1]=224;e.WinMask=5;
            e.OBJCount=1;e.OBJBase=y;
            frame.Objects[y]={0,256,0,s32(y*256),256,0,0,256,256|(192<<16),0,512,2,0,8u,~0u,0};
            std::fill_n(e.OBJMap,8,4);
            for(u32 i=0;i<2;++i){
                std::fill_n(e.BGMap+i*8,8,1u<<i);
                e.BG[2+i]={VulkanScanoutLayout::DirectBitmap,256|(256<<16),i*131072,0,0,~0u,0,s32(y*256),256,0,0,256};
            }
        }
        std::vector<u32> output,retained;
        if(!batch.Draw()||!batch.LCD(0,output)||!batch.Capture(192,retained,3))return false;
        for(u32 p=0;p<size;++p){
            const u32 d=output[p],rgb=((d>>18)&63u)|((d>>2)&0x3f00u)|((d<<14)&0x3f0000u);
            if(!Check(rgb==(retained[p]&0x003f3f3fu),"ordinary OBJ window changes re-capture"))return false;
        }
        displayed.insert(displayed.end(),output.begin(),output.end());
    }
    u32 maximum=0;u64 changed=0,compared=0;
#ifdef OGLRENDERER_ENABLED
    std::vector<VulkanReconstructedLayerPixel> products,selected(size*2);
    std::vector<u32> reference;
    if(!Reference(input,256,192,scale,6,false,products,QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DNativeUpscaleFS.glsl"))return false;
    for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
        const u32 nx=x/scale;
        // Original rectangle/OBJ/outside precedence, independent of the
        // production selector. Rectangles use the same class in both planes.
        const bool inside=!samePermissions&&mask[y*width+x]&&(nx>=128&&nx<224);
        selected[(screen*height+y)*width+x]=products[((screen+(inside?3u:0u))*height+y)*width+x];
    }
    if(!ResolveReference(selected,rows,scale,reference))return false;
    for(u32 p=0;p<displayed.size();++p)for(u32 c=0;c<3;++c){
        const u32 got=(displayed[p]>>((2-c)*8+2))&63u,wanted=(reference[p]>>(c*8+2))&63u;
        const u32 delta=got>wanted?got-wanted:wanted-got;
        if(delta>1&&maximum<=1)std::fprintf(stderr,"window scale=%u p=%u got=%08x wanted=%08x\n",scale,p,displayed[p],reference[p]);
        maximum=std::max(maximum,delta);changed+=delta!=0;++compared;
    }
    if(!Check(maximum<=1,"OBJ-window ordinary filter exceeds approved GL RGB6 difference"))return false;
#endif
    std::printf("Ordinary OBJ-window scene %ux equalPermissions=%u: %llu GL channels, maxRGB6=%u differing=%llu; subpixel holes, both LCDs, rectangle priority, effects and exact re-capture\n",
        scale,u32(samePermissions),(unsigned long long)compared,maximum,(unsigned long long)changed);
    return true;
}
bool MixedScene(const Vulkan::Context& context,u32 scale)
{
    TestScenes::RasterFixture raster(context);if(!raster.Init(scale))return false;
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init())return false;
    const u32 width=256*scale,height=192*scale;
    std::vector<u32> source(width*height);
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)
        source[y*width+x]=(x+y)%7?((8u+x%24)<<24)|((x%32)*2)|(((y%32)*2)<<8)|((((x+y)%32)*2)<<16):0;
    if(!raster.Paint(source))return false;
    if(!batch.Seed(0,raster.Raster.View))return false;
    auto& frame=batch.Frame();
    const auto rowFor=[&](u32 y){
        TestScenes::SceneRow row{};const u32 band=y/64;
        row.EnhancedMask=5;row.Priorities=(band==0?0u:band==1?3u:1u)|(1u<<2)|((band==0?3u:band==1?0u:1u)<<4);
        row.Blend=63u|(63u<<8)|(((y/32)%4)<<6);row.Factors=8u|(8u<<8)|(7u<<16);row.Backdrop=4;
        return row;
    };
    std::fill_n(frame.MainBG,256,1);
    frame.MainOBJ[0]=frame.SubOBJ[0]=0x11;
    for(u32 y=0;y<192;++y){
        auto& r=frame.Rows[y];r.RasterEnabled=1;
        r.CaptureOffset=VulkanScanoutLayout::LCDWords+32768+y*128;r.CaptureWidth=256;
        auto state=rowFor(y);
        frame.Objects[y]={0,256,0,0,0,0,0,0,8|(8<<16),0,32,0,0,0x10000002,~0u,0};
        for(auto& e:r.Engines){
            e.Layers=23;e.Display=0x17708;e.Blend=state.Blend;e.Factors=state.Factors;
            e.Palette[0]=2|(31u<<26);e.Palette[128]=31u<<21;
            e.OBJBase=y;e.OBJCount=1;
            e.WinPos[0]=0;e.WinPos[1]=32;e.WinPos[2]=224;e.WinPos[3]=256;
            e.WinRegs=63u|(62u<<24)|(59u<<16);e.WinMask=2|(2<<3);
            for(u32 i=0;i<3;++i)e.Control[i]=(state.Priorities>>(2*i))&3;
            e.BG[0].Type=VulkanScanoutLayout::Raster3D;
            e.BG[1]={VulkanScanoutLayout::IndexedBitmap,256|(256<<16),0,0x80000000u,0,~0u,0,0,256,0,0,256};
            e.BG[2]={VulkanScanoutLayout::DirectBitmap,256|(256<<16),0,0,0,~0u,256*256,s32(y*256),-256,0,0,256};
            std::fill_n(e.BGMap,8,1u);
        }
    }
    std::vector<u32> top,bottom,recaptured;
    if(!batch.Draw({},raster.Raster.View)||!batch.LCD(0,top)||!batch.LCD(1,bottom)||
       !batch.Capture(192,recaptured,1))return false;
    std::vector<u32> expected(width*height),glColors,glState,glExpected;
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
        const auto row=rowFor(y/scale);const u32 live=source[y*width+x],retained=source[y*width+(width-1-x)];
        const u32 windows=((x/scale)<32?62u:(x/scale)>223?59u:63u)|(2u<<8);
        const u32 colors[]{live?live|0x40000000u:0u,0x023E0000u,retained?(retained&0x003F3F3Fu)|0x04000000u:0u,
            0u,0x10003E00u,0x20000004u};
        const u32 value=CompleteColors(colors,row,windows);expected[y*width+x]=value;
        const u32 rgb=(value<<2)|((value>>4)&0x00030303u),bgra=0xFF000000u|((rgb&255u)<<16)|(rgb&0xFF00u)|(rgb>>16);
        if(!Check(top[y*width+x]==bgra&&bottom[y*width+x]==bgra,
            "ordinary base loses enhanced capture/live-3D phases or drawing order"))return false;
        if(y==16*scale||y==80*scale||y==144*scale){glColors.insert(glColors.end(),colors,colors+6);
            glState.insert(glState.end(),{row.Priorities,row.Blend,row.Factors,windows});glExpected.push_back(value);}
    }
#ifdef OGLRENDERER_ENABLED
    if(!VulkanLayersGLReference(glColors,glState,glExpected))return false;
#endif
    for(u32 p=0;p<expected.size();++p)
        if(!Check((recaptured[p]&0x003F3F3Fu)==expected[p],"ordinary/enhanced combined re-capture differs"))return false;
    frame.End=128;
    for(u32 y=0;y<128;++y){
        auto& r=frame.Rows[y];r.RasterEnabled=0;
        r.CaptureOffset=VulkanScanoutLayout::LCDWords+65536+y*128;
        r.CaptureControl=(2u<<16)|(2u<<20);
        auto& e=r.Engines[0];e.Layers=18;e.Blend=0;e.WinRegs=~0u;
        e.Palette[0]=2|(31u<<16);e.Palette[128]=31u<<16;
    }
    if(!batch.Draw()||!batch.Capture(128,recaptured,2))return false;
    for(u32 c:recaptured)if(!Check((c&0x003f3f3fu)==62u,"partial capture leaked previous frame"))return false;
    std::printf("Ordinary/enhanced mixed scene %ux: both LCDs and re-capture exact; reflected BG, live 3D, OBJ, windows, effects and GL ordering\n",scale);
    return true;
}

bool ConstantScene(const Vulkan::Context& context,u32 scale)
{
    TestScenes::LayerFrame frame(context,scale);
    if(!frame.Init())return false;
    TestScenes::SceneRow row{};row.Priorities=4;row.Blend=1u|(2u<<8)|(1u<<6);row.Factors=8u|(8u<<8);
    for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192;++y)
    {
        auto* pixels=frame.Line(screen*192+y,row);
        for(u32 x=0;x<256;++x){pixels[x]={};pixels[x].BG[0]=0x01000018u;pixels[x].BG[1]=0x020F0000u;
            pixels[x].WindowPriority=x<128?63u:62u;}
    }
    std::vector<u32> output;
    if(!frame.Render(output))return false;
    for(const auto* screen:{output.data(),output.data()+49152*scale*scale})
        for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x)
        {
            const u32 expected=x<128*scale?0xFF300020u:0xFF00003Cu;
            const u32 value=screen[y*256*scale+x];
            // Compare the actual RGB6 consumer codes; display bit replication
            // is independently qualified by the existing compositor tests.
            if(!Check(((value>>2)&0x003F3F3Fu)==((expected>>2)&0x003F3F3Fu)&&
                (value>>24)==255u,"ordinary-layer scene loses exact constant color, windows or alpha blending"))return false;
        }
    std::printf("Ordinary layer constant scene %ux: both LCDs, window classes and integer blend exact\n",scale);
    std::vector<u32> debug;
    if(!frame.Products(false,debug)||!Check(debug[2]==0x07200201u&&debug[255*3+2]==0x02842002u,
        "ordinary metadata changes classes or effects")||
        !Check(debug[49152*3]==0xFF000061u,"native palette should use GL normalized RGBA8"))return false;
    if(!frame.Products(true,debug)||!Check(debug.size()==2*49152*scale*scale*4&&debug[3]==0xFF00FFFFu,
        "ordinary product extent or coverage"))return false;
    // An inactive line cannot retain source metadata after re-recording.
    frame.Line(0,row,0,false);
    if(!frame.Render(output)||!frame.Products(false,debug)||!Check(!debug[2],"stale native metadata"))return false;
    return true;
}
}
#ifdef OGLRENDERER_ENABLED
bool NativeLayerSplineWithGL(const std::vector<VulkanNativeLayerPixel>& input,u32 width,u32 height,u32 scale,u32 layers,
    std::vector<VulkanReconstructedLayerPixel>& output)
{
    return Reference(input,width,height,scale,layers,false,output,
        QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DNativeUpscaleFS.glsl");
}
#endif
int RunVulkanOrdinaryLayerTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="ordinary-layer-scene";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(!PrepassScene(context)||!PrepassScene(context,true))return 1;
    if(!PrepassScene(context,false,true)||!PrepassScene(context,true,true))return 1;
    for(u32 scale:{2u,3u,4u})if(!ConstantScene(context,scale)||!FilteredScene(context,scale)||!FilteredScene(context,scale,true)||!MixedScene(context,scale)||!WindowFilteredScene(context,scale)||!WindowFilteredScene(context,scale,true))return 1;
    if(RunVulkanOrdinaryLayerNativeTests()!=0)return 1;
    return 0;
}
int RunVulkanCompleteNativeStackTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="complete-native-stack";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    using A=RendererSettings::GLScaleAlgorithm;
    for(auto a:{A::Spline36,A::CuNNy4x32,A::NNEDI3,A::ArtCNN,A::ArtCNNDN,A::XBRZ})
        if(!CompleteStackResolve(context,2,a,1,true))return 1;
    for(u32 scale:{2u,4u})for(bool legacy:{false,true})if(!CompleteStackResolve(context,scale,A::Spline36,2,legacy))return 1;
    for(auto a:{A::Spline36,A::CuNNy4x32,A::NNEDI3,A::ArtCNN,A::ArtCNNDN,A::XBRZ})
        if(!CompleteStackResolve(context,2,a,2,false,true))return 1;
    if(!CompleteStackResolve(context,4,A::Spline36,2,false,true))return 1;
    return 0;
}
bool RunVulkanHighResolutionLayerChecks(const Vulkan::Context& context)
{
    for (u32 scale : {5u,10u})
        if (!Cases(context,7,5,scale,false)) return false;
    return true;
}

int RunVulkanTiledNativeLayerTests()
{
    Vulkan::Context context;
    if (!context.Init()) return 77;
    constexpr u32 width = 256, height = 192, scale = 4, layers = 2;
    std::vector<VulkanNativeLayerPixel> pixels(width * height * layers);
    for (u32 i = 0; i < pixels.size(); ++i) {
        const u32 x = i % width, y = (i / width) % height, layer = i / (width * height);
        const u32 top = y < 40 ? (x > 126) : (x / 3 + y / 5 + layer) % 3;
        const u32 second = x < 64 ? (y / 7) % 3 : (x + 2 * y) / 4 % 4;
        const auto color = [=](u32 seed) {
            return ((x * 73 + y * 19 + seed) & 255) | (((y * 71 + x * 37) & 255) << 8) |
                   (((x * 13 + y * 67) & 255) << 16) | (((x * 43 + y * 11 + seed) & 255) << 24);
        };
        pixels[i] = {color(layer), color(layer + 91), top | (second << 8) |
                     ((second << 5 | top << 2) << 16) | (x < 16 ? 0x80000000u : 0u)};
    }
    Vulkan::Buffer native;
    if (!Vulkan::CreateHostBuffer(context, native, pixels.size() * sizeof(pixels[0]), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
        return 1;
    std::memcpy(native.Mapped, pixels.data(), native.Size);
    const auto reconstruct = [&](bool tiled, bool legacy, std::vector<u32>& result) {
        VulkanNativeLayerUpscale kernel(context, width, height, scale, layers);
        if (!kernel.Init({native.Handle, 0, native.Size}, tiled)) return false;
        struct Product {
            VulkanNativeLayerUpscale& Kernel;
            bool Legacy;
            void RecordUploads(VkCommandBuffer cmd) { Kernel.Record(cmd, Legacy); }
            VkDescriptorBufferInfo GetReconstructedInfo() { return Kernel.GetInfo(); }
        } product{kernel, legacy};
        return ReadReconstructedArtwork(context, product, 0, width * height * scale * scale * layers * 4, result);
    };
    bool ok = true;
    for (bool legacy : {false, true}) {
        std::vector<u32> original, tiled;
        if (!reconstruct(false, legacy, original) || !reconstruct(true, legacy, tiled) || original.size() != tiled.size()) {
            ok = false;
            break;
        }
        u32 partial = 0;
        for (std::size_t i = 0; i < original.size(); ++i) {
            if (i % 4 == 3 && (original[i] & 0xffffu) != 0xffffu) ++partial;
            if (original[i] == tiled[i]) continue;
            if (i % 4 >= 2) { ok = Check(false, "tiled metadata or boundary coverage changed"); break; }
            for (int shift : {0, 8, 16, 24}) {
                const int delta = int((original[i] >> shift) & 255) - int((tiled[i] >> shift) & 255);
                if (std::abs(delta) > 1) { ok = Check(false, "tiled layer color differs by more than one RGBA8 level"); break; }
            }
            if (!ok) break;
        }
        if (!legacy && !partial) ok = Check(false, "fixture did not exercise partial coverage");
        if (!ok) break;
    }
    Vulkan::DestroyBuffer(context.GetDevice(), native);
    return ok ? 0 : 1;
}

int RunVulkanNativeLayerUpscaleTests(bool strict){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="native-layer-upscale";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(auto shape:{std::pair<u32,u32>{7,5},{32,24},{256,192}})for(u32 scale:{2u,3u,4u})if(!Cases(context,shape.first,shape.second,scale,strict))return 1;
    return 0;
}
