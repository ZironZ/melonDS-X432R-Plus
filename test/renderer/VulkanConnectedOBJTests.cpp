// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "ConnectedOBJSourcePlan.h"
#include "VulkanScanoutBatch.h"
#include "VulkanScanoutProbe.h"
#include "WideMelon.h"
#include "VulkanOBJSources.h"
#include "GPU_VulkanScanout.h"
#include "NativeArtworkColor.h"
#include "OBJSourceDecoder.h"
#include "NDS.h"
#include <cstdio>
#include <chrono>
#include <vector>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QFile>
#endif
using namespace melonDS;

namespace
{
bool Check(bool ok, const char* message)
{
    if (!ok) std::fprintf(stderr,"Connected OBJ: %s\n",message);
    return ok;
}
u32 BGRA(u32 c)
{
    const u32 rgb=((c<<18)&0xFC0000)|((c<<2)&0xFC00)|((c>>14)&0xFC);
    return 0xFF000000|rgb|((rgb&0xC0C0C0)>>6);
}

#ifdef OGLRENDERER_ENABLED
// Exercise the production shared source kernel on a joined source, with
// explicit coordinates. This separates source reconstruction from incidental
// GL vertex interpolation. OAM ownership is checked independently below.
bool SampleGL(const std::vector<u32>& pixels, u32 width, u32 height,
    const std::vector<std::array<float,2>>& coordinates, std::vector<u32>& result)
{
    if (coordinates.empty()) return false;
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();
    if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile weights(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/Spline36Weights.glsl");
    QFile kernel(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/OBJSourceSpline36.glsl");
    if(!weights.open(QIODevice::ReadOnly)||!kernel.open(QIODevice::ReadOnly))return false;
    QByteArray fragment=R"(#version 430
layout(std430,binding=0) readonly buffer Coordinates {vec2 coords[];};
uniform sampler2D Source;
layout(location=0) out vec4 color;
vec4 FetchOBJSource(int ignored,ivec2 p)
{
    if(any(lessThan(p,ivec2(0)))||any(greaterThanEqual(p,textureSize(Source,0))))return vec4(0);
    return texelFetch(Source,p,0);
}
#define OBJ_SOURCE_HANDLE int
)";
    fragment+=weights.readAll()+kernel.readAll()+R"(
void main() {uint i=uint(gl_FragCoord.y)*128u+uint(gl_FragCoord.x);
color=i<coords.length()?SampleOBJSourceSpline36(0,coords[i],true):vec4(0);}
)";
    QOpenGLShaderProgram program;
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,
        "#version 430\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2-1,0,1);}")||
        !program.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment)||!program.link()||!program.bind())return false;
    std::vector<u32> stored(pixels.size());
    for(u32 p=0;p<pixels.size();++p)
    {
        const u32 encoded=EncodeNativeArtworkColor(pixels[p]);
        stored[p]=pixels[p]&0xFF000000;
        for(u32 s:{0u,8u,16u})
        {const u32 b=(encoded>>s)&255;stored[p]|=((b&63)*4+(b>>6))<<s;}
    }
    GLuint textures[2],buffer,fb,vao;
    gl->glGenTextures(2,textures);gl->glGenBuffers(1,&buffer);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    gl->glBindVertexArray(vao);gl->glBindBuffer(GL_SHADER_STORAGE_BUFFER,buffer);
    gl->glBufferData(GL_SHADER_STORAGE_BUFFER,coordinates.size()*sizeof(coordinates[0]),coordinates.data(),GL_STATIC_DRAW);
    gl->glBindBufferBase(GL_SHADER_STORAGE_BUFFER,0,buffer);
    gl->glActiveTexture(GL_TEXTURE0);gl->glBindTexture(GL_TEXTURE_2D,textures[0]);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,stored.data());
    program.setUniformValue("Source",0);
    const u32 rows=(coordinates.size()+127)/128;
    gl->glActiveTexture(GL_TEXTURE1);gl->glBindTexture(GL_TEXTURE_2D,textures[1]);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,128,rows,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[1],0);
    gl->glViewport(0,0,128,rows);gl->glDrawArrays(GL_TRIANGLES,0,3);
    result.resize(128*rows);gl->glReadPixels(0,0,128,rows,GL_RGBA,GL_UNSIGNED_BYTE,result.data());
    result.resize(coordinates.size());for(auto& c:result)c=(c>>24)?((c>>2)&0x003F3F3F)|0xFF000000:0;
    const bool ok=gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteTextures(2,textures);gl->glDeleteBuffers(1,&buffer);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);
    return ok;
}

bool AssembleGL(const OBJAssemblyLayout& layout,const u8* bytes,const u16* palette,std::vector<u32>& pixels)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+"/2DOpaqueOBJAssemblyFS.glsl");if(!file.open(QIODevice::ReadOnly))return false;
    QOpenGLShaderProgram program;
    if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,
        "#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2-1,0,1);}")||
        !program.addShaderFromSourceCode(QOpenGLShader::Fragment,file.readAll())||!program.link()||!program.bind())return false;
    const u32 width=u32(layout.Parts.size())*64;
    std::vector<u32> atlas(width*64);std::vector<GLint> rects;
    for(u32 i=0;i<layout.Parts.size();++i)
    {
        const auto& s=layout.Parts[i].Source;std::vector<u32> decoded(s.Width*s.Height);
        DecodeOBJSource(s,bytes,0x3FFFF,palette,nullptr,decoded.data(),s.Width);
        rects.insert(rects.end(),{GLint(i*64),0,GLint(s.Width),GLint(s.Height)});
        for(u32 y=0;y<s.Height;++y)for(u32 x=0;x<s.Width;++x)
        {
            const u32 c=decoded[y*s.Width+x],e=EncodeNativeArtworkColor(c);u32 stored=c&0xFF000000;
            for(u32 shift:{0u,8u,16u}){const u32 b=(e>>shift)&255;stored|=((b&63)*4+(b>>6))<<shift;}
            atlas[y*width+i*64+x]=stored;
        }
    }
    GLuint tex[2],vao,fb;gl->glGenTextures(2,tex);gl->glGenVertexArrays(1,&vao);gl->glBindVertexArray(vao);gl->glGenFramebuffers(1,&fb);
    gl->glActiveTexture(GL_TEXTURE0);gl->glBindTexture(GL_TEXTURE_2D,tex[0]);
    gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,64,0,GL_RGBA,GL_UNSIGNED_BYTE,atlas.data());
    program.setUniformValue("Source",0);program.setUniformValue("uMemberCount",int(layout.Parts.size()));
    gl->glUniform2i(program.uniformLocation("uRootSize"),layout.Width,layout.Height);
    gl->glUniform4iv(program.uniformLocation("uMembers"),layout.Parts.size(),rects.data());
    gl->glActiveTexture(GL_TEXTURE1);gl->glBindTexture(GL_TEXTURE_2D,tex[1]);gl->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,layout.Width,layout.Height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex[1],0);
    gl->glViewport(0,0,layout.Width,layout.Height);gl->glDrawArrays(GL_TRIANGLES,0,3);
    pixels.resize(layout.Width*layout.Height);gl->glReadPixels(0,0,layout.Width,layout.Height,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
    for(auto& c:pixels)c=(c>>24)?((c>>2)&0x003F3F3F)|0xFF000000:0;
    const bool ok=gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteTextures(2,tex);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return ok;
}
#endif

u32 MemberCount(u32 kind){return kind==15?6:kind==14?4:kind==12?128:kind==11||kind==13?16:kind<4?2:kind==6?8:kind==5||kind==9?4:3;}

void SetPair(u16* oam, u32 kind, bool eightBit)
{
    for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    if(kind==14||kind==15){
        const u32 columns=kind==15?3u:2u;
        for(u32 i=0;i<columns*2;++i){oam[i*4]=(i/columns)*64|(eightBit?0x2000:0);
            oam[i*4+1]=(i%columns)*64|0xC000;oam[i*4+2]=4+(i%columns)*(eightBit?16:8)+(i/columns)*256;}
        return;
    }
    if(kind==10)
    {
        for(u32 i=0;i<3;++i)
        {
            const u32 size=8u<<i,offset=(32-size)/2;
            oam[i*4]=offset|(eightBit?0x2000:0);oam[i*4+1]=offset|(i<<14);
            oam[i*4+2]=i==0?4:i==1?64:256;
        }
        return;
    }
    if(kind>=4)
    {
        const u32 count=MemberCount(kind);
        for(u32 i=0;i<count;++i)
        {
            const u32 col=kind==12?i%16:kind==13?0:kind==5||kind==9?i%2:kind==8?0:i;
            const u32 row=kind==12?i/16:kind==13?i:kind==5||kind==9?i/2:kind==8?i:0;
            const u32 x=kind==7?(count-1-i)*8:col*(kind==9?16:8);
            const u32 y=kind==8?(count-1-i)*8:row*(kind==9?16:8);
            oam[i*4]=y|(eightBit?0x2000:0)|(kind==9?0x300:0);
            oam[i*4+1]=x|(kind==7?0x1000:kind==8?0x2000:kind==9?31<<9:0);
            oam[i*4+2]=4+col*(eightBit?2:1)+row*32;
        }
        oam[31*16+3]=oam[31*16+15]=128;oam[31*16+7]=oam[31*16+11]=0;
        return;
    }
    const bool vertical=kind==3;
    const bool doubled=kind==1;
    oam[0]=0x100|(doubled?0x200:0)|(eightBit?0x2000:0)|(vertical?248:0);
    oam[4]=0x100|(doubled?0x200:0)|(eightBit?0x2000:0);
    oam[1]=(31<<9)|(kind==2?504:0);
    oam[5]=(31<<9)|(doubled?16:kind==0?8:0);
    oam[2]=4;
    oam[6]=4+(vertical?32:eightBit?2:1);
    oam[31*16+3]=oam[31*16+15]=doubled?128:256;
    oam[31*16+7]=oam[31*16+11]=0;
}

