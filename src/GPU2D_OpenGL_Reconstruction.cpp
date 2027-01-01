/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#include <algorithm>
#include "CuNNyShaderMath.h"
#include "GPU_OpenGL.h"
#include "OpenGLProgramBatch.h"
#include "GPU2D_OpenGL.h"
#include "GPU2D_OpenGL_Internal.h"

#include "OpenGL_shaders/2DNNEDI3_VerticalCS.h"
#include "OpenGL_shaders/2DNNEDI3_HorizontalCS.h"
#include "OpenGL_shaders/2DSpline36PassFS.h"

extern const char* k2DCuNNy4x32_InCS;
extern const char* k2DCuNNy4x32_Conv1CS;
extern const char* k2DCuNNy4x32_Conv2CS;
extern const char* k2DCuNNy4x32_Conv3CS;
extern const char* k2DCuNNy4x32_Conv4CS;
extern const char* k2DCuNNy4x32_OutShuffleCS;

extern const char* k2DArtCNN_C4F16_Conv0CS;
extern const char* k2DArtCNN_C4F16_Conv1CS;
extern const char* k2DArtCNN_C4F16_Conv2CS;
extern const char* k2DArtCNN_C4F16_Conv3CS;
extern const char* k2DArtCNN_C4F16_Conv4CS;
extern const char* k2DArtCNN_C4F16_Conv5CS;
extern const char* k2DArtCNN_C4F16_Conv6CS;
extern const char* k2DArtCNN_C4F16_DepthToSpaceCS;
extern const char* k2DArtCNN_C4F16DN_Conv0CS;
extern const char* k2DArtCNN_C4F16DN_Conv1CS;
extern const char* k2DArtCNN_C4F16DN_Conv2CS;
extern const char* k2DArtCNN_C4F16DN_Conv3CS;
extern const char* k2DArtCNN_C4F16DN_Conv4CS;
extern const char* k2DArtCNN_C4F16DN_Conv5CS;
extern const char* k2DArtCNN_C4F16DN_Conv6CS;
extern const char* k2DArtCNN_C4F16DN_DepthToSpaceCS;

namespace melonDS
{

extern const char* k2DFullscreenPassVS;
extern const char* k2DSpline36FS;

using GL2D::glDefaultTexParams;
using GL2D::SetUniform1iIfPresent;
using Platform::Log;
using Platform::LogLevel;

namespace
{
const char* CNNHalfExtension()
{
    if (!glGetStringi) return nullptr;
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i)
    {
        const auto* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, i));
        if (ext && (!strcmp(ext, "GL_EXT_shader_explicit_arithmetic_types_float16") ||
                    !strcmp(ext, "GL_AMD_gpu_shader_half_float")))
            return ext;
    }
    return nullptr;
}

// Keep the precision in the source used for program binary cache keys. A failed
// batch releases all its handles before we retry the entire model at FP32.
template<typename Submit>
bool BuildCNNPrograms(bool requestHalf, const char* model, Submit submit)
{
    const auto build = [&](const char* extension) {
        OpenGL::ProgramBatch batch;
        const auto add = [&](GLuint& output, std::string source, const std::string& name,
                             bool expandHalfProducts = false) {
            if (extension)
            {
                if (expandHalfProducts)
                    source = CuNNyShaders::ExpandHalfProducts(source);
                const auto version = source.find("#version");
                const auto end = source.find('\n', version);
                if (end == std::string::npos) return false;
                source.insert(end + 1, std::string("#extension ") + extension +
                    " : require\n#define MELONDS_CNN_FP16 1\n");
            }
            return batch.AddCompute(output, source, name);
        };
        return submit(batch, add) && batch.Finish();
    };

    if (requestHalf)
    {
        const char* extension = CNNHalfExtension();
        if (extension && build(extension))
        {
            Log(LogLevel::Info, "OpenGL: %s FP16 ready (%s)\n", model, extension);
            return true;
        }
        Log(LogLevel::Info, "OpenGL: %s FP16 %s, using FP32\n", model, extension ? "failed" : "unavailable");
    }
    return build(nullptr);
}

const char* kArtCNNModelLabels[RendererSettings::GLArtCNNModelCount] = {
    "C4F16DN",
    "C4F16",
};

const char* kArtCNNConvShaderSources[RendererSettings::GLArtCNNModelCount][7] = {
    {
        ::k2DArtCNN_C4F16DN_Conv0CS,
        ::k2DArtCNN_C4F16DN_Conv1CS,
        ::k2DArtCNN_C4F16DN_Conv2CS,
        ::k2DArtCNN_C4F16DN_Conv3CS,
        ::k2DArtCNN_C4F16DN_Conv4CS,
        ::k2DArtCNN_C4F16DN_Conv5CS,
        ::k2DArtCNN_C4F16DN_Conv6CS,
    },
    {
        ::k2DArtCNN_C4F16_Conv0CS,
        ::k2DArtCNN_C4F16_Conv1CS,
        ::k2DArtCNN_C4F16_Conv2CS,
        ::k2DArtCNN_C4F16_Conv3CS,
        ::k2DArtCNN_C4F16_Conv4CS,
        ::k2DArtCNN_C4F16_Conv5CS,
        ::k2DArtCNN_C4F16_Conv6CS,
    },
};

const char* kArtCNNDepthToSpaceSources[RendererSettings::GLArtCNNModelCount] = {
    ::k2DArtCNN_C4F16DN_DepthToSpaceCS,
    ::k2DArtCNN_C4F16_DepthToSpaceCS,
};

const char* kCuNNyModelLabels[RendererSettings::GLCuNNyModelCount] = {
    "4x32",
};

struct CuNNyModelInfo
{
    const char* InShader;
    const char* ConvShaders[RendererSettings::GLCuNNyMaxConvPasses];
    const char* OutShader;
    int ConvPasses;
    int WorkScaleX;
    int WorkScaleY;
    int FinalWorkScaleX;
    int FinalWorkScaleY;
    bool RGB;
};

const CuNNyModelInfo kCuNNyModels[RendererSettings::GLCuNNyModelCount] = {
    {
        ::k2DCuNNy4x32_InCS,
        {
            ::k2DCuNNy4x32_Conv1CS,
            ::k2DCuNNy4x32_Conv2CS,
            ::k2DCuNNy4x32_Conv3CS,
            ::k2DCuNNy4x32_Conv4CS,
        },
        ::k2DCuNNy4x32_OutShuffleCS,
        4,
        4, 2,
        4, 2,
        true,
    },
};

void SetUniform1fIfPresent(GLuint shader, const char* name, GLfloat value)
{
    const GLint loc = glGetUniformLocation(shader, name);
    if (loc >= 0)
        glUniform1f(loc, value);
}

void SetUniform4fIfPresent(GLuint shader, const char* name, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    const GLint loc = glGetUniformLocation(shader, name);
    if (loc >= 0)
        glUniform4f(loc, x, y, z, w);
}

constexpr const char* kCuNNyWorkSamplerUniforms[] = {
    "in_raw",
    "conv1_raw",
    "conv2_raw",
    "conv3_raw",
    "conv4_raw",
    "conv5_raw",
    "conv6_raw",
    "conv7_raw",
    "conv8_raw",
};

constexpr const char* kCuNNyMulUniforms[] = {
    "LUMA_mul",
    "MAIN_mul",
    "in_mul",
    "conv1_mul",
    "conv2_mul",
    "conv3_mul",
    "conv4_mul",
    "conv5_mul",
    "conv6_mul",
    "conv7_mul",
    "conv8_mul",
};

