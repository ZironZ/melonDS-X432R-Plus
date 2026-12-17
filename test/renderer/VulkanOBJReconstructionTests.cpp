// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanOBJSources.h"
#include "VulkanArtworkReadback.h"
#include "OBJSourceDecoder.h"
#include "NativeArtworkColor.h"
#include "VulkanScanoutBatch.h"
#include "ConnectedOBJSourcePlan.h"
#include "NDS.h"
#include <cstdio>
#include <cstring>
#include <vector>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QFile>
bool ReconstructOBJWithGL(const std::vector<melonDS::u32>& native,melonDS::u32 width,melonDS::u32 height,
                         melonDS::u32 scale,std::vector<melonDS::u32>& pixels);
bool ReconstructOBJModelWithGL(const std::vector<melonDS::u32>&,melonDS::u32,melonDS::u32,melonDS::u32,
    melonDS::RendererSettings::GLScaleAlgorithm,std::vector<melonDS::u32>&,bool premultipliedRGB=false);
bool ReconstructArtworkCoverageWithGL(const std::vector<melonDS::u32>&,melonDS::u32,melonDS::u32,melonDS::u32,
    melonDS::RendererSettings::AffineAlphaReconstruction,std::vector<melonDS::u32>&);
#endif
using namespace melonDS;

namespace
{
bool Check(bool ok,const char* reason)
{
    if(!ok)std::fprintf(stderr,"OBJ reconstruction: %s\n",reason);
    return ok;
}

bool ReadSource(const Vulkan::Context& context,VulkanOBJSources& cache,u32 base,u32 scale,std::vector<u32>& output,u32 extent=64)
{
    return ReadReconstructedArtwork(context,cache,base*scale*scale,extent*extent*scale*scale,output);
}

#ifdef OGLRENDERER_ENABLED
bool CompareSourceGL(const std::vector<u32>& decoded,u32 width,u32 height,u32 scale,
                     const std::vector<u32>& actual,u32 format,RendererSettings::GLScaleAlgorithm model=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,bool premultipliedRGB=false,bool strictBinary=false)
{
    const u32 extent=OBJReconstructionExtent(width,height);
    std::vector<u32> native(extent*extent),reference;
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)
    {
        const u32 color=EncodeNativeArtworkColor(decoded[y*width+x]);u32 rgba=color&0xFF000000;
        for(u32 shift:{0u,8u,16u}){u32 c=(color>>shift)&255;rgba|=((c&63)*4+(c>>6))<<shift;}
        native[y*extent+x]=(rgba&0xFF00FF00)|((rgba&255)<<16)|((rgba>>16)&255);
    }
    if(!(model==RendererSettings::GLScaleAlgorithm::CuNNy4x32?ReconstructOBJWithGL(native,width,height,scale,reference):
        ReconstructOBJModelWithGL(native,width,height,scale,model,reference,premultipliedRGB)))return false;
    if(neuralMask){
        std::vector<u32> mask(native.size()),referenceAlpha;
        for(u32 p=0;p<native.size();++p)mask[p]=(native[p]>>24)?0xFFFFFFFFu:0;
        if(premultipliedRGB)referenceAlpha=reference;
        else if(!ReconstructArtworkCoverageWithGL(mask,extent,extent,scale,maskAlgorithm,referenceAlpha))return false;
        u32 maximumAlpha=0,binaryDifferences=0;
        for(u32 p=0;p<actual.size();++p){
            const u32 a=actual[p]>>24,b=referenceAlpha[p]>>24;binaryDifferences+=(a>=128)!=(b>=128);maximumAlpha=std::max(maximumAlpha,u32(std::abs(s32(a)-s32(b))));
            if(!Check(std::abs(s32(a)-s32(b))<=1&&(premultipliedRGB&&!strictBinary||((a>=128)==(b>=128))),"neural OBJ mask bytes or binary support differ from GL")){std::fprintf(stderr,"mask scale=%u size=%ux%u xy=%u,%u GL=%u VK=%u premult=%d\n",scale,width,height,p%(extent*scale),p/(extent*scale),b,a,premultipliedRGB);return false;}
        }
        std::printf("OBJ independent mask %ux %ux%u: %zu pixels, max alpha8=%u; binary differences=%u (premultiplied fractional=%d)\n",scale,width,height,actual.size(),maximumAlpha,binaryDifferences,premultipliedRGB);
    }
    u32 maximum=0,different=0,maximumRGB6=0;
    for(u32 p=0;p<actual.size();++p)for(u32 shift:{0u,8u,16u})
    {
        const u32 delta=std::abs(int((actual[p]>>shift)&255)-int((reference[p]>>(16-shift))&255));
        maximum=std::max(maximum,delta);different+=delta!=0;
        // This includes two API-specific RGBA8 padding stores before the
        // nonlinear network. Qualify the RGB6 consumed by the compositor;
        // keep RGB8 diagnostics separate from the unchanged full-screen
        // CuNNy test, whose model inputs are byte-identical.
        const u32 finalDelta=std::abs(int(((actual[p]>>shift)&255)>>2)-int(((reference[p]>>(16-shift))&255)>>2));
        maximumRGB6=std::max(maximumRGB6,finalDelta);
        if(!Check(finalDelta<=1,"padded source exceeds the existing filtered-compositor RGB6 bound"))return false;
    }
    std::printf("OBJ %s source scale=%u kind=%s size=%ux%u: %zu pixels, %u changed channels, max RGB8 error %u, max RGB6 error %u\n",
        VulkanNativeReconstruction::Name(model),scale,format==0?"4bpp":format==1?"8bpp":"mixed-assembly",width,height,actual.size(),different,maximum,maximumRGB6);
    return true;
}
#endif