// Expand an OAM member into the joined coordinate space. The inline
// Spline36 shader samples the original paletted VRAM, including neighbours.
// Keep the independent reference on the original member bounds and origin.
static ScanoutOBJ InlineObject(ScanoutOBJ o)
{
    if(!(o.Flags&32u)){
        if(o.DX<0)o.X+=256;
        if(o.StepYY<0)o.Y+=256;
        o.Flags|=32u;
    }
    return o;
}

static void StageRow(TestScenes::ScanoutBatch& batch,GPU& gpu,u32 y)
{
    auto& row=batch.Frame().Rows[y];
    auto& e=row.Engines[0];
    e.Layers=16;
    e.Display=gpu.GPU2D_A.DispCnt;
    e.Palette[0]=1|(3<<5)|(5<<10);
    std::memcpy(e.Palette+128,gpu.Palette+512,512);
    e.OBJBase=y*128;
    row.CaptureWidth=256;
}

bool TestSource(const Vulkan::Context& context,u32 scale,u32 kind,bool eightBit)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=16;
    gpu.MapVRAM_AB(0,0x82);
    auto* oam=reinterpret_cast<u16*>(gpu.OAM);SetPair(oam,kind,eightBit);
    std::array<u16,256> palette{};
    for(u32 i=0;i<palette.size();++i){palette[i]=u16(i*719);gpu.WritePalette<u16>(0x200+i*2,palette[i]);}
    // Distinct neighbor colors, transparent holes, and a high-frequency seam.
    const u32 count=MemberCount(kind);
    for(u32 member=0;member<count;++member)for(u32 y=0;y<8;++y)for(u32 x=0;x<(eightBit?8u:4u);++x)
    {
        const auto layout=OBJSourceLayout::Decode(oam[member*4],oam[member*4+1],oam[member*4+2],engine.DispCnt);
        const u8 value=(x+y)%5==0?0:eightBit?u8(1+member*23+x+y*8):u8((1+(member*7+x)%15)*17);
        gpu.WriteVRAM_AOBJ<u8>(layout.Base+y*(eightBit?8:4)+x,value);
    }
    ConnectedOBJSourcePlan plan;plan.Update(oam,engine.DispCnt,kind>=4,false,kind==15?192:kind>=11?128:64);
    if(!Check(plan.Get(0).Region&&plan.Get(0).Layout==plan.Get(1).Layout,"fixture has one complete connected source"))return false;
    const auto joined=plan.Get(0).Layout;
    std::vector<u32> artwork(joined.Width*joined.Height);
    DecodeOBJSource(joined,gpu.VRAM_A,0x3FFFF,palette.data(),nullptr,artwork.data(),joined.Width);
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init(VulkanScanoutProgram::Spline36))return false;
    auto& frame=batch.Frame();frame.FilterOBJ=1;frame.End=40;
    std::memcpy(frame.MainOBJ,gpu.VRAM_A,128*1024);
    std::vector<u32> expected(256*192*scale*scale,0x000A0602);
    std::vector<std::array<float,2>> coordinates;
    std::vector<u32> positions;
    for(u32 y=0;y<frame.End;++y)
    {
        StageRow(batch,gpu,y);
        auto& e=frame.Rows[y].Engines[0];
        ScanoutOBJPrefetch row;row.Latch(engine,oam,y);
        for(u32 i=0;i<row.Count;++i){
            auto& r=row.Objects[i];
            r=InlineObject(r);
            const auto& member=plan.Get(row.Indices[i]);
            if(!Check(member.Region&&member.Layout==joined,"joined OAM context missing"))return false;
            r.ArtworkRegion=member.Region;
            auto& o=frame.Objects[e.OBJBase+e.OBJCount++];
            o=r;o.X+=(member.Region&255)*256;o.Y+=((member.Region>>8)&255)*256;
            o.Size=joined.Width|(joined.Height<<16);o.Base=joined.Base;o.Stride=joined.Stride;
        }
        for(u32 sy=0;sy<scale;++sy)for(u32 x=0;x<256*scale;++x)
        {
            for(u32 i=0;i<row.Count;++i)
            {
                const auto& r=row.Objects[i];
                if(s32(x/scale)<r.Left||s32(x/scale)>=r.Right)continue;
                const s32 nx=(r.X+r.DX*(s32(x/scale)-r.Left))*s32(2*scale)+r.DX*s32(2*(x%scale)+1)+r.StepYX*s32(2*sy+1);
                const s32 ny=(r.Y+r.DY*(s32(x/scale)-r.Left))*s32(2*scale)+r.DY*s32(2*(x%scale)+1)+r.StepYY*s32(2*sy+1);
                const s32 denominator=512*scale;
                if(nx<0||ny<0||nx>=s32((r.Size&65535))*denominator||ny>=s32((r.Size>>16))*denominator)continue;
                const u32 cx=(r.ArtworkRegion&255)+nx/denominator,cy=((r.ArtworkRegion>>8)&255)+ny/denominator;
                const u32 color=artwork[cy*joined.Width+cx];if(!(color>>24))continue;
                const u32 index=(y*scale+sy)*256*scale+x;
                expected[index]=color;
                coordinates.push_back({float(nx)/denominator+float(r.ArtworkRegion&255),float(ny)/denominator+float((r.ArtworkRegion>>8)&255)});
                positions.push_back(index);break;
            }
        }
    }
    std::vector<u32> actual,retained;
    if(!batch.Draw()||!batch.LCD(0,actual)||!batch.Capture(frame.End,retained))return false;
    for(u32 p=0;p<40*scale*256*scale;++p)
        if(expected[p]==0x000A0602&&!Check(actual[p]==BGRA(0x000A0602),"joined context changes original sprite ownership or bounds"))return false;
#ifdef OGLRENDERER_ENABLED
    std::vector<u32> gl;if(!SampleGL(artwork,joined.Width,joined.Height,coordinates,gl))return false;
    u32 different=0,maxError=0;
    for(u32 i=0;i<positions.size();++i)
    {
        const u32 c=actual[positions[i]],rgb=((c>>18)&63)|(((c>>10)&63)<<8)|(((c>>2)&63)<<16);
        bool differs=false;
        for(u32 s:{0u,8u,16u})
        {
            const u32 error=std::abs(s32((rgb>>s)&63)-s32((gl[i]>>s)&63));
            maxError=std::max(maxError,error);differs|=error!=0;
            if(!Check(error<=1,"joined source exceeds one RGB6 step against the GL source kernel"))return false;
        }
        different+=differs;
    }
    std::printf("Connected OBJ source scale=%u kind=%u format=%u: %zu owned pixels, %u small differences, max RGB6 error %u\n",
        scale,kind,eightBit?8:4,positions.size(),different,maxError);
#endif
    // Keep the joined source but switch the same compositor to nearest. The
    // packed context origin must not change native member sampling or alpha.
    frame.FilterOBJ=0;
    std::vector<u32> nearest;
    if(!batch.Draw()||!batch.LCD(0,nearest))return false;
    for(u32 p=0;p<retained.size();++p){
        if(!Check(nearest[p]==BGRA(expected[p]),"joined nearest transition changes original member texels"))return false;
        if(!Check(BGRA(retained[p])==actual[p],"joined scene re-capture differs from display operands"))return false;
    }
    return Check(!positions.empty(),"fixture produces nontrivial joined artwork");
}