constexpr const char* kCuNNyWorkPointUniforms[] = {
    "in_pt",
    "conv1_pt",
    "conv2_pt",
    "conv3_pt",
    "conv4_pt",
    "conv5_pt",
    "conv6_pt",
    "conv7_pt",
    "conv8_pt",
};

void SetCuNNyProgramDefaults(GLuint shader)
{
    glUseProgram(shader);
    SetUniform1iIfPresent(shader, "LUMA_raw", 1);
    SetUniform1iIfPresent(shader, "MAIN_raw", 1);
    for (const char* name : kCuNNyWorkSamplerUniforms)
        SetUniform1iIfPresent(shader, name, 0);
    for (const char* name : kCuNNyMulUniforms)
        SetUniform4fIfPresent(shader, name, 1.0f, 1.0f, 1.0f, 1.0f);
}

constexpr const char* kArtCNNSamplerUniforms[] = {
    "LUMA_raw",
    "conv2d_raw",
    "conv2d_1_raw",
    "conv2d_2_raw",
    "conv2d_3_raw",
    "conv2d_4_raw",
    "conv2d_5_raw",
    "conv2d_6_raw",
};
constexpr int kArtCNNSamplerUniformCount = sizeof(kArtCNNSamplerUniforms) / sizeof(kArtCNNSamplerUniforms[0]);

constexpr const char* kArtCNNMulUniforms[] = {
    "LUMA_mul",
    "conv2d_mul",
    "conv2d_1_mul",
    "conv2d_2_mul",
    "conv2d_3_mul",
    "conv2d_4_mul",
    "conv2d_5_mul",
    "conv2d_6_mul",
};

void SetArtCNNComputeProgramDefaults(GLuint shader)
{
    glUseProgram(shader);
    for (int i = 0; i < (int)kArtCNNSamplerUniformCount; i++)
        SetUniform1iIfPresent(shader, kArtCNNSamplerUniforms[i], i);
    for (const char* name : kArtCNNMulUniforms)
        SetUniform1fIfPresent(shader, name, 1.0f);
}

void SetNNEDI3ComputeProgramDefaults(GLuint shader)
{
    glUseProgram(shader);
    SetUniform1iIfPresent(shader, "Source", 0);
    SetUniform1iIfPresent(shader, "uPredictAlpha", false);
    SetUniform1iIfPresent(shader, "uAlphaOnly", false);
}

void BindTextureUnit(int unit, GLuint texture)
{
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
}
}

GLReconstructionScratch::~GLReconstructionScratch()
{
    for (auto& index : CuNNyScratch)
        for (auto& entry : index)
            glDeleteTextures(1, &entry.Texture);
    for (auto& entry : CuNNyLargeScratch)
        glDeleteTextures(1, &entry.Texture);
    const auto releaseScratchSet = [](ReconstructionScratchSet& set) {
        for (auto& entry : set.Entries) glDeleteTextures(1, &entry.Texture);
        glDeleteTextures(1, &set.Large.Texture);
    };
    releaseScratchSet(CuNNyResultScratch);
    for (auto& set : AlphaScratch) releaseScratchSet(set);
}

bool GLReconstructionScratch::EnsureWorkTexture(int index, int width, int height)
{
    if (index < 0 || index >= 2) return false;
    return EnsureReconstructionScratch(CuNNyScratch[index], CuNNyLargeScratch[index],
        CuNNyScratchClock, CuNNyWorkTex[index], width, height, ReconstructionScratchBudget);
}

bool GLReconstructionScratch::EnsureReconstructionScratch(ReconstructionScratch (&entries)[ReconstructionScratchEntries], ReconstructionScratch& large,
                                                u64& clock, GLuint& selected, int width, int height, u64 budget)
{
    if (width <= 0 || height <= 0)
        return false;

    const auto select = [&](ReconstructionScratch& entry) {
        entry.LastUse = ++clock;
        selected = entry.Texture;
        glBindTexture(GL_TEXTURE_2D, entry.Texture);
    };
    const auto release = [&](ReconstructionScratch& entry) {
        if (!entry.Texture) return;
        if (selected == entry.Texture)
            selected = 0;
        glDeleteTextures(1, &entry.Texture);
        entry = {};
    };
    const u64 bytes = u64(width) * height * 8;
    if (bytes <= budget)
    {
        release(large);
        for (auto& entry : entries)
            if (entry.Texture && entry.Width == u32(width) && entry.Height == u32(height))
            {
                select(entry);
                return true;
            }
    }
    else if (large.Texture && large.Width == u32(width) && large.Height == u32(height))
    {
        select(large);
        return true;
    }

    const GLint maxTextureSize = Parent.MaxTextureSize();
    if (width > maxTextureSize || height > maxTextureSize)
        return false;

    ReconstructionScratch* target = &large;
    if (bytes <= budget)
    {
        // Each role owns its LRU. Outputs cannot evict another role's input;
        // GL preserves queued uses of an evicted texture.
        for (;;)
        {
            u64 retained = 0;
            ReconstructionScratch* oldest = nullptr;
            target = nullptr;
            for (auto& entry : entries)
            {
                retained += entry.Bytes();
                if (!entry.Texture) target = &entry;
                else if (!oldest || entry.LastUse < oldest->LastUse) oldest = &entry;
            }
            if (target && retained + bytes <= budget) break;
            release(*oldest);
        }
    }
    else
    {
        release(large);
        for (auto& entry : entries) release(entry);
    }

    glGenTextures(1, &target->Texture);
    if (!target->Texture) return false;
    glBindTexture(GL_TEXTURE_2D, target->Texture);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
    if (glGetError() != GL_NO_ERROR)
    {
        release(*target);
        return false;
    }
    target->Width = width;
    target->Height = height;
    select(*target);
    return true;
}

bool GLReconstructionScratch::EnsureResultTexture(int width, int height)
{
    auto& set = CuNNyResultScratch;
    return EnsureReconstructionScratch(set.Entries, set.Large, set.Clock,
        StrictAffineCuNNy2xTex, width, height, ReconstructionResultBudget);
}

bool GLReconstructionScratch::EnsureAlphaTextures(int width, int height, int scale)
{
    if (width <= 0 || height <= 0 || (scale != 2 && scale != 4)) return false;
    const GLint maximum = Parent.MaxTextureSize();
    if (width > maximum / scale || height > maximum / scale) return false;
    for (int i = 0; i < 3; ++i)
    {
        auto& set = AlphaScratch[i];
        const int factor = i == 0 ? 1 : scale;
        if (!EnsureReconstructionScratch(set.Entries, set.Large, set.Clock,
                ReconstructionAlphaWorkTex[i], width * factor, height * factor,
                ReconstructionResultBudget)) return false;
    }
    return true;
}

