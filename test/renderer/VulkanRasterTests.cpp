// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <vector>

#include "GPU3D_Vulkan.h"
#include "GPU_Soft.h"
#include "VulkanScanoutProbe.h"
#include "VulkanScanoutOBJ.h"
#include "BitmapRowSampling.h"
#include "TiledBGSourceLayout.h"
#include "GPU_ColorOp.h"
#include "DisplayCaptureLayout.h"
#include "VulkanFinalUpscale.h"
#include "VulkanFilterInput.h"
#include "NDS.h"
#include "SSAOTestScene.h"
#include "SSAODepth.h"
#include "WideMelon.h"
#include "DirectBitmapColor.h"
#include "LayerCompositionRules.h"
#include "TiledBGArtworkSnapshot.h"
#include "PixelCenterSampling.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif

#ifdef OGLRENDERER_ENABLED
#include <QFile>
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif


using namespace melonDS;
using TestScenes::SetTriangle;
#include "BitmapArtworkGLReference.h"

bool RunVulkanArtCNNChecks(const Vulkan::Context& context, const std::vector<u32>& pattern, bool highResolution);
bool RunVulkanCuNNyChecks(const Vulkan::Context& context, const std::vector<u32>& pattern, bool highResolution);
bool RunVulkanHighResolutionLayerChecks(const Vulkan::Context& context);
bool RunVulkanHighResolutionLayerModelChecks(const Vulkan::Context& context);

namespace
{

bool Check(bool condition, const char* message)
{
    if (!condition)
        std::fprintf(stderr, "Vulkan raster: %s\n", message);
    return condition;
}


#ifdef OGLRENDERER_ENABLED
bool CompareXbrzWithOpenGL(const std::vector<u32>& native, const u32* vulkan, int scale)
{
    QSurfaceFormat format;
    format.setVersion(3, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;
    context.setFormat(format);
    if (!context.create())
        return true; // The standalone Vulkan checks still run on Vulkan-only hosts.
    QOffscreenSurface surface;
    surface.setFormat(context.format());
    surface.create();
    if (!context.makeCurrent(&surface))
        return true;
    auto* gl = context.extraFunctions();
    gl->initializeOpenGLFunctions();

    const auto compile = [](QOpenGLShaderProgram& program, const char* fileName)
    {
        QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR) + '/' + fileName);
        if (!file.open(QIODevice::ReadOnly))
            return false;
        auto shader = file.readAll();
        const auto start = shader.indexOf("#version");
        const auto end = shader.indexOf('\n', start);
        if (start < 0 || end < 0)
            return false;
        const auto directive = shader.mid(start, end - start + 1);
        shader.remove(start, directive.size());
        shader.prepend(directive);
        return program.addShaderFromSourceCode(QOpenGLShader::Vertex,
            "#version 140\nsmooth out vec2 fTexcoord; void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
            "fTexcoord=p;gl_Position=vec4(p*2.-1.,0,1);}") &&
            program.addShaderFromSourceCode(QOpenGLShader::Fragment, shader) && program.link();
    };
    QOpenGLShaderProgram preprocess;
    QOpenGLShaderProgram xbrz;
    if (!Check(compile(preprocess, "2DXBRZ_PreprocessFS.glsl") && compile(xbrz, "2DXBRZ_FreescaleFS.glsl"),
               "OpenGL xBRZ parity shaders compile"))
        return false;

    const int width = 256 * scale;
    const int height = 192 * scale;
    GLuint fb, vao, textures[3];
    gl->glGenFramebuffers(1, &fb);
    gl->glGenVertexArrays(1, &vao);
    gl->glGenTextures(3, textures);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, fb);
    gl->glBindVertexArray(vao);
    gl->glDisable(GL_DITHER);
    for (int i = 0; i < 3; ++i)
    {
        gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, i == 2 ? width : 256, i == 2 ? height : 192,
                         0, GL_BGRA, GL_UNSIGNED_BYTE, i == 0 ? native.data() : nullptr);
    }
    const auto draw = [&](QOpenGLShaderProgram& shader, int target, int width, int height)
    {
        shader.bind();
        shader.setUniformValue("Source", 0);
        gl->glActiveTexture(GL_TEXTURE0);
        gl->glBindTexture(GL_TEXTURE_2D, textures[0]);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[target], 0);
        gl->glViewport(0, 0, width, height);
        gl->glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    draw(preprocess, 1, 256, 192);
    xbrz.bind();
    xbrz.setUniformValue("InfoTex", 1);
    xbrz.setUniformValue("uOutputSize", float(width), float(height));
    xbrz.setUniformValue("uBilinearAlpha", 0);
    gl->glActiveTexture(GL_TEXTURE1);
    gl->glBindTexture(GL_TEXTURE_2D, textures[1]);
    draw(xbrz, 2, width, height);

    std::vector<u32> pixels(width * height);
    gl->glReadPixels(0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, pixels.data());
    gl->glDeleteTextures(3, textures);
    gl->glDeleteVertexArrays(1, &vao);
    gl->glDeleteFramebuffers(1, &fb);
    for (u32 i = 0; i < pixels.size(); ++i)
        for (u32 shift = 0; shift < 32; shift += 8)
            if (std::abs(int((pixels[i] >> shift) & 255) - int((vulkan[i] >> shift) & 255)) > 1)
                return Check(false, "xBRZ kernels agree within one channel level on identical native inputs");
    return true;
}

bool CompareNNEDI3WithOpenGL(const std::vector<u32>& native, const u32* vulkan, int scale)
{
    QSurfaceFormat format;
    format.setVersion(4, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;
    context.setFormat(format);
    QOffscreenSurface surface;
    if (!context.create())
    {
        std::puts("NNEDI3 OpenGL comparison skipped: no compute context");
        return true;
    }
    surface.setFormat(context.format());
    surface.create();
    if (!context.makeCurrent(&surface))
        return Check(false, "NNEDI3 reference context becomes current");
    auto* gl = context.extraFunctions();
    gl->initializeOpenGLFunctions();
    const auto source = [](const char* name)
    {
        QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR) + '/' + name);
        if (!file.open(QIODevice::ReadOnly)) return QByteArray {};
        auto shader = file.readAll();
        const auto start = shader.indexOf("#version");
        const auto end = shader.indexOf('\n', start);
        if (start < 0 || end < 0) return QByteArray {};
        const auto directive = shader.mid(start, end - start + 1);
        shader.remove(start, directive.size());
        shader.prepend(directive);
        return shader;
    };
    QOpenGLShaderProgram vertical, horizontal, resolve;
    if (!Check(vertical.addShaderFromSourceCode(QOpenGLShader::Compute, source("2DNNEDI3_VerticalCS.glsl")) &&
               vertical.link() &&
               horizontal.addShaderFromSourceCode(QOpenGLShader::Compute, source("2DNNEDI3_HorizontalCS.glsl")) &&
               horizontal.link() &&
               resolve.addShaderFromSourceCode(QOpenGLShader::Vertex,
                   "#version 140\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
                   "gl_Position=vec4(p*2.-1.,0,1);}") &&
               resolve.addShaderFromSourceCode(QOpenGLShader::Fragment, source("2DSpline36FS.glsl")) &&
               resolve.link(), "OpenGL NNEDI3 reference kernels compile"))
        return false;

    const int width = 256 * scale, height = 192 * scale;
    GLuint textures[6], framebuffer, vao;
    gl->glGenTextures(6, textures);
    gl->glGenFramebuffers(1, &framebuffer);
    gl->glGenVertexArrays(1, &vao);
    constexpr int widths[] = {256, 256, 512, 512, 1024};
    constexpr int heights[] = {192, 384, 384, 768, 768};
    for (int i = 0; i < 6; ++i)
    {
        gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, i == 0 || i == 5 ? GL_RGBA8 : GL_RGBA16F,
                         i == 5 ? width : widths[i], i == 5 ? height : heights[i], 0,
                         GL_BGRA, GL_UNSIGNED_BYTE, i == 0 ? native.data() : nullptr);
    }
    for (int pass = 0; pass < (scale >= 4 ? 4 : 2); ++pass)
    {
        auto& shader = pass & 1 ? horizontal : vertical;
        shader.bind();
        shader.setUniformValue("Source", 0);
        gl->glUniform2i(shader.uniformLocation("uSrcSize"), widths[pass], heights[pass]);
        gl->glUniform2i(shader.uniformLocation("uWorkOrigin"), 0, 0);
        shader.setUniformValue("uPredictAlpha", 0);
        shader.setUniformValue("uAlphaOnly", 0);
        shader.setUniformValue("uBoundedCoverageAlpha", 0);
        shader.setUniformValue("uPremultiplyInput", 0);
        gl->glActiveTexture(GL_TEXTURE0);
        gl->glBindTexture(GL_TEXTURE_2D, textures[pass]);
        gl->glBindImageTexture(0, textures[pass + 1], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        gl->glDispatchCompute((widths[pass] + 7) / 8, (heights[pass] + 7) / 8, 1);
        gl->glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    resolve.bind();
    resolve.setUniformValue("Source", 0);
    resolve.setUniformValue("uOutputSize", float(width), float(height));
    const float shift = scale >= 4 ? -1.5f : -0.5f;
    resolve.setUniformValue("uSourceShift", shift, shift);
    gl->glActiveTexture(GL_TEXTURE0);
    gl->glBindTexture(GL_TEXTURE_2D, textures[scale >= 4 ? 4 : 2]);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[5], 0);
    gl->glBindVertexArray(vao);
    gl->glDisable(GL_DITHER);
    gl->glViewport(0, 0, width, height);
    gl->glDrawArrays(GL_TRIANGLES, 0, 3);
    std::vector<u32> pixels(width * height);
    gl->glReadPixels(0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, pixels.data());
    gl->glDeleteVertexArrays(1, &vao);
    gl->glDeleteFramebuffers(1, &framebuffer);
    gl->glDeleteTextures(6, textures);
    u32 largest = 0, different = 0;
    for (u32 i = 0; i < pixels.size(); ++i)
        for (u32 shift = 0; shift < 32; shift += 8)
        {
            const u32 delta = std::abs(int((pixels[i] >> shift) & 255) - int((vulkan[i] >> shift) & 255));
            largest = std::max(largest, delta);
            different += delta > 1;
        }
    std::printf("NNEDI3 parity %dx: max channel delta %u, channels outside tolerance %u\n", scale, largest, different);
    return Check(different == 0, "NNEDI3 agrees with OpenGL within one channel level on identical native inputs");
}

#endif




bool TestDisplayCapture()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!Check(renderer != nullptr, "display capture renderer initializes"))
        return false;

    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    SetTriangle(gpu.GPU3D, triangle, vertices);
    gpu.ScreensEnabled = true;
    gpu.ScreenSwap = true;
    gpu.GPU2D_A.Enabled = true;
    gpu.GPU2D_B.Enabled = true;
    gpu.MapVRAM_AB(0, 0x80);
    gpu.MapVRAM_AB(1, 0x80);

    constexpr u32 full3D = (3u << 20) | (1u << 24);
    constexpr u32 vramDisplay = 2u << 16;
    const auto capture = [&](u32 control)
    {
        gpu.CaptureCnt = control | (1u << 31);
        gpu.StartScanline(0);
        nds->CancelEvent(Event_LCD);
        for (u32 line = 0; line < 192; ++line)
        {
            gpu.VCount = line;
            renderer->DrawSprites(line);
            renderer->DrawScanline(line);
        }
        gpu.StartScanline(192);
        nds->CancelEvent(Event_LCD);
        renderer->SwapBuffers();
        renderer->SyncVRAMCapture((control >> 16) & 3, 0, 3, true, false);
    };
    const auto readBank = [&](WholeScene2DDebugView view, int& w, int& h, std::vector<u32>& out)
    {
        return renderer->ReadWholeScene2DDebugView(0, view, w, h, out, nullptr, nullptr);
    };

    renderer->Start3DRendering();
    capture(full3D);
    std::vector<u8> guest(256 * 192 * sizeof(u16));
    std::memcpy(guest.data(), gpu.VRAM_A, guest.size());

    RendererSettings settings {};
    settings.ScaleFactor = 2;
    settings.VulkanHighResolutionCapture = true;
    int width = 0, height = 0;
    std::vector<u32> bankA;
    constexpr auto viewA = WholeScene2DDebugView::CaptureOutput256Bank0;
    constexpr auto viewB = WholeScene2DDebugView::CaptureOutput256Bank1;
    constexpr u32 opaqueRed = 0xFF0000FF;
    for (bool hires : {false, true})
    {
        settings.HiresCoordinates = hires;
        renderer->SetRenderSettings(settings);
        SetTriangle(gpu.GPU3D, triangle, vertices);
        renderer->Start3DRendering();
        capture(full3D);

        if (!Check(std::memcmp(guest.data(), gpu.VRAM_A, guest.size()) == 0, "scaled capture leaves guest VRAM pixel-identical") ||
            !Check(readBank(viewA, width, height, bankA) && width == 512 && height == 384,
                   "scaled 3D capture is published for a completed bank") ||
            !Check(bankA[80 * width + 40] == (hires ? 0u : opaqueRed),
                   hires ? "fractional 3D edge excludes the marked pixel" : "integer 3D edge covers the marked pixel") ||
            !Check(bankA[80 * width + 60] == opaqueRed, "triangle interior stays opaque red"))
            return false;
    }

    // Two captured backgrounds and live 3D must remain distinct operands.
    // Shift their edges in opposite directions so native-pixel ownership
    // cannot stand in for the enhanced coverage of either background.
    gpu.MapVRAM_AB(0,0x81);
    auto& engine=gpu.GPU2D_A;
    engine.DispCnt=(1u<<16)|5|8;engine.LayerEnable=13;
    engine.BGCnt[0]=1;engine.BGCnt[2]=0x4084;engine.BGCnt[3]=0x4086;
    engine.BlendCnt=4|(1u<<8)|(1u<<6);engine.EVA=engine.EVB=8;
    for(u32 i=0;i<2;++i){engine.BGXRefInternal[i]=(i?-8:8)*256;engine.BGYRefInternal[i]=40*256;
        engine.BGRotA[i]=engine.BGRotD[i]=256;engine.BGRotB[i]=engine.BGRotC[i]=0;}
    for(auto& vertex:vertices){vertex.FinalColor[0]=0;vertex.FinalColor[2]=511;}
    renderer->Start3DRendering();gpu.VCount=40;renderer->DrawSprites(40);renderer->DrawScanline(40);renderer->SwapBuffers();
    {
        void *top,*bottom;
        if(!Check(renderer->GetPresentationFramebuffers(&top,&bottom,width,height),"combined enhanced BG/3D output exists"))return false;
        const auto* output=static_cast<const u32*>(top)+80*width;
        for(int x=0;x<width;++x)
        {
            const bool front=x+16<width&&(bankA[80*width+x+16]>>24);
            const bool live=(bankA[80*width+x]>>24)!=0;
            const bool rear=x>=16&&(bankA[80*width+x-16]>>24);
            const u32 expected=front?(live?0xFF820082u:0xFFFF0000u):live?0xFF0000FFu:rear?0xFFFF0000u:0xFF000000u;
            if(output[x]!=expected){std::fprintf(stderr,"combined x=%d actual=%08x expected=%08x\n",x,output[x],expected);return false;}
        }
        renderer->GetFramebuffers(&top,&bottom);
        const std::vector<u32> native(static_cast<u32*>(top)+40*256,static_cast<u32*>(top)+41*256);
        renderer->DrawSprites(40); renderer->DrawScanline(40);renderer->SwapBuffers();renderer->GetFramebuffers(&top,&bottom);
        if(!Check(std::equal(native.begin(),native.end(),static_cast<u32*>(top)+40*256),"combined recording preserves native pixels")||
            !Check(std::memcmp(guest.data(),gpu.VRAM_A,guest.size())==0,"combined presentation preserves guest capture bytes"))return false;
    }
    for(auto& vertex:vertices){vertex.FinalColor[0]=511;vertex.FinalColor[2]=0;}
    engine.BlendCnt=0;
    // Restore the original capture-only fixture and its retained red product
    // before the independent single-layer/copy-provenance checks below.
    renderer->SetRenderSettings(settings);
    gpu.MapVRAM_AB(0,0x80);renderer->Start3DRendering();capture(full3D);

    // Turn the captured bitmap by 90 degrees. The fractional vertical
    // screen position now advances along the source's horizontal edge.
    gpu.MapVRAM_AB(0, 0x81);
    gpu.GPU2D_A.DispCnt = (1u << 16) | 5;
    gpu.GPU2D_A.LayerEnable = 4;
    gpu.GPU2D_A.BGCnt[2] = 0x4084;
    gpu.GPU2D_A.BGXRefInternal[0] = 20 << 8;
    gpu.GPU2D_A.BGYRefInternal[0] = 80 << 8;
    gpu.GPU2D_A.BGRotA[0] = 0;
    gpu.GPU2D_A.BGRotB[0] = 256;
    gpu.GPU2D_A.BGRotC[0] = -256;
    gpu.GPU2D_A.BGRotD[0] = 0;
    gpu.GPU2D_A.BlendCnt = (2u << 6) | (1u << 2);
    gpu.GPU2D_A.EVY = 8;
    gpu.VCount = 40;
    renderer->DrawScanline(40);
    renderer->SwapBuffers();
    {
        void* top;
        void* bottom;
        if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) && width == 512,
                   "isolated affine bitmap uses the tracked capture"))
            return false;
        const auto* screen = static_cast<const u32*>(top);
        if (!Check(screen[80 * width + 40] == 0xFF000000 && screen[81 * width + 40] == 0xFFFF8282,
                   "affine capture preserves the rotated subpixel edge and bitmap brightness"))
            return false;
    }
    // The same physical texels can be addressed with a different bitmap
    // stride. Row 20 of a 512-wide BG starts at row 40 of a 256-wide capture.
    gpu.GPU2D_A.BGCnt[2] = 0x8084;
    gpu.GPU2D_A.BGXRefInternal[0] = 0;
    gpu.GPU2D_A.BGYRefInternal[0] = 20 << 8;
    gpu.GPU2D_A.BGRotA[0] = 256;
    gpu.GPU2D_A.BGRotB[0] = 0;
    gpu.GPU2D_A.BGRotC[0] = 0;
    gpu.GPU2D_A.BGRotD[0] = 256;
    gpu.GPU2D_A.BlendCnt = 0;
    gpu.VCount = 20;
    renderer->DrawScanline(20);
    renderer->SwapBuffers();
    {
        void* top;
        void* bottom;
        if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height),
                   "wider bitmap reinterprets retained physical capture texels"))
            return false;
        const auto* pixels = static_cast<const u32*>(top) + 40 * width;
        if (!Check(pixels[40] == 0xFF000000 && pixels[41] == 0xFFFF0000,
                   "bitmap stride changes preserve the captured subpixel edge"))
            return false;
    }

    gpu.GPU2D_A.DispCnt |= 1u << 13;
    gpu.GPU2D_A.Win0Coords[0] = 20;
    gpu.GPU2D_A.Win0Coords[1] = 21;
    gpu.GPU2D_A.Win0Active = 1;
    gpu.GPU2D_A.WinCnt[0] = 4;
    gpu.GPU2D_A.WinCnt[2] = 0x20;
    gpu.GPU2D_A.BlendCnt = (2u << 6) | 0x24;
    renderer->DrawScanline(20);
    renderer->SwapBuffers();
    {
        void* top;
        void* bottom;
        if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height),
                   "windowed affine bitmap uses the retained capture"))
            return false;
        const auto* pixels = static_cast<const u32*>(top) + 40 * width;
        if (!Check(pixels[40] == 0xFF000000 && pixels[41] == 0xFFFF0000 &&
                   pixels[44] == 0xFF828282,
                   "bitmap windows preserve subpixel coverage and independent effect permission"))
            return false;
    }

    // Windows independently mask OBJ visibility and color effects. A clear
    // subpixel inside the window must retain its unbrightened backdrop.
    gpu.MapVRAM_AB(0, 0x82);
    gpu.GPU2D_A.DispCnt = (1u << 16) | 0x3020;
    gpu.GPU2D_A.LayerEnable = 16;
    gpu.GPU2D_A.OBJEnable = true;
    gpu.GPU2D_A.BlendCnt = (2u << 6) | 0x30;
    gpu.GPU2D_A.EVY = 8;
    gpu.GPU2D_A.Win0Coords[0] = 20;
    gpu.GPU2D_A.Win0Coords[1] = 21;
    gpu.GPU2D_A.Win0Active = 1;
    gpu.GPU2D_A.WinCnt[0] = 0x10;
    gpu.GPU2D_A.WinCnt[2] = 0x20;
    {
        auto* objects = reinterpret_cast<u16*>(gpu.OAM);
        for (int sprite = 0; sprite < 128; ++sprite)
            objects[sprite * 4] = 0x0200;
        objects[0] = 40 | 0x0C00;
        objects[1] = 16;
        objects[2] = 162 | 0xF000;
        gpu.VCount = 40;
        renderer->DrawSprites(40);
        renderer->DrawScanline(40);
        renderer->SwapBuffers();
        void* top;
        void* bottom;
        if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height),
                   "windowed bitmap OBJ uses the retained capture"))
            return false;
        const auto* pixels = static_cast<const u32*>(top) + 80 * width;
        if (!Check(pixels[40] == 0xFF000000 && pixels[41] == 0xFFFF0000 &&
                   pixels[44] == 0xFF828282,
                   "windowed capture OBJ preserves visibility and backdrop effect permission"))
            return false;
    }
    // Unit affine matrices preserve texel identity while rotating or
    // reflecting the captured subpixel samples inside each texel.
    gpu.GPU2D_A.DispCnt = (1u << 16) | 0x1020;
    gpu.GPU2D_A.BlendCnt = 0;
    {
        auto* objects = reinterpret_cast<u16*>(gpu.OAM);
        objects[0] = 40 | 0x0D00;
        objects[1] = 16;
        objects[2] = 162 | 0xF000;
        constexpr s16 transforms[][4] = {
            {256, 0, 0, 256}, {-256, 0, 0, 256},
            {256, 0, 0, -256}, {-256, 0, 0, -256},
            {0, 256, 256, 0}, {0, -256, 256, 0},
            {0, 256, -256, 0}, {0, -256, -256, 0},
            {128, 0, 0, 128}, {384, 0, 0, 192},
            {256, 128, 0, 256}, {181, -181, 181, 181},
            {-192, 64, 128, 320}, {0, 0, 0, 0},
        };
        for (const auto& transform : transforms)
        {
            for (int i = 0; i < 4; ++i)
                objects[3 + i * 4] = transform[i];
            for (u32 y = 40; y < 48; ++y)
            {
                gpu.VCount = y;
                renderer->DrawSprites(y);
                renderer->DrawScanline(y);
            }
            renderer->SwapBuffers();
            void* top;
            void* bottom;
            if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height),
                       "orthogonal bitmap OBJ retains the scaled capture"))
                return false;
            const auto* pixels = static_cast<const u32*>(top);
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x)
                {
                    const int sx = (transform[0] * (2 * x + 1 - 16) +
                                    transform[1] * (2 * y + 1 - 16) + 4096) >> 9;
                    const int sy = (transform[2] * (2 * x + 1 - 16) +
                                    transform[3] * (2 * y + 1 - 16) + 4096) >> 9;
                    const u32 expected = sx >= 0 && sy >= 0 && sx < 16 && sy < 16 &&
                        (bankA[(80 + sy) * width + 32 + sx] >> 24)
                        ? 0xFFFF0000 : 0xFF000000;
                    if (!Check(pixels[(80 + y) * width + 32 + x] == expected,
                               "affine OBJ transform preserves every captured subpixel"))
                        return false;
                }
        }
        if (!Check(DisplayCaptureSpritePixel::ExactAffineTransform(128, 0, 0, 256) == 0 &&
                   DisplayCaptureSpritePixel::ExactAffineTransform(256, 256, 0, 256) == 0,
                   "legacy texel-preserving shortcut excludes non-unit transforms"))
            return false;
    }

    // Keep the bitmap's fractional edge under an ordinary semitransparent
    // OBJ, then put the bitmap on top with a different effect weight.
    gpu.MapVRAM_AB(0, 0x81);
    gpu.MapVRAM_AB(1, 0x82);
    gpu.GPU2D_A.DispCnt = (1u << 16) | 0x1005;
    gpu.GPU2D_A.LayerEnable = 20;
    gpu.GPU2D_A.BGCnt[2] = 0x4085;
    gpu.GPU2D_A.BGYRefInternal[0] = 40 << 8;
    gpu.GPU2D_A.BlendCnt = 1u << 10;
    gpu.GPU2D_A.EVA = 8;
    gpu.GPU2D_A.EVB = 8;
    {
        auto* colors = reinterpret_cast<u16*>(gpu.Palette);
        colors[0] = 0x7C00;
        colors[0x101] = 0x03E0;
        auto* objects = reinterpret_cast<u16*>(gpu.OAM);
        objects[0] = 40 | 0x0400;
        objects[1] = 20;
        objects[2] = 1u << 10; // Equal priority puts OBJ above BG.
        std::memset(gpu.VRAM_B, 0x11, 32);
        gpu.VRAMDirty[1][0] = true;
        const auto checkComposition = [&](u32 covered)
        {
            gpu.VCount = 40;
            renderer->DrawSprites(40);
            renderer->DrawScanline(40);
            renderer->SwapBuffers();
            void* top;
            void* bottom;
            if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height),
                       "layered bitmap uses its retained capture"))
                return false;
            const auto* pixels = static_cast<const u32*>(top) + 80 * width;
            if (!Check(pixels[40] == 0xFF00FB00 && pixels[41] == covered,
                       "bitmap and OBJ layer order preserve coverage and effect operands"))
                return false;
            renderer->GetFramebuffers(&top, &bottom);
            const auto* native = static_cast<const u32*>(top) + 40 * 256;
            const std::vector<u32> reference(native, native + 256);
            renderer->DrawSprites(40); renderer->DrawScanline(40);
            renderer->SwapBuffers();
            renderer->GetFramebuffers(&top, &bottom);
            native = static_cast<const u32*>(top) + 40 * 256;
            return Check(std::equal(reference.begin(), reference.end(), native),
                         "layer recipe recording preserves the ordinary native framebuffer");
        };
        if (!checkComposition(0xFF827D00))
            return false;
        objects[2] = 2u << 10;
        gpu.GPU2D_A.BlendCnt = (1u << 6) | (1u << 2) | (1u << 12);
        gpu.GPU2D_A.EVA = 4;
        gpu.GPU2D_A.EVB = 12;
        if (!checkComposition(0xFF41BE00))
            return false;
    }
    gpu.GPU2D_A.OBJEnable = false;
    gpu.GPU2D_A.LayerEnable = 0;
    gpu.GPU2D_A.BlendCnt = 0;
    gpu.MapVRAM_AB(0, 0x80);
    gpu.MapVRAM_AB(1, 0x80);

    // A source-B copy and a same-bank feedback capture keep their 2x source.
    gpu.GPU2D_A.DispCnt = vramDisplay;
    capture((3u << 20) | (1u << 16) | (1u << 29));
    std::vector<u32> bankB;
    if (!Check(readBank(viewB, width, height, bankB) && bankB == bankA,
               "cross-bank source B retains the scaled samples") ||
        !Check(std::memcmp(guest.data(), gpu.VRAM_B, guest.size()) == 0, "source B copies native VRAM unchanged"))
        return false;

    gpu.GPU2D_A.DispCnt = vramDisplay | (1u << 18);
    capture((3u << 20) | (1u << 16) | (1u << 29));
    if (!Check(readBank(viewB, width, height, bankB) && bankB == bankA,
               "same-bank feedback reads the old capture") ||
        !Check(std::memcmp(guest.data(), gpu.VRAM_B, guest.size()) == 0, "feedback preserves native VRAM"))
        return false;

    void* top;
    void* bottom;
    if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) && width == 512 && height == 384,
               "direct VRAM display presents the scaled capture"))
        return false;
    const auto* screen = static_cast<const u32*>(top);
    if (!Check(screen[80 * width + 40] == 0xFF000000 && screen[80 * width + 60] == 0xFFFF0000,
               "VRAM display preserves scaled edges in BGRA"))
        return false;

    // Overlapping CPU writes invalidate a presentation product without touching unrelated banks.
    gpu.NotifyVRAMWrite(1, 0, 2, true);
    if (!Check(!readBank(viewB, width, height, bankB) && readBank(viewA, width, height, bankA),
               "VRAM writes invalidate only overlapping captures"))
        return false;

    // Engine A captures BG0 under a semitransparent OBJ. The sprite must
    // blend with 3D where its subpixel is covered and keep its original
    // color across the transparent side of the polygon.
    gpu.MapVRAM_AB(1, 0x82);
    gpu.GPU2D_A.DispCnt = (1u << 16) | 0x1108;
    gpu.GPU2D_A.LayerEnable = 17;
    gpu.GPU2D_A.OBJEnable = true;
    gpu.GPU2D_A.BlendCnt = 1u << 8;
    gpu.GPU2D_A.EVA = 8;
    gpu.GPU2D_A.EVB = 8;
    auto* palette = reinterpret_cast<u16*>(gpu.Palette);
    palette[0] = 0x7C00;
    palette[0x101] = 0x03E0;
    auto* oam = reinterpret_cast<u16*>(gpu.OAM);
    for (int sprite = 0; sprite < 128; ++sprite)
        oam[sprite * 4] = 0x0200;
    oam[0] = 40 | 0x0400;
    oam[1] = 20;
    oam[2] = 0;
    std::memset(gpu.VRAM_B, 0x11, 32);
    gpu.VRAMDirty[1][0] = true;

    capture(3u << 20);
    if (!Check(readBank(viewA, width, height, bankA), "composed Engine A capture is available"))
        return false;
    const auto row = bankA.data() + 80 * width;
    if (!Check(row[38] == 0xFFFB0000 && row[40] == 0xFF00FB00 && row[44] == 0xFF007D82 &&
               row[60] == 0xFF0000FF, "scaled Engine A composition preserves backdrop, OBJ priority and blending"))
        return false;

    gpu.MapVRAM_CD(3, 0x80);
    capture((3u << 20) | (3u << 16));
    gpu.MapVRAM_CD(3, 0x84);
    gpu.GPU2D_B.DispCnt = (1u << 16) | 0x1020;
    gpu.GPU2D_B.LayerEnable = 16;
    gpu.GPU2D_B.OBJEnable = true;
    auto* subOam = oam + 0x200;
    for (int sprite = 0; sprite < 128; ++sprite)
        subOam[sprite * 4] = 0x0200;
    subOam[0] = 40 | 0x0C00;
    subOam[1] = 16;
    subOam[2] = 162 | 0xF000; // The capture texels at (16, 40).
    gpu.VCount = 40;
    renderer->DrawSprites(40);
    renderer->DrawScanline(40);
    renderer->SwapBuffers();
    if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) && width == 512,
               "bitmap OBJ reads the high-resolution capture"))
        return false;
    const auto* sub = static_cast<const u32*>(bottom) + 80 * width;
    if (!Check(sub[40] == 0xFF00FB00 && sub[44] == 0xFF827D00, "OBJ preserves the two subpixels through composition"))
        return false;

    // Copy the completed composed capture through RAM. Only the copied row
    // and its exact bytes authorize enhanced presentation on the sub BG.
    constexpr u32 ram = 0x10000;
    constexpr u32 rowBytes = 512;
    constexpr u32 line = 40;
    std::memcpy(nds->MainRAM + ram, gpu.VRAM_A, guest.size());
    renderer->NotifyDMA9Copy(0x06800000, 0x02000000 + ram, guest.size());
    gpu.MapVRAM_CD(2, 0x84);
    gpu.GPU2D_B.OBJEnable = false;
    gpu.GPU2D_B.DispCnt = (1u << 16) | 5;
    gpu.GPU2D_B.LayerEnable = 4;
    gpu.GPU2D_B.BGCnt[2] = 0x4084;
    gpu.GPU2D_B.BGRotA[0] = 256;
    gpu.GPU2D_B.BGRotD[0] = 256;
    gpu.GPU2D_B.BGYRefInternal[0] = line << 8;
    std::memcpy(gpu.VRAM_C + line * rowBytes, nds->MainRAM + ram + line * rowBytes, rowBytes);
    gpu.VRAMDirty[2][line] = true;
    renderer->NotifyDMA9Copy(0x02000000 + ram + line * rowBytes, 0x06200000 + line * rowBytes, rowBytes);
    gpu.VCount = line;
    renderer->DrawScanline(line);
    renderer->SwapBuffers();
    if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) && width == 512,
               "a copied bitmap row retains the scaled capture"))
        return false;
    sub = static_cast<const u32*>(bottom) + 80 * width;
    if (!Check(sub[40] == 0xFF00FB00 && sub[44] == 0xFF827D00, "DMA bitmap playback preserves scaled colors"))
        return false;
    const auto copied = sub[44];
    gpu.VRAM_C[line * rowBytes] ^= 1;
    gpu.VRAMDirty[2][line] = true;
    renderer->DrawScanline(line);
    renderer->SwapBuffers();
    if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) && width == 512 &&
               static_cast<const u32*>(bottom)[80*width+44]!=copied &&
               static_cast<const u32*>(bottom)[80*width+44]==static_cast<const u32*>(bottom)[80*width+45],
               "modified DMA bytes must discard subpixel detail without resizing scanout"))
        return false;

    // Save a capture through RAM, then reuse the original bank before
    // displaying it. HBlank DMA rewrites the same sub BG address on each
    // scanline. Each row must use its own texels, not the last DMA write.
    capture(3u<<20);
    auto& subEngine=gpu.GPU2D_B;
    subEngine.BGCnt[2]=0x4184;
    subEngine.BGRotD[0]=1;
    const auto stream=[&](u32 y,u32 sourceY,bool mutate) {
        const auto* data=nds->MainRAM+ram+sourceY*rowBytes;
        std::memcpy(gpu.VRAM_C+0x4000,data,rowBytes);
        gpu.VRAMDirty[2][0x4000/512]=true;
        renderer->NotifyDMA9Copy(0x02000000+ram+sourceY*rowBytes,0x06204000,rowBytes);
        if (mutate) gpu.VRAM_C[0x4000]^=1;
        gpu.VCount=y;
        subEngine.BGYRefInternal[0]=y;
        renderer->DrawSprites(y);
        renderer->DrawScanline(y);
    };
    stream(line,line,false);
    stream(line+1,line,false); // valid bytes, wrong row
    stream(line+2,line+2,true);
    renderer->SwapBuffers();
    if (!Check(renderer->GetPresentationFramebuffers(&top,&bottom,width,height) && width==512,
               "streamed RAM copy survives capture bank reuse")) return false;
    sub=static_cast<const u32*>(bottom)+80*width;
    if (!Check(sub[40]==0xFF00FB00 && sub[41]==copied &&
               sub[2*width+40]==sub[2*width+41] && sub[4*width+40]==sub[4*width+41],
               "only the byte-matching original row receives the saved capture")) return false;
    if (!Check(renderer->GetFramebuffers(&top,&bottom) &&
               static_cast<const u32*>(bottom)[40*256]!=static_cast<const u32*>(bottom)[42*256],
               "native scanout keeps independent row bytes")) return false;
    subEngine.BGCnt[2]=0x4084;
    subEngine.BGRotD[0]=256;
    subEngine.BGYRefInternal[0]=line<<8;

    capture((2u << 20) | (3u << 18) | (1u << 24));
    if (!Check(readBank(viewA, width, height, bankA) && width == 512 && height == 256,
               "a wrapped 256x128 capture retains only its completed range"))
        return false;
    const auto* vram = reinterpret_cast<const u16*>(gpu.VRAM_A);
    if (!Check(vram[0xC000 + 40 * 256 + 30] == 0x801F && vram[0x4000 + 40 * 256 + 30] != 0x801F,
               "partial capture follows the native VRAM wrap"))
        return false;
    renderer->PostSavestate(SavestateBoundary::Load);
    return Check(!readBank(viewA, width, height, bankA), "savestate load invalidates scaled capture products");
}



