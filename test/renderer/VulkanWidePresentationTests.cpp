// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanWidePresentation.h"
#include "VulkanRasterFixture.h"
#include <cstdio>
#include <cstring>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include "OpenGL_shaders/WidePresentation.h"
#include "OpenGL_shaders/WideVertical.h"
#include "OpenGL_shaders/WideRectangular.h"
#include "OpenGL_shaders/WideCapture.h"
namespace Original
{
#include "reference/WidePresentationBeforeVulkan.h"
#include "reference/WideVerticalBeforeVulkan.h"
#include "reference/WideRectangularBeforeVulkan.h"
#include "reference/WideCaptureBeforeVulkan.h"
}
#endif
using namespace melonDS;
namespace
{
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Wide Vulkan presentation: %s\n",why);return ok;}
#ifdef OGLRENDERER_ENABLED
bool Reference(VkExtent2D view,u32 scale,u32 sourceScale,const WideFramePlan& plan,const std::vector<u32>& input,
    u32 targets,bool original,std::array<std::vector<u32>,2>& result,int sourceMode=-1,int operation=0,bool raw3D=false,int eva=16,
    const std::vector<u32>* sourceB=nullptr,int evb=0,bool feedback=false,bool composeB=false,u32 overlap=0,
    const WidePatternRows* patterns=nullptr)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();QOpenGLShaderProgram shader;
    const bool vertical=view.width==256,rectangular=view.width>256&&view.height>192;
    const char* fragment=feedback&&view.height==192?(original?Original::kWideCaptureFS:kWideCaptureFS):rectangular?(original?Original::kWideRectangularFS:kWideRectangularFS):
        vertical?(original?Original::kWideVerticalFS:kWideVerticalFS):(original?Original::kWidePresentationFS:kWidePresentationFS);
    if(!shader.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 140\nsmooth out vec3 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);fTexcoord=vec3(p,0);gl_Position=vec4(p*2.-1.,0,1);}")||
       !shader.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment))return false;
    using BindFrag=void(*)(GLuint,GLuint,const char*);const auto bind=reinterpret_cast<BindFrag>(context.getProcAddress("glBindFragDataLocation"));
    if(!bind)return false;bind(shader.programId(),0,feedback&&view.height==192?"oColor":"oTopColor");bind(shader.programId(),1,"oBottomColor");
    if(!shader.link()||!shader.bind())return false;
    struct alignas(16) Config{u32 Swaps[48][4];s32 Values[8];float Aux;};Config config{};
    for(u32 y=0;y<192;++y)config.Swaps[y/4][y%4]=plan.Display[y][3]&1;
    GLuint ubos[3],textures[4],fb,vao;gl->glGenBuffers(3,ubos);
    const auto upload=[&](u32 i,const char* name,const void* data,size_t size){
        gl->glBindBuffer(GL_UNIFORM_BUFFER,ubos[i]);gl->glBufferData(GL_UNIFORM_BUFFER,size,data,GL_STATIC_DRAW);
        const u32 block=gl->glGetUniformBlockIndex(shader.programId(),name);
        if(block!=GL_INVALID_INDEX){gl->glBindBufferBase(GL_UNIFORM_BUFFER,i,ubos[i]);gl->glUniformBlockBinding(shader.programId(),block,i);}};
    upload(0,"ubWideWindows",vertical?static_cast<const void*>(plan.Edges.data()+192):plan.Edges.data(),
        (vertical?256:rectangular?448:192)*sizeof(WideFramePlan::Edge));
    upload(1,"ubFinalPassConfig",&config,sizeof(config));
    upload(2,"ubWidePatterns",patterns,sizeof(WidePatternRows));
    const auto integer=[&](const char* name,int value){const int loc=shader.uniformLocation(name);if(loc>=0)gl->glUniform1i(loc,value);};
    const auto pair=[&](const char* name,int a,int b){const int loc=shader.uniformLocation(name);if(loc>=0)gl->glUniform2i(loc,a,b);};
    integer("WideInputA",0);integer("WideInputB",1);integer("InputA",0);integer("InputB",1);
    integer("uUsePatterns",patterns!=nullptr);
    integer("uWideWidth",view.width);integer("uHeight",view.height);integer("uWideOverlap",overlap);
    integer("uOperation",operation);integer("uRaw3D",raw3D);pair("uSize",view.width,view.height);pair("uBlend",eva,evb);
    if(feedback&&view.height==192)
    {
        integer("uWidth",view.width);integer("uOverlap",overlap);integer("uFullWidth",false);integer("uSourceBFullWidth",false);
        integer("uMode",operation-1);pair("uCompose",!raw3D,composeB);
    }
    if(rectangular)pair("uOverlap",overlap,overlap);else if(vertical)integer("uOverlap",overlap);
    const int mode=sourceMode<0?((plan.Display[0][3]&2)?1:0):sourceMode;
    pair("uWideModes",mode,0);pair("uModes",mode,0);
    pair("uWideDisplays",targets&1,targets&2);pair("uDisplays",targets&1,targets&2);
    const s32 presentations[]{plan.Display[0][0],plan.Display[0][1],plan.Display[0][2],plan.Display[192][0],plan.Display[192][1],plan.Display[192][2]};
    gl->glUniform3iv(shader.uniformLocation("uPresentation"),2,presentations);
    const WideCaptureStorage storage{view.width,view.height,scale,view.width>256?overlap:0,view.height>192?overlap:0};
    const u32 width=operation?storage.StoredWidth():view.width*scale,height=operation?storage.StoredHeight():view.height*scale;
    const WideCaptureStorage inputStorage{view.width,view.height,sourceScale,storage.OverlapX,storage.OverlapY};
    const u32 inputWidth=mode==2&&!operation?inputStorage.StoredWidth():view.width*sourceScale;
    const u32 inputHeight=mode==2&&!operation?inputStorage.StoredHeight():view.height*sourceScale;
    std::vector<u32> black(width*height,0);gl->glGenTextures(4,textures);
    for(u32 i=0;i<4;++i){gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(GL_TEXTURE_2D,textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,i==0?inputWidth:width,
            i==0?inputHeight:height,0,GL_RGBA,GL_UNSIGNED_BYTE,i==0?input.data():i==1?(sourceB?sourceB->data():black.data()):nullptr);}
    gl->glGenFramebuffers(1,&fb);gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);
    for(u32 i=0;i<2;++i)gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+i,GL_TEXTURE_2D,textures[2+i],0);
    const GLenum outputs[]{GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};gl->glDrawBuffers(2,outputs);
    gl->glGenVertexArrays(1,&vao);gl->glBindVertexArray(vao);gl->glViewport(0,0,width,height);gl->glDrawArrays(GL_TRIANGLES,0,3);
    for(u32 i=0;i<2;++i){result[i].resize(width*height);gl->glReadBuffer(outputs[i]);gl->glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,result[i].data());}
    const bool ok=gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteVertexArrays(1,&vao);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteTextures(4,textures);gl->glDeleteBuffers(3,ubos);
    return Check(ok,"GL wide reference setup/draw failed");
}
#endif
bool CaptureCase(const Vulkan::Context& context,VkExtent2D view,u32 scale)
{
    const WideCaptureStorage storage{view.width,view.height,scale};
    VulkanWideCapture capture(context,storage);if(!capture.Init())return false;
    TestScenes::RasterFixture raster(context);if(!raster.Init(scale,view.width*scale,view.height*scale))return false;
    std::vector<u32> source(view.width*view.height*scale*scale),rgba(source.size());
    for(u32 y=0;y<view.height*scale;++y)for(u32 x=0;x<view.width*scale;++x)
    {
        const u32 alpha[]{0,1,15,31};const u32 value=((x*3+y)&63)|(((y*7+x)&63)<<8)|(((x+y*3)&63)<<16)|(alpha[(x+y)%4]<<24);
        source[y*view.width*scale+x]=value;u32 rgb=((value>>24)*255u+15u)/31u<<24;
        for(u32 c=0;c<3;++c)rgb|=((((value>>(c*8))&63u)*255u+31u)/63u)<<(c*8);
        rgba[y*view.width*scale+x]=rgb;
    }
    if(!raster.Paint(source))return false;
    const VulkanRenderer3D::ExpandedRasterImage expanded{raster.Raster,{view.width*scale,view.height*scale},
        {{s32((view.width-256)*scale/2),s32((view.height-192)*scale/2)},{256*scale,192*scale}}};
    WideSceneRows rows{};
    for(auto& row:rows[0]){row.Enable3D=1;row.BGPrio[0]=0;row.BackColor=0x4123;
        row.BlendCnt=1u<<13;row.Display={-1,1,16,3};}
    const auto capturePlan=BuildWideLiveFramePlan(rows,view.width,view.height);
    VulkanWidePresentation output(context,view,scale);if(!output.Init())return false;
    const u32 nativePixels=256*192*scale*scale;std::vector<u32> native(nativePixels*2,0xA5452381u);
    for(bool raw:{false,true})for(u32 mode:{0u,2u})
    {
        const u32 control=(3u<<20)|(raw?1u<<24:0u)|(mode<<29)|7u;
        const WideCaptureHistory::Token token{1,capture.GetSlotCount()-(raw?1u:2u),DisplayCaptureLayout::ProductControl(control)};
        if(!capture.Store(token,capturePlan,expanded))return false;
        std::vector<u32> stored;if(!capture.ReadSlot(token.Slot,stored))return false;
#ifdef OGLRENDERER_ENABLED
        std::array<std::vector<u32>,2> glCapture;
        if(view.height>192)
        {
            if(!Reference(view,scale,scale,capturePlan,rgba,3,true,glCapture,1,mode==0?1:3,raw,7)||
                !Check(stored==glCapture[0],"source-A wide capture differs from frozen GL"))return false;
        }
        else if(raw)
        {
            for(u32 y=0;y<storage.StoredHeight();++y)for(u32 x=0;x<storage.StoredWidth();++x)
            {
                const auto p=storage.Expanded(x,y);
                if(!Check(stored[y*storage.StoredWidth()+x]==rgba[p[1]*view.width*scale+p[0]],"raw horizontal strips change source texels"))return false;
            }
        }
#endif
        WideSceneRows current{};
        for(auto& row:current[0]){row.BGPrio[2]=0;row.SourceLayer=2;row.BackColor=0x1234;
            row.BlendCnt=(2u<<6)|4u;row.BlendCoef[2]=5;
            row.Display={-1,2,3,s32(1u|((token.Slot+1)<<8)|(raw?0:8)|(!raw&&view.height==192?16:0))};}
        for(auto& row:current[1])row.Display={0,0,0,1};
        auto plan=BuildWideLiveFramePlan(current,view.width,view.height);
        if(!output.Render(0,plan,std::nullopt,{},native.data(),native.data()+nativePixels,1,capture.GetSource()))return false;
        void *top,*bottom;if(!output.GetFramebuffers(0,&top,&bottom))return false;
#ifdef OGLRENDERER_ENABLED
        auto referencePlan=plan;
        std::vector<u32> referenceInput=stored;int referenceMode=2;
        if(view.height==192)
        {
            referenceInput=rgba;referenceMode=3;
            for(u32 i=0;i<192;++i)for(u32 side=0;side<2;++side)
                referencePlan.Edges[i].Captured[side]=raw?WideEdgeVisible:capturePlan.Edges[i].Current[side];
        }
        std::array<std::vector<u32>,2> glDisplay;
        if(!Reference(view,scale,scale,referencePlan,referenceInput,1,true,glDisplay,referenceMode))return false;
#endif
        for(u32 y=0;y<view.height*scale;++y)for(u32 x=0;x<view.width*scale;++x)
        {
            const bool center=x>=(view.width-256)*scale/2&&x<(view.width+256)*scale/2&&
                y>=(view.height-192)*scale/2&&y<(view.height+192)*scale/2;
            const u32 value=static_cast<const u32*>(top)[y*view.width*scale+x];
            if(center){if(!Check(value==native[0],"captured margins replace native center"))return false;}
#ifdef OGLRENDERER_ENABLED
            else
            {
                const u32 rgb=(value&0xFF00FF00u)|((value&255u)<<16)|((value>>16)&255u);
                if(!Check(rgb==glDisplay[0][y*view.width*scale+x],"captured consumer effects differ from frozen GL"))
                {std::fprintf(stderr,"capture view=%ux%u scale=%u raw=%u mode=%u xy=%u,%u VK=%08x GL=%08x\n",view.width,view.height,scale,raw,mode,x,y,rgb,glDisplay[0][y*view.width*scale+x]);return false;}
            }
#endif
        }
    }
    // The first product survives a later bank slot without a full-atlas readback.
    std::printf("Wide source-A capture %ux%u %ux: raw/composed, source-A blend, native center and frozen GL consumers passed\n",view.width,view.height,scale);
    return true;
}