bool TestNative(u32 scale,u32 kind,bool neural=false,bool contour=false,RendererSettings::GLScaleAlgorithm model=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool neuralMask=false,bool fractional=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3)
{
    std::vector<u32> baseline;std::vector<u8> guest;
    std::vector<u32> binary;
    for(u32 variant=0;variant<(fractional?3u:2u);++variant)
    {
        const bool enhanced=variant!=0;
        auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
        gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));auto& renderer=gpu.GetRenderer();
        RendererSettings settings{};settings.ScaleFactor=enhanced?scale:1;
        settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=enhanced&&fractional;
        settings.WholeScene2D.HybridStrictAffineConnectedSources=true;
        settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        settings.VulkanFinalUpscaleAlgorithm=neural?model:RendererSettings::GLScaleAlgorithm::Spline36;
        auto& policy=settings.WholeScene2D;
        policy.HybridStrictAffineHighRes=enhanced;
        policy.HybridStrictAffineSourceEnhancement=enhanced;
        policy.HybridAffineAlpha=fractional&&variant==1?RendererSettings::AffineAlphaReconstruction::NativeMask:neuralMask?maskAlgorithm:fractional&&variant==2?
            RendererSettings::AffineAlphaReconstruction::Bilinear:RendererSettings::AffineAlphaReconstruction::NativeMask;
        settings.VulkanHighResolutionCapture=enhanced;
        renderer.SetRenderSettings(settings);
        gpu.ScreensEnabled=gpu.ScreenSwap=true;
        gpu.MapVRAM_AB(0,0x82);gpu.MapVRAM_AB(1,0x80);gpu.MapVRAM_CD(3,0x84);
        auto* oam=reinterpret_cast<u16*>(gpu.OAM);
        for(u32 e=0;e<2;++e)
        {
            SetPair(oam+e*512,kind,true);
            auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
            engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=16;
        }
        gpu.CaptureCnt=(1u<<31)|(3u<<20)|(1u<<16);
        const auto draw=[&] {
            gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
            for(u32 y=0;y<192;++y)
            {
                gpu.VCount=y;gpu.ScreenSwap=y<96;
                const u32 count=MemberCount(kind);
                for(u32 member=0;member<count;++member)
                {
                    const auto layout=OBJSourceLayout::Decode(oam[member*4],oam[member*4+1],oam[member*4+2],gpu.GPU2D_A.DispCnt);
                    for(u32 sy=0;sy<layout.Height;++sy)for(u32 sx=0;sx<layout.Width;++sx)
                    {
                        const u32 address=OBJSourceAddress(layout.Format,layout.Base,layout.Stride,sx,sy);
                        // xBRZ deliberately keeps straight pixel-art edges hard.
                        // Diagonal cutouts exercise fractional xBRZ coverage; retain
                        // the established stripe fixture for the neural mask tests.
                        const bool hole=fractional&&(maskAlgorithm==RendererSettings::AffineAlphaReconstruction::XBRZ?
                            (sx%8+sy%8>=10):sx%8==7);
                        const u8 pixel=hole?0:u8(member?2:1);
                        gpu.WriteVRAM_AOBJ<u8>(address,pixel);gpu.WriteVRAM_BOBJ<u8>(address,pixel);
                    }
                }
                for(u32 e=0;e<2;++e)
                {
                    auto* palette=reinterpret_cast<u16*>(gpu.Palette+(e?0x600:0x200));
                    palette[1]=0x1F;palette[2]=0x7C00;
                    auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
                    engine.BlendCnt=y&1?16|(32<<8)|(1<<6):0;engine.EVA=engine.EVB=8;
                }
                renderer.DrawSprites(y);
                // A hidden member's palette is display-time state; its source
                // bytes remain the sprite-prefetch snapshot, including joined taps.
                for(u32 e=0;e<2;++e)reinterpret_cast<u16*>(gpu.Palette+(e?0x600:0x200))[2]=(y&1)?0x3E0:0x7C00;
                gpu.WriteVRAM_AOBJ<u8>(192,0);gpu.WriteVRAM_BOBJ<u8>(192,0);
                renderer.DrawScanline(y);
            }
            gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.SwapBuffers();
        };
        draw();
        renderer.SyncVRAMCapture(1,0,3,true,false);
        void *top,*bottom;if(!renderer.GetFramebuffers(&top,&bottom))return false;
        std::vector<u32> frame(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
        frame.insert(frame.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
        std::vector<u8> memory;
        for(u32 bank:{0u,1u,3u})memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+128*1024);
        if(!enhanced){baseline=frame;guest=memory;continue;}
        if(!Check(frame==baseline,"joining changes native framebuffers")||!Check(memory==guest,"joining changes guest VRAM"))return false;
        if (fractional) {
            // The preceding ordinary sprite capture exercises the exact
            // guest timing. Coverage is an affine presentation option. Use
            // equivalent identity matrices for untransformed test objects.
            for (unsigned e=0;e<2;++e) {
                auto* table=oam+e*512;
                for (u32 member=0;member<MemberCount(kind);++member)
                    if (!(table[4*member]&0x100)) table[4*member]|=0x100;
                table[3]=table[15]=256;
                table[7]=table[11]=0;
            }
            gpu.CaptureCnt=0;
            draw();
        }
        int w,h;if(!renderer.GetPresentationFramebuffers(&top,&bottom,w,h)||w!=s32(256*scale))return false;
        if(fractional){
            std::vector<u32> presentation(static_cast<u32*>(top),static_cast<u32*>(top)+w*h);
            presentation.insert(presentation.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+w*h);
            if(variant==1)binary=std::move(presentation);
            else {u32 changed[2]{},late[2]{};
                for(u32 p=0;p<presentation.size();++p){
                    const bool differs=presentation[p]!=binary[p];changed[p/(w*h)]+=differs;
                    const u32 y=(p%(w*h))/w;
                    if(y>=96*scale&&y<128*scale)late[p/(w*h)]+=differs;
                }
                if(!Check(changed[0]&&changed[1],"fractional mode must actually change enhanced pixels on each screen")){
                    std::fprintf(stderr,"scale=%u kind=%u changed=%u/%u\n",scale,kind,changed[0],changed[1]);return false;
                }
                if((kind==14||kind==15)&&!Check(late[0]&&late[1],"full-square reconstruction must survive late palette-changing rows on each screen"))return false;
                std::printf("Fractional OBJ native %ux kind=%u: screen0=%u screen1=%u changed, exact native/guest\n",scale,kind,changed[0],changed[1]);
            }
        }
        std::vector<u32> captured;int cw,ch;
        if(!renderer.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,cw,ch,captured,nullptr,nullptr)||cw!=w)return false;
        const u32 centerX=kind==14||kind==15?68:kind==0||kind==4||kind==5||kind==6||kind==7||kind==11||kind==12?12:kind==1||kind==9?24:4;
        const u32 centerY=kind==13?12:kind==1||kind==9?8:4;
        for(u32 y:{centerY,centerY+1})for(u32 sy=0;sy<scale;++sy)for(u32 sx=0;sx<scale;++sx)
        {
            const u32 p=(y*scale+sy)*w+centerX*scale+sx;
            // Blue on even rows; display-time green with 8/16 OBJ blending
            // against black on odd rows. This also observes the hidden
            // neighbor's palette after prefetch, not just native parity.
            const u32 color=(y&1)?31u<<8:62u<<16;
            if(neural)
            {
                // Neural RGB is a different source product. Native/guest
                // equality above stays exact; source colors have a separate
                // production GL oracle. Check both engines and re-capture here.
                const u32 c=static_cast<u32*>(top)[p];
                if(!Check(c==static_cast<u32*>(bottom)[p]&&((captured[p]>>2)&0x003F3F3F)==color,
                    "LCDs disagree or presentation filtering leaked into the captured material"))return false;
                continue;
            }
            if(!Check(static_cast<u32*>(top)[p]==BGRA(color)&&static_cast<u32*>(bottom)[p]==BGRA(color)&&
                ((captured[p]>>2)&0x003F3F3F)==color,"joined palette timing or enhanced capture/blending differs"))return false;
        }
    }
    if(neural||contour)std::printf("Reconstructed OBJ native/guest scale=%u kind=%u neural=%d contour=%d: exact both-engine framebuffer/VRAM parity\n",scale,kind,neural,contour);
    else std::printf("Connected OBJ native/guest scale=%u kind=%u: exact both-engine framebuffer/VRAM parity\n",scale,kind);
    return true;
}

bool TestNested(const Vulkan::Context& context,u32 scale,bool flip,bool affine)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=16;
    gpu.MapVRAM_AB(0,0x82);auto* oam=reinterpret_cast<u16*>(gpu.OAM);SetPair(oam,10,false);
    for(u32 i=0;i<3;++i)
    {
        const u32 size=8u<<i;
        if(affine){oam[i*4]=(32-size)|0x300;oam[i*4+1]=(32-size)|(i<<14)|(31<<9);}
        else if(flip)oam[i*4+1]|=0x1000;
        oam[i*4+2]|=i<<12;
        gpu.WritePalette<u16>(0x200+(i*16+1)*2,i==0?31:i==1?0x3E0:0x7C00);
        const auto s=OBJSourceLayout::Decode(oam[i*4],oam[i*4+1],oam[i*4+2],engine.DispCnt);
        for(u32 y=0;y<s.Height;++y)for(u32 x=0;x<s.Width;x+=2)
            gpu.WriteVRAM_AOBJ<u8>(OBJSourceAddress(s.Format,s.Base,s.Stride,x,y),i<2&&(x+y)%7==0?0:0x11);
    }
    oam[31*16+3]=oam[31*16+15]=128;oam[31*16+7]=oam[31*16+11]=0;
    ConnectedOBJSourcePlan plan;plan.Update(oam,engine.DispCnt,true,true);
    if(!Check(plan.GetNested().size()==1&&plan.GetNested()[0].Members.size()==3,"three-piece nested plan"))return false;
    const auto layout=plan.GetNested()[0].Layout;
    VRAMUploadSnapshot memory;NonStupidBitField<1024> all(0,512);memory.Observe(gpu.VRAM_A,256*1024,all);
    OBJAssemblyArtworkSnapshot artwork;
    if(!artwork.Decode(layout,memory,reinterpret_cast<u16*>(gpu.Palette+0x200),1,nullptr,1))return false;
#ifdef OGLRENDERER_ENABLED
    std::vector<u32> composedGL;
    if(!AssembleGL(layout,gpu.VRAM_A,reinterpret_cast<u16*>(gpu.Palette+0x200),composedGL)||
        !Check(composedGL==artwork.GetPixels(),"native ordered assembly differs from production GL shader"))return false;
