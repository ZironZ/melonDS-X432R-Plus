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

#include "GPU_OpenGL.h"
#include "WideMelon.h"
#include "WideTransitionPolicy.h"
#include "ComputeCaptureTexture.h"
#include "GLTextureAF.h"
#include "WideTransitionMask.h"
#include "GPU3D_Texture2DPolicy.h"
#include "GPU3D_TextureBoundsPolicy.h"
#include "GPU3D_TextureMarginPolicy.h"
#include "GPU3D_TextureSamplingPolicy.h"

#include <assert.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

#include "Utils.h"

#include "OpenGLSupport.h"
#include "OpenGLProgramBatch.h"

#include "GPU3D_Compute_shaders.h"
#include "SSAODepth.h"
#include "GPU3D_ComputeGeometry.h"

namespace melonDS
{

static bool AddUniqueTexcoord(s16 value, s16 values[4], int& count)
{
    for (int i = 0; i < count; i++)
    {
        if (values[i] == value)
            return true;
    }
    if (count >= 2)
        return false;

    values[count++] = value;
    return true;
}

static bool AddUniquePositionCoord(s32 value, s32 values[4], int& count)
{
    for (int i = 0; i < count; i++)
    {
        if (values[i] == value)
            return true;
    }
    if (count >= 2)
        return false;

    values[count++] = value;
    return true;
}

ComputeRenderer3D::ComputeRenderer3D(melonDS::GPU3D& gpu3D, GLRenderer& parent)
    : Renderer3D(gpu3D), Parent(parent), Texcache(gpu3D.GPU, TexcacheOpenGLLoader(true))
{
    ScaleFactor = 0;
    HiresCoordinates = false;
    MSAA = false;
}

bool ComputeRenderer3D::CompileShader(GLuint& shader, const std::string& source, const std::initializer_list<const char*>& defines)
{
    std::string shaderName;
    std::string shaderSource;
    shaderSource += "#version 430 core\n";
    for (const char* define : defines)
    {
        shaderSource += "#define ";
        shaderSource += define;
        shaderSource += '\n';
        shaderName += define;
        shaderName += ',';
    }
    shaderSource += "#define ScreenWidth ";
    shaderSource += std::to_string(ScreenWidth);
    shaderSource += "\n#define ScreenHeight ";
    shaderSource += std::to_string(ScreenHeight);
    shaderSource += "\n#define OutputWidth ";
    shaderSource += std::to_string(OutputWidth);
    shaderSource += "\n#define OutputHeight ";
    shaderSource += std::to_string(OutputHeight);
    shaderSource += "\n#define NativeWidth ";
    shaderSource += std::to_string(256 * ScaleFactor);
    shaderSource += "\n#define NativeHeight ";
    shaderSource += std::to_string(192 * ScaleFactor);
    if (WideMelon::Enabled())
        shaderSource += "\n#define Widescreen";
    shaderSource += "\n#define MaxWorkTiles ";
    shaderSource += std::to_string(MaxWorkTiles);
    shaderSource += "\n#define TileSize ";
    shaderSource += std::to_string(TileSize);
    shaderSource += "\nconst int CoarseTileCountY = ";
    shaderSource += std::to_string(CoarseTileCountY) + ";";
    shaderSource += "\n#define CoarseTileArea ";
    shaderSource += std::to_string(CoarseTileArea);
    shaderSource += "\n#define ClearCoarseBinMaskLocalSize ";
    shaderSource += std::to_string(ClearCoarseBinMaskLocalSize);
    if (TextureFilter.Filtered())
    {
        shaderSource += "\n#define FILTERABLE_TEXTURE_CACHE";
    }

    if (SSAO && (std::string_view(*defines.begin()) == "DepthBlend" ||
                 std::string_view(*defines.begin()) == "FinalPass"))
    {
        shaderSource += "\n#define SSAODepth\n#define RasterScale " + std::to_string(ScaleFactor) + "\n";
    }
    shaderSource += TextureAF::ManualShader(ManualTaps);
    shaderSource += ComputeRendererShaders::Common;
    shaderSource += source;

    if (PendingPrograms)
        return PendingPrograms->AddCompute(shader, shaderSource, shaderName);
    return OpenGL::CompileComputeProgram(shader, shaderSource.c_str(), shaderName.c_str());
}

void ComputeRenderer3D::ShaderCompileStep(int& current, int& count)
{
    current = ShaderStepIdx;
    ShaderStepIdx++;
    count = 33;
    switch (current)
    {
    case 0:
        if (!SerialCompile && OpenGL::ParallelCompilerFunction())
            PendingPrograms = std::make_unique<OpenGL::ProgramBatch>();
        CompileShader(ShaderInterpXSpans[0], ComputeRendererShaders::InterpSpans, {"InterpSpans", "ZBuffer"});
        return;
    case 1:
        CompileShader(ShaderInterpXSpans[1], ComputeRendererShaders::InterpSpans, {"InterpSpans", "WBuffer"});
        return;
    case 2:
        CompileShader(ShaderBinCombined, ComputeRendererShaders::BinCombined, {"BinCombined"});
        return;
    case 3:
        CompileShader(ShaderDepthBlend[0], ComputeRendererShaders::DepthBlend, {"DepthBlend", "ZBuffer"});
        return;
    case 4:
        CompileShader(ShaderDepthBlend[1], ComputeRendererShaders::DepthBlend, {"DepthBlend", "WBuffer"});
        return;
    case 5:
        CompileShader(ShaderRasteriseNoTexture[0], ComputeRendererShaders::Rasterise, {"Rasterise", "ZBuffer", "NoTexture"});
        return;
    case 6:
        CompileShader(ShaderRasteriseNoTexture[1], ComputeRendererShaders::Rasterise, {"Rasterise", "WBuffer", "NoTexture"});
        return;
    case 7:
        CompileShader(ShaderRasteriseNoTextureToon[0], ComputeRendererShaders::Rasterise, {"Rasterise", "ZBuffer", "NoTexture", "Toon"});
        return;
    case 8:
        CompileShader(ShaderRasteriseNoTextureToon[1], ComputeRendererShaders::Rasterise, {"Rasterise", "WBuffer", "NoTexture", "Toon"});
        return;
    case 9:
        CompileShader(ShaderRasteriseNoTextureHighlight[0], ComputeRendererShaders::Rasterise, {"Rasterise", "ZBuffer", "NoTexture", "Highlight"});
        return;
    case 10:
        CompileShader(ShaderRasteriseNoTextureHighlight[1], ComputeRendererShaders::Rasterise, {"Rasterise", "WBuffer", "NoTexture", "Highlight"});
        return;
    case 11:
        CompileShader(ShaderRasteriseUseTextureDecal[0], ComputeRendererShaders::Rasterise, {"Rasterise", "ZBuffer", "UseTexture", "Decal"});
        return;
    case 12:
        CompileShader(ShaderRasteriseUseTextureDecal[1], ComputeRendererShaders::Rasterise, {"Rasterise", "WBuffer", "UseTexture", "Decal"});
        return;
    case 13:
        CompileShader(ShaderRasteriseUseTextureModulate[0], ComputeRendererShaders::Rasterise, {"Rasterise", "ZBuffer", "UseTexture", "Modulate"});
        return;
    case 14:
        CompileShader(ShaderRasteriseUseTextureModulate[1], ComputeRendererShaders::Rasterise, {"Rasterise", "WBuffer", "UseTexture", "Modulate"});
        return;
    case 15:
        CompileShader(ShaderRasteriseUseTextureToon[0], ComputeRendererShaders::Rasterise, {"Rasterise", "ZBuffer", "UseTexture", "Toon"});
        return;
    case 16:
        CompileShader(ShaderRasteriseUseTextureToon[1], ComputeRendererShaders::Rasterise, {"Rasterise", "WBuffer", "UseTexture", "Toon"});
        return;
    case 17:
        CompileShader(ShaderRasteriseUseTextureHighlight[0], ComputeRendererShaders::Rasterise, {"Rasterise", "ZBuffer", "UseTexture", "Highlight"});
        return;
    case 18:
        CompileShader(ShaderRasteriseUseTextureHighlight[1], ComputeRendererShaders::Rasterise, {"Rasterise", "WBuffer", "UseTexture", "Highlight"});
        return;
    case 19:
        CompileShader(ShaderRasteriseShadowMask[0], ComputeRendererShaders::Rasterise, {"Rasterise", "ZBuffer", "ShadowMask"});
        return;
    case 20:
        CompileShader(ShaderRasteriseShadowMask[1], ComputeRendererShaders::Rasterise, {"Rasterise", "WBuffer", "ShadowMask"});
        return;
    case 21:
        CompileShader(ShaderClearCoarseBinMask, ComputeRendererShaders::ClearCoarseBinMask, {"ClearCoarseBinMask"});
        return;
    case 22:
        CompileShader(ShaderClearIndirectWorkCount, ComputeRendererShaders::ClearIndirectWorkCount, {"ClearIndirectWorkCount"});
        return;
    case 23:
        CompileShader(ShaderCalculateWorkListOffset, ComputeRendererShaders::CalcOffsets, {"CalculateWorkOffsets"});
        return;
    case 24:
        CompileShader(ShaderSortWork, ComputeRendererShaders::SortWork, {"SortWork"});
        return;
    case 25:
        CompileShader(ShaderFinalPass[0], ComputeRendererShaders::FinalPass, {"FinalPass"});
        return;
    case 26:
        CompileShader(ShaderFinalPass[1], ComputeRendererShaders::FinalPass, {"FinalPass", "EdgeMarking"});
        return;
    case 27:
        CompileShader(ShaderFinalPass[2], ComputeRendererShaders::FinalPass, {"FinalPass", "Fog"});
        return;
    case 28:
        CompileShader(ShaderFinalPass[3], ComputeRendererShaders::FinalPass, {"FinalPass", "EdgeMarking", "Fog"});
        return;
    case 29:
        CompileShader(ShaderFinalPass[4], ComputeRendererShaders::FinalPass, {"FinalPass", "AntiAliasing"});
        return;
    case 30:
        CompileShader(ShaderFinalPass[5], ComputeRendererShaders::FinalPass, {"FinalPass", "AntiAliasing", "EdgeMarking"});
        return;
    case 31:
        CompileShader(ShaderFinalPass[6], ComputeRendererShaders::FinalPass, {"FinalPass", "AntiAliasing", "Fog"});
        return;
    case 32:
        CompileShader(ShaderFinalPass[7], ComputeRendererShaders::FinalPass, {"FinalPass", "AntiAliasing", "EdgeMarking", "Fog"});
        if (PendingPrograms)
        {
            if (!PendingPrograms->Finish())
            {
                // Retry through the original compiler once for this instance.
                SerialCompile = true;
                ShaderStepIdx = 0;
            }
            PendingPrograms.reset();
        }
        // Parallel compilation only publishes linked programs after Finish().
        if (ShaderStepIdx != 0)
        {
            for (int i = 0; i < 2; i++)
                SetupCountULoc[i] = glGetUniformLocation(ShaderInterpXSpans[i], "SetupCount");
        }
        return;
    default:
        __builtin_unreachable();
        return;
    }
}

void blah(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar *message, const void *userParam)
{
    printf("%s\n", message);
}

bool ComputeRenderer3D::Init()
{
    //glDebugMessageCallback(blah, NULL);
    //glEnable(GL_DEBUG_OUTPUT);
    glGenBuffers(1, &YSpanSetupMemory);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, YSpanSetupMemory);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(SpanSetupY)*MaxYSpanSetups, nullptr, GL_DYNAMIC_DRAW);
    
    glGenBuffers(1, &RenderPolygonMemory);


    glGenBuffers(1, &XSpanSetupMemory);
    glGenBuffers(1, &BinResultMemory);
    glGenBuffers(1, &FinalTileMemory);
    glGenBuffers(1, &YSpanIndicesTextureMemory);
    glGenBuffers(tilememoryLayer_Num, TileMemory);
    glGenBuffers(1, &WorkDescMemory);

    glGenTextures(1, &YSpanIndicesTexture);

    glGenBuffers(1, &MetaUniformMemory);
    glBindBuffer(GL_UNIFORM_BUFFER, MetaUniformMemory);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(MetaUniform), nullptr, GL_DYNAMIC_DRAW);

    glGenSamplers(18, Samplers);
    for (u32 j = 0; j < 3; j++)
    {
        for (u32 i = 0; i < 3; i++)
        {
            const GLenum translateWrapMode[3] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT};
            const u32 sampler = i + j * 3;
            glSamplerParameteri(Samplers[sampler], GL_TEXTURE_WRAP_S, translateWrapMode[i]);
            glSamplerParameteri(Samplers[sampler], GL_TEXTURE_WRAP_T, translateWrapMode[j]);
            glSamplerParameteri(Samplers[sampler], GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glSamplerParameteri(Samplers[sampler], GL_TEXTURE_MAG_FILTER, GL_NEAREST);

            glSamplerParameteri(Samplers[sampler + 9], GL_TEXTURE_WRAP_S, translateWrapMode[i]);
            glSamplerParameteri(Samplers[sampler + 9], GL_TEXTURE_WRAP_T, translateWrapMode[j]);
            glSamplerParameteri(Samplers[sampler + 9], GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glSamplerParameteri(Samplers[sampler + 9], GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
    }

    // init textures for the clear bitmap
    glGenTextures(2, ClearBitmapTex);

    glBindTexture(GL_TEXTURE_2D, ClearBitmapTex[0]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32UI, 256, 256, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);

    glBindTexture(GL_TEXTURE_2D, ClearBitmapTex[1]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32UI, 256, 256, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);

    ClearBitmap[0] = new u32[256*256];
    ClearBitmap[1] = new u32[256*256];

    return true;
}

ComputeRenderer3D::~ComputeRenderer3D()
{
    DeleteShaders();
    Texcache.Reset();

    glDeleteBuffers(1, &YSpanSetupMemory);
    glDeleteBuffers(1, &RenderPolygonMemory);
    glDeleteBuffers(1, &XSpanSetupMemory);
    glDeleteBuffers(1, &BinResultMemory);
    glDeleteBuffers(tilememoryLayer_Num, TileMemory);
    glDeleteBuffers(1, &WorkDescMemory);
    glDeleteBuffers(1, &FinalTileMemory);
    glDeleteBuffers(1, &YSpanIndicesTextureMemory);
    glDeleteTextures(1, &YSpanIndicesTexture);
    glDeleteTextures(1, &Framebuffer);
    glDeleteTextures(1, &NativeCenterTex);
    glDeleteBuffers(1, &MetaUniformMemory);

    glDeleteSamplers(18, Samplers);

    glDeleteTextures(2, ClearBitmapTex);
    delete[] ClearBitmap[0];
    delete[] ClearBitmap[1];
}

void ComputeRenderer3D::DeleteShaders()
{
    PendingPrograms.reset();
    std::initializer_list<GLuint*> allPrograms =
    {
        &ShaderInterpXSpans[0],
        &ShaderInterpXSpans[1],
        &ShaderBinCombined,
        &ShaderDepthBlend[0],
        &ShaderDepthBlend[1],
        &ShaderRasteriseNoTexture[0],
        &ShaderRasteriseNoTexture[1],
        &ShaderRasteriseNoTextureToon[0],
        &ShaderRasteriseNoTextureToon[1],
        &ShaderRasteriseNoTextureHighlight[0],
        &ShaderRasteriseNoTextureHighlight[1],
        &ShaderRasteriseUseTextureDecal[0],
        &ShaderRasteriseUseTextureDecal[1],
        &ShaderRasteriseUseTextureModulate[0],
        &ShaderRasteriseUseTextureModulate[1],
        &ShaderRasteriseUseTextureToon[0],
        &ShaderRasteriseUseTextureToon[1],
        &ShaderRasteriseUseTextureHighlight[0],
        &ShaderRasteriseUseTextureHighlight[1],
        &ShaderRasteriseShadowMask[0],
        &ShaderRasteriseShadowMask[1],
        &ShaderClearCoarseBinMask,
        &ShaderClearIndirectWorkCount,
        &ShaderCalculateWorkListOffset,
        &ShaderSortWork,
        &ShaderFinalPass[0],
        &ShaderFinalPass[1],
        &ShaderFinalPass[2],
        &ShaderFinalPass[3],
        &ShaderFinalPass[4],
        &ShaderFinalPass[5],
        &ShaderFinalPass[6],
        &ShaderFinalPass[7],
    };
    for (GLuint* program : allPrograms)
    {
        if (*program != 0)
            glDeleteProgram(*program);
        *program = 0;
    }
    ShaderStepIdx = 0;
}

void ComputeRenderer3D::Reset()
{
    Texcache.Reset();
    ClearBitmapDirty = 0x3;
    LastRenderFrameSkipped = false;
}

void ComputeRenderer3D::SetRenderSettings(int scale, bool highResolutionCoordinates,
                                          bool highPrecisionTextureCoordinates, bool msaa,
                                          const RendererSettings::TextureFilterSettings& textureFilter,
                                          const RendererSettings::TextureScalingSettings& textureScaling)
{
    const bool initialized = Framebuffer != 0;
    // Native edge setup uses the DS integer grid. Project onto that same
    // grid even when subpixel coordinates are selected for upscaling.
    highResolutionCoordinates = highResolutionCoordinates && scale > 1;
    const bool ssaoChanged = SSAO != (Parent.ShadedTex3D != 0);
    SSAO = Parent.ShadedTex3D != 0;
    const bool scaleChanged = scale != ScaleFactor;
    const bool anisotropyChanged = textureFilter.Anisotropy != TextureFilter.Anisotropy ||
        textureFilter.Implementation != TextureFilter.Implementation;
    const bool settingsChanged =
        highResolutionCoordinates != HiresCoordinates ||
        highPrecisionTextureCoordinates != HighPrecisionTextureCoordinates ||
        msaa != MSAA ||
        textureFilter != TextureFilter ||
        textureScaling != TextureScaling;

    if (initialized && !scaleChanged && !settingsChanged && !ssaoChanged)
        return;

    Texcache.ApplyTextureSettings(scale, textureFilter, textureScaling);

    const bool rendererStorageChanged = !initialized || scaleChanged || ssaoChanged;
    float driverLevel;
    const int taps = OpenGL::SelectAF(textureFilter, true, driverLevel);
    const bool shadersChanged = rendererStorageChanged || textureFilter.Filtered() != TextureFilter.Filtered() ||
        ManualTaps != taps;
    ManualTaps = taps;

    HiresCoordinates = highResolutionCoordinates;
    HighPrecisionTextureCoordinates = highPrecisionTextureCoordinates;
    MSAA = msaa;
    TextureFilter = textureFilter;
    TextureScaling = textureScaling;
    GPU3D.RenderFrameIdentical = false;

    if (shadersChanged)
    {
        if (initialized)
            DeleteShaders();
        ShaderStepIdx = 0;
    }

    if (!rendererStorageChanged)
    {
        if (anisotropyChanged)
            OpenGL::ConfigureComputeSamplers(Samplers, textureFilter, ManualTaps != 0);
        return;
    }

    ScaleFactor = scale;
    OutputWidth = WideMelon::Width() * ScaleFactor;
    OutputHeight = WideMelon::Height() * ScaleFactor;
    const auto layout = MakeComputeRasterLayout(OutputWidth, OutputHeight, ScaleFactor);

    std::printf("Scale: %d\n", ScaleFactor);
    std::printf("TileScale: %d\n", layout.TileScale);

    TileSize = layout.TileSize;
    CoarseTileCountY = layout.CoarseTilesY;
    ClearCoarseBinMaskLocalSize = layout.ClearBinLocalSize;
    CoarseTileArea = layout.CoarseArea();
    CoarseTileW = layout.CoarseWidth();
    CoarseTileH = layout.CoarseHeight();
    ScreenWidth = layout.Width;
    ScreenHeight = layout.Height;
    TilesPerLine = layout.TilesPerLine();
    TileLines = layout.TileLines();
    MaxWorkTiles = layout.MaxWorkTiles();

    OpenGL::ConfigureComputeSamplers(Samplers, textureFilter, ManualTaps != 0);

    for (int i = 0; i < tilememoryLayer_Num; i++)
    {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, TileMemory[i]);
        glBufferData(GL_SHADER_STORAGE_BUFFER, 4*TileSize*TileSize*MaxWorkTiles, nullptr, GL_DYNAMIC_DRAW);
    }

    static_assert(sizeof(RenderPolygons) % 16 == 0);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, RenderPolygonMemory);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(RenderPolygons) +
        (SSAO ? std::size(RenderPolygons) * sizeof(SSAODepthPlane) : 0), nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, FinalTileMemory);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(u32) * (SSAO ? 7 : 6) * ScreenWidth * ScreenHeight,
                 nullptr, GL_DYNAMIC_DRAW);

    int binResultSize = sizeof(RasterBinResultHeader)
        + TilesPerLine*TileLines*CoarseBinStride*4 // BinnedMaskCoarse
        + TilesPerLine*TileLines*BinStride*4 // BinnedMask
        + TilesPerLine*TileLines*BinStride*4; // WorkOffsets
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, BinResultMemory);
    glBufferData(GL_SHADER_STORAGE_BUFFER, binResultSize, nullptr, GL_DYNAMIC_DRAW);

    glBindBuffer(GL_SHADER_STORAGE_BUFFER, WorkDescMemory);
    glBufferData(GL_SHADER_STORAGE_BUFFER, MaxWorkTiles*2*4*2, nullptr, GL_DYNAMIC_DRAW);

    if (Framebuffer != 0)
        glDeleteTextures(1, &Framebuffer);
    glGenTextures(1, &Framebuffer);
    glBindTexture(GL_TEXTURE_2D, Framebuffer);
    // Match Classic when the compositor enlarges native-resolution 3D output.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, OutputWidth, OutputHeight);

    Parent.OutputTex3D = Framebuffer;
    if (WideMelon::Enabled())
    {
        glDeleteTextures(1, &NativeCenterTex);
        glGenTextures(1, &NativeCenterTex);
        glBindTexture(GL_TEXTURE_2D, NativeCenterTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 256 * ScaleFactor, 192 * ScaleFactor);
        Parent.OutputTex3D = NativeCenterTex;
        Parent.WideOutputTex3D = Framebuffer;
    }

    // eh those are pretty bad guesses
    // though real hw shouldn't be eable to render all 2048 polygons on every line either
    int maxYSpanIndices = 64*2048 * ScaleFactor;
    YSpanIndices.resize(maxYSpanIndices);

    glBindBuffer(GL_TEXTURE_BUFFER, YSpanIndicesTextureMemory);
    glBufferData(GL_TEXTURE_BUFFER, maxYSpanIndices*2*4, nullptr, GL_DYNAMIC_DRAW);

    glBindBuffer(GL_SHADER_STORAGE_BUFFER, XSpanSetupMemory);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(SpanSetupX)*maxYSpanIndices, nullptr, GL_DYNAMIC_DRAW);

    glBindTexture(GL_TEXTURE_BUFFER, YSpanIndicesTexture);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA16UI, YSpanIndicesTextureMemory);
}


