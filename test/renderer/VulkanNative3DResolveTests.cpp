// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanNative3DResolve.h"
#include "VulkanRasterFixture.h"
#include "VulkanArtworkReadback.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOpenGLContext>
#include <QOffscreenSurface>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif

using namespace melonDS;
namespace
{
bool Check(bool ok, const char* why)
{
    if (!ok) std::fprintf(stderr, "Native 3D resolve: %s\n", why);
    return ok;
}
struct Product
{
    VulkanNative3DResolve& Resolve;
    VulkanNative3DResolve::Settings Settings;
    bool Cached = false;
    void RecordUploads(VkCommandBuffer command)
    { if (Cached) Resolve.RecordIfChanged(command, Settings); else Resolve.Record(command, Settings); }
    VkDescriptorBufferInfo GetReconstructedInfo() const { return Resolve.GetInfo(); }
};

#ifdef OGLRENDERER_ENABLED
bool Reference(const std::vector<u32>& input, u32 scale, const VulkanNative3DResolve::Settings& settings,
               const QString& path, std::vector<u32>& output)
{
    QSurfaceFormat format; format.setVersion(4, 3); format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context; context.setFormat(format);
    if (!context.create()) return false;
    QOffscreenSurface surface; surface.setFormat(context.format()); surface.create();
    if (!context.makeCurrent(&surface)) return false;
    auto* gl = context.extraFunctions(); gl->initializeOpenGLFunctions();
    QFile file(path); if (!file.open(QIODevice::ReadOnly)) return false;
    auto code = file.readAll();
    const auto start = code.indexOf("#version"), end = code.indexOf('\n', start);
    const auto version = code.mid(start, end - start + 1);
    code.remove(start, version.size()); code.prepend(version);
    QOpenGLShaderProgram program;
    if (!program.addShaderFromSourceCode(QOpenGLShader::Vertex,
        "#version 140\nsmooth out vec4 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
        "fTexcoord=vec4(p*vec2(256,192),0,0);gl_Position=vec4(p*2.-1.,0,1);}") ||
        !program.addShaderFromSourceCode(QOpenGLShader::Fragment, code)) return false;
    using BindFrag = void(*)(GLuint, GLuint, const char*);
    auto bind = reinterpret_cast<BindFrag>(context.getProcAddress("glBindFragDataLocation"));
    if (!bind) return false;
    const char* names[] {"oVisualResolve", "oSemantics", "oCompositorInput"};
    for (u32 i = 0; i < 3; ++i) bind(program.programId(), i, names[i]);
    if (!program.link() || !program.bind()) return false;
    program.setUniformValue("Source3DTex", 0);
    program.setUniformValue("uFilterMode", int(settings.Filter));
    program.setUniformValue("uCoverageAware", bool(settings.CoverageAware));
    program.setUniformValue("uRepresentativeSemantics", bool(settings.Representative));
    program.setUniformValue("uSplitSemantics", bool(settings.Split));
    std::vector<u32> normalized(input.size());
    for (u32 i = 0; i < input.size(); ++i)
    {
        u32 word = 0;
        for (u32 c = 0; c < 4; ++c)
        {
            const u32 divisor = c == 3 ? 31 : 63;
            word |= ((((input[i] >> (c * 8)) & divisor) * 255 + divisor / 2) / divisor) << (c * 8);
        }
        normalized[i] = word;
    }
    GLuint textures[4], fb, vao;
    gl->glGenTextures(4, textures); gl->glGenFramebuffers(1, &fb); gl->glGenVertexArrays(1, &vao);
    for (u32 i = 0; i < 4; ++i)
    {
        gl->glActiveTexture(GL_TEXTURE0 + i); gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, i ? 256 : 256 * scale, i ? 192 : 192 * scale,
            0, GL_RGBA, GL_UNSIGNED_BYTE, i ? nullptr : normalized.data());
    }
    const GLenum targets[] {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
    gl->glBindFramebuffer(GL_FRAMEBUFFER, fb);
    for (u32 i = 0; i < 3; ++i)
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, targets[i], GL_TEXTURE_2D, textures[i + 1], 0);
    gl->glDrawBuffers(3, targets); gl->glBindVertexArray(vao); gl->glDisable(GL_DITHER);
    gl->glViewport(0, 0, 256, 192); gl->glDrawArrays(GL_TRIANGLES, 0, 3);
    std::vector<u32> plane(256 * 192); output.resize(plane.size() * 3);
    for (u32 i = 0; i < 3; ++i)
    {
        gl->glReadBuffer(targets[i]); gl->glReadPixels(0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, plane.data());
        for (u32 p = 0; p < plane.size(); ++p) output[p * 3 + i] = plane[p];
    }
    const bool ok = gl->glGetError() == GL_NO_ERROR;
    gl->glDeleteTextures(4, textures); gl->glDeleteFramebuffers(1, &fb); gl->glDeleteVertexArrays(1, &vao);
    return ok;
}
#endif