bool AssemblyRevisions(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm model=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,bool premultipliedRGB=false,bool strictBinary=false)
{
    VulkanOBJSources cache(context,[]{return true;},scale,model,neuralMask,maskAlgorithm,false,premultipliedRGB);
    std::unique_ptr<VulkanOBJSources> colors;
    if(neuralMask&&maskAlgorithm==RendererSettings::AffineAlphaReconstruction::XBRZ)colors=std::make_unique<VulkanOBJSources>(context,[]{return true;},scale,model);
    std::vector<u8> bytes(256*1024);std::array<u16,256> palette{};palette[17]=31;palette[2]=0x3E0;
    OBJAssemblyLayout layout{16,16,{{{0,8,8,128,1024,16,false,true},4,4},{{1,16,16,512,1024,0,false,true},0,0}}};
    for(u32 i=0;i<2;++i)
    {
        const auto& source=layout.Parts[i].Source;
        for(u32 y=0;y<source.Height;++y)for(u32 x=0;x<source.Width;++x)
        {
            auto& value=bytes[OBJSourceAddress(source.Format,source.Base,source.Stride,x,y)];
            const u32 index=i?2:(x+y)%3?1:0;
            if(i)value=u8(index);else value|=index<<((x&1)*4);
        }
    }
    NonStupidBitField<1024> all(0,512);
    cache.ObserveMemory(0,bytes.data(),bytes.size(),all,palette.data(),nullptr);
    const u32 first=cache.FindAssembly(0,layout);
    if(!Check(cache.RequestReconstruction(first),"request mixed-format nested source"))return false;
    std::vector<u32> original,current,retained;
    if(!ReadSource(context,cache,first,scale,original)||!Check(cache.GetReconstructionCount()==1,"one assembly reconstruction"))return false;
#ifdef OGLRENDERER_ENABLED
    VRAMUploadSnapshot memory;memory.Observe(bytes.data(),bytes.size(),all);
    OBJAssemblyArtworkSnapshot snapshot;
    if(!snapshot.Decode(layout,memory,palette.data(),1,nullptr,1)||!CompareSourceGL(snapshot.GetPixels(),16,16,scale,original,2,model,neuralMask,maskAlgorithm,premultipliedRGB,strictBinary))return false;
#endif
    palette[255]^=0x7FFF;cache.ObservePalettes(0,palette.data(),nullptr);
    if(!Check(cache.FindAssembly(0,layout)==first,"unused assembly palette dependency must retain reconstruction"))return false;
    palette[17]=0x7C00;cache.ObservePalettes(0,palette.data(),nullptr);
    const u32 second=cache.FindAssembly(0,layout);
    if(!Check(second!=first&&cache.RequestReconstruction(second),"palette update creates a pinned immutable revision"))return false;
    if(!ReadSource(context,cache,second,scale,current)||!ReadSource(context,cache,first,scale,retained)||
        !Check(current!=original&&retained==original&&cache.GetReconstructionCount()==2,"changed palette reconstructs once without modifying old output"))return false;
    cache.ObserveMemory(0,bytes.data(),bytes.size(),all,palette.data(),nullptr);
    if(!Check(cache.FindAssembly(0,layout)==second,"identical dirty rewrite must not rerun network"))return false;
    bytes[128]=0x11;cache.ObserveMemory(0,bytes.data(),bytes.size(),all,palette.data(),nullptr);
    const u32 third=cache.FindAssembly(0,layout);
    if(!Check(third!=second&&cache.RequestReconstruction(third),"source change creates a reconstruction revision"))return false;
    std::vector<u32> changed;
    if(!ReadSource(context,cache,third,scale,changed)||!Check(changed!=current&&cache.GetReconstructionCount()==3,"source-byte invalidation"))return false;
    OBJSourceLayout bitmap{2,8,8,0,16,0,false,true};
    if(!Check(!cache.RequestReconstruction(cache.Find(0,bitmap)),"bitmap/captured source must retain its existing path"))return false;
    cache.Reset();cache.ObserveMemory(0,bytes.data(),bytes.size(),all,palette.data(),nullptr);
    const u32 reset=cache.FindAssembly(0,layout);
    if(!cache.RequestReconstruction(reset)||!ReadSource(context,cache,reset,scale,current)||
        !Check(current==changed&&cache.GetReconstructionCount()==1,"reset reconstructs fresh identical output"))return false;
    std::printf("OBJ %s assembly scale=%u: mixed sources, exact dependencies, immutable revisions and reset passed\n",VulkanNativeReconstruction::Name(model),scale);
    return true;
}