bool TestFilteredBGNative(bool text=false, bool neural=false, bool contour=false,RendererSettings::GLScaleAlgorithm model=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool fractional=false,bool neuralAlpha=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,
    std::initializer_list<u32> kinds={0u,1u,2u})
{
    auto nds = std::make_unique<NDS>(); nds->Reset(); auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer = gpu.GetRenderer();
    for (u32 kind : kinds) for (u32 scale : {2u, 3u, 4u})
    {
        if((text||neural)&&scale==3)continue;
        std::vector<u32> nativeFrames, glSource, glUnitSource;
        std::vector<u8> guest;
        for (bool enhanced : {false, true})
        {
            renderer.PostSavestate(SavestateBoundary::Load);
            RendererSettings settings {};
            settings.ScaleFactor = scale;
            settings.VulkanHighResolutionCapture = enhanced;
            settings.VulkanFinalNativeUpscale = settings.VulkanFinal3DResolve = enhanced;
            settings.VulkanSceneMode = neural ? RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale :
                RendererSettings::WholeScene2DScaleMode::HighResCompositor;
            settings.VulkanFinalUpscaleAlgorithm = neural ? model : RendererSettings::SupportsVulkanFilteredAffineBG(scale) ?
                RendererSettings::GLScaleAlgorithm::Spline36 : RendererSettings::GLScaleAlgorithm::XBRZ;
            auto& policy = settings.WholeScene2D;
            policy.HybridStrictAffineHighRes = enhanced;
            policy.HybridStrictAffineSourceEnhancement = enhanced;
            policy.HybridStrictAffineTopTextBG = text;
            policy.HybridAffineAlpha = neuralAlpha ? maskAlgorithm : fractional ?
                RendererSettings::AffineAlphaReconstruction::Bilinear : RendererSettings::AffineAlphaReconstruction::NativeMask;
            renderer.SetRenderSettings(settings);
            gpu.ScreensEnabled = true;
            gpu.MapVRAM_AB(0, 0x81); gpu.MapVRAM_AB(1, 0x80); gpu.MapVRAM_CD(2, 0x84);
            std::fill_n(gpu.VRAM_B,128*1024,0);
            for (u32 bank : {0u, 2u})
            {
                for (u32 i = 0; i < 128*1024; ++i) gpu.VRAM[bank][i] = u8((i*37)^(i>>7));
                gpu.VRAMDirty[bank].SetRange(0,128*1024/VRAMDirtyGranularity);
            }
            // Reset both engines between the paired runs. The sub-engine's
            // palette edit at line 64 must not leak into the next baseline.
            for (u32 i = 0; i < 1024; ++i) gpu.WritePalette<u16>(i*2,u16(i*719+0x8000));
#ifdef OGLRENDERER_ENABLED
            if (enhanced && !neural)
            {
                std::vector<u8> bytes(512*1024);
                std::copy_n(gpu.VRAM_A,128*1024,bytes.data());
                struct { s32 X,Y,A,B,C,D; u32 Wrap; } row {};
                row.X=93; row.Y=117; row.A=384; row.B=64; row.C=-32; row.D=128;
                const ExtendedBitmapLayout layout {text?256u:128u,text?256u:128u,text?8u:7u,0};
                const TiledBGSourceLayout tiled {layout.Width,layout.Height,text?(kind?1u:0u):2u,0,16384,0,text?0u:1u};
                if(text){row.X=13*256;row.Y=27*256;row.A=row.D=256;row.B=row.C=0;row.Wrap=1;}
                if (!Check(BitmapArtworkGLReference(bytes,layout,row,scale,glSource,
                    kind==0&&!text?nullptr:reinterpret_cast<const u16*>(gpu.Palette),text||kind==2?&tiled:nullptr,
                    RendererSettings::SupportsVulkanFilteredAffineBG(scale)),
                    "frozen OpenGL filtered source executes for the native integration scene")) return false;
                if (RendererSettings::SupportsVulkanFilteredAffineBG(scale)&&!text)
                {
                    row.X=0; row.Y=40*256; row.A=row.D=256; row.B=row.C=0;
                    if (!Check(BitmapArtworkGLReference(bytes,layout,row,scale,glUnitSource,
                        kind==0?nullptr:reinterpret_cast<const u16*>(gpu.Palette),kind==2?&tiled:nullptr,true),
                        "frozen OpenGL pixel-aligned filtered source executes")) return false;
                }
            }
#endif
            renderer.Start3DRendering();
            gpu.CaptureCnt = (1u<<31)|(3u<<20)|(1u<<16);
            gpu.StartScanline(0); nds->CancelEvent(Event_LCD);
            for (u32 y = 0; y < 192; ++y)
            {
                gpu.VCount = y; gpu.ScreenSwap = y < 96;
                gpu.ScreensEnabled = y < 80 || y >= 112;
                for (u32 index = 0; index < 2; ++index)
                {
                    auto& engine = index ? gpu.GPU2D_B : gpu.GPU2D_A;
                    engine.Enabled=true; engine.ForcedBlank=false;
                    engine.DispCnt=(1u<<16)|(kind==2?2u:5u);
                    engine.LayerEnable=4; engine.OBJEnable=false;
                    engine.BGCnt[2]=kind==2?4:kind==0?0x84:0x80;
                    if(text)
                    {
                        engine.DispCnt=1u<<16;engine.LayerEnable=1u<<kind;
                        engine.BGCnt[kind]=4|(kind?0x80:0);
                        engine.BGXPos[kind]=13;engine.BGYPos[kind]=27;
                    }
                    engine.BGXRefInternal[0]=93+s32(y)*64;
                    engine.BGYRefInternal[0]=117+s32(y)*128;
                    engine.BGRotA[0]=384; engine.BGRotB[0]=64;
                    engine.BGRotC[0]=-32; engine.BGRotD[0]=128;
                    if (y>=40 && y<60)
                    {
                        engine.BGXRefInternal[0]=0; engine.BGYRefInternal[0]=y*256;
                        engine.BGRotA[0]=engine.BGRotD[0]=256;
                        engine.BGRotB[0]=engine.BGRotC[0]=0;
                    }
                    engine.BlendCnt=0;
                }
                if (y==64) { gpu.WritePalette<u16>(6,0x801F); gpu.WritePalette<u16>(0x406,0x83E0); }
                if (y==96) { gpu.WriteVRAM_ABG<u16>(0x4000,0xFFFF); gpu.WriteVRAM_BBG<u16>(0x4000,0xFFFF); }
                renderer.DrawSprites(y); renderer.DrawScanline(y);
            }
            gpu.StartScanline(192); nds->CancelEvent(Event_LCD); renderer.SwapBuffers();
            renderer.SyncVRAMCapture(1,0,3,true,false);
            void *top, *bottom;
            if (!renderer.GetFramebuffers(&top,&bottom)) return false;
            std::vector<u32> frame(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
            frame.insert(frame.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
            std::vector<u8> memory;
            for (u32 bank : {0u,1u,2u}) memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+128*1024);
            if (!enhanced) { nativeFrames=frame; guest=memory; continue; }
            if(frame!=nativeFrames)
            {
                const auto p=std::mismatch(frame.begin(),frame.end(),nativeFrames.begin()).first-frame.begin();
                std::fprintf(stderr,"Native source text=%d kind=%u scale=%u screen=%zu xy=%zu,%zu baseline=%08x actual=%08x\n",
                    text,kind,scale,p/(256*192),p%256,(p/256)%192,nativeFrames[p],frame[p]);
            }
            if (!Check(frame==nativeFrames,"source filtering changes native LCD framebuffers") ||
                !Check(memory==guest,"source filtering changes guest VRAM")) return false;
            int width=0,height=0;
            if (!Check(renderer.GetPresentationFramebuffers(&top,&bottom,width,height) && width==s32(256*scale),
                "filtered background integration publishes enhanced screens")) return false;
            std::vector<u32> product;
            if (!Check(renderer.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,
                width,height,product,nullptr,nullptr) && width==s32(256*scale),
                "filtered background integration publishes enhanced re-capture")) return false;
#ifdef OGLRENDERER_ENABLED
            if(!neural)
            {
            const u32 backdrop = PackBGOBJColor(reinterpret_cast<const u16*>(gpu.Palette)[0],0);
            u32 differingTextPixels = 0, maximumTextError = 0;
            for (u32 p=0; p<glSource.size(); ++p)
            {
                const u32 color=glSource[p]>>24?glSource[p]:backdrop;
                if (((product[p]>>2)&0x003F3F3F)!=(color&0x003F3F3F))
                {
                    if (text)
                    {
                        ++differingTextPixels;
                        for (u32 shift : {0u,8u,16u})
                            maximumTextError=std::max(maximumTextError,u32(std::abs(
                                s32((product[p]>>(shift+2))&63)-s32((color>>shift)&63))));
                        continue;
                    }
                    std::fprintf(stderr,"Filtered runtime kind=%u scale=%u xy=%u,%u expected=%08x actual=%08x source=%08x\n",
                        kind,scale,p%(256*scale),p/(256*scale),color,product[p],glSource[p]);
                    return Check(false,"runtime filtered source/re-capture differs from frozen OpenGL");
                }
            }
            if (text)
            {
                std::printf("Text BG runtime kind=%u scale=%u: %u/%zu RGB6 differences, maximum error %u\n",
                    kind,scale,differingTextPixels,glSource.size(),maximumTextError);
                // Source kernels are checked exactly in the four-layer test.
                // The scanline route also crosses GL's fragment interpolation;
                // retain native/guest equality and report its rounding separately.
                if (!Check(maximumTextError<=1,"text BG runtime exceeds one RGB6 rounding step")) return false;
            }
            for (u32 p=0; p<glUnitSource.size(); ++p)
            {
                const u32 color=glUnitSource[p]>>24?glUnitSource[p]:backdrop;
                if (!Check(((product[40*scale*256*scale+p]>>2)&0x003F3F3F)==(color&0x003F3F3F),
                    "pixel-aligned rows skip or change the OpenGL source filter")) return false;
            }
            }
#endif
            if(neural)std::printf("Neural BG native/guest parity: text=%d kind=%u scale=%u contour=%d passed\n",text,kind,scale,contour);
        }
    }
    return true;
}