bool CachedProducts(const Vulkan::Context& context)
{
    TestScenes::RasterFixture raster(context),other(context);
    VulkanNative3DResolve cached(context),forced(context);
    if(!raster.Init(2,640,480)||!other.Init(2,640,480)||!cached.Init()||!forced.Init())return false;
    std::vector<u32> pixels(640*480);
    for(u32 y=0;y<480;++y)for(u32 x=0;x<640;++x)
        pixels[y*640+x]=((x+y)%3?0x1F000000u:0u)|((x*7+y)&63u)|(((y*11+x)&63u)<<8)|(((x*3+y*5)&63u)<<16);
    if(!raster.Paint(pixels)||!other.Paint(pixels))return false;
    auto source=raster.Raster;VkRect2D view{{16,12},{512,384}};
    Product a{cached,{},true},b{forced,{}};
    std::vector<u32> actual,expected;
    const auto compare=[&](bool hit){
        const auto before=cached.GetStats();
        if(!cached.SetSource(source,view)||!forced.SetSource(source,view)||
           !ReadReconstructedArtwork(context,a,0,256*192*3,actual)||
           !ReadReconstructedArtwork(context,b,0,256*192*3,expected))return false;
        const auto after=cached.GetStats();
        return Check(actual==expected,"cached visual/semantics/compositor differs from forced resolve")&&
            Check(after.Resolved==before.Resolved+!hit&&after.Reused==before.Reused+hit,"incorrect resolve reuse decision");
    };
    if(!compare(false)||!compare(true))return false;
    a.Settings.Filter=b.Settings.Filter=RendererSettings::FinalUpscale3DDownsampleFilter::Tent;
    if(!compare(false)||!compare(true))return false;
    a.Settings.CoverageAware=b.Settings.CoverageAware=0;if(!compare(false))return false;
    a.Settings.Representative=b.Settings.Representative=1;if(!compare(false))return false;
    a.Settings.Split=b.Settings.Split=0;if(!compare(false))return false;
    ++view.offset.x;if(!compare(false))return false;
    ++view.offset.y;if(!compare(false))return false;
    view.extent={256,192};if(!compare(false))return false;
    // Invalid admission must leave the last valid source/product usable.
    if(!Check(!cached.SetSource(source,{{-1,0},view.extent}),"invalid source accepted")||!compare(true))return false;
    std::fill(pixels.begin(),pixels.end(),0x10082C38u);
    if(!raster.Paint(pixels))return false;source=raster.Raster;
    if(!compare(false)||!compare(true))return false;
    // A producer without a revision is always conservative, even at one handle.
    source.Revision=0;if(!compare(false)||!compare(false))return false;
    source=other.Raster;
    if(!compare(false)||!compare(true))return false;
    cached.Invalidate();if(!compare(false))return false;
    std::puts("Native resolve reuse: exact three-plane forced reference; source revision/view/rectangle/settings, unversioned input and invalidation dependencies passed");
    return true;
}

