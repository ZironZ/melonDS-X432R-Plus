// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cstdio>
#include <vector>
#include "GPU3D_TexcacheDecode.h"
#include "VulkanTextureScaler.h"
#ifdef OGLRENDERER_ENABLED
#include <QFile>
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif

using namespace melonDS;
namespace
{
bool Check(bool condition, const char* message)
{
    if (!condition) std::fprintf(stderr, "Vulkan texture scaling: %s\n", message);
    return condition;
}

#ifdef OGLRENDERER_ENABLED
bool OpenGLReference(u32 width, u32 height, u32 scale, const std::vector<u32>& source,
                     bool binary, std::vector<u32>& result, std::vector<u32>& intermediate)
{
    QSurfaceFormat format;
    format.setVersion(3, 3); format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context; context.setFormat(format);
    if (!context.create()) return false;
    QOffscreenSurface surface; surface.setFormat(context.format()); surface.create();
    if (!context.makeCurrent(&surface)) return false;
    auto* gl = context.extraFunctions(); gl->initializeOpenGLFunctions();
    const auto compile = [](QOpenGLShaderProgram& program, const char* name)
    {
        QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR) + '/' + name);
        if (!file.open(QIODevice::ReadOnly)) return false;
        auto shader = file.readAll();
        const auto start = shader.indexOf("#version"), end = shader.indexOf('\n', start);
        if (start < 0 || end < 0) return false;
        const auto version = shader.mid(start, end - start + 1);
        shader.remove(start, version.size()); shader.prepend(version);
        return program.addShaderFromSourceCode(QOpenGLShader::Vertex,
            "#version 140\nsmooth out vec2 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
            "fTexcoord=p;gl_Position=vec4(p*2.-1.,0,1);}") &&
            program.addShaderFromSourceCode(QOpenGLShader::Fragment, shader) && program.link();
    };
    QOpenGLShaderProgram filter, repack;
    if (!compile(filter, "2DSpline36FS.glsl") || !compile(repack, "3DTexcacheRepackFS.glsl")) return false;
    GLuint textures[3], fb, vao;
    gl->glGenTextures(3, textures); gl->glGenFramebuffers(1, &fb); gl->glGenVertexArrays(1, &vao);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, fb); gl->glBindVertexArray(vao); gl->glDisable(GL_DITHER);
    for (u32 i = 0; i < 3; ++i)
    {
        gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, i == 2 ? GL_RGBA8UI : GL_RGBA8,
            width * (i ? scale : 1), height * (i ? scale : 1), 0,
            i == 2 ? GL_RGBA_INTEGER : GL_RGBA, GL_UNSIGNED_BYTE, i ? nullptr : source.data());
    }
    gl->glViewport(0, 0, width * scale, height * scale);
    gl->glActiveTexture(GL_TEXTURE0);
    filter.bind(); filter.setUniformValue("Source", 0);
    filter.setUniformValue("uOutputSize", float(width * scale), float(height * scale));
    filter.setUniformValue("uSourceShift", 0.0f, 0.0f);
    filter.setUniformValue("uBilinearAlpha", 1);
    gl->glBindTexture(GL_TEXTURE_2D, textures[0]);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[1], 0);
    gl->glDrawArrays(GL_TRIANGLES, 0, 3);
    intermediate.resize(width * height * scale * scale);
    gl->glReadPixels(0, 0, width * scale, height * scale, GL_RGBA, GL_UNSIGNED_BYTE, intermediate.data());
    repack.bind(); repack.setUniformValue("Source", 0); repack.setUniformValue("uOutputFormat", 0);
    repack.setUniformValue("uBinaryAlpha", int(binary));
    repack.setUniformValue("uPreserveTransparentRGB", 0); repack.setUniformValue("uRGB6RepackPolicy", 0);
    gl->glBindTexture(GL_TEXTURE_2D, textures[1]);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[2], 0);
    gl->glDrawArrays(GL_TRIANGLES, 0, 3);
    result.resize(width * height * scale * scale);
    gl->glReadPixels(0, 0, width * scale, height * scale, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, result.data());
    const bool valid = gl->glGetError() == GL_NO_ERROR;
    gl->glDeleteTextures(3, textures); gl->glDeleteFramebuffers(1, &fb); gl->glDeleteVertexArrays(1, &vao);
    return valid;
}
#endif