bool TestOrdinaryBitmapBG(bool large = false, bool tiled = false)
{
    auto nds = std::make_unique<NDS>(); nds->Reset(); auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer()); if (!renderer) return false;
    Vertex vertices[3] {}; melonDS::Polygon triangle {}; SetTriangle(gpu.GPU3D, triangle, vertices);
    gpu.ScreensEnabled = true;
    for (u32 size = 0; size < (large ? 4u : tiled ? 3u : 1u); ++size)
    for (bool direct : {true, false}) for (u32 scale : {2u, 3u, 4u})
    {
        if ((large || tiled) && direct) continue;
        const bool extended = tiled && size != 0, extendedPalette = tiled && size == 2;
        const auto layout = tiled ? ExtendedBitmapLayout {128u<<size,128u<<size,7+size,0} :
            large ? ExtendedBitmapLayout::DecodeLarge(size << 14) : ExtendedBitmapLayout::Decode(0);
        std::vector<u8> guest;
        std::vector<u32> baseline;
        for (bool enhanced : {false, true})
        {
            if (large) std::fprintf(stderr,"Large bitmap native parity size=%u scale=%u enhanced=%d\n",size,scale,enhanced);
            std::vector<u32> expectedProduct(enhanced ? 256 * 192 * scale * scale : 0);
            u32 expectedBottomPixel = 0;
            RendererSettings settings {};
            settings.ScaleFactor = scale;
            settings.VulkanHighResolutionCapture = enhanced;
            settings.VulkanFinalNativeUpscale = settings.VulkanFinal3DResolve = false;
            settings.VulkanSceneMode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
            settings.WholeScene2D.HybridStrictAffineHighRes = enhanced;
            renderer->SetRenderSettings(settings);
            gpu.MapVRAM_AB(0, 0x81); gpu.MapVRAM_AB(1, 0x80); gpu.MapVRAM_CD(2, 0x84);
            for (u32 bank : {0u, 2u})
            {
                auto* words = reinterpret_cast<u16*>(gpu.VRAM[bank]);
                for (u32 i = 0; i < 65536; ++i) words[i] = u16(i * 719 + (i >> 7));
                gpu.VRAMDirty[bank].SetRange(0, 128 * 1024 / VRAMDirtyGranularity);
            }
            std::fill_n(gpu.VRAM_B, 128 * 1024, 0);
            for (u32 i = 0; i < 256; ++i)
            {
                gpu.WritePalette<u16>(i * 2, u16(i * 719 + 0x8000));
                gpu.WritePalette<u16>(0x400 + i * 2, u16(i * 97 + 0x8000));
            }
            if (extendedPalette)
            {
                gpu.MapVRAM_E(4,0x84); gpu.MapVRAM_H(7,0x82);
                for (u32 bank : {4u,7u})
                {
                    auto* colors=reinterpret_cast<u16*>(gpu.VRAM[bank]);
                    for (u32 i=0;i<16384;++i) colors[i]=u16(i*(bank==4?719:97)+0x8000);
                    gpu.VRAMDirty[bank].SetRange(0,32*1024/VRAMDirtyGranularity);
                }
            }
            const auto editExtended = [&](u16 value)
            {
                if (!extendedPalette) return;
                for (u32 bank : {4u,7u})
                {
                    auto* colors=reinterpret_cast<u16*>(gpu.VRAM[bank]);
                    for (u32 slot : {2u,3u}) for (u32 p=0;p<16;++p) colors[slot*4096+p*256+3]=value;
                    gpu.VRAMDirty[bank].SetRange(32,32);
                }
            };
            // Independent tilemap/flip/palette oracle, reading physical bytes.
            const auto tileColor = [&](u32 engineIndex,u32 bg,s32 x,s32 y)
            {
                const u32 mask=engineIndex?0x1FFFF:0x7FFFF;
                const auto read=[&](u32 address)->u32 {
                    address&=mask;
                    return engineIndex?gpu.VRAM_C[address]:address<128*1024?gpu.VRAM_A[address]:0;
                };
                const u32 mapAddress=bg*2048+((y/8)*(layout.Width/8)+x/8)*(extended?2:1);
                u32 map=read(mapAddress); if (extended) map|=read(mapAddress+1)<<8;
                const u32 sx=extended&&(map&0x400)?7-(x&7):x&7, sy=extended&&(map&0x800)?7-(y&7):y&7;
                const u32 index=read(16384+(extended?(map&1023):map)*64+sy*8+sx);
                const auto* colors=extendedPalette?reinterpret_cast<const u16*>(gpu.VRAM[engineIndex?7:4]):
                    reinterpret_cast<const u16*>(gpu.Palette+(engineIndex?0x400:0));
                const u32 colorIndex=extendedPalette?(bg+2)*4096+(map>>12)*256+index:index;
                return PackBGOBJColor(colors[colorIndex],0)|(index?0xFF000000u:0u);
            };
            renderer->Start3DRendering();
            gpu.CaptureCnt = (1u << 31) | (3u << 20) | (1u << 16);
            gpu.StartScanline(0); nds->CancelEvent(Event_LCD);
            for (u32 y = 0; y < 192; ++y)
            {
                gpu.VCount = y; gpu.ScreenSwap = y < 96;
                gpu.ScreensEnabled = y < 80 || y >= 112;
                for (u32 index = 0; index < 2; ++index)
                {
                    auto& engine = index ? gpu.GPU2D_B : gpu.GPU2D_A;
                    engine.Enabled = true; engine.ForcedBlank = false;
                    engine.DispCnt = (1u << 16) | (1u << 13) | (large ? 6 : tiled&&!extended ? 2 : 5) |
                        (extendedPalette?1u<<30:0);
                    engine.LayerEnable = large ? 4 : 12; engine.OBJEnable = false;
                    engine.BGCnt[2] = large ? (size << 14) | 0x1F84 | (y < 128 ? 0x2000 : 0) : direct ? 0x84 : 0x80;
                    engine.BGCnt[3] = direct ? 0x185 : 0x181;
                    if (tiled) { engine.BGCnt[2]=(size<<14)|4|0x2000; engine.BGCnt[3]=(size<<14)|0x105|0x2000; }
                    engine.BlendCnt = 4 | (8 << 8) | ((y % 4) << 6);
                    engine.EVA = engine.EVB = 8; engine.EVY = 7;
                    engine.Win0Active = 1; engine.Win0Coords[0] = 19; engine.Win0Coords[1] = 111;
                    engine.WinCnt[0] = 63; engine.WinCnt[2] = y % 2 ? 43 : 63;
                    for (u32 bg = 0; bg < 2; ++bg)
                    {
                        engine.BGXRefInternal[bg] = 93 + s32(y) * 64 + s32(bg) * 256 * 20;
                        engine.BGYRefInternal[bg] = 117 + s32(y) * 128;
                        if (large)
                        {
                            engine.BGXRefInternal[bg] += s32(layout.Width-128)*256;
                            engine.BGYRefInternal[bg] = 117 + (y*128) % (24*256);
                            if (y >= 144 && y < 160) engine.BGYRefInternal[bg] += s32(layout.Height-4)*256;
                        }
                        engine.BGRotA[bg] = bg ? -192 : 384; engine.BGRotB[bg] = 64;
                        engine.BGRotC[bg] = -32; engine.BGRotD[bg] = 128;
                        if (y >= 40 && y < 60)
                        {
                            engine.BGXRefInternal[bg] = 0; engine.BGYRefInternal[bg] = y * 256;
                            engine.BGRotA[bg] = engine.BGRotD[bg] = 256;
                            engine.BGRotB[bg] = engine.BGRotC[bg] = 0;
                        }
                    }
                }
                if (y == 48)
                {
                    // Native/unit rows consume dirty flags too. Returning to
                    // affine artwork must observe writes made in that interval.
                    const u32 address = large ? (8*layout.Width+layout.Width-112) & ~1u :
                        ((32 * 128 + 16) * (direct ? 2 : 1)) & ~1u;
                    gpu.WriteVRAM_ABG<u16>(address, 0xFFFF);
                    gpu.WriteVRAM_BBG<u16>(address, 0xFFFF);
                    editExtended(0xFFFF);
                }
                if (y == 64)
                {
                    gpu.WriteVRAM_ABG<u16>(0x4000, 0x801F);
                    gpu.WriteVRAM_BBG<u16>(0x4000, 0x83E0);
                }
                if (y == 72)
                {
                    gpu.WritePalette<u16>(3 * 2, 0x801F);
                    gpu.WritePalette<u16>(0x400 + 3 * 2, 0x83E0);
                    editExtended(0x801F);
                }
                if (y == 96)
                {
                    gpu.WritePalette<u16>(3 * 2, 0xFC00);
                    gpu.WritePalette<u16>(0x400 + 3 * 2, 0x801F);
                    editExtended(0xFC00);
                }
                if (y == 104)
                {
                    const u32 address = ((52 * 128 + 27) * (direct ? 2 : 1)) & ~1u;
                    gpu.WriteVRAM_ABG<u16>(address, 0xFFFF);
                    gpu.WriteVRAM_BBG<u16>(address, 0xFFFF);
                }
                if (enhanced)
                {
                    // Independent source/affine oracle, including the palette
                    // as it exists on this row. A later write must not recolor
                    // an earlier queued LCD/capture source revision.
                    const auto& engine = gpu.GPU2D_A;
                    const auto* palette = reinterpret_cast<const u16*>(gpu.Palette);
                    const auto floorDiv = [](s64 a, s64 b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
                    for (u32 sub = 0; sub < scale; ++sub) for (u32 x = 0; x < 256 * scale; ++x)
                    {
                        const u32 window = x / scale >= 19 && x / scale < 111 ? 63 : y % 2 ? 43 : 63;
                        const u32 backdrop = PackBGOBJColor(palette[0], 0) | 0x20000000;
                        u32 colors[] = {0, 0};
                        for (u32 bg = 0; bg < 2; ++bg)
                        {
                            if (large && bg == 1) continue;
                            s32 sx = s32(floorDiv(s64(engine.BGXRefInternal[bg]) * 2 * scale +
                                s64(engine.BGRotA[bg]) * (2*x+1) + engine.BGRotB[bg] * (2*sub+1), 512*scale));
                            s32 sy = s32(floorDiv(s64(engine.BGYRefInternal[bg]) * 2 * scale +
                                s64(engine.BGRotC[bg]) * (2*x+1) + engine.BGRotD[bg] * (2*sub+1), 512*scale));
                            if ((large || tiled) && (engine.BGCnt[bg+2] & 0x2000))
                            {
                                sx = (sx % s32(layout.Width) + layout.Width) % layout.Width;
                                sy = (sy % s32(layout.Height) + layout.Height) % layout.Height;
                            }
                            if (sx < 0 || sy < 0 || sx >= s32(layout.Width) || sy >= s32(layout.Height) || !(window & (4u << bg))) continue;
                            const u32 address = (bg * 0x4000 + (sy * layout.Width + sx) * (direct ? 2 : 1)) & 0x7FFFF;
                            const u32 index = address < 128*1024 ? gpu.VRAM_A[address] : 0;
                            const u32 color = tiled ? tileColor(0,bg,sx,sy) : direct ? ReadDirectBitmapColor(gpu.VRAM_A, address, 0x1FFFF) :
                                PackBGOBJColor(palette[index], 0) | (index ? 0xFF000000u : 0u);
                            if (color >> 24) colors[bg] = (color & 0x003F3F3F) | (0x04000000u << bg);
                        }
                        const u32 first = colors[0] ? colors[0] : colors[1] ? colors[1] : backdrop;
                        const u32 second = colors[0] && colors[1] ? colors[1] : backdrop;
                        const u32 effect = LayerColorEffect(first >> 24, second >> 24, 0, 0,
                            engine.BlendCnt, (engine.BlendCnt >> 6) & 3, 8, 8, 7, window & 32);
                        expectedProduct[(y*scale+sub)*256*scale+x] = Apply2DColorEffect(first, second,
                            effect & 7, (effect >> 8) & 31, (effect >> 16) & 31) & 0x003F3F3F;
                    }
                    if (tiled && y==64)
                    {
                        const auto& engine=gpu.GPU2D_B;
                        expectedBottomPixel=PackBGOBJColor(reinterpret_cast<const u16*>(gpu.Palette+0x400)[0],0);
                        for (s32 bg=1;bg>=0;--bg)
                        {
                            s32 sx=s32(floorDiv(s64(engine.BGXRefInternal[bg])*2*scale+engine.BGRotA[bg]+engine.BGRotB[bg],512*scale));
                            s32 sy=s32(floorDiv(s64(engine.BGYRefInternal[bg])*2*scale+engine.BGRotC[bg]+engine.BGRotD[bg],512*scale));
                            sx=(sx%s32(layout.Width)+layout.Width)%layout.Width; sy=(sy%s32(layout.Height)+layout.Height)%layout.Height;
                            const u32 color=tileColor(1,bg,sx,sy);
                            if (color>>24) expectedBottomPixel=color&0x003F3F3F;
                        }
                    }
                }
                renderer->DrawSprites(y); renderer->DrawScanline(y);
            }
            gpu.StartScanline(192); nds->CancelEvent(Event_LCD); renderer->SwapBuffers();
            renderer->SyncVRAMCapture(1,0,3,true,false);
            void *top, *bottom;
            if (!renderer->GetFramebuffers(&top, &bottom)) return false;
            std::vector<u32> frame(static_cast<u32*>(top), static_cast<u32*>(top)+256*192);
            frame.insert(frame.end(), static_cast<u32*>(bottom), static_cast<u32*>(bottom)+256*192);
            std::vector<u8> memory;
            for (u32 bank : {0u, 1u, 2u}) memory.insert(memory.end(), gpu.VRAM[bank], gpu.VRAM[bank]+128*1024);
            if (extendedPalette) for (u32 bank : {4u,7u}) memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+32*1024);
            if (!enhanced) { baseline = frame; guest = memory; }
            else
            {
                if (frame != baseline)
                {
                    u32 count = 0;
                    for (u32 p = 0; p < frame.size(); ++p) if (frame[p] != baseline[p])
                    {
                        if (count < 12) std::fprintf(stderr, "ordinary bitmap scale=%u screen=%u xy=%u,%u native=%08x enhanced-native=%08x\n",
                            scale, p/(256*192), p%256, (p/256)%192, baseline[p], frame[p]);
                        ++count;
                    }
                    std::fprintf(stderr, "ordinary bitmap native differences: %u\n", count);
                }
                if (!Check(frame == baseline, "ordinary bitmap enhancement changes native framebuffers") ||
                    !Check(memory == guest, "ordinary bitmap enhancement changes guest VRAM")) return false;
                int width = 0, height = 0;
                if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) &&
                    width == s32(256*scale) && height == s32(192*scale), "ordinary bitmap geometry publishes enhanced screens")) return false;
                const u32 color = tiled ? expectedBottomPixel : direct ? 0x003E3E3Eu : PackBGOBJColor(u16(255*97+0x8000),0);
                const u32 rgb = ((color<<18)&0xFC0000)|((color<<2)&0xFC00)|((color>>14)&0xFC);
                if (!Check(static_cast<const u32*>(bottom)[64*scale*width] ==
                    (0xFF000000u|rgb|((rgb&0xC0C0C0)>>6)),
                    "Engine B affine artwork misses a write consumed during native rows")) return false;
                std::vector<u32> product;
                if (!Check(renderer->ReadWholeScene2DDebugView(0, WholeScene2DDebugView::CaptureOutput256Bank1,
                    width, height, product, nullptr, nullptr), "ordinary bitmap scene publishes enhanced re-capture")) return false;
                for (u32 p = 0; p < product.size(); ++p)
                    if (((product[p] >> 2) & 0x003F3F3F) != expectedProduct[p])
                    {
                        std::fprintf(stderr, "ordinary bitmap direct=%d scale=%u xy=%u,%u capture=%08x expectedRGB6=%08x\n",
                            direct, scale, p/scale%256, p/(256*scale), product[p], expectedProduct[p]);
                        return Check(false, "mid-frame source/palette revisions change enhanced re-capture");
                    }
            }
        }
    }
    return true;
}

bool TestCapturedBitmapMosaic(bool affine=false)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());if(!renderer)return false;
    Vertex vertices[3]{};melonDS::Polygon triangle{};SetTriangle(gpu.GPU3D,triangle,vertices);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;gpu.GPU2D_A.Enabled=gpu.GPU2D_B.Enabled=true;
    auto& engine=gpu.GPU2D_A;
    std::vector<u8> guest;std::vector<u32> nativeFrames;
    for(bool enhanced:{false,true})
    {
        RendererSettings settings{};settings.ScaleFactor=2;
        settings.VulkanHighResolutionCapture=enhanced;
        renderer->SetRenderSettings(settings);
        gpu.MapVRAM_AB(0,0x80);gpu.MapVRAM_AB(1,0x80);
        if(affine)gpu.MapVRAM_CD(2,0x80);
        engine.DispCnt=1u<<16;engine.LayerEnable=0;engine.BlendCnt=0;
        gpu.GPU2D_B.DispCnt=1u<<16;gpu.GPU2D_B.LayerEnable=0;gpu.GPU2D_B.BlendCnt=0;
        renderer->Start3DRendering();
        const auto capture=[&](u32 control,bool mosaic)
        {
            gpu.CaptureCnt=control|(1u<<31);gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
            for(u32 y=0;y<192;++y)
            {
                gpu.VCount=y;
                if(mosaic)
                {
                    // Size changes between scanlines, independently of the
                    // latched vertical origin supplied by the 2D engine.
                    engine.BGMosaicSize[0]=affine?y%16:1+y%15;
                    const s32 latched=y-y%3;
                    engine.BGXRefInternal[0]=affine?129+64*latched:0;
                    engine.BGYRefInternal[0]=affine?127+192*latched:latched*256;
                    if(affine)
                    {
                        auto& sub=gpu.GPU2D_B;
                        sub.BGMosaicSize[0]=engine.BGMosaicSize[0];
                        sub.BGXRefInternal[0]=engine.BGXRefInternal[0];
                        sub.BGYRefInternal[0]=engine.BGYRefInternal[0];
                    }
                }
                renderer->DrawSprites(y);renderer->DrawScanline(y);
            }
            gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
            renderer->SyncVRAMCapture((control>>16)&3,0,3,true,false);
        };
        capture((3u<<20)|(1u<<24),false);
        if(affine)capture((2u<<16)|(3u<<20)|(1u<<24),false);
        int width=0,height=0;std::vector<u32> source;
        if(enhanced&&!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank0,
            width,height,source,nullptr,nullptr))return false;
        gpu.MapVRAM_AB(0,0x81);
        engine.DispCnt=(1u<<16)|5;engine.LayerEnable=4;engine.BGCnt[2]=0x40C4;
        engine.BGRotA[0]=affine?384:256;engine.BGRotD[0]=affine?192:256;
        engine.BGRotB[0]=engine.BGRotC[0]=affine?64:0;
        if(affine)
        {
            gpu.MapVRAM_CD(2,0x84);
            auto& sub=gpu.GPU2D_B;
            sub.DispCnt=engine.DispCnt;sub.LayerEnable=engine.LayerEnable;sub.BGCnt[2]=engine.BGCnt[2];
            sub.BGRotA[0]=engine.BGRotA[0];sub.BGRotB[0]=engine.BGRotB[0];
            sub.BGRotC[0]=engine.BGRotC[0];sub.BGRotD[0]=engine.BGRotD[0];
        }
        capture((1u<<16)|(3u<<20),true);
        void *top,*bottom;if(!renderer->GetFramebuffers(&top,&bottom))return false;
        std::vector<u32> frame(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
        frame.insert(frame.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
        if(!enhanced)
        {
            guest.assign(gpu.VRAM_B,gpu.VRAM_B+DisplayCaptureLayout::BankBytes);nativeFrames=std::move(frame);
        }
        else
        {
            if(!Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_B),"mosaic re-capture changes guest VRAM")||
               !Check(frame==nativeFrames,"mosaic enhancement changes native framebuffers"))return false;
            std::vector<u32> subPixels;
            if(affine)
            {
                if(!Check(renderer->GetPresentationFramebuffers(&top,&bottom,width,height)&&width==512&&height==384,
                    "both-engine affine mosaic publishes enhanced LCDs"))return false;
                subPixels.assign(static_cast<const u32*>(bottom),static_cast<const u32*>(bottom)+width*height);
            }
            std::vector<u32> recaptured;
            if(!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,
                width,height,recaptured,nullptr,nullptr)||width!=512||height!=384)return false;
            // The affine oracle stays inside the captured source's 192 rows.
            // All native framebuffers and guest VRAM are still compared above.
            for(u32 y=0;y<(affine?128u:384u);++y)for(u32 x=0;x<512;++x)
            {
                const u32 nx=x/2,ny=y/2;
                const u32 latched=ny-ny%3;
                u32 sx=2*(nx-nx%(2+ny%15)),sy=2*latched;
                if(affine)
                {
                    // The first screen position of the block selects one 2x
                    // capture texel for the entire group, including both axes.
                    const u32 first=nx-nx%(1+ny%16);
                    sx=(129+64*latched+384*first)/128;
                    sy=(127+192*latched+64*first)/128;
                }
                const u32 expected=(sx<512&&sy<384?source[sy*512+sx]:0u)|0xFF000000u;
                if(!Check(recaptured[y*512+x]==expected,
                    "mosaic size changes or latched vertical origins lose enhanced source phases"))return false;
                if(affine)
                {
                    const u32 rgb=(expected&0x00FCFCFCu)|((expected&0x00C0C0C0u)>>6);
                    const u32 bgra=0xFF000000u|((rgb&255u)<<16)|(rgb&0xFF00u)|(rgb>>16);
                    if(!Check(subPixels[y*512+x]==bgra,"Engine B affine mosaic differs from the retained-source oracle"))return false;
                }
            }
        }
    }
    return true;
}

bool TestCapturedOBJRecapture()
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());if(!renderer)return false;
    Vertex vertices[3]{};melonDS::Polygon triangle{};SetTriangle(gpu.GPU3D,triangle,vertices);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;gpu.GPU2D_A.Enabled=gpu.GPU2D_B.Enabled=true;
    auto& engine=gpu.GPU2D_A;
    const auto capture=[&](u32 control)
    {
        gpu.CaptureCnt=control|(1u<<31);gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y){gpu.VCount=y;renderer->DrawSprites(y);renderer->DrawScanline(y);}
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
        renderer->SyncVRAMCapture((control>>16)&3,0,3,true,false);
    };
    const auto paint=[&](u32 channel)
    {
        for(auto& v:vertices)for(u32 c=0;c<3;++c)v.FinalColor[c]=c==channel?511:0;
        renderer->Start3DRendering();
    };
    std::vector<u8> guest;
    std::vector<u32> nativeFrames;
    for(bool enhanced:{false,true})
    {
        RendererSettings settings{};settings.ScaleFactor=2;settings.VulkanHighResolutionCapture=enhanced;
        renderer->SetRenderSettings(settings);
        gpu.MapVRAM_AB(0,0x80);gpu.MapVRAM_AB(1,0x80);
        engine.DispCnt=1u<<16;engine.LayerEnable=0;engine.OBJEnable=false;engine.BlendCnt=0;
        paint(0);capture((3u<<20)|(1u<<24));
        int width=0,height=0;std::vector<u32> red;
        if(enhanced&&!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank0,
            width,height,red,nullptr,nullptr))return false;
        gpu.MapVRAM_AB(0,0x82);
        // A native-only bitmap underlay in an uncaptured block. It must become
        // visible through holes in the transformed retained capture.
        for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x)gpu.WriteVRAM_AOBJ<u16>(0x1F080+y*512+x*2,0x83E0);
        auto* oam=reinterpret_cast<u16*>(gpu.OAM);
        for(u32 i=0;i<128;++i)oam[i*4]=0x200;
        oam[0]=40|0xF00;oam[1]=16;oam[2]=162|0xF000;
        oam[4]=40|0xC00;oam[5]=16;oam[6]=1000|0xF000;
        const s16 matrix[4]={128,64,-64,192};
        for(u32 i=0;i<4;++i)oam[3+i*4]=matrix[i];
        engine.DispCnt=(1u<<16)|0x1028;engine.LayerEnable=17;engine.OBJEnable=true;engine.BGCnt[0]=1;
        paint(2);capture((1u<<16)|(3u<<20));
        void *top,*bottom;if(!renderer->GetFramebuffers(&top,&bottom))return false;
        std::vector<u32> frame(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
        frame.insert(frame.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
        if(!enhanced)
        {
            guest.assign(gpu.VRAM_B,gpu.VRAM_B+DisplayCaptureLayout::BankBytes);nativeFrames=std::move(frame);continue;
        }
        if(!Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_B),"transformed OBJ recapture preserves every guest VRAM byte")||
           !Check(frame==nativeFrames,"transformed OBJ recapture preserves both native framebuffers"))return false;
        std::vector<u32> actual;
        if(!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,
            width,height,actual,nullptr,nullptr))return false;
        for(s32 y=0;y<height;++y)for(s32 x=0;x<width;++x)
        {
            u32 color=(red[y*width+x]>>24)?0x00FF0000u:0u;
            const s32 dx=x-32,dy=y-80;
            if(dx>=0&&dy>=0&&dx<16&&dy<16)color=0x0000FB00;
            if(dx>=0&&dy>=0&&dx<32&&dy<32)
            {
                const s32 sx=(matrix[0]*(2*dx+1-32)+matrix[1]*(2*dy+1-32)+4096)>>9;
                const s32 sy=(matrix[2]*(2*dx+1-32)+matrix[3]*(2*dy+1-32)+4096)>>9;
                if(sx>=0&&sy>=0&&sx<16&&sy<16&&(red[(80+sy)*width+32+sx]>>24))color=0x000000FF;
            }
            if(!Check(actual[y*width+x]==(color|0xFF000000),"recapture resolves transformed OBJ, native underlay and live 3D together"))return false;
        }
    }
    return true;
}

bool TestNativeOBJPresentation(bool filtered=false)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());if(!renderer)return false;
    gpu.ScreensEnabled=gpu.ScreenSwap=true;gpu.GPU2D_A.Enabled=gpu.GPU2D_B.Enabled=true;
    auto* oam=reinterpret_cast<u16*>(gpu.OAM);
    constexpr s16 matrix[4]={128,64,-64,192};
    std::vector<u8> guest;
    std::vector<u32> nativeFrames;
    for(bool enhanced:{false,true})
    {
        RendererSettings settings{};settings.ScaleFactor=enhanced?2:1;
        settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=false;
        settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        settings.WholeScene2D.HybridStrictAffineHighRes=filtered;
        settings.WholeScene2D.HybridStrictAffineSourceEnhancement=filtered;
        settings.VulkanHighResolutionCapture=enhanced;renderer->SetRenderSettings(settings);
        gpu.MapVRAM_AB(0,0x82);gpu.MapVRAM_AB(1,0x80);gpu.MapVRAM_CD(3,0x84);
        for(u32 e=0;e<2;++e)
        {
            auto& engine=e?gpu.GPU2D_B:gpu.GPU2D_A;
            engine.DispCnt=(1u<<16)|0x1010;engine.LayerEnable=16;engine.OBJEnable=true;
            engine.BlendCnt=0;
            for(u32 i=0;i<128;++i)oam[e*512+i*4]=0x200;
            // Affine tiled 8bpp source, 16x16 double-size bounds.
            auto* entry=oam+e*512;
            entry[0]=0x2300;entry[1]=0;entry[2]=0;
            for(u32 i=0;i<4;++i)entry[3+i*4]=matrix[i];
        }
        gpu.CaptureCnt=(1u<<31)|(1u<<16)|(3u<<20);
        gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y)
        {
            // Tile bytes are latched at sprite prefetch; palette colors are
            // resolved afterward. Both engines exercise the same timing.
            for(u32 i=0;i<64;++i)
            {gpu.WriteVRAM_AOBJ<u8>(i,1);gpu.WriteVRAM_BOBJ<u8>(i,1);}
            for(u32 e=0;e<2;++e)
                reinterpret_cast<u16*>(gpu.Palette+(e?0x600:0x200))[1]=0x7FFF;
            gpu.VCount=y;renderer->DrawSprites(y);
            for(u32 i=0;i<64;++i)
            {gpu.WriteVRAM_AOBJ<u8>(i,2);gpu.WriteVRAM_BOBJ<u8>(i,2);}
            for(u32 e=0;e<2;++e)
            {
                auto* palette=reinterpret_cast<u16*>(gpu.Palette+(e?0x600:0x200));
                palette[1]=(y&1)?0x001F:0x03E0;palette[2]=0x7C00;
            }
            renderer->DrawScanline(y);
        }
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
        renderer->SyncVRAMCapture(1,0,3,true,false);
        void *top,*bottom;if(!renderer->GetFramebuffers(&top,&bottom))return false;
        std::vector<u32> frames(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
        frames.insert(frames.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
        if(!enhanced)
        {guest.assign(gpu.VRAM_B,gpu.VRAM_B+DisplayCaptureLayout::BankBytes);nativeFrames=std::move(frames);continue;}
        if(!Check(frames==nativeFrames,"GPU OBJ artwork preserves both native framebuffers")||
           !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_B),"GPU OBJ artwork preserves every guest capture byte"))return false;
        int width,height;if(!renderer->GetPresentationFramebuffers(&top,&bottom,width,height)||width!=512)return false;
        std::vector<u32> captured;
        int cw,ch;if(!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,
            cw,ch,captured,nullptr,nullptr)||cw!=512)return false;
        for(s32 y=0;y<height;++y)for(s32 x=0;x<width;++x)
        {
            u32 expected=0xFF000000;
            if(x<32&&y<32)
            {
                const s32 nx=matrix[0]*(2*x+1-32)+matrix[1]*(2*y+1-32)+4096;
                const s32 ny=matrix[2]*(2*x+1-32)+matrix[3]*(2*y+1-32)+4096;
                if(nx>=0&&ny>=0&&nx<8192&&ny<8192)expected=(y/2)&1?0xFF0000FB:0xFF00FB00;
            }
            const u32 bgra=(expected&0xFF00FF00)|((expected&255)<<16)|((expected>>16)&255);
            if(!Check(static_cast<u32*>(top)[y*width+x]==bgra&&static_cast<u32*>(bottom)[y*width+x]==bgra&&
                      captured[y*width+x]==expected,"native OBJ source timing, queued palette revisions or recapture differs"))return false;
        }
        oam[0]|=0x1000;oam[512]|=0x1000;
        gpu.GPU2D_A.OBJMosaicLine=gpu.GPU2D_B.OBJMosaicLine=0;
        gpu.VCount=0;renderer->DrawSprites(0);renderer->DrawScanline(0);renderer->SwapBuffers();
        if(!Check(renderer->GetPresentationFramebuffers(&top,&bottom,width,height)&&width==512,
            "qualified 2x affine 1x1 OBJ mosaic keeps enhanced presentation"))return false;
        oam[0]=oam[512]=0x2000; // ordinary, untransformed 8bpp sprite
        gpu.VCount=0;renderer->DrawSprites(0);renderer->DrawScanline(0);renderer->SwapBuffers();
        if(!Check(renderer->GetPresentationFramebuffers(&top,&bottom,width,height)&&width==512,
            "ordinary sprites must not change scanout dimensions"))return false;
    }
    return true;
}