bool FeedbackCase(const Vulkan::Context& context,VkExtent2D view,u32 scale)
{
    VulkanWideCapture capture(context,{view.width,view.height,scale});if(!capture.Init())return false;
    TestScenes::RasterFixture raster(context);if(!raster.Init(scale,view.width*scale,view.height*scale))return false;
    const WideCaptureStorage storage{view.width,view.height,scale};
    std::array<std::vector<u32>,2> source,rgba;
    for(u32 frame=0;frame<2;++frame)
    {
        source[frame].resize(view.width*view.height*scale*scale);rgba[frame].resize(source[frame].size());
        for(u32 i=0;i<source[frame].size();++i)
        {
            const u32 alpha[]{0,1,15,31};const u32 c=((i*3+frame*17)&63)|(((i*7+frame*11)&63)<<8)|
                (((i*13+frame*29)&63)<<16)|(alpha[(i+frame)%4]<<24);source[frame][i]=c;
            u32 value=((c>>24)*255u+15u)/31u<<24;
            for(u32 j=0;j<3;++j)value|=((((c>>(j*8))&63u)*255u+31u)/63u)<<(j*8);
            rgba[frame][i]=value;
        }
    }
    WideSceneRows rows{};
    for(auto& row:rows[0]){row.Enable3D=1;row.BGPrio[0]=0;row.BackColor=0x1234;
        row.BlendCnt=(2u<<6)|1;row.BlendCoef[2]=7;row.Display={-1,0,0,3};}
    const auto oldPlan=BuildWideLiveFramePlan(rows,view.width,view.height);
    for(auto& row:rows[0]){row.BackColor=0x6543;row.BlendCnt=1u<<13;}
    auto plan=BuildWideLiveFramePlan(rows,view.width,view.height);
    for(u32 y=0;y<448;++y)for(u32 side=0;side<2;++side)
    {plan.Edges[y].Current[2+side]=oldPlan.Edges[y].Current[side];plan.Edges[y].Captured[2+side]=oldPlan.Edges[y].Captured[side];}
    const VulkanRenderer3D::ExpandedRasterImage expanded{raster.Raster,{view.width*scale,view.height*scale},
        {{s32((view.width-256)*scale/2),s32((view.height-192)*scale/2)},{256*scale,192*scale}}};
    u64 serial=0;u32 cases=0;
    for(bool rawB:{false,true})
    {
        const WideCaptureHistory::Token b{++serial,capture.GetSlotCount()-1,(3u<<20)|(rawB?1u<<24:0)};
        if(!raster.Paint(source[0])||!capture.Store(b,oldPlan,expanded))return false;
        std::vector<u32> storedB;if(!capture.ReadSlot(b.Slot,storedB)||!capture.CanUseFeedback(b))return false;
        if(!raster.Paint(source[1]))return false;
        for(bool rawA:{false,true})for(const auto weights:{std::array<u32,3>{1,0,16},{2,7,9},{3,16,16},{2,0,11}})
        {
            const u32 mode=weights[0],eva=weights[1],evb=weights[2];
            const WideCaptureHistory::Token result{++serial,capture.GetSlotCount()-2,(3u<<20)|(rawA?1u<<24:0)|(mode<<29)|eva|(evb<<8),true};
            const bool usesA=mode!=1&&eva;
            const auto uploads=capture.GetPlanUploadCount();
            if(!capture.Store(result,plan,usesA?std::optional{expanded}:std::nullopt,b))return false;
            if(!Check(capture.GetPlanUploadCount()==uploads+usesA,"B-only feedback uploads unused current-frame policies"))return false;
            std::vector<u32> actual;if(!capture.ReadSlot(result.Slot,actual))return false;
#ifdef OGLRENDERER_ENABLED
            std::array<std::vector<u32>,2> frozen,updated;
            if(!Reference(view,scale,scale,plan,rgba[1],3,true,frozen,1,mode==1?2:3,rawA,eva,&storedB,evb,true,!rawB&&view.height==192)||
                !Reference(view,scale,scale,plan,rgba[1],3,false,updated,1,mode==1?2:3,rawA,eva,&storedB,evb,true,!rawB&&view.height==192)||
                !Check(frozen[0]==updated[0],"shared feedback math changes original GL pixels"))return false;
            if(!Check(actual==frozen[0],"Vulkan feedback differs from frozen GL"))
            {
                for(u32 i=0;i<actual.size();++i)if(actual[i]!=frozen[0][i])
                {std::fprintf(stderr,"feedback %ux%u %ux Araw=%u Braw=%u mode=%u weights=%u,%u pixel=%u VK=%08x GL=%08x\n",
                    view.width,view.height,scale,rawA,rawB,mode,eva,evb,i,actual[i],frozen[0][i]);break;}
                return false;
            }
#endif
            const WideCaptureHistory::Token copy{++serial,capture.GetSlotCount()-3,(3u<<20)|(1u<<29),true};
            if(!capture.Store(copy,plan,std::nullopt,result))return false;
            if(!Check(capture.GetPlanUploadCount()==uploads+usesA,"completed feedback copy uploads a redundant plan"))return false;
            std::vector<u32> copied,unchanged;
            if(!capture.ReadSlot(copy.Slot,copied)||!Check(copied==actual,"feedback copy reapplies old effects")||
                !capture.ReadSlot(b.Slot,unchanged)||!Check(unchanged==storedB,"feedback overwrites its source slot"))return false;
            auto alias=copy;alias.Slot=result.Slot;
            if(!Check(!capture.Store(alias,plan,std::nullopt,result),"feedback permits an aliased read/write slot"))return false;
            ++cases;
        }
    }
    std::printf("Wide feedback %ux%u %ux: %u frozen-GL cases, source slots retained, GPU-only B copy and feedback chains exact\n",view.width,view.height,scale,cases);
    return true;
}