void ComputeRenderer3D::SetupAttrs(SpanSetupY* span, Polygon* poly, int from, int to, const TextureSamplingBounds& texBounds,
                                   const std::array<s32, 2>& uvOffset)
{
    span->Z0 = poly->FinalZ[from];
    span->W0 = poly->FinalW[from];
    span->Z1 = poly->FinalZ[to];
    span->W1 = poly->FinalW[to];
    span->ColorR0 = poly->Vertices[from]->FinalColor[0];
    span->ColorG0 = poly->Vertices[from]->FinalColor[1];
    span->ColorB0 = poly->Vertices[from]->FinalColor[2];
    span->ColorR1 = poly->Vertices[to]->FinalColor[0];
    span->ColorG1 = poly->Vertices[to]->FinalColor[1];
    span->ColorB1 = poly->Vertices[to]->FinalColor[2];
    const bool remapTexCoords = TextureBoundsRemapCoordinates(texBounds);
    span->TexcoordU0 = remapTexCoords ? AdjustTextureCoord(poly->Vertices[from]->TexCoords[0], texBounds.X0, texBounds.X1) : (poly->Vertices[from]->TexCoords[0] + uvOffset[0]);
    span->TexcoordV0 = remapTexCoords ? AdjustTextureCoord(poly->Vertices[from]->TexCoords[1], texBounds.Y0, texBounds.Y1) : (poly->Vertices[from]->TexCoords[1] + uvOffset[1]);
    span->TexcoordU1 = remapTexCoords ? AdjustTextureCoord(poly->Vertices[to]->TexCoords[0], texBounds.X0, texBounds.X1) : (poly->Vertices[to]->TexCoords[0] + uvOffset[0]);
    span->TexcoordV1 = remapTexCoords ? AdjustTextureCoord(poly->Vertices[to]->TexCoords[1], texBounds.Y0, texBounds.Y1) : (poly->Vertices[to]->TexCoords[1] + uvOffset[1]);
}