bool TestMixedOBJSourcePages()
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());if(!renderer)return false;
    gpu.ScreensEnabled=gpu.ScreenSwap=true;gpu.GPU2D_A.Enabled=gpu.GPU2D_B.Enabled=true;
    auto& engine=gpu.GPU2D_A;
    Vertex vertices[3]{};melonDS::Polygon triangle{};SetTriangle(gpu.GPU3D,triangle,vertices);
    for(auto& vertex:vertices) { vertex.FinalPosition[1]+=60;vertex.HiresPosition[1]+=60*16; }
    const auto capture=[&](u32 control)
    {
        gpu.CaptureCnt=control|(1u<<31);gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
        for(u32 y=0;y<192;++y) {gpu.VCount=y;renderer->DrawSprites(y);renderer->DrawScanline(y);}
        gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
        renderer->SyncVRAMCapture((control>>16)&3,0,3,true,false);
    };
    std::vector<u8> guest;
    std::vector<u32> nativeFrames;
    for(bool enhanced:{false,true})
    {
        RendererSettings settings{};settings.ScaleFactor=enhanced?2:1;
        settings.VulkanHighResolutionCapture=enhanced;renderer->SetRenderSettings(settings);
        gpu.MapVRAM_AB(0,0x80);gpu.MapVRAM_AB(1,0x80);
        engine.DispCnt=1u<<16;engine.LayerEnable=0;engine.OBJEnable=false;
        renderer->Start3DRendering();capture(1u<<24); // 128x128 capture, one 32-KiB block
        int width=0,height=0;std::vector<u32> retained;
        if(enhanced&&!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank0,
            width,height,retained,nullptr,nullptr))return false;
        gpu.MapVRAM_AB(0,0x82);
        // The first eight source rows belong to the retained 128-wide capture;
        // the remaining 56 are ordinary bitmap artwork in the following block.
        for(u32 y=128;y<184;++y)for(u32 x=16;x<80;++x)
            gpu.WriteVRAM_AOBJ<u16>(y*256+x*2,0x83E0);
        auto* oam=reinterpret_cast<u16*>(gpu.OAM);
        for(u32 i=0;i<128;++i)oam[i*4]=0x200;
        oam[0]=40|0xC00;oam[1]=32|0xC000;oam[2]=0xF0F2;
        *reinterpret_cast<u16*>(gpu.Palette)=0x7C00;
        engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=16;engine.OBJEnable=true;
        capture((1u<<16)|(3u<<20));
        void *top,*bottom;if(!renderer->GetFramebuffers(&top,&bottom))return false;
        std::vector<u32> frames(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
        frames.insert(frames.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
        if(!enhanced)
        {guest.assign(gpu.VRAM_B,gpu.VRAM_B+DisplayCaptureLayout::BankBytes);nativeFrames=std::move(frames);continue;}
        if(!Check(frames==nativeFrames&&std::equal(guest.begin(),guest.end(),gpu.VRAM_B),
            "mixed OBJ source pages preserve native framebuffers and guest VRAM"))return false;
        std::vector<u32> actual;
        if(!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,
            width,height,actual,nullptr,nullptr))return false;
        for(s32 y=0;y<height;++y)for(s32 x=0;x<width;++x)
        {
            u32 expected=0xFFFB0000;
            const s32 dx=x-64,dy=y-80;
            if(dx>=0&&dy>=0&&dx<128&&dy<128)
            {
                if(dy>=16)expected=0xFF00FB00;
                else
                {
                    const u32 sample=retained[(240+dy)*256+32+dx];
                    if(sample>>24)expected=sample;
                }
            }
            if(!Check(actual[y*width+x]==expected,"mixed retained/native OBJ pages lose source pixels or subpixel phase"))return false;
        }
    }
    return true;
}

bool TestCombinedRecapture()
{
    for(bool vramDisplay : {false,true})
    {
        auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
        gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
        auto* renderer=dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
        if(!renderer)return false;
        Vertex vertices[3]{};melonDS::Polygon triangle{};
        SetTriangle(gpu.GPU3D,triangle,vertices);
        gpu.ScreensEnabled=true;gpu.ScreenSwap=true;
        gpu.GPU2D_A.Enabled=gpu.GPU2D_B.Enabled=true;
        auto& engine=gpu.GPU2D_A;
        const auto paint=[&](u32 channel)
        {
            for(auto& vertex:vertices)for(u32 c=0;c<3;++c)vertex.FinalColor[c]=c==channel?511:0;
            renderer->Start3DRendering();
        };
        const auto capture=[&](u32 control,bool scene)
        {
            gpu.CaptureCnt=control|(1u<<31);gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
            for(u32 y=0;y<192;++y)
            {
                gpu.VCount=y;
                if(scene)for(u32 bg=0;bg<2;++bg)
                {
                    engine.BGXRefInternal[bg]=(bg?-8:8)*256;
                    engine.BGYRefInternal[bg]=y*256;
                }
                renderer->DrawSprites(y);renderer->DrawScanline(y);
            }
            gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer->SwapBuffers();
            renderer->SyncVRAMCapture((control>>16)&3,0,3,true,false);
        };
        const auto expand=[](u32 color){const u32 rgb=color&0x003F3F3F;return (rgb<<2)|((rgb>>4)&0x00030303)|0xFF000000;};
        std::array<std::vector<u8>,2> nativeVRAM;
        std::array<std::vector<u32>,2> nativeFrames;
        RendererSettings settings{};settings.ScaleFactor=2;
        for(bool enhanced : {false,true})
        {
            settings.VulkanHighResolutionCapture=enhanced;
            // Capture must work even without the live-LCD presentation option.
            renderer->SetRenderSettings(settings);
            gpu.MapVRAM_AB(0,0x80);gpu.MapVRAM_AB(1,0x80);
            std::memset(gpu.VRAM_B,0,DisplayCaptureLayout::BankBytes);
            engine.DispCnt=1u<<16;engine.LayerEnable=0;engine.BlendCnt=0;
            paint(0);capture((3u<<20)|(1u<<24),false);
            int width=0,height=0;std::vector<u32> red;
            if(enhanced&&!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank0,
                width,height,red,nullptr,nullptr))return false;
            gpu.MapVRAM_AB(0,0x81);
            engine.DispCnt=((vramDisplay?2u:1u)<<16)|(1u<<18)|5|8;engine.LayerEnable=13;
            engine.BGCnt[0]=1;engine.BGCnt[2]=0x4084;engine.BGCnt[3]=0x4086;
            engine.BlendCnt=4|(1u<<8)|(1u<<6);engine.EVA=engine.EVB=8;
            for(u32 bg=0;bg<2;++bg)
            {engine.BGRotA[bg]=engine.BGRotD[bg]=256;engine.BGRotB[bg]=engine.BGRotC[bg]=0;}
            gpu.MasterBrightnessA=(1u<<14)|16;
            std::vector<u32> previous;
            for(u32 stage=0;stage<2;++stage)
            {
                paint(stage?1:2);
                const u32 control=(1u<<16)|(3u<<20)|(stage?((2u<<29)|5|(11u<<8)):0);
                capture(control,true);
                void *top,*bottom;
                if(!renderer->GetFramebuffers(&top,&bottom))return false;
                std::vector<u32> frame(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
                frame.insert(frame.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
                if(!enhanced)
                {
                    nativeVRAM[stage].assign(gpu.VRAM_B,gpu.VRAM_B+DisplayCaptureLayout::BankBytes);
                    nativeFrames[stage]=std::move(frame);
                    continue;
                }
                if(!Check(std::equal(nativeVRAM[stage].begin(),nativeVRAM[stage].end(),gpu.VRAM_B),
                    "combined re-capture preserves every guest VRAM byte")||
                    !Check(frame==nativeFrames[stage],"combined re-capture preserves both native framebuffers"))return false;
                std::vector<u32> actual;
                if(!renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,
                    width,height,actual,nullptr,nullptr)||width!=512||height!=384)return false;
                std::vector<u32> expected(actual.size());
                for(int y=0;y<height;++y)for(int x=0;x<width;++x)
                {
                    const bool front=x+16<width&&(red[y*width+x+16]>>24);
                    const bool live=(red[y*width+x]>>24)!=0;
                    const bool rear=x>=16&&(red[y*width+x-16]>>24);
                    const u32 shift=stage?8:16;
                    u32 color=front?(live?32|(32u<<shift):63u):live?63u<<shift:rear?63u:0u;
                    if(stage)color=UnpackCaptureColor(BlendCaptureColor(PackCaptureColor(color|0xFF000000),
                        PackCaptureColor(previous[y*width+x]),5,11));
                    expected[y*width+x]=color|0xFF000000;
                    if(actual[y*width+x]!=expand(color))
                    {
                        std::fprintf(stderr,"combined re-capture display=%u stage=%u x=%d y=%d actual=%08x expected=%08x\n",
                            vramDisplay,stage,x,y,actual[y*width+x],expand(color));return false;
                    }
                }
                previous=std::move(expected);
            }
        }
    }
    return true;
}

bool TestSSAODepthPlanes()
{
    Vertex vertices[4]{};
    melonDS::Polygon face{};
    face.NumVertices = 4;
    // A quad with a fractional screen origin. The depth doubles
    // from left to right, so Z and reciprocal W have different midpoints.
    for (int i = 0; i < 4; ++i)
    {
        const bool right = i == 1 || i == 2;
        auto& v = vertices[i];
        v.FinalPosition[0] = right ? 24 : 8;
        v.FinalPosition[1] = i >= 2 ? 24 : 8;
        for (int axis = 0; axis < 2; ++axis)
            v.HiresPosition[axis] = v.FinalPosition[axis] * 16 + 8;
        face.Vertices[i] = &v;
        face.FinalZ[i] = right ? 8192 : 4096;
    }
    for (bool hires : {false, true})
    {
        const float middle = hires ? 66.0f : 64.0f;
        face.WBuffer = false;
        const auto z = FitSSAODepthPlane(face, 4, hires);
        face.WBuffer = true;
        const auto w = FitSSAODepthPlane(face, 4, hires);
        if (!Check(z.Valid && z.Dy == 0 && z.Dx * middle + z.Constant == 6144.0f,
                   "SSAO interpolates projected Z at raster scale") ||
            !Check(w.Valid && w.Dy == 0 && w.Dx * middle + w.Constant == 3.0f / 16384.0f,
                   "SSAO interpolates reciprocal W at raster scale")) return false;
    }
    // Both axes expanded, with a vertically centered native source.
    for (int i = 0; i < 4; ++i)
    {
        vertices[i].NativeSourceValid = true;
        vertices[i].NativeSourcePosition[1] = vertices[i].HiresPosition[1];
        face.FinalZ[i] = 4096 + (i >= 2 ? 1024 : 0) + (i == 1 || i == 2 ? 2048 : 0);
    }
    face.WBuffer = false;
    const auto wide = FitSSAODepthPlane(face, 4, true, 320, 224);
    if (!Check(wide.Valid && wide.Dx == 25.6f && wide.Dy == 16.0f &&
               wide.Dx * 82.5f + wide.Dy * 130.0f + wide.Constant == 5632.0f,
               "SSAO depth follows the expanded subpixel projection")) return false;
    face.WBuffer = true;
    face.FinalZ[0] = 0;
    if (!Check(!FitSSAODepthPlane(face, 4, true).Valid, "SSAO rejects zero W")) return false;
    face.WBuffer = false;
    for (auto& v : vertices) v.FinalPosition[1] = 8;
    return Check(!FitSSAODepthPlane(face, 4, false).Valid, "SSAO falls back on collinear vertices");
}

// A small depth step should darken the LCD only. Toggle the preference in
// place to catch stale descriptors, cached images and leaked capture shading.
bool TestVulkanSSAO(bool wBuffer, int scale, bool native3D = false, bool filtered = false, bool retain = true)
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    gpu.ScreensEnabled = gpu.ScreenSwap = gpu.GPU2D_A.Enabled = true;
    gpu.GPU2D_A.DispCnt = (1u << 16) | 0x108;
    gpu.GPU2D_A.LayerEnable = 1;
    gpu.MapVRAM_AB(0, 0x80);

    TestScenes::SSAOScene scene(gpu.GPU3D);
    scene.SetWBuffer(wBuffer);

    RendererSettings settings{};
    settings.ScaleFactor = scale;
    settings.VulkanHighResolutionCapture = retain;
    settings.TextureFilter.Anisotropy = filtered ? 4 : 1;
    settings.VulkanFinalNativeUpscale = settings.VulkanFinal3DResolve = native3D;
    settings.WholeScene2D.FinalUpscaleRender3DNative = native3D;
    auto& raster = VulkanScanoutProbe::Raster(*renderer);
    std::vector<u32> reference, captured, previous, raw;
    std::vector<u16> guest;
    for (int strength : {-1, 100, 200, 400, 0, -1})
    {
        const bool enabled = strength > 0;
        settings.SSAO = strength >= 0;
        settings.SSAOStrength = settings.SSAO ? strength : RendererSettings::DefaultSSAOStrength;
        renderer->SetRenderSettings(settings);
        if (!raw.empty())
        {
            const auto* prior = raster.ReadNativeRaster();
            if (!Check(prior && std::equal(raw.begin(), raw.end(), prior),
                       "SSAO toggle keeps the previous guest image until the next draw")) return false;
        }
        const auto before = raster.GetRasterFrameStats();
        const auto enhancedBefore = raster.GetPresentationRasterFrameStats();
        renderer->Start3DRendering();
        const bool separate = filtered || (scale > 1 && (!native3D || retain));
        if (!Check(raster.GetRasterFrameStats().Rendered == before.Rendered + 1 &&
                   raster.GetPresentationRasterFrameStats().Rendered == enhancedBefore.Rendered + unsigned(separate),
                   "SSAO adds no geometry pass to native or enhanced rendering")) return false;
        const auto capture = raster.GetNativePresentationRaster();
        const auto display = raster.GetNativePresentationRaster(false);
        const bool litNative = enabled && (native3D || (scale == 1 && !filtered));
        if (!Check(capture && display && capture->Revision == display->Revision &&
                   (capture->Image != display->Image) == litNative,
                   "shared native submission supplies distinct unshaded and shaded images")) return false;
        if (litNative && !separate)
        {
            const auto stats = raster.GetRasterFrameStats();
            gpu.GPU3D.RenderFrameIdentical = true;
            renderer->Start3DRendering();
            gpu.GPU3D.RenderFrameIdentical = false;
            const auto cached = raster.GetNativePresentationRaster(false);
            if (!Check(cached && cached->Revision == display->Revision &&
                       raster.GetRasterFrameStats().Reused == stats.Reused + 1 &&
                       raster.GetRasterFrameStats().Rendered == stats.Rendered,
                       "identical guest geometry reuses both native outputs")) return false;
        }
        constexpr u32 pixel = 48 * 256 + 39;
        constexpr u32 address = 0x06800000 + 2 * pixel;
        const bool midFrame = scale == 1 && !filtered && !WideMelon::Enabled();
        if (midFrame) nds->ARM9Write16(address, 0x1357);
        gpu.CaptureCnt = (1u << 31) | (3u << 20);
        gpu.StartScanline(0);
        nds->CancelEvent(Event_LCD);
        for (u32 y = 0; y < 192; ++y)
        {
            gpu.VCount = y;
            renderer->DrawScanline(y);
            if (midFrame && y == 80)
            {
                const u16 value = nds->ARM9Read16(address);
                if (!Check(value != 0x1357 && (value & 31) && (guest.empty() || value == guest[pixel]),
                           "ARM9 sees the unshaded contact edge before capture completes")) return false;
            }
        }
        gpu.StartScanline(192);
        nds->CancelEvent(Event_LCD);
        renderer->SwapBuffers();
        renderer->SyncVRAMCapture(0, 0, 3, true, false);
        void *top = nullptr, *bottom = nullptr;
        int width = 0, height = 0;
        if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) &&
                   top && width == WideMelon::Width() * scale && height == WideMelon::Height() * scale,
                   "SSAO LCD available")) return false;
        const auto* pixels = static_cast<const u32*>(top);
        const std::vector<u32> lcd(pixels, pixels + width * height);
        std::vector<u32> bank;
        if (((scale > 1 && retain) || filtered) && !Check(renderer->ReadWholeScene2DDebugView(0, WholeScene2DDebugView::CaptureOutput256Bank0,
                width, height, bank, nullptr, nullptr) && bank.size() == 256u * 192 * scale * scale,
                "SSAO enhanced capture available")) return false;
        const auto* vram = reinterpret_cast<const u16*>(gpu.VRAM_A);
        const auto* native = raster.ReadNativeRaster();
        if (!Check(native != nullptr, "SSAO native readback available")) return false;
        if (raw.empty()) raw.assign(native, native + 256 * 192);
        if (!Check(std::equal(raw.begin(), raw.end(), native) &&
                   std::equal(raw.begin() + 256 * 48, raw.begin() + 256 * 49, raster.GetLine(48)),
                   "SSAO preserves packed native 3D pixels and line reads")) return false;
        if (reference.empty())
        {
            reference = lcd;
            captured = bank;
            guest.assign(vram, vram + 256 * 192);
            if (!Check(std::any_of(guest.begin(), guest.end(), [](u16 v) { return (v & 31) != 0; }),
                       "SSAO control captures visible scene pixels")) return false;
        }
        if (strength >= 200 && !Check(scene.HalfStrength(reference, previous, lcd),
                                     "Doubling SSAO strength doubles the LCD shadow")) return false;
        if (enabled) previous = lcd;
        if (!Check(enabled ? scene.HasContactShadow(reference, lcd, scale) : reference == lcd,
                   "SSAO reaches the center and expanded LCD margin") ||
            !Check(bank == captured && std::equal(guest.begin(), guest.end(), vram),
                   "SSAO preserves enhanced and guest captures")) return false;
    }
    return true;
}

bool TestExpandedSSAO()
{
    const auto saved = WideMelon::CurrentConfiguration();
    for (auto view : {WideMelon::Configuration{342, 192}, WideMelon::Configuration{320, 224}})
    {
        view.Target = WideMelon::Both;
        WideMelon::ApplyConfiguration(view);
        const bool ok = TestVulkanSSAO(false, 2) && TestVulkanSSAO(true, 2) &&
                        TestVulkanSSAO(false, 1) && TestVulkanSSAO(true, 1);
        WideMelon::ApplyConfiguration(saved);
        if (!ok) return false;
    }
    return true;
}

bool TestCaptureTextures(const Vulkan::Context& context, int scale, bool scaleTextures = false, bool postprocessing = false)
{
    if (!VulkanRenderer3D::CaptureTexturesSupported(context))
        return true;

    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!Check(renderer != nullptr, "capture texture renderer initializes"))
        return false;
    RendererSettings settings {};
    settings.ScaleFactor = scale;
    settings.VulkanHighResolutionCapture = true;
    settings.VulkanFinalNativeUpscale = postprocessing;
    settings.VulkanFinal3DResolve = postprocessing;
    settings.TextureScaling.Enabled = scaleTextures;
    if(scaleTextures)
    {
        // Capture-backed textures must retain native addressing/physical
        // subpixel phase even when ordinary atlas filtering is enabled.
        settings.TextureFilter.Anisotropy=4;
        settings.TextureFilter.MipmapAlphaHandling=true;
        settings.TextureFilter.MipmapSubrectHandling=true;
        settings.TextureScaling.EdgeExtendUnusedMargins=true;
        settings.TextureScaling.ReconstructCompatible3D=true;
        settings.TextureScaling.ReconstructCompatible3DEdgeContext=true;
        settings.TextureScaling.ReconstructCompatible3DFractionalAlpha=true;
    }
    renderer->SetRenderSettings(settings);

    gpu.ScreensEnabled = true;
    gpu.ScreenSwap = true;
    gpu.GPU2D_A.Enabled = true;
    gpu.GPU2D_A.DispCnt = (1u << 16) | 8;
    gpu.GPU2D_A.LayerEnable = 1;
    if (postprocessing)
    {
        // Completed-screen postprocessing requires normal rows on both LCDs.
        // The default disabled Engine B intentionally uses the native fallback.
        gpu.GPU2D_B.Enabled = true;
        gpu.GPU2D_B.DispCnt = 1u << 16;
        gpu.GPU2D_B.LayerEnable = 0;
    }
    gpu.MapVRAM_AB(0, 0x80);
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    SetTriangle(gpu.GPU3D, triangle, vertices);
    vertices[0].FinalColor[1] = 511;
    vertices[1].FinalColor[2] = 511;
    renderer->Start3DRendering();
    gpu.CaptureCnt = (1u << 31) | (3u << 20) | (1u << 24);
    gpu.StartScanline(0);
    nds->CancelEvent(Event_LCD);
    for (u32 y = 0; y < 192; ++y)
    {
        gpu.VCount = y;
        renderer->DrawScanline(y);
    }
    gpu.StartScanline(192);
    nds->CancelEvent(Event_LCD);
    renderer->SwapBuffers();
    renderer->SyncVRAMCapture(0,0,3,true,false);

    int width = 0, height = 0;
    std::vector<u32> captured;
    if (postprocessing)
    {
        void *top = nullptr, *bottom = nullptr;
        if (!Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) &&
            width == 256 * scale && height == 192 * scale && renderer->GetFinalFilterScreens() > 0,
            "high-resolution postprocessing publishes the requested display extent")) return false;
    }
    if (!Check(renderer->ReadWholeScene2DDebugView(0, WholeScene2DDebugView::CaptureOutput256Bank0,
                                                  width, height, captured, nullptr, nullptr),
               "capture texture retains its source samples"))
        return false;
    // The raster debug export rounds RGB6 to RGB8. Normalize the capture
    // export's bit expansion to that encoding while retaining all six bits.
    for (auto& color : captured)
    {
        const auto rgb8 = [](u32 channel) { return ((channel >> 2) * 255 + 31) / 63; };
        color = (color & 0xFF000000) | rgb8(color & 255) |
            (rgb8((color >> 8) & 255) << 8) | (rgb8((color >> 16) & 255) << 16);
    }
    const std::vector<u16> guest(reinterpret_cast<u16*>(gpu.VRAM_A),
                                 reinterpret_cast<u16*>(gpu.VRAM_A) + 256 * 192);

    gpu.MapVRAM_AB(0, 0x83);
    Vertex quadVertices[4] {};
    melonDS::Polygon quad {};
    constexpr s32 positions[4][2] = {{0, 0}, {0, 192}, {256, 192}, {256, 0}};
    for (int v = 0; v < 4; ++v)
    {
        for (int axis = 0; axis < 2; ++axis)
        {
            quadVertices[v].FinalPosition[axis] = positions[v][axis];
            quadVertices[v].HiresPosition[axis] = positions[v][axis] * 16;
            quadVertices[v].TexCoords[axis] = positions[v][axis] * 16;
        }
        std::fill_n(quadVertices[v].FinalColor, 3, 511);
        quad.Vertices[v] = &quadVertices[v];
        quad.FinalW[v] = 1024;
        quad.FinalZ[v] = 0x400000;
    }
    quad.NumVertices = 4;
    quad.VTop = 0;
    quad.VBottom = 1;
    quad.FacingView = true;
    quad.Attr = 31u << 16;
    constexpr u32 bitmapTexture = (7u << 26) | (5u << 20) | (5u << 23);
    quad.TexParam = bitmapTexture;
    gpu.GPU3D.RenderPolygonRAM[0] = &quad;
    gpu.GPU3D.RenderDispCnt = 1;
    const auto read = [&](std::vector<u32>& result)
    {
        renderer->Start3DRendering();
        return renderer->ReadWholeScene2DDebugView(0, WholeScene2DDebugView::Direct3D,
                                                    width, height, result, nullptr, nullptr);
    };
    const auto nativeFrame = [&]
    {
        for (u32 y = 0; y < 192; ++y)
        {
            gpu.VCount = y;
            renderer->DrawScanline(y);
        }
        renderer->SwapBuffers();
        void* top;
        void* bottom;
        renderer->GetFramebuffers(&top, &bottom);
        const auto* pixels = static_cast<const u32*>(top);
        return std::vector<u32>(pixels, pixels + 256 * 192);
    };

    // Compute rasterization retains DS 12.4 texture coordinates. A 3x
    // sample at one third of a texel is rounded down before texture lookup.
    const auto sampleCoordinate = [scale](int value) { return (value * 16 / scale) * scale / 16; };
    std::vector<u32> expectedCapture(captured.size());
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            expectedCapture[y * width + x] = captured[sampleCoordinate(y) * width + sampleCoordinate(x)];
    std::vector<u32> enhanced;
    const bool enhancedReady = read(enhanced);
    if (enhancedReady && enhanced != expectedCapture)
    {
        u32 count = 0;
        for (u32 i = 0; i < enhanced.size(); ++i)
            if (enhanced[i] != expectedCapture[i])
            {
                if (count < 12)
                    std::fprintf(stderr, "capture texture (%u,%u): %08x expected %08x\n",
                                 i % width, i / width, enhanced[i], expectedCapture[i]);
                ++count;
            }
        std::fprintf(stderr, "capture texture differences: %u\n", count);
    }
    if (!Check(enhancedReady && enhanced == expectedCapture,
               "3D bitmap texture reproduces every retained RGB6 capture sample"))
        return false;
    const auto native = nativeFrame();

    for (int axis : {0, 1})
        for (bool mirror : {false, true})
            for (int offset : {-256, 256})
            {
                quad.TexParam = bitmapTexture | (1u << (16 + axis)) | (mirror ? 1u << (18 + axis) : 0);
                for (int v = 0; v < 4; ++v)
                    for (int coordinate = 0; coordinate < 2; ++coordinate)
                        quadVertices[v].TexCoords[coordinate] =
                            (positions[v][coordinate] + (coordinate == axis ? offset : 0)) * 16;
                std::vector<u32> repeated;
                if (!Check(read(repeated), "repeating capture texture renders"))
                    return false;
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                    {
                        const int sx = mirror && axis == 0 ? width - 1 - sampleCoordinate(x) : sampleCoordinate(x);
                        const int sy = mirror && axis == 1 ? 256 * scale - 1 - sampleCoordinate(y) : sampleCoordinate(y);
                        const u32 expected = sy < height ? captured[sy * width + sx] : 0;
                        if (repeated[y * width + x] != expected)
                        {
                            std::fprintf(stderr, "capture repeat scale %d axis %d mirror %d offset %d (%d,%d): %08x expected %08x\n",
                                         scale, axis, mirror, offset, x, y, repeated[y * width + x], expected);
                            return Check(false, "capture repeat and mirror preserve both axes across positive and negative periods");
                        }
                    }
            }

    quad.TexParam = bitmapTexture | 0xFFFF;
    for (int v = 0; v < 4; ++v)
        for (int axis = 0; axis < 2; ++axis)
            quadVertices[v].TexCoords[axis] = positions[v][axis] * 16;
    std::vector<u32> wrapped;
    if (!Check(read(wrapped), "texture addresses can wrap across the VRAM texture space"))
        return false;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const int sx = sampleCoordinate(x), sy = sampleCoordinate(y);
            const u32 address = ((sy / scale) * 256 + sx / scale - 4) & 0x3FFFF;
            const u32 expected = address < 256 * 192
                ? captured[((address / 256) * scale + sy % scale) * width + (address % 256) * scale + sx % scale] : 0;
            if (!Check(wrapped[y * width + x] == expected,
                       "captured and native texels share a texture across address wrap"))
                return false;
        }

    // The bottom 64 rows were outside the capture. Ordinary texture data
    // remains available beside the enhanced capture in the same texture.
    auto* vram = reinterpret_cast<u16*>(gpu.VRAM_A);
    std::fill_n(vram + 256 * 192, 256 * 64, 0x83E0);
    for (u32 y = 192; y < 256; ++y)
        gpu.VRAMDirty[0][y] = true;
    gpu.NotifyVRAMWrite(0, 256 * 192 * sizeof(u16), 256 * 64 * sizeof(u16), true);
    quad.TexParam = bitmapTexture;
    for (int v = 0; v < 4; ++v)
        quadVertices[v].TexCoords[1] = (positions[v][1] + 64) * 16;
    std::vector<u32> partial;
    if (!Check(read(partial) && partial[(160 * scale) * width + 50 * scale] == 0xFF00FF00,
               "uncaptured texture pages use current native VRAM pixels"))
        return false;

    for (int v = 0; v < 4; ++v)
        quadVertices[v].TexCoords[1] = positions[v][1] * 16;
    settings.VulkanHighResolutionCapture = false;
    if(scale==1)settings.TextureFilter.Anisotropy=1; // 1x filtered display retains capture products automatically.
    renderer->SetRenderSettings(settings);
    std::vector<u32> ordinary;
    return Check(read(ordinary) && ordinary != enhanced && nativeFrame() == native &&
                 std::equal(guest.begin(), guest.end(), vram),
                 "enhanced texture sampling preserves native framebuffer pixels and guest RGB555");
}