bool SourceCases(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm model=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool neuralMask=false,bool large=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,u32 maximumExtent=128,bool premultipliedRGB=false,bool strictBinary=false)
{
    VulkanOBJSources cache(context,[]{return true;},scale,model,neuralMask,maskAlgorithm,false,premultipliedRGB);
    std::unique_ptr<VulkanOBJSources> colors;
    if(neuralMask&&maskAlgorithm==RendererSettings::AffineAlphaReconstruction::XBRZ)colors=std::make_unique<VulkanOBJSources>(context,[]{return true;},scale,model);
    std::vector<u8> bytes(256*1024);
    std::array<u16,256> palette{};
    for(u32 i=0;i<256;++i)palette[i]=u16(i*719);
    NonStupidBitField<1024> all(0,512);
    u64 count=0;
    for(u32 format:{0u,1u})for(u32 shape=0;shape<3;++shape)
    {
        const u32 width=large?(shape==1?8u:maximumExtent):(shape==0?8u:shape==1?16u:64u);
        const u32 height=large?(shape==0?8u:maximumExtent):(width==64?32u:8u);
        OBJSourceLayout layout{format,width,height,128+u32(count)*(large?32768u:8192u),1024,0,false,true};
        for(u32 y=0;y<layout.Height;++y)for(u32 x=0;x<width;++x)
        {
            const u32 index=(x+y*3)%7==0?0:1+(x*3+y*5)%(format?254:14);
            auto& value=bytes[OBJSourceAddress(format,layout.Base,layout.Stride,x,y)];
            if(format)value=u8(index);else value=u8((value&~(15u<<((x&1)*4)))|(index<<((x&1)*4)));
        }
        cache.ObserveMemory(0,bytes.data(),bytes.size(),all,palette.data(),nullptr);
        // Occupy slot zero so source/output offsets cannot accidentally be ignored.
        if(!count){auto other=layout;other.Base+=4096;if(cache.Find(0,other)==VulkanOBJSources::NoSource)return false;}
        const u32 base=cache.Find(0,layout);
        if(!Check(base!=0&&base!=VulkanOBJSources::NoSource&&cache.RequestReconstruction(base),"request a nonzero immutable source slot"))return false;
        std::vector<u32> actual;
        if(!ReadSource(context,cache,base,scale,actual,large?maximumExtent:64))return false;
        if(!Check(cache.GetReconstructionCount()==++count,"one neural dispatch chain per changed source"))return false;
        if(colors){
            colors->ObserveMemory(0,bytes.data(),bytes.size(),all,palette.data(),nullptr);
            const u32 colorBase=colors->Find(0,layout);std::vector<u32> rgb;
            if(!colors->RequestReconstruction(colorBase)||!ReadSource(context,*colors,colorBase,scale,rgb,large?maximumExtent:64))return false;
            for(u32 p=0;p<actual.size();++p)if(!Check((actual[p]&0x00FFFFFFu)==(rgb[p]&0x00FFFFFFu),"independent OBJ mask changes cached RGB"))return false;
        }
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> decoded(width*layout.Height);
        DecodeOBJSource(layout,bytes.data(),u32(bytes.size()-1),palette.data(),nullptr,decoded.data(),width);
        if(!CompareSourceGL(decoded,width,layout.Height,scale,actual,format,model,neuralMask,maskAlgorithm,premultipliedRGB,strictBinary))return false;
#endif
        if(!Check(cache.Find(0,layout)==base&&cache.RequestReconstruction(base),"reuse exact revision"))return false;
        std::vector<u32> repeated;
        if(!ReadSource(context,cache,base,scale,repeated,large?maximumExtent:64)||!Check(repeated==actual&&cache.GetReconstructionCount()==count,"warm source must not rerun network"))return false;
        palette[255]^=0x7FFF;cache.ObservePalettes(0,palette.data(),nullptr);
        if(!Check(cache.Find(0,layout)==base,"unused palette change must retain source"))return false;
    }
    cache.Reset();
    if(!Check(!cache.RequestReconstruction(VulkanOBJSources::NoSource)&&cache.GetReconstructionCount()==0,"reset invalidates reconstruction state"))return false;
    return true;
}

#ifdef OGLRENDERER_ENABLED
bool NeuralContourGL(const std::vector<u32>& mask,u32 scale,u32 bound,const s32* matrix,const s32* origin,std::vector<u32>& result,u32 width=8,u32 height=8,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3)
{
    std::vector<u32> source(64*64),enhanced;
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x)source[y*64+x]=mask[y*width+x];
    if(!ReconstructArtworkCoverageWithGL(source,64,64,scale,maskAlgorithm,enhanced))return false;
    result.assign(bound*bound*scale*scale,0);
    for(u32 y=0;y<bound*scale;++y)for(u32 x=0;x<bound*scale;++x){
        const s32 denominator=512*scale;
        const s32 nx=origin[0]*s32(2*scale)+matrix[0]*s32(2*x+1)+matrix[1]*s32(2*y+1),
            ny=origin[1]*s32(2*scale)+matrix[2]*s32(2*x+1)+matrix[3]*s32(2*y+1);
        if(nx<0||ny<0||nx>=s32(width)*denominator||ny>=s32(height)*denominator)continue;
        result[y*bound*scale+x]=(enhanced[(ny/512)*64*scale+nx/512]>>24)>=128?0xFFFFFFFFu:0;
    }
    return true;
}
bool ContourGL(const std::vector<u32>& mask,u32 scale,u32 bound,const s32* m,const s32* origin,std::vector<u32>& result,
               u32 width=8,u32 height=8,std::vector<float>* fractional=nullptr)
{
    QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;context.setFormat(format);if(!context.create())return false;
    QOffscreenSurface surface;surface.setFormat(context.format());surface.create();if(!context.makeCurrent(&surface))return false;
    auto* gl=context.extraFunctions();gl->initializeOpenGLFunctions();
    const auto read=[](const char* name){QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR)+'/'+name);
        return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray{};};
    QByteArray fragment=R"(#version 430