void ComputeRenderer3D::SetupYSpanDummy(RenderPolygon* rp, SpanSetupY* span, Polygon* poly, int vertex, int side,
                                        s32 positions[10][2], const TextureSamplingBounds& texBounds,
                                        const std::array<s32, 2>& uvOffset)
{
    s32 x0 = positions[vertex][0];
    if (side)
    {
        span->DxInitial = -0x40000;
        x0--;
    }
    else
    {
        span->DxInitial = 0;
    }

    span->X0 = span->X1 = x0;
    span->XMin = x0;
    span->XMax = x0;
    span->Y0 = span->Y1 = positions[vertex][1];

    if (span->XMin < rp->XMin)
    {
        rp->XMin = span->XMin;
        rp->XMinY = span->Y0;
    }
    if (span->XMax > rp->XMax)
    {
        rp->XMax = span->XMax;
        rp->XMaxY = span->Y0;
    }

    span->Increment = 0;

    span->I0 = span->I1 = span->IRecip = 0;
    span->Linear = true;

    span->XCovIncr = 0;

    span->IsDummy = true;

    SetupAttrs(span, poly, vertex, vertex, texBounds, uvOffset);
}

void ComputeRenderer3D::SetupYSpan(RenderPolygon* rp, SpanSetupY* span, Polygon* poly, int from, int to, int side,
                                   s32 positions[10][2], const TextureSamplingBounds& texBounds,
                                   const std::array<s32, 2>& uvOffset)
{
    span->X0 = positions[from][0];
    span->X1 = positions[to][0];
    span->Y0 = positions[from][1];
    span->Y1 = positions[to][1];

    SetupAttrs(span, poly, from, to, texBounds, uvOffset);

    s32 minXY, maxXY;
    bool negative = false;
    if (span->X1 > span->X0)
    {
        span->XMin = span->X0;
        span->XMax = span->X1-1;

        minXY = span->Y0;
        maxXY = span->Y1;
    }
    else if (span->X1 < span->X0)
    {
        span->XMin = span->X1;
        span->XMax = span->X0-1;
        negative = true;

        minXY = span->Y1;
        maxXY = span->Y0;
    }
    else
    {
        span->XMin = span->X0;
        if (side) span->XMin--;
        span->XMax = span->XMin;

        // doesn't matter for completely vertical slope
        minXY = span->Y0;
        maxXY = span->Y0;
    }

    if (span->XMin < rp->XMin)
    {
        rp->XMin = span->XMin;
        rp->XMinY = minXY;
    }
    if (span->XMax > rp->XMax)
    {
        rp->XMax = span->XMax;
        rp->XMaxY = maxXY;
    }

    span->IsDummy = false;

    s32 xlen = span->XMax+1 - span->XMin;
    s32 ylen = span->Y1 - span->Y0;

    // slope increment has a 18-bit fractional part
    // note: for some reason, x/y isn't calculated directly,
    // instead, 1/y is calculated and then multiplied by x
    // TODO: this is still not perfect (see for example x=169 y=33)
    if (ylen == 0)
    {
        span->Increment = 0;
    }
    else if (ylen == xlen)
    {
        span->Increment = 0x40000;
    }
    else
    {
        s32 yrecip = (1<<18) / ylen;
        // Wide, high-resolution spans can exceed signed 14.18 storage.
        // The magnitude still fits u32; GLSL decodes it unsigned for wide spans.
        span->Increment = static_cast<s32>(static_cast<u32>(
            std::abs(static_cast<s64>(span->X1-span->X0) * yrecip)));
    }

    const u32 increment = static_cast<u32>(span->Increment);
    bool xMajor = (increment > 0x40000);

    if (side)
    {
        // right

        if (xMajor)
            span->DxInitial = negative ? (0x20000 + 0x40000) : static_cast<s32>(increment - 0x20000U);
        else if (span->Increment != 0)
            span->DxInitial = negative ? 0x40000 : 0;
        else
            span->DxInitial = -0x40000;
    }
    else
    {
        // left

        if (xMajor)
            span->DxInitial = negative ? static_cast<s32>(increment + 0x20000U) : 0x20000;
        else if (span->Increment != 0)
            span->DxInitial = negative ? 0x40000 : 0;
        else
            span->DxInitial = 0;
    }

    if (xMajor)
    {
        if (side)
        {
            span->I0 = span->X0 - 1;
            span->I1 = span->X1 - 1;
        }
        else
        {
            span->I0 = span->X0;
            span->I1 = span->X1;
        }

        // used for calculating AA coverage
        span->XCovIncr = (ylen << 10) / xlen;
    }
    else
    {
        span->I0 = span->Y0;
        span->I1 = span->Y1;
    }

    if (span->I0 != span->I1)
        span->IRecip = (1<<30) / (span->I1 - span->I0);
    else
        span->IRecip = 0;

    span->Linear = (span->W0 == span->W1) && !(span->W0 & 0x7E) && !(span->W1 & 0x7E);

    if ((span->W0 & 0x1) && !(span->W1 & 0x1))
    {
        span->W0n = (span->W0 - 1) >> 1;
        span->W0d = (span->W0 + 1) >> 1;
        span->W1d = span->W1 >> 1;
    }
    else
    {
        span->W0n = span->W0 >> 1;
        span->W0d = span->W0 >> 1;
        span->W1d = span->W1 >> 1;
    }
}