bool TestNativeCaptureSpriteProof()
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<SoftRenderer>(*nds));
    gpu.MapVRAM_AB(0,0x80);gpu.CaptureCnt=(1u<<31)|(3u<<20);
    gpu.StartScanline(0);nds->CancelEvent(Event_LCD);gpu.CaptureEnable=false;
    gpu.MapVRAM_AB(0,0x82);
    auto& engine=gpu.GPU2D_A;engine.Enabled=engine.OBJEnable=true;
    engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=16;
    auto* oam=reinterpret_cast<u16*>(gpu.OAM);for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    oam[0]=0xC00;oam[1]=0;oam[2]=0xF000;
    int history[16];engine.GetCaptureInfo_OBJ(history);
    if(!Check(history[0]!=-1,"native capture proof fixture must contain real guest capture history"))return false;
    ScanoutOBJPrefetch sprites;
    sprites.Latch(engine,oam,0);
    if(!Check(sprites.Count==1&&ScanoutOBJCaptureBacked(engine,engine.LayerEnable,engine.DispCnt,sprites),
        "capture provenance must survive without an enhanced capture product"))return false;
    oam[0]=0;oam[2]=0;
    sprites.Latch(engine,oam,0);
    return Check(sprites.Count==1&&!ScanoutOBJCaptureBacked(engine,engine.LayerEnable,engine.DispCnt,sprites),
        "palette sprites must not inherit unrelated bitmap capture provenance");
}