#endif
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init(VulkanScanoutProgram::Spline36))return false;
    auto& frame=batch.Frame();frame.FilterOBJ=1;frame.End=64;
    // Store the ordered assembly as an indexed texture. The three members
    // have disjoint primary colours, so this conversion is lossless.
    for(u32 y=0;y<layout.Height;++y)for(u32 x=0;x<layout.Width;++x){
        const u32 c=artwork.GetPixels()[y*layout.Width+x];
        frame.MainOBJ[OBJSourceAddress(1,0,1024,x,y)]=!(c>>24)?0:c&63?1:c&0x3f00?17:33;
    }
    std::vector<u32> expected(256*192*scale*scale,0x000A0602),positions;
    std::vector<std::array<float,2>> coordinates;
    for(u32 y=0;y<frame.End;++y)
    {
        StageRow(batch,gpu,y);
        auto& e=frame.Rows[y].Engines[0];
        ScanoutOBJPrefetch row;row.Latch(engine,oam,y);
        if(!row.Count)continue;
        const auto& group=plan.GetNested().front();
        const auto root=std::find(row.Indices.begin(),row.Indices.begin()+row.Count,group.Root);
        if(!Check(root!=row.Indices.begin()+row.Count,"missing nested assembly root"))return false;
        auto& r=frame.Objects[e.OBJBase];e.OBJCount=1;
        r=InlineObject(row.Objects[root-row.Indices.begin()]);
        r.Format=1;r.PaletteBase=r.Base=0;r.Stride=1024;
        for(u32 sy=0;sy<scale;++sy)for(u32 x=0;x<256*scale;++x)
        {
            const s32 den=512*scale,nx=(r.X+r.DX*(s32(x/scale)-r.Left))*s32(2*scale)+r.DX*s32(2*(x%scale)+1)+r.StepYX*s32(2*sy+1),
                ny=(r.Y+r.DY*(s32(x/scale)-r.Left))*s32(2*scale)+r.DY*s32(2*(x%scale)+1)+r.StepYY*s32(2*sy+1);
            if(s32(x/scale)<r.Left||s32(x/scale)>=r.Right||nx<0||ny<0||nx>=s32((r.Size&65535))*den||ny>=s32((r.Size>>16))*den)continue;
            const u32 c=artwork.GetPixels()[(ny/den)*layout.Width+nx/den];if(!(c>>24))continue;
            const u32 index=(y*scale+sy)*256*scale+x;expected[index]=c;positions.push_back(index);
            coordinates.push_back({float(nx)/den,float(ny)/den});
        }
    }
    std::vector<u32> output,recaptured;
    if(!batch.Draw()||!batch.LCD(0,output)||!batch.Capture(frame.End,recaptured))return false;
    for(u32 p=0;p<64*scale*256*scale;++p)if(expected[p]==0x000A0602&&!Check(output[p]==BGRA(expected[p]),"nested source extends native union ownership"))return false;
#ifdef OGLRENDERER_ENABLED
    std::vector<u32> gl;if(!SampleGL(artwork.GetPixels(),layout.Width,layout.Height,coordinates,gl))return false;
    for(u32 i=0;i<positions.size();++i)for(u32 s:{0u,8u,16u})
    {
        const u32 c=output[positions[i]],rgb=((c>>18)&63)|(((c>>10)&63)<<8)|(((c>>2)&63)<<16);
        if(!Check(std::abs(s32((rgb>>s)&63)-s32((gl[i]>>s)&63))<=1,"nested kernel exceeds one RGB6 step against GL"))return false;
    }
#endif
    for(u32 p=0;p<recaptured.size();++p)
        if(!Check(BGRA(recaptured[p])==output[p],"nested re-capture changes composed scene"))return false;
    std::printf("Nested source scale=%u flip=%d affine=%d: ordered composition, ownership and re-capture passed\n",scale,flip,affine);
    return true;
}
}

int RunVulkanOBJFractionalNativeTests()
{
    for(u32 scale:{2u,4u})for(u32 kind:{4u,10u})
        if(!TestNative(scale,kind,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,true))return 1;
    return 0;
}

int RunVulkanOBJNeuralMaskNativeTests()
{
    for(u32 scale:{2u,4u})for(u32 kind:{4u,9u,10u})if(!TestNative(scale,kind,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true))return 1;
    return 0;
}

int RunVulkanXBRZOBJNativeTests()
{
    for(u32 scale:{2u,4u})for(u32 kind:{4u,9u,10u})if(!TestNative(scale,kind,true,true,RendererSettings::GLScaleAlgorithm::XBRZ,true))return 1;
    return 0;
}


int RunVulkanOBJModelNativeTests()
{
    for(auto model:{RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN})
        for(u32 scale:{2u,4u})for(u32 kind:{4u,9u,10u})if(!TestNative(scale,kind,true,true,model))return 1;
    return 0;
}

int RunVulkanSplineOBJNativeTests()
{
    // Source/assembly shape matrices live in the cache tests. Keep runtime
    // ownership/capture qualification bounded to one joined fixture per scale.
    for(u32 scale:{2u,4u})if(!TestNative(scale,4,true,true,RendererSettings::GLScaleAlgorithm::Spline36))return 1;
    return 0;
}


int RunVulkanOBJReconstructionNativeTests()
{
    for(u32 scale:{2u,4u})for(u32 kind:{4u,9u,10u})
        for(u32 mode=1;mode<4;++mode)if(!TestNative(scale,kind,mode&1,mode&2))return 1;
    return 0;
}

int RunVulkanNestedOBJTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-nested-obj-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})
    {
        if(!TestNested(context,scale,false,false)||!TestNested(context,scale,true,false)||!TestNested(context,scale,false,true)||!TestNative(scale,10))return 1;
    }
    return 0;
}

int RunVulkanConnectedOBJTests(bool native, bool assemblies)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-connected-obj-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(u32 kind=assemblies?4:0;kind<(assemblies?10u:4u);++kind)
    {
        if(native){if(!TestNative(scale,kind))return 1;}
        else for(bool eightBit:{false,true})if(!TestSource(context,scale,kind,eightBit))return 1;
    }
    return 0;
}

int RunVulkanLargeConnectedOBJTests(bool native)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-large-connected-obj";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(u32 kind:{11u,12u,13u}){
        if(native){if(!TestNative(scale,kind))return 1;}
        else for(bool eightBit:{false,true})if(!TestSource(context,scale,kind,eightBit))return 1;
    }
    return 0;
}

int RunVulkanLargeSquareOBJTests(bool native){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-large-square-obj";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u}){
        if(native){if(!TestNative(scale,14,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,true))return 1;}
        else for(bool eightBit:{false,true})if(!TestSource(context,scale,14,eightBit))return 1;
    }
    return 0;
}

int RunVulkanLargeNeuralOBJNativeTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-large-neural-obj-native";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(u32 kind:{11u,12u,13u})if(!TestNative(scale,kind,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,true))return 1;
    return 0;
}