GLReconstructionPrograms::~GLReconstructionPrograms()
{
    glDeleteTextures(1,&SpriteCoverageTexture);
    glDeleteProgram(LocalizedAffinePatchShader);
    glDeleteProgram(Spline36RowShader);
    glDeleteProgram(Spline36ColumnShader);
    for (int model = 0; model < RendererSettings::GLArtCNNModelCount; model++)
    {
        for (int i = 0; i < 7; i++)
            glDeleteProgram(ArtCNNConvShaders[model][i]);
        glDeleteProgram(ArtCNNDepthToSpaceShaders[model]);
    }
    glDeleteProgram(NNEDI3VerticalComputeShader);
    glDeleteProgram(NNEDI3HorizontalComputeShader);
    for (int model = 0; model < RendererSettings::GLCuNNyModelCount; model++)
    {
        glDeleteProgram(CuNNyInShaders[model]);
        for (int pass = 0; pass < RendererSettings::GLCuNNyMaxConvPasses; pass++)
            glDeleteProgram(CuNNyConvShaders[model][pass]);
        glDeleteProgram(CuNNyOutShaders[model]);
    }
}

void GLReconstructionPrograms::BindSpriteCoverage(const LocalizedArtworkCoverage& coverage,
                                                   LocalizedArtworkCoverage::Padding padding)
{
    if (!SpriteCoverageTexture)
    {
        glGenTextures(1,&SpriteCoverageTexture);
        glBindTexture(GL_TEXTURE_2D,SpriteCoverageTexture);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D,0,GL_R32UI,LocalizedArtworkCoverage::Width,LocalizedArtworkCoverage::Height,
                     0,GL_RED_INTEGER,GL_UNSIGNED_INT,nullptr);
        SpriteCoverageCells.resize(LocalizedArtworkCoverage::Area);
    }
    else glBindTexture(GL_TEXTURE_2D,SpriteCoverageTexture);
    coverage.Rasterize(SpriteCoverageCells.data(),padding);
    glTexSubImage2D(GL_TEXTURE_2D,0,0,0,LocalizedArtworkCoverage::Width,LocalizedArtworkCoverage::Height,
                    GL_RED_INTEGER,GL_UNSIGNED_INT,SpriteCoverageCells.data());
}

GLuint GLReconstructionPrograms::GetLocalizedAffinePatch()
{
    if (!LocalizedAffinePatchAttempted)
    {
        LocalizedAffinePatchAttempted = true;
        OpenGL::CompileVertexFragmentProgram(LocalizedAffinePatchShader,
            k2DFullscreenPassVS, std::string("#version 140\n")+LocalizedArtworkCoverageGLSL+R"glsl(
uniform usampler2D uCoverage;
uniform int uCoverageScale;
uniform sampler2D uStrictImage;
uniform sampler2D uMarkerImage;
uniform ivec4 uRect;
uniform ivec4 uMarkerRect;
uniform ivec2 uExtent;
uniform int uCollar;
out vec4 oColor;

float PatchCoverage(ivec2 p, ivec4 rect)
{
    if (any(lessThan(p,rect.xy)) || any(greaterThanEqual(p,rect.zw))) return 0.0;
    ivec2 lo=p-rect.xy, hi=rect.zw-ivec2(1)-p;
    if (rect.x==0) lo.x=uCollar;
    if (rect.y==0) lo.y=uCollar;
    if (rect.z==uExtent.x) hi.x=uCollar;
    if (rect.w==uExtent.y) hi.y=uCollar;
    ivec2 edge=min(lo,hi);
    return smoothstep(0.0,float(uCollar),float(min(edge.x,edge.y)));
}

void main()
{
    ivec2 p=ivec2(gl_FragCoord.xy);
    float coverage=PatchCoverage(p,uRect);
    if (uCoverageScale>0)
        coverage=artworkCoverage(texelFetch(uCoverage,p/uCoverageScale,0).r,p,uCoverageScale,uCollar/uCoverageScale);
    coverage=max(coverage,PatchCoverage(p,uMarkerRect));
    if (coverage==0.0) discard;
    bool marker=all(greaterThanEqual(p,uMarkerRect.xy)) && all(lessThan(p,uMarkerRect.zw));
    vec3 color=marker ? texelFetch(uMarkerImage,p,0).rgb : texelFetch(uStrictImage,p,0).rgb;
    oColor=vec4(color,coverage);
}
)glsl", "2DLocalizedAffinePatch", {{"vPosition",0}}, {{"oColor",0}});
    }
    return LocalizedAffinePatchShader;
}

bool GLReconstructionPrograms::EnsureSpline36Programs()
{
    if (Spline36PassesAttempted)
        return Spline36ColumnShader != 0;
    Spline36PassesAttempted = true;

    std::string body = k2DSpline36FS;
    const auto insertion = body.find('\n', body.find("#version")) + 1;
    body.insert(insertion, "#define OPENGL_SPLINE36_PASS\n");
    body += k2DSpline36PassFS;
    if (!OpenGL::CompileVertexFragmentProgram(Spline36RowShader, k2DFullscreenPassVS,
            std::string(body).insert(insertion, "#define SPLINE36_HORIZONTAL\n"),
            "Spline36Rows", {{"vPosition", 0}}, {{"oRows", 0}}))
        return false;
    if (!OpenGL::CompileVertexFragmentProgram(Spline36ColumnShader, k2DFullscreenPassVS, body,
            "Spline36Columns", {{"vPosition", 0}}, {{"oColor", 0}}))
    {
        glDeleteProgram(Spline36RowShader);
        Spline36RowShader = 0;
        return false;
    }
    glUseProgram(Spline36ColumnShader);
    glUniform1i(glGetUniformLocation(Spline36ColumnShader, "Rows"), 1);
    return true;
}

bool GLReconstructionPrograms::EnsureArtCNNComputePrograms(int requestedModel)
{
    const int firstModel = (requestedModel >= 0 && requestedModel < RendererSettings::GLArtCNNModelCount)
        ? requestedModel : 0;
    const int lastModel = (requestedModel >= 0 && requestedModel < RendererSettings::GLArtCNNModelCount)
        ? requestedModel + 1 : RendererSettings::GLArtCNNModelCount;

    for (int model = firstModel; model < lastModel; ++model)
    {
        if (ArtCNNComputeProgramsReady[model])
            continue;
        if (ArtCNNComputeProgramsFailed[model])
            return false;

        const auto submit = [&](OpenGL::ProgramBatch& batch, const auto& add) {
            const std::string prefix = "2DArtCNN_" + std::string(kArtCNNModelLabels[model]);
            for (int pass = 0; pass < 7; pass++)
            {
                if (!add(ArtCNNConvShaders[model][pass], kArtCNNConvShaderSources[model][pass],
                         prefix + "_Conv" + std::to_string(pass) + "ComputeShader"))
                    return false;
            }
            return batch.AddCompute(ArtCNNDepthToSpaceShaders[model], kArtCNNDepthToSpaceSources[model],
                                    prefix + "_DepthToSpaceComputeShader");
        };
        if (!BuildCNNPrograms(RequestCNNHalf, kArtCNNModelLabels[model], submit))
        {
            ArtCNNComputeProgramsFailed[model] = true;
            return false;
        }

        for (int pass = 0; pass < 7; pass++)
            SetArtCNNComputeProgramDefaults(ArtCNNConvShaders[model][pass]);
        SetArtCNNComputeProgramDefaults(ArtCNNDepthToSpaceShaders[model]);
        ArtCNNComputeProgramsReady[model] = true;
    }

    return true;
}