bool TestScaling(const Vulkan::Context& context, bool exact)
{
    VulkanTextureScaler scaler(context);
    VkCommandBuffer command = VK_NULL_HANDLE;
    const VkCommandBufferAllocateInfo alloc {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        nullptr, context.GetCommandPool(), VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    if (vkAllocateCommandBuffers(context.GetDevice(), &alloc, &command) != VK_SUCCESS) return false;
    u32 comparisons = 0, cases = 0, differences = 0, maximumError = 0;
    bool valid = true;
    for (const auto [width,height] : {std::pair{8u,8u}, {8u,32u}, {16u,8u}, {16u,32u}, {64u,64u}})
    for (u32 scale : {2u, 3u, 4u, 5u, 8u, 10u}) for (u32 alpha : {0u, 1u, 2u})
    {
        if (width==64 && scale!=5) continue;
        std::vector<u32> source(width * height);
        for (u32 p = 0; p < source.size(); ++p)
        {
            const u32 a = alpha == 0 ? 255 : alpha == 1 ? (p % 5 ? 255 : 0) : (p * 37) & 255;
            source[p] = (p * 73 & 255) | ((p * 179 & 255) << 8) | ((p * 43 & 255) << 16) | (a << 24);
        }
        if (alpha == 1) PadTransparentTextureRGBFast(width, height, source.data());
        if (!scaler.Prepare(width, height, scale, source.data(), alpha != 2)) { valid = false; break; }
        const VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
            VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        if (vkResetCommandBuffer(command, 0) != VK_SUCCESS || vkBeginCommandBuffer(command, &begin) != VK_SUCCESS)
        { valid = false; break; }
        scaler.Record(command);
        if (vkEndCommandBuffer(command) != VK_SUCCESS) { valid = false; break; }
        const VkSubmitInfo submit {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &command, 0, nullptr};
        if (vkQueueSubmit(context.GetQueue(), 1, &submit, VK_NULL_HANDLE) != VK_SUCCESS ||
            vkQueueWaitIdle(context.GetQueue()) != VK_SUCCESS) { valid = false; break; }
        Vulkan::Buffer readback;
        if (!Vulkan::CreateHostBuffer(context, readback, scaler.GetOutput().Size, VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
            !Vulkan::ReadbackBuffer(context, scaler.GetOutput(), readback)) { valid = false; break; }
        const auto* pixels = static_cast<const u32*>(readback.Mapped);
        for (u32 p = 0; p < width * height * scale * scale; ++p)
        {
            valid &= (pixels[p] & 0xE0C0C0C0u) == 0;
            if (alpha != 2) valid &= (pixels[p] >> 24) == 0 || (pixels[p] >> 24) == 31;
        }
#ifdef OGLRENDERER_ENABLED
        std::vector<u32> reference, intermediate;
        valid &= OpenGLReference(width, height, scale, source, alpha != 2, reference, intermediate);
        for (u32 p = 0; valid && p < reference.size(); ++p)
        {
            if (reference[p] != pixels[p])
            {
                ++differences;
                // Report the GL intermediate's one-byte rounding separately.
                // RGB5 expansion can turn that byte into two RGB6 steps.
                for (u32 channel = 0; channel < 4; ++channel)
                {
                    const u32 shift = channel * 8;
                    const int expected = (reference[p] >> shift) & 255, actual = (pixels[p] >> shift) & 255;
                    maximumError = std::max(maximumError, u32(std::abs(expected - actual)));
                    if (expected == actual) continue;
                    const int byte = (intermediate[p] >> shift) & 255;
                    bool explained = false;
                    for (int delta : {-1, 1})
                    {
                        const u32 nearby = std::clamp(byte + delta, 0, 255);
                        const u32 quantized = channel == 3 ? (alpha != 2 ? (nearby >= 128 ? 31 : 0) :
                            (nearby * 31 + 127) / 255) : TextureRepackTables().NativeRGB[nearby];
                        explained |= int(quantized) == actual;
                    }
                    // Binary coverage must remain exact, regardless of RGB rounding.
                    valid &= explained && !(channel == 3 && alpha != 2) && !exact;
                }
                if (!valid)
                    std::fprintf(stderr, "Texture %ux%u scale=%u alpha=%u xy=%u,%u GL=%08x VK=%08x\n",
                        width,height,scale,alpha,p%(width*scale),p/(width*scale),reference[p],pixels[p]);
            }
            ++comparisons;
        }
#endif
        Vulkan::DestroyBuffer(context.GetDevice(), readback);
        ++cases;
        if (!valid) break;
    }
    vkFreeCommandBuffers(context.GetDevice(), context.GetCommandPool(), 1, &command);
    std::printf("Texture Spline36: %u cases, %u comparisons, %u rounding differences, maximum packed error %u\n",
        cases, comparisons, differences, maximumError);
    return Check(valid, "shared Spline36 scaling/repack differs from OpenGL or violates packed color bounds");
}
}

int RunVulkanTextureScalingTests(bool exact)
{
#ifdef OGLRENDERER_ENABLED
    int argc = 1; char name[] = "vulkan-texture-scaling-tests"; char* argv[] = {name, nullptr};
    QGuiApplication app(argc, argv);
#endif
    Vulkan::Context context;
    if (!context.Init()) return 77;
    return TestScaling(context, exact) ? 0 : 1;
}