uniform sampler2D Source;
uniform int scale;
uniform ivec4 matrix;
uniform ivec2 origin;
uniform ivec2 sourceSize;
vec4 FetchOBJContourSource(int ignored,ivec2 p)
{
    if(any(lessThan(p,ivec2(0)))||any(greaterThanEqual(p,sourceSize)))return vec4(0);
    return texelFetch(Source,p,0);
}
#define OBJ_SOURCE_HANDLE int
#define OBJ_CONTOUR_SIZE(source) sourceSize
// WEIGHTS
// CONTOUR
out vec4 color;
void main()
{
    vec2 p=gl_FragCoord.xy/float(scale);
    vec2 coord=(vec2(origin)+vec2(dot(vec2(matrix.xy),p),dot(vec2(matrix.zw),p)))/256.0;
    color=vec4(SampleOBJSourceContourAlpha(0,coord)>=0.5?1.0:0.0);
}
)";
    fragment.replace("// WEIGHTS",read("Spline36Weights.glsl"));fragment.replace("// CONTOUR",read("OBJSourceContour.glsl"));
    if(fractional)fragment.replace("SampleOBJSourceContourAlpha(0,coord)>=0.5?1.0:0.0",
        "ConstrainOBJSourceCoverage(0,coord,SampleOBJSourceContourAlpha(0,coord))");
    QOpenGLShaderProgram shader;
    if(!shader.addShaderFromSourceCode(QOpenGLShader::Vertex,"#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}")||
        !shader.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment)||!shader.link()||!shader.bind())return false;
    GLuint textures[2],fb,vao;gl->glGenTextures(2,textures);gl->glGenFramebuffers(1,&fb);gl->glGenVertexArrays(1,&vao);
    for(u32 i=0;i<2;++i)
    {
        gl->glActiveTexture(GL_TEXTURE0+i);gl->glBindTexture(GL_TEXTURE_2D,textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D,0,i&&fractional?GL_RGBA32F:GL_RGBA8,i?bound*scale:width,i?bound*scale:height,0,GL_RGBA,GL_UNSIGNED_BYTE,i?nullptr:mask.data());
    }
    shader.setUniformValue("Source",0);shader.setUniformValue("scale",int(scale));
    gl->glUniform4iv(shader.uniformLocation("matrix"),1,m);gl->glUniform2iv(shader.uniformLocation("origin"),1,origin);
    gl->glUniform2i(shader.uniformLocation("sourceSize"),width,height);
    gl->glBindFramebuffer(GL_FRAMEBUFFER,fb);gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures[1],0);
    gl->glBindVertexArray(vao);gl->glDisable(GL_DITHER);gl->glViewport(0,0,bound*scale,bound*scale);gl->glDrawArrays(GL_TRIANGLES,0,3);
    result.resize(bound*bound*scale*scale);gl->glReadPixels(0,0,bound*scale,bound*scale,GL_RGBA,GL_UNSIGNED_BYTE,result.data());
    if(fractional){
        std::vector<float> rgba(result.size()*4);gl->glReadPixels(0,0,bound*scale,bound*scale,GL_RGBA,GL_FLOAT,rgba.data());
        fractional->resize(result.size());for(u32 i=0;i<result.size();++i)(*fractional)[i]=rgba[i*4];
    }
    const bool ok=gl->glGetError()==GL_NO_ERROR;
    gl->glDeleteTextures(2,textures);gl->glDeleteFramebuffers(1,&fb);gl->glDeleteVertexArrays(1,&vao);return ok;
}
#endif

#ifdef OGLRENDERER_ENABLED
// Drive the physical object plane directly. The cache supplies reconstructed
// colour and opacity. A second, unfiltered ownership pass is the capture control.
struct ContourBatch
{
    TestScenes::ScanoutBatch Batch;
    VulkanOBJSources Cache;
    std::vector<u32> Display,Captured,Binary;
    std::array<u32,2> Sources{};
    ContourBatch(const Vulkan::Context& context,u32 scale,bool neural,bool neuralMask,
        RendererSettings::AffineAlphaReconstruction alpha):Batch(context,scale),
        Cache(context,[]{return true;},scale,neural?RendererSettings::GLScaleAlgorithm::CuNNy4x32:
            RendererSettings::GLScaleAlgorithm::Spline36,true,neuralMask?alpha:RendererSettings::AffineAlphaReconstruction::Spline36){}
    bool Draw(GPU& gpu,u32 lines,bool contour,bool joined){
        if(!Batch.Init())return false;
        auto& frame=Batch.Frame();
        frame.End=lines;frame.ArtworkMask=1;
        std::memcpy(frame.MainOBJ,gpu.VRAM_A,128*1024);
        Cache.ObserveMemory(0,frame.MainOBJ,sizeof(frame.MainOBJ),NonStupidBitField<1024>(0,512),
            reinterpret_cast<const u16*>(gpu.Palette+512),nullptr);
        auto& engine=gpu.GPU2D_A;
        auto* oam=reinterpret_cast<const u16*>(gpu.OAM);
        ConnectedOBJSourcePlan plan;
        if(joined)plan.Update(oam,engine.DispCnt,true);
        for(u32 y=0;y<lines;++y){
            auto& row=frame.Rows[y];row.CaptureWidth=256;
            auto& e=row.Engines[0];e.Layers=16;e.Display=engine.DispCnt;
            std::memcpy(e.Palette+128,gpu.Palette+512,512);
            ScanoutOBJPrefetch objects;objects.Latch(engine,oam,y);
            if(!Check(objects.Count==(joined?4u:2u),"original members retain ordered bounds"))return false;
            e.OBJBase=y*128;e.OBJCount=objects.Count;
            for(u32 i=0;i<objects.Count;++i){
                const auto* attr=oam+objects.Indices[i]*4;
                auto& o=frame.Objects[e.OBJBase+i];o=objects.Objects[i];
                // Encode the horizontal mirror as an affine matrix. The
                // ordinary flip latch counts texels, affine origins count edges.
                if(!(o.Flags&32u)){o.Flags|=32u;if(o.DX<0)o.X+=256;}
                const auto& group=plan.Get(objects.Indices[i]);
                if(joined&&!Check(group.Region,"joined source context missing"))return false;
                o.ArtworkRegion=joined?group.Region:0;
                o.Artwork=Cache.Find(0,joined?group.Layout:OBJSourceLayout::Decode(attr[0],attr[1],attr[2],engine.DispCnt));
                if(!Cache.RequestReconstruction(o.Artwork))return false;
                if(i<2)Sources[i]=o.Artwork;
            }
        }
        VulkanScanoutPass::CaptureTransfers t{};
        t.ScanoutSource=Cache.GetReconstructedInfo();
        t.PrepareScanoutSource=[&](VkCommandBuffer cmd){Cache.RecordUploads(cmd);};
        if(!Batch.Draw(t)||!Batch.LCD(0,Binary)||!Batch.Capture(lines,Captured))return false;
        for(u32 p=0;p<Captured.size();++p){
            const auto c=Binary[p];
            if(!Check((Captured[p]&0x003f3f3fu)==(((c>>18)&63)|((c>>2)&0x3f00)|((c<<14)&0x3f0000)),
                "captured source differs from binary ownership control"))return false;
        }
        if(!contour){Display=Binary;return true;}
        for(auto& row:frame.Rows)row.Engines[0].StackOptions=VulkanScanoutLayout::AffineArtworkCoverage;
        return Batch.Draw(t)&&Batch.LCD(0,Display)&&Batch.Capture(lines,Captured);
    }
};