bool GLReconstructionPrograms::EnsureNNEDI3ComputePrograms()
{
    if (NNEDI3ComputeProgramsReady)
        return true;
    if (NNEDI3ComputeProgramsFailed)
        return false;

    OpenGL::ProgramBatch batch;
    if (!batch.AddCompute(NNEDI3VerticalComputeShader,
                          ::k2DNNEDI3_VerticalCS,
                          "2DNNEDI3VerticalComputeShader") ||
        !batch.AddCompute(NNEDI3HorizontalComputeShader,
                          ::k2DNNEDI3_HorizontalCS,
                          "2DNNEDI3HorizontalComputeShader") ||
        !batch.Finish())
    {
        NNEDI3ComputeProgramsFailed = true;
        Log(LogLevel::Error, "Failed to compile NNEDI3 compute scaler programs\n");
        return false;
    }

    SetNNEDI3ComputeProgramDefaults(NNEDI3VerticalComputeShader);
    SetNNEDI3ComputeProgramDefaults(NNEDI3HorizontalComputeShader);
    NNEDI3ComputeProgramsReady = true;
    Log(LogLevel::Info, "Compiled NNEDI3 compute scaler programs\n");
    return true;
}

bool GLReconstructionPrograms::EnsureCuNNyPrograms()
{
    if (CuNNyProgramsReady)
        return true;
    if (CuNNyProgramsFailed)
        return false;

    const auto submit = [&](OpenGL::ProgramBatch&, const auto& add) {
        for (int model = 0; model < RendererSettings::GLCuNNyModelCount; model++)
        {
            const CuNNyModelInfo& info = kCuNNyModels[model];
            const std::string prefix = "2DCuNNy_" + std::string(kCuNNyModelLabels[model]);
            if (!add(CuNNyInShaders[model], info.InShader, prefix + "_InShader"))
                return false;
            for (int pass = 0; pass < info.ConvPasses; pass++)
            {
                if (!add(CuNNyConvShaders[model][pass], info.ConvShaders[pass],
                         prefix + "_Conv" + std::to_string(pass + 1) + "Shader", CuNNyVectors))
                    return false;
            }
            if (!add(CuNNyOutShaders[model], info.OutShader, prefix + "_OutShuffleShader"))
                return false;
        }
        return true;
    };
    if (!BuildCNNPrograms(RequestCNNHalf, "CuNNy", submit))
    {
        CuNNyProgramsFailed = true;
        return false;
    }

    for (int model = 0; model < RendererSettings::GLCuNNyModelCount; model++)
    {
        const CuNNyModelInfo& modelInfo = kCuNNyModels[model];
        SetCuNNyProgramDefaults(CuNNyInShaders[model]);
        for (int pass = 0; pass < modelInfo.ConvPasses; pass++)
            SetCuNNyProgramDefaults(CuNNyConvShaders[model][pass]);
        SetCuNNyProgramDefaults(CuNNyOutShaders[model]);
    }

    CuNNyProgramsReady = true;
    return true;
}

void GLRenderer2D::RenderCuNNyComputePass(GLuint shader, GLuint sourceTex, GLuint baseTex, GLuint targetTex,
                                          int sourceWidth, int sourceHeight,
                                          int nativeWidth, int nativeHeight)
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(shader);
    Parent.Uniforms.Set2i(shader, "uWorkOrigin", 0, 0);
    Parent.Uniforms.Set2f(shader, "LUMA_size", (GLfloat)nativeWidth, (GLfloat)nativeHeight);
    Parent.Uniforms.Set2f(shader, "MAIN_size", (GLfloat)nativeWidth, (GLfloat)nativeHeight);
    Parent.Uniforms.Set2f(shader, "LUMA_pt", 1.0f / (GLfloat)nativeWidth, 1.0f / (GLfloat)nativeHeight);
    Parent.Uniforms.Set2f(shader, "MAIN_pt", 1.0f / (GLfloat)nativeWidth, 1.0f / (GLfloat)nativeHeight);
    for (const char* name : kCuNNyWorkPointUniforms)
        Parent.Uniforms.Set2f(shader, name, 1.0f / (GLfloat)sourceWidth, 1.0f / (GLfloat)sourceHeight);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, baseTex);
    GLint baseMinFilter = GL_NEAREST;
    GLint baseMagFilter = GL_NEAREST;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &baseMinFilter);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &baseMagFilter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    glBindImageTexture(0, targetTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glDispatchCompute((GLuint)((nativeWidth + 7) / 8), (GLuint)((nativeHeight + 7) / 8), 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                    GL_TEXTURE_FETCH_BARRIER_BIT |
                    GL_FRAMEBUFFER_BARRIER_BIT);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, baseTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, baseMinFilter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, baseMagFilter);
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
}

bool GLRenderer2D::RenderCuNNy2x(int modelIndex, GLuint sourceTex, GLuint targetTex)
{
    if (modelIndex < 0 || modelIndex >= RendererSettings::GLCuNNyModelCount)
        return false;
    if (!Parent.ReconstructionPrograms.EnsureCuNNyPrograms() || !ScreenWork.Ensure(256, 192, Parent.MaxTextureSize()))
        return false;

    RenderFullscreenPass(RGBAToYUVAShader, ScreenWork.YUVFB, 256, 192, sourceTex, 0);
    RenderSpline36(ScreenWork.YUVTex, ScreenWork.YUVA2xTex, 512, 384);

    const CuNNyModelInfo& model = kCuNNyModels[modelIndex];
    int currentWidth = 256 * model.WorkScaleX;
    int currentHeight = 192 * model.WorkScaleY;
    if (!Scratch.EnsureWorkTexture(0, currentWidth, currentHeight))
        return false;

    GLuint cunnyBaseTex = model.RGB ? sourceTex : ScreenWork.YUVTex;
    RenderCuNNyComputePass(Parent.ReconstructionPrograms.CuNNyInput(modelIndex), cunnyBaseTex, cunnyBaseTex,
                           Scratch.WorkTexture(0), 256, 192, 256, 192);

    GLuint currentTex = Scratch.WorkTexture(0);
    int currentIndex = 0;
    for (int pass = 0; pass < model.ConvPasses; pass++)
    {
        const bool lastConv = pass == model.ConvPasses - 1;
        const int targetWidth = 256 * (lastConv ? model.FinalWorkScaleX : model.WorkScaleX);
        const int targetHeight = 192 * (lastConv ? model.FinalWorkScaleY : model.WorkScaleY);
        const int targetIndex = currentIndex == 0 ? 1 : 0;
        if (!Scratch.EnsureWorkTexture(targetIndex, targetWidth, targetHeight))
            return false;

        RenderCuNNyComputePass(Parent.ReconstructionPrograms.CuNNyConv(modelIndex, pass), currentTex, cunnyBaseTex,
                               Scratch.WorkTexture(targetIndex), currentWidth, currentHeight,
                               256, 192);
        currentTex = Scratch.WorkTexture(targetIndex);
        currentIndex = targetIndex;
        currentWidth = targetWidth;
        currentHeight = targetHeight;
    }

    RenderCuNNyComputePass(Parent.ReconstructionPrograms.CuNNyOutput(modelIndex), currentTex, cunnyBaseTex,
                           ScreenWork.Luma2xTex, currentWidth, currentHeight, 256, 192);

    GLuint rgba2xTarget = (ScaleFactor == 2) ? targetTex : ScreenWork.RGBA2xTex;
    if (model.RGB)
        RenderFullscreenPassToTexture(AlphaReplaceShader, rgba2xTarget, 512, 384,
                                  ScreenWork.Luma2xTex, ScreenWork.YUVA2xTex);
    else
        RenderFullscreenPassToTexture(ArtCNNYUVAToRGBA2xShader, rgba2xTarget, 512, 384,
                                  ScreenWork.YUVA2xTex, ScreenWork.Luma2xTex);

    if (ScaleFactor > 2)
        RenderSpline36(ScreenWork.RGBA2xTex, targetTex, ScreenW, ScreenH);
    return true;
}