// Source-quality cost, not game FPS or a matched-output optimization. Includes
// OAM planning/cache lookup, source upload, scene recording and GPU completion;
// both modes keep output on the GPU and use the same completion boundary.
int BenchmarkVulkanConnectedOBJ(int mode)
{
    Vulkan::Context context;if(!context.Init())return 77;
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=16;
    gpu.MapVRAM_AB(0,0x82);
    auto* oam=reinterpret_cast<u16*>(gpu.OAM);
    for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    const u32 groups=mode==1?8:mode==2?16:32,members=mode==1?4:2;
    for(u32 pair=0;pair<groups;++pair)for(u32 member=0;member<members;++member)
    {
        const u32 i=pair*(members+1)+member;
        const u32 x=(pair%4)*64+(mode==2?(member?0:12):member*(mode==1?8:16));
        const u32 y=(pair/4)*(mode==2?48:24)+(mode==2&&!member?12:0),tile=pair*8+member*2;
        oam[i*4]=0x2000|y|(mode==0?0x300:0);
        oam[i*4+1]=x|(mode==0?31<<9:mode==2&&member?0x8000:0);oam[i*4+2]=tile;
        const auto s=OBJSourceLayout::Decode(oam[i*4],oam[i*4+1],oam[i*4+2],engine.DispCnt);
        for(u32 sy=0;sy<s.Height;++sy)for(u32 sx=0;sx<s.Width;++sx)
            gpu.WriteVRAM_AOBJ<u8>(OBJSourceAddress(s.Format,s.Base,s.Stride,sx,sy),u8(1+(pair+sx+sy+member*53)%255));
    }
    oam[31*16+3]=oam[31*16+15]=128;oam[31*16+7]=oam[31*16+11]=0;
    for(u32 p=0;p<256;++p)gpu.WritePalette<u16>(0x200+p*2,u16(p*719));
    // Use identity affine matrices for the unrotated groups so both
    // configurations exercise the scanout artwork cache.
    if(mode!=0){
        for(u32 i=0;i<128;++i)if(oam[i*4]!=0x200){
            oam[i*4]|=0x100;oam[i*4+1]|=31<<9;
        }
        oam[31*16+3]=oam[31*16+15]=256;
    }
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    engine.ForcedBlank=false;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    for(u32 scale:{2u,4u})
    {
        const auto block=[&](bool connected,u32 frames,double& ms)
        {
            RendererSettings settings{};
            settings.ScaleFactor=scale;
            settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
            settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
            settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
            auto& policy=settings.WholeScene2D;
            policy.HybridStrictAffineHighRes=policy.HybridStrictAffineSourceEnhancement=true;
            policy.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
            policy.HybridStrictAffineConnectedSources=policy.HybridStrictAffineOpaqueAssemblies=connected;
            renderer.SetRenderSettings(settings);
            std::vector<Vulkan::WindowPixels> output;
            const auto start=std::chrono::steady_clock::now();
            for(u32 frame=0;frame<frames;++frame)
            {
                for(u32 y=0;y<192;++y){
                    gpu.VCount=y;renderer.DrawSprites(y);renderer.DrawScanline(y);
                }
                renderer.VBlank();renderer.SwapBuffers();
                if(!renderer.GetWindowPixels(output)||vkDeviceWaitIdle(renderer.GetContext().GetDevice())!=VK_SUCCESS)return false;
            }
            ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/frames;
            u32 joined=0;
            const auto& input=VulkanScanoutProbe::Inputs(renderer);
            for(const auto& row:input.Rows){
                const auto& e=row.Engines[0];
                for(u32 i=0;i<e.OBJCount;++i){
                    const auto& obj=input.Objects[e.OBJBase+i];
                    joined+=mode==2 ? (obj.Flags&VulkanScanoutLayout::NestedArtworkRoot)!=0 : obj.ArtworkRegion!=0;
                }
            }
            return Check(connected?joined!=0:joined==0,"benchmark actually exercises the selected source mode");
        };
        for(u32 round=0;round<4;++round)
        {
            double times[2];
            for(u32 i=0;i<2;++i)
            {
                const bool connected=(i^(round&1))!=0;double ignored;
                if(!block(connected,20,ignored)||!block(connected,120,times[connected]))return 1;
            }
            std::printf("CONNECTED_OBJ_BENCH {\"scale\":%u,\"round\":%u,\"frames\":120,\"mode\":%d,\"groups\":%u,\"members\":%u,\"separateMS\":%.6f,\"joinedMS\":%.6f}\n",
                scale,round,mode,groups,members,times[0],times[1]);
        }
    }
    return 0;
}

int RunVulkanWideConnectedOBJTests(bool native){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-wide-connected-obj";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    if(native){
        for(u32 scale:{2u,4u})if(!TestNative(scale,15,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,true))return 1;
        return 0;
    }
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(bool eightBit:{false,true})if(!TestSource(context,scale,15,eightBit))return 1;
    return 0;
}
int RunVulkanXBRZOBJMaskNativeTests(bool large,bool fractional){
    for(u32 scale:{2u,4u})for(u32 kind:{4u,9u,10u,14u})if((kind==14)==large)
        if(!TestNative(scale,kind,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,fractional,RendererSettings::AffineAlphaReconstruction::XBRZ))return 1;
    return 0;
}

int RunVulkanSplineOBJMaskNativeTests(){
    for(u32 scale:{2u,4u})if(!TestNative(scale,4,true,true,
        RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,true,RendererSettings::AffineAlphaReconstruction::Spline36))return 1;
    return 0;
}

int RunVulkanSimpleOBJMaskNativeTests(){
    for(auto alpha:{RendererSettings::AffineAlphaReconstruction::NativeMask,RendererSettings::AffineAlphaReconstruction::Bilinear})
        for(u32 scale:{2u,4u})if(!TestNative(scale,4,true,true,
            RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,alpha!=RendererSettings::AffineAlphaReconstruction::NativeMask,alpha))return 1;
    return 0;
}