bool OverlapCase(const Vulkan::Context& context,VkExtent2D view,u32 scale,u32 sourceScale)
{
    const u32 ox=view.width>256?2:0,oy=view.height>192?2:0;
    const WideCaptureStorage storage{view.width,view.height,sourceScale,ox,oy};
    VulkanWideCapture capture(context,storage);if(!capture.Init())return false;
    VulkanWidePresentation output(context,view,scale,ox,oy);if(!output.Init())return false;
    TestScenes::RasterFixture raster(context);if(!raster.Init(sourceScale,view.width*sourceScale,view.height*sourceScale))return false;
    std::vector<u32> source(view.width*view.height*sourceScale*sourceScale),rgba(source.size());
    for(u32 y=0;y<view.height*sourceScale;++y)for(u32 x=0;x<view.width*sourceScale;++x)
    {
        const u32 c=((x*3+y)&63)|(((y*7+x)&63)<<8)|(((x+y*3)&63)<<16)|(31u<<24);
        source[y*view.width*sourceScale+x]=c;u32 value=0xFF000000u;
        for(u32 channel=0;channel<3;++channel)value|=((((c>>(channel*8))&63u)*255u+31u)/63u)<<(channel*8);
        rgba[y*view.width*sourceScale+x]=value;
    }
    if(!raster.Paint(source))return false;
    const VulkanRenderer3D::ExpandedRasterImage expanded{raster.Raster,{view.width*sourceScale,view.height*sourceScale},
        {{s32((view.width-256)*sourceScale/2),s32((view.height-192)*sourceScale/2)},{256*sourceScale,192*sourceScale}}};
    const u32 nativePixels=256*192*scale*scale;
    std::vector<u32> native(nativePixels*2);
    for(u32 i=0;i<native.size();++i)native[i]=0xA5000000u|((i*1789u)&0xFFFFFFu);
    u64 serial=0;
    for(u32 scenario=0;scenario<7;++scenario)
    {
        WideFramePlan plan{};
        const bool retained=scenario>=2&&scenario<=5,feedback=scenario==3;
        const u32 current=(scenario==5?1u:WideEdgeVisible)|((scenario==0||scenario==4||scenario==5)?WideNarrowBorder:0u);
        const u32 captured=(scenario==5?1u:WideEdgeVisible)|((scenario==2||scenario==3)?WideNarrowBorder:0u);
        for(auto& edge:plan.Edges){edge.Current[0]=edge.Current[1]=current;edge.Captured[0]=edge.Captured[1]=WideEdgeVisible;}
        WideCaptureHistory::Token token{};
        if(retained)
        {
            auto capturePlan=plan;
            for(auto& edge:capturePlan.Edges)edge.Current[0]=edge.Current[1]=captured;
            token={++serial,capture.GetSlotCount()-1,3u<<20};
            if(!capture.Store(token,capturePlan,expanded))return false;
            std::vector<u32> stored;if(!capture.ReadSlot(token.Slot,stored))return false;
            if(view.height==192)
            {
                for(u32 y=0;y<storage.StoredHeight();++y)for(u32 x=0;x<storage.StoredWidth();++x)
                {
                    const auto p=storage.Expanded(x,y);
                    if(!Check(stored[y*storage.StoredWidth()+x]==rgba[p[1]*view.width*sourceScale+p[0]],
                        "horizontal capture loses actual native-overlap texels"))return false;
                }
            }
#ifdef OGLRENDERER_ENABLED
            else
            {
                std::array<std::vector<u32>,2> gl;
                if(!Reference(view,sourceScale,sourceScale,capturePlan,rgba,1,true,gl,1,1,false,16,nullptr,0,false,false,2)||
                    !Check(stored==gl[0],"overlapped source-A capture differs from frozen GL"))return false;
            }
#endif
            if(feedback)
            {
                const WideCaptureHistory::Token copy{++serial,capture.GetSlotCount()-2,(3u<<20)|(1u<<29),true};
                if(!capture.Store(copy,{},std::nullopt,token))return false;
                token=copy;
            }
        }
        for(u32 y=0;y<192;++y)
        {
            plan.Display[y]={-1,0,0,s32(1u|(retained?((token.Slot+1)<<8)|8u|(!feedback&&view.height==192?16u:0u):2u))};
            plan.Display[192+y]={-1,0,0,1};
        }
        // Live fringe rows and columns with a real consuming mask must remain native.
        if(scenario==0)
        {
            plan.Edges[17].Current[0]=1;plan.Edges[192+23].Current[1]=1;
        }
        if(!output.Render(0,plan,scenario==6||retained?std::nullopt:std::optional{expanded},{},
            native.data(),native.data()+nativePixels,1,retained?capture.GetSource():VulkanWideCaptureSource{}))return false;
        void *top,*bottom;if(!output.GetFramebuffers(0,&top,&bottom))return false;
#ifdef OGLRENDERER_ENABLED
        auto referencePlan=plan;
        if(retained)for(auto& edge:referencePlan.Edges)edge.Captured[0]=edge.Captured[1]=captured;
        std::array<std::vector<u32>,2> gl;
        // This opaque, effect-free retained product and its B-only copy must
        // reproduce the original live texel, including each overlap sample.
        if(!Reference(view,scale,sourceScale,referencePlan,rgba,1,true,gl,1,0,false,16,nullptr,0,false,false,2))return false;
#endif
        u32 replaced=0;
        for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x)
        {
            const u32 nx=x/scale,ny=y/scale;
            const bool hx=ox&&(nx<ox||nx>=256-ox),vy=oy&&(ny<oy||ny>=192-oy);
            const bool repair=screen==0&&scenario!=6&&((hx&&ShouldFillWideNarrowBorder(plan.Edges[ny].Current[nx<128?0:1],captured,retained))||
                (vy&&ShouldFillWideNarrowBorder(plan.Edges[192+nx].Current[ny<96?0:1],captured,retained)));
            const u32 index=(y+(view.height-192)*scale/2)*view.width*scale+x+(view.width-256)*scale/2;
            const u32 actual=static_cast<const u32*>(screen?bottom:top)[index];
            if(!repair)
            {
                if(!Check(actual==native[screen*nativePixels+y*256*scale+x],"unproved fringe or native interior changed"))
                {std::fprintf(stderr,"overlap %ux%u output=%u source=%u case=%u screen=%u native=%u,%u actual=%08x expected=%08x\n",view.width,view.height,scale,sourceScale,scenario,screen,nx,ny,actual,native[screen*nativePixels+y*256*scale+x]);return false;}
            }
            else
            {
                ++replaced;
#ifdef OGLRENDERER_ENABLED
                const u32 rgb=(actual&0xFF00FF00u)|((actual&255u)<<16)|((actual>>16)&255u);
                if(!Check(rgb==gl[screen][index],"proved fringe differs from frozen GL"))
                {std::fprintf(stderr,"overlap %ux%u output=%u source=%u case=%u native=%u,%u VK=%08x GL=%08x\n",view.width,view.height,scale,sourceScale,scenario,nx,ny,rgb,gl[screen][index]);return false;}
#endif
            }
        }
        if(!Check((replaced!=0)==(scenario==0||scenario==2||scenario==3||scenario==4),"overlap fixture did not exercise expected repair"))return false;
    }
    // A reduced atlas remains usable; references beyond its allocated history
    // and truncated policy descriptors must be rejected before submission.
    WideFramePlan bounded{};
    for(auto& edge:bounded.Edges)edge.Current[0]=edge.Current[1]=WideEdgeVisible;
    const WideCaptureHistory::Token retained{++serial,8,3u<<20};
    if(!capture.Store(retained,bounded,expanded))return false;
    for(u32 y=0;y<192;++y)bounded.Display[y]={-1,0,0,1|(9<<8)|8|(view.height==192?16:0)};
    auto limited=capture.GetSource();limited.Slots=9;limited.Pixels.range=VkDeviceSize(storage.Pixels())*9*4;
    limited.Policies.range=sizeof(WideFramePlan)*9;
    if(!Check(output.Render(0,bounded,std::nullopt,{},native.data(),native.data()+nativePixels,1,limited),
        "valid reduced capture atlas was rejected"))return false;
    limited.Policies.range=sizeof(WideFramePlan);
    if(!Check(!output.Render(0,bounded,std::nullopt,{},native.data(),native.data()+nativePixels,1,limited),
        "truncated capture policies accepted"))return false;
    limited.Policies.range=sizeof(WideFramePlan)*9;bounded.Display[0][3]=1|(10<<8);
    if(!Check(!output.Render(0,bounded,std::nullopt,{},native.data(),native.data()+nativePixels,1,limited),
        "capture reference exceeds reduced atlas"))return false;
    std::printf("Wide overlap %ux%u output %ux source %ux: live/capture/feedback, real edge texels, masked negatives, exact native interior and bounded history passed\n",view.width,view.height,scale,sourceScale);
    return true;
}

