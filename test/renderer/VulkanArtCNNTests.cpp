// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "VulkanFinalUpscale.h"
#include "VulkanFilterInput.h"

#ifdef OGLRENDERER_ENABLED
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif

using namespace melonDS;

namespace
{

#ifdef OGLRENDERER_ENABLED
bool CompareWithOpenGL(const std::vector<u32>& native, const u32* vulkan, int scale, bool denoise)
{
    QSurfaceFormat format;
    format.setVersion(4, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;
    context.setFormat(format);
    if (!context.create())
    {
        std::puts("ArtCNN OpenGL comparison skipped: no compute context");
        return true;
    }
    QOffscreenSurface surface;
    surface.setFormat(context.format());
    surface.create();
    if (!context.makeCurrent(&surface)) return false;
    auto* gl = context.extraFunctions();
    gl->initializeOpenGLFunctions();
    const auto source = [](const QString& name)
    {
        QFile file(QStringLiteral(VULKAN_TEST_SHADER_DIR) + '/' + name + ".glsl");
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
    QOpenGLShaderProgram programs[11];
    const QString model = denoise ? "2DArtCNN_C4F16DN_" : "2DArtCNN_C4F16_";
    for (int i = 0; i < 11; ++i)
    {
        const bool compute = i >= 1 && i <= 8;
        const auto name = i == 0 ? QString("2DRGBAToYUVAFS") :
                          i <= 7 ? model + "Conv" + QString::number(i - 1) + "CS" :
                          i == 8 ? model + "DepthToSpaceCS" :
                          i == 9 ? QString("2DSpline36FS") : QString("2DArtCNN_YUVAToRGBA2xFS");
        auto& shader = programs[i];
        if (!compute && !shader.addShaderFromSourceCode(QOpenGLShader::Vertex,
            "#version 140\nsmooth out vec2 fTexcoord;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
            "fTexcoord=p;gl_Position=vec4(p*2.-1.,0,1);}")) return false;
        if (!shader.addShaderFromSourceCode(compute ? QOpenGLShader::Compute : QOpenGLShader::Fragment, source(name)) ||
            !shader.link()) return false;
    }
    enum Texture { Native, YUVA, Conv0, Work0, Work1, Packed, Luma, Chroma, RGBA, Output, Count };
    GLuint textures[Count], fb, vao;
    gl->glGenTextures(Count, textures);
    gl->glGenFramebuffers(1, &fb);
    gl->glGenVertexArrays(1, &vao);
    for (int i = 0; i < Count; ++i)
    {
        const int factor = i == Output ? scale : i == Native || i == YUVA || i == Packed ? 1 : 2;
        gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, i == Native || i == Output ? GL_RGBA8 : GL_RGBA16F,
            256 * factor, 192 * factor, 0, GL_BGRA, GL_UNSIGNED_BYTE, i == Native ? native.data() : nullptr);
    }
    gl->glBindFramebuffer(GL_FRAMEBUFFER, fb);
    gl->glBindVertexArray(vao);
    gl->glDisable(GL_DITHER);
    const auto bind = [&](int unit, Texture texture)
    {
        gl->glActiveTexture(GL_TEXTURE0 + unit);
        gl->glBindTexture(GL_TEXTURE_2D, textures[texture]);
    };
    const auto draw = [&](int program, Texture input, Texture target, int factor)
    {
        auto& shader = programs[program];
        shader.bind();
        shader.setUniformValue("Source", 0);
        shader.setUniformValue("uOutputSize", float(256 * factor), float(192 * factor));
        shader.setUniformValue("uSourceShift", 0.0f, 0.0f);
        bind(0, input);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[target], 0);
        gl->glViewport(0, 0, 256 * factor, 192 * factor);
        gl->glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    draw(0, Native, YUVA, 1);
    constexpr Texture inputs[] = {YUVA, Conv0, Work0, Work1, Work0, Work1, Work0, Packed};
    constexpr Texture targets[] = {Conv0, Work0, Work1, Work0, Work1, Work0, Packed, Luma};
    constexpr const char* names[] = {"LUMA", "conv2d", "conv2d_1", "conv2d_2", "conv2d_3", "conv2d_4", "conv2d_5", "conv2d_6"};
    for (int pass = 0; pass < 8; ++pass)
    {
        auto& shader = programs[pass + 1];
        shader.bind();
        shader.setUniformValue("LUMA_size", 256.0f, 192.0f);
        for (const char* name : names)
        {
            shader.setUniformValue((QByteArray(name) + "_raw").constData(), pass == 6 && !std::strcmp(name, "conv2d") ? 1 : 0);
            shader.setUniformValue((QByteArray(name) + "_mul").constData(), 1.0f);
        }
        bind(0, inputs[pass]);
        bind(1, Conv0);
        gl->glBindImageTexture(0, textures[targets[pass]], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        const int factor = pass == 7 ? 2 : 1;
        gl->glDispatchCompute(256 * factor / 8, 192 * factor / 8, 1);
        gl->glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    draw(9, YUVA, Chroma, 2);
    programs[10].bind();
    programs[10].setUniformValue("artcnn_luma", 1);
    programs[10].setUniformValue("uUseAlphaSource", 0);
    bind(1, Luma);
    draw(10, Chroma, scale == 2 ? Output : RGBA, 2);
    if (scale != 2) draw(9, RGBA, Output, scale);
    std::vector<u32> pixels(256 * 192 * scale * scale);
    gl->glReadPixels(0, 0, 256 * scale, 192 * scale, GL_BGRA, GL_UNSIGNED_BYTE, pixels.data());
    gl->glDeleteTextures(Count, textures);
    gl->glDeleteFramebuffers(1, &fb);
    gl->glDeleteVertexArrays(1, &vao);
    u32 largest = 0, different = 0;
    for (u32 i = 0; i < pixels.size(); ++i)
        for (u32 shift = 0; shift < 32; shift += 8)
        {
            const u32 delta = std::abs(int((pixels[i] >> shift) & 255) - int((vulkan[i] >> shift) & 255));
            largest = std::max(largest, delta);
            different += delta > 1;
        }
    std::printf("ArtCNN%s parity %dx: max channel delta %u, channels outside tolerance %u\n",
        denoise ? "DN" : "", scale, largest, different);
    return different == 0;
}
#endif

}

bool RunVulkanArtCNNChecks(const Vulkan::Context& context, const std::vector<u32>& pattern, bool highResolution)
{
    for (int scale : highResolution ? std::vector<int>{5, 10} : std::vector<int>{2, 3, 4})
        for (const bool denoise : {false, true})
        {
            const auto algorithm = denoise ? RendererSettings::GLScaleAlgorithm::ArtCNNDN : RendererSettings::GLScaleAlgorithm::ArtCNN;
            VulkanFinalUpscale filter(context, scale);
            const std::vector<u32> neighbor(256 * 192, 0xFF0044CC);
            if (!filter.Init(algorithm) ||
                !TestScenes::FilterBothSlots(context,filter,pattern.data(),neighbor.data())) return false;
            void *top0, *bottom0, *top1, *bottom1;
            if (!filter.GetFramebuffers(0, &top0, &bottom0) || !filter.GetFramebuffers(1, &top1, &bottom1)) return false;
            const size_t bytes = size_t(256 * 192 * scale * scale) * sizeof(u32);
            if (std::memcmp(top0, bottom1, bytes) || std::memcmp(bottom0, top1, bytes) || !std::memcmp(top0, bottom0, bytes))
                return false;
#ifdef OGLRENDERER_ENABLED
            if (!CompareWithOpenGL(pattern, static_cast<const u32*>(top0), scale, denoise)) return false;
#endif
        }
    return true;
}