// Independent mathematical control for the old analytic binary contour.
// Physical scanout consumes the cached mask, whose texel centres and outer
// boundary can differ from this continuous, transparent-border kernel.
bool AnalyticOwner(const std::vector<u32>& mask,int width,int height,double x,double y){
    const auto weight=[](double t){
        t=std::abs(t);
        if(t<1)return ((13./11*t-453./209)*t-3./209)*t+1;
        if(t<2)return ((-6./11*t+612./209)*t-1038./209)*t+540./209;
        if(t<3)return ((1./11*t-159./209)*t+434./209)*t-384./209;
        return 0.;
    };
    double sum=0,total=0;
    for(int j=int(std::floor(y-.5))-2;j<=int(std::floor(y-.5))+3;++j)
        for(int i=int(std::floor(x-.5))-2;i<=int(std::floor(x-.5))+3;++i){
            const double w=weight(i+.5-x)*weight(j+.5-y);
            if(i>=0&&j>=0&&i<width&&j<height&&mask[j*width+i])sum+=w;
            total+=w;
        }
    return sum/total>=.5;
}
bool JoinedContourScene(const Vulkan::Context& context,u32 scale,bool neural,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=16;gpu.MapVRAM_AB(0,0x82);
    auto* oam=reinterpret_cast<u16*>(gpu.OAM);for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    for(u32 i=0;i<4;++i)
    {
        oam[i*4]=0;oam[i*4+1]=i*8;oam[i*4+2]=4+i;
        for(u32 p=0;p<32;++p)gpu.WriteVRAM_AOBJ<u8>((4+i)*32+p,0x11);
    }
    gpu.WritePalette<u16>(0x202,31);
    ContourBatch batch(context,scale,neural,neuralMask,maskAlgorithm);
    if(!batch.Draw(gpu,8,true,true))return false;
    std::vector<u32> reference;const s32 m[]{256,0,0,256},origin[]{0,0};
    if(!(neuralMask?NeuralContourGL(std::vector<u32>(32*8,0xFFFFFFFF),scale,32,m,origin,reference,32,8,maskAlgorithm):
        ContourGL(std::vector<u32>(32*8,0xFFFFFFFF),scale,32,m,origin,reference,32,8)))return false;
    const std::vector<u32> solid(32*8,0xffffffffu);
    std::vector<u32> mask;
    if(!ReadReconstructedArtwork(context,batch.Cache,batch.Sources[0]*scale*scale,64*64*scale*scale,mask))return false;
    for(u32 y=0;y<8*scale;++y)for(u32 x=0;x<40*scale;++x)
    {
        const bool inside=x<32*scale;
        const bool owner=inside&&reference[y*32*scale+x]!=0;
        const u32 alpha=inside?mask[y*64*scale+x]>>24:0;
        const bool binary=inside&&(neuralMask?alpha>=128:AnalyticOwner(solid,32,8,(x+.5)/scale,(y+.5)/scale));
        if(!Check(owner==binary,"joined contour differs from GL"))return false;
        const bool interior=inside&&x>=scale/2&&x<32*scale-scale/2&&y>=scale/2&&y<8*scale-scale/2;
        const u32 expected=interior?62:(62*alpha+127)/255;
        if(!Check(((batch.Display[y*256*scale+x]>>18)&63u)==expected,"joined mask seam or member bounds"))return false;
    }
    std::printf("OBJ joined contour scale=%u neural=%d: complete source support and original member bounds exact\n",scale,neural);
    return true;
}