int RunVulkanSharedArtworkSettingsTests(bool cachedRGB,bool background,bool premultipliedRGB,u32 scale,bool mixed,bool companion=false,bool nnediRGB=false,bool bgBlendOrdinary=false,bool highRes=false,bool affineBGMask=false){
    using Alpha=RendererSettings::AffineAlphaReconstruction;
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));auto& renderer=gpu.GetRenderer();
    gpu.MapVRAM_AB(0,background?0x81:0x82);gpu.MapVRAM_AB(1,0x80);gpu.MapVRAM_CD(background?2:3,0x84);
    if(background&&mixed){gpu.MapVRAM_E(4,0x82);gpu.MapVRAM_CD(3,0x84);}
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    for(u32 e=0;e<2;++e){
        auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
        engine.Enabled=true;engine.OBJEnable=!background;engine.DispCnt=(1u<<16)|(background?2u:0x1000u);engine.LayerEnable=background?5u:16u;engine.BGCnt[2]=companion ? 6 : 4;engine.BGCnt[0]=companion ? 0x290 : 0x291;
        auto* oam=reinterpret_cast<u16*>(gpu.OAM)+e*512;
        for(u32 i=0;i<128;++i)oam[i*4]=0x200;
        oam[0]=16u|0x2100u;oam[1]=20u|0x4000u;oam[2]=0;
        oam[3]=192;oam[7]=37;oam[11]=u16(-21);oam[15]=160;
        if(mixed){
            engine.OBJEnable=true;engine.DispCnt|=0x1000u;engine.LayerEnable|=16u;
            if(background)oam[0]=0x200;
            oam[4]=18u|0x2000u;oam[5]=22u|0x4000u;oam[6]=8;
            oam[8]=20u|0x2000u;oam[9]=28u|0x5000u;oam[10]=16u|0x400u;
            if(affineBGMask)oam[4]|=0x100u;
            auto* objPalette=reinterpret_cast<u16*>(gpu.Palette+(e?0x600:0x200));
            for(u32 i=1;i<256;++i)objPalette[i]=u16(((i*7+e*11)%32)|(((i*13+e*5)%32)<<5)|(((i*19+e*3)%32)<<10));
            for(u32 sprite:{1u,2u}){
                const auto layout=OBJSourceLayout::Decode(oam[sprite*4],oam[sprite*4+1],oam[sprite*4+2],engine.DispCnt);
                for(u32 y=0;y<layout.Height;++y)for(u32 x=0;x<layout.Width;++x){
                    const u8 value=(x+y*3+sprite)%7<2?0u:1+(x*11+y*5+sprite*31)%254;
                    const u32 address=OBJSourceAddress(layout.Format,layout.Base,layout.Stride,x,y);
                    if(e)gpu.WriteVRAM_BOBJ<u8>(address,value);else gpu.WriteVRAM_AOBJ<u8>(address,value);
                }
            }
        }
        auto* palette=reinterpret_cast<u16*>(gpu.Palette+(background?(e?0x400:0):(e?0x600:0x200)));
        const u32 bias=(mixed&&!background)||companion?e:0;
        for(u32 i=1;i<256;++i)palette[i]=u16(((i*7+bias*11)%32)|(((i*13+bias*5)%32)<<5)|(((i*19+bias*3)%32)<<10));
        if(background){
            // A real ordinary tile underlay keeps the fixture out of the
            // constant-backdrop precomposition, where alpha choices can be inert.
            for(u32 i=0;i<2048;++i){if(e)gpu.WriteVRAM_BBG<u8>(0x1000+i,0);else gpu.WriteVRAM_ABG<u8>(0x1000+i,0);}
            for(u32 i=0;i<64;++i){const u8 value=companion?((i+i/8)%5<2?0u:1u+(i*17)%254):211;
                if(e)gpu.WriteVRAM_BBG<u8>(0x10000+i,value);else gpu.WriteVRAM_ABG<u8>(0x10000+i,value);}
            for(u32 i=0;i<256;++i){if(e)gpu.WriteVRAM_BBG<u8>(i,i%64);else gpu.WriteVRAM_ABG<u8>(i,i%64);}
            for(u32 i=0;i<64*64;++i){const u8 value=(i+i/8)%5<3?1+(i*7)%254:0;
                if(e)gpu.WriteVRAM_BBG<u8>(0x4000+i,value);else gpu.WriteVRAM_ABG<u8>(0x4000+i,value);}
            continue;
        }
        const auto source=OBJSourceLayout::Decode(oam[0],oam[1],oam[2],engine.DispCnt);
        for(u32 y=0;y<source.Height;++y)for(u32 x=0;x<source.Width;++x){
            const u8 value=(x+y)%5<3?1+(x*3+y*7)%254:0;
            const u32 address=OBJSourceAddress(source.Format,source.Base,source.Stride,x,y);
            if(e)gpu.WriteVRAM_BOBJ<u8>(address,value);else gpu.WriteVRAM_AOBJ<u8>(address,value);
        }
    }
    std::vector<u32> native,base,geometry,bilinear,blendNative,blendDisplay;std::vector<u8> guest,blendGuest;
    if(highRes)for(auto* engine:{&gpu.GPU2D_A,&gpu.GPU2D_B}){
        engine->BGCnt[2]|=0x2000u;
        engine->BGCnt[0]|=0x40u; // Joker leaves text mosaic enabled at one texel.
    }
    // Repeat the boundary toggle after scrolling the wrapped source by half
    // a texel. Each phase gets its own native and guest-memory reference.
    std::vector<u32> previousPhase;
    for(u32 phase=0;phase<(highRes&&scale==5?2u:1u);++phase)
    for(u32 variant=0;variant<(highRes?7u:bgBlendOrdinary?10u:companion?10u:nnediRGB?7u:mixed?17u:premultipliedRGB?9u:7u);++variant){
        // The affine-mask extension exercises geometry and ordered smoothing.
        // The existing ordinary-only fixture owns the blend-target/priority
        // negatives; its 18-line ordinary bound is not this affine footprint.
        if(affineBGMask&&variant>=3&&variant<=6)continue;
        RendererSettings settings{};settings.ScaleFactor=scale;
        settings.VulkanHighResolutionCapture=true;
        settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
        settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        settings.VulkanFinalUpscaleAlgorithm=(premultipliedRGB||nnediRGB)?RendererSettings::GLScaleAlgorithm::NNEDI3:cachedRGB?RendererSettings::GLScaleAlgorithm::CuNNy4x32:RendererSettings::GLScaleAlgorithm::Spline36;
        if(companion&&scale==4)settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::XBRZ;
        settings.WholeScene2D.HybridStrictAffineTopTextBG=background;
        settings.WholeScene2D.HybridStrictAffineConnectedSources=true;
        settings.WholeScene2D.HybridStrictAffineOpaqueAssemblies=true;
        settings.WholeScene2D.HybridStrictAffineHighRes=variant!=0&&variant!=6&&variant!=7&&variant!=9&&variant!=13&&variant!=15;
        settings.WholeScene2D.HybridStrictAffineSourceEnhancement=(variant>=2&&variant<=4)||variant==8||variant>=10;
        settings.WholeScene2D.HybridStrictAffineMaskedOBJMLAA=variant==11;
        settings.WholeScene2D.HybridAffineAlpha=premultipliedRGB?Alpha::NNEDI3:variant==2?Alpha::NativeMask:Alpha::Bilinear;
        settings.WholeScene2D.HybridNNEDI3PremultipliedRGB=premultipliedRGB&&(variant==1||variant==3||variant==5||variant==8);
        settings.WholeScene2D.HybridAffineSampling=!premultipliedRGB&&variant==4?RendererSettings::AffineSampling::Supersample2x:RendererSettings::AffineSampling::OutputGrid;
        if(companion){
            settings.WholeScene2D.HybridStrictAffineHighRes=true;
            settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
            settings.WholeScene2D.HybridStrictAffineTopTextBG=(variant>=1&&variant<=3)||variant>=7;
            settings.WholeScene2D.HybridAffineAlpha=variant==2?Alpha::NativeMask:Alpha::Bilinear;
            settings.WholeScene2D.HybridStrictAffineMaskedOBJMLAA=variant==8;
            settings.WholeScene2D.HybridAffineSampling=RendererSettings::AffineSampling::OutputGrid;
        }
        if(bgBlendOrdinary){
            settings.WholeScene2D.HybridStrictAffineHighRes=variant==1||variant==4||variant==6||variant>=7;
            settings.WholeScene2D.HybridStrictAffineMaskedOBJMLAA=variant==8;
            settings.WholeScene2D.HybridStrictAffineSourceEnhancement=true;
            settings.WholeScene2D.HybridStrictAffineTopTextBG=true;
            if(affineBGMask)settings.WholeScene2D.HybridAffineAlpha=Alpha::NNEDI3;
        }
        if(highRes){
            settings.VulkanSceneMode=variant==0||variant==6?RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale:
                RendererSettings::WholeScene2DScaleMode::HighResCompositor;
            settings.VulkanFinalUpscaleAlgorithm=variant==4?RendererSettings::GLScaleAlgorithm::CuNNy4x32:
                variant==5?RendererSettings::GLScaleAlgorithm::NNEDI3:RendererSettings::GLScaleAlgorithm::Spline36;
            settings.WholeScene2D.NoWrapFilterTaps=variant!=2;
        }
        renderer.SetRenderSettings(settings);
        for(u32 e=0;e<2;++e){auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
            engine.BlendCnt=premultipliedRGB&&variant>=7?u16(0x40|0x10|(0x20<<8)):0;engine.EVA=engine.EVB=8;
            if(mixed&&variant>=13){engine.BlendCnt=u16(((variant<15?2u:3u)<<6)|16u);engine.EVY=7;}}
        if(companion&&variant>=7)for(u32 e=0;e<2;++e){auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
            engine.BlendCnt=0x40u|4u|(1u<<8u);engine.EVA=7;engine.EVB=9;}
        if(bgBlendOrdinary)for(u32 e=0;e<2;++e){auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
            engine.BlendCnt=0x40u|4u|(1u<<8u)|(variant==3||variant==4?16u:0u);engine.EVA=7;engine.EVB=9;
            engine.BGCnt[2]=(engine.BGCnt[2]&~3u)|(variant==5||variant==6?0u:2u);}
        gpu.CaptureCnt=(1u<<31)|(3u<<20)|(1u<<16);
        // Test guest writes during capture, then exercise LCD reconstruction
        // without the capture writer reserving part of the physical screen.
        const auto drawFrame = [&] {
            gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
            for(u32 y=0;y<192;++y){gpu.VCount=y;gpu.ScreenSwap=companion&&variant==5 ? y<96 : true;
                if(mixed&&!bgBlendOrdinary&&variant>=7)for(u32 e=0;e<2;++e){auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
                    auto* oam=reinterpret_cast<u16*>(gpu.OAM)+e*512;
                    for(u32 sprite:{1u,2u})oam[sprite*4]=u16((oam[sprite*4]&~0x1000u)|(variant<9&&y==24?0x1000u:0u));
                    engine.OBJMosaicLine=y;}
                if(background)for(u32 e=0;e<2;++e){auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
                    if(highRes)engine.BGMosaicLine=y;
                    engine.BGXRefInternal[0]=93+s32(phase)*128+s32(y)*37;engine.BGYRefInternal[0]=117+s32(y)*160;
                    engine.BGRotA[0]=192;engine.BGRotB[0]=37;engine.BGRotC[0]=-21;engine.BGRotD[0]=160;}
                renderer.DrawSprites(y);
                if(mixed&&!bgBlendOrdinary&&(variant==9||variant==10)&&y==24)for(u32 e=0;e<2;++e)(e?gpu.GPU2D_B:gpu.GPU2D_A).DispCnt^=0x10;
                renderer.DrawScanline(y);
                if(mixed&&!bgBlendOrdinary&&(variant==9||variant==10)&&y==24)for(u32 e=0;e<2;++e)(e?gpu.GPU2D_B:gpu.GPU2D_A).DispCnt^=0x10;}
            gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.SwapBuffers();
        };
        drawFrame();
        renderer.SyncVRAMCapture(1,0,3,true,false);
        gpu.CaptureCnt=0;
        const auto& scanout=static_cast<VulkanScanoutRenderer&>(renderer);
        const auto smoothingBefore=scanout.GetMaskedEdgeSmoothingCount();
        const auto spriteBefore=scanout.GetOrdinarySpriteReconstructionCount();
        drawFrame();
        const auto spriteBuilds=scanout.GetOrdinarySpriteReconstructionCount()-spriteBefore;
        void *top,*bottom;if(!renderer.GetFramebuffers(&top,&bottom))return 1;
        std::vector<u32> frame(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
        frame.insert(frame.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
        if(companion&&variant==5)for(u32 y=96;y<192;++y)
            std::swap_ranges(frame.begin()+y*256,frame.begin()+(y+1)*256,frame.begin()+(192+y)*256);
        std::vector<u8> memory;
        if(bgBlendOrdinary||highRes)for(u32 bank=0;bank<9;++bank){const u32 kb=bank<4?128:bank==4?64:bank<7?16:bank==7?32:16;
            memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+kb*1024);}
        else{
            for(u32 bank:{0u,1u,background?2u:3u})memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+128*1024);
            if(background&&mixed)for(u32 bank:{3u,4u})memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+(bank==4u?64:128)*1024);
        }
        if(!variant||(bgBlendOrdinary&&(variant==3||variant==5||variant==7))){native=frame;guest=memory;}
        else if((variant<7||bgBlendOrdinary)&&!Check(frame==native&&memory==guest,"shared source settings change native framebuffers or guest VRAM"))return 1;
        if(companion&&variant>=8&&!Check(frame==blendNative&&memory==blendGuest,"background smoothing changes native framebuffers or guest VRAM"))return 1;
        if((variant==11||variant==12)&&!Check(frame==native&&memory==guest,"final semantic smoothing changes native framebuffers or guest VRAM"))return 1;
        if(variant==7||variant==9){blendNative=frame;blendGuest=memory;}
        if((variant==8||variant==10)&&!Check(frame==blendNative&&memory==blendGuest,"shared material/prefetch fallback changes native framebuffers or guest VRAM"))return 1;
        if(variant==13||variant==15){blendNative=frame;blendGuest=memory;}
        if((variant==14||variant==16)&&!Check(frame==blendNative&&memory==blendGuest,"ordinary sprite effects change native framebuffers or guest VRAM"))return 1;
        int w,h;
        if(!renderer.GetPresentationFramebuffers(&top,&bottom,w,h)||
            w!=s32(WideMelon::Width()*scale)||h!=s32(WideMelon::Height()*scale))return 1;
        std::vector<u32> display(static_cast<u32*>(top),static_cast<u32*>(top)+w*h);
        display.insert(display.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+w*h);
        const auto smoothingRuns=static_cast<VulkanScanoutRenderer&>(renderer).GetMaskedEdgeSmoothingCount()-smoothingBefore;
        if(companion&&variant==5)for(u32 y=96*scale;y<192*scale;++y)
            std::swap_ranges(display.begin()+y*w,display.begin()+(y+1)*w,display.begin()+w*h+y*w);
        const auto changes=[](const auto& a,const auto& b){u32 count=0;for(u32 i=0;i<a.size();++i)count+=a[i]!=b[i];return count;};
        if(highRes){
            auto& vk=static_cast<VulkanScanoutRenderer&>(renderer);const bool active=variant!=0&&variant!=6;
            if(!Check(vk.GetHybridEndpointScreens()==0&&spriteBuilds==0&&vk.GetOrdinaryLayerReconstructionCount()==0&&
                ((vk.GetFinalFilterScreens()>0)!=active),
                "High-resolution mode must use source composition rather than completed-screen reconstruction"))return 1;
            if(variant==0)base=display;
            if(variant==1){
                geometry=display;
                if(!Check(display!=base,"High-resolution source composition has no visible consumer"))return 1;
                if(scale==5){
                    if(phase&&!Check(display!=previousPhase,"wrapped source failed to scroll"))return 1;
                    previousPhase=display;
                }
            }
            if(variant==2&&!Check(display!=geometry,"shared source wrap-tap preference has no visible consumer"))return 1;
            if(variant==3&&!Check(display==geometry,"wrap-tap A/B/A or inactive Hybrid options alter High-resolution output"))return 1;
            if(variant==4){bilinear=display;if(!Check(display!=geometry,"non-Spline36 mode must use GL's nearest source policy"))return 1;}
            if(variant==5&&!Check(display==bilinear,"non-Spline36 model choices must retain the same nearest High-resolution sources"))return 1;
            if(variant==6&&!Check(display==base,"returning from High-resolution mode must restore Postprocessing exactly"))return 1;
            std::printf("High-resolution %ux variant=%u: actual source filter/wrap, exact native/all guest VRAM and A/B/A\n",scale,variant);
            continue;
        }
        if(bgBlendOrdinary){
            if(variant==1)geometry=display;
            if(variant==0||variant==3||variant==5||variant==7)base=display;
            if(variant==1&&!Check(scanout.GetOrdinarySpriteReconstructionCount()>0&&changes(display,base)>0,
                "ordinary non-blend sprites must retain reconstruction beside the admitted background alpha equation"))return 1;
            if(variant==2&&!Check(display==base&&spriteBuilds==0,
                "ordinary/background alpha A/B/A must restore exact presentation"))return 1;
            if(variant==4||variant==6){
                if(!Check(display!=base && display!=geometry && scanout.GetBackgroundReconstructionCount()>0,
                    "the BG and the modified OBJ equation must both be visible"))return 1;
                // Priority changes affect the entire BG stack, including the
                // text behind the sprite. Only the blend flag is local.
                if(variant==4)for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<h;++y){
                    const auto first=screen*w*h+y*w;
                    if(!Check(std::equal(display.begin()+first+48*scale,display.begin()+first+w,geometry.begin()+first+48*scale),
                        "changing OBJ priority or blend participation disturbed the distant BG"))return 1;
                }
            }
            // Smoothing is counted per completed frame, independent of how
            // many engines supplied masks or reused an ordinary plane.
            if(variant==8&&!Check(smoothingRuns==1&&display!=base,
                "combined ordinary/BG edges must execute both ordered passes on the real scene"))return 1;
            if(variant==9&&!Check(smoothingRuns==0&&display==base,
                "combined smoothing A/B/A must restore exact native/guest and presentation state"))return 1;
            std::printf("Background alpha/ordinary %ux variant=%u: actual resolved OAM, exact native/guest, source model and A/B/A\n",scale,variant);
            continue;
        }
        if(companion){
            if(variant==0)base=display;
            if(variant==1){geometry=display;if(!Check(changes(base,display)>0,"companion text has no screen-model consumer with affine artwork off"))return 1;}
            if(variant==2&&!Check(changes(geometry,display)>0,"affine RGB remains independently controlled beside companion text"))return 1;
            if(variant==3&&!Check(display==geometry,"affine RGB A/B/A changes retained companion reconstruction"))return 1;
            if(variant==4&&!Check(display==base,"companion RGB A/B/A does not restore ordinary screen reconstruction"))return 1;
            if((variant==5||variant==6)&&!Check(display==base,"LCD routing changes the ordinary background's per-engine reconstruction context"))return 1;
            if(variant==7)blendDisplay=display;
            // Scanout allocates the smoothing workspace only at 2x and 4x.
            const bool supportsSmoothing=scale==2 || scale==4;
            if(variant==8&&!Check((smoothingRuns>0)==supportsSmoothing &&
                spriteBuilds==0 && (display!=blendDisplay)==supportsSmoothing,
                "binary companion-background contours have no final smoothing consumer"))return 1;
            if(variant==9&&!Check(display==blendDisplay&&smoothingRuns==0,
                "background smoothing A/B/A does not restore the exact unsmoothed scene"))return 1;
            std::printf("Shared companion %ux variant=%u: exact native/guest state, independent ordinary/affine RGB and stable A/B/A\n",scale,variant);
            continue;
        }
        if(variant==0)base=display;
        if(mixed&&variant==3&&!Check(scanout.GetOrdinarySpriteReconstructionCount()>0 || scanout.GetArtworkReconstructionCount()>0,
            "ordinary/mixed shared scene has no resolved OAM surface consumer"))return 1;
        // Native-source mode caches affine sprites. Affine backgrounds
        // require the source filter before they can own the whole screen.
        if(variant==1){
            geometry=display;
            if(!Check(background ? geometry==base : geometry!=base,"native-source artwork ownership mismatch"))return 1;
        }
        if(variant==2){
            bilinear=display;
            if(background&&!Check(bilinear!=base && scanout.GetBackgroundReconstructionCount()>0,
                "filtered affine background was not reconstructed"))return 1;
        }
        if(variant==3){if(!Check(changes(bilinear,display)>0,"shared coverage/premultiplied setting has no presentation consumer"))return 1;if(!premultipliedRGB)bilinear=display;}
        // The background fixtures disable the transformed OBJ. Ordinary HUD
        // filtering stays identical when only affine sampling changes.
        if(variant==4&&!Check(premultipliedRGB||background ? display==bilinear : changes(bilinear,display)>0,
            "shared sprite sampling changes the wrong presentation operands"))return 1;
        if(variant==5&&!Check(display==geometry,"source/sampling A/B/A changes do not restore native artwork geometry"))return 1;
        if(variant==6&&!Check(display==base,"shared geometry A/B/A does not restore basic Hybrid"))return 1;
        if(variant==11&&!Check(smoothingRuns>0&&changes(display,bilinear)>0,
            "common final smoothing has no mixed-scene presentation consumer"))return 1;
        if(variant==12&&!Check(display==bilinear&&smoothingRuns==0,
            "final smoothing A/B/A does not restore the shared source/coverage output"))return 1;
        if(variant==13||variant==15)blendDisplay=display;
        if(variant==14||variant==16){
            // Brighten and darken both select the ordered effects path.
            // Compare them directly so neutral-only BG filtering cannot
            // be mistaken for a change to distant sprite pixels.
            const auto planes=scanout.GetOrdinarySpritePlanes();
            if(!Check((planes&3)==3,"ordinary effect must retain both sprite planes"))return 1;
            if(!Check(display!=bilinear && display!=blendDisplay,
                "both ordinary brightness and independent artwork must affect the enhanced image"))return 1;
            if(variant==14)geometry=display;
            if(variant==16&&!Check(geometry!=display,"bright and dark OBJ must differ"))return 1;
            if(variant==16)for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<h;++y){
                const auto first=screen*w*h+y*w;
                if(!Check(std::equal(display.begin()+first+48*scale,display.begin()+first+w,geometry.begin()+first+48*scale),
                    "OBJ brightness escaped the sprite region"))return 1;
            }
        }
        if(variant==7||variant==9)blendDisplay=display;
        if(variant==8||variant==10){
            if(premultipliedRGB&&!Check(display!=blendDisplay && (background ?
                scanout.GetBackgroundReconstructionCount()>0 : scanout.GetArtworkReconstructionCount()>0),
                "the ordered blend must consume the cached source without changing native blending"))return 1;
            if(mixed){
                // A mosaic object cannot join the ordinary plane. The
                // prefetch mismatch affects source metadata on one row,
                // but both engines still have a resolved ordinary plane.
                const auto planes=scanout.GetOrdinarySpritePlanes()&3u;
                if(!Check((variant==8 ? !planes && !spriteBuilds : planes==3) && display!=blendDisplay,
                    "wrong ordinary plane admission or independent artwork lost"))return 1;
                for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<h;++y){
                    if(y>=15*scale && y<39*scale)continue;
                    const auto first=screen*w*h+y*w;
                    if(!Check(std::equal(display.begin()+first,display.begin()+first+w,bilinear.begin()+first),
                        "a single changed OAM row disturbed unrelated enhanced rows"))return 1;
                }
            }
        }
        std::printf("Shared artwork variant %u: native framebuffers/guest VRAM exact; presentation %zu pixels\n",variant,display.size());
    }
    return 0;
}
int RunVulkanSharedHighScaleArtworkSettingsTests(){
    for(u32 scale:{3u,5u,10u})for(bool background:{false,true})
        if(RunVulkanSharedArtworkSettingsTests(false,background,false,scale,false))return 1;
    return 0;
}
int RunVulkanSharedOrdinaryNNEDISettingsTests(){
    if(RunVulkanSharedArtworkSettingsTests(false,false,false,2,true,false,true))return 1;
    return RunVulkanSharedArtworkSettingsTests(true,true,false,4,true,false,true);
}
int RunVulkanSharedCompanionTextSettingsTests(){
    for(u32 scale:{2u,4u,5u})if(RunVulkanSharedArtworkSettingsTests(true,true,false,scale,false,true))return 1;
    return 0;
}