bool GLRenderer2D::RenderCuNNyRGB2x(int modelIndex, GLuint sourceTex,
                                    GLuint targetTex, int sourceWidth,
                                    int sourceHeight)
{
    if (modelIndex < 0 || modelIndex >= RendererSettings::GLCuNNyModelCount ||
        sourceWidth <= 0 || sourceHeight <= 0)
        return false;
    if (!Parent.ReconstructionPrograms.EnsureCuNNyPrograms())
        return false;

    const CuNNyModelInfo& model = kCuNNyModels[modelIndex];
    if (!model.RGB)
        return false;

    int currentWidth = sourceWidth * model.WorkScaleX;
    int currentHeight = sourceHeight * model.WorkScaleY;
    if (!Scratch.EnsureWorkTexture(0, currentWidth, currentHeight))
        return false;

    RenderCuNNyComputePass(Parent.ReconstructionPrograms.CuNNyInput(modelIndex), sourceTex, sourceTex,
                           Scratch.WorkTexture(0), sourceWidth, sourceHeight,
                           sourceWidth, sourceHeight);

    GLuint currentTex = Scratch.WorkTexture(0);
    int currentIndex = 0;
    for (int pass = 0; pass < model.ConvPasses; pass++)
    {
        const bool lastConv = pass == model.ConvPasses - 1;
        const int targetWidth = sourceWidth *
            (lastConv ? model.FinalWorkScaleX : model.WorkScaleX);
        const int targetHeight = sourceHeight *
            (lastConv ? model.FinalWorkScaleY : model.WorkScaleY);
        const int targetIndex = currentIndex == 0 ? 1 : 0;
        if (!Scratch.EnsureWorkTexture(targetIndex, targetWidth, targetHeight))
            return false;

        RenderCuNNyComputePass(Parent.ReconstructionPrograms.CuNNyConv(modelIndex, pass), currentTex,
                               sourceTex, Scratch.WorkTexture(targetIndex),
                               currentWidth, currentHeight,
                               sourceWidth, sourceHeight);
        currentTex = Scratch.WorkTexture(targetIndex);
        currentIndex = targetIndex;
        currentWidth = targetWidth;
        currentHeight = targetHeight;
    }

    RenderCuNNyComputePass(Parent.ReconstructionPrograms.CuNNyOutput(modelIndex), currentTex, sourceTex,
                           targetTex, currentWidth, currentHeight,
                           sourceWidth, sourceHeight);
    return true;
}

bool GLRenderer2D::RenderCuNNyRGBAtScale(int modelIndex, GLuint sourceTex,
                                         GLuint targetTex, int sourceWidth,
                                         int sourceHeight, int sourceScale)
{
    if (sourceScale == 2)
    {
        return RenderCuNNyRGB2x(modelIndex, sourceTex, targetTex,
                                sourceWidth, sourceHeight);
    }
    if (sourceScale != 4 ||
        !Scratch.EnsureResultTexture(sourceWidth * 2,
                                          sourceHeight * 2) ||
        !RenderCuNNyRGB2x(modelIndex, sourceTex,
                          Scratch.ResultTexture(),
                          sourceWidth, sourceHeight))
    {
        return false;
    }

    // Match the normal CuNNy scale-four chain: the model reconstructs one
    // two-times level, then Spline36 supplies the continuous final-size source
    // product before affine placement.
    RenderSpline36(Scratch.ResultTexture(), targetTex,
                   sourceWidth * 4, sourceHeight * 4);
    return true;
}

bool GLRenderer2D::RenderNNEDI3RGBAtScale(GLuint sourceTex, GLuint targetTex,
                                           int sourceWidth, int sourceHeight,
                                           int sourceScale,
                                           bool alphaOnly,
                                           bool premultipliedRGB)
{
    if (sourceWidth <= 0 || sourceHeight <= 0 ||
        (sourceScale != 2 && sourceScale != 4) ||
        !Parent.ReconstructionPrograms.EnsureNNEDI3ComputePrograms())
        return false;

    // The NNEDI3 compute shaders are dimension-driven. Reuse the transient
    // scaler work textures for affine logical surfaces and isolated OBJ slots.
    // Run the same second vertical/horizontal stage used by whole-scene NNEDI3
    // when the affine source product is four-times, then apply the matching
    // phase correction. Predict alpha only when NNEDI3 coverage is requested;
    // other reconstruction modes replace it without using it. Alpha
    // in targetTex is still not semantic authority: BG and OBJ composition
    // restore their original native presence separately.
    // Presentation alpha is a coverage field: constrain prediction to the
    // bracketing source samples, then bound the phase filter to its local
    // cell. This prevents new exterior lobes and interior holes without an
    // alpha cutoff. RGB and the whole-scene NNEDI3 path keep their own rules.
    const bool predictAlpha = alphaOnly || premultipliedRGB ||
        AffineAlpha == RendererSettings::AffineAlphaReconstruction::NNEDI3;
    if (!Scratch.EnsureWorkTexture(0, sourceWidth, sourceHeight * 2) ||
        !Scratch.EnsureWorkTexture(1, sourceWidth * 2, sourceHeight * 2))
        return false;

    RenderNNEDI3ComputePass(Parent.ReconstructionPrograms.NNEDI3Vertical(),
                            sourceTex,
                            Scratch.WorkTexture(0),
                            sourceWidth,
                            sourceHeight,
                            predictAlpha,
                            alphaOnly,
                            true,
                            premultipliedRGB);
    RenderNNEDI3ComputePass(Parent.ReconstructionPrograms.NNEDI3Horizontal(),
                            Scratch.WorkTexture(0),
                            Scratch.WorkTexture(1),
                            sourceWidth,
                            sourceHeight * 2,
                            predictAlpha,
                            alphaOnly,
                            true);

    if (sourceScale == 4)
    {
        if (!Scratch.EnsureWorkTexture(0,
                                    sourceWidth * 2,
                                    sourceHeight * 4))
            return false;

        RenderNNEDI3ComputePass(Parent.ReconstructionPrograms.NNEDI3Vertical(),
                                Scratch.WorkTexture(1),
                                Scratch.WorkTexture(0),
                                sourceWidth * 2,
                                sourceHeight * 2,
                                predictAlpha,
                                alphaOnly,
                                true);

        if (!Scratch.EnsureWorkTexture(1,
                                    sourceWidth * 4,
                                    sourceHeight * 4))
            return false;

        RenderNNEDI3ComputePass(Parent.ReconstructionPrograms.NNEDI3Horizontal(),
                                Scratch.WorkTexture(0),
                                Scratch.WorkTexture(1),
                                sourceWidth * 2,
                                sourceHeight * 4,
                                predictAlpha,
                                alphaOnly,
                                true);
        RenderSpline36(Scratch.WorkTexture(1), targetTex,
                       sourceWidth * 4, sourceHeight * 4,
                       -1.5f, -1.5f, false, true, premultipliedRGB);
        return true;
    }

    RenderSpline36(Scratch.WorkTexture(1), targetTex,
                   sourceWidth * 2, sourceHeight * 2,
                   -0.5f, -0.5f, false, true, premultipliedRGB);
    return true;
}