bool ContourScene(const Vulkan::Context& context,u32 scale,u32 kind,bool neural,bool contour,u64& changed,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
    engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=16;gpu.MapVRAM_AB(0,0x82);
    auto* oam=reinterpret_cast<u16*>(gpu.OAM);for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    const s32 matrices[][4]{{256,0,0,256},{-256,0,0,256},{128,0,0,128},{181,-181,181,181}};
    const auto* m=matrices[kind];const u32 bound=kind>=2?16:8;
    const s32 origin[]{kind==1?8*256:kind>=2?-8*m[0]-8*m[1]+8*128:0,kind>=2?-8*m[2]-8*m[3]+8*128:0};
    std::array<std::vector<u32>,2> masks;
    for(u32 i=0;i<2;++i)
    {
        oam[i*4]=kind>=2?0x300:0;oam[i*4+1]=kind>=2?31<<9:kind==1?0x1000:0;oam[i*4+2]=4+i*4;
        const auto layout=OBJSourceLayout::Decode(oam[i*4],oam[i*4+1],oam[i*4+2],engine.DispCnt);
        masks[i].resize(64);
        for(u32 y=0;y<8;++y)for(u32 x=0;x<8;x+=2)
        {
            u8 value=0;
            for(u32 sx=0;sx<2;++sx){const bool present=i||((x+sx+y)%5!=0&&x+sx<=y+2);value|=(present?i+1:0)<<(sx*4);masks[i][y*8+x+sx]=present?0xFFFFFFFF:0;}
            gpu.WriteVRAM_AOBJ<u8>(OBJSourceAddress(layout.Format,layout.Base,layout.Stride,x,y),value);
        }
    }
    for(u32 c=0;c<4;++c)oam[31*16+3+c*4]=u16(m[c]);
    gpu.WritePalette<u16>(0x202,31);gpu.WritePalette<u16>(0x204,0x3E0);
    ContourBatch batch(context,scale,neural,neuralMask,maskAlgorithm);
    if(!batch.Draw(gpu,bound,contour,false))return false;
    std::array<std::vector<u32>,2> product;
    const u32 stride=64*scale;
    for(u32 i=0;i<2;++i)
        if(!ReadReconstructedArtwork(context,batch.Cache,batch.Sources[i]*scale*scale,stride*stride,product[i]))return false;
    std::array<std::vector<u32>,2> gl;
#ifdef OGLRENDERER_ENABLED
    if(contour)for(u32 i=0;i<2;++i)if(!(neuralMask?NeuralContourGL(masks[i],scale,bound,m,origin,gl[i],8,8,maskAlgorithm):ContourGL(masks[i],scale,bound,m,origin,gl[i])))return false;
#endif
    const auto nativeOwner=[&](u32 x,u32 y){
        const s32 den=512*scale,nx=origin[0]*s32(scale*2)+m[0]*s32(x*2+1)+m[1]*s32(y*2+1),
            ny=origin[1]*s32(scale*2)+m[2]*s32(x*2+1)+m[3]*s32(y*2+1);
        if(nx<0||ny<0||nx>=8*den||ny>=8*den)return 0u;
        return masks[0][(ny/den)*8+nx/den]?1u:2u;};
    for(u32 y=0;y<bound*scale;++y)for(u32 x=0;x<bound*scale;++x)
    {
        const u32 owner=nativeOwner(x,y);
        const u32 index=y*256*scale+x;
        const auto winner=[](u32 c){return !(c&0xffffff)?0u:((c>>16)&255)>((c>>8)&255)?1u:2u;};
        if(!Check(winner(batch.Binary[index])==owner,"binary OAM ordering/geometry differs"))return false;
        if(!contour)continue;
        const double sx=(origin[0]+(m[0]*(x+.5)+m[1]*(y+.5))/scale)/256.;
        const double sy=(origin[1]+(m[2]*(x+.5)+m[3]*(y+.5))/scale)/256.;
        if(sx<0||sy<0||sx>=8||sy>=8){
            if(!Check(winner(batch.Display[index])==0,"outside sprite extent"))return false;
            continue;
        }
        // The historical GL contour is a binary decision. Verify the exact
        // threshold before interpolation, separately from fractional output.
        const u32 texel=u32(sy*scale)*stride+u32(sx*scale);
        const u32 closest=(product[0][texel]>>24)>=128?1:(product[1][texel]>>24)>=128?2:0;
        const u32 p=y*bound*scale+x;
        const u32 reconstructed=gl[0][p]?1:gl[1][p]?2:0;
        changed+=owner!=reconstructed;
        const u32 threshold=neuralMask?closest:AnalyticOwner(masks[0],8,8,sx,sy)?1:AnalyticOwner(masks[1],8,8,sx,sy)?2:0;
        if(!Check(threshold==reconstructed,"contour differs from GL threshold"))return false;
        const auto coverage=[&](u32 i){
            const double tx=sx*scale-.5,ty=sy*scale-.5;
            const int bx=std::floor(tx),by=std::floor(ty);
            double alpha=0,low=1,high=0;
            for(int j=0;j<2;++j)for(int k=0;k<2;++k){
                const int a=std::clamp(bx+k,0,int(8*scale)-1),b=std::clamp(by+j,0,int(8*scale)-1);
                alpha+=double(product[i][b*stride+a]>>24)/255.*(k?tx-bx:1-(tx-bx))*(j?ty-by:1-(ty-by));
                const int nx=int(std::floor(sx-.5))+k,ny=int(std::floor(sy-.5))+j;
                const double present=nx>=0&&ny>=0&&nx<8&&ny<8&&masks[i][ny*8+nx];
                low=std::min(low,present);high=std::max(high,present);
            }
            return std::clamp(alpha,low,high);
        };
        const double a=coverage(0),b=coverage(1);
        const u32 color=batch.Display[index];
        // UNORM conversion and float interpolation can round an exact
        // half-code to either adjacent integer. Other samples are unique.
        const auto matches=[](u32 code,double value){return std::abs(double(code)-value)<=.5+1e-12;};
        if(!Check((batch.Captured[index]&0x003f3f3fu)==(a>0?62u:b>0?62u<<8:0),
            "capture must use the winner before fractional composition"))return false;
        if(!Check(matches((color>>18)&63,62*a)&&matches((color>>10)&63,62*b*(1-a))&&!(color&255),
            "fractional OAM coverage or order differs"))return false;
    }
    std::printf("Scanout OBJ %ux kind=%u neural=%d contour=%d: ordered ownership and capture exact\n",scale,kind,neural,contour);
    return true;
}
#endif
}