int RunVulkanSharedBGBlendOrdinarySettingsTests(){
    for(u32 scale:{2u,4u})if(RunVulkanSharedArtworkSettingsTests(true,true,false,scale,true,false,false,true))return 1;
    return 0;
}
// An affine tile edge crosses the same screen as a mode-1 OBJ. BLDCNT
// enables forced sprite blending but selects no regular first target.
static bool TestAffineCoverageWithForcedOBJ()
{
    using Alpha = RendererSettings::AffineAlphaReconstruction;
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer = gpu.GetRenderer();
    gpu.MapVRAM_AB(0, 0x81);
    gpu.MapVRAM_AB(1, 0x80);
    gpu.MapVRAM_E(4, 0x82);
    gpu.ScreensEnabled = gpu.ScreenSwap = true;
    auto& engine = gpu.GPU2D_A;
    engine.Enabled = engine.OBJEnable = true;
    engine.DispCnt = (1u << 16) | 0x1002u;
    engine.LayerEnable = 0x14;
    engine.BGCnt[2] = 0x2006;
    engine.EVA = 6;
    engine.EVB = 10;
    auto* palette = reinterpret_cast<u16*>(gpu.Palette);
    palette[0] = 0x7C00;
    palette[1] = 0x7FFF;
    palette[257] = 0x001F;
    for (u32 i = 0; i < 64; ++i)
        gpu.WriteVRAM_ABG<u8>(0x4000 + i, (i % 8 < i / 8) ? 1 : 0);
    auto* oam = reinterpret_cast<u16*>(gpu.OAM);
    for (u32 i = 0; i < 128; ++i) oam[i * 4] = 0x200;
    // Place the blend probe (source 57,26) on solid white, beyond
    // the filter footprint of the diagonal cutouts used by the edge test.
    for (u32 i = 0; i < 64; ++i) gpu.WriteVRAM_ABG<u8>(0x4040 + i, 1);
    for (u32 y = 2; y <= 4; ++y)
        for (u32 x = 6; x <= 8; ++x) gpu.WriteVRAM_ABG<u8>(y * 16 + x, 1);
    oam[0] = 48 | 0x0400;
    oam[1] = 64;
    oam[2] = 0;
    for (u32 i = 0; i < 32; ++i) gpu.WriteVRAM_AOBJ<u8>(i, 0x11);

    RendererSettings settings {};
    settings.ScaleFactor = 2;
    settings.VulkanHighResolutionCapture = true;
    settings.VulkanFinalNativeUpscale = settings.VulkanFinal3DResolve = true;
    settings.VulkanSceneMode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.VulkanFinalUpscaleAlgorithm = RendererSettings::GLScaleAlgorithm::NNEDI3;
    auto& policy = settings.WholeScene2D;
    policy.HybridStrictAffineHighRes = policy.HybridStrictAffineSourceEnhancement = true;
    policy.HybridAffineSampling = RendererSettings::AffineSampling::Supersample2x;
    std::vector<u32> native, hard, smooth;
    std::vector<u8> capture;
    for (int variant = 0; variant < 5; ++variant)
    {
        if (variant == 4)
        {
            // Author the same blue directly into the holes. On rows with
            // identical target membership this is the opaque RGB reference.
            gpu.WritePalette<u16>(4, palette[0]);
            for (u32 i = 0; i < 64; ++i)
                gpu.WriteVRAM_ABG<u8>(0x4000 + i, (i % 8 < i / 8) ? 1 : 2);
        }
        policy.HybridAffineAlpha = variant == 0 ? Alpha::NativeMask : Alpha::NNEDI3;
        policy.HybridNNEDI3PremultipliedRGB = variant == 2;
        renderer.SetRenderSettings(settings);
        auto draw = [&] {
            gpu.StartScanline(0);
            nds->CancelEvent(Event_LCD);
            for (u32 y = 0; y < 192; ++y)
            {
                gpu.VCount = y;
                // Split BG/backdrop membership and an active BG blend
                // must still use the original target selection.
                engine.BlendCnt = y == 52 ? 0x0440 : y == 53 ? 0x3F44 : 0x3F40;
                engine.BGXRefInternal[0] = 93 + s32(y) * 37;
                engine.BGYRefInternal[0] = 117 + s32(y) * 160;
                engine.BGRotA[0] = 192;
                engine.BGRotB[0] = 37;
                engine.BGRotC[0] = -21;
                engine.BGRotD[0] = 160;
                renderer.DrawSprites(y);
                renderer.DrawScanline(y);
            }
            gpu.StartScanline(192);
            nds->CancelEvent(Event_LCD);
            renderer.SwapBuffers();
        };
        gpu.CaptureCnt = (1u << 31) | (3u << 20) | (1u << 16);
        draw();
        renderer.SyncVRAMCapture(1, 0, 3, true, false);
        gpu.CaptureCnt = 0;
        draw();
        void *top, *bottom;
        if (!renderer.GetFramebuffers(&top, &bottom)) return false;
        auto* data = static_cast<u32*>(top);
        if (!variant)
        {
            native.assign(data, data + 256 * 192);
            capture.assign(gpu.VRAM[1], gpu.VRAM[1] + 256 * 192 * 2);
            // Red OBJ at 6/16 over white at 10/16, reduced to RGB555.
            if (!Check(reinterpret_cast<const u16*>(gpu.VRAM[1])[50 * 256 + 66] == 0xCE7F,
                       "forced OBJ blend missing from captured scene")) return false;
        }
        else if (variant != 4 && !Check(std::equal(native.begin(), native.end(), data) &&
                                         std::equal(capture.begin(), capture.end(), gpu.VRAM[1]),
                         "affine coverage changed native pixels or captured VRAM")) return false;
        int w, h;
        if (!renderer.GetPresentationFramebuffers(&top, &bottom, w, h) || w != 512 || h != 384) return false;
        data = static_cast<u32*>(top);
        if (variant == 4)
        {
            const int start = 100 * w + 200;
            if (!Check(std::equal(smooth.begin() + start, smooth.begin() + start + 256, data + start),
                       "backmost affine edge differs from its opaque backdrop reference")) return false;
            continue;
        }
        if (!variant) hard.assign(data, data + w * h);
        else if (variant == 1)
        {
            smooth.assign(data, data + w * h);
            // Compare a strip away from the sprite on the very same rows.
            const int start = 100 * w + 200;
            if (!Check(!std::equal(hard.begin() + start, hard.begin() + start + 256, data + start),
                       "inert first targets lost fractional affine coverage")) return false;
        }
        else
        {
            // Premultiplication can change the sprite's own filtered RGB.
            // Outside its 8x8 box the entire tile scene must match exactly.
            // Switching back must restore the sprite too.
            for (int i = 0; i < w * h; ++i)
            {
                const int x = i % w, y = i / w;
                if (variant == 2 && x >= 128 && x < 144 && y >= 96 && y < 112) continue;
                if (!Check(smooth[i] == data[i], "sprite RGB setting changed tile coverage")) return false;
            }
        }
        for (int y : {52, 53})
        {
            const int start = y * 2 * w + 200;
            if (!Check(std::equal(hard.begin() + start, hard.begin() + start + 256, data + start),
                       "fractional edge crossed a blend-target boundary")) return false;
        }
        if (!Check(data[100 * w + 132] == native[50 * 256 + 66],
                   "solid sprite interior lost its forced blend")) return false;
    }
    return true;
}

int RunVulkanSharedAffineBGEdgeSettingsTests(){
    if (!TestAffineCoverageWithForcedOBJ()) return 1;
    for(u32 scale:{2u,4u})if(RunVulkanSharedArtworkSettingsTests(false,true,false,scale,true,false,false,true,false,true))return 1;
    return 0;
}
int RunVulkanHighResSceneSettingsTests(){
    for(u32 scale:{2u,3u,4u,5u,8u,10u})if(RunVulkanSharedArtworkSettingsTests(false,true,false,scale,true,false,false,false,true))return 1;
    const auto saved=WideMelon::CurrentConfiguration();
    auto expanded=saved;
    expanded.Width=342;expanded.Target=WideMelon::Both;expanded.Method=WideMelon::Renderer;
    WideMelon::ApplyConfiguration(expanded);
    const int result=RunVulkanSharedArtworkSettingsTests(false,true,false,3,true,false,false,false,true);
    WideMelon::ApplyConfiguration(saved);
    return result;
}