enum class EngineAChecks { All, Enhanced, ResolveSettings, HybridSettings, OverlaySettings, CleanLegacySettings, NativeStackSettings, NativeProducerSettings, LiveArtworkSettings, HighResSettings, ForegroundSettings, RawUnderlaySettings, SlowdownSettings, SourceTintSettings };
bool TestEngineAPresentation(const Vulkan::Context& context, EngineAChecks checks = EngineAChecks::All)
{
    const bool enhancedOnly=checks!=EngineAChecks::All;
    const bool resolveSettingsOnly=checks==EngineAChecks::ResolveSettings;
    const bool hybridSettingsOnly=checks==EngineAChecks::HybridSettings;
    const bool overlaySettingsOnly=checks==EngineAChecks::OverlaySettings;
    const bool cleanLegacyOnly=checks==EngineAChecks::CleanLegacySettings;
    const bool nativeStackOnly=checks==EngineAChecks::NativeStackSettings;
    const bool nativeProducerOnly=checks==EngineAChecks::NativeProducerSettings;
    const bool liveArtworkOnly=checks==EngineAChecks::LiveArtworkSettings;
    const bool highResOnly=checks==EngineAChecks::HighResSettings;
    const bool foregroundOnly=checks==EngineAChecks::ForegroundSettings;
    const bool rawUnderlayOnly=checks==EngineAChecks::RawUnderlaySettings;
    u32 unsafeForegroundBlend=0;
    bool liveArtworkText=false;
    bool filteredNativeProducer=false;
    const bool slowdown=checks==EngineAChecks::SlowdownSettings;
    bool bitmapFrame=false, changingFrame=true;
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!Check(renderer != nullptr, "Engine A renderer initializes"))
        return false;

    gpu.ScreensEnabled = true;
    gpu.GPU2D_A.Enabled = true;
    gpu.GPU2D_A.OBJEnable = true;
    gpu.GPU2D_B.Enabled = true;
    gpu.GPU3D.SetEnabled(true, true);
    gpu.MapVRAM_AB(0, 0x80);
    gpu.MapVRAM_AB(1, 0x82);
    gpu.MapVRAM_CD(2, 0x81);
    auto* palette = reinterpret_cast<u16*>(gpu.Palette);
    palette[0] = 0x7C00;
    palette[0x101] = 0x03E0;
    palette[2] = 0x4210;
    palette[3] = 0x7C1F;
    palette[4] = 0x03FF;
    std::memset(gpu.VRAM_C + 32, 0x20, 32);
    std::fill_n(reinterpret_cast<u16*>(gpu.VRAM_C + 0x800), 1024, 1);
    std::memset(gpu.VRAM_C + 64, 0x30, 32);
    std::memset(gpu.VRAM_C + 96, 0x04, 32);
    std::fill_n(reinterpret_cast<u16*>(gpu.VRAM_C + 0x1000), 1024, 2);
    std::fill_n(reinterpret_cast<u16*>(gpu.VRAM_C + 0x1800), 1024, 3);
    gpu.VRAMDirty[2].SetRange(0, 8);
    auto* oam = reinterpret_cast<u16*>(gpu.OAM);
    for (int sprite = 0; sprite < 128; ++sprite)
        oam[sprite * 4] = 0x0200;
    oam[0] = 40 | 0x0400;
    oam[1] = 20;
    oam[2] = 0;
    std::memset(gpu.VRAM_B, 0x11, 32);
    gpu.VRAMDirty[1][0] = true;

    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    bool hiresCoordinates = false;
    const auto frame = [&](bool enabled, bool mixed, bool capture, int scale = 1,
                           RendererSettings::GLScaleAlgorithm algorithm = RendererSettings::GLScaleAlgorithm::Spline36,
                           bool finalNative = false, bool configure = true, u32 mutation = 0, bool rawLayers = false,
                           bool subDisplayOff = false,
                           const RendererSettings::WholeScene2DScaleSettings* resolvePolicy = nullptr,
                           RendererSettings::WholeScene2DScaleMode sceneMode = RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale,
                           bool nativeImageOnly = false,bool pure2D=false)
    {
        RendererSettings settings {};
        settings.HiresCoordinates = hiresCoordinates;
        settings.ScaleFactor = scale;
        settings.VulkanHighResolutionCapture = enabled && capture && scale > 1;
        if(cleanLegacyOnly||liveArtworkOnly||rawUnderlayOnly)settings.VulkanHighResolutionCapture=enabled&&scale>1;
        settings.VulkanFinalNativeUpscale = finalNative || nativeImageOnly || algorithm != RendererSettings::GLScaleAlgorithm::Spline36;
        settings.VulkanFinal3DResolve = finalNative && (scale > 1 || checks == EngineAChecks::SourceTintSettings);
        settings.VulkanSceneMode = sceneMode;
        if (resolvePolicy) settings.WholeScene2D = *resolvePolicy;
        settings.VulkanFinalUpscaleAlgorithm = algorithm;
        settings.VulkanOrdinaryLayerReconstruction = rawLayers && !finalNative;
        if(cleanLegacyOnly||(nativeProducerOnly&&filteredNativeProducer)){
            settings.TextureFilter.Anisotropy=4;settings.TextureFilter.MipDepth=RendererSettings::TextureFilterMipDepth::Min32;
            settings.TextureFilter.BinaryAlphaHandling=settings.TextureFilter.MipmapAlphaHandling=true;
            settings.TextureScaling.FrequentChangePolicy=true;
        }
        if (subDisplayOff) gpu.GPU2D_B.DispCnt = 0;
        if (configure)
        {
            renderer->SetRenderSettings(settings);
            SetTriangle(gpu.GPU3D, triangle, vertices);
            for (auto& vertex : vertices)
                vertex.FinalColor[1] = 0;
            if(rawUnderlayOnly){triangle.Attr=15u<<16;for(auto& vertex:vertices)vertex.FinalColor[0]=337;}
            renderer->Start3DRendering();
        }
        gpu.CaptureCnt = capture ? (1u << 31) | (3u << 20) : 0;
        gpu.StartScanline(0);
        nds->CancelEvent(Event_LCD);
        for (u32 y = 0; y < 192; ++y)
        {
            if(y==96 && mutation==1)
            {
                gpu.CaptureCnt=(1u<<31)|(3u<<20);gpu.CaptureEnable=true;
                renderer->AllocCapture(0,0,256*192*2);
            }
            if(y==96 && mutation==2)
            {
                settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::XBRZ;
                renderer->SetRenderSettings(settings);
            }
            gpu.VCount = y;
            // Whole-LCD candidates require the main engine on one physical
            // display. Split-screen rejection has its own route regression.
            gpu.ScreenSwap = cleanLegacyOnly || liveArtworkOnly || y < 96;
            gpu.GPU2D_A.DispCnt = (1u << 16) | (pure2D || (mixed && y == 60) ? 0x1100 : 0x1108);
            gpu.GPU2D_A.LayerEnable = rawLayers ? 31 : mixed ? 19 : 17;
            if(liveArtworkOnly&&liveArtworkText){gpu.GPU2D_A.DispCnt|=1u<<9;gpu.GPU2D_A.LayerEnable|=2u;}
            gpu.GPU2D_A.BGCnt[0] = y & 1;
            gpu.GPU2D_A.BGCnt[1] = 0x100 | ((y >> 1) & 1);
            gpu.GPU2D_A.BGCnt[2] = 0x200 | ((y >> 2) & 3);
            gpu.GPU2D_A.BGCnt[3] = 0x300 | ((y >> 3) & 3);
            gpu.GPU2D_A.BlendCnt = mixed && (y & 1) ? (1u << 13) : (1u << 8) | (1u << 13);
            if(foregroundOnly&&unsafeForegroundBlend)gpu.GPU2D_A.BlendCnt=unsafeForegroundBlend;
            if (mixed && y % 3 == 0)
            {
                gpu.GPU2D_A.DispCnt |= 1u << 13;
                gpu.GPU2D_A.Win0Coords[0] = 19;
                gpu.GPU2D_A.Win0Coords[1] = 73;
                gpu.GPU2D_A.Win0Active = 1;
                gpu.GPU2D_A.WinCnt[0] = 0x33;
                gpu.GPU2D_A.WinCnt[2] = 0x12;
            }
            gpu.GPU2D_A.EVA = 8;
            gpu.GPU2D_A.EVB = 8;
            if (rawLayers)
            {
                gpu.GPU2D_A.BlendCnt = 63u | (63u<<8) | (((y/24)&3u)<<6);
                gpu.GPU2D_A.EVY = y%17;
            }
            if(slowdown) {
                auto& a=gpu.GPU2D_A;
                for(u32 bg=0;bg<4;++bg)a.BGCnt[bg]=0;
                a.BlendCnt=0;a.EVY=changingFrame?(y&1):0; // a real partial, with the effect disabled
                if(bitmapFrame) {
                    a.DispCnt=(1u<<16)|0x405;a.LayerEnable=4;
                    a.BGCnt[2]=(1<<14)|(1<<7)|4;
                    a.BGRotA[0]=a.BGRotD[0]=256;a.BGRotB[0]=a.BGRotC[0]=0;
                    a.BGXRefInternal[0]=0;a.BGYRefInternal[0]=y*256;
                    if(changingFrame && y && !(y%7))
                        gpu.WriteVRAM_ABG<u16>(0x06000000+2*(y*256+3),0x8000|(y*31));
                }
            }
            gpu.MasterBrightnessA = y < 64 ? 0 : y < 128 ? 0x4004 : 0x8008;
            gpu.GPU3D.SetRenderXPos(y < 64 ? 0 : y < 128 ? 4 : 508, 0x1FF);
            renderer->DrawSprites(y);
            renderer->DrawScanline(y);
        }
        gpu.StartScanline(192);
        nds->CancelEvent(Event_LCD);
        // The next raster may be queued before the completed frame reaches
        // the frontend. Its different color must never leak into that frame.
        SetTriangle(gpu.GPU3D, triangle, vertices);
        for (auto& vertex : vertices)
        {
            vertex.FinalColor[0] = 0;
            vertex.FinalColor[1] = 511;
        }
        renderer->Start3DRendering();
        renderer->SwapBuffers();
        if (capture) renderer->SyncVRAMCapture(0,0,3,true,false);
        void* top;
        void* bottom;
        renderer->GetFramebuffers(&top, &bottom);
        const auto* a = static_cast<const u32*>(top);
        const auto* b = static_cast<const u32*>(bottom);
        std::vector<u32> result(a, a + 256 * 192);
        result.insert(result.end(), b, b + 256 * 192);
        return result;
    };

    // Scanout scales the unbrightened RGB6 codes. Master brightness belongs
    // to the physical LCD and is applied after filtering. Test the scaler
    // with the same inputs and apply that last step independently on the CPU.
    const auto filterReference=[&](RendererSettings::GLScaleAlgorithm algorithm, std::vector<u32>& result) {
        std::vector<u32> input[2];
        int w=0,h=0;
        for (unsigned screen=0;screen<2;++screen) {
            const auto view=screen ? WholeScene2DDebugView::FinalUpscaleInputBottom : WholeScene2DDebugView::FinalUpscaleInputTop;
            if (!renderer->ReadWholeScene2DDebugView(screen,view,w,h,input[screen]) || w!=256 || h!=192) return false;
            for (auto& p:input[screen]) p=(p&0xff00ff00u)|((p&255)<<16)|((p>>16)&255);
        }
        VulkanFinalUpscale reference(context,2);
        void *top,*bottom;
        if (!reference.Init(algorithm) || !reference.Render(0,input[0].data(),input[1].data()) ||
            !reference.GetFramebuffers(0,&top,&bottom)) return false;
        result.clear();
        for (unsigned screen=0;screen<2;++screen) {
            const auto* filtered=static_cast<const u32*>(screen ? bottom : top);
            for (unsigned i=0;i<512*384;++i) {
                const unsigned y=i/1024;
                const bool main=screen==unsigned(y>=96);
                u32 pixel=filtered[i]&0xff000000u;
                for (unsigned shift:{0,8,16}) {
                    u32 c=(filtered[i]>>shift)&255;
                    if (main && y>=64) {
                        c>>=2;
                        if (y<128) c+=((63-c)*4)>>4;
                        else c-=(c*8+15)>>4;
                        c=(c<<2)|(c>>4);
                    } else c=std::min(255u,c+(c>>6));
                    pixel|=c<<shift;
                }
                result.push_back(pixel);
            }
        }
        return true;
    };

    const auto currentRaster=[&](const std::vector<u32>& native,const std::vector<u32>& display,int scale,u32 radius=1){
        const auto red=[](u32 color){return ((color>>16)&255u)>=240u&&((color>>8)&255u)<=4u&&(color&255u)<=4u;};
        const u32 width=256*scale,height=192*scale;u32 checked=0;
        for(u32 screen=0;screen<2;++screen)for(u32 y=radius;y<64-radius;++y)for(u32 x=radius;x<256-radius;++x){
            // This fixture intentionally changes affine/ordinary footprints.
            // Check raster lifetime outside both complete artwork/filter bounds.
            if(liveArtworkOnly&&x>=12u&&x<60u&&y>=32u&&y<80u)continue;
            bool interior=true;
            for(int dy=-s32(radius);dy<=s32(radius);++dy)for(int dx=-s32(radius);dx<=s32(radius);++dx)
                interior&=red(native[screen*256*192+(y+dy)*256+x+dx]);
            if(!interior)continue;
            const u32 sample=screen*width*height+(y*scale+scale/2)*width+x*scale+scale/2;
            if(!red(display[sample]))std::fprintf(stderr,"Raster lifetime: screen=%u x=%u y=%u native=%08X display=%08X\n",screen,x,y,native[screen*256*192+y*256+x],display[sample]);
            if(!Check(red(display[sample]),"next 3D producer leaks into completed scene foreground"))return false;
            ++checked;
        }
        return Check(checked>0,"raster lifetime fixture requires a red interior");
    };

    if(enhancedOnly)
    {
        const auto prepare=[&](bool mixed)
        {
            gpu.CaptureCnt=0;gpu.CaptureEnable=false;
            gpu.GPU2D_A.DispCnt=(1u<<16)|0x1108;gpu.GPU2D_A.LayerEnable=mixed?19:17;
            gpu.GPU2D_B.DispCnt=1u<<16;gpu.GPU2D_B.LayerEnable=0;
        };
        if (checks==EngineAChecks::SourceTintSettings) {
            using Mode=RendererSettings::WholeScene2DScaleMode;
            for (int scale : {1,3}) for (Mode mode : {Mode::FinalNativeUpscale, Mode::HighResCompositor,
                    Mode::ConservativeHybridUpscale, Mode::OverlayOperatorUpscale, Mode::LegacyNativeUpscale}) {
                if (scale==1 && mode!=Mode::FinalNativeUpscale) continue;
                for (bool pure2D : {false,true}) {
                    std::vector<u32> nativeReference, displayReference;
                    std::vector<u8> guest;
                    for (int step=0; step<3; ++step) {
                        prepare(false);
                        RendererSettings::WholeScene2DScaleSettings options{};
                        options.DebugTint=step==1;
                        const auto native=frame(true,false,true,scale,RendererSettings::GLScaleAlgorithm::Spline36,
                            true,true,0,false,false,&options,mode,false,pure2D);
                        void *top=nullptr,*bottom=nullptr; int w=0,h=0;
                        if (!renderer->GetPresentationFramebuffers(&top,&bottom,w,h) || !top || !bottom ||
                            w!=256*scale || h!=192*scale) {
                            std::fprintf(stderr,"Source coloring %dx mode=%u pure2D=%d step=%d: LCD size %dx%d\n",
                                scale,unsigned(mode),pure2D,step,w,h);
                            return false;
                        }
                        const auto* a=static_cast<const u32*>(top);
                        const auto* b=static_cast<const u32*>(bottom);
                        std::vector<u32> display(a,a+w*h);
                        display.insert(display.end(),b,b+w*h);
                        if (step==0) {
                            nativeReference=native; displayReference=display;
                            guest.assign(gpu.VRAM_A,gpu.VRAM_A+0x20000);
                        } else {
                            if (!Check(nativeReference==native && std::equal(guest.begin(),guest.end(),gpu.VRAM_A),
                                "layer coloring must preserve native LCDs and outgoing guest capture")) return false;
                            const auto half=w*h;
                            bool topChanged=!std::equal(display.begin(),display.begin()+half,displayReference.begin());
                            bool bottomChanged=!std::equal(display.begin()+half,display.end(),displayReference.begin()+half);
                            if (topChanged!=(step==1) || bottomChanged!=(step==1)) {
                                std::fprintf(stderr,"Source coloring %dx mode=%u pure2D=%d step=%d changed LCDs=%d/%d\n",
                                    scale,unsigned(mode),pure2D,step,topChanged,bottomChanged);
                                return false;
                            }
                        }
                    }
                    std::printf("Source coloring %dx mode=%u pure2D=%d: both LCDs change and restore; native and guest exact\n",
                        scale,unsigned(mode),pure2D);
                }
            }
            return true;
        }
        if(slowdown) {
            using S=RendererSettings;using Mode=S::WholeScene2DScaleMode;using Policy=S::WholeScene2DFragmentationFallback;
            const auto display=[&](Mode mode,Policy fallback) {
                prepare(false);
                S::WholeScene2DScaleSettings settings{};settings.FragmentationFallback=fallback;
                auto native=frame(true,false,false,2,mode==Mode::HighResCompositor?S::GLScaleAlgorithm::CuNNy4x32:S::GLScaleAlgorithm::Spline36,true,true,0,false,false,&settings,mode);
                void *a,*b;int w,h;
                std::vector<u32> out;
                if(renderer->GetPresentationFramebuffers(&a,&b,w,h)&&w==512&&h==384) {
                    out.assign((u32*)a,(u32*)a+w*h);out.insert(out.end(),(u32*)b,(u32*)b+w*h);
                }
                return std::make_pair(native,out);
            };
            const auto compareRows=[&](const auto& result,const auto& base,const auto& fallback,int threshold) {
                if (!Check(result.first==base.first && result.second.size()==2u*512*384 &&
                    base.second.size()==result.second.size() && fallback.second.size()==result.second.size(),"slowdown native frame or LCD dimensions"))return false;
                u32 changed=0;
                for (int screen=0;screen<2;++screen)for(int y=0;y<384;++y) {
                    const bool active=screen==(y<192?0:1) && y/2>=threshold;
                    const auto& reference=active?fallback.second:base.second;const int i=(screen*384+y)*512;
                    if(!std::equal(result.second.begin()+i,result.second.begin()+i+512,reference.begin()+i)) {
                        std::fprintf(stderr,"Slowdown range disagrees at LCD %d row %d active %d threshold %d\n",screen,y,active,threshold);return false;
                    }
                    if(active)changed+=!std::equal(base.second.begin()+i,base.second.begin()+i+512,reference.begin()+i);
                }
                return Check(changed!=0,"fragmented scene must distinguish the fallback from the original method");
            };
            const auto hybrid=Mode::ConservativeHybridUpscale;
            auto base=display(hybrid,Policy::Off);
            auto final=display(Mode::FinalNativeUpscale,Policy::Off);
            if(!compareRows(display(hybrid,Policy::FinalNative),base,final,7))return false;
            // Within the same method, a static frame remains held for twelve
            // frames and returns to the original Hybrid image on the next one.
            changingFrame=false;
            for(int frame=0;frame<12;++frame)if(!compareRows(display(hybrid,Policy::FinalNative),base,final,0))return false;
            if(!Check(display(hybrid,Policy::FinalNative)==base,"static frame did not release the slowdown hold"))return false;
            bitmapFrame=true;changingFrame=true;
            for(u32 i=0;i<256*256;++i)reinterpret_cast<u16*>(gpu.VRAM_C)[i]=0x8000|((i*719)&0x7fff);
            gpu.VRAMDirty[2].SetRange(0,256);
            base=display(Mode::FinalNativeUpscale,Policy::Off);
            // GL's current path uses the ordinary compositor with nearest sources.
            const auto current=display(Mode::HighResCompositor,Policy::Off);
            const auto automatic=display(Mode::FinalNativeUpscale,Policy::AutoCurrentForBitmap);
            if(!compareRows(automatic,base,current,7))return false;
            return compareRows(display(Mode::FinalNativeUpscale,Policy::CurrentForSevere),base,current,63);
        }
        if(rawUnderlayOnly){
            using S=RendererSettings;using Mode=S::WholeScene2DScaleMode;
            const auto guestBytes=[&](){std::vector<u8> bytes;
                for(u32 bank=0;bank<9;++bank){const u32 kb=bank<4?128:bank==4?64:bank<7?16:bank==7?32:16;
                    bytes.insert(bytes.end(),gpu.VRAM[bank],gpu.VRAM[bank]+kb*1024);}
                return bytes;};
            const auto run=[&](int scale,Mode mode,bool native3D,bool capture,bool pure2D){
                std::vector<u32> nativeBase,base;std::vector<u8> guestBase;
                for(u32 variant=0;variant<3;++variant){
                    S::WholeScene2DScaleSettings policy{};policy.OverlayLegacyUnderlay=variant==1;
                    // The fixture's mode-1 OBJ puts 3D in target 2. Hybrid
                    // admits that overlay endpoint only with its shared assist.
                    policy.HybridTarget2AlphaBlendAssist=true;
                    policy.FinalUpscaleRender3DNative=native3D;prepare(false);
                    const auto native=frame(true,false,capture,scale,S::GLScaleAlgorithm::Spline36,
                        true,true,0,false,false,&policy,mode,false,pure2D);
                    void *a,*b;int w=0,h=0;
                    if(!Check(renderer->GetPresentationFramebuffers(&a,&b,w,h)&&w==256*scale&&h==192*scale,
                        "raw-underlay settings must preserve requested output dimensions"))return false;
                    std::vector<u32> output(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);
                    output.insert(output.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
                    const auto guest=guestBytes();
                    if(!variant){nativeBase=native;guestBase=guest;base=output;}
                    else if(!Check(native==nativeBase&&guest==guestBase,"raw-underlay changes native LCDs or any guest VRAM bank"))return false;
                    if(variant&&(output==base)!=(pure2D||variant==2))
                        std::fprintf(stderr,"Raw consumer scale=%d mode=%u native=%u capture=%u pure2D=%u variant=%u same=%u\n",
                            scale,u32(mode),u32(native3D),u32(capture),u32(pure2D),variant,u32(output==base));
                    if(variant&&!Check((output==base)==(pure2D||variant==2),
                        "raw-underlay must have an actual live consumer, preserve 2D fallback and restore exact A/B/A"))return false;
                    if(!pure2D){
                        const auto count=renderer->GetHybridEndpointScreens();
                        if(!Check(count>0,"raw-underlay must execute the requested endpoint compositor"))return false;
                        // Fractional authored alpha witnesses raw premultiplication.
                        // In this interior, current 3D is red and queued 3D green.
                        u32 checked=0;
                        for(u32 screen=0;screen<2;++screen)for(u32 y=28;y<38;++y)for(u32 x=28;x<60;++x){
                            const u32 color=native[screen*256*192+y*256+x];
                            if(((color>>16)&255u)<60u||((color>>8)&255u)>4u)continue;
                            const u32 shown=output[screen*w*h+(y*scale+scale/2)*w+x*scale+scale/2];
                            if(!Check(((shown>>16)&255u)>0u&&((shown>>8)&255u)<=4u,"queued green raster replaces raw current red 3D"))return false;
                            ++checked;
                        }
                        if(!Check(checked>0,"raw-underlay lifetime fixture lacks a fractional red interior"))return false;
                    }
                }
                std::printf("Raw settings %dx mode=%u native3D=%u capture=%u pure2D=%u: actual consumer, fractional alpha, routing/brightness, queued raster, native/all-nine-bank exact and A/B/A\n",
                    scale,u32(mode),u32(native3D),u32(capture),u32(pure2D));return true;
            };
            for(int scale:{2,4,10})for(Mode mode:{Mode::ConservativeHybridUpscale,Mode::OverlayOperatorUpscale}){
                for(bool native3D:{false,true}){if(scale==10&&native3D)continue;
                    for(bool capture:{false,true})if(!run(scale,mode,native3D,capture,false))return false;}
                if(scale==2&&!run(scale,mode,false,false,true))return false;
            }
            return true;
        }
        if(foregroundOnly){
            using S=RendererSettings;using A=S::GLScaleAlgorithm;using Mode=S::WholeScene2DScaleMode;
            oam[0]&=~0x0C00u; // Normal OBJ; material-to-3D blends are guarded separately.
            for(int scale:{2,4})for(auto algorithm:{A::Spline36,A::CuNNy4x32}){
                if(scale==4&&algorithm!=A::Spline36)continue;
                S::WholeScene2DScaleSettings policy{};
                std::vector<u32> nativeBase,base,selected,again;std::vector<u8> guestBase;
                const auto run=[&](bool enabled,bool capture,std::vector<u32>& output){
                    prepare(false);policy.ForegroundOverlay=enabled;
                    const auto native=frame(true,false,capture,scale,algorithm,true,true,0,false,false,&policy,Mode::LegacyNativeUpscale);
                    void *a,*b;int w=0,h=0;
                    if(!Check(renderer->GetPresentationFramebuffers(&a,&b,w,h)&&w==256*scale&&h==192*scale&&VulkanScanoutProbe::NativeStack(*renderer),
                        "foreground comparison must execute Native Stack"))return false;
                    output.assign(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);output.insert(output.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
                    if(!unsafeForegroundBlend&&!currentRaster(native,output,scale,3))return false;
                    std::vector<u8> guest;for(u32 bank=0;bank<9;++bank){const u32 kb=bank<4?128:bank==4?64:bank<7?16:bank==7?32:16;
                        guest.insert(guest.end(),gpu.VRAM[bank],gpu.VRAM[bank]+kb*1024);}
                    if(nativeBase.empty()){nativeBase=native;guestBase=guest;}
                    return Check(native==nativeBase&&guest==guestBase,"foreground setting changes native hardware output or guest memory");
                };
                if(!run(false,false,base)||!run(true,false,selected)||!Check(selected!=base,"foreground checkbox never selects its alpha/color product")||
                    !run(false,false,again)||!Check(again==base,"foreground A/B/A retains a stale product"))return false;
                if(scale==2&&algorithm==A::Spline36){
                    nativeBase.clear();if(!run(false,true,base)||!run(true,true,selected)||
                        !Check(selected==base,"foreground comparison must retain the shared active-capture exclusion"))return false;
                    for(u32 blend:{0x150u,0x1041u,0x81u,0xC1u}){
                        unsafeForegroundBlend=blend;nativeBase.clear();
                        if(!run(false,false,base)||!run(true,false,selected)||!Check(selected==base,
                            "foreground comparison must retain the shared 3D/2D blend exclusion"))return false;
                    }
                    unsafeForegroundBlend=0;oam[0]|=0x400u;nativeBase.clear();
                    if(!run(false,false,base)||!run(true,false,selected))return false;
                    for(u32 screen=0;screen<2;++screen)for(u32 y=40*scale;y<48*scale;++y)
                        if(!Check(std::equal(base.begin()+(screen*192*scale+y)*256*scale,
                            base.begin()+(screen*192*scale+y+1)*256*scale,selected.begin()+(screen*192*scale+y)*256*scale),
                            "mode-1/3D rows must retain their actual DS material equation"))return false;
                    oam[0]&=~0xC00u;
                }
                std::printf("Native foreground %dx model=%u: actual alpha/color consumer, queued 3D, routing/brightness, native/all guest bytes, A/B/A and shared blend/capture exclusions\n",scale,u32(algorithm));
            }
            return true;
        }
        if(highResOnly)
        {
            using S=RendererSettings;using A=S::GLScaleAlgorithm;using Mode=S::WholeScene2DScaleMode;
            oam[0]=40; // Normal ordinary OBJ over sharp live BG0.
            for(int scale:{2,4,3,5})for(auto algorithm:{A::Spline36,A::CuNNy4x32}){
                S::WholeScene2DScaleSettings policy{};
                // These Hybrid/native-producer preferences must stay inactive.
                policy.HybridStrictAffineHighRes=policy.HybridStrictAffineSourceEnhancement=true;
                policy.FinalUpscaleRender3DNative=true;
                std::vector<u32> nativeBase,base,nativeSelected,display,again;std::vector<u8> guestBase,guestSelected;
                const auto run=[&](Mode mode,bool capture,std::vector<u32>& native,std::vector<u32>& output,std::vector<u8>& guest){
                    prepare(false);
                    policy.FinalUpscaleRender3DNative=mode==Mode::HighResCompositor;
                    native=frame(true,false,capture,scale,algorithm,true,true,0,false,false,&policy,mode);
                    void *a,*b;int w=0,h=0;
                    if(!Check(renderer->GetPresentationFramebuffers(&a,&b,w,h)&&w==256*scale&&h==192*scale,
                        "High-resolution mode must retain enhanced output dimensions"))return false;
                    output.assign(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);output.insert(output.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
                    if(!currentRaster(native,output,scale,3))return false;
                    guest.clear();for(u32 bank=0;bank<9;++bank){const u32 kb=bank<4?128:bank==4?64:bank<7?16:bank==7?32:16;
                        guest.insert(guest.end(),gpu.VRAM[bank],gpu.VRAM[bank]+kb*1024);}
                    if(mode==Mode::HighResCompositor&&!Check(renderer->GetHybridEndpointScreens()==0&&
                        renderer->GetFinalFilterScreens()==0,
                        "High-resolution mode must compose the live sources at each selected scale"))return false;
                    return true;
                };
                // Postprocessing uses its own shared native-producer choice;
                // use high-resolution 3D for the fallback reference too.
                policy.FinalUpscaleRender3DNative=false;
                if(!run(Mode::FinalNativeUpscale,false,nativeBase,base,guestBase)||
                    !run(Mode::HighResCompositor,false,nativeSelected,display,guestSelected)||
                    !Check(nativeBase==nativeSelected&&guestBase==guestSelected,"High-resolution live source composition changes native/guest hardware output")||
                    !Check(display!=base,"High-resolution live source composition must differ from Postprocessing at every tested scale")||
                    !run(Mode::FinalNativeUpscale,false,nativeSelected,again,guestSelected)||
                    !Check(again==base&&nativeBase==nativeSelected&&guestBase==guestSelected,"High-resolution mode A/B/A retains stale source or resource settings"))return false;
                if(scale==2&&algorithm==A::Spline36){
                    if(!run(Mode::FinalNativeUpscale,true,nativeBase,base,guestBase)||
                        !run(Mode::HighResCompositor,true,nativeSelected,display,guestSelected)||
                        !Check(nativeBase==nativeSelected&&guestBase==guestSelected,"High-resolution source capture changes guest bytes"))return false;
                }
                std::printf("High-resolution live %dx model=%u: sharp queued 3D, routing/brightness, native/all guest/capture, A/B/A and source composition at the selected scale\n",scale,u32(algorithm));
            }
            return true;
        }
        if(liveArtworkOnly)
        {
            using S=RendererSettings;using A=S::GLScaleAlgorithm;
            // Complete normal ordinary and transformed affine OAM over live
            // BG0. Vary BG0/OBJ ordering by scanline in the existing frame.
            oam[0]=40|0x2000;oam[1]=20|0x4000;oam[2]=0;
            oam[4]=44|0x2100;oam[5]=28|0x4000;oam[6]=8|0x400;
            oam[3]=192;oam[7]=37;oam[11]=u16(-21);oam[15]=160;
            for(u32 i=1;i<256;++i)palette[256+i]=u16((i*7%32)|((i*13%32)<<5)|((i*19%32)<<10));
            for(u32 i=0;i<512;++i)gpu.WriteVRAM_AOBJ<u8>(i,(i+i/8)%5<2?0u:1u+(i*17)%254);
            for(int scale:{2,4})for(bool text:{false,true}){
                if(text&&scale!=2)continue;
                liveArtworkText=text;
                S::WholeScene2DScaleSettings policy{};
                policy.HybridCleanLegacyCandidate=true;
                std::vector<u32> nativeBase,base,display;std::vector<u8> guestBase;
                const auto run=[&](u32 variant,bool capture){
                    prepare(false);
                    const auto cleanBefore=renderer->GetCleanLegacyCount();
                    policy.HybridStrictAffineHighRes=variant!=0&&variant!=6;
                    policy.HybridStrictAffineSourceEnhancement=variant>=2&&variant<=4;
                    policy.HybridAffineAlpha=variant==2?S::AffineAlphaReconstruction::NativeMask:S::AffineAlphaReconstruction::Bilinear;
                    policy.HybridAffineSampling=variant==4?S::AffineSampling::Supersample2x:S::AffineSampling::OutputGrid;
                    const auto native=frame(true,false,capture,scale,scale==4?A::CuNNy4x32:A::Spline36,true,true,0,false,false,&policy,
                        S::WholeScene2DScaleMode::ConservativeHybridUpscale);
                    void *a,*b;int w=0,h=0;
                    if(!Check(renderer->GetPresentationFramebuffers(&a,&b,w,h)&&w==256*scale&&h==192*scale,
                        "live ordinary artwork must publish the completed enhanced frame"))return false;
                    display.assign(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);display.insert(display.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
                    if(!currentRaster(native,display,scale))return false;
                    std::vector<u8> guest;for(u32 bank=0;bank<9;++bank){const u32 kb=bank<4?128:bank==4?64:bank<7?16:bank==7?32:16;
                        guest.insert(guest.end(),gpu.VRAM[bank],gpu.VRAM[bank]+kb*1024);}
                    if(variant==0){nativeBase=native;guestBase=guest;base=display;}
                    else if(!Check(native==nativeBase&&guest==guestBase,"live ordinary enhancement changes native or guest VRAM bytes"))return false;
                    // Live 3D owns BG0. Neither the ordinary plane nor the
                    // foreground pane can take these overlapping objects.
                    if(!Check(renderer->GetHybridEndpointScreens()>0 &&
                        renderer->GetCleanLegacyCount()>cleanBefore &&
                        renderer->GetOrdinarySpriteReconstructionCount()==0,
                        "live foreground must use the clean stack and keep the ordinary plane out")) return false;
                    if(!Check(display==base,"2D-only source controls leaked into the live 3D stack")) return false;
                    return true;
                };
                for(u32 variant=0;variant<7;++variant)if(!run(variant,false))return false;
                if(!text&&(!run(0,true)||!run(3,true)))return false;
                std::printf("Shared live ordinary/affine %dx text=%u: clean stack, queued raster, exact native/all guest/capture, A/B/A\n",scale,u32(text));
            }
            return true;
        }
        if(nativeProducerOnly)
        {
            using S=RendererSettings;using Mode=S::WholeScene2DScaleMode;using A=S::GLScaleAlgorithm;
            for(int scale:{2,4,10})for(bool filtered:{false,true})for(Mode mode:{Mode::FinalNativeUpscale,Mode::ConservativeHybridUpscale,Mode::OverlayOperatorUpscale}){
                if(scale==10&&filtered)continue;
                filteredNativeProducer=filtered;S::WholeScene2DScaleSettings policy{};
                policy.FinalUpscale3DCoverageAware=policy.FinalUpscale3DSplitSemantics=true;
                policy.FinalUpscale3DRepresentativeSemantics=false;policy.HybridCleanLegacyCandidate=true;
                std::vector<u32> nativeBase,baseline,nativeSelected,selected,again;std::vector<u8> guestBase,guestSelected;
                const auto run=[&](bool native3D,bool capture,std::vector<u32>& native,std::vector<u32>& display,std::vector<u8>& guest){
                    prepare(false);policy.FinalUpscaleRender3DNative=native3D;
                    native=frame(true,false,capture,scale,A::Spline36,true,true,0,false,false,&policy,mode);
                    void *a,*b;int w=0,h=0;
                    if(!Check(renderer->GetPresentationFramebuffers(&a,&b,w,h)&&w==256*scale&&h==192*scale,
                        "native 3D producer must retain the requested screen output scale"))return false;
                    const auto count=mode==Mode::ConservativeHybridUpscale?renderer->GetHybridEndpointScreens():
                        mode==Mode::OverlayOperatorUpscale?renderer->GetHybridEndpointScreens():renderer->GetFinalFilterScreens();
                    if(!Check(count>0,"native 3D producer must execute its actual selected screen mode"))return false;
                    if(native3D&&!Check(renderer->GetCleanLegacyCount()==0,"GL excludes native-rendered 3D from the clean legacy candidate"))return false;
                    display.assign(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);display.insert(display.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
                    // Native 3D goes through the selected final scaler: require
                    // constant color across its full Spline36 source footprint.
                    if(!currentRaster(native,display,scale,3))return false;
                    std::vector<u32> direct;int rw=0,rh=0;
                    if(!Check(renderer->ReadWholeScene2DDebugView(0,WholeScene2DDebugView::Direct3D,rw,rh,direct,nullptr,nullptr)&&
                        VulkanScanoutProbe::NativeLCD(*renderer)==native3D &&
                        rw==256*(native3D&&!capture?1:scale)&&rh==192*(native3D&&!capture?1:scale),
                        "native 3D option must select a real 1x producer, not only downsample high resolution"))return false;
                    guest.clear();for(u32 bank=0;bank<9;++bank){const u32 kb=bank<4?128:bank==4?64:bank<7?16:bank==7?32:16;
                        guest.insert(guest.end(),gpu.VRAM[bank],gpu.VRAM[bank]+kb*1024);}
                    return true;
                };
                if(!run(false,false,nativeBase,baseline,guestBase)||!run(true,false,nativeSelected,selected,guestSelected)||
                    !Check(nativeBase==nativeSelected&&guestBase==guestSelected&&selected!=baseline,
                        "native 3D selection must affect presentation while preserving native and all guest VRAM bytes"))return false;
                if(scale==2&&!filtered&&mode==Mode::FinalNativeUpscale){
                    const auto saved=policy;
                    policy.FinalUpscale3DFilter=S::FinalUpscale3DDownsampleFilter::Tent;
                    policy.FinalUpscale3DCoverageAware=false;policy.FinalUpscale3DRepresentativeSemantics=true;
                    policy.FinalUpscale3DSplitSemantics=false;policy.FinalUpscale3DSharpenSplitCoverage=true;
                    if(!run(true,false,nativeSelected,again,guestSelected)||
                        !Check(nativeSelected==nativeBase&&guestSelected==guestBase&&again==selected,
                            "inactive high-resolution resolve preferences must not alter native 3D"))return false;
                    policy=saved;
                }
                if(!run(false,false,nativeSelected,again,guestSelected)||
                    !Check(nativeSelected==nativeBase&&guestSelected==guestBase&&again==baseline,"native producer A/B/A retains stale rasters or settings"))return false;
                if(scale==2){
                    if(!run(false,true,nativeBase,baseline,guestBase)||!run(true,true,nativeSelected,selected,guestSelected)||
                        !Check(nativeSelected==nativeBase&&guestSelected==guestBase,"native producer capture transport changes guest hardware output"))return false;
                }
                std::printf("Native 3D %dx mode=%u filtering=%u: actual 1x producer, enhanced output, queued raster, A/B/A and exact native/guest/capture\n",scale,u32(mode),u32(filtered));
            }
            return true;
        }
        if(nativeStackOnly)
        {
            using S=RendererSettings;using Mode=S::WholeScene2DScaleMode;using A=S::GLScaleAlgorithm;
            for(int scale:{2,4,10})for(bool pure2D:{false,true}){
                S::WholeScene2DScaleSettings policy{};
                policy.FinalUpscale3DCoverageAware=policy.FinalUpscale3DSplitSemantics=true;
                policy.FinalUpscale3DRepresentativeSemantics=false;
                std::vector<u32> nativeBase,nativeStack,base,stack,again,guarded,alternate;
                std::vector<u8> guestBase,guestStack;
                bool completedScreen=false;
                const auto run=[&](Mode mode,bool guard,bool capture,A algorithm,std::vector<u32>& native,std::vector<u32>& display,std::vector<u8>& guest){
                    prepare(false);policy.SourceBoundaryGuard=guard;policy.ExactFinalFallback=completedScreen;
                    native=frame(true,false,capture,scale,algorithm,true,true,0,pure2D,false,&policy,mode,false,pure2D);
                    void *a,*b;int w=0,h=0;
                    if(!Check(renderer->GetPresentationFramebuffers(&a,&b,w,h)&&w==256*scale&&h==192*scale,
                        "Native Stack mode must publish a completed enhanced frame"))return false;
                    const bool selected=mode==Mode::LegacyNativeUpscale;
                    if(!Check((VulkanScanoutProbe::NativeStack(*renderer))==selected,
                        "Native Stack selection/fallback must reach the actual consumer"))return false;
                    if(!selected&&!Check(renderer->GetFinalFilterScreens()>0,"Native Stack rejection must use native postprocessing"))return false;
                    display.assign(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);display.insert(display.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
                    if(selected&&!pure2D&&!policy.DebugTint&&!currentRaster(native,display,scale))return false;
                    guest.clear();for(u32 bank=0;bank<9;++bank){const u32 bytes=bank<4?128*1024:bank==4?64*1024:bank<7?16*1024:bank==7?32*1024:16*1024;
                        guest.insert(guest.end(),gpu.VRAM[bank],gpu.VRAM[bank]+bytes);}
                    return true;
                };
                if(!run(Mode::FinalNativeUpscale,false,false,A::Spline36,nativeBase,base,guestBase)||
                    !run(Mode::LegacyNativeUpscale,false,false,A::Spline36,nativeStack,stack,guestStack)||
                    !Check(nativeBase==nativeStack&&guestBase==guestStack&&stack!=base,"Native Stack must preserve native/guest bytes and reconstruct semantic layers"))return false;
                if(!run(Mode::LegacyNativeUpscale,true,false,A::Spline36,nativeStack,guarded,guestStack)||
                    !Check(nativeBase==nativeStack&&guestBase==guestStack&&guarded!=stack,"Native Stack boundary control must affect the actual output"))return false;
                if(scale==2){
                    if(!run(Mode::LegacyNativeUpscale,false,false,A::XBRZ,nativeStack,alternate,guestStack)||
                        !Check(nativeBase==nativeStack&&guestBase==guestStack&&alternate!=stack,"Native Stack model must affect presentation only"))return false;
                }
                if(!run(Mode::LegacyNativeUpscale,false,false,A::Spline36,nativeStack,again,guestStack)||
                    !Check(again==stack,"Native Stack model/boundary A/B/A retains stale data"))return false;
                policy.DebugTint=true;
                if(!run(Mode::LegacyNativeUpscale,false,false,A::Spline36,nativeStack,alternate,guestStack)||
                    !Check(nativeBase==nativeStack&&guestBase==guestStack&&alternate!=stack,"Native Stack tint must affect presentation only"))return false;
                const auto tinted=alternate;
                policy.DebugTint=false;
                if(!run(Mode::LegacyNativeUpscale,false,false,A::Spline36,nativeStack,again,guestStack)||
                    !Check(again==stack,"Native Stack diagnostic A/B/A retains stale pixels"))return false;
                completedScreen=true;
                if(!run(Mode::LegacyNativeUpscale,false,false,A::Spline36,nativeStack,alternate,guestStack)||
                    !Check(nativeBase==nativeStack&&guestBase==guestStack&&alternate!=stack,
                        "completed-screen blend fallback must change presentation only"))return false;
                completedScreen=false;
                if(!run(Mode::LegacyNativeUpscale,false,false,A::Spline36,nativeStack,again,guestStack)||
                    !Check(again==stack,"completed-screen A/B/A retains stale comparison products"))return false;
                if(scale==2){
                    if(!run(Mode::FinalNativeUpscale,false,true,A::Spline36,nativeBase,base,guestBase)||
                        !run(Mode::LegacyNativeUpscale,false,true,A::Spline36,nativeStack,again,guestStack)||
                        !Check(nativeBase==nativeStack&&guestBase==guestStack&&again!=base&&again==stack,
                            "outgoing capture must retain Native Stack presentation and exact native/guest bytes"))return false;
                    policy.DebugTint=true;
                    if(!run(Mode::LegacyNativeUpscale,false,true,A::Spline36,nativeStack,alternate,guestStack)||
                        !Check(nativeBase==nativeStack&&guestBase==guestStack&&alternate==tinted,
                            "source diagnostic must preserve capture-enabled native/guest bytes and exact tint output"))return false;
                    policy.DebugTint=false;
                    if(!run(Mode::LegacyNativeUpscale,false,true,A::Spline36,nativeStack,again,guestStack)||
                        !Check(nativeBase==nativeStack&&guestBase==guestStack&&again==stack,
                            "capture-enabled diagnostic A/B/A must restore native/guest and display state"))return false;
                }
                std::printf("Native Stack %dx pure2D=%u: actual model/boundary, logical LCD swaps, late brightness, exact native/guest and completed fallback\n",scale,u32(pure2D));
            }
            return true;
        }
        if(cleanLegacyOnly)
        {
            using S=RendererSettings;using Mode=S::WholeScene2DScaleMode;
            oam[0]&=~0x0C00u; // A normal ordinary sprite with a visible native contour.
            for(int scale:{2,4}){
                S::WholeScene2DScaleSettings policy{};
                policy.FinalUpscale3DCoverageAware=policy.FinalUpscale3DSplitSemantics=true;
                policy.FinalUpscale3DRepresentativeSemantics=false;policy.CaptureBacked=true;
                policy.HybridWindowEdgeAssist=policy.HybridTarget2AlphaBlendAssist=policy.HybridForeground2DBase=true;
                policy.HybridStrictAffineHighRes=policy.HybridStrictAffineSourceEnhancement=true;
                policy.HybridStrictAffineConnectedSources=policy.HybridStrictAffineOpaqueAssemblies=policy.HybridStrictAffineTopTextBG=true;
                policy.HybridAffineAlpha=S::AffineAlphaReconstruction::Automatic;
                std::vector<u32> baseline,selected,captured,displayBase,displaySelected,displayCapture;
                std::vector<u8> guestBase,guestSelected,guestCapture;
                const auto run=[&](bool clean,bool guard,bool capture,std::vector<u32>& native,std::vector<u32>& display,std::vector<u8>& guest){
                    const auto cleanBefore=renderer->GetCleanLegacyCount();
                    prepare(false);policy.HybridCleanLegacyCandidate=clean;policy.SourceBoundaryGuard=guard;
                    native=frame(true,false,capture,scale,S::GLScaleAlgorithm::Spline36,true,true,0,false,false,&policy,Mode::ConservativeHybridUpscale);
                    void *a,*b;int w=0,h=0;
                    if(!Check(renderer->GetPresentationFramebuffers(&a,&b,w,h)&&w==256*scale&&h==192*scale&&renderer->GetHybridEndpointScreens()>0,
                        "recommended Hybrid settings must execute the endpoint consumer"))return false;
                    if(!Check((renderer->GetCleanLegacyCount()>cleanBefore)==clean,
                        "clean native-stack candidate does not follow its actual producer/capture admission"))return false;
                    display.assign(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);display.insert(display.end(),static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
                    if(!currentRaster(native,display,scale))return false;
                    guest.clear();for(u32 bank=0;bank<9;++bank){const u32 bytes=bank<4?128*1024:bank==4?64*1024:bank<7?16*1024:bank==7?32*1024:16*1024;
                        guest.insert(guest.end(),gpu.VRAM[bank],gpu.VRAM[bank]+bytes);}
                    return true;
                };
                if(!run(false,false,false,baseline,displayBase,guestBase)||!run(true,false,false,selected,displaySelected,guestSelected)||
                    !Check(selected==baseline&&guestSelected==guestBase&&displaySelected!=displayBase,
                        "clean candidate must change presentation while keeping every native/guest byte"))return false;
                std::vector<u32> nativeAgain,displayAgain;std::vector<u8> guestAgain;
                if(!run(true,true,false,nativeAgain,displayAgain,guestAgain)||
                    !Check(nativeAgain==baseline&&guestAgain==guestBase&&displayAgain!=displaySelected,
                        "native-stack boundary setting has no independent color/coverage consumer")||
                    !run(true,false,false,nativeAgain,displayAgain,guestAgain)||
                    !Check(displayAgain==displaySelected,"boundary setting A/B/A retains stale native-stack colors")||
                    !run(false,false,false,nativeAgain,displayAgain,guestAgain)||
                    !Check(displayAgain==displayBase,"clean candidate A/B/A changes baseline Hybrid"))return false;
                if(!run(false,false,true,captured,displayCapture,guestCapture)||!run(true,false,true,nativeAgain,displayAgain,guestAgain)||
                    !Check(nativeAgain==captured&&guestAgain==guestCapture&&displayAgain==displaySelected&&displayAgain!=displayCapture,
                        "outgoing capture must retain the actual clean candidate and exact native/guest bytes"))return false;
                if(!run(true,true,true,nativeAgain,displayAgain,guestAgain)||
                    !Check(nativeAgain==captured&&guestAgain==guestCapture&&displayAgain!=displaySelected,
                        "capture-enabled boundary policy must change presentation only")||
                    !run(true,false,true,nativeAgain,displayAgain,guestAgain)||
                    !Check(displayAgain==displaySelected,"capture-enabled boundary A/B/A must restore the clean candidate")||
                    !run(false,false,true,nativeAgain,displayAgain,guestAgain)||
                    !Check(nativeAgain==captured&&guestAgain==guestCapture&&displayAgain==displayCapture,
                        "capture-enabled candidate A/B/A must restore exact basic Hybrid"))return false;
                std::printf("Recommended Hybrid %dx: real clean-stack/boundary consumers with outgoing capture, source/assist options, exact native/all guest VRAM and A/B/A\n",scale);
            }
            return true;
        }
        if(hybridSettingsOnly||overlaySettingsOnly)
        {
            using Mode=RendererSettings::WholeScene2DScaleMode;
            RendererSettings::WholeScene2DScaleSettings policy;
            policy.FinalUpscale3DCoverageAware=true;
            policy.FinalUpscale3DRepresentativeSemantics=false;
            policy.FinalUpscale3DSplitSemantics=true;
            const auto render=[&](int scale,Mode mode,const auto& options,std::vector<u32>& native,std::vector<u32>& display){
                prepare(false);
                native=frame(true,false,true,scale,RendererSettings::GLScaleAlgorithm::Spline36,
                    true,true,0,false,false,&options,mode);
                void *top,*bottom;int width=0,height=0;
                const bool hybrid=(mode==Mode::ConservativeHybridUpscale||mode==Mode::OverlayOperatorUpscale)&&RendererSettings::SupportsVulkanHybrid(scale);
                const u64 endpointCount=renderer->GetHybridEndpointScreens();
                if(!Check(renderer->GetPresentationFramebuffers(&top,&bottom,width,height)&&width==256*scale&&height==192*scale&&
                    (hybrid?endpointCount>0:renderer->GetFinalFilterScreens()>0)&&
                    (hybrid||renderer->GetHybridEndpointScreens()==0),"scene intent must select its qualified Vulkan consumer"))return false;
                if(!Check(!(renderer->GetHybridEndpointScreens() & renderer->GetFinalFilterScreens()),
                    "scanout filtered the same screen through both presentation paths"))return false;
                display.assign(static_cast<u32*>(top),static_cast<u32*>(top)+width*height);
                display.insert(display.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+width*height);
                if(mode==Mode::OverlayOperatorUpscale&&!Check(renderer->GetOrdinaryLayerReconstructionCount()==0&&
                    renderer->GetOrdinarySpriteReconstructionCount()==0,"Overlay must not reconstruct unused Hybrid source products"))return false;
                if(hybrid)
                {
                    // frame() queues a green next raster before readback. A
                    // safe interior of the current red triangle must still
                    // sample the preceding raster, with no new snapshot image.
                    // Overlay's reconstructed endpoint uses the full three-texel Spline36 footprint.
                    const u32 radius = mode==Mode::OverlayOperatorUpscale ? 3u : 1u;
                    if(!options.DebugTint&&!currentRaster(native,display,scale,radius))return false;
                }
                return true;
            };
            for(int scale:{2,4})
            {
                std::vector<u32> nativeA,displayA,nativeB,displayB,nativeAgain,displayAgain,overlayFirst;
                if(!render(scale,Mode::FinalNativeUpscale,policy,nativeA,displayA))return false;
                const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000);
                auto options=policy;
                for(u32 variant=0;variant<5;++variant)
                {
                    if(variant==1)options.HybridWindowEdgeAssist=true;
                    if(variant==2)options.HybridTarget2AlphaBlendAssist=true;
                    if(variant==3)options.HybridNativeEffectGuard=true;
                    if(variant==4)options.HybridForeground2DBase=true;
                    if(overlaySettingsOnly&&variant==4){options.HybridStrictAffineHighRes=true;
                        options.HybridStrictAffineSourceEnhancement=options.HybridStrictAffineTopTextBG=true;}
                    const auto selected=overlaySettingsOnly&&variant!=3?Mode::OverlayOperatorUpscale:Mode::ConservativeHybridUpscale;
                    if(!render(scale,selected,options,nativeB,displayB)||
                       !Check(nativeA==nativeB&&std::equal(guest.begin(),guest.end(),gpu.VRAM_A),
                            "Hybrid setting transitions change native LCDs or guest capture"))return false;
                    if(overlaySettingsOnly&&variant==0)overlayFirst=displayB;
                    if(overlaySettingsOnly&&variant!=3&&!Check(displayB==overlayFirst,
                        "Overlay mode/assist/source A/B/A must restore its exact endpoint output"))return false;
                }
                const auto selected=overlaySettingsOnly?Mode::OverlayOperatorUpscale:Mode::ConservativeHybridUpscale;
                std::vector<u32> untinted,tinted,restored,debugNative;
                if(!render(scale,selected,policy,debugNative,untinted))return false;
                auto debug=policy;debug.DebugTint=true;
                if(!render(scale,selected,debug,debugNative,tinted)||!Check(debugNative==nativeA&&
                    std::equal(guest.begin(),guest.end(),gpu.VRAM_A),"source tint changes native/guest rendering")||
                    !Check(tinted!=untinted,"toggling the source diagnostic must color the selected screen method")||
                    !render(scale,selected,policy,debugNative,restored)||
                    !Check(restored==untinted&&debugNative==nativeA,"source tint A/B/A must restore the exact completed output"))return false;
                if(!Check(displayA!=displayB,"Hybrid mode must change enhanced output")||
                    !render(scale,Mode::FinalNativeUpscale,policy,nativeAgain,displayAgain)||
                    !Check(nativeA==nativeAgain&&displayA==displayAgain&&std::equal(guest.begin(),guest.end(),gpu.VRAM_A),
                        "Hybrid to Postprocessing return retains stale products or changes native/guest data"))return false;
                std::printf("Hybrid settings %dx: mode/assist transitions, sharp-output activation and A/B/A native/guest exact\n",scale);
            }
            std::vector<u32> nativeFallback,displayFallback,nativeRestored,displayRestored;
            const auto selected=overlaySettingsOnly?Mode::OverlayOperatorUpscale:Mode::ConservativeHybridUpscale;
            if(!render(5,selected,policy,nativeFallback,displayFallback)||
               !render(4,selected,policy,nativeRestored,displayRestored)||
               !Check(nativeFallback==nativeRestored,"Hybrid output-scale transition changes native LCDs"))return false;
            // No scene owner: the same settings API must activate the fallback
            // on demand, preserve native/guest pixels and retire it on a model
            // change. Compare its actual output with the existing kernel.
            for(auto algorithm:{RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::Spline36}){
                prepare(false);
                const auto native=frame(false,false,true,2,algorithm,false,true,0,false,false,nullptr,Mode::FinalNativeUpscale,true);
                void *top,*bottom;int width=0,height=0;
                if(!Check(renderer->GetFinalFilterScreens() && !renderer->GetHybridEndpointScreens()&&
                    renderer->GetPresentationFramebuffers(&top,&bottom,width,height)&&width==512&&height==384,
                    "native-image fallback fails after a model change"))return false;
                const std::vector<u32> actualTop(static_cast<u32*>(top),static_cast<u32*>(top)+width*height);
                const std::vector<u32> actualBottom(static_cast<u32*>(bottom),static_cast<u32*>(bottom)+width*height);
                std::vector<u32> filtered;
                if(!filterReference(algorithm,filtered) ||
                    !Check(std::equal(actualTop.begin(),actualTop.end(),filtered.begin()) &&
                        std::equal(actualBottom.begin(),actualBottom.end(),filtered.begin()+width*height),
                        "deferred fallback changes reconstructed native-image pixels"))return false;
            }
            return true;
        }
        if (!resolveSettingsOnly) for(int scale:{2,3,4})for(u32 scenario=0;scenario<10;++scenario)
        {
            const bool mixed=scenario==1,capture=scenario==2,raw=scenario>=5;
            const u32 mutation=raw?(scenario<8?scenario-5:0):scenario>=3?scenario-2:0;
            const bool postprocess=scenario!=8;
            prepare(mixed);const auto expected=frame(false,mixed,capture,scale,RendererSettings::GLScaleAlgorithm::Spline36,postprocess,true,mutation,raw,scenario==9);
            std::vector<u8> expectedGuest(gpu.VRAM_A,gpu.VRAM_A+0x20000);
            std::vector<u32> expectedTop,expectedBottom;void *a,*b;int w=0,h=0;
            if(!capture)
            {
                if(!renderer->GetPresentationFramebuffers(&a,&b,w,h))return false;
                expectedTop.assign(static_cast<u32*>(a),static_cast<u32*>(a)+w*h);
                expectedBottom.assign(static_cast<u32*>(b),static_cast<u32*>(b)+w*h);
            }
            prepare(mixed);const auto before=renderer->RasterReadbackCopies();
            const auto actual=frame(true,mixed,capture,scale,RendererSettings::GLScaleAlgorithm::Spline36,postprocess,true,mutation,raw,scenario==9);
            if(!Check(actual==expected&&std::equal(expectedGuest.begin(),expectedGuest.end(),gpu.VRAM_A),
                "enhanced Engine A native framebuffers and guest capture differ from CPU composition"))return false;
            if (!Check(renderer->RasterReadbackCopies()==before,
                       "windowed or mixed scanout downloaded the intermediate 3D raster")) return false;
            if(!capture)
            {
                if(!renderer->GetPresentationFramebuffers(&a,&b,w,h)||
                   !Check(std::equal(expectedTop.begin(),expectedTop.end(),static_cast<u32*>(a))&&
                          std::equal(expectedBottom.begin(),expectedBottom.end(),static_cast<u32*>(b)),
                    "deferred native BG0 observations change enhanced LCD pixels"))return false;
            }
            std::printf("Enhanced Engine A %dx scenario %u: GPU scanout, exact native/guest and equivalent enhanced output\n",
                scale,scenario);
        }
        // Exercise the frontend policy through the real renderer/resource owner,
        // rather than inspecting copied settings. Returning to A must retire B's
        // products while preserving the native LCDs and guest capture.
        if (resolveSettingsOnly) for (int scale : {2,4})
        {
            RendererSettings::WholeScene2DScaleSettings base;
            base.FinalUpscale3DCoverageAware = true;
            base.FinalUpscale3DRepresentativeSemantics = false;
            base.FinalUpscale3DSplitSemantics = true;
            const auto render = [&](const auto& policy, std::vector<u32>& native, std::vector<u32>& display) {
                prepare(false);
                native = frame(true,false,true,scale,RendererSettings::GLScaleAlgorithm::Spline36,
                    true,true,0,false,false,&policy);
                void *top,*bottom; int width=0,height=0;
                if (!Check(renderer->GetPresentationFramebuffers(&top,&bottom,width,height) &&
                    width==256*scale && height==192*scale && renderer->GetFinalFilterScreens()>0,
                    "resolve transition must exercise completed native-scene postprocessing")) return false;
                display.assign(static_cast<u32*>(top),static_cast<u32*>(top)+width*height);
                display.insert(display.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+width*height);
                return true;
            };
            std::vector<u32> nativeA,displayA,nativeB,displayB,nativeAgain,displayAgain;
            if (!render(base,nativeA,displayA)) return false;
            const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000);
            u32 changed=0;
            for (u32 option=0;option<6;++option)
            {
                auto policy=base;
                if(option==0)policy.FinalUpscale3DFilter=RendererSettings::FinalUpscale3DDownsampleFilter::Linear;
                if(option==1)policy.FinalUpscale3DFilter=RendererSettings::FinalUpscale3DDownsampleFilter::Tent;
                if(option==2)policy.FinalUpscale3DCoverageAware=false;
                if(option==3)policy.FinalUpscale3DRepresentativeSemantics=true;
                if(option==4)policy.FinalUpscale3DSplitSemantics=false;
                if(option==5)policy.FinalUpscale3DSharpenSplitCoverage=true;
                if (!render(policy,nativeB,displayB) || !render(base,nativeAgain,displayAgain) ||
                    !Check(nativeA==nativeB && nativeA==nativeAgain && displayAgain==displayA &&
                        std::equal(guest.begin(),guest.end(),gpu.VRAM_A),
                        "shared resolve settings leak into native/guest pixels or retain stale presentation")) return false;
                if ((option==3 || option==5) && !Check(displayA!=displayB,
                    "representative alpha and split-coverage sharpening must each change the displayed edge")) return false;
                changed += displayA!=displayB;
                std::printf("Shared resolve %dx option %u: presentation changed=%d, A/B/A native/guest exact\n",
                    scale,option,displayA!=displayB);
            }
            if (!Check(changed>0,"resolve settings have no observable presentation consumer")) return false;
        }
        return true;
    }

    const auto ordinary = frame(false, false, false);
    const auto gpuOrdinary = frame(true, false, false);
    if (!Check(ordinary == gpuOrdinary && ordinary[40 * 256 + 22] == 0xFF827D00,
               "GPU Engine A matches the native LCD, including sprite blend and screen swap"))
        return false;
    const auto mixed = frame(false, true, false);
    const auto gpuMixed = frame(true, true, false);
    if (!Check(mixed == gpuMixed, "layered and windowed Engine A matches native pixels alongside CPU fallback rows"))
        return false;
    const auto captured = frame(false, false, true);
    std::vector<u8> guest(256 * 192 * sizeof(u16));
    std::memcpy(guest.data(), gpu.VRAM_A, guest.size());
    const auto gpuCaptured = frame(true, false, true);
    if (!Check(captured == gpuCaptured && !std::memcmp(guest.data(), gpu.VRAM_A, guest.size()),
               "native readback preserves both LCD pixels and guest RGB555 during capture"))
        return false;

    // Exercise fractional vertex positions on both the live LCD and the capture.
    hiresCoordinates = true;
    const auto live = frame(true, false, false, 2);
    void* top;
    void* bottom;
    int width = 0, height = 0;
    if (!Check(live == ordinary, "scaled live composition preserves the native LCD buffers") ||
        !Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) && width == 512 && height == 384,
               "live Engine A publishes the scaled display"))
        return false;
    const auto* screen = static_cast<const u32*>(top);
    if (!Check(screen[112 * width + 40] == 0xFF0000FB && screen[112 * width + 60] == 0xFFFF0000 &&
               ordinary[56 * 256 + 20] == 0xFFFF0000,
               "live display resolves fractional 3D edges from the visible raster"))
        return false;

    const auto scaledCapture = frame(true, false, true, 2);
    std::vector<u32> product;
    if (!Check(scaledCapture == captured && !std::memcmp(guest.data(), gpu.VRAM_A, guest.size()),
               "live composition and scaled capture leave guest RGB555 and native output identical") ||
        !Check(renderer->GetPresentationFramebuffers(&top, &bottom, width, height) && width == 512 && height == 384,
               "live display and scaled capture can share a frame") ||
        !Check(renderer->ReadWholeScene2DDebugView(0, WholeScene2DDebugView::CaptureOutput256Bank0,
                                                  width, height, product, nullptr, nullptr) && width == 512,
               "live display still retains the scaled capture product"))
        return false;
    if (!Check(product[112 * width + 40] == 0xFFFB0000 && product[112 * width + 60] == 0xFF0000FF,
               "live output and capture both use the visible raster before it is replaced"))
        return false;

    hiresCoordinates = false;
    const auto xbrzNative = frame(true, false, false, 2, RendererSettings::GLScaleAlgorithm::XBRZ);
    if (!Check(xbrzNative == ordinary &&
               renderer->GetPresentationFramebuffers(&top, &bottom, width, height) && width == 512 && height == 384 &&
               static_cast<const u32*>(top)[112 * width + 60] == 0xFFFF0000,
               "xBRZ fallback and live scaled 3D can share a display pass"))
        return false;

    const auto nativeMixedCapture = frame(false, true, true);
    std::vector<u8> mixedGuest(guest.size());
    std::memcpy(mixedGuest.data(), gpu.VRAM_A, mixedGuest.size());
    for (const auto algorithm : {RendererSettings::GLScaleAlgorithm::NNEDI3,
                                 RendererSettings::GLScaleAlgorithm::ArtCNN,
                                 RendererSettings::GLScaleAlgorithm::ArtCNNDN,
                                 RendererSettings::GLScaleAlgorithm::CuNNy4x32})
    {
        const auto filteredNative = frame(true, true, true, 2, algorithm);
        if (!Check(filteredNative == nativeMixedCapture &&
                   !std::memcmp(mixedGuest.data(), gpu.VRAM_A, mixedGuest.size()) &&
                   renderer->GetPresentationFramebuffers(&top, &bottom, width, height) && width == 512,
                   "neural live composition preserves native framebuffer and guest capture pixels"))
            return false;
        std::vector<u32> filtered;
        if (!Check(filterReference(algorithm,filtered),"neural native reference reconstructs both screens")) return false;
        const auto* actual = static_cast<const u32*>(top);
        if (!Check(std::equal(actual + 120 * width, actual + 122 * width, filtered.begin() + 120 * width) &&
                   std::equal(static_cast<const u32*>(bottom) + 60 * width,
                              static_cast<const u32*>(bottom) + 62 * width,
                              filtered.begin() + (height+60) * width),
                   "neural fallback rows match final reconstruction beside live 3D on both screens"))
            return false;
    }
    const auto finalReference = frame(false,true,false,1,RendererSettings::GLScaleAlgorithm::Spline36,true);
    const auto finalGPU = frame(true,true,false,1,RendererSettings::GLScaleAlgorithm::Spline36,true);
    if (!Check(finalReference == finalGPU,"GPU Engine A preserves native pixels with final reconstruction enabled")) return false;
    const auto finalCaptureReference = frame(false,true,true,1,RendererSettings::GLScaleAlgorithm::Spline36,true);
    std::memcpy(mixedGuest.data(),gpu.VRAM_A,mixedGuest.size());
    const auto finalCaptureGPU = frame(true,true,true,1,RendererSettings::GLScaleAlgorithm::Spline36,true);
    if (!Check(finalCaptureReference == finalCaptureGPU && !std::memcmp(mixedGuest.data(),gpu.VRAM_A,mixedGuest.size()),
               "final reconstruction and GPU Engine A preserve guest RGB555 captures")) return false;
    // Final native scene processing requires both LCDs in normal display mode.
    // Earlier cases deliberately leave Engine B disabled to cover fallback.
    gpu.GPU2D_B.DispCnt=1u<<16;gpu.GPU2D_B.LayerEnable=0;
    const auto completeNativeReference=frame(false,true,false);
    for (int scale : {2,3,4})
    {
        const auto completeScene=frame(true,true,false,scale,RendererSettings::GLScaleAlgorithm::Spline36,true);
        if(!Check(completeScene==completeNativeReference&&!std::memcmp(mixedGuest.data(),gpu.VRAM_A,mixedGuest.size())&&
                  renderer->GetFinalFilterScreens()>0,
                  "complete native postprocessing preserves mixed LCD rows and guest VRAM without legacy live recipes"))return false;
    }
#ifdef _WIN32
    if (renderer->GetContext().SupportsWindowPresentation())
    for (const bool postprocess : {false,true})
    {
        // Continue directly into the raster already queued at line 215. Do not
        // reconfigure or add an artificial raster wait before the next scanout.
        frame(true,true,true,2,RendererSettings::GLScaleAlgorithm::Spline36,postprocess);
        const auto expectedNative=frame(true,true,true,2,RendererSettings::GLScaleAlgorithm::Spline36,postprocess,false);
        // ARM9 reads publish any deferred capture rows before returning the pixels.
        const auto readGuestCapture = [&nds]()
        {
            std::vector<u16> pixels(256 * 192);
            for (u32 i = 0; i < pixels.size(); ++i)
                pixels[i] = nds->ARM9Read16(0x06800000 + 2 * i);
            return pixels;
        };
        const auto expectedCapture = readGuestCapture();
        if(!renderer->GetPresentationFramebuffers(&top,&bottom,width,height))return false;
        const int expectedWidth=width,expectedHeight=height;
        const auto* first=static_cast<const u32*>(top);
        const auto* second=static_cast<const u32*>(bottom);
        std::vector<u32> expected(first,first+width*height);
        expected.insert(expected.end(),second,second+width*height);
        struct WindowLifetime
        {
            VulkanScanoutRenderer* Renderer;
            HWND Window=CreateWindowExW(0,L"STATIC",L"melonDS queued composition test",WS_POPUP,
                0,0,512,768,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
            ~WindowLifetime(){Renderer->ReleaseWindowPresenter(1);if(Window)DestroyWindow(Window);}
        } window{renderer};
        auto& ctx=renderer->GetContext();
        const auto create=reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vkGetInstanceProcAddr(ctx.GetInstance(),"vkCreateWin32SurfaceKHR"));
        VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        info.hwnd=window.Window;info.hinstance=GetModuleHandleW(nullptr);
        VkSurfaceKHR surface=VK_NULL_HANDLE;
        if(!Check(window.Window&&create&&create(ctx.GetInstance(),&info,nullptr,&surface)==VK_SUCCESS&&
                  renderer->AddWindowPresenter(1,surface),"queued composition window initializes"))return false;
        frame(true,true,true,2,RendererSettings::GLScaleAlgorithm::Spline36,postprocess);
        for(u32 iteration=0;iteration<3;++iteration)
        {
            const auto actualNative=frame(true,true,true,2,RendererSettings::GLScaleAlgorithm::Spline36,postprocess,false);
            if (!Check(actualNative == expectedNative, "queued display input reuse preserves both native LCDs") ||
                !Check(readGuestCapture() == expectedCapture, "queued display input reuse preserves ARM9 capture pixels"))
                return false;
        }
        if(!renderer->GetPresentationFramebuffers(&top,&bottom,width,height)||
           !Check(width==expectedWidth&&height==expectedHeight,"queued display extent matches synchronous output"))return false;
        if(!Check(std::equal(expected.begin(),expected.begin()+width*height,static_cast<const u32*>(top))&&
                  std::equal(expected.begin()+width*height,expected.end(),static_cast<const u32*>(bottom)),
                  "CPU readback retires queued postprocessing and matches synchronous output"))return false;
        if(postprocess&&!Check(renderer->GetFinalFilterScreens()>0,
            "queued native postprocessing fixture exercises the complete scene path"))return false;
        // No window draw or CPU readback is required for safe input retirement
        // or lifecycle changes (for example while the application is minimized).
        frame(true,true,true,2,RendererSettings::GLScaleAlgorithm::Spline36,postprocess,false);
        renderer->PostSavestate(SavestateBoundary::Load);
    }
#endif
    return true;
}

}

bool TestVulkanNativeFilterIntegration()
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_AB(1,0x80);gpu.MapVRAM_E(4,0x83);
    auto* palette=reinterpret_cast<u16*>(gpu.VRAM_E);palette[1]=31;palette[2]=31<<5;
    for(u32 y=0;y<64;++y)for(u32 x=0;x<64;++x)gpu.VRAM_A[y*64+x]=1+((x+y)&1);
    gpu.VRAMDirty[0].SetRange(0,256);gpu.VRAMDirty[4].SetRange(0,128);
    const std::vector<u8> texture(gpu.VRAM_A,gpu.VRAM_A+0x20000),pal(gpu.VRAM_E,gpu.VRAM_E+0x10000);
    Vertex vertices[4]{};melonDS::Polygon quad{};
    const s32 xy[4][2]{{20,24},{20,168},{236,168},{236,24}},uv[4][2]{{0,0},{0,64},{64,64},{64,0}};
    for(u32 v=0;v<4;++v){
        quad.Vertices[v]=&vertices[v];quad.FinalW[v]=1024;quad.FinalZ[v]=0x400000;
        for(u32 axis=0;axis<2;++axis){vertices[v].FinalPosition[axis]=xy[v][axis];vertices[v].HiresPosition[axis]=xy[v][axis]*16;vertices[v].TexCoords[axis]=uv[v][axis]*16;}
        std::fill_n(vertices[v].FinalColor,3,511);
    }
    quad.NumVertices=4;quad.VTop=0;quad.VBottom=1;quad.FacingView=true;quad.Attr=31u<<16;
    quad.TexParam=(4u<<26)|(3u<<20)|(3u<<23);
    gpu.GPU3D.RenderPolygonRAM[0]=&quad;gpu.GPU3D.RenderNumPolygons=1;gpu.GPU3D.RenderDispCnt=1;gpu.GPU3D.RenderClearAttr2=0x7FFF;
    gpu.ScreensEnabled=gpu.ScreenSwap=true;auto& engine=gpu.GPU2D_A;
    engine.Enabled=true;engine.ForcedBlank=false;engine.DispCnt=(1u<<16)|8;engine.LayerEnable=1;
    for(u32 mode:{0u,1u,2u,3u}){
        const bool direct=mode>=2,capturing=mode!=0,early=mode!=3;
        std::vector<u32> native;
        std::vector<u16> unfilteredBank;
        for(bool filtered:{false,true}){
            RendererSettings settings{};settings.ScaleFactor=1;settings.TextureFilter.Anisotropy=filtered?4:1;
            renderer.SetRenderSettings(settings);
            std::memset(gpu.VRAM_B,0,0x20000);gpu.VRAMDirty[1].SetRange(0,256);
            const u32 control=(1u<<31)|(3u<<20)|(1u<<16)|(direct?1u<<24:0u);
            gpu.CaptureCnt=capturing&&early?control:0u;
            renderer.Start3DRendering();
            gpu.CaptureCnt=capturing?control:0u;gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
            for(u32 y=0;y<192;++y){gpu.VCount=y;renderer.DrawSprites(y);renderer.DrawScanline(y);}
            gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.SwapBuffers();
            void *top,*bottom;if(!renderer.GetFramebuffers(&top,&bottom))return false;
            std::vector<u32> frame(static_cast<const u32*>(top),static_cast<const u32*>(top)+256*192);
            frame.insert(frame.end(),static_cast<const u32*>(bottom),static_cast<const u32*>(bottom)+256*192);
            // Bank B is mapped to LCDC. An ARM9 read publishes pending GPU capture data.
            constexpr u32 bankBAddress = 0x06820000;
            std::vector<u16> guestBank(sizeof(gpu.VRAM_B) / sizeof(u16));
            for (u32 i = 0; i < guestBank.size(); ++i)
                guestBank[i] = nds->ARM9Read16(bankBAddress + i * 2);

            if (!filtered)
            {
                if (capturing)
                {
                    // The quad uses alternating opaque red and green texels.
                    if (!Check(std::find(guestBank.begin(), guestBank.end(), 0x801F) != guestBank.end() &&
                               std::find(guestBank.begin(), guestBank.end(), 0x83E0) != guestBank.end(),
                               "unfiltered guest capture is missing checkerboard colors")) return false;
                }
                else if (!Check(std::all_of(guestBank.begin(), guestBank.end(), [](u16 pixel) { return pixel == 0; }),
                                "disabled capture wrote guest VRAM")) return false;
                native = std::move(frame);
                unfilteredBank = std::move(guestBank);
                continue;
            }
            if(!Check(frame==native,"1x filtering changes native LCDs")||
                !Check(guestBank==unfilteredBank,"1x filtering changes guest-visible capture VRAM")||
                !Check(std::equal(texture.begin(),texture.end(),gpu.VRAM_A)&&std::equal(pal.begin(),pal.end(),gpu.VRAM_E),"1x filtering writes source texture/palette"))return false;
            int width,height;if(!renderer.GetPresentationFramebuffers(&top,&bottom,width,height)||width!=256||height!=192)return false;
            const auto* lcd=static_cast<const u32*>(top);u32 changed=0;
            for(u32 p=0;p<256*192;++p)changed+=((lcd[p]>>2)&0x003F3F3Fu)!=((native[p]>>2)&0x003F3F3Fu);
            if(!Check(changed>100,"1x filtering silently retains unfiltered presentation"))return false;
            if(!capturing){
                std::printf("Native filtered integration no capture: %u changed presentation pixels, GPU Engine A native LCDs and guest/source bytes exact\n",changed);
                continue;
            }
            int cw,ch;std::vector<u32> capture;
            if(!renderer.ReadWholeScene2DDebugView(0,WholeScene2DDebugView::CaptureOutput256Bank1,cw,ch,capture,nullptr,nullptr)||cw!=256||ch!=192)return false;
            for(u32 p=0;p<capture.size();++p){
                const u32 c=capture[p],rgb=((c&255u)<<16)|(c&0xFF00u)|((c>>16)&255u);
                if(!Check(((rgb>>2)&0x003F3F3Fu)==((lcd[p]>>2)&0x003F3F3Fu),"1x filtered display and GPU capture differ"))return false;
            }
            std::printf("Native filtered integration source3D=%u armedEarly=%u: %u changed presentation pixels, native LCDs/guest/source bytes exact, GPU capture/display RGB6 exact\n",u32(direct),u32(early),changed);
        }
    }
    return true;
}

int RunVulkanOBJTimingTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestNativeOBJPresentation()&&TestMixedOBJSourcePages()?0:1;
}

int RunVulkanFilteredOBJNativeTests()
{
    return TestNativeOBJPresentation(true)?0:1;
}

int RunVulkanBGMosaicNativeTests()
{
    return TestCapturedBitmapMosaic()&&TestCapturedBitmapMosaic(true)?0:1;
}

int RunVulkanBitmapNativeTests()
{
    return TestOrdinaryBitmapBG() ? 0 : 1;
}

int RunVulkanFilteredBGNativeTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1; char name[]="vulkan-filtered-bg-native-tests"; char* argv[]={name,nullptr}; QGuiApplication app(argc,argv);
#endif
    return TestFilteredBGNative() ? 0 : 1;
}

int RunVulkanBGContourNativeTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-contour-native-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    return TestFilteredBGNative(false,true,true)&&TestFilteredBGNative(true,true,true)?0:1;
}

int RunVulkanBGFractionalNativeTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-fractional-native-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    return TestFilteredBGNative(false,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true)&&
        TestFilteredBGNative(true,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true)?0:1;
}

int RunVulkanBGNeuralMaskNativeTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-fractional-native-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    return TestFilteredBGNative(false,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,true)&&
        TestFilteredBGNative(true,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,true)?0:1;
}