#ifdef OGLRENDERER_ENABLED
bool VulkanOBJFractionalGL(const std::vector<u32>& mask,u32 scale,u32 bound,const s32* matrix,
    const s32* origin,std::vector<float>& coverage)
{
    std::vector<u32> ignored;
    return ContourGL(mask,scale,bound,matrix,origin,ignored,8,8,&coverage);
}
#endif

int RunVulkanOBJReconstructionTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-obj-reconstruction-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(!SourceCases(context,2)||!SourceCases(context,4)||!AssemblyRevisions(context,2)||!AssemblyRevisions(context,4))return 1;
#ifdef OGLRENDERER_ENABLED
    for(u32 scale:{2u,4u})for(bool neural:{false,true})if(!JoinedContourScene(context,scale,neural))return 1;
    u64 changed=0;
    for(u32 scale:{2u,4u})for(u32 kind=0;kind<4;++kind)
        for(bool neural:{false,true})for(bool contour:{false,true})
            if(!ContourScene(context,scale,kind,neural,contour,changed))return 1;
    if(!Check(changed>0,"fixtures exercise changed contour support"))return 1;
    std::printf("OBJ contour changed-ownership samples: %llu\n",static_cast<unsigned long long>(changed));
#endif
    return 0;
}

int RunVulkanOBJModelTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-obj-model-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(auto model:{RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN})
        if(!SourceCases(context,2,model)||!SourceCases(context,4,model)||!AssemblyRevisions(context,2,model)||!AssemblyRevisions(context,4,model))return 1;
    return 0;
}

int RunVulkanOBJNeuralMaskTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-obj-neural-mask-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    u64 changed=0;
    for(u32 scale:{2u,4u}){
        for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3})
            if(!SourceCases(context,scale,model,true)||!AssemblyRevisions(context,scale,model,true))return 1;
#ifdef OGLRENDERER_ENABLED
        if(!JoinedContourScene(context,scale,true,true))return 1;
        for(u32 kind=0;kind<4;++kind)if(!ContourScene(context,scale,kind,true,true,changed,true))return 1;
#endif
    }
#ifdef OGLRENDERER_ENABLED
    if(!Check(changed>0,"neural masks exercise changed sprite support"))return 1;
#endif
    return 0;
}

int RunVulkanXBRZOBJTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-xbrz-obj";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(bool mask:{false,true})if(!SourceCases(context,scale,RendererSettings::GLScaleAlgorithm::XBRZ,mask)||!AssemblyRevisions(context,scale,RendererSettings::GLScaleAlgorithm::XBRZ,mask))return 1;
    return 0;
}

int RunVulkanSplineOBJTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-spline-obj";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(bool mask:{false,true})if(!SourceCases(context,scale,RendererSettings::GLScaleAlgorithm::Spline36,mask)||!AssemblyRevisions(context,scale,RendererSettings::GLScaleAlgorithm::Spline36,mask))return 1;
    return 0;
}

namespace {
bool LargeWorkspaceRollback(const Vulkan::Context& context,u32 scale,u32 extent=128){
    bool writable=true;VulkanOBJSources cache(context,[&]{return writable;},scale);
    std::vector<u8> bytes(256*1024,0x11);std::array<u16,256> palette{};palette[1]=31;
    cache.ObserveMemory(0,bytes.data(),bytes.size(),NonStupidBitField<1024>(0,512),palette.data(),nullptr);
    auto layout=OBJSourceLayout::Decode(0,0,0,16);const u32 small=cache.Find(0,layout);
    std::vector<u32> original,after,largePixels;
    if(!cache.RequestReconstruction(small)||!ReadSource(context,cache,small,scale,original))return false;
    const auto output=cache.GetReconstructedInfo();layout.Width=layout.Height=extent;layout.Stride=extent>128?1024:512;
    const u32 large=cache.Find(0,layout);writable=false;
    if(!Check(large!=cache.NoSource&&!cache.RequestReconstruction(large),"large scratch must respect the write-completion boundary")||
       !Check(cache.RequestReconstruction(small),"unavailable large workspace disabled ordinary reconstruction"))return false;
    writable=true;
    if(!cache.RequestReconstruction(large)||!ReadSource(context,cache,large,scale,largePixels,extent)||
       !ReadSource(context,cache,small,scale,after)||!Check(original==after,"large workspace overwrote a pinned small product")||
       !Check(cache.GetReconstructedInfo().buffer==output.buffer&&cache.GetReconstructedInfo().range==output.range,"large scratch replaced or enlarged the output budget")||
       !Check(cache.GetReconstructionCount()==2,"scratch retry reran an already cached product"))return false;
    std::printf("Large OBJ scratch %ux: completion refusal/retry, ordinary product preservation and unchanged output budget passed\n",scale);
    return true;
}
}
int RunVulkanLargeOBJReconstructionTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-large-obj-reconstruction";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!LargeWorkspaceRollback(context,scale))return 1;
    for(u32 scale:{2u,4u})for(bool mask:{false,true})for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!SourceCases(context,scale,model,mask,true))return 1;
    return 0;
}

int RunVulkanWideOBJReconstructionTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-wide-obj-reconstruction";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!LargeWorkspaceRollback(context,scale,192))return 1;
    for(u32 scale:{2u,4u})for(bool mask:{false,true})for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,
        RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,
        RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!SourceCases(context,scale,model,mask,true,RendererSettings::AffineAlphaReconstruction::NNEDI3,192))return 1;
    return 0;
}

namespace {
bool PaletteRevisionReuse(const Vulkan::Context& context,u32 scale,bool large){
    u32 writes=0;VulkanOBJSources cache(context,[&]{++writes;return true;},scale,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true);
    std::vector<u8> bytes(256*1024,0x11);std::array<u16,256> palette{};
    cache.ObserveMemory(0,bytes.data(),bytes.size(),NonStupidBitField<1024>(0,512),palette.data(),nullptr);
    auto layout=OBJSourceLayout::Decode(0,0,0,16);if(large){layout.Width=layout.Height=128;layout.Stride=512;}
    u32 sources[2];std::vector<u32> products[2],after;
    for(u32 variant=0;variant<2;++variant){
        cache.BeginBatch(0);palette[1]=variant?0x7C00:31;cache.ObservePalettes(0,palette.data(),nullptr);
        sources[variant]=cache.Find(0,layout);if(!cache.RequestReconstruction(sources[variant])||
            !ReadSource(context,cache,sources[variant],scale,products[variant],large?128:64))return false;
        cache.PinRowSource(variant,sources[variant]);
    }
    if(!Check(sources[0]!=sources[1]&&products[0]!=products[1],"palette fixture must create two distinct source/products"))return false;
    const u32 before=writes;
    for(u32 repeat=0;repeat<256;++repeat){
        cache.BeginBatch(0);const u32 variant=repeat&1;palette[1]=variant?0x7C00:31;cache.ObservePalettes(0,palette.data(),nullptr);
        const u32 source=cache.Find(0,layout);
        if(!Check(source==sources[variant]&&cache.RequestReconstruction(source),"returning palette rebuilt an existing immutable source"))return false;
    }
    for(u32 variant=0;variant<2;++variant)if(!ReadSource(context,cache,sources[variant],scale,after,large?128:64)||
        !Check(after==products[variant],"revision reuse changed queued product bytes"))return false;
    if(!Check(writes==before&&cache.GetReconstructionCount()==2,"palette alternation performed new uploads, waits or reconstruction"))return false;
    std::printf("OBJ revision history %ux large=%u: 256 palette alternations reuse two exact immutable products without uploads or regeneration\n",scale,large);
    return true;
}
}
int RunVulkanArtworkRevisionReuseTests(){
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(bool large:{false,true})if(!PaletteRevisionReuse(context,scale,large))return 1;
    return 0;
}

int RunVulkanXBRZOBJMaskTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-xbrz-obj-masks";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(auto rgb:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3})
        if(!SourceCases(context,scale,rgb,true,false,RendererSettings::AffineAlphaReconstruction::XBRZ)||
           !SourceCases(context,scale,rgb,true,true,RendererSettings::AffineAlphaReconstruction::XBRZ)||
           !AssemblyRevisions(context,scale,rgb,true,RendererSettings::AffineAlphaReconstruction::XBRZ))return 1;
#ifdef OGLRENDERER_ENABLED
    u64 changed=0;
    for(u32 scale:{2u,4u}){
        if(!JoinedContourScene(context,scale,true,true,RendererSettings::AffineAlphaReconstruction::XBRZ))return 1;
        for(u32 kind=0;kind<4;++kind)if(!ContourScene(context,scale,kind,true,true,changed,true,RendererSettings::AffineAlphaReconstruction::XBRZ))return 1;
    }
    if(!Check(changed>0,"xBRZ masks must exercise enhanced sprite support"))return 1;
#endif
    return 0;
}

int RunVulkanSplineOBJMaskTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-spline-obj-masks";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})for(auto rgb:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::NNEDI3})
        if(!SourceCases(context,scale,rgb,true,false,RendererSettings::AffineAlphaReconstruction::Spline36)||
            !AssemblyRevisions(context,scale,rgb,true,RendererSettings::AffineAlphaReconstruction::Spline36))return 1;
    return 0;
}

int RunVulkanSimpleOBJMaskTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-simple-obj-masks";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(auto alpha:{RendererSettings::AffineAlphaReconstruction::NativeMask,RendererSettings::AffineAlphaReconstruction::Bilinear})
        for(u32 scale:{2u,4u})if(!SourceCases(context,scale,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,false,alpha)||
            !AssemblyRevisions(context,scale,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,alpha))return 1;
    return 0;
}

int RunVulkanPremultipliedOBJTests(bool strictBinary){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-premultiplied-obj";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,4u})if(!SourceCases(context,scale,RendererSettings::GLScaleAlgorithm::NNEDI3,true,false,
        RendererSettings::AffineAlphaReconstruction::NNEDI3,128,true,strictBinary)||
        !AssemblyRevisions(context,scale,RendererSettings::GLScaleAlgorithm::NNEDI3,true,RendererSettings::AffineAlphaReconstruction::NNEDI3,true,strictBinary))return 1;
    return 0;
}