bool Case(const Vulkan::Context& context,VkExtent2D view,u32 scale,u32 sourceScale)
{
    VulkanWidePresentation output(context,view,scale);if(!output.Init())return false;
    const u32 width=view.width*scale,height=view.height*scale;
    const u32 sourceWidth=view.width*sourceScale,sourceHeight=view.height*sourceScale,stride=sourceWidth+16;
    TestScenes::RasterFixture raster(context);if(!raster.Init(sourceScale,stride,sourceHeight+8))return false;
    std::vector<u32> source(stride*(sourceHeight+8),0x1F3F003Fu),rgba(sourceWidth*sourceHeight);
    for(u32 y=0;y<sourceHeight;++y)for(u32 x=0;x<sourceWidth;++x)
    {
        const u32 alpha[]{0u,1u,15u,31u};const u32 color=((x*3+y)&63)|(((y*7+x)&63)<<8)|(((x+y*3)&63)<<16)|(alpha[(x+y)%4]<<24);
        source[y*stride+x]=color;u32 value=((color>>24)*255u+15u)/31u<<24;
        for(u32 c=0;c<3;++c)value|=((((color>>(c*8))&63u)*255u+31u)/63u)<<(c*8);rgba[y*sourceWidth+x]=value;
    }
    if(!raster.Paint(source))return false;
    const VulkanRenderer3D::ExpandedRasterImage expanded{raster.Raster,{sourceWidth,sourceHeight},
        {{s32((view.width-256)*sourceScale/2),s32((view.height-192)*sourceScale/2)},{256*sourceScale,192*sourceScale}}};
    const u32 pixels=256*192*scale*scale;std::vector<u32> native(pixels*2);
    for(u32 i=0;i<native.size();++i)native[i]=0xA5000000u|((i*1789u)&0xFFFFFFu);
    Vulkan::Buffer gpu;if(!Vulkan::CreateHostBuffer(context,gpu,native.size()*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    struct ReleaseGPUInput
    {
        const Vulkan::Context& Context;Vulkan::Buffer& Buffer;VulkanWidePresentation& Output;
        ~ReleaseGPUInput(){Output.Wait();Vulkan::DestroyBuffer(Context.GetDevice(),Buffer);}
    } release{context,gpu,output};
    std::memcpy(gpu.Mapped,native.data(),native.size()*4);
    WidePatternRows patterns{};
    for (int side=0;side<2;++side)
    {
        auto& band=patterns[57]; band.Policy[side]=1;
        for (u32 k=0;k<16;++k)
            band.Colors[side][k/2] |= (k+side*16u)<<((k&1)*16);
    }
    for(u32 scenario=0;scenario<6;++scenario)
    {
        WideSceneRows rows{};
        for(u32 engine=0;engine<2;++engine)for(u32 y=0;y<192;++y)
        {
            auto& row=rows[engine][y];row.Enable3D=engine==0;row.BGPrio[0]=scenario==2?3u:0u;
            row.BackColor=0xE463;row.Display={-1,scenario==3?1:0,scenario==3?4:0,s32((y/17)&1)|(engine==0&&scenario!=3?2:0)};
            if(scenario==1){row.BlendCnt=(2u<<6)|0x21u;row.BlendCoef[2]=12;
                row.WinRegs=0x3FFFFF21u;row.WinMask=(y%3)?2:0;row.WinPos[0]=1;row.WinPos[1]=255;}
            if(scenario==2)row.BlendCnt=1u<<13;
            if(scenario==3&&engine==1)row.Display[0]=63;
            if(scenario==5)
            {
                row.BackColor=0; row.Display[3]=engine==0?3:1;
                row.WinRegs=0x21FFFF00; row.WinMask=y>=24 && y<168 ? 2 : 0;
                row.WinPos[0]=7; row.WinPos[1]=249;
            }
        }
        const auto plan=BuildWideLiveFramePlan(rows,view.width,view.height);const u32 targets=scenario==3?1u:3u;
        const u32 slot=scenario&1;const VkDescriptorBufferInfo info{gpu.Handle,0,gpu.Size};
        const auto* pattern=scenario==4 ? &patterns : nullptr;
        if(!output.Render(slot,plan,expanded,scenario==0?VkDescriptorBufferInfo{}:info,native.data(),native.data()+pixels,targets,{},pattern))return false;
        void *top,*bottom;if(!output.GetFramebuffers(slot,&top,&bottom))return false;
#ifdef OGLRENDERER_ENABLED
        std::array<std::vector<u32>,2> original,updated;
        if(!Reference(view,scale,sourceScale,plan,rgba,targets,true,original)||
           !Reference(view,scale,sourceScale,plan,rgba,targets,false,updated,-1,0,false,16,nullptr,0,false,false,0,pattern)||
           (!pattern && !Check(original==updated,"shared wide color rules change frozen original GL pixels")))return false;
#endif
        for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)
        {
            const u32 actual=static_cast<const u32*>(screen?bottom:top)[y*width+x];
            const s32 nx=s32(x)-s32((view.width-256)*scale/2),ny=s32(y)-s32((view.height-192)*scale/2);
            const bool center=nx>=0&&ny>=0&&nx<s32(256*scale)&&ny<s32(192*scale);
            const bool banner=pattern && screen==0 && ny>=s32(57*scale) && ny<s32(58*scale) && !center;
            if(banner)
            {
                const int phase=(nx<0 ? (nx-int(scale)+1)/int(scale) : nx/int(scale)) & 15;
                const u32 red=(phase+(nx<0?0:16))*8u;
                if(!Check(actual==(0xFF000000u|(red<<16)),"Vulkan changed banner phase or side"))return false;
#ifdef OGLRENDERER_ENABLED
                if(!Check(updated[screen][y*width+x]==(0xFF000000u|red),"OpenGL changed banner phase or side"))return false;
#endif
            }
            else if(center && !(scenario==5 && view.width>256 && screen==0 &&
                    ny>=s32(24*scale) && ny<s32(168*scale) && (nx<s32(7*scale)||nx>=s32(249*scale))))
            {if(!Check(actual==native[screen*pixels+ny*256*scale+nx],"native center changed during margin composition"))return false;}
#ifdef OGLRENDERER_ENABLED
            else
            {
                const u32 rgb=(actual&0xFF00FF00u)|((actual&255u)<<16)|((actual>>16)&255u);
                if(!Check(rgb==original[screen][y*width+x] && rgb==updated[screen][y*width+x],"margin color/order/window/brightness differs from original GL"))
                {std::fprintf(stderr,"view=%ux%u scale=%u scenario=%u screen=%u xy=%u,%u VK=%08x GL=%08x\n",view.width,view.height,scale,scenario,screen,x,y,rgb,original[screen][y*width+x]);return false;}
            }
#endif
        }
        if(!Check(output.GetNativeUploadCount()==1,"GPU-native source caused an extra CPU frame upload"))return false;
    }
    if(!Check(output.GetOutput(0).buffer&&output.GetOutput(1).buffer&&output.GetOutput(0).buffer!=output.GetOutput(1).buffer&&
        !output.GetOutput(2).buffer,"wide GPU slot ownership is invalid"))return false;
    WideFramePlan noRaster{};
    for(auto& row:noRaster.Display)row={-1,1,4,3};
    for(u32 y=0;y<192;++y)noRaster.Display[192+y]={63,0,0,1};
    if(!output.Render(0,noRaster,std::nullopt,{gpu.Handle,0,gpu.Size},nullptr,nullptr,3))return false;
    void *top,*bottom;if(!output.GetFramebuffers(0,&top,&bottom))return false;
    for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)
    {
        const s32 nx=s32(x)-s32((view.width-256)*scale/2),ny=s32(y)-s32((view.height-192)*scale/2);
        const bool center=nx>=0&&ny>=0&&nx<s32(256*scale)&&ny<s32(192*scale);
        const u32 expected=center?native[screen*pixels+ny*256*scale+nx]:screen?0xFFFCFCFCu:0xFF3C3C3Cu;
        if(!Check(static_cast<const u32*>(screen?bottom:top)[y*width+x]==expected,
            "absent 3D source changes center, display override or late brightness"))return false;
    }
    if(!Check(output.GetNativeUploadCount()==1,"absent raster caused a GPU-native frame readback/upload"))return false;
    std::printf("Wide presentation %ux%u output %ux raster %ux: 6 policies, native interior exact, GPU input avoids upload, retained slots distinct\n",view.width,view.height,scale,sourceScale);
    return true;
}
}
int RunVulkanWidePresentationTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="wide-presentation";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(const auto dimensions:{std::array<u32,4>{342,192,1,1},{342,192,2,1},{256,258,2,2},{344,258,2,2},{344,258,4,1}})
        if(!OverlapCase(context,{dimensions[0],dimensions[1]},dimensions[2],dimensions[3]))return 1;
    for(const auto dimensions:{std::array<u32,3>{342,192,1},{256,258,2},{344,258,2}})
        if(!FeedbackCase(context,{dimensions[0],dimensions[1]},dimensions[2]))return 1;
    for(const auto dimensions:{std::array<u32,3>{342,192,1},{342,192,2},{256,258,1},{344,258,2}})
        if(!CaptureCase(context,{dimensions[0],dimensions[1]},dimensions[2]))return 1;
    for(const auto dimensions:{std::array<u32,3>{342,192,1},{342,192,2},{256,258,2},{344,258,2},{384,288,1}})
        if(!Case(context,{dimensions[0],dimensions[1]},dimensions[2],dimensions[2]))return 1;
    if(!Case(context,{342,192},2,1)||!Case(context,{344,258},4,1))return 1;
    return 0;
}