int RunVulkanXBRZBGMaskNativeTests(bool text,bool fractional)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-xbrz-bg-mask-native";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    if(!TestFilteredBGNative(text,true,true,RendererSettings::GLScaleAlgorithm::CuNNy4x32,fractional,true,RendererSettings::AffineAlphaReconstruction::XBRZ))return 1;
    return 0;
}

int RunVulkanXBRZBGNativeTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-fractional-native-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    return TestFilteredBGNative(false,true,true,RendererSettings::GLScaleAlgorithm::XBRZ,true,false)&&
        TestFilteredBGNative(true,true,true,RendererSettings::GLScaleAlgorithm::XBRZ,true,false)?0:1;
}



int RunVulkanBGModelNativeTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-bg-model-native-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    for(auto algorithm:{RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN})
        if(!TestFilteredBGNative(false,true,true,algorithm)||!TestFilteredBGNative(true,true,true,algorithm))return 1;
    return 0;
}

int RunVulkanSplineBGNativeTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-spline-bg-native-tests";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    for(bool text:{false,true})if(!TestFilteredBGNative(text,true,true,RendererSettings::GLScaleAlgorithm::Spline36,
        false,false,RendererSettings::AffineAlphaReconstruction::NNEDI3,{2u}))return 1;
    return 0;
}


int RunVulkanNeuralBGNativeTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-neural-bg-native-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    return TestFilteredBGNative(false,true)&&TestFilteredBGNative(true,true)?0:1;
}

int RunVulkanTextBGNativeTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-text-bg-native-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    return TestFilteredBGNative(true)?0:1;
}

int RunVulkanLargeBitmapNativeTests()
{
    return TestOrdinaryBitmapBG(true) ? 0 : 1;
}

int RunVulkanTiledBGNativeTests()
{
    return TestOrdinaryBitmapBG(false,true) ? 0 : 1;
}

static bool TestLargeRasterBatch(VulkanRenderer3D& renderer, GPU3D& gpu)
{
    // At 4x each half-screen triangle covers over 6,000 8x8 tiles. All
    // twelve polygons share one material, so one indirect batch exceeds 65,535.
    auto* original = gpu.RenderPolygonRAM[0];
    melonDS::Polygon back = *original;
    melonDS::Polygon front = *original;
    Vertex backVertices[3], frontVertices[3];
    constexpr int positions[3][2] = {{0, 0}, {0, 191}, {255, 0}};
    for (int i = 0; i < 3; ++i)
    {
        backVertices[i] = *original->Vertices[i];
        for (int axis = 0; axis < 2; ++axis)
        {
            backVertices[i].FinalPosition[axis] = positions[i][axis];
            backVertices[i].HiresPosition[axis] = positions[i][axis] * 16;
        }
        frontVertices[i] = backVertices[i];
        frontVertices[i].FinalColor[0] = 0;
        frontVertices[i].FinalColor[1] = 511;
        back.Vertices[i] = &backVertices[i];
        front.Vertices[i] = &frontVertices[i];
        front.FinalZ[i] = back.FinalZ[i] / 2;
    }

    int width, height;
    std::vector<u32> expected, actual;
    gpu.RenderPolygonRAM[0] = &front;
    renderer.RenderFrame();
    const bool reference = renderer.ReadRasterRGBA(width, height, expected) &&
        width == 1024 && height == 768 && expected[32 * width + 32] == 0xFF00FF00;

    // The nearest polygon must cover the same pixels regardless of where
    // binning placed its work in the sorted batch.
    constexpr int layers = 12;
    std::fill_n(gpu.RenderPolygonRAM.begin(), layers - 1, &back);
    gpu.RenderPolygonRAM[layers - 1] = &front;
    gpu.RenderNumPolygons = layers;
    renderer.RenderFrame();
    const bool matches = renderer.ReadRasterRGBA(width, height, actual) && actual == expected;
    gpu.RenderPolygonRAM[0] = original;
    std::fill_n(gpu.RenderPolygonRAM.begin() + 1, layers - 1, nullptr);
    gpu.RenderNumPolygons = 1;
    return Check(reference && matches, "4x raster preserves the front polygon across a >65535-workgroup batch");
}

int RunVulkanRasterTests(bool captureTexturesOnly)
{
#ifdef OGLRENDERER_ENABLED
    int argc = 1;
    char name[] = "vulkan-raster-tests";
    char* argv[] = {name, nullptr};
    QGuiApplication application(argc, argv);
#endif
    Vulkan::Context context;
    if (!context.Init())
        return 77;
    if (captureTexturesOnly)
    {
        if (!VulkanRenderer3D::CaptureTexturesSupported(context))
            return 77;
        for (int scale : {1, 2, 3, 4})
        for (bool filtered : {false, true})
        {
            if(scale==1&&!filtered)continue;
            if (!TestCaptureTextures(context, scale, filtered))
                return 1;
        }
        return 0;
    }
    for (int scale : {2, 3, 4})
    {
        VulkanFinalUpscale xbrz(context, scale);
        const int width = xbrz.GetWidth();
        const int height = xbrz.GetHeight();
        std::vector<u32> diagonal(256 * 192);
        for (u32 y = 0; y < 192; ++y)
            for (u32 x = 0; x < 256; ++x)
                diagonal[y * 256 + x] = x <= y ? 0xFFF80000 : 0xFF0000F8;
        if (!Check(xbrz.Init(RendererSettings::GLScaleAlgorithm::XBRZ) &&
                   xbrz.Render(0, diagonal.data(), diagonal.data()), "xBRZ upscales both native screens"))
            return 1;
        void* top;
        void* bottom;
        xbrz.GetFramebuffers(0, &top, &bottom);
        const auto* pixels = static_cast<const u32*>(top);
        const bool smoothsEdge = std::any_of(pixels, pixels + width * height, [](u32 c) {
            return (c & 0xFF0000) && (c & 0xFF);
        });
        if (!Check(smoothsEdge && pixels[width - 1] == 0xFF0000F8 &&
                   !std::memcmp(top, bottom, width * height * sizeof(u32)),
                   "xBRZ preserves flat colors and reconstructs the diagonal identically on both screens"))
            return 1;
#ifdef OGLRENDERER_ENABLED
        if (!CompareXbrzWithOpenGL(diagonal, pixels, scale))
            return 1;
#endif
        VulkanFinalUpscale spline(context, scale);
        const std::vector<u32> red(256 * 192, 0xFFF80000);
        const std::vector<u32> blue(256 * 192, 0xFF0000F8);
        if (!Check(spline.Init() && spline.Render(0, red.data(), blue.data()) &&
                   spline.Render(1, blue.data(), red.data()), "Spline36 upscales both framebuffer slots"))
            return 1;
        for (int slot : {0, 1})
        {
            spline.GetFramebuffers(slot, &top, &bottom);
            const u32 expectedTop = slot ? blue.front() : red.front();
            const u32 expectedBottom = slot ? red.front() : blue.front();
            if (!Check(std::all_of(static_cast<const u32*>(top), static_cast<const u32*>(top) + width * height,
                                  [expectedTop](u32 pixel) { return pixel == expectedTop; }) &&
                       std::all_of(static_cast<const u32*>(bottom), static_cast<const u32*>(bottom) + width * height,
                                   [expectedBottom](u32 pixel) { return pixel == expectedBottom; }),
                       "Spline36 preserves flat colors and separates scaled screens and framebuffer slots"))
                return 1;
        }
        if (!Check(TestScenes::FilterBothSlots(context,spline,blue.data(),red.data()),"Spline36 reconstructs retained GPU native input")) return 1;
        for (int slot : {0,1})
        {
            if (!Check(spline.GetFramebuffers(slot,&top,&bottom),"GPU-input output slots remain readable")) return 1;
            const u32 expectedTop = slot ? red.front() : blue.front();
            const u32 expectedBottom = slot ? blue.front() : red.front();
            if (!Check(std::all_of(static_cast<const u32*>(top),static_cast<const u32*>(top)+width*height,
                                  [expectedTop](u32 pixel) { return pixel==expectedTop; }) &&
                       std::all_of(static_cast<const u32*>(bottom),static_cast<const u32*>(bottom)+width*height,
                                   [expectedBottom](u32 pixel) { return pixel==expectedBottom; }),
                       "GPU input preserves colors, screen routing, and completed slots")) return 1;
        }
    }
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    VulkanRenderer3D renderer(nds->GPU.GPU3D, context);
    if (!Check(renderer.Init(), "native raster initializes on the selected device"))
        return 1;

    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    SetTriangle(nds->GPU.GPU3D, triangle, vertices);
    renderer.RenderFrame();
    int width = 0;
    int height = 0;
    std::vector<u32> native;
    constexpr u32 red = 0xFF0000FF;
    if (!Check(renderer.ReadRasterRGBA(width, height, native) && width == 256 && height == 192,
               "native raster is available") ||
        !Check(native[40 * width + 30] == red && native[0] == 0, "triangle and clear color are present"))
        return 1;

    // An oblique edge over an opaque clear color exposes DS fractional coverage.
    vertices[1].FinalPosition[0]+=23;
    vertices[1].HiresPosition[0]+=23*16;
    nds->GPU.GPU3D.RenderClearAttr1=(31u<<16)|(31u<<10);
    for(int aaScale:{1,3}){
        renderer.SetRenderSettings(aaScale);
        std::vector<u32> original,forced,gameEnabled,gameAndForced,restored;
        const auto draw=[&](bool force,bool game,std::vector<u32>& output){
            nds->GPU.GPU3D.RenderDispCnt=game?16u:0u;
            renderer.SetForceDSAntiAliasing(force);
            renderer.RenderFrame();
            return renderer.ReadRasterRGBA(width,height,output)&&nds->GPU.GPU3D.RenderDispCnt==(game?16u:0u);
        };
        if(!draw(false,false,original)||!draw(true,false,forced)||!draw(false,true,gameEnabled)||
            !draw(true,true,gameAndForced)||!draw(false,false,restored))return 1;
        if(!Check(original!=forced&&original==restored&&gameEnabled==gameAndForced,
            "forced DS AA must change an edge, restore on toggle, and follow a game-enabled edge"))return 1;
    }
    vertices[1].FinalPosition[0]-=23;
    vertices[1].HiresPosition[0]-=23*16;
    nds->GPU.GPU3D.RenderClearAttr1=0;
    renderer.SetRenderSettings(1);
    renderer.RenderFrame();
    const u32* line = renderer.GetLine(40);
    const std::vector<u32> nativeLine(line, line + 256);
    for (int scale : {2, 3, 4})
    {
        renderer.SetRenderSettings(scale);
        if (!Check(!renderer.GetScaledRasterImage(), "scale change invalidates the old image"))
            return 1;
        renderer.RenderFrame();
        const auto image = renderer.GetScaledRasterImage();
        if (!Check(image && image->Extent.width == u32(256 * scale) && image->Extent.height == u32(192 * scale),
                   "scaled image has the requested extent"))
            return 1;
        std::vector<u32> rgba;
        if (!Check(renderer.ReadRasterRGBA(width, height, rgba) && width == 256 * scale && height == 192 * scale,
                   "scaled raster can be read for diagnostics") ||
            !Check(rgba[40 * scale * width + 30 * scale] == red && rgba[0] == 0,
                   "scaled raster contains the triangle and transparent clear color") ||
            !Check(rgba[40 * scale * width + 20 * scale] != native[40 * 256 + 20],
                   "fractional vertices move the raster edge at higher resolution") ||
            !Check(std::equal(nativeLine.begin(), nativeLine.end(), renderer.GetLine(40)),
                   "native scanline is identical while scaled rasterization is active"))
            return 1;
        if (scale == 2)
        {
            // The extra polygons need 130,857 native spans and 262,537 scaled
            // spans. They sit outside the visible raster, so only storage grows.
            Vertex outsideVertices[3] {vertices[0], vertices[1], vertices[2]};
            auto outside = triangle;
            for (int i = 0; i < 3; ++i)
            {
                auto& vertex = outsideVertices[i];
                vertex.FinalPosition[0] += 256;
                vertex.HiresPosition[0] += 256 * 16;
                vertex.FinalPosition[1] = i == 1 ? 179 : 20;
                vertex.HiresPosition[1] = vertex.FinalPosition[1] * 16 + (i == 1 ? 12 : 0);
                outside.Vertices[i] = &vertex;
            }
            auto& gpu = nds->GPU.GPU3D;
            std::fill_n(gpu.RenderPolygonRAM.begin() + 1, 823, &outside);
            gpu.RenderNumPolygons = 824;
            renderer.RenderFrame();
            std::vector<u32> expanded;
            if (!Check(renderer.ReadRasterRGBA(width, height, expanded) && expanded == rgba,
                       "scaled span buffer grows without changing visible pixels"))
                return 1;
            gpu.RenderNumPolygons = 1;
            std::fill_n(gpu.RenderPolygonRAM.begin() + 1, 823, nullptr);
        }
    }
    if (!TestLargeRasterBatch(renderer, nds->GPU.GPU3D)) return 1;
    renderer.SetRenderSettings(1);
    renderer.RenderFrame();
    std::vector<u32> after;
    return Check(!renderer.GetScaledRasterImage() && renderer.ReadRasterRGBA(width, height, after) && after == native,
                 "returning to 1x preserves native output") && TestDisplayCapture() && TestCombinedRecapture() && TestCapturedOBJRecapture() && TestEngineAPresentation(context) ? 0 : 1;
}


int RunVulkanSourceTintSettingsTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::SourceTintSettings)?0:1;
}
int RunVulkanSlowdownSettingsTests()
{
    Vulkan::Context context;
    if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::SlowdownSettings)?0:1;
}

int RunVulkanHighResolutionTests()
{
    Vulkan::Context context;
    if (!context.Init()) return 77;
    VkPhysicalDeviceProperties properties {};
    vkGetPhysicalDeviceProperties(context.GetPhysicalDevice(), &properties);
    std::printf("High-resolution raster: maxStorageBufferRange=%llu, maxImageDimension2D=%u\n",
        static_cast<unsigned long long>(properties.limits.maxStorageBufferRange), properties.limits.maxImageDimension2D);
    {
        auto nds = std::make_unique<NDS>(); nds->Reset();
        auto& gpu = nds->GPU;
        VulkanRenderer3D raster(gpu.GPU3D, context);
        if (!Check(raster.Init(), "high-resolution native producer initializes")) return 1;
        Vertex vertices[3] {}; melonDS::Polygon polygon {};
        SetTriangle(gpu.GPU3D, polygon, vertices);
        // An ordinary 8x8 paletted texture proves that texture reconstruction
        // follows the requested scale in the retained texture used for this draw.
        gpu.GPU3D.RenderDispCnt = 1; polygon.TexParam = 4u << 26;
        gpu.MapVRAM_AB(0, 0x83); gpu.MapVRAM_E(4, 0x83);
        std::fill_n(gpu.VRAM_A, 64, u8(1)); gpu.VRAMDirty[0][0] = true;
        const u16 red = 0x001F;
        std::memcpy(gpu.VRAM[4] + 2, &red, sizeof(red)); gpu.VRAMDirty[4][0] = true;
        raster.RenderFrame();
        const auto* pixels = raster.ReadNativeRaster();
        if (!Check(pixels != nullptr, "native reference is readable")) return 1;
        const std::vector<u32> native(pixels, pixels + 256 * 192);
        VkPhysicalDeviceLimits constrained {};
        constrained.maxStorageBufferRange=512u*1024*1024;
        constrained.maxImageDimension2D=8192;
        constrained.maxComputeWorkGroupSize[0]=constrained.maxComputeWorkGroupSize[1]=1024;
        constrained.maxComputeWorkGroupInvocations=256;
        if (!Check(VulkanRenderer3D::MaxRasterScale(constrained,256,192)==8,"tile invocation limit")) return 1;
        constrained.maxComputeWorkGroupSize[1]=8;
        if (!Check(VulkanRenderer3D::MaxRasterScale(constrained,256,192)==4,"tile Y axis limit")) return 1;
        const int maximum = VulkanRenderer3D::MaxRasterScale(properties.limits, 256, 192);
        for (int scale : {5, 6, 8, 10, 11, 12, 15, 16, 2})
        {
            if (scale>maximum) continue;
            raster.SetRenderSettings(scale, false, true);
            raster.RenderFrame();
            const auto image = raster.GetScaledRasterImage();
            if (!Check(image && image->Extent.width == u32(256 * scale) && image->Extent.height == u32(192 * scale),
                "high-resolution raster publishes the requested size without clamping")) return 1;
            int width = 0, height = 0; std::vector<u32> rgba;
            if (!Check(raster.ReadRasterRGBA(width, height, rgba) && width == 256 * scale && height == 192 * scale &&
                rgba[40 * scale * width + 30 * scale] == 0xFF0000FF && rgba.front() == 0,
                "larger raster tiles retain textured geometry and transparent clear pixels")) return 1;
            pixels = raster.ReadNativeRaster();
            if (!Check(pixels && std::equal(native.begin(), native.end(), pixels),
                "enhanced raster changes preserve every native pixel")) return 1;
            const auto cache = raster.GetTextureCacheStats();
            if (!Check(cache.Entries >= 2 && cache.RetainedTexels >= 64u * scale * scale,
                "higher raster resolution retains the requested texture grid")) return 1;
            if (scale == 8) raster.Reset(); // Saved-state/reset resource invalidation.
        }
        raster.SetRenderSettings(1); raster.RenderFrame();
        pixels = raster.ReadNativeRaster();
        if (!Check(!raster.GetScaledRasterImage() && pixels && std::equal(native.begin(), native.end(), pixels),
            "returning from enhanced resolution to native retires enhanced resources without guest changes")) return 1;
    }
    // Exercise actual display/capture and retained texture consumers, not only
    // the isolated enhanced raster.
    return TestSSAODepthPlanes() && TestVulkanSSAO(false, 1) && TestVulkanSSAO(true, 1) &&
        TestVulkanSSAO(false, 1, false, true) && TestVulkanSSAO(false, 2) && TestVulkanSSAO(true, 2) &&
        TestVulkanSSAO(false, 2, true) && TestVulkanSSAO(true, 2, true, false, false) && TestExpandedSSAO() &&
        TestCaptureTextures(context, 5, false) && TestCaptureTextures(context, 10, true) &&
        TestCaptureTextures(context, VulkanRenderer3D::MaxRasterScale(properties.limits,256,192), true, true) ? 0 : 1;
}

int RunVulkanUpscaleTests(bool highResolution)
{
#ifdef OGLRENDERER_ENABLED
    int argc = 1;
    char name[] = "vulkan-upscale-tests";
    char* argv[] = {name, nullptr};
    QGuiApplication application(argc, argv);
#endif
    Vulkan::Context context;
    if (!context.Init()) return 77;
    std::vector<u32> pattern(256 * 192);
    for (u32 y = 0; y < 192; ++y)
        for (u32 x = 0; x < 256; ++x)
        {
            const u32 r = ((x + 3 * y) & 63) << 2;
            const u32 g = ((x / 8 + y / 8) & 1) ? 248 : 0;
            const u32 b = x <= y ? 248 : 0;
            pattern[y * 256 + x] = 0xFF000000 | (r << 16) | (g << 8) | b;
        }
    const std::vector<u32> flat(256 * 192, 0xFFF80000);
    for (int scale : highResolution ? std::vector<int>{5,10} : std::vector<int>{2,3,4})
    {
        VulkanFinalUpscale nnedi(context, scale);
        if (!Check(nnedi.Init(RendererSettings::GLScaleAlgorithm::NNEDI3) &&
                   nnedi.Render(0, pattern.data(), flat.data()) &&
                   nnedi.Render(1, flat.data(), pattern.data()), "NNEDI3 renders both framebuffer slots"))
            return 1;
        void* top;
        void* bottom;
        nnedi.GetFramebuffers(0, &top, &bottom);
        const auto* patterned = static_cast<const u32*>(top);
        const u32 count = nnedi.GetWidth() * nnedi.GetHeight();
        if (!Check(std::all_of(static_cast<const u32*>(bottom), static_cast<const u32*>(bottom) + count,
                                [](u32 c) { return c == 0xFFF80000; }), "NNEDI3 preserves a flat neighboring screen"))
            return 1;
#ifdef OGLRENDERER_ENABLED
        if (!CompareNNEDI3WithOpenGL(pattern, patterned, scale)) return 1;
#endif
        nnedi.GetFramebuffers(1, &top, &bottom);
        if (!Check(!std::memcmp(patterned, bottom, count * sizeof(u32)) &&
                   std::all_of(static_cast<const u32*>(top), static_cast<const u32*>(top) + count,
                               [](u32 c) { return c == 0xFFF80000; }),
                   "NNEDI3 separates both native screens and framebuffer slots"))
            return 1;
    }
    if (highResolution)
    {
        for (int scale : {5,10})
        {
            VulkanFinalUpscale filter(context,scale);
            void *top=nullptr,*bottom=nullptr;
            if(!filter.Init(RendererSettings::GLScaleAlgorithm::XBRZ)||!filter.Render(0,pattern.data(),pattern.data())||
                !filter.GetFramebuffers(0,&top,&bottom))return 1;
#ifdef OGLRENDERER_ENABLED
            if(!CompareXbrzWithOpenGL(pattern,static_cast<const u32*>(top),scale))return 1;
#endif
            VulkanFinalUpscale spline(context,scale);
            const std::vector<u32> solid(256*192,0xFFF80000);
            if(!spline.Init()||!spline.Render(0,solid.data(),solid.data())||
                !spline.GetFramebuffers(0,&top,&bottom)||
                !Check(std::all_of(static_cast<const u32*>(top),static_cast<const u32*>(top)+256*192*scale*scale,
                    [](u32 pixel){return pixel==0xFFF80000;}),"high-resolution Spline36 preserves solid native colors"))return 1;
        }
        if(!RunVulkanCuNNyChecks(context,pattern,true))return 1;
        if(!RunVulkanHighResolutionLayerChecks(context)||!RunVulkanHighResolutionLayerModelChecks(context))return 1;
    }
    return RunVulkanArtCNNChecks(context, pattern, highResolution) ? 0 : 1;
}

int RunVulkanEnhancedEngineATests()
{
    Vulkan::Context context;
    if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::Enhanced)?0:1;
}

int RunVulkanResolveSettingsTests()
{
    Vulkan::Context context;
    if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::ResolveSettings)?0:1;
}

int RunVulkanHybridSettingsTests()
{
    Vulkan::Context context;
    if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::HybridSettings)?0:1;
}
int RunVulkanOverlaySettingsTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::OverlaySettings)?0:1;
}
int RunVulkanCleanLegacySettingsTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::CleanLegacySettings)?0:1;
}

int RunVulkanSplineBGMaskNativeTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-spline-bg-mask-native";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    for(bool text:{false,true})if(!TestFilteredBGNative(text,true,true,
        RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,true,RendererSettings::AffineAlphaReconstruction::Spline36,{2u}))return 1;
    return 0;
}

int RunVulkanSimpleBGMaskNativeTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-simple-bg-mask-native";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    for(auto alpha:{RendererSettings::AffineAlphaReconstruction::NativeMask,RendererSettings::AffineAlphaReconstruction::Bilinear})
        for(bool text:{false,true})if(!TestFilteredBGNative(text,true,true,
            RendererSettings::GLScaleAlgorithm::CuNNy4x32,true,true,alpha,{2u}))return 1;
    return 0;
}

int RunVulkanNativeStackSettingsTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestNativeCaptureSpriteProof()&&TestEngineAPresentation(context,EngineAChecks::NativeStackSettings)?0:1;
}
int RunVulkanNativeForegroundSettingsTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::ForegroundSettings)?0:1;
}

int RunVulkanNative3DProducerSettingsTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::NativeProducerSettings)?0:1;
}
int RunVulkanSharedLiveOBJSettingsTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::LiveArtworkSettings)?0:1;
}
int RunVulkanRawUnderlaySettingsTests(){
    Vulkan::Context context;if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::RawUnderlaySettings)?0:1;
}
int RunVulkanHighResLiveSettingsTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestEngineAPresentation(context,EngineAChecks::HighResSettings)?0:1;
}