bool GLRenderer2D::ReconstructAffineAlpha(GLuint source, GLuint rgb, GLuint target,
                                          int width, int height, int scale,
                                          StrictAffineSourceEnhancementDecision rgbEnhancement)
{
    using Alpha = RendererSettings::AffineAlphaReconstruction;

    // Matching NNEDI3 and Spline36 RGB passes already reconstruct coverage.
    // Keep the final sampling/copy step (including its precision) unchanged.
    // xBRZ RGB edges depend on color and cannot replace mask-only edges.
    const bool reuseAlpha =
        (AffineAlpha == Alpha::NNEDI3 && rgbEnhancement ==
            StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources) ||
        (AffineAlpha == Alpha::Spline36 &&
            (rgbEnhancement == StrictAffineSourceEnhancementDecision::Spline36CachedAffineSources ||
             rgbEnhancement == StrictAffineSourceEnhancementDecision::Spline36Inline));
    if (reuseAlpha && target != rgb)
    {
        RenderFullscreenPassToTexture(MidpointAlphaShader, target,
                                       width * scale, height * scale, rgb, rgb);
        return true;
    }

    if (!Scratch.EnsureAlphaTextures(width, height, scale)) return false;
    const GLuint mask = Scratch.AlphaTexture(0);
    const GLuint alpha = reuseAlpha ? rgb : Scratch.AlphaTexture(1);
    if (!reuseAlpha)
    {
        glUseProgram(ReconstructionAlphaShader);
        Parent.Uniforms.Set1i(ReconstructionAlphaShader, "uBilinear", 0);
        RenderFullscreenPassToTexture(ReconstructionAlphaShader, Scratch.AlphaTexture(0),
                                       width, height, source, 0);
        switch (AffineAlpha)
        {
        case Alpha::NativeMask:
        case Alpha::Bilinear:
            glUseProgram(ReconstructionAlphaShader);
            Parent.Uniforms.Set1i(ReconstructionAlphaShader, "uBilinear", AffineAlpha == Alpha::Bilinear);
            RenderFullscreenPassToTexture(ReconstructionAlphaShader, alpha,
                                           width * scale, height * scale, mask, 0);
            break;
        case Alpha::Spline36:
            RenderSpline36(mask, alpha, width * scale, height * scale, 0.0f, 0.0f, false, true);
            break;
        case Alpha::NNEDI3:
            if (!RenderNNEDI3RGBAtScale(mask, alpha, width, height, scale, true)) return false;
            break;
        case Alpha::XBRZ:
            if (!RenderXBRZAtScale(mask, alpha, width, height, scale)) return false;
            break;
        default:
            return false;
        }
    }
    // Avoid framebuffer feedback when the caller replaces alpha in its RGB product.
    GLuint output = target == rgb ? Scratch.AlphaTexture(2) : target;
    RenderFullscreenPassToTexture(MidpointAlphaShader, output,
                                   width * scale, height * scale, rgb, alpha);
    if (output != target)
        RenderFullscreenPassToTexture(AlphaReplaceShader, target,
                                       width * scale, height * scale, output, output);
    return true;
}

bool GLRenderer2D::RenderStrictAffineCachedRGB(
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex,
    GLuint sourceTex,
    GLuint targetTex,
    int sourceWidth,
    int sourceHeight,
    int sourceScale)
{
    if (sourceEnhancement == StrictAffineSourceEnhancementDecision::NativeCachedAffineSources)
    {
        RenderFullscreenPassToTexture(AlphaReplaceShader, targetTex,
            sourceWidth * sourceScale, sourceHeight * sourceScale, sourceTex, sourceTex);
        return true;
    }
    if (sourceEnhancement == StrictAffineSourceEnhancementDecision::Spline36CachedAffineSources ||
        sourceEnhancement == StrictAffineSourceEnhancementDecision::Spline36Inline)
    {
        // Explicit reconstruction assigns display support to the alpha pass.
        // Filter the padded RGB through that support instead of clearing it
        // outside native presence and exposing black through fractional alpha.
        const bool sharedAlpha = AffineAlpha == RendererSettings::AffineAlphaReconstruction::Spline36;
        GLuint coverage = 0;
        if (sharedAlpha)
        {
            // Keep the original half-float mask conversion. Filter it beside
            // RGB with the same weights, rather than running Spline36 twice.
            if (!Scratch.EnsureAlphaTextures(sourceWidth, sourceHeight, sourceScale)) return false;
            coverage = Scratch.AlphaTexture(0);
            glUseProgram(ReconstructionAlphaShader);
            Parent.Uniforms.Set1i(ReconstructionAlphaShader, "uBilinear", false);
            RenderFullscreenPassToTexture(ReconstructionAlphaShader, coverage,
                sourceWidth, sourceHeight, sourceTex, 0);
        }
        RenderSpline36(sourceTex, targetTex,
                       sourceWidth * sourceScale,
                       sourceHeight * sourceScale,
                       0.0f, 0.0f, false, sharedAlpha, false, coverage);
        return true;
    }
    if (sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources)
    {
        return RenderArtCNNRGBAtScale(sourceModelIndex,
                                      sourceTex, targetTex,
                                      sourceWidth, sourceHeight,
                                      sourceScale);
    }
    if (sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources)
    {
        return RenderCuNNyRGBAtScale(sourceModelIndex, sourceTex, targetTex,
                                     sourceWidth, sourceHeight, sourceScale);
    }
    if (sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources)
    {
        return RenderNNEDI3RGBAtScale(sourceTex, targetTex,
                                      sourceWidth, sourceHeight,
                                      sourceScale, false,
                                      UsePremultipliedArtworkRGB(NNEDI3PremultipliedRGB,
                                          WholeSceneScaleAlgorithm,AffineAlpha));
    }
    if (sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources)
    {
        return RenderXBRZAtScale(sourceTex, targetTex,
                                 sourceWidth, sourceHeight,
                                 sourceScale);
    }
    return false;
}

void GLRenderer2D::RenderSpline36(GLuint sourceTex, GLuint targetTex,
                                  int width, int height,
                                  float sourceShiftX, float sourceShiftY,
                                  bool transparentSourceAware,
                                  bool boundedCoverageAlpha,
                                  bool resolvePremultipliedRGB, GLuint coverageSource)
{
    glUseProgram(Spline36Shader);
    GLint sourceShiftLoc = Parent.Uniforms.Get(Spline36Shader, "uSourceShift");
    if (sourceShiftLoc >= 0)
        glUniform2f(sourceShiftLoc, sourceShiftX, sourceShiftY);
    GLint transparentSourceAwareLoc =
        Parent.Uniforms.Get(Spline36Shader, "uTransparentSourceAware");
    if (transparentSourceAwareLoc >= 0)
        glUniform1i(transparentSourceAwareLoc, transparentSourceAware);
    Parent.Uniforms.Set1i(Spline36Shader, "uBoundedCoverageAlpha", boundedCoverageAlpha);
    Parent.Uniforms.Set1i(Spline36Shader, "uResolvePremultipliedRGB", resolvePremultipliedRGB);
    Parent.Uniforms.Set1i(Spline36Shader, "uBilinearAlpha", 0);

    Parent.Uniforms.Set1i(Spline36Shader, "uUseCoverageSource", coverageSource != 0);
    Parent.Uniforms.Set1i(Spline36Shader, "AlphaSource", 1);
    RenderFullscreenPassToTexture(Spline36Shader, targetTex, width, height, sourceTex, coverageSource);
}