struct Variant
{
    GLuint Texture = 0, Sampler = 0;
    u16 Width = 0, Height = 0;
    u8 BlendMode = 0;
    u32 TextureScaleFactor = 1;
    bool BinaryAlphaTexture = false;
    bool ReconstructedTexture = false;

    bool operator==(const Variant& other)
    {
        return Texture == other.Texture && Sampler == other.Sampler && BlendMode == other.BlendMode &&
               BinaryAlphaTexture == other.BinaryAlphaTexture &&
               Width == other.Width && Height == other.Height &&
               TextureScaleFactor == other.TextureScaleFactor && ReconstructedTexture == other.ReconstructedTexture;
    }
};

/*
    Antialiasing
    W-Buffer
    With Texture
    0
    1, 3
    2
    without Texture
    2
    0, 1, 3

    => 20 Shader + 1x Shadow Mask
*/

void ComputeRenderer3D::RenderFrame()
{
    assert(!NeedsShaderCompile());
    LastRenderFrameSkipped = false;

    ComputeCaptureMap captures;
    for (u32 page=0; page<16; ++page)
    {
        const u32 banks = GPU.VRAMMap_Texture[page/4];
        for (u32 bank=0; bank<4; ++bank)
        {
            const u32 physical = bank*4 + page%4;
            if (!(banks & (1u<<bank)) || GPU.GetCaptureBlock_LCDC(physical<<15)<0) continue;
            captures.Blocks[page] |= 1u<<physical;
            const auto layout = GPU.GetCompletedCaptureLayout(bank,page%4);
            if (!layout || banks!=(1u<<bank) || !(Parent.CapturePagesReady & (1u<<physical))) continue;
            if (layout->Width()==128) captures.Packed |= 1u<<page;
            else
                captures.Full |= 1u<<page;
        }
    }
    u32 capturePages[16];
    for (u32 page=0; page<16; ++page) capturePages[page] = captures.Descriptor(page);
    const auto captureFor = [&](u32 param) {
        if (((param>>26)&7)!=7 || !(GPU3D.RenderDispCnt&1)) return ComputeCaptureRoute{};
        return captures.Resolve((param&65535)*8, TextureWidth(param), TextureHeight(param));
    };
    // Publish mixed, overlapping and unaligned inputs before deriving cache dirtiness.
    u32 publish = 0;
    bool usesCapture = false;
    for (u32 i=0; i<GPU3D.PresentationCount(); ++i)
    {
        const auto route = captureFor(GPU3D.PresentationPolygons()[i]->TexParam);
        usesCapture |= route.Blocks!=0;
        publish |= route.Publish;
    }
    for (u32 block=0; block<16; ++block)
        if (publish & (1u<<block)) GPU.SyncVRAMCaptureBlockForRead(block);

    u8 clrBitmapDirty;
    if (!Texcache.Update(clrBitmapDirty) && !usesCapture && GPU3D.RenderFrameIdentical && Parent.Output3DSerial != 0)
    {
        LastRenderFrameSkipped = true;
        return;
    }

    Texcache.BeginRenderFrame();
    const auto transitionPlan = BuildWideTransitionPlan(GPU3D.RenderPolygonRAM.data(), GPU3D.RenderNumPolygons,
        WideMelon::Enabled() && WideMelon::ExtendWindows, WideMelon::ExpandNarrowBorders);

    auto transitionScene = BuildWideTransitionMaskScene(GPU3D.PresentationPolygons(), GPU3D.PresentationCount(),
        WideMelon::Enabled() && WideMelon::ExtendWindows && (GPU3D.RenderDispCnt & 1),
        WideMelon::Width(), WideMelon::Height(), [&](const Polygon& p, std::vector<u32>& pixels) {
            pixels.resize(TextureWidth(p.TexParam)*TextureHeight(p.TexParam));
            const u32 format = (p.TexParam >> 26) & 7;
            const u32 palette = (p.TexPalette*16 >> (format == 2 ? 1 : 0)) & 0x1FFFF;
            TextureScaleDecodeSourceRGBA8(format, TextureWidth(p.TexParam), TextureHeight(p.TexParam),
                pixels.data(), (p.TexParam & 0xFFFF)*8, 0, palette, (p.TexParam & (1u<<29)) != 0,
                {GPU.VRAMFlat_Texture, GPU.VRAMFlat_TexPal});
            return true;
        });
    const auto& framePolygons = transitionScene.Polygons;
    const u32 framePolygonCount = framePolygons.size();

    // if we're using a clear bitmap, set that up
    ClearBitmapDirty |= clrBitmapDirty;
    if (GPU3D.RenderDispCnt & (1<<14))
    {
        if (ClearBitmapDirty & (1<<0))
        {
            u16* vram = (u16*)&GPU.VRAMFlat_Texture[0x40000];
            for (int i = 0; i < 256*256; i++)
            {
                u16 color = vram[i];
                u32 r = (color << 1) & 0x3E; if (r) r++;
                u32 g = (color >> 4) & 0x3E; if (g) g++;
                u32 b = (color >> 9) & 0x3E; if (b) b++;
                u32 a = (color & 0x8000) ? 31 : 0;

                ClearBitmap[0][i] = r | (g << 8) | (b << 16) | (a << 24);
            }

            glBindTexture(GL_TEXTURE_2D, ClearBitmapTex[0]);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 256, GL_RED_INTEGER, GL_UNSIGNED_INT, ClearBitmap[0]);
        }

        if (ClearBitmapDirty & (1<<1))
        {
            u16* vram = (u16*)&GPU.VRAMFlat_Texture[0x60000];
            for (int i = 0; i < 256*256; i++)
            {
                u16 val = vram[i];
                u32 depth = ((val & 0x7FFF) * 0x200) + 0x1FF;
                u32 fog = (val & 0x8000) << 9;

                ClearBitmap[1][i] = depth | fog;
            }

            glBindTexture(GL_TEXTURE_2D, ClearBitmapTex[1]);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 256, GL_RED_INTEGER, GL_UNSIGNED_INT, ClearBitmap[1]);
        }

        ClearBitmapDirty = 0;
    }

    int numYSpans = 0;
    int numSetupIndices = 0;
    const size_t oldSpanCapacity = YSpanIndices.size();

    /*
        Some games really like to spam small textures, often
        to store the data like PPU tiles. E.g. Shantae
        or some Mega Man game. Fortunately they are usually kind
        enough to not vary the texture size all too often (usually
        they just use 8x8 or 16x for everything).

        This is the reason we have this whole mess where textures of
        the same size are put into array textures. This allows
        to increase the batch size.
        Less variance between each Variant hah!
    */
    u32 numVariants = 0, prevVariant, prevTexLayer;
    Variant variants[MaxVariants];
    u32 capLastVariant = 0;

    bool enableTextureMaps = GPU3D.RenderDispCnt & (1<<0);
    const TextureReconstructionPlan emptyReconstruction;
    const TextureReconstructionPlan* reconstructionPlan = &emptyReconstruction;
    std::vector<GLuint> reconstructedTextures;
    std::vector<u32> reconstructedVariants;
    u32 movieVariant = ~0u;
    GLuint previousMovie = 0;
    if (TextureScaling.ReconstructCompatible3D && TextureScaling.Enabled && ScaleFactor > 1 && enableTextureMaps)
    {
        std::vector<Polygon*> inputs(framePolygons.begin(), framePolygons.begin() + framePolygonCount);
        reconstructionPlan = &Texcache.GetTextureReconstructionPlan(inputs,
            TextureScaling.ReconstructCompatible3DEdgeContext, TextureScaling.ReconstructCompatible3DFractionalAlpha);
        Texcache.BeginTextureReconstruction();
        for (const auto& group : reconstructionPlan->Groups)
        {
            auto* texture = Texcache.GetReconstructedTexture(group);
            reconstructedTextures.push_back(texture ? texture->Handle : 0);
            reconstructedVariants.push_back(0);
        }
    }
    const auto& reconstruction = *reconstructionPlan;
    std::vector<TextureFrameEdgeExtendCandidate> edgeExtendCandidates;
    TextureFrameEdgeExtendCandidateMap edgeExtendCandidateMap;
    if (TextureScaling.EdgeExtendUnusedMargins && TextureScaling.Enabled && ScaleFactor > 1)
    {
        edgeExtendCandidates.reserve(framePolygonCount);
        edgeExtendCandidateMap.reserve(framePolygonCount);
        AccumulateTextureFrameEdgeExtendCandidates(framePolygons.data(), framePolygonCount,
                                                   enableTextureMaps, edgeExtendCandidates, edgeExtendCandidateMap);
    }
    SpriteUnusedRepeatTextureMap unusedRepeatMap;
    if (TextureFilter.Filtered() && enableTextureMaps)
    {
        unusedRepeatMap.reserve(framePolygonCount);
        for (u32 i = 0; i < framePolygonCount; ++i)
            AccumulateSpriteUnusedRepeatPolygon(framePolygons[i], enableTextureMaps, unusedRepeatMap);
    }

    auto useNativeTexture = [&](const Polygon* poly)
    {
        return enableTextureMaps && TextureScaling.Enabled && ScaleFactor > 1 &&
            TextureFilter.Smart2DFiltering && IsStretchedTexture2DStrip(*poly);
    };
    auto buildSamplingBounds = [&](const Polygon* poly, bool nativeTexture, TextureSamplingBounds& bounds)
    {
        bounds = {};
        const u32 textype = (poly->TexParam >> 26) & 0x7;
        if (!enableTextureMaps || !textype || nativeTexture)
            return;

        const u32 texWidth = TextureWidth(poly->TexParam);
        const u32 texHeight = TextureHeight(poly->TexParam);
        if (TextureFilter.MipmapSubrectHandling && TextureFilter.Filtered() && TextureFilter.MipmapAlphaHandling)
            BuildSafeTextureSamplingBounds(poly, texWidth, texHeight, bounds);
        if (!bounds.Valid && TextureScaling.EdgeExtendUnusedMargins && TextureScaling.Enabled && ScaleFactor > 1)
        {
            const u32 strippedTexParam = poly->TexParam & ~0xC00F0000;
            FindTextureFrameEdgeExtendBounds(edgeExtendCandidates, edgeExtendCandidateMap, strippedTexParam,
                                             poly->TexPalette, bounds);
        }
    };

    auto shouldForceNearestTexture = [&](const Polygon* poly, bool nativeTexture, const TextureSamplingBounds& bounds)
    {
        const u32 textype = (poly->TexParam >> 26) & 0x7;
        if (!enableTextureMaps || !textype || TextureBoundsRemapCoordinates(bounds))
            return false;
        if (nativeTexture) return true;

        TextureSpriteUVInsetBounds spriteUVInsetBounds;
        const bool spriteTexture = BuildSpriteUVInsetBounds(poly, TextureWidth(poly->TexParam),
                                                            TextureHeight(poly->TexParam), spriteUVInsetBounds);
        return (TextureFilter.Smart2DFiltering && spriteTexture) ||
               (TextureFilter.TranslucentTextureFilteringGuard &&
                TextureFilter.Filtered() &&
                textype == 6 &&
                IsLargeTranslucentTextureDraw(poly));
    };

    int previousGroup = -1;
    const auto atlas = Parent.MovieTexturesEnabled && enableTextureMaps && CanScaleTextureRowBand(TextureScaling.Enabled, TextureScaling.Algorithm,
        ScaleFactor)
        ? Parent.MovieAtlas() : MovieTextureAtlas{};
    u32 previousTextureParam = 0;
    bool previousNativeTexture = false, previousForceNearestTexture = false;
    u8 previousUnusedRepeatClampMask = 0;
    TextureSamplingBounds previousSamplingBounds;
    for (int i = 0; i < framePolygonCount; i++)
    {
        Polygon* polygon = framePolygons[i];
        int groupIndex = reconstruction.Membership.empty() ? -1 : reconstruction.Membership[i];
        const auto movie = Parent.MovieTexturesEnabled && enableTextureMaps && !transitionScene.Masks.count(polygon)
            ? Parent.MoviePolygonTexture(*polygon) : GLRenderer::MovieTextureView{};
        const auto capture = captureFor(polygon->TexParam);
        RenderPolygons[i].CaptureParam = capture.Enhanced && !movie.texture ? polygon->TexParam : 0;
        if (capture.Blocks || movie.texture || transitionScene.Masks.count(polygon)) groupIndex = -1;
        if (groupIndex >= 0 && !reconstructedTextures[groupIndex]) groupIndex = -1;
        Polygon reconstructedPolygon;
        std::array<Vertex,4> reconstructedVertices;
        if (groupIndex >= 0)
        {
            RemapTextureReconstructionPolygon(*polygon, reconstruction.Groups[groupIndex], reconstructedPolygon, reconstructedVertices);
            polygon = &reconstructedPolygon;
        }
        TextureSamplingBounds samplingBounds;
        u32 polygonTextype = (polygon->TexParam >> 26) & 0x7;
        const bool nativeTexture = capture.Blocks || (groupIndex < 0 && useNativeTexture(polygon));
        const auto transitionMask = transitionScene.Masks.find(polygon);
        const bool marginMask = transitionMask != transitionScene.Masks.end() && transitionMask->second.Margin;
        if (!capture.Blocks && groupIndex < 0 && !marginMask && !movie.texture)
            buildSamplingBounds(polygon, nativeTexture, samplingBounds);
        const bool currentForceNearestTexture = groupIndex < 0 && shouldForceNearestTexture(polygon, nativeTexture, samplingBounds);

        u32 nverts = polygon->NumVertices;
        u32 vtop = polygon->VTop, vbot = polygon->VBottom;

        RenderPolygons[i].FirstXSpan = numSetupIndices;
        RenderPolygons[i].Attr = polygon->Attr;
        const auto mask = transitionScene.Masks.find(polygon);
        RenderPolygons[i].TransitionMaskMode = mask == transitionScene.Masks.end() ? 0 : (mask->second.Margin ? 2 : 1);
        for (unsigned c = 0; c < 4; ++c)
            RenderPolygons[i].TransitionMaskBounds[c] = mask == transitionScene.Masks.end() ? 0.0f : mask->second.Bounds[c]/16.0f;
        for (unsigned c = 0; c < 2; ++c)
            RenderPolygons[i].TransitionMaskUVScale[c] = mask == transitionScene.Masks.end() ? 1.0f : mask->second.UVScale[c];

        const u32 textureParam = atlas.key && !movie.texture && groupIndex < 0 && !nativeTexture &&
            !samplingBounds.Valid && transitionMask == transitionScene.Masks.end()
            ? atlas.ArtworkParam(*polygon, TextureFilter.Filtered() ? ScaleFactor : 0,
                RendererSettings::GetTextureFilterMipMinDimension(TextureFilter.MipDepth),
                MovieTextureAtlas::Gradients::CoveredSpans, !WideMelon::Enabled()) : polygon->TexParam;
        const u8 currentUnusedRepeatClampMask =
            groupIndex < 0 && !movie.texture && TextureFilter.Filtered() && enableTextureMaps && polygonTextype &&
            !currentForceNearestTexture && !nativeTexture && !TextureBoundsRemapCoordinates(samplingBounds) &&
            textureParam == polygon->TexParam && transitionMask == transitionScene.Masks.end()
            ? SpriteUnusedRepeatClampMask(polygon, TextureWidth(polygon->TexParam), TextureHeight(polygon->TexParam), unusedRepeatMap)
            : 0;
        bool foundVariant = false;
        if (i > 0 && textureParam == previousTextureParam && movie.texture == previousMovie)
        {
            // if the whole texture attribute matches
            // the texture layer will also match
            Polygon* prevPolygon = framePolygons[i - 1];
            foundVariant = prevPolygon->TexParam == polygon->TexParam
                && prevPolygon->TexPalette == polygon->TexPalette
                && (prevPolygon->Attr & 0x30) == (polygon->Attr & 0x30)
                && prevPolygon->IsShadowMask == polygon->IsShadowMask;
            if (foundVariant)
            {
                foundVariant =
                    previousGroup == groupIndex &&
                    nativeTexture == previousNativeTexture &&
                    samplingBounds == previousSamplingBounds &&
                    currentForceNearestTexture == previousForceNearestTexture &&
                    currentUnusedRepeatClampMask == previousUnusedRepeatClampMask;
            }
        }
        previousTextureParam = textureParam;
        previousMovie = movie.texture;
        previousGroup = groupIndex;
        previousNativeTexture = nativeTexture;
        previousSamplingBounds = samplingBounds;
        previousForceNearestTexture = currentForceNearestTexture;
        previousUnusedRepeatClampMask = currentUnusedRepeatClampMask;

        if (!foundVariant)
        {
            Variant variant;
            variant.BlendMode = polygon->IsShadowMask ? 4 : ((polygon->Attr >> 4) & 0x3);
            variant.Texture = 0;
            variant.Sampler = 0;
            variant.BinaryAlphaTexture = false;
            variant.Width = TextureWidth(polygon->TexParam);
            variant.Height = TextureHeight(polygon->TexParam);
            variant.TextureScaleFactor = 1;
            u32* textureLastVariant = nullptr;
            // we always need to look up the texture to get the layer of the array texture
            u32 textype = polygonTextype;
            bool forceNearestTexture = false;
            if (enableTextureMaps && textype)
            {
                if (movie.texture) {
                    variant.Texture = movie.texture;
                    variant.Width = movie.width; variant.Height = movie.height;
                    variant.TextureScaleFactor = Parent.ScaleFactor;
                    variant.BinaryAlphaTexture = true;
                    prevTexLayer = 0;
                    textureLastVariant = &movieVariant;
                }
                else if (groupIndex >= 0)
                {
                    variant.Texture = reconstructedTextures[groupIndex];
                    variant.Width = reconstruction.Groups[groupIndex].Width;
                    variant.Height = reconstruction.Groups[groupIndex].Height;
                    variant.TextureScaleFactor = ScaleFactor;
                    variant.ReconstructedTexture = true;
                    variant.BinaryAlphaTexture = !reconstruction.Groups[groupIndex].HasFractionalAlpha();
                    prevTexLayer = 0;
                    textureLastVariant = &reconstructedVariants[groupIndex];
                }
                else if (capture.Enhanced && !capture.NeedsNative)
                {
                    variant.Texture = GLuint(-1);
                    prevTexLayer = 0;
                    textureLastVariant = &capLastVariant;
                    forceNearestTexture = true;
                }
                else
                {
                    variant.Height = TextureHeight(textureParam);
                    Texcache.GetTexture(textureParam, polygon->TexPalette, variant.Texture, prevTexLayer, textureLastVariant,
                                        &variant.BinaryAlphaTexture, samplingBounds.Valid ? &samplingBounds : nullptr,
                                        nullptr, &variant.TextureScaleFactor, nativeTexture);
                    if (TextureBoundsRemapCoordinates(samplingBounds))
                    {
                        variant.Width = samplingBounds.X1 - samplingBounds.X0;
                        variant.Height = samplingBounds.Y1 - samplingBounds.Y0;
                    }
                    if (!TextureBoundsRemapCoordinates(samplingBounds))
                    {
                        forceNearestTexture = capture.Blocks || currentForceNearestTexture;
                    }
                }

                const u8 effectiveClamp = (!capture.Blocks && !forceNearestTexture) ? currentUnusedRepeatClampMask : 0;
                bool wrapS = (((polygon->TexParam >> 16) & 1) & ~(effectiveClamp & 1)) != 0;
                bool wrapT = (((polygon->TexParam >> 17) & 1) & ~((effectiveClamp >> 1) & 1)) != 0;
                bool mirrorS = (polygon->TexParam >> 18) & 1;
                bool mirrorT = (polygon->TexParam >> 19) & 1;
                const u32 samplerBase = forceNearestTexture ? 9 : 0;
                variant.Sampler = Samplers[samplerBase + (wrapS ? (mirrorS ? 2 : 1) : 0) + (wrapT ? (mirrorT ? 2 : 1) : 0) * 3];

                if (*textureLastVariant < numVariants && variants[*textureLastVariant] == variant)
                {
                    foundVariant = true;
                    prevVariant = *textureLastVariant;
                }
            }

            if (!foundVariant)
            {
                for (int j = numVariants - 1; j >= 0; j--)
                {
                    if (variants[j] == variant)
                    {
                        foundVariant = true;
                        prevVariant = j;
                        goto foundVariant;
                    }
                }

                prevVariant = numVariants;
                if(numVariants>=MaxVariants)
                {
                    Platform::Log(Platform::LogLevel::Error,"OpenGL Compute: material variant capacity exceeded\n");
                    return;
                }
                variants[numVariants] = variant;
                numVariants++;
                assert(numVariants <= MaxVariants);
            foundVariant:;

                if (textureLastVariant)
                    *textureLastVariant = prevVariant;
            }
        }
        RenderPolygons[i].Variant = prevVariant;
        // High-resolution raster samples benefit from the additional UV
        // interpolation precision whether or not the cached texture itself
        // was scaled. Keep native-resolution rendering on the DS-oriented
        // interpolation path for exact 1x behavior.
        RenderPolygons[i].HighPrecisionTexcoords =
            HighPrecisionTextureCoordinates && ScaleFactor > 1 ? 1u : 0u;
        RenderPolygons[i].TextureLayer = (float)prevTexLayer;
        RenderPolygons[i].TextureInsetU0 = 0.0f;
        RenderPolygons[i].TextureInsetV0 = 0.0f;
        RenderPolygons[i].TextureInsetU1 = 0.0f;
        RenderPolygons[i].TextureInsetV1 = 0.0f;
        if (groupIndex < 0 && TextureFilter.SpriteUVInset && enableTextureMaps && polygonTextype &&
            !TextureBoundsRemapCoordinates(samplingBounds) && !capture.Blocks)
        {
            TextureSpriteUVInsetBounds spriteUVInsetBounds;
            const u32 texWidth = TextureWidth(polygon->TexParam);
            const u32 texHeight = TextureHeight(polygon->TexParam);
            if (BuildSpriteUVInsetBounds(polygon, texWidth, texHeight, spriteUVInsetBounds))
            {
                const auto inset=TextureSpriteInsetNormalized(spriteUVInsetBounds,texWidth,texHeight);
                RenderPolygons[i].TextureInsetU0=inset[0];RenderPolygons[i].TextureInsetV0=inset[1];
                RenderPolygons[i].TextureInsetU1=inset[2];RenderPolygons[i].TextureInsetV1=inset[3];
            }
        }

        const std::array<s32, 2> uvOffset =
            TextureFilter.Filtered() && enableTextureMaps && polygonTextype && !currentForceNearestTexture &&
            !polygon->IsShadowMask && !TextureBoundsRemapCoordinates(samplingBounds) &&
            variants[prevVariant].Texture != static_cast<GLuint>(-1) &&
            variants[prevVariant].Texture != static_cast<GLuint>(-2)
            ? ConstantBoundaryTexcoordOffset(polygon) : std::array<s32, 2>{0, 0};

        s32 scaledPositions[10][2];
        s32 ytop = ScreenHeight, ybot = 0;
        for (int i = 0; i < polygon->NumVertices; i++)
        {
            const auto& vertex = *polygon->Vertices[i];
            const auto projected=ScaleComputeViewPosition(vertex,ScaleFactor,HiresCoordinates,WideMelon::Width(),WideMelon::Height());
            std::copy(projected.begin(),projected.end(),scaledPositions[i]);
            scaledPositions[i][0] = WideTransitionX(transitionPlan, polygon, polygon->Vertices[i],
                scaledPositions[i][0], OutputWidth);
            scaledPositions[i][1] = WideTransitionY(transitionPlan, polygon, polygon->Vertices[i],
                scaledPositions[i][1], OutputHeight);
            ytop = std::min(scaledPositions[i][1], ytop);
            ybot = std::max(scaledPositions[i][1], ybot);
        }
        RenderPolygons[i].YTop = ytop;
        RenderPolygons[i].YBot = ybot;
        RenderPolygons[i].XMin = ScreenWidth;
        RenderPolygons[i].XMax = 0;
        // Degenerate edge polygons may never update one of the X extrema.
        // Keep its Y value in this polygon rather than a reused record.
        RenderPolygons[i].XMinY = ytop;
        RenderPolygons[i].XMaxY = ytop;

        // Tall views can exceed the initial scanline estimate. Grow both CPU
        // and GPU span storage together, retaining the capacity across frames.
        const size_t requiredSpans = size_t(numSetupIndices) + std::max(1, ybot - ytop);
        if (requiredSpans > YSpanIndices.size())
            YSpanIndices.resize(std::max(requiredSpans, YSpanIndices.size() * 2));

        if (ybot == ytop)
        {
            vtop = 0; vbot = 0;

            RenderPolygons[i].YBot++;

            int j = 1;
            if (scaledPositions[j][0] < scaledPositions[vtop][0]) vtop = j;
            if (scaledPositions[j][0] > scaledPositions[vbot][0]) vbot = j;

            j = nverts - 1;
            if (scaledPositions[j][0] < scaledPositions[vtop][0]) vtop = j;
            if (scaledPositions[j][0] > scaledPositions[vbot][0]) vbot = j;

            assert(numYSpans < MaxYSpanSetups);
            u32 curSpanL = numYSpans;
            SetupYSpanDummy(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon, vtop, 0, scaledPositions, samplingBounds, uvOffset);
            assert(numYSpans < MaxYSpanSetups);
            u32 curSpanR = numYSpans;
            SetupYSpanDummy(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon, vbot, 1, scaledPositions, samplingBounds, uvOffset);

            YSpanIndices[numSetupIndices].PolyIdx = i;
            YSpanIndices[numSetupIndices].SpanIdxL = curSpanL;
            YSpanIndices[numSetupIndices].SpanIdxR = curSpanR;
            YSpanIndices[numSetupIndices].Y = ytop;
            numSetupIndices++;
        }
        else
        {
            // Native extrema may refer to different vertices after subpixel
            // scaling. Use raster-space extrema for both ends of the walk,
            // without changing the DS polygon bounds or sorting metadata.
            if (HiresCoordinates && ScaleFactor > 1)
                SelectComputePolygonExtrema(scaledPositions, nverts, vtop, vbot);

            u32 curVL = vtop, curVR = vtop;
            u32 nextVL, nextVR;
            if (polygon->FacingView)
            {
                nextVL = curVL + 1;
                if (nextVL >= nverts) nextVL = 0;
                nextVR = curVR - 1;
                if ((s32)nextVR < 0) nextVR = nverts - 1;
            }
            else
            {
                nextVL = curVL - 1;
                if ((s32)nextVL < 0) nextVL = nverts - 1;
                nextVR = curVR + 1;
                if (nextVR >= nverts) nextVR = 0;
            }

            u32 curSpanL = numYSpans;
            assert(numYSpans < MaxYSpanSetups);
            SetupYSpan(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon, curVL, nextVL, 0, scaledPositions, samplingBounds, uvOffset);
            u32 curSpanR = numYSpans;
            assert(numYSpans < MaxYSpanSetups);
            SetupYSpan(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon, curVR, nextVR, 1, scaledPositions, samplingBounds, uvOffset);

            for (u32 y = ytop; y < ybot; y++)
            {
                if (y >= scaledPositions[nextVL][1] && curVL != vbot)
                {
                    while (y >= scaledPositions[nextVL][1] && curVL != vbot)
                    {
                        curVL = nextVL;
                        if (polygon->FacingView)
                        {
                            nextVL = curVL + 1;
                            if (nextVL >= nverts)
                                nextVL = 0;
                        }
                        else
                        {
                            nextVL = curVL - 1;
                            if ((s32)nextVL < 0)
                                nextVL = nverts - 1;
                        }
                    }


                    assert(numYSpans < MaxYSpanSetups);
                    curSpanL = numYSpans;
                    SetupYSpan(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon, curVL, nextVL, 0, scaledPositions, samplingBounds, uvOffset);
                }
                if (y >= scaledPositions[nextVR][1] && curVR != vbot)
                {
                    while (y >= scaledPositions[nextVR][1] && curVR != vbot)
                    {
                        curVR = nextVR;
                        if (polygon->FacingView)
                        {
                            nextVR = curVR - 1;
                            if ((s32)nextVR < 0)
                                nextVR = nverts - 1;
                        }
                        else
                        {
                            nextVR = curVR + 1;
                            if (nextVR >= nverts)
                                nextVR = 0;
                        }
                    }

                    assert(numYSpans < MaxYSpanSetups);
                    curSpanR = numYSpans;
                    SetupYSpan(&RenderPolygons[i] ,&YSpanSetups[numYSpans++], polygon, curVR, nextVR, 1, scaledPositions, samplingBounds, uvOffset);
                }

                YSpanIndices[numSetupIndices].PolyIdx = i;
                YSpanIndices[numSetupIndices].SpanIdxL = curSpanL;
                YSpanIndices[numSetupIndices].SpanIdxR = curSpanR;
                YSpanIndices[numSetupIndices].Y = y;
                numSetupIndices++;
            }
        }

        //printf("polygon min max %d %d | %d %d\n", RenderPolygons[i].XMin, RenderPolygons[i].XMinY, RenderPolygons[i].XMax, RenderPolygons[i].XMaxY);
    }

    /*for (u32 i = 0; i < RenderNumPolygons; i++)
    {
        if (RenderPolygons[i].Variant >= numVariants)
        {
            printf("blarb2 %d %d %d\n", RenderPolygons[i].Variant, i, RenderNumPolygons);
        }
        //assert(RenderPolygons[i].Variant < numVariants);
    }*/

    Texcache.FlushPendingMipmaps();

    if (numYSpans > 0)
    {
        if (YSpanIndices.size() != oldSpanCapacity)
        {
            glBindBuffer(GL_TEXTURE_BUFFER, YSpanIndicesTextureMemory);
            glBufferData(GL_TEXTURE_BUFFER, YSpanIndices.size() * 8, nullptr, GL_DYNAMIC_DRAW);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, XSpanSetupMemory);
            glBufferData(GL_SHADER_STORAGE_BUFFER, YSpanIndices.size() * sizeof(SpanSetupX), nullptr, GL_DYNAMIC_DRAW);
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, YSpanSetupMemory);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(SpanSetupY)*numYSpans, YSpanSetups);

        glBindBuffer(GL_TEXTURE_BUFFER, YSpanIndicesTextureMemory);
        glBufferSubData(GL_TEXTURE_BUFFER, 0, numSetupIndices*4*2, YSpanIndices.data());

        glBindBuffer(GL_SHADER_STORAGE_BUFFER, RenderPolygonMemory);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, framePolygonCount*sizeof(RenderPolygon), RenderPolygons);
        if (SSAO)
        {
            SSAODepthPlane planes[sizeof(RenderPolygons) / sizeof(RenderPolygon)];
            for (u32 i = 0; i < framePolygonCount; ++i)
                planes[i] = FitSSAODepthPlane(*framePolygons[i], ScaleFactor, HiresCoordinates,
                                              WideMelon::Width(), WideMelon::Height());
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(RenderPolygons), framePolygonCount * sizeof(SSAODepthPlane), planes);
        }
        // we haven't accessed image data yet, so we don't need to invalidate anything
    }

    //printf("found via %d %d %d of %d\n", foundviatexcache, foundviaprev, numslow, RenderNumPolygons);

    // bind everything
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, RenderPolygonMemory);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, XSpanSetupMemory);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, YSpanSetupMemory);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, FinalTileMemory);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, BinResultMemory);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, WorkDescMemory);

    MetaUniform meta;
    meta.DispCnt = GPU3D.RenderDispCnt;
    meta.NumPolygons = framePolygonCount;
    meta.NumVariants = numVariants;
    meta.AlphaRef = GPU3D.RenderAlphaRef;
    {
        u32 r = (GPU3D.RenderClearAttr1 << 1) & 0x3E; if (r) r++;
        u32 g = (GPU3D.RenderClearAttr1 >> 4) & 0x3E; if (g) g++;
        u32 b = (GPU3D.RenderClearAttr1 >> 9) & 0x3E; if (b) b++;
        u32 a = (GPU3D.RenderClearAttr1 >> 16) & 0x1F;
        meta.ClearColor = r | (g << 8) | (b << 16) | (a << 24);
        meta.ClearDepth = ((GPU3D.RenderClearAttr2 & 0x7FFF) * 0x200) + 0x1FF;
        meta.ClearAttr = GPU3D.RenderClearAttr1 & 0x3F008000;

        u8 xoff = (GPU3D.RenderClearAttr2 >> 16) & 0xFF;
        u8 yoff = (GPU3D.RenderClearAttr2 >> 24) & 0xFF;
        meta.ClearBitmapOffset[0] = (float)xoff / 256.0;
        meta.ClearBitmapOffset[1] = (float)yoff / 256.0;
    }
    for (u32 i = 0; i < 32; i++)
    {
        u32 color = GPU3D.RenderToonTable[i];
        u32 r = (color << 1) & 0x3E;
        u32 g = (color >> 4) & 0x3E;
        u32 b = (color >> 9) & 0x3E;
        if (r) r++;
        if (g) g++;
        if (b) b++;

        meta.ToonTable[i*4+0] = r | (g << 8) | (b << 16);
    }
    for (u32 i = 0; i < 34; i++)
    {
        meta.ToonTable[i*4+1] = GPU3D.RenderFogDensityTable[i];
    }
    for (u32 i = 0; i < 8; i++)
    {
        u32 color = GPU3D.RenderEdgeTable[i];
        u32 r = (color << 1) & 0x3E;
        u32 g = (color >> 4) & 0x3E;
        u32 b = (color >> 9) & 0x3E;
        if (r) r++;
        if (g) g++;
        if (b) b++;

        meta.ToonTable[i*4+2] = r | (g << 8) | (b << 16);
    }
    meta.FogOffset = GPU3D.RenderFogOffset;
    meta.FogShift = GPU3D.RenderFogShift;
    {
        u32 fogR = (GPU3D.RenderFogColor << 1) & 0x3E; if (fogR) fogR++;
        u32 fogG = (GPU3D.RenderFogColor >> 4) & 0x3E; if (fogG) fogG++;
        u32 fogB = (GPU3D.RenderFogColor >> 9) & 0x3E; if (fogB) fogB++;
        u32 fogA = (GPU3D.RenderFogColor >> 16) & 0x1F;
        meta.FogColor = fogR | (fogG << 8) | (fogB << 16) | (fogA << 24);
    }

    glBindBuffer(GL_UNIFORM_BUFFER, MetaUniformMemory);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(MetaUniform), &meta);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, MetaUniformMemory);

    glUseProgram(ShaderClearCoarseBinMask);
    glDispatchCompute((TilesPerLine*TileLines + ClearCoarseBinMaskLocalSize - 1)/ClearCoarseBinMaskLocalSize, 1, 1);

    bool wbuffer = false;
    if (numYSpans > 0)
    {
        wbuffer = framePolygons[0]->WBuffer;

        glUseProgram(ShaderClearIndirectWorkCount);
        glDispatchCompute((numVariants+31)/32, 1, 1);

        // calculate x-spans
        glBindImageTexture(0, YSpanIndicesTexture, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16UI);
        glUseProgram(ShaderInterpXSpans[wbuffer]);
        glUniform1ui(SetupCountULoc[wbuffer], numSetupIndices);
        const int spanGroups = (numSetupIndices + 31) / 32;
        // 65535 groups per dimension are guaranteed by OpenGL 4.3. Tall,
        // heavily overlapping views can need more than one row of groups.
        glDispatchCompute(std::min(spanGroups, 65535), (spanGroups + 65534) / 65535, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);

        // bin polygons
        glUseProgram(ShaderBinCombined);
        glDispatchCompute(((framePolygonCount + 31) / 32), ScreenWidth/CoarseTileW, ScreenHeight/CoarseTileH);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);

        // calculate list offsets
        glUseProgram(ShaderCalculateWorkListOffset);
        glDispatchCompute((numVariants + 31) / 32, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);

        // sort shader work
        glUseProgram(ShaderSortWork);
        glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, BinResultMemory);
        glDispatchComputeIndirect(offsetof(RasterBinResultHeader, SortWorkWorkCount));
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);

        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput128Tex);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput256Tex);
        glBindSampler(1, Samplers[9]);
        glBindSampler(2, Samplers[9]);

        glActiveTexture(GL_TEXTURE0);

        for (int i = 0; i < tilememoryLayer_Num; i++)
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2+i, TileMemory[i]);

        // rasterise
        {
            bool highLightMode = GPU3D.RenderDispCnt & (1<<1);

            GLuint shadersNoTexture[] =
            {
                ShaderRasteriseNoTexture[wbuffer],
                ShaderRasteriseNoTexture[wbuffer],
                highLightMode
                    ? ShaderRasteriseNoTextureHighlight[wbuffer]
                    : ShaderRasteriseNoTextureToon[wbuffer],
                ShaderRasteriseNoTexture[wbuffer],
                ShaderRasteriseShadowMask[wbuffer]
            };
            GLuint shadersUseTexture[] =
            {
                ShaderRasteriseUseTextureModulate[wbuffer],
                ShaderRasteriseUseTextureDecal[wbuffer],
                highLightMode
                    ? ShaderRasteriseUseTextureHighlight[wbuffer]
                    : ShaderRasteriseUseTextureToon[wbuffer],
                ShaderRasteriseUseTextureDecal[wbuffer],
                ShaderRasteriseShadowMask[wbuffer]
            };

            GLuint prevShader = 0;
            GLuint prevTexture = 0, boundSampler = 0;
            for (int i = 0; i < numVariants; i++)
            {
                GLuint shader = 0;
                if (variants[i].Texture == 0)
                {
                    shader = shadersNoTexture[variants[i].BlendMode];
                }
                else
                {
                    shader = shadersUseTexture[variants[i].BlendMode];

                    const GLuint texture = variants[i].Texture;
                    if (texture != GLuint(-1) && texture != prevTexture)
                    {
                        glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
                        prevTexture = texture;
                    }
                    if (variants[i].Sampler != boundSampler)
                    {
                        glBindSampler(0, variants[i].Sampler);
                        boundSampler = variants[i].Sampler;
                    }
                }
                assert(shader != 0);
                if (shader != prevShader)
                {
                    glUseProgram(shader);
                    if (usesCapture && variants[i].Texture && variants[i].BlendMode != 4)
                        glUniform4uiv(UniformIdxCapturePages, 4, capturePages);
                    prevShader = shader;
                }

                glUniform1ui(UniformIdxCurVariant, i);
                glUniform2f(UniformIdxTextureSize, 1.f / variants[i].Width, 1.f / variants[i].Height);
                // Only assembled nearest-sampled sources use integer texel
                // addresses. Native textures, captures and filtering retain
                // their existing coordinate and sampler behavior.
                if (!TextureFilter.Filtered() && variants[i].Texture != 0 && variants[i].BlendMode != 4)
                    glUniform1i(UniformIdxReconstructionTexelScale,
                        variants[i].ReconstructedTexture ? variants[i].TextureScaleFactor : 0);
                glUniform1i(UniformIdxBinaryAlphaTexture,
                            (TextureFilter.BinaryAlphaHandling && variants[i].BinaryAlphaTexture) ? 1 : 0);
                glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, BinResultMemory);
                glDispatchComputeIndirect(offsetof(RasterBinResultHeader, VariantWorkCount) + i*4*4);
            }
        }
    }
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

    glBindSampler(0, 0);
    glBindSampler(1, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, ClearBitmapTex[0]);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, ClearBitmapTex[1]);

    // compose final image
    glUseProgram(ShaderDepthBlend[wbuffer]);
    glDispatchCompute(ScreenWidth/TileSize, ScreenHeight/TileSize, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

    glBindImageTexture(0, Framebuffer, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    if (WideMelon::Enabled())
        glBindImageTexture(1, NativeCenterTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    u32 finalPassShader = 0;
    if (MSAA || (GPU3D.RenderDispCnt & (1<<4)))
        finalPassShader |= 0x4;
    if (GPU3D.RenderDispCnt & (1<<7))
        finalPassShader |= 0x2;
    if (GPU3D.RenderDispCnt & (1<<5))
        finalPassShader |= 0x1;
    
    glUseProgram(ShaderFinalPass[finalPassShader]);
    if (SSAO)
    {
        if (WideMelon::Enabled())
            glBindImageTexture(2, Parent.ShadedWideTex3D, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
        glBindImageTexture(WideMelon::Enabled() ? 3 : 1, Parent.ShadedTex3D, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
        glUniform1ui(0, wbuffer);
        glUniform1f(1, Parent.SSAOStrength);
    }
    glDispatchCompute(ScreenWidth/32, ScreenHeight, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    Parent.Shaded3DReady = SSAO;

    glBindSampler(0, 0);
    glBindSampler(1, 0);
    glBindSampler(2, 0);

    /*u64 starttime = armGetSystemTick();
    EmuQueue.waitIdle();
    printf("total time %f\n", armTicksToNs(armGetSystemTick()-starttime)*0.000001f);*/

    /*for (u32 i = 0; i < RenderNumPolygons; i++)
    {
        if (RenderPolygons[i].Variant >= numVariants)
        {
            printf("blarb %d %d %d\n", RenderPolygons[i].Variant, i, RenderNumPolygons);
        }
        //assert(RenderPolygons[i].Variant < numVariants);
    }*/

    /*for (int i = 0; i < binresult->SortWorkWorkCount[0]*32; i++)
    {
        printf("sorted %x %x\n", binresult->SortedWork[i*2+0], binresult->SortedWork[i*2+1]);
    }*/
/*    if (polygonvisible != -1)
    {
        SpanSetupX* xspans = Gfx::DataHeap->CpuAddr<SpanSetupX>(XSpanSetupMemory);
        printf("span result\n");
        Polygon* poly = RenderPolygonRAM[polygonvisible];
        u32 xspanoffset = RenderPolygons[polygonvisible].FirstXSpan;
        for (u32 i = 0; i < (poly->YBottom - poly->YTop); i++)
        {
            printf("%d: %d - %d | %d %d | %d %d\n", i + poly->YTop, xspans[xspanoffset + i].X0, xspans[xspanoffset + i].X1, xspans[xspanoffset + i].__pad0, xspans[xspanoffset + i].__pad1, RenderPolygons[polygonvisible].YTop, RenderPolygons[polygonvisible].YBot);
        }
    }*/
/*
    printf("xspans: %d\n", numSetupIndices);
    SpanSetupX* xspans = Gfx::DataHeap->CpuAddr<SpanSetupX>(XSpanSetupMemory[curSlice]);
    for (int i = 0; i < numSetupIndices; i++)
    {
        printf("poly %d %d %d | line %d | %d to %d\n", YSpanIndices[i].PolyIdx, YSpanIndices[i].SpanIdxL, YSpanIndices[i].SpanIdxR, YSpanIndices[i].Y, xspans[i].X0, xspans[i].X1);
    }
    printf("bin result\n");
    BinResult* binresult = Gfx::DataHeap->CpuAddr<BinResult>(BinResultMemory);
    for (u32 y = 0; y < 192/8; y++)
    {
        for (u32 x = 0; x < 256/8; x++)
        {
            printf("%08x ", binresult->BinnedMaskCoarse[(x + y * (256/8)) * 2]);
        }
        printf("\n");
    }*/

    Texcache.FinishDebugFrameTextureCapture();
}

bool ComputeRenderer3D::GetTextureScalingDebugStats(TextureScalingDebugStats& stats, std::string* status)
{
    Texcache.GetDebugStats(stats, true, false);
    if (status)
        *status = "OpenGL (Compute shader) 3D texture cache diagnostics.";
    return true;
}

bool ComputeRenderer3D::ResetTextureScalingDebugStats(std::string* status)
{
    Texcache.ResetDebugStats();
    if (status)
        *status = "Reset OpenGL (Compute shader) 3D texture cache diagnostics.";
    return true;
}

bool ComputeRenderer3D::GetTextureScalingDebugLastMiss(TextureScalingDebugLastMiss& miss, std::string* status)
{
    Texcache.GetDebugLastMiss(miss);
    if (status)
        *status = miss.Valid ?
            "Last OpenGL (Compute shader) 3D texture cache miss." :
            "No OpenGL (Compute shader) 3D texture cache miss has been captured yet.";
    return true;
}

bool ComputeRenderer3D::SetTextureScalingDebugCaptureEnabled(bool enabled, std::string* status)
{
    Texcache.SetDebugLastMissImageCaptureEnabled(enabled);
    if (status)
        *status = enabled ?
            "OpenGL (Compute shader) 3D texture miss capture armed." :
            "OpenGL (Compute shader) 3D texture miss capture disabled.";
    return true;
}

bool ComputeRenderer3D::GetTextureScalingDebugFrameTextures(TextureScalingDebugFrameTextures& frame, std::string* status)
{
    Texcache.GetDebugFrameTextures(frame);
    if (status)
    {
        if (frame.Valid)
            *status = "Captured OpenGL (Compute shader) frame texture list.";
        else if (frame.CapturePending || frame.CaptureActive)
            *status = "OpenGL (Compute shader) frame texture capture is waiting for the next rendered frame.";
        else
            *status = "No OpenGL (Compute shader) frame texture capture has been captured yet.";
    }
    return true;
}

bool ComputeRenderer3D::SetTextureScalingDebugFrameCaptureEnabled(bool enabled, std::string* status)
{
    Texcache.SetDebugFrameTextureCaptureEnabled(enabled);
    if (status)
        *status = enabled ?
            "OpenGL (Compute shader) frame texture capture armed." :
            "OpenGL (Compute shader) frame texture capture disabled.";
    return true;
}

void ComputeRenderer3D::RestartFrame()
{
}

u32* ComputeRenderer3D::GetLine(int line)
{
    return nullptr;
}

}