bool CroppedSource(const Vulkan::Context& context,u32 scale)
{
    TestScenes::RasterFixture center(context),wide(context);
    VulkanNative3DResolve ordinary(context),cropped(context);
    const u32 width=256*scale,height=192*scale,wideWidth=320*scale+2,wideHeight=240*scale+2;
    const u32 ox=32*scale+1,oy=24*scale+1;
    if(!center.Init(scale)||!wide.Init(scale,wideWidth,wideHeight)||!ordinary.Init()||!cropped.Init())return false;
    std::vector<u32> pixels(width*height),margins(wideWidth*wideHeight,0x1F003F00u);
    for(u32 y=0;y<height;++y)for(u32 x=0;x<width;++x){
        const u32 p=((x*13+y*7)&63u)|(((x*3+y*11)&63u)<<8)|(((x*17+y*5)&63u)<<16)|(((x+y)%5?31u:0u)<<24);
        pixels[y*width+x]=margins[(y+oy)*wideWidth+x+ox]=p;
    }
    if(!center.Paint(pixels)||!wide.Paint(margins)||!ordinary.SetSource(center.Raster)||
       !cropped.SetSource(wide.Raster,{{s32(ox),s32(oy)},{width,height}}))return false;
    if(!Check(!cropped.SetSource(wide.Raster)&&
       !cropped.SetSource(wide.Raster,{{-1,0},{width,height}})&&
       !cropped.SetSource(wide.Raster,{{s32(wideWidth),0},{width,height}})&&
       !cropped.SetSource(wide.Raster,{{0,0},{width+1,height}}),"invalid center views must retain the valid source"))return false;
    u32 cases=0;std::vector<u32> expected,actual;
    for(u32 filter=0;filter<3;++filter)for(u32 flags=0;flags<8;++flags){
        const VulkanNative3DResolve::Settings settings{RendererSettings::FinalUpscale3DDownsampleFilter(filter),flags&1,(flags>>1)&1,(flags>>2)&1};
        Product a{ordinary,settings},b{cropped,settings};
        if(!ReadReconstructedArtwork(context,a,0,256*192*3,expected)||
           !ReadReconstructedArtwork(context,b,0,256*192*3,actual)||
           !Check(actual==expected,"wide raster margin changes native-center resolve products"))return false;
        ++cases;
    }
    for(u32 y=0;y<wideHeight;++y)for(u32 x=0;x<wideWidth;++x)
        if(x<ox||x>=ox+width||y<oy||y>=oy+height)margins[y*wideWidth+x]=0x0000003Fu;
    Product product{cropped,{RendererSettings::FinalUpscale3DDownsampleFilter::Tent,1,1,1}};
    if(!wide.Paint(margins)||!ReadReconstructedArtwork(context,product,0,256*192*3,actual)||
       !Check(actual==expected,"tent taps leak changing margin color/alpha into the native center"))return false;
    std::printf("Native-center resolve %ux: %u exact cropped/standalone cases, odd origin, changing margins, rejected-view retention\n",scale,cases);
    return true;
}
bool Cases(const Vulkan::Context& context, u32 scale, bool strict)
{
    TestScenes::RasterFixture raster(context);
    VulkanNative3DResolve resolve(context);
    if (!raster.Init(scale) || !resolve.Init() || !resolve.SetSource(raster.Raster)) return false;
    auto invalid = raster.Raster; invalid.Extent.width += 1;
    if (!Check(!resolve.SetSource(invalid) && !resolve.SetSource({}), "invalid raster admission")) return false;
    std::vector<u32> pixels(256 * 192 * scale * scale);
    for (u32 y = 0; y < 192 * scale; ++y) for (u32 x = 0; x < 256 * scale; ++x)
    {
        const u32 alpha = x < 32 * scale ? 0 : x < 64 * scale ? 31 : (x * 13 + y * 7) & 31;
        pixels[y * 256 * scale + x] = ((x * 17 + y * 11) & 63) | (((y * 23) & 63) << 8) |
            (((x * 7 + y) & 63) << 16) | (alpha << 24);
    }
    if (!raster.Paint(pixels)) return false;
    u32 maxByte = 0, maxCode = 0, cases = 0; u64 differing = 0;
    // The completed-screen comparison uses an actual point-sampled cell center,
    // independent of all visual/semantic downsample preferences.
    Product center{resolve,{}};center.Settings.NativeCenter=1;
    center.Settings.Representative=1;center.Settings.CoverageAware=0;center.Settings.Split=0;
    std::vector<u32> centered;
    if(!ReadReconstructedArtwork(context,center,0,256*192*3,centered))return false;
    for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x){
        const u32 raw=pixels[(y*scale+scale/2)*256*scale+x*scale+scale/2];
        u32 rgba=0;for(u32 c=0;c<4;++c){const u32 maximum=c==3?31u:63u;
            rgba|=(((((raw>>(c*8))&maximum)*255u+maximum/2)/maximum)<<(c*8));}
        const u32 alpha=rgba>>24,presence=alpha?255u:0u,index=(y*256+x)*3;
        if(!Check(centered[index]==((rgba&0x00FFFFFFu)|(presence<<24))&&
            centered[index+1]==(presence|(alpha<<8)|(presence<<16)|(alpha<<24))&&centered[index+2]==rgba,
            "native-center comparison differs from the independent point source"))return false;
    }
    for (u32 filter = 0; filter < 3; ++filter) for (u32 flags = 0; flags < 8; ++flags)
    {
        ++cases;
        Product product {resolve, {RendererSettings::FinalUpscale3DDownsampleFilter(filter),
            flags & 1, (flags >> 1) & 1, (flags >> 2) & 1}};
        std::vector<u32> actual;
        if (!ReadReconstructedArtwork(context, product, 0, 256 * 192 * 3, actual)) return false;
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> expected, frozen;
        if (!Reference(pixels, scale, product.Settings, QStringLiteral(VULKAN_TEST_SHADER_DIR) + "/2DNative3DResolveFS.glsl", expected) ||
            !Reference(pixels, scale, product.Settings, QStringLiteral(VULKAN_TEST_SHADER_DIR) +
                "/../../test/renderer/reference/2DNative3DResolveFS-before-vulkan.glsl", frozen)) return false;
        if (!Check(expected == frozen, "shared wrapper changes the frozen GL resolve")) return false;
        for (u32 p = 0; p < actual.size(); ++p) for (u32 c = 0; c < 4; ++c)
        {
            const int a = (actual[p] >> (c * 8)) & 255, b = (expected[p] >> (c * 8)) & 255;
            maxByte = std::max(maxByte, u32(std::abs(a - b)));
            maxCode = std::max(maxCode, u32(std::abs((a >> (c == 3 ? 3 : 2)) - (b >> (c == 3 ? 3 : 2)))));
            differing += a != b;
            const bool semanticPresence = p % 3 == 1 && c == 2;
            const bool accepted = strict || scale == 1 || semanticPresence ? a == b : std::abs(a - b) <= 1;
            if (!Check(accepted, "Vulkan resolve bytes differ from GL contract"))
            { std::fprintf(stderr, "scale=%u filter=%u flags=%u word=%u channel=%u actual=%d GL=%d\n", scale, filter, flags, p, c, a, b); return false; }
        }
#else
        // Exact endpoints are independent of interpolation arithmetic.
        for (u32 y = 0; y < 192; ++y)
            if (!Check((actual[(y * 256 + 40) * 3 + 1] >> 16 & 255) == 255 &&
                (actual[(y * 256 + 16) * 3 + 1] >> 16 & 255) == 0,
                "opaque/empty source loses exact semantic presence")) return false;
#endif
    }
    std::printf("Native 3D resolve %ux: %u qualified cases, coverage/representative/split; maxByte=%u maxCode=%u changed=%llu\n",
        scale, cases, maxByte, maxCode, (unsigned long long)differing);
    return true;
}
}

int RunVulkanNative3DResolveTests(bool strict)
{
#ifdef OGLRENDERER_ENABLED
    int argc = 1; char name[] = "native-3d-resolve"; char* argv[] {name, nullptr}; QGuiApplication app(argc, argv);
#endif
    Vulkan::Context context; if (!context.Init()) return 77;
    if (!CachedProducts(context)) return 1;
    for (u32 scale = 1; scale <= RendererSettings::MaxVulkanRasterScale; ++scale)
        if (!Cases(context, scale, strict)||!CroppedSource(context,scale)) return 1;
    return 0;
}