void GLRenderer2D::ArtCNNWorkspace::Release()
{
    const GLuint textures[] = {YUVTex, Conv0Tex, ConvWorkTex[0], ConvWorkTex[1],
                               PackedTex, Luma2xTex, YUVA2xTex, RGBA2xTex};
    glDeleteTextures(std::size(textures), textures);
    glDeleteFramebuffers(1, &YUVFB);
    *this = {};
}

bool GLRenderer2D::ArtCNNWorkspace::Ensure(int width, int height, GLint maxSize)
{
    if (width <= 0 || height <= 0)
        return false;
    if (Width == width && Height == height)
        return true;

    if (width > maxSize / 2 || height > maxSize / 2)
        return false;

    Release();
    for (GLuint* tex : {&YUVTex, &Conv0Tex, &ConvWorkTex[0], &ConvWorkTex[1],
                        &PackedTex, &Luma2xTex, &YUVA2xTex, &RGBA2xTex})
    {
        const int scale = tex == &YUVTex || tex == &PackedTex ? 1 : 2;
        glGenTextures(1, tex);
        glBindTexture(GL_TEXTURE_2D, *tex);
        glDefaultTexParams(GL_TEXTURE_2D);
        if (tex == &YUVTex)
        {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        }
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width * scale, height * scale,
                     0, GL_RGBA, GL_HALF_FLOAT, nullptr);
        GLint allocated = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &allocated);
        if (allocated != width * scale)
        {
            Release();
            return false;
        }
    }
    glGenFramebuffers(1, &YUVFB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, YUVFB);
    glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, YUVTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    {
        Release();
        return false;
    }
    Width = width;
    Height = height;
    return true;
}

void GLRenderer2D::RenderArtCNNComputePass(const ArtCNNWorkspace& work, GLuint shader,
                                          GLuint targetTex, int pass)
{
    const int nativeWidth = work.Width, nativeHeight = work.Height;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(shader);
    SetArtCNNComputeSizeUniforms(Parent.Uniforms, shader, nativeWidth, nativeHeight);

    for (int unit = 0; unit < (int)kArtCNNSamplerUniformCount; unit++)
        BindTextureUnit(unit, 0);

    switch (pass)
    {
    case 0:
        BindTextureUnit(0, work.YUVTex);
        break;
    case 1:
        BindTextureUnit(1, work.Conv0Tex);
        break;
    case 2:
        BindTextureUnit(2, work.ConvWorkTex[0]);
        break;
    case 3:
        BindTextureUnit(3, work.ConvWorkTex[1]);
        break;
    case 4:
        BindTextureUnit(4, work.ConvWorkTex[0]);
        break;
    case 5:
        BindTextureUnit(5, work.ConvWorkTex[1]);
        break;
    case 6:
        BindTextureUnit(1, work.Conv0Tex);
        BindTextureUnit(6, work.ConvWorkTex[0]);
        break;
    default:
        BindTextureUnit(7, work.PackedTex);
        break;
    }

    glBindImageTexture(0, targetTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    const int dispatchWidth = (pass == 7) ? nativeWidth * 2 : nativeWidth;
    const int dispatchHeight = (pass == 7) ? nativeHeight * 2 : nativeHeight;
    glDispatchCompute((GLuint)((dispatchWidth + 7) / 8), (GLuint)((dispatchHeight + 7) / 8), 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                    GL_TEXTURE_FETCH_BARRIER_BIT |
                    GL_FRAMEBUFFER_BARRIER_BIT);
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glActiveTexture(GL_TEXTURE0);
}

bool GLRenderer2D::RenderArtCNN2x(int modelIndex, GLuint sourceTex, GLuint targetTex)
{
    return RenderArtCNNRGBAtScale(modelIndex, sourceTex, targetTex,
                                  256, 192, ScaleFactor);
}

bool GLRenderer2D::RenderArtCNNRGBAtScale(int modelIndex, GLuint sourceTex,
                                          GLuint targetTex, int sourceWidth,
                                          int sourceHeight, int sourceScale)
{
    if (modelIndex < 0 || modelIndex >= RendererSettings::GLArtCNNModelCount)
        return false;
    auto& work = sourceWidth == 256 && sourceHeight == 192 ? ScreenWork : ArtworkWork;
    if (sourceWidth <= 0 || sourceHeight <= 0 || sourceScale < 2 ||
        !Parent.ReconstructionPrograms.EnsureArtCNNComputePrograms(modelIndex) ||
        !work.Ensure(sourceWidth, sourceHeight, Parent.MaxTextureSize()))
        return false;

    const int width2x = sourceWidth * 2;
    const int height2x = sourceHeight * 2;
    RenderFullscreenPass(RGBAToYUVAShader, work.YUVFB,
                         sourceWidth, sourceHeight, sourceTex, 0);
    RenderArtCNNComputePass(work, Parent.ReconstructionPrograms.ArtCNNConv(modelIndex, 0),
                            work.Conv0Tex, 0);
    RenderArtCNNComputePass(work, Parent.ReconstructionPrograms.ArtCNNConv(modelIndex, 1),
                            work.ConvWorkTex[0], 1);
    RenderArtCNNComputePass(work, Parent.ReconstructionPrograms.ArtCNNConv(modelIndex, 2),
                            work.ConvWorkTex[1], 2);
    RenderArtCNNComputePass(work, Parent.ReconstructionPrograms.ArtCNNConv(modelIndex, 3),
                            work.ConvWorkTex[0], 3);
    RenderArtCNNComputePass(work, Parent.ReconstructionPrograms.ArtCNNConv(modelIndex, 4),
                            work.ConvWorkTex[1], 4);
    RenderArtCNNComputePass(work, Parent.ReconstructionPrograms.ArtCNNConv(modelIndex, 5),
                            work.ConvWorkTex[0], 5);
    RenderArtCNNComputePass(work, Parent.ReconstructionPrograms.ArtCNNConv(modelIndex, 6),
                            work.PackedTex, 6);
    RenderArtCNNComputePass(work, Parent.ReconstructionPrograms.ArtCNNDepthToSpace(modelIndex),
                            work.Luma2xTex, 7);

    RenderSpline36(work.YUVTex, work.YUVA2xTex, width2x, height2x);

    GLuint rgba2xTarget = sourceScale == 2 ? targetTex : work.RGBA2xTex;
    glUseProgram(ArtCNNYUVAToRGBA2xShader);
    Parent.Uniforms.Set1i(ArtCNNYUVAToRGBA2xShader, "uUseAlphaSource", 0);
    RenderFullscreenPassToTexture(ArtCNNYUVAToRGBA2xShader, rgba2xTarget,
                                  width2x, height2x,
                                  work.YUVA2xTex, work.Luma2xTex);

    if (sourceScale > 2)
        RenderSpline36(work.RGBA2xTex, targetTex,
                       sourceWidth * sourceScale,
                       sourceHeight * sourceScale);
    return true;
}

bool GLRenderer2D::RenderArtCNN2xGuarded(int modelIndex, GLuint sourceTex, GLuint targetTex, bool secondLayer)
{
    if (!WholeSceneScaleSourceBoundaryGuard)
        return RenderArtCNN2x(modelIndex, sourceTex, targetTex);

    if (!RenderArtCNN2x(modelIndex, sourceTex, UpscaledGuardColorTex))
        return false;

    RenderNativeBoundaryGuard(UpscaledGuardColorTex, sourceTex, targetTex, secondLayer);
    return true;
}

bool GLRenderer2D::RenderCuNNy2xGuarded(int modelIndex, GLuint sourceTex, GLuint targetTex, bool secondLayer)
{
    if (!WholeSceneScaleSourceBoundaryGuard)
        return RenderCuNNy2x(modelIndex, sourceTex, targetTex);

    if (!RenderCuNNy2x(modelIndex, sourceTex, UpscaledGuardColorTex))
        return false;

    RenderNativeBoundaryGuard(UpscaledGuardColorTex, sourceTex, targetTex, secondLayer);
    return true;
}

void GLRenderer2D::RenderNNEDI3ComputePass(GLuint shader, GLuint sourceTex, GLuint targetTex,
                                           int sourceWidth, int sourceHeight,
                                           bool predictAlpha,
                                           bool alphaOnly,
                                           bool boundedCoverageAlpha,
                                           bool premultiplyInput)
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(shader);
    Parent.Uniforms.Set2i(shader, "uSrcSize", sourceWidth, sourceHeight);
    Parent.Uniforms.Set1i(shader, "uPredictAlpha", predictAlpha);
    Parent.Uniforms.Set1i(shader, "uAlphaOnly", alphaOnly);
    Parent.Uniforms.Set1i(shader, "uBoundedCoverageAlpha", boundedCoverageAlpha);
    Parent.Uniforms.Set1i(shader, "uPremultiplyInput", premultiplyInput);
    Parent.Uniforms.Set2i(shader, "uWorkOrigin", 0, 0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);

    glBindImageTexture(0, targetTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glDispatchCompute((GLuint)((sourceWidth + 7) / 8), (GLuint)((sourceHeight + 7) / 8), 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                    GL_TEXTURE_FETCH_BARRIER_BIT |
                    GL_FRAMEBUFFER_BARRIER_BIT);
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glActiveTexture(GL_TEXTURE0);
}

bool GLRenderer2D::RenderNNEDI32x(GLuint sourceTex, GLuint targetTex,
                                  bool predictAlpha)
{
    if (!Parent.ReconstructionPrograms.EnsureNNEDI3ComputePrograms() ||
        !ScreenWork.Ensure(256, 192, Parent.MaxTextureSize()))
        return false;

    RenderNNEDI3ComputePass(Parent.ReconstructionPrograms.NNEDI3Vertical(), sourceTex,
                            NNEDI3VerticalTex, 256, 192, predictAlpha);
    RenderNNEDI3ComputePass(Parent.ReconstructionPrograms.NNEDI3Horizontal(), NNEDI3VerticalTex,
                            ScreenWork.Luma2xTex, 256, 384, predictAlpha);

    if (ScaleFactor >= 4)
    {
        RenderNNEDI3ComputePass(Parent.ReconstructionPrograms.NNEDI3Vertical(), ScreenWork.Luma2xTex,
                                NNEDI3Vertical4xTex, 512, 384,
                                predictAlpha);
        RenderNNEDI3ComputePass(Parent.ReconstructionPrograms.NNEDI3Horizontal(),
                                NNEDI3Vertical4xTex, NNEDI3Luma4xTex,
                                512, 768, predictAlpha);

        const int targetWidth = (ScaleFactor == 4) ? 1024 : ScreenW;
        const int targetHeight = (ScaleFactor == 4) ? 768 : ScreenH;
        RenderSpline36(NNEDI3Luma4xTex, targetTex, targetWidth, targetHeight, -1.5f, -1.5f);
        return true;
    }

    const int targetWidth = (ScaleFactor == 2) ? 512 : ScreenW;
    const int targetHeight = (ScaleFactor == 2) ? 384 : ScreenH;
    RenderSpline36(ScreenWork.Luma2xTex, targetTex, targetWidth, targetHeight, -0.5f, -0.5f);
    return true;
}

void GLRenderer2D::RenderNativeBoundaryGuard(GLuint scaledTex, GLuint nativeTex, GLuint targetTex, bool secondLayer)
{
    glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ArtCNNOutputFB);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, ScreenW, ScreenH);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(NativeBoundaryGuardShader);

    GLint scaleLoc = Parent.Uniforms.Get(NativeBoundaryGuardShader, "uScaleFactor");
    if (scaleLoc >= 0)
        glUniform1i(scaleLoc, ScaleFactor);

    GLint secondLayerLoc = Parent.Uniforms.Get(NativeBoundaryGuardShader, "uSecondLayer");
    if (secondLayerLoc >= 0)
        glUniform1i(secondLayerLoc, secondLayer);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scaledTex);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, nativeTex);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, UpscaledCoverageTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);
}

bool GLRenderer2D::RenderNNEDI32xGuarded(GLuint sourceTex, GLuint targetTex, bool secondLayer)
{
    if (!WholeSceneScaleSourceBoundaryGuard)
        return RenderNNEDI32x(sourceTex, targetTex);

    if (!RenderNNEDI32x(sourceTex, UpscaledGuardColorTex))
        return false;
    RenderNativeBoundaryGuard(UpscaledGuardColorTex, sourceTex, targetTex, secondLayer);
    return true;
}

bool GLRenderer2D::EnsureXBRZInfoTexture(int width, int height)
{
    if (width <= 0 || height <= 0)
        return false;
    if (XBRZInfoWidth == static_cast<u32>(width) &&
        XBRZInfoHeight == static_cast<u32>(height))
        return true;

    const GLint maxTextureSize = Parent.MaxTextureSize();
    if (width > maxTextureSize || height > maxTextureSize)
        return false;

    glBindTexture(GL_TEXTURE_2D, XBRZInfoTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, XBRZInfoFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         XBRZInfoTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    XBRZInfoWidth = width;
    XBRZInfoHeight = height;
    return true;
}

bool GLRenderer2D::RenderXBRZAtScale(GLuint sourceTex, GLuint targetTex,
                                     int sourceWidth, int sourceHeight,
                                     int sourceScale)
{
    if (sourceScale < 2 ||
        !EnsureXBRZInfoTexture(sourceWidth, sourceHeight))
        return false;

    RenderFullscreenPass(XBRZPreprocessShader,
                         XBRZInfoFB,
                         sourceWidth,
                         sourceHeight,
                         sourceTex,
                         0);
    glUseProgram(XBRZFreescaleShader);
    Parent.Uniforms.Set1i(XBRZFreescaleShader, "uBilinearAlpha", 0);
    RenderFullscreenPassToTexture(XBRZFreescaleShader,
                                  targetTex,
                                  sourceWidth * sourceScale,
                                  sourceHeight * sourceScale,
                                  sourceTex,
                                  XBRZInfoTex);
    return true;
}

void GLRenderer2D::RenderXBRZ(GLuint sourceTex, GLuint targetTex)
{
    RenderXBRZAtScale(sourceTex, targetTex, 256, 192, ScaleFactor);
}

void GLRenderer2D::RenderXBRZGuarded(GLuint sourceTex, GLuint targetTex, bool secondLayer)
{
    if (!WholeSceneScaleSourceBoundaryGuard)
    {
        RenderXBRZ(sourceTex, targetTex);
        return;
    }

    RenderXBRZ(sourceTex, UpscaledGuardColorTex);
    RenderNativeBoundaryGuard(UpscaledGuardColorTex, sourceTex, targetTex, secondLayer);
}

}
