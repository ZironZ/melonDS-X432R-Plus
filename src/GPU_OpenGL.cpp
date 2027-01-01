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

#include <string.h>
#include <stdio.h>
#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>
#include "NDS.h"
#include "VRAMDisplayRow.h"
#include "GPU_OpenGL.h"
#include "CapturePresentation.h"
#include "GLMoviePresentation.h"
#include "MovieCoverage.h"
#include "LCDRouteShadow.h"
#include "WideMelon.h"
#include "WideCaptureLayout.h"
#include "WideCapturePolicy.h"
#include "WideWindowPolicy.h"
#include "WideDisplayPolicy.h"
#include "OpenGL_shaders/WideVertical.h"
#include "OpenGL_shaders/WideRectangular.h"
#include "OpenGL_shaders/WideCapture.h"

namespace melonDS
{
using Platform::Log;
using Platform::LogLevel;

namespace
{
constexpr u32 MainVRAMDisplayCaptureBlockBytes = 64 * 512;
constexpr u32 MainVRAMDisplayCaptureVisibleBytes = 192 * 512;
constexpr u32 MainVRAMDisplayCaptureRowBytes = 512;

u64 ElapsedUS(std::chrono::steady_clock::time_point start)
{
    return static_cast<u64>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count());
}

bool IsFullWholeSceneSourcePath(WholeSceneRenderPath path)
{
    return path == WholeSceneRenderPath::HighResCompositor ||
           path == WholeSceneRenderPath::OverlayOperatorUpscale ||
           path == WholeSceneRenderPath::ConservativeHybridUpscale;
}

}

#include "OpenGL_shaders/FinalPassVS.h"
#include "OpenGL_shaders/FinalPassFS.h"
#include "OpenGL_shaders/WidePresentation.h"
#include "OpenGL_shaders/CaptureVS.h"
#include "OpenGL_shaders/CaptureFS.h"
#include "OpenGL_shaders/CaptureDownscaleVS.h"
#include "OpenGL_shaders/CaptureDownscaleFS.h"
#include "OpenGL_shaders/CaptureGuestEditsFS.h"


GLRenderer::GLRenderer(melonDS::NDS& nds, bool compute, bool enhancedCompositor, bool cnnHalf, bool cuNNyVectors)
    : Renderer(nds.GPU), InitialEnhancedCompositor(enhancedCompositor), ReconstructionPrograms(cnnHalf, cuNNyVectors)
{
    AuxInputBuffer[0] = new u16[256 * 256];
    AuxInputBuffer[1] = new u16[256 * 192];

    Rend2D_A = std::make_unique<GLRenderer2D>(GPU.GPU2D_A, *this);
    Rend2D_B = std::make_unique<GLRenderer2D>(GPU.GPU2D_B, *this);

    // TODO, eventually: figure out a nicer way to support different 3D renderers?
    IsCompute = compute;
    if (IsCompute)
        Rend3D = std::make_unique<ComputeRenderer3D>(GPU.GPU3D, *this);
    else
        Rend3D = std::make_unique<GLRenderer3D>(GPU.GPU3D, *this);

    ScaleFactor = 0;
    PhysicalFinalUpscale = false;
    memset(PhysicalFinalNativeRowValid, 0, sizeof(PhysicalFinalNativeRowValid));
    PhysicalFinalNativeValidRows = 0;
    PhysicalFinalPostprocessApplied = false;
    PhysicalFinalPostprocessRejectReason = 0;
    memset(PhysicalFinalNativeInputValid, 0, sizeof(PhysicalFinalNativeInputValid));
    memset(PhysicalFinalNativeInputPath, 0, sizeof(PhysicalFinalNativeInputPath));
    FinalCaptureSourceDebug = {};
    RouteGuard = {};
    MainVRAMDisplayReplacementActiveThisFrame = false;
    MainVRAMDisplayResumeGuardBypassFrames = 0;
    Output3DSerial = 0;
    Output3DSceneHash = 0;
    memset(MainVRAMDisplayExactProductEvent, 0, sizeof(MainVRAMDisplayExactProductEvent));
    VRAMDisplayWriteDebug = {};
    WholeSceneDebugViewsActive.store(false, std::memory_order_relaxed);
    WholeSceneTimingFrameValid = false;
    WholeSceneTimingFrame = 0;
    PhysicalPresentationLedger = {};
    PhysicalPresentationSequence = 0;
    PhysicalPresentationFrame = 0;
}

#define glTexParams(target, wrap) \
    glTexParameteri(target, GL_TEXTURE_WRAP_S, wrap); \
    glTexParameteri(target, GL_TEXTURE_WRAP_T, wrap); \
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST); \
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

GLint GLRenderer::MaxTextureSize()
{
    if (CachedMaxTextureSize <= 0)
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &CachedMaxTextureSize);
    return CachedMaxTextureSize;
}

bool GLRenderer::Init()
{
    assert(glEnable != nullptr);

    GLint uniloc;

    // compile shaders

    if (!OpenGL::CompileVertexFragmentProgram(FPShader,
                                              kFinalPassVS, kFinalPassFS,
                                              "2DFinalPassShader",
                                              {{"vPosition", 0}},
                                              {{"oTopColor", 0}, {"oBottomColor", 1}}))
        return false;

    if (!OpenGL::CompileVertexFragmentProgram(CaptureShader,
                                              kCaptureVS, kCaptureFS,
                                              "2DCaptureShader",
                                              {{"vPosition", 0}, {"vTexcoord", 1}},
                                              {{"oColor", 0}}))
        return false;

    if (!OpenGL::CompileVertexFragmentProgram(CapDownShader,
                                              kCaptureDownscaleVS, kCaptureDownscaleFS,
                                              "2DCaptureDownscaleShader",
                                              {{"vPosition", 0}},
                                              {{"oColor", 0}}))
        return false;

    CaptureQuantizeRGB555ULoc = glGetUniformLocation(CaptureShader, "uQuantizeRGB555");
    if (!OpenGL::CompileVertexFragmentProgram(CaptureEditShader, kCaptureDownscaleVS, kCaptureGuestEditsFS,
            "CaptureGuestEdits", {{"vPosition", 0}}, {{"oColor", 0}}))
        return false;
    glUseProgram(CaptureEditShader);
    glUniform1i(glGetUniformLocation(CaptureEditShader, "Guest"), 0);
    glUniform1i(glGetUniformLocation(CaptureEditShader, "EditMask"), 1);

    // vertex buffers
    if (WideMelon::Enabled())
    {
        if (!OpenGL::CompileVertexFragmentProgram(WideShader, kFinalPassVS, kWidePresentationFS,
                "WidePresentation", {{"vPosition", 0}}, {{"oTopColor", 0}, {"oBottomColor", 1}}))
            return false;
        glUniformBlockBinding(WideShader, glGetUniformBlockIndex(WideShader, "ubFinalPassConfig"), 30);
        glUniformBlockBinding(WideShader, glGetUniformBlockIndex(WideShader, "ubWideWindows"), 29);
        glUniformBlockBinding(WideShader, glGetUniformBlockIndex(WideShader, "ubWidePatterns"), 28);
        if (WideMelon::Rectangular())
        {
            if (!OpenGL::CompileVertexFragmentProgram(WideRectangularShader, kFinalPassVS, kWideRectangularFS,
                "WideRectangular", {{"vPosition", 0}}, {{"oTopColor", 0}, {"oBottomColor", 1}})) return false;
            glUniformBlockBinding(WideRectangularShader, glGetUniformBlockIndex(WideRectangularShader, "ubFinalPassConfig"), 30);
            glUniformBlockBinding(WideRectangularShader, glGetUniformBlockIndex(WideRectangularShader, "ubWideWindows"), 29);
            glUniformBlockBinding(WideRectangularShader, glGetUniformBlockIndex(WideRectangularShader, "ubWidePatterns"), 28);
        }
        else if (WideMelon::Vertical())
        {
            if (!OpenGL::CompileVertexFragmentProgram(WideVerticalShader, kFinalPassVS, kWideVerticalFS,
                "WideVertical", {{"vPosition", 0}}, {{"oTopColor", 0}, {"oBottomColor", 1}})) return false;
            glUniformBlockBinding(WideVerticalShader, glGetUniformBlockIndex(WideVerticalShader, "ubFinalPassConfig"), 30);
            glUniformBlockBinding(WideVerticalShader, glGetUniformBlockIndex(WideVerticalShader, "ubWideWindows"), 29);
        }
        else
        {
            if (!OpenGL::CompileVertexFragmentProgram(WideCaptureShader, kFinalPassVS, kWideCaptureFS,
                "WideCapture", {{"vPosition", 0}}, {{"oColor", 0}})) return false;
            glUniformBlockBinding(WideCaptureShader, glGetUniformBlockIndex(WideCaptureShader, "ubWideWindows"), 29);
        }
        glGenBuffers(1, &WidePatternUBO);
        glBindBuffer(GL_UNIFORM_BUFFER, WidePatternUBO);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(WidePatternRows), nullptr, GL_STREAM_DRAW);
        glBindBufferBase(GL_UNIFORM_BUFFER, 28, WidePatternUBO);
        glGenBuffers(1, &WideWindowUBO);
        glBindBuffer(GL_UNIFORM_BUFFER, WideWindowUBO);
        static_assert(sizeof(WideWindowRow) == 32);
        glBufferData(GL_UNIFORM_BUFFER, (WideMelon::Rectangular() ? 448 : 256) * sizeof(WideWindowRow), nullptr, GL_STREAM_DRAW);
        glGenTextures(2, WideOutputTex);
        glGenFramebuffers(2, WideOutputFB);
    }

    const float rectvertices[2*2*3] = {
            0, 1,   1, 0,   1, 1,
            0, 1,   0, 0,   1, 0
    };

    glGenBuffers(1, &RectVtxBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, RectVtxBuffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(rectvertices), rectvertices, GL_STATIC_DRAW);

    glGenVertexArrays(1, &RectVtxArray);
    glBindVertexArray(RectVtxArray);
    glEnableVertexAttribArray(0); // position
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);

    float vertices[12][2];
#define SETVERTEX(i, x, y) \
    vertices[i][0] = x; \
    vertices[i][1] = y;

    SETVERTEX(0, -1, 1);
    SETVERTEX(1, 1, -1);
    SETVERTEX(2, 1, 1);
    SETVERTEX(3, -1, 1);
    SETVERTEX(4, -1, -1);
    SETVERTEX(5, 1, -1);

#undef SETVERTEX

    // final pass vertex data: 2x position, 2x texcoord
    glGenBuffers(1, &FPVertexBufferID);
    glBindBuffer(GL_ARRAY_BUFFER, FPVertexBufferID);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), &vertices[0], GL_STATIC_DRAW);

    glGenVertexArrays(1, &FPVertexArrayID);
    glBindVertexArray(FPVertexArrayID);
    glEnableVertexAttribArray(0); // position
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);

    glGenFramebuffers(2, &FPOutputFB[0]);
    glGenFramebuffers(2, &NativeFPOutputFB[0]);
    glGenFramebuffers(2, &NativeFPOutputLayerReadFB[0]);
    glGenFramebuffers(2, &PhysicalFinalNativeFB[0]);
    glGenFramebuffers(2, &PhysicalFinalScaledFB[0]);
    glGenFramebuffers(2, &PhysicalFinalOutputLayerFB[0]);
    RollingFinalCapture.Init();

    // capture vertex data: 2x position, 2x texcoord
    glGenBuffers(1, &CaptureVtxBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, CaptureVtxBuffer);
    glBufferData(GL_ARRAY_BUFFER, 2 * 6 * 4 * sizeof(u16), nullptr, GL_STREAM_DRAW);

    glGenVertexArrays(1, &CaptureVtxArray);
    glBindVertexArray(CaptureVtxArray);
    glEnableVertexAttribArray(0); // position
    glVertexAttribIPointer(0, 2, GL_SHORT, 4 * sizeof(u16), (void*)0);
    glEnableVertexAttribArray(1); // texcoord
    glVertexAttribIPointer(1, 2, GL_SHORT, 4 * sizeof(u16), (void*)(2 * sizeof(u16)));

    // textures / framebuffers

    glGenTextures(1, &AuxInputTex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, AuxInputTex);
    glTexParams(GL_TEXTURE_2D_ARRAY, GL_REPEAT);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGB5_A1, 256, 256, 2, 0, GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, nullptr);

    glGenTextures(1, &CaptureVRAMTex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, CaptureVRAMTex);
    glTexParams(GL_TEXTURE_2D_ARRAY, GL_REPEAT);
    glGenFramebuffers(1, &CaptureVRAMFB);

    glGenTextures(2, FPOutputTex);
    for (int i = 0; i < 2; i++)
    {
        glBindTexture(GL_TEXTURE_2D_ARRAY, FPOutputTex[i]);
        glTexParams(GL_TEXTURE_2D_ARRAY, GL_CLAMP_TO_EDGE);
    }

    glGenTextures(2, NativeFPOutputTex);
    for (int i = 0; i < 2; i++)
    {
        glBindTexture(GL_TEXTURE_2D_ARRAY, NativeFPOutputTex[i]);
        glTexParams(GL_TEXTURE_2D_ARRAY, GL_CLAMP_TO_EDGE);
    }

    glGenTextures(2, PhysicalFinalNativeTex);
    glGenTextures(2, PhysicalFinalScaledTex);
    for (int i = 0; i < 2; i++)
    {
        glBindTexture(GL_TEXTURE_2D, PhysicalFinalNativeTex[i]);
        glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);

        glBindTexture(GL_TEXTURE_2D, PhysicalFinalScaledTex[i]);
        glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);
    }

    glGenTextures(1, &CaptureOutput256Tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, CaptureOutput256Tex);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);
    glTexParams(GL_TEXTURE_2D_ARRAY, GL_REPEAT);
    glGenFramebuffers(4, CaptureOutput256FB);

    glGenTextures(1, &CaptureOutput128Tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, CaptureOutput128Tex);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);
    glTexParams(GL_TEXTURE_2D_ARRAY, GL_REPEAT);
    glGenFramebuffers(16, CaptureOutput128FB);

    glGenTextures(1, &CaptureSyncTex);
    glGenTextures(1, &CaptureEditMaskTex);
    glBindTexture(GL_TEXTURE_2D, CaptureEditMaskTex);
    glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32UI, 8, 256, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
    glBindTexture(GL_TEXTURE_2D, CaptureSyncTex);
    glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5_A1, 256, 256, 0, GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, nullptr);

    glGenFramebuffers(1, &CaptureSyncFB);
    glBindFramebuffer(GL_FRAMEBUFFER, CaptureSyncFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureSyncTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);

    glGenTextures(1, &CaptureLumaProbeTex);
    glBindTexture(GL_TEXTURE_2D, CaptureLumaProbeTex);
    glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &CaptureLumaProbeFB);
    glBindFramebuffer(GL_FRAMEBUFFER, CaptureLumaProbeFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureLumaProbeTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);

    glGenTextures(4, HighResDisplayCaptureBackgroundTex);
    glGenFramebuffers(4, HighResDisplayCaptureBackgroundFB);
    glGenFramebuffers(1, &HighResDisplayCaptureBackgroundReadFB);
    glGenTextures(4, HighResDisplayCaptureFullTex);
    glGenFramebuffers(4, HighResDisplayCaptureFullFB);
    glGenFramebuffers(1, &HighResDisplayCaptureFullReadFB);
    glGenTextures(2, ActiveCaptureBackgroundEpochTex);
    glGenFramebuffers(2, ActiveCaptureBackgroundEpochFB);
    glGenTextures(4, MainVRAMDisplayEpochTex);
    glGenFramebuffers(4, MainVRAMDisplayEpochFB);
    for (int i = 0; i < 4; i++)
    {
        glBindTexture(GL_TEXTURE_2D, HighResDisplayCaptureBackgroundTex[i]);
        glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);

        glBindFramebuffer(GL_FRAMEBUFFER, HighResDisplayCaptureBackgroundFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, HighResDisplayCaptureBackgroundTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);

        glBindTexture(GL_TEXTURE_2D, HighResDisplayCaptureFullTex[i]);
        glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);

        glBindFramebuffer(GL_FRAMEBUFFER, HighResDisplayCaptureFullFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, HighResDisplayCaptureFullTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);

        glBindTexture(GL_TEXTURE_2D, MainVRAMDisplayEpochTex[i]);
        glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);

        glBindFramebuffer(GL_FRAMEBUFFER, MainVRAMDisplayEpochFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, MainVRAMDisplayEpochTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }
    for (int i = 0; i < 2; i++)
    {
        glBindTexture(GL_TEXTURE_2D, ActiveCaptureBackgroundEpochTex[i]);
        glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);

        glBindFramebuffer(GL_FRAMEBUFFER, ActiveCaptureBackgroundEpochFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, ActiveCaptureBackgroundEpochTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }

    // UBOs

    glGenBuffers(1, &FPConfigUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, FPConfigUBO);
    static_assert((sizeof(sFinalPassConfig) & 15) == 0);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(sFinalPassConfig), nullptr, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 30, FPConfigUBO);

    glGenBuffers(1, &CaptureConfigUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, CaptureConfigUBO);
    static_assert((sizeof(sCaptureConfig) & 15) == 0);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(sCaptureConfig), nullptr, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 31, CaptureConfigUBO);

    // shader config

    glUseProgram(FPShader);

    uniloc = glGetUniformLocation(FPShader, "MainInputTexA");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(FPShader, "MainInputTexB");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(FPShader, "AuxInputTex");
    glUniform1i(uniloc, 2);
    for (int i = 0; i < 2; ++i)
    {
        glUniform1i(glGetUniformLocation(FPShader, i ? "MovieB" : "MovieA"), 3 + i);
        glUniform1i(glGetUniformLocation(FPShader, i ? "MovieMetaB" : "MovieMetaA"), 5 + i);
        glUniform1i(glGetUniformLocation(FPShader, i ? "MovieObjB" : "MovieObjA"), 7 + i);
        FPMoviePlaneLoc[i] = glGetUniformLocation(FPShader, i ? "MoviePlaneB" : "MoviePlaneA");
    }
    FPMoviePlaneColorLoc = glGetUniformLocation(FPShader, "uMoviePlaneColor");
    FPFullColorInputULoc = glGetUniformLocation(FPShader, "uFullColorInput");
    FPDecodeNativeAuxRGB555ULoc = glGetUniformLocation(FPShader, "uDecodeNativeAuxRGB555");

    uniloc = glGetUniformBlockIndex(FPShader, "ubFinalPassConfig");
    glUniformBlockBinding(FPShader, uniloc, 30);


    glUseProgram(CaptureShader);

    uniloc = glGetUniformLocation(CaptureShader, "InputTexA");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(CaptureShader, "InputTexB");
    glUniform1i(uniloc, 1);

    uniloc = glGetUniformBlockIndex(CaptureShader, "ubCaptureConfig");
    glUniformBlockBinding(CaptureShader, uniloc, 31);


    glUseProgram(CapDownShader);

    uniloc = glGetUniformLocation(CapDownShader, "InputTex");
    glUniform1i(uniloc, 0);

    CapDownInputLayerULoc = glGetUniformLocation(CapDownShader, "uInputLayer");


    auto rend2DA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    if (!rend2DA->InitShaders(InitialEnhancedCompositor)) return false;
    auto rend2DB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
    if (!rend2DB->InitShaders(*rend2DA)) return false;

    if (!Rend2D_A->Init()) return false;
    if (!Rend2D_B->Init()) return false;
    if (!Rend3D->Init()) return false;

    const TexcacheOpenGLLoader::SharedScalePrograms sharedPrograms {
        rend2DA->Spline36Shader,
        rend2DA->RGBAToYUVAShader,
        rend2DA->ArtCNNYUVAToRGBA2xShader,
        rend2DA->AlphaReplaceShader,
        rend2DA->MidpointAlphaShader,
        rend2DA->XBRZPreprocessShader,
        rend2DA->XBRZFreescaleShader,
        &ReconstructionPrograms,
    };
    if (IsCompute)
        static_cast<ComputeRenderer3D*>(Rend3D.get())->SetSharedScalePrograms(sharedPrograms);
    else
        static_cast<GLRenderer3D*>(Rend3D.get())->SetSharedScalePrograms(sharedPrograms);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return true;
}

GLRenderer::~GLRenderer()
{
    ClearCheckpointCapture();
    if (Movies)
    {
        if (GPU.MovieObserver == &Movies->Detector) GPU.MovieObserver = nullptr;
        Movies.reset();
    }
    Rend3D.reset();
    glDeleteProgram(FPShader);
    glDeleteProgram(WideShader);
    glDeleteProgram(WideVerticalShader);
    glDeleteProgram(WideRectangularShader);
    glDeleteProgram(WideCaptureShader);
    glDeleteTextures(1, &WideScratchTex);
    glDeleteFramebuffers(1, &WideScratchFB);
    glDeleteBuffers(1, &WidePatternUBO);
    glDeleteBuffers(1, &WideWindowUBO);
    glDeleteTextures(1, &ShadedTex3D);
    glDeleteTextures(1, &ShadedWideTex3D);
    glDeleteTextures(1, &ShadedCompositeTex);
    glDeleteTextures(2, WideOutputTex);
    glDeleteFramebuffers(2, WideOutputFB);
    glDeleteTextures(4, WideCaptureTex);
    glDeleteFramebuffers(4, WideCaptureFB);
    glDeleteFramebuffers(1, &WideCaptureReadFB);
    glDeleteProgram(CaptureShader);
    glDeleteProgram(CapDownShader);
    glDeleteProgram(CaptureEditShader);
    glDeleteTextures(1, &CaptureEditMaskTex);

    glDeleteBuffers(1, &RectVtxBuffer);
    glDeleteVertexArrays(1, &RectVtxArray);

    glDeleteBuffers(1, &FPVertexBufferID);
    glDeleteVertexArrays(1, &FPVertexArrayID);

    glDeleteBuffers(1, &CaptureVtxBuffer);
    glDeleteVertexArrays(1, &CaptureVtxArray);

    glDeleteFramebuffers(2, FPOutputFB);
    glDeleteFramebuffers(2, NativeFPOutputFB);
    glDeleteFramebuffers(2, NativeFPOutputLayerReadFB);
    glDeleteFramebuffers(2, PhysicalFinalNativeFB);
    glDeleteFramebuffers(2, PhysicalFinalScaledFB);
    glDeleteFramebuffers(2, PhysicalFinalOutputLayerFB);
    glDeleteTextures(2, CrossfadeTex);
    glDeleteProgram(CrossfadeShader);
    glDeleteTextures(1, &AuxInputTex);
    glDeleteTextures(1, &CaptureVRAMTex);
    glDeleteFramebuffers(1, &CaptureVRAMFB);
    glDeleteTextures(2, FPOutputTex);
    glDeleteTextures(2, NativeFPOutputTex);
    glDeleteTextures(2, PhysicalFinalNativeTex);
    glDeleteTextures(2, PhysicalFinalScaledTex);

    delete[] AuxInputBuffer[0];
    delete[] AuxInputBuffer[1];

    ClearCopiedCaptures();
    glDeleteTextures(1, &CaptureOutput256Tex);
    glDeleteFramebuffers(4, CaptureOutput256FB);
    glDeleteTextures(1, &CaptureOutput128Tex);
    glDeleteFramebuffers(16, CaptureOutput128FB);
    glDeleteTextures(1, &CaptureSyncTex);
    glDeleteFramebuffers(1, &CaptureSyncFB);
    glDeleteTextures(1, &CaptureLumaProbeTex);
    glDeleteFramebuffers(1, &CaptureLumaProbeFB);
    glDeleteTextures(4, HighResDisplayCaptureBackgroundTex);
    glDeleteFramebuffers(4, HighResDisplayCaptureBackgroundFB);
    glDeleteFramebuffers(1, &HighResDisplayCaptureBackgroundReadFB);
    glDeleteTextures(4, HighResDisplayCaptureFullTex);
    glDeleteFramebuffers(4, HighResDisplayCaptureFullFB);
    glDeleteFramebuffers(1, &HighResDisplayCaptureFullReadFB);
    glDeleteTextures(2, ActiveCaptureBackgroundEpochTex);
    glDeleteFramebuffers(2, ActiveCaptureBackgroundEpochFB);
    glDeleteTextures(4, MainVRAMDisplayEpochTex);
    glDeleteFramebuffers(4, MainVRAMDisplayEpochFB);

    glDeleteBuffers(1, &FPConfigUBO);
    glDeleteBuffers(1, &CaptureConfigUBO);

    auto rend2D = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    rend2D->DeleteShaders();
}

// Reset drops the abandoned timeline before a restored scene is rasterized.
void GLRenderer::Clear3DOutput()
{
    Shaded3DReady = false;
    if (!ScreenW || !OutputTex3D)
        return;

    GLint drawFB;
    GLboolean mask[4];
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFB);
    glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);

    GLuint fb;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (IsCompute)
        glMemoryBarrier(GL_FRAMEBUFFER_BARRIER_BIT);
    const GLfloat transparent[4] = {};
    for (GLuint tex : {OutputTex3D, WideOutputTex3D})
    {
        if (!tex) continue;
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        glClearBufferfv(GL_COLOR, 0, transparent);
    }

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFB);
    glDeleteFramebuffers(1, &fb);
    glColorMaski(0, mask[0], mask[1], mask[2], mask[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
}

void GLRenderer::Reset()
{
    Crossfade.Reset();
    if (Movies) Movies->Reset();
    RestoreRasterAfterCompile = false;
    Clear3DOutput();
    ClearCopiedCaptures();
    for (auto& capture : WideCapture) capture = {};
    std::fill(std::begin(WideFeedbackSerial), std::end(WideFeedbackSerial), 0);
    memset(&FinalPassConfig, 0, sizeof(FinalPassConfig));
    memset(&CaptureConfig, 0, sizeof(CaptureConfig));
    memset(&LastDisplayCaptureDebug, 0, sizeof(LastDisplayCaptureDebug));
    memset(LastDisplayCapture256Debug, 0, sizeof(LastDisplayCapture256Debug));
    memset(LastDisplayCapture128Debug, 0, sizeof(LastDisplayCapture128Debug));
    memset(&LastHighResDisplayCaptureEvent, 0, sizeof(LastHighResDisplayCaptureEvent));
    memset(HighResDisplayCapture256Event, 0, sizeof(HighResDisplayCapture256Event));
    memset(MainVRAMDisplayExactProductEvent, 0, sizeof(MainVRAMDisplayExactProductEvent));
    memset(ActiveCaptureBackgroundEpoch, 0, sizeof(ActiveCaptureBackgroundEpoch));
    memset(MainVRAMDisplayEpoch, 0, sizeof(MainVRAMDisplayEpoch));
    MainVRAMDisplayEpochInvalidationDebug = {};
    CompletedCaptureReadback.fill(0);
    CaptureBankSeedPending.fill(false);
    CaptureEdits.fill({});
    if (auto* shadow = LCDRouteShadow::Current()) shadow->ResetGLProducts();
    CapturePagesReady = 0;
    memset(CaptureOutput256Valid, 0, sizeof(CaptureOutput256Valid));
    HighResDisplayCaptureEventSerial = 0;
    Output3DSerial = 0;
    Output3DSceneHash = 0;
    RollingFinalCapture.Reset();

    AuxUsageMask = 0;

    DispCntA = 0;
    DispCntB = 0;
    MasterBrightnessA = 0;
    MasterBrightnessB = 0;
    FrameStartMasterBrightnessA = 0;
    FrameStartMasterBrightnessB = 0;
    CaptureCnt = 0;

    NeedPartialRender = false;
    LastLine = 0;
    LastCapLine = 0;
    Aux0VRAMCap = -1;
    DisplayCaptureRows.fill({});
    FinalPassInvalidCaptureReseed = false;
    RouteGuard = {};
    MainVRAMDisplayReplacementActiveThisFrame = false;
    MainVRAMDisplayResumeGuardBypassFrames = 0;
    PhysicalPresentationLedger = {};
    PhysicalPresentationSequence = 0;
    PhysicalPresentationFrame = 0;
    ResetWholeSceneFrameTiming();

    Rend2D_A->Reset();
    Rend2D_B->Reset();
    Rend3D->Reset();
}

void GLRenderer::ResetWholeSceneFrameTiming()
{
    WholeSceneFrameTiming = {};
    LastCaptureNativeLumaDebug = {};
    MainVRAMDisplayEpochInvalidationDebug = {};
    VRAMDisplayWriteDebug = {};
    VRAMDisplayWriteDebug.DisplayBank = 0xFFFFFFFFu;
    VRAMDisplayWriteDebug.DisplayFirstOffset = 0xFFFFFFFFu;
    VRAMDisplayWriteDebug.DisplayDirtyYStart = 192;
    VRAMDisplayWriteDebug.DisplayDirtyYEnd = 0;
    FinalPassInvalidCaptureReseed = false;
    RouteGuard.BeginFrame();
    if (MainVRAMDisplayReplacementActiveThisFrame)
    {
        MainVRAMDisplayResumeGuardBypassFrames = 2;
        MainVRAMDisplayReplacementActiveThisFrame = false;
    }
    else if (MainVRAMDisplayResumeGuardBypassFrames > 0)
    {
        --MainVRAMDisplayResumeGuardBypassFrames;
    }
    memset(PhysicalFinalNativeRowValid, 0, sizeof(PhysicalFinalNativeRowValid));
    PhysicalFinalNativeValidRows = 0;
    PhysicalFinalPostprocessApplied = false;
    PhysicalFinalPostprocessRejectReason = 0;
    memset(PhysicalFinalNativeInputValid, 0, sizeof(PhysicalFinalNativeInputValid));
    memset(PhysicalFinalNativeInputPath, 0, sizeof(PhysicalFinalNativeInputPath));
    FinalCaptureSourceDebug = {};

    if (auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get()))
        rendA->ResetWholeSceneUpdateTiming();
    if (auto* rendB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get()))
        rendB->ResetWholeSceneUpdateTiming();
    if (auto* rend3d = dynamic_cast<GLRenderer3D*>(Rend3D.get()))
        rend3d->ResetRenderFrameTiming();
}

void GLRenderer::AddWholeScenePhaseTiming(sPhaseTiming& phase, u64 elapsedUS)
{
    phase.TotalUS += elapsedUS;
    if (elapsedUS > phase.MaxUS)
        phase.MaxUS = elapsedUS;
    phase.Count++;
}

void GLRenderer::Stop()
{
    // TODO clear buffers
    // TODO: do we even need this anymore?
}

void GLRenderer::ClearCheckpointCapture()
{
    glDeleteTextures(4, CheckpointCapture);
    std::fill(std::begin(CheckpointCapture), std::end(CheckpointCapture), 0);
    CheckpointDisplay.fill({});
}

bool GLRenderer::RetainCheckpointCapture()
{
    // Keep only the last verified in-session save. Partial and packed
    // products continue to use the native bytes in the savestate.
    ClearCheckpointCapture();
    // CaptureOutput256Tex holds the scaled DS banks at every aspect ratio.
    // WideCapture is separate and its history is invalidated on load.
    if (ScaleFactor <= 1) return false;
    bool retained = false;
    GLint readFB, binding;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFB);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
    for (u32 bank = 0; bank < 4; ++bank)
    {
        const auto layout = GPU.GetCompletedCaptureLayout(bank, 0);
        if (!layout || layout->Start || layout->Size != 3 ||
            !CaptureOutput256Valid[bank] || CaptureEdits[bank].EndRow) continue;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, CaptureOutput256FB[bank]);
        glGenTextures(1, &CheckpointCapture[bank]);
        glBindTexture(GL_TEXTURE_2D, CheckpointCapture[bank]);
        glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 0, 0, ScreenW, ScreenH, 0);
        GLint width = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
        if (width != ScreenW)
        {
            glDeleteTextures(1, &CheckpointCapture[bank]);
            CheckpointCapture[bank] = 0;
            continue;
        }
        // Only the current capture may authorize an exact LCD replacement.
        // A retained event from an older capture can refer to other pixels.
        const auto& exact = MainVRAMDisplayExactProductEvent[bank];
        if (exact.Valid && exact.Serial == HighResDisplayCapture256Event[bank].Serial)
            CheckpointDisplay[bank] = exact;
        retained = true;
    }
    glBindTexture(GL_TEXTURE_2D, binding);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFB);
    return retained;
}

void GLRenderer::RestoreCheckpointCapture()
{
    // Called only after the frontend has matched the saved file digest.
    // Seed the untouched tail from guest memory, then restore the enhanced
    // feedback operand without writing to VRAM or restoring capture flags.
    GLint readFB, drawFB, binding, arrayBinding;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFB);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFB);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &arrayBinding);
    GLuint source = 0;
    for (u32 bank = 0; bank < 4; ++bank)
    {
        if (!CheckpointCapture[bank] || !CaptureBankSeedPending[bank]) continue;
        if (!source) glGenFramebuffers(1, &source);
        SeedCaptureBankFromVRAM(bank, 0, 3);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, CheckpointCapture[bank], 0);
        if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) continue;
        glBindTexture(GL_TEXTURE_2D_ARRAY, CaptureOutput256Tex);
        glCopyTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, bank, 0, 0, ScreenW, ScreenH);
        if (CheckpointDisplay[bank].Valid)
        {
            glBindTexture(GL_TEXTURE_2D, HighResDisplayCaptureFullTex[bank]);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, ScreenW, ScreenH);
            MainVRAMDisplayExactProductEvent[bank] = CheckpointDisplay[bank];
        }
    }
    glDeleteFramebuffers(1, &source);
    glBindTexture(GL_TEXTURE_2D_ARRAY, arrayBinding);
    glBindTexture(GL_TEXTURE_2D, binding);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFB);
}

void GLRenderer::PostSavestate(SavestateBoundary boundary)
{
    if (boundary == SavestateBoundary::Save) return;
    if (Movies) Movies->Reset();
    Reset();
    if (boundary == SavestateBoundary::Load)
    {
        CaptureBankSeedPending.fill(true);
        // At frame end the GPU has already prefetched row zero. Reset
        // discarded that renderer-owned data, which isn't in the state.
        if (GPU.VCount == 262) DrawSprites(0);
        // The frontend can load a state while Compute's programs are still compiling.
        RestoreRasterAfterCompile = NeedsShaderCompile();
        if (!RestoreRasterAfterCompile) Start3DRendering();
    }
}


GLuint GLRenderer::Display3DTexture() const
{
    if (!Shaded3DReady) return OutputTex3D;
    if (!GPU.CaptureEnable) return ShadedTex3D;

    // Use the same latched control as DoCapture. A register change can
    // flush the previous rows before the new control takes effect.
    const auto sources = DisplayCaptureLayout::DecodeSources(CaptureCnt);
    if (!sources.ReadsA()) return ShadedTex3D;
    // Direct capture normally reads OutputTex3D, but it can borrow the
    // physical postprocess path's native 3D resolve.
    if (sources.Direct3D &&
        !(PhysicalFinalUpscale && DisplayCaptureLayout::IsFullSourceAOnly(CaptureCnt)))
        return ShadedTex3D;
    return OutputTex3D;
}

GLuint GLRenderer::DisplayWide3DTexture() const
{
    // Match the LCD center on passes that must fall back to raw capture.
    if (ShadedWideTex3D && Shaded3DReady && (ShadedCompositeReady || Display3DTexture() == ShadedTex3D))
        return ShadedWideTex3D;
    return WideOutputTex3D;
}

void GLRenderer::DrawShadedComposite(GLint wrapMode)
{
    // The ordinary compositor just drew the unshaded capture input.
    // Reuse its bound layers, windows, blend state and geometry for the LCD.
    glActiveTexture(GL_TEXTURE0);
    const bool allocate = !ShadedCompositeTex;
    if (allocate)
    {
        glGenTextures(1, &ShadedCompositeTex);
        glBindTexture(GL_TEXTURE_2D, ShadedCompositeTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, ShadedCompositeTex, 0);
    if (!allocate || glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
    {
        // Only the BG0 color changes. Coverage still comes from the original raster.
        glBindTexture(GL_TEXTURE_2D, ShadedTex3D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapMode);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapMode);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        ShadedCompositeReady = true;
    }
    else
    {
        glDeleteTextures(1, &ShadedCompositeTex);
        ShadedCompositeTex = 0;
    }
    glBindTexture(GL_TEXTURE_2D, OutputTex3D);
    glActiveTexture(GL_TEXTURE17);
    glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, OutputTex2D[0], 0);
}

void GLRenderer::ConfigureShaded3D(bool enabled, int scale)
{
    if (enabled == (ShadedTex3D != 0) && (!enabled || scale == WideSourceScale))
        return;
    Shaded3DReady = false;
    GPU.GPU3D.RenderFrameIdentical = false;
    glDeleteTextures(1, &ShadedTex3D);
    glDeleteTextures(1, &ShadedWideTex3D);
    ShadedTex3D = ShadedWideTex3D = 0;
    glDeleteTextures(1, &ShadedCompositeTex);
    ShadedCompositeTex = 0;
    ShadedCompositeReady = false;
    if (!enabled) return;

    const auto allocate = [scale](GLuint& texture, int width, int height)
    {
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width * scale, height * scale, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    };
    allocate(ShadedTex3D, 256, 192);
    if (WideMelon::Enabled())
        allocate(ShadedWideTex3D, WideMelon::Width(), WideMelon::Height());
    Log(LogLevel::Info, "OpenGL: enabling display-only SSAO at %dx\n", scale);
}

void GLRenderer::SetRenderSettings(RendererSettings& settings)
{
    auto& a = static_cast<GLRenderer2D&>(*Rend2D_A);
    auto& b = static_cast<GLRenderer2D&>(*Rend2D_B);
    // Switch only at settings boundaries. A failed link leaves the old pair intact.
    if (!a.SelectCompositor(settings.WholeScene2D.Enabled, b))
        return;

    Crossfade.Reset();
    ClearCopiedCaptures();
    settings.ApplyComputeShaderSupport(GLAD_GL_VERSION_4_3);
    SetScaleFactor(settings.ScaleFactor);
    PhysicalFinalUpscale =
        settings.WholeScene2D.Enabled &&
        settings.WholeScene2D.Mode == RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale &&
        settings.ScaleFactor > 1;

    a.SetRenderSettings(settings.ScaleFactor, settings.WholeScene2D);
    b.SetRenderSettings(settings.ScaleFactor, settings.WholeScene2D);

    int scale3D = settings.ScaleFactor;
    if (settings.WholeScene2D.Enabled &&
        RendererSettings::SupportsNative3DProducer(settings.WholeScene2D.Mode) &&
        settings.WholeScene2D.FinalUpscaleRender3DNative)
    {
        scale3D = 1;
    }

    const float strength = settings.EffectiveSSAOStrength();
    if (SSAOStrength != strength)
    {
        SSAOStrength = strength;
        GPU.GPU3D.RenderFrameIdentical = false;
    }
    ConfigureShaded3D(strength > 0.0f, scale3D);
    if (WideSourceScale != scale3D)
    {
        WideSourceScale = scale3D;
        glDeleteTextures(1, &WideScratchTex);
        WideScratchTex = 0;
        for (auto& capture : WideCapture) capture = {};
        std::fill(std::begin(WideFeedbackSerial), std::end(WideFeedbackSerial), 0);
        glDeleteTextures(4, WideCaptureTex);
        std::fill(std::begin(WideCaptureTex), std::end(WideCaptureTex), 0);
    }

    if (IsCompute)
    {
        auto rend3d = dynamic_cast<ComputeRenderer3D *>(Rend3D.get());
        rend3d->SetRenderSettings(scale3D, settings.HiresCoordinates,
                                  settings.HighPrecisionTextureCoordinates, settings.MSAA,
                                  settings.TextureFilter, settings.TextureScaling);
    }
    else
    {
        auto rend3d = dynamic_cast<GLRenderer3D *>(Rend3D.get());
        rend3d->SetRenderSettings(scale3D, settings.BetterPolygons, settings.ReadableTextureCache,
                                  settings.MSAA, settings.TextureFilter, settings.TextureScaling);
    }
    const bool cutscenes = settings.CutsceneScaler > 0 && settings.ScaleFactor > 1 &&
        settings.WholeScene2D.Enabled && settings.WholeScene2D.Mode ==
            RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    MovieTexturesEnabled = cutscenes && settings.CutsceneTextures;
    if (cutscenes) {
        if (!Movies) Movies = std::make_unique<GLMoviePresentation>(IsCompute);
        const TexcacheOpenGLLoader::SharedScalePrograms sharedPrograms {
            a.Spline36Shader,
            a.RGBAToYUVAShader,
            a.ArtCNNYUVAToRGBA2xShader,
            a.AlphaReplaceShader,
            a.MidpointAlphaShader,
            a.XBRZPreprocessShader,
            a.XBRZFreescaleShader,
            &ReconstructionPrograms,
        };
        Movies->Configure(settings, IsCompute, sharedPrograms);
        GPU.MovieObserver = &Movies->Detector;
    } else if (Movies) {
        if (GPU.MovieObserver == &Movies->Detector) GPU.MovieObserver = nullptr;
        Movies.reset();
    }
}


void GLRenderer::SetScaleFactor(int scale)
{
    if (scale == ScaleFactor)
        return;

    ClearCheckpointCapture();
    ClearCopiedCaptures();
    Crossfade.Reset();
    glDeleteTextures(2, CrossfadeTex);
    CrossfadeTex[0] = CrossfadeTex[1] = 0;
    ScaleFactor = scale;
    CompletedCaptureReadback.fill(0);
    ScreenW = 256 * scale;
    ScreenH = 192 * scale;

    glDeleteTextures(1, &WideScratchTex);
    WideScratchTex = 0;
    for (auto& capture : WideCapture) capture = {};
    std::fill(std::begin(WideFeedbackSerial), std::end(WideFeedbackSerial), 0);
    glDeleteTextures(4, WideCaptureTex);
    std::fill(std::begin(WideCaptureTex), std::end(WideCaptureTex), 0);

    const GLenum fbassign2[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};

    if (WideMelon::Enabled())
    {
        for (int i = 0; i < 2; ++i)
        {
            glBindTexture(GL_TEXTURE_2D_ARRAY, WideOutputTex[i]);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, WideMelon::Width() * scale, WideMelon::Height() * scale, 2,
                         0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glBindFramebuffer(GL_FRAMEBUFFER, WideOutputFB[i]);
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, WideOutputTex[i], 0, 0);
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, WideOutputTex[i], 0, 1);
            glDrawBuffers(2, fbassign2);
            glDisable(GL_SCISSOR_TEST);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    }

    glBindTexture(GL_TEXTURE_2D_ARRAY, CaptureOutput256Tex);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, 256*ScaleFactor, 256*ScaleFactor, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CaptureEdits.fill({});
    if (auto* shadow = LCDRouteShadow::Current()) shadow->ResetGLProducts();
    CapturePagesReady = 0;
    memset(CaptureOutput256Valid, 0, sizeof(CaptureOutput256Valid));

    for (int i = 0; i < 4; i++)
    {
        glBindFramebuffer(GL_FRAMEBUFFER, CaptureOutput256FB[i]);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureOutput256Tex, 0, i);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
    }

    glBindTexture(GL_TEXTURE_2D_ARRAY, CaptureOutput128Tex);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, 128*ScaleFactor, 128*ScaleFactor, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    for (int i = 0; i < 16; i++)
    {
        glBindFramebuffer(GL_FRAMEBUFFER, CaptureOutput128FB[i]);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureOutput128Tex, 0, i);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
    }
    memset(&LastHighResDisplayCaptureEvent, 0, sizeof(LastHighResDisplayCaptureEvent));
    memset(HighResDisplayCapture256Event, 0, sizeof(HighResDisplayCapture256Event));
    memset(MainVRAMDisplayExactProductEvent, 0, sizeof(MainVRAMDisplayExactProductEvent));
    memset(ActiveCaptureBackgroundEpoch, 0, sizeof(ActiveCaptureBackgroundEpoch));
    memset(MainVRAMDisplayEpoch, 0, sizeof(MainVRAMDisplayEpoch));
    MainVRAMDisplayEpochInvalidationDebug = {};

    for (int i = 0; i < 4; i++)
    {
        glBindTexture(GL_TEXTURE_2D, HighResDisplayCaptureBackgroundTex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, HighResDisplayCaptureBackgroundFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, HighResDisplayCaptureBackgroundTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);

        glBindTexture(GL_TEXTURE_2D, HighResDisplayCaptureFullTex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, HighResDisplayCaptureFullFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, HighResDisplayCaptureFullTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);

        glBindTexture(GL_TEXTURE_2D, MainVRAMDisplayEpochTex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, MainVRAMDisplayEpochFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, MainVRAMDisplayEpochTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }
    for (int i = 0; i < 2; i++)
    {
        glBindTexture(GL_TEXTURE_2D, ActiveCaptureBackgroundEpochTex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, ActiveCaptureBackgroundEpochFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, ActiveCaptureBackgroundEpochTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }

    glBindTexture(GL_TEXTURE_2D_ARRAY, CaptureVRAMTex);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, 256*ScaleFactor, 256*ScaleFactor, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindFramebuffer(GL_FRAMEBUFFER, CaptureVRAMFB);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureVRAMTex, 0, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    for (int i = 0; i < 2; i++)
    {
        glBindTexture(GL_TEXTURE_2D_ARRAY, FPOutputTex[i]);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, ScreenW, ScreenH, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, FPOutputFB[i]);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, FPOutputTex[i], 0, 0);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, FPOutputTex[i], 0, 1);
        glDrawBuffers(2, fbassign2);
        glDisable(GL_SCISSOR_TEST);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);

        glBindTexture(GL_TEXTURE_2D_ARRAY, NativeFPOutputTex[i]);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, 256, 192, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, NativeFPOutputFB[i]);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeFPOutputTex[i], 0, 0);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, NativeFPOutputTex[i], 0, 1);
        glDrawBuffers(2, fbassign2);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    for (int i = 0; i < 2; i++)
    {
        glBindTexture(GL_TEXTURE_2D, PhysicalFinalNativeTex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, PhysicalFinalNativeFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, PhysicalFinalNativeTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);

        glBindTexture(GL_TEXTURE_2D, PhysicalFinalScaledTex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, PhysicalFinalScaledFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, PhysicalFinalScaledTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }

    if (RollingFinalCapture.IsEnabled())
        RollingFinalCapture.Resize(FinalDebugCaptureWidth(), FinalDebugCaptureHeight());
    else
        RollingFinalCapture.Reset();

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}


void GLRenderer::DrawScanline(u32 line)
{
    if (line == 0)
    {
        if (Movies) Movies->Detector.BeginFrame(GPU);
        PhysicalPresentationFrame++;
        ResetWholeSceneFrameTiming();
        // GPU registers already contain scanline 0's state here. The cached
        // renderer values can still describe the preceding frame, so using
        // them would misclassify a frame-boundary brightness update as a
        // partial-frame transform.
        FrameStartMasterBrightnessA = GPU.MasterBrightnessA;
        FrameStartMasterBrightnessB = GPU.MasterBrightnessB;
        const auto advancePhysicalPresentationBrightness = [](Renderer2D* renderer)
        {
            auto* gl2D = dynamic_cast<GLRenderer2D*>(renderer);
            if (!gl2D)
                return;
            gl2D->WholeScenePhysicalPresentationBrightnessActive =
                gl2D->WholeScenePhysicalPresentationBrightnessNextActive;
            gl2D->WholeScenePhysicalPresentationBrightnessState =
                gl2D->WholeScenePhysicalPresentationBrightnessNextState;
            gl2D->WholeScenePhysicalPresentationBrightnessNextActive = false;
            gl2D->WholeScenePhysicalPresentationBrightnessNextState = 0;
        };
        advancePhysicalPresentationBrightness(Rend2D_A.get());
        advancePhysicalPresentationBrightness(Rend2D_B.get());
    }
    const auto phaseStart = std::chrono::steady_clock::now();

    u32 dispcnt_a_diff = DispCntA ^ GPU.GPU2D_A.DispCnt;
    u32 dispcnt_b_diff = DispCntB ^ GPU.GPU2D_B.DispCnt;
    u32 capturecnt_diff = CaptureCnt ^ GPU.CaptureCnt;

    bool need_render = false;
    bool need_capture = false;

    if (dispcnt_a_diff & 0xF0000)
        need_render = true;
    else if (dispcnt_b_diff & 0x10000)
        need_render = true;
    else if (MasterBrightnessA != GPU.MasterBrightnessA ||
             MasterBrightnessB != GPU.MasterBrightnessB)
        need_render = true;

    if (GPU.CaptureEnable && (capturecnt_diff & 0x7FFFFFFF))
    {
        need_render = true;
        need_capture = true;
    }

    RouteGuard.Observe(GPU.ScreenSwap, (GPU.GPU2D_A.DispCnt >> 16) & 3u, (GPU.GPU2D_B.DispCnt >> 16) & 1u,
                       GPU.MasterBrightnessA, GPU.MasterBrightnessB);

    NeedPartialRender = need_render;
    Rend2D_A->DrawScanline(line);
    Rend2D_B->DrawScanline(line);

    if (need_render && (line > 0))
    {
        RenderScreen(LastLine, line);
        LastLine = line;
    }

    if (need_capture && (line > 0))
    {
        DoCapture(LastCapLine, line);
        LastCapLine = line;
    }

    DispCntA = GPU.GPU2D_A.DispCnt;
    DispCntB = GPU.GPU2D_B.DispCnt;
    MasterBrightnessA = GPU.MasterBrightnessA;
    MasterBrightnessB = GPU.MasterBrightnessB;
    CaptureCnt = GPU.CaptureCnt;

    FinalPassConfig.uScreenSwap[line] = GPU.ScreenSwap;

    u32 dispcnt = GPU.GPU2D_A.DispCnt;
    u32 dispmode = (dispcnt >> 16) & 0x3;
    u32 capcnt = GPU.CaptureCnt;
    const auto inputs = DisplayCaptureLayout::DecodeSources(capcnt);
    const bool readB = GPU.CaptureEnable && inputs.ReadsB();

    if (GPU.CaptureEnable && inputs.ReadsA())
    {
        if (!inputs.Direct3D)
            CaptureConfig.uSrcAOffset[line] = 0;
        else
        {
            int xpos = GPU.GPU3D.GetRenderXPos() & 0x1FF;
            xpos -= ((xpos & 0x100) << 1);
            CaptureConfig.uSrcAOffset[line] = (float)xpos / 256.f;
        }
    }

    DisplayCaptureRows[line] = {};
    if ((dispmode == 2) || (readB && !inputs.FIFO))
    {
        AuxUsageMask |= (1<<0);

        const auto row = VRAMDisplayRow::Request(dispcnt, GPU.VRAMMap_LCDC, GPU.VCount);
        const u32 vrambank = row.Bank;
        // The LCD follows VCOUNT, while the upload slot follows the host scanline.
        const u32 outoffset = DisplayCaptureLayout::SourceBRowAddress(capcnt, dispcnt, line) / sizeof(u16);
        u32 vramoffset = dispmode == 2 ? row.Address / sizeof(u16) : outoffset;

        u16* adst = &AuxInputBuffer[0][outoffset];
        if (auto* shadow = LCDRouteShadow::Current()) shadow->glAuxPending[outoffset / 256] = false;

        if (row.Mapped)
        {
            u16* vram = (u16*)GPU.VRAM[vrambank];
            if (dispmode == 2)
            {
                auto& binding = DisplayCaptureRows[line];
                binding.displayBank = static_cast<s8>(vrambank);
                binding.acceptsScreenImage = GPU.VCount == line;
                if (const auto layout = GPU.GetVRAMDisplayCapture(row))
                {
                    binding.allocation = layout->Bank * 4 + layout->Start;
                    binding.packed = layout->Width() == 128;
                    binding.pending = true;
                    binding.rowOffset = int(GPU.VCount) - int(line);
                    binding.acceptsScreenImage = binding.acceptsScreenImage && layout->Start == 0 && layout->Size == 3;
                }
                if (auto* shadow = LCDRouteShadow::Current(); shadow && binding.pending)
                    shadow->glAuxPending[outoffset / 256] = GPU.CaptureEnable ||
                        GPU.HasUnsyncedVRAMCaptureBlock(vrambank * 4 + vramoffset / 0x4000);
            }

            for (int i = 0; i < 256; i++)
            {
                adst[i] = vram[vramoffset];
                vramoffset++;
            }
        }
        else
        {
            for (int i = 0; i < 256; i++)
            {
                adst[i] = 0;
            }
        }
    }

    if ((dispmode == 3) || (readB && inputs.FIFO))
    {
        AuxUsageMask |= (1<<1);

        u16* adst = &AuxInputBuffer[1][line * 256];
        for (int i = 0; i < 256; i++)
        {
            adst[i] = GPU.DispFIFOBuffer[i];
        }
    }

    AddWholeScenePhaseTiming(WholeSceneFrameTiming.DrawScanline, ElapsedUS(phaseStart));
}

void GLRenderer::DrawSprites(u32 line)
{
    const auto phaseStart = std::chrono::steady_clock::now();
    Rend2D_A->DrawSprites(line);
    Rend2D_B->DrawSprites(line);
    AddWholeScenePhaseTiming(WholeSceneFrameTiming.DrawSprites, ElapsedUS(phaseStart));
}

void GLRenderer::Start3DRendering()
{
    // VCOUNT writes can reach a 3D update before the usual VBlank flush.
    // Consume retained 2D rows while their live 3D source is still current.
    static_cast<GLRenderer2D*>(Rend2D_A.get())->FlushBitmapRowsBeforeGap(-1);
    const auto phaseStart = std::chrono::steady_clock::now();
    Rend3D->RenderFrame();
    bool output3DUpdated = true;
    if (auto* rend3d = dynamic_cast<GLRenderer3D*>(Rend3D.get()))
        output3DUpdated = !rend3d->WasLastRenderFrameSkipped();
    else if (auto* rend3d = dynamic_cast<ComputeRenderer3D*>(Rend3D.get()))
        output3DUpdated = !rend3d->WasLastRenderFrameSkipped();
    if (output3DUpdated)
        Output3DSerial++;
    Output3DSceneHash = GPU.GPU3D.GetRenderSceneHash();
    AddWholeScenePhaseTiming(WholeSceneFrameTiming.Start3D, ElapsedUS(phaseStart));
}

void GLRenderer::Finish3DRendering()
{
    const auto phaseStart = std::chrono::steady_clock::now();
    Rend3D->FinishRendering();
    AddWholeScenePhaseTiming(WholeSceneFrameTiming.Finish3D, ElapsedUS(phaseStart));
}

void GLRenderer::Restart3DRendering()
{
    // VCOUNT writes can reach a 3D update before the usual VBlank flush.
    // Consume retained 2D rows while their live 3D source is still current.
    static_cast<GLRenderer2D*>(Rend2D_A.get())->FlushBitmapRowsBeforeGap(-1);
    const auto phaseStart = std::chrono::steady_clock::now();
    Rend3D->RestartFrame();
    AddWholeScenePhaseTiming(WholeSceneFrameTiming.Restart3D, ElapsedUS(phaseStart));
}


void GLRenderer::DrawFinalPassRange(int ystart, int yend, u32 modeA, GLuint mainInputTex,
                                    WholeSceneFinalPassPurpose purpose, bool mainInputReplacesVRAMDisplay,
                                    bool mainInputBrightnessAlreadyApplied, bool subInputBrightnessAlreadyApplied,
                                    DisplayCaptureBinding binding, bool fullColorMovie)
{
    const int vramcap = binding.allocation;
    Aux0VRAMCap = vramcap;
    FinalPassConfig.uCaptureRowOffset = mainInputReplacesVRAMDisplay ? 0 : binding.rowOffset;
    FinalPassConfig.uDispModeA = (mainInputReplacesVRAMDisplay && modeA == 2) ? 1 : modeA;
    bool decodeNativeAuxRGB555 = false;
    bool invalidTrackedFeedbackReseed = false;
    if (!mainInputReplacesVRAMDisplay && (modeA == 2) && (vramcap != -1))
    {
        const u32 trackedBank = static_cast<u32>(vramcap) >> 2;
        const u32 trackedOffset = static_cast<u32>(vramcap) & 0x3u;
        const u32 capcnt = CaptureCnt;
        const auto layout = DisplayCaptureLayout::Decode(capcnt);
        const auto sources = DisplayCaptureLayout::DecodeSources(capcnt);
        invalidTrackedFeedbackReseed =
            !binding.packed && trackedBank < 4 &&
            !CaptureOutput256Valid[trackedBank] &&
            !sources.FIFO && sources.Mixed() &&
            layout.Bank == trackedBank && layout.Start == trackedOffset && layout.Size != 0;

        if (invalidTrackedFeedbackReseed)
        {
            FinalPassConfig.uDispModeA = 1;
        }
        else
        {
            glBindTexture(GL_TEXTURE_2D_ARRAY, binding.packed ? CaptureOutput128Tex : CaptureOutput256Tex);
            FinalPassConfig.uAuxLayer = binding.packed ? -1 - vramcap : vramcap >> 2;
            FinalPassConfig.uAuxColorFactor = 63.75f;
        }
    }
    else if (!mainInputReplacesVRAMDisplay && modeA >= 2)
    {
        glBindTexture(GL_TEXTURE_2D_ARRAY, AuxInputTex);
        FinalPassConfig.uAuxLayer = (modeA - 2);
        FinalPassConfig.uAuxColorFactor = 62.f;
        // VRAM contains RGB555 words. Recover the five bits before expanding
        // them, since truncating a normalized sample times 62 can lose a step.
        decodeNativeAuxRGB555 = modeA == 2 || purpose == WholeSceneFinalPassPurpose::PhysicalNativeInput;
    }
    if (auto* shadow = LCDRouteShadow::Current())
    {
        using S = LCDRouteShadow;
        const auto phase = purpose == WholeSceneFinalPassPurpose::ScaledPresentation ?
            S::Phase::Presentation : S::Phase::Native;
        S::Selected inputs[2];
        for (unsigned engine = 0; engine < 2; ++engine)
        {
            auto& result = inputs[engine];
            result.engine = engine;
            const auto mode = engine ? FinalPassConfig.uDispModeB : FinalPassConfig.uDispModeA;
            result.source = S::DisplayMode(mode);
            const bool baked = engine ? subInputBrightnessAlreadyApplied : mainInputBrightnessAlreadyApplied;
            const auto state = engine ? MasterBrightnessB : MasterBrightnessA;
            result.brightness = !mode ? 0 : baked ? S::BrightnessValue(state >> 14, state & 31) :
                S::BrightnessValue(engine ? FinalPassConfig.uBrightModeB : FinalPassConfig.uBrightModeA,
                                   engine ? FinalPassConfig.uBrightFactorB : FinalPassConfig.uBrightFactorA);
            if (result.brightness) result.owner = baked ? S::Brightness::InSource : S::Brightness::Physical;
        }
        if (modeA == 2)
        {
            auto& main = inputs[0];
            main.bank = (DispCntA >> 18) & 3;
            if (invalidTrackedFeedbackReseed)
            {
                main.source = S::Source::Reseed;
                main.replacement = S::Replacement::FeedbackReseed;
            }
            else if (mainInputReplacesVRAMDisplay || (vramcap != -1 && !binding.packed))
            {
                main.source = S::Source::Capture;
                main.replacement = S::Replacement::TrackedBank;
                if (!mainInputReplacesVRAMDisplay) main.bank = u8(vramcap >> 2);
                const auto& epoch = MainVRAMDisplayEpoch[main.bank];
                if (mainInputReplacesVRAMDisplay && epoch.Valid && mainInputTex == MainVRAMDisplayEpochTex[main.bank])
                {
                    main.generation = epoch.Serial;
                    main.replacement = S::Replacement::DisplayEpoch;
                }
            }
        }
        for (int y = ystart; y < yend; ++y)
        {
            const unsigned main = FinalPassConfig.uScreenSwap[y] ? 0 : 1;
            if (inputs[0].source == S::Source::Capture && !mainInputReplacesVRAMDisplay)
                inputs[0].capture = shadow->glBank[inputs[0].bank][y + binding.rowOffset].RelativeTo(y);
            else if (mainInputReplacesVRAMDisplay && inputs[0].source == S::Source::Capture)
            {
                const auto bank = inputs[0].bank;
                const auto event = mainInputTex == MainVRAMDisplayEpochTex[bank] ? shadow->glEpoch[bank] :
                                   mainInputTex == HighResDisplayCaptureFullTex[bank] ? shadow->glFull[bank] : 0;
                inputs[0].capture = VRAMDisplayAuthority::ProductRow(event, bank, y).RelativeTo(y);
            }
            if (inputs[0].source == S::Source::VRAM)
                inputs[0].replacement = !binding.packed && shadow->glAuxPending[y] ? S::Replacement::PendingGuest : S::Replacement::None;
            shadow->Select(phase, main, y, y + 1, inputs[0]);
            shadow->Select(phase, main ^ 1, y, y + 1, inputs[1]);
        }
    }
    FinalPassInvalidCaptureReseed = FinalPassInvalidCaptureReseed || invalidTrackedFeedbackReseed;
    glUniform1i(FPDecodeNativeAuxRGB555ULoc, decodeNativeAuxRGB555);
    const bool presentation = purpose == WholeSceneFinalPassPurpose::ScaledPresentation;
    // Only a full-colour movie input can bypass RGB6 expansion on its LCD.
    glUniform2i(FPFullColorInputULoc,
                FinalPassConfig.uDispModeA == 1 &&
                    ((fullColorMovie && mainInputReplacesVRAMDisplay && modeA == 2) ||
                     (presentation && MoviePlanes[0].bitmapColor)),
                FinalPassConfig.uDispModeB == 1 &&
                    presentation && MoviePlanes[1].bitmapColor);

    glBindBuffer(GL_UNIFORM_BUFFER, FPConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(FinalPassConfig), &FinalPassConfig);

    glBindBuffer(GL_ARRAY_BUFFER, FPVertexBufferID);
    glBindVertexArray(FPVertexArrayID);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);
}

void GLRenderer::RenderFinalPassToFramebuffer(int ystart,
                                              int yend,
                                              GLuint targetFB,
                                              int viewportW,
                                              int viewportH,
                                              int framebufferScale,
                                              GLuint mainInputTex,
                                              GLuint subInputTex,
                                              WholeSceneFinalPassPurpose purpose,
                                              bool mainInputReplacesVRAMDisplay, bool fullColorMovie)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFB);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, viewportW, viewportH);

    // TODO: adjust incoming vertices instead of doing this?
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * framebufferScale, viewportW, (yend-ystart) * framebufferScale);

    Aux0VRAMCap = -1;

    if (!GPU.ScreensEnabled)
    {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (auto* shadow = LCDRouteShadow::Current())
        {
            const auto phase = purpose == WholeSceneFinalPassPurpose::ScaledPresentation ?
                LCDRouteShadow::Phase::Presentation : LCDRouteShadow::Phase::Native;
            for (unsigned lcd = 0; lcd < 2; ++lcd)
                shadow->Select(phase, lcd, ystart, yend, {LCDRouteShadow::Source::Off});
        }
    }
    else
    {
        glUseProgram(FPShader);
        glUniform2i(FPMoviePlaneColorLoc, MoviePlanes[0].fullColor, MoviePlanes[1].fullColor);

        for (int i = 0; i < 2; ++i)
        {
            const auto &plane = MoviePlanes[i];
            const int mask = purpose == WholeSceneFinalPassPurpose::ScaledPresentation ? plane.mask : 0;
            glUniform4i(FPMoviePlaneLoc[i], mask, plane.top, plane.height, plane.firstSprite);
            if (!mask) continue;
            glActiveTexture(GL_TEXTURE3 + i);
            glBindTexture(GL_TEXTURE_2D, plane.texture);
            glActiveTexture(GL_TEXTURE5 + i);
            glBindTexture(GL_TEXTURE_2D, plane.meta);
            glActiveTexture(GL_TEXTURE7 + i);
            glBindTexture(GL_TEXTURE_2D_ARRAY, plane.obj);
        }
        glActiveTexture(GL_TEXTURE0);
        const u32 modeA = (DispCntA >> 16) & 0x3;
        auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
        auto* rendB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
        std::array<WholeScenePresentationTrace, 2> physicalPresentations = {};
        std::array<bool, 2> physicalPresentationValid = {};
        const auto shouldUseOutputPlan = [&](const GLRenderer2D* renderer)
        {
            if (!renderer || purpose == WholeSceneFinalPassPurpose::NativeFallback)
                return false;
            const bool physicalPlan =
                renderer->WholeScenePlan.SelectedPath ==
                WholeSceneRenderPath::PhysicalFinalPostprocessInput;
            return physicalPlan
                ? purpose == WholeSceneFinalPassPurpose::PhysicalNativeInput
                : purpose == WholeSceneFinalPassPurpose::ScaledPresentation;
        };
        const auto configureMasterBrightness =
            [&](GLRenderer2D* renderer,
                u16 legacyState,
                u32& mode,
                u32& factor)
        {
            const bool useOutputPlan = shouldUseOutputPlan(renderer);
            const WholeSceneOutputTransform* transform = nullptr;
            WholeSceneOutputTransformKind transformKind =
                WholeSceneOutputTransformKind::None;
            if (useOutputPlan)
            {
                transform = ResolveWholeSceneOutputTransformForExecution(
                    renderer->WholeScenePlan,
                    WholeSceneOutputTransformKind::PhysicalPresentationBrightness,
                    ystart,
                    yend);
                if (transform)
                    transformKind =
                        WholeSceneOutputTransformKind::PhysicalPresentationBrightness;
                else
                {
                    transform = ResolveWholeSceneOutputTransformForExecution(
                        renderer->WholeScenePlan,
                        WholeSceneOutputTransformKind::MasterBrightness,
                        ystart,
                        yend);
                    if (transform)
                        transformKind = WholeSceneOutputTransformKind::MasterBrightness;
                }
            }
            // Enhanced/physical-plan presentations have one brightness owner:
            // an active transform must come from the plan. Native fallback and
            // paths without an applicable plan retain the renderer register.
            const u16 state = useOutputPlan
                ? (transform ? static_cast<u16>(transform->State) : 0)
                : legacyState;
            mode = (state >> 14) & 0x3u;
            factor = std::min<u32>(state & 0x1Fu, 16u);

            if (transformKind ==
                WholeSceneOutputTransformKind::PhysicalPresentationBrightness)
            {
                MarkWholeSceneOutputTransformPlanExecuted(
                    renderer->WholeScenePlan,
                    renderer->WholeSceneExecutionTrace,
                    transformKind,
                    ystart,
                    yend,
                    transform->State,
                    transform->AuxState);
                WholeSceneOutputTransformObservation observation = {};
                observation.Kind = transformKind;
                observation.YStart = ystart;
                observation.YEnd = yend;
                observation.State = transform->State;
                observation.AuxState = transform->AuxState;
                observation.Target = transform->Target;
                observation.PlanApplied = true;
                ObserveWholeSceneOutputTransform(
                    renderer->WholeScenePlan,
                    renderer->WholeSceneExecutionTrace,
                    observation);
            }
            return transform != nullptr;
        };

        FinalPassConfig.uScaleFactor = ScaleFactor;
        FinalPassConfig.uDispModeB = (DispCntB >> 16) & 0x1;
        const bool mainBrightnessOwnedByPlan =
            configureMasterBrightness(rendA,
                                      MasterBrightnessA,
                                      FinalPassConfig.uBrightModeA,
                                      FinalPassConfig.uBrightFactorA);
        const bool subBrightnessOwnedByPlan =
            configureMasterBrightness(rendB,
                                      MasterBrightnessB,
                                      FinalPassConfig.uBrightModeB,
                                      FinalPassConfig.uBrightFactorB);

        const auto outputPlanCompletedBrightness =
            [&](const GLRenderer2D* renderer, u16 masterBrightness)
        {
            // The native fallback renders a new image from native inputs, not
            // the preceding scaled final-pass output. That pass may already
            // have marked brightness executed on the shared plan; it does not
            // mean brightness is baked into the fallback's source pixels.
            return purpose != WholeSceneFinalPassPurpose::NativeFallback &&
                   renderer &&
                   IsWholeSceneOutputTransformPlanExecuted(
                       renderer->WholeScenePlan,
                       renderer->WholeSceneExecutionTrace,
                       WholeSceneOutputTransformKind::MasterBrightness,
                       ystart,
                       yend,
                       masterBrightness,
                       CapturePresentation::PackedMaster(masterBrightness));
        };

        const bool mainInputBrightnessCompletedByPlan =
            outputPlanCompletedBrightness(rendA, MasterBrightnessA);
        const bool mainInputBrightnessAlreadyApplied =
            mainInputBrightnessCompletedByPlan;
        if (mainInputBrightnessAlreadyApplied)
        {
            FinalPassConfig.uBrightModeA = 0;
            FinalPassConfig.uBrightFactorA = 0;
        }

        const bool subInputBrightnessCompletedByPlan =
            outputPlanCompletedBrightness(rendB, MasterBrightnessB);
        const bool subInputBrightnessAlreadyApplied =
            subInputBrightnessCompletedByPlan;
        if (subInputBrightnessAlreadyApplied)
        {
            FinalPassConfig.uBrightModeB = 0;
            FinalPassConfig.uBrightFactorB = 0;
        }

        bool screenSwap = GPU.ScreenSwap;
        const bool routeUniform =
            GetFinalPassScreenSwapForRange(ystart, yend, screenSwap);
        auto physicalTarget = [&](u32 engine)
        {
            if (!routeUniform)
                return WholeScenePhysicalTarget::Mixed;
            return engine == (screenSwap ? 1u : 0u)
                ? WholeScenePhysicalTarget::Bottom
                : WholeScenePhysicalTarget::Top;
        };
        auto shouldObservePresentation = [&](const GLRenderer2D* renderer)
        {
            return shouldUseOutputPlan(renderer);
        };
        auto observePresentation = [&](GLRenderer2D* renderer,
                                       u32 engine,
                                       u32 displayMode,
                                       u16 masterBrightness,
                                       bool brightnessAlreadyApplied,
                                       u32 finalBrightnessMode,
                                       u32 finalBrightnessFactor,
                                       bool brightnessOwnedByPlan,
                                       bool brightnessPreappliedByPlan,
                                       bool vramReplacement)
        {
            if (!renderer || engine >= physicalPresentations.size())
                return;

            WholeScenePresentationTrace presentation = {};
            presentation.Observed = true;
            presentation.Purpose = purpose;
            presentation.YStart = ystart;
            presentation.YEnd = yend;
            presentation.DisplayMode = displayMode;
            presentation.VRAMDisplayReplacement = vramReplacement;
            presentation.MasterBrightnessAlreadyApplied = brightnessAlreadyApplied;
            presentation.MasterBrightnessAppliedInFinalPass =
                (finalBrightnessMode == 1 || finalBrightnessMode == 2) &&
                finalBrightnessFactor > 0;
            presentation.MasterBrightnessExecutedByPlan =
                brightnessPreappliedByPlan ||
                (presentation.MasterBrightnessAppliedInFinalPass &&
                 brightnessOwnedByPlan);
            presentation.PhysicalTarget = physicalTarget(engine);
            physicalPresentations[engine] = presentation;
            physicalPresentationValid[engine] = true;
            if (shouldObservePresentation(renderer))
            {
                ObserveWholeScenePresentation(
                    renderer->WholeScenePlan,
                    renderer->WholeSceneExecutionTrace,
                    presentation,
                    masterBrightness);
            }
        };

        observePresentation(rendA,
                            0,
                            modeA,
                            MasterBrightnessA,
                            mainInputBrightnessAlreadyApplied,
                            FinalPassConfig.uBrightModeA,
                            FinalPassConfig.uBrightFactorA,
                            mainBrightnessOwnedByPlan,
                            mainInputBrightnessCompletedByPlan,
                            mainInputReplacesVRAMDisplay);
        observePresentation(rendB,
                            1,
                            (DispCntB >> 16) & 0x1u,
                            MasterBrightnessB,
                            subInputBrightnessAlreadyApplied,
                            FinalPassConfig.uBrightModeB,
                            FinalPassConfig.uBrightFactorB,
                            subBrightnessOwnedByPlan,
                            subInputBrightnessCompletedByPlan,
                            false);

        const auto useMainImage = [mainInputReplacesVRAMDisplay](const DisplayCaptureBinding& row)
        {
            return mainInputReplacesVRAMDisplay && row.acceptsScreenImage;
        };
        if (AuxUsageMask)
        {
            glBindTexture(GL_TEXTURE_2D_ARRAY, AuxInputTex);
            if (modeA == 2 && std::any_of(DisplayCaptureRows.begin() + ystart, DisplayCaptureRows.begin() + yend,
                [&](const auto& binding) { return binding.allocation < 0 && !useMainImage(binding); }))
            {
                glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 256, 256, 1, GL_RGBA,
                                GL_UNSIGNED_SHORT_1_5_5_5_REV, AuxInputBuffer[0]);
            }
            if (AuxUsageMask & (1<<1))
            {
                glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 1, 256, 192, 1, GL_RGBA,
                                GL_UNSIGNED_SHORT_1_5_5_5_REV, AuxInputBuffer[1]);
            }
        }

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, mainInputTex);

        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, subInputTex);

        glActiveTexture(GL_TEXTURE2);
        // Brightness ownership belongs to the original composition range.
        // Split only texture binding and rasterization at capture boundaries.
        for (int first = ystart; first < yend;)
        {
            const auto binding = modeA == 2 ? DisplayCaptureRows[first] : DisplayCaptureBinding{};
            const bool useMain = useMainImage(binding);
            int end = yend;
            if (modeA == 2)
            {
                end = first + 1;
                while (end < yend && useMainImage(DisplayCaptureRows[end]) == useMain &&
                       (useMain || DisplayCaptureRows[end].SameTextureRows(binding))) ++end;
            }
            glScissor(0, first * framebufferScale, viewportW, (end - first) * framebufferScale);
            DrawFinalPassRange(first, end, modeA, mainInputTex, purpose, useMain,
                               mainInputBrightnessAlreadyApplied, subInputBrightnessAlreadyApplied, binding, fullColorMovie);
            first = end;
        }

        const bool recordsPhysicalOutput =
            purpose == WholeSceneFinalPassPurpose::ScaledPresentation;
        const bool terminalPresentation =
            recordsPhysicalOutput && !PhysicalFinalUpscale;
        const bool mixedPhysicalRoute =
            physicalPresentationValid[0] &&
            physicalPresentations[0].PhysicalTarget ==
                WholeScenePhysicalTarget::Mixed;
        if (recordsPhysicalOutput && mixedPhysicalRoute)
        {
            RecordMixedPhysicalPresentation(purpose,
                                            ystart,
                                            yend,
                                            terminalPresentation);
        }
        else if (recordsPhysicalOutput && physicalPresentationValid[0])
        {
            RecordPhysicalPresentation(
                rendA,
                WholeScenePhysicalSourceEngine::EngineA,
                physicalPresentations[0],
                terminalPresentation);
        }
        if (recordsPhysicalOutput && !mixedPhysicalRoute &&
            physicalPresentationValid[1])
        {
            RecordPhysicalPresentation(
                rendB,
                WholeScenePhysicalSourceEngine::EngineB,
                physicalPresentations[1],
                terminalPresentation);
        }
    }

    glDisable(GL_SCISSOR_TEST);
}

bool GLRenderer::PresentCrossfade(int layer, const CaptureCrossfade::Blend& blend)
{
    if (blend.First)
    {
        if (!CrossfadeShader)
        {
            const std::string fragment = std::string("#version 140\n") + CaptureCrossfade::Shader + R"(
uniform sampler2D pictureA, pictureB;
uniform uvec4 cuts;
uniform uvec2 weights;
out vec4 oColor;
void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    uvec3 a = uvec3(round(texelFetch(pictureA, p, 0).rgb * 255.0));
    uvec3 b = uvec3(round(texelFetch(pictureB, p, 0).rgb * 255.0));
    oColor = vec4(vec3(crossfade(a, b, uvec2(p), cuts, weights)) / 255.0, 1.0);
}
)";
            if (!OpenGL::CompileVertexFragmentProgram(CrossfadeShader, kCaptureDownscaleVS, fragment.c_str(),
                "CaptureCrossfade", {{"vPosition", 0}}, {{"oColor", 0}})) return false;
            glUseProgram(CrossfadeShader);
            glUniform1i(glGetUniformLocation(CrossfadeShader, "pictureA"), 0);
            glUniform1i(glGetUniformLocation(CrossfadeShader, "pictureB"), 1);
        }
        if (!CrossfadeTex[0]) glGenTextures(2, CrossfadeTex);

        // Preserve the last intact LCD, and filter the other endpoint once.
        glActiveTexture(GL_TEXTURE0);
        for (auto tex : CrossfadeTex)
        {
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParams(GL_TEXTURE_2D, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            GLint width = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
            if (width != ScreenW) return false;
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, FPOutputFB[BackBuffer ^ 1]);
        glReadBuffer(GL_COLOR_ATTACHMENT0 + layer);
        glBindTexture(GL_TEXTURE_2D, CrossfadeTex[0]);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, ScreenW, ScreenH);
        std::vector<u32> pixels(CaptureCrossfade::Pixels);
        Crossfade.WriteBitmap(pixels.data(), false);
        glBindTexture(GL_TEXTURE_2D, PhysicalFinalNativeTex[layer]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        static_cast<GLRenderer2D*>(Rend2D_A.get())->RenderNativeFinalUpscaleToTexture(
            PhysicalFinalNativeTex[layer], CrossfadeTex[1]);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, PhysicalFinalOutputLayerFB[layer]);
    glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, FPOutputTex[BackBuffer], 0, layer);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0, 0, ScreenW, ScreenH);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glUseProgram(CrossfadeShader);
    glUniform4ui(Uniforms.Get(CrossfadeShader, "cuts"), blend.Cuts[0], blend.Cuts[1], blend.Cuts[2], ScaleFactor);
    glUniform2ui(Uniforms.Get(CrossfadeShader, "weights"), blend.Initial, blend.Alternate);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, CrossfadeTex[0]);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, CrossfadeTex[1]);
    glBindVertexArray(RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    return true;
}

void GLRenderer::RenderMainVRAMDisplayNativeFallbackUpscale(int backbuf, int ystart, int yend)
{
    auto* scaler = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    if (!scaler)
        return;

    const int y0 = std::max(0, std::min(192, ystart));
    const int y1 = std::max(y0, std::min(192, yend));
    if (y0 >= y1)
        return;

    bool mainBottom = IsEngineRoutedToFinalBottom(0, y0, y1);
    const int layer = mainBottom ? 1 : 0;

    RenderFinalPassToFramebuffer(ystart, yend,
                                 NativeFPOutputFB[backbuf],
                                 256, 192, 1,
                                 OutputTex2D[0],
                                 OutputTex2D[1],
                                 WholeSceneFinalPassPurpose::NativeFallback);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, NativeFPOutputLayerReadFB[layer]);
    glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                              NativeFPOutputTex[backbuf], 0, layer);
    glReadBuffer(GL_COLOR_ATTACHMENT0);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, PhysicalFinalNativeFB[layer]);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glBlitFramebuffer(0, y0, 256, y1,
                      0, y0, 256, y1,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);

    scaler->RenderNativeFinalUpscaleToTexture(PhysicalFinalNativeTex[layer],
                                              PhysicalFinalScaledTex[layer]);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, PhysicalFinalScaledFB[layer]);
    glReadBuffer(GL_COLOR_ATTACHMENT0);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, PhysicalFinalOutputLayerFB[layer]);
    glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                              FPOutputTex[backbuf], 0, layer);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glBlitFramebuffer(0, y0 * ScaleFactor, ScreenW, y1 * ScaleFactor,
                      0, y0 * ScaleFactor, ScreenW, y1 * ScaleFactor,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);

    if (auto* shadow = LCDRouteShadow::Current())
        shadow->ForwardNative(layer, y0, y1);
    WholeScenePresentationTrace presentation = {};
    presentation.Observed = true;
    presentation.Purpose = WholeSceneFinalPassPurpose::NativeFallback;
    presentation.YStart = y0;
    presentation.YEnd = y1;
    presentation.DisplayMode = (DispCntA >> 16) & 0x3u;
    presentation.PhysicalTarget = mainBottom
        ? WholeScenePhysicalTarget::Bottom
        : WholeScenePhysicalTarget::Top;
    RecordPhysicalPresentation(
        scaler,
        WholeScenePhysicalSourceEngine::EngineA,
        presentation,
        !PhysicalFinalUpscale);
}

bool GLRenderer::CanRenderPhysicalFinalUpscaleForRange(int ystart, int yend) const
{
    if (!PhysicalFinalUpscale)
        return false;

    auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    auto* rendB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
    if (!rendA || !rendB)
        return false;

    auto rendererHasPhysicalFinalInputForRange = [](const GLRenderer2D* renderer)
    {
        return renderer->PreparedPresentation.Path == GLRenderer2D::WholeSceneRenderPath::PhysicalFinalPostprocessInput &&
               renderer->PreparedPresentation.PhysicalFinalNativeInputValid;
    };

    const u32 dispModeA = (DispCntA >> 16) & 0x3u;
    const u32 dispModeB = (DispCntB >> 16) & 0x1u;
    const bool mainNeedsEngineInput = dispModeA == 1;
    const bool subNeedsEngineInput = dispModeB != 0;

    return (!mainNeedsEngineInput || rendererHasPhysicalFinalInputForRange(rendA)) &&
           (!subNeedsEngineInput || rendererHasPhysicalFinalInputForRange(rendB));
}

bool GLRenderer::CanUpscaleMainVRAMDisplayNativeFallbackForRange(int ystart, int yend) const
{
    if (ScaleFactor <= 1 ||
        ystart > 0 ||
        yend < 192 ||
        ((DispCntA >> 16) & 0x3u) != 2)
    {
        return false;
    }

    bool screenSwap = GPU.ScreenSwap;
    if (!GetFinalPassScreenSwapForRange(ystart, yend, screenSwap))
        return false;

    const auto* rendA = dynamic_cast<const GLRenderer2D*>(Rend2D_A.get());
    return rendA &&
           rendA->WholeSceneScaleRequested &&
           rendA->WholeSceneScaleCaptureBacked &&
           rendA->CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
}

void GLRenderer::RecordPhysicalPresentation(
    const GLRenderer2D* renderer,
    WholeScenePhysicalSourceEngine sourceEngine,
    const WholeScenePresentationTrace& presentation,
    bool completionValid)
{
    if (!renderer)
        return;

    const auto record = BuildWholeScenePhysicalPresentationRecord(
        renderer->WholeScenePlan,
        renderer->WholeSceneExecutionTrace,
        presentation,
        sourceEngine,
        ++PhysicalPresentationSequence,
        PhysicalPresentationFrame,
        completionValid);
    RecordWholeScenePhysicalPresentation(PhysicalPresentationLedger, record);
}

void GLRenderer::RecordMixedPhysicalPresentation(
    WholeSceneFinalPassPurpose purpose,
    int ystart,
    int yend,
    bool completionValid)
{
    PhysicalPresentationLedger.MixedTargetCount++;
    const auto recordTarget = [&](WholeScenePhysicalTarget target)
    {
        WholeScenePhysicalPresentationRecord record = {};
        record.Valid = ystart >= 0 && yend > ystart && yend <= 192;
        record.CompletionValid = record.Valid && completionValid;
        record.Sequence = ++PhysicalPresentationSequence;
        record.Frame = PhysicalPresentationFrame;
        record.YStart = ystart;
        record.YEnd = yend;
        record.Target = target;
        record.SourceEngine = WholeScenePhysicalSourceEngine::Mixed;
        record.Purpose = purpose;
        RecordWholeScenePhysicalPresentation(PhysicalPresentationLedger,
                                             record);
    };
    recordTarget(WholeScenePhysicalTarget::Top);
    recordTarget(WholeScenePhysicalTarget::Bottom);
}

void GLRenderer::RecordPhysicalPostprocessPresentation(bool completionValid)
{
    auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    auto* rendB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
    bool screenSwap = GPU.ScreenSwap;
    const bool routeUniform = GetFinalPassScreenSwapForRange(0, 192, screenSwap);
    const auto targetForEngine = [&](u32 engine)
    {
        if (!routeUniform)
            return WholeScenePhysicalTarget::Mixed;
        return engine == (screenSwap ? 1u : 0u)
            ? WholeScenePhysicalTarget::Bottom
            : WholeScenePhysicalTarget::Top;
    };
    if (!routeUniform)
    {
        RecordMixedPhysicalPresentation(
            WholeSceneFinalPassPurpose::PhysicalPostprocessOutput,
            0,
            192,
            completionValid);
        return;
    }
    const auto record = [&](GLRenderer2D* renderer,
                            u32 engine,
                            u32 displayMode,
                            WholeScenePhysicalSourceEngine sourceEngine)
    {
        WholeScenePresentationTrace presentation = {};
        presentation.Observed = renderer != nullptr;
        presentation.Purpose =
            WholeSceneFinalPassPurpose::PhysicalPostprocessOutput;
        presentation.YStart = 0;
        presentation.YEnd = 192;
        presentation.DisplayMode = displayMode;
        presentation.PhysicalTarget = targetForEngine(engine);
        RecordPhysicalPresentation(renderer,
                                   sourceEngine,
                                   presentation,
                                   completionValid);
    };

    record(rendA,
           0,
           (DispCntA >> 16) & 0x3u,
           WholeScenePhysicalSourceEngine::EngineA);
    record(rendB,
           1,
           (DispCntB >> 16) & 0x1u,
           WholeScenePhysicalSourceEngine::EngineB);
}

// Only bypass a whole, still pending engine. With a split frame or any
// uncertainty about ownership, use the ordinary per-pixel movie mask.
bool GLRenderer::PrepareOpaqueMovie(GLRenderer2D& renderer)
{
    if (LastLine || GPU.CaptureEnable || !GPU.ScreensEnabled || WideMelon::Enabled() ||
        !renderer.UnitEnabled || renderer.ForcedBlank) return false;
    const unsigned i = renderer.GPU2D.Num;
    const u32 display = renderer.GPU2D.DispCnt;
    if (renderer.DispCnt != display) return false;
    const u32 mode = (display >> 16) & 3;
    if (!i && mode == 2)
    {
        const auto picture = Movies->Detector.Display(GPU, (display >> 18) & 3);
        if (!picture.pixels) return false;
        const GLuint texture = Movies->Display(picture, GPU.NDS.NumFrames, -1, false, "display");
        OpaqueMovies[i] = {texture, picture.rgba888 != nullptr};
        return texture != 0;
    }
    if (mode != 1 || renderer.NumSprites || (display & 0xe000)) return false;
    for (unsigned bank = 0; bank < 4; ++bank)
    {
        u32 base;
        const auto candidate = Movies->Detector.Converted(GPU, bank, base);
        if (!candidate.pixels || candidate.height != 192) continue;
        int top = 0, sprite = 0;
        const int mask = renderer.MoviePlane(bank, base, 192, 0, 192, top, sprite);
        if ((mask != 4 && mask != 8) || top) continue;
        const int layer = mask == 4 ? 2 : 3;
        const auto& bitmap = renderer.LayerConfig.uBGConfig[layer];
        if (bitmap.Type != 5) return false; // Exclude capture-backed bitmaps.
        const auto& snapshot = renderer.BGVRAMUploadCache;
        const auto& bytes = snapshot.UploadedBytes();
        for (int y = 0; y < 192; ++y)
        {
            const auto& row = renderer.ScanlineConfig.uScanline[y];
            if (row.BGPrio[layer] >= 4 || row.WinMask || (row.OBJWindowEnabled & 1) ||
                (row.BlendEffect && (row.BlendCnt & mask))) return false;
            const u32 address = bitmap.MapOffset + (row.BGOffset[layer][1] >> 8) * 512;
            if (!snapshot.IsUploaded(address) ||
                !MovieCoverage::OpaqueRow(bytes.data(), bytes.size(), address)) return false;
            for (int j = 0; j < 4; ++j)
            {
                if (j == layer || row.BGPrio[j] >= 4) continue;
                const auto& bg = renderer.LayerConfig.uBGConfig[j];
                const TiledBGSourceLayout layout {bg.Size[0], bg.Size[1], bg.Type, bg.PalOffset,
                                                  bg.TileOffset, bg.MapOffset, bg.Clamp};
                if ((j == 0 && row.Enable3D) || !MovieCoverage::EmptyTextRow(
                        bytes.data(), bytes.size(), layout, row.BGOffset[j][1], &snapshot)) return false;
            }
        }
        const auto picture = Movies->Detector.Present(GPU, i, bank);
        if (!picture.pixels) return false;
        const GLuint texture = Movies->Display(picture, GPU.NDS.NumFrames, 4, i != 0, i ? "bg-b" : "bg-a");
        OpaqueMovies[i] = {texture, picture.rgba888 != nullptr};
        return texture != 0;
    }
    return false;
}

void GLRenderer::RenderScreen(int ystart, int yend)
{
    const auto phaseStart = std::chrono::steady_clock::now();

    const int backbuf = BackBuffer;
    auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    auto* rendB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
    PhysicalFinalNativeInputValid[0] = rendA && rendA->PreparedPresentation.PhysicalFinalNativeInputValid;
    PhysicalFinalNativeInputValid[1] = rendB && rendB->PreparedPresentation.PhysicalFinalNativeInputValid;
    PhysicalFinalNativeInputPath[0] = rendA ? static_cast<int>(rendA->PreparedPresentation.Path) : 0;
    PhysicalFinalNativeInputPath[1] = rendB ? static_cast<int>(rendB->PreparedPresentation.Path) : 0;

    if (CanRenderPhysicalFinalUpscaleForRange(ystart, yend))
    {
        const GLuint nativeMainInput =
            PhysicalFinalNativeInputValid[0] ?
                (rendA->CopiedBitmapNativePresentationValid ?
                    rendA->CopiedBitmapNativePresentationTex : rendA->NativeOutputTex) : OutputTex2D[0];
        const GLuint nativeSubInput =
            PhysicalFinalNativeInputValid[1] ?
                (rendB->CopiedBitmapNativePresentationValid ?
                    rendB->CopiedBitmapNativePresentationTex : rendB->NativeOutputTex) : OutputTex2D[1];
        RenderFinalPassToFramebuffer(ystart, yend,
                                     NativeFPOutputFB[backbuf],
                                     256, 192, 1,
                                     nativeMainInput,
                                     nativeSubInput,
                                     WholeSceneFinalPassPurpose::PhysicalNativeInput);

        const int y0 = std::max(0, std::min(192, ystart));
        const int y1 = std::max(y0, std::min(192, yend));
        for (int y = y0; y < y1; y++)
        {
            if (!PhysicalFinalNativeRowValid[y])
            {
                PhysicalFinalNativeRowValid[y] = true;
                PhysicalFinalNativeValidRows++;
            }
        }
    }

    // Keep the existing per-engine scaled final pass populated. Display capture
    // and non-postprocess fallbacks still depend on OutputTex2D semantics.
    GLuint scaledMainInput = ShadedCompositeReady ? ShadedCompositeTex : OutputTex2D[0];
    GLuint scaledSubInput = OutputTex2D[1];
    for (auto &p : MoviePlanes) p = {};
    if (Movies && !GPU.CaptureEnable)
    {
        for (int i = 0; i < 2; ++i)
        {
            auto *renderer = i ? rendB : rendA;
            const auto &engine = i ? GPU.GPU2D_B : GPU.GPU2D_A;
            if (!renderer || ((engine.DispCnt >> 16) & 3) != 1) continue;
            auto &plane = MoviePlanes[i];
            if (OpaqueMovies[i].Texture)
            {
                (i ? scaledSubInput : scaledMainInput) = OpaqueMovies[i].Texture;
                plane.bitmapColor = OpaqueMovies[i].FullColor;
                continue;
            }
            for (unsigned b = 0; b < 4; ++b)
            {
                u32 base;
                const auto candidate = Movies->Detector.Converted(GPU, b, base);
                if (!candidate.pixels) continue;
                int top = 0, firstSprite = 0;
                const int mask = renderer->MoviePlane(b, base, candidate.height, ystart, yend, top, firstSprite);
                if (!mask) continue;
                auto p = Movies->Detector.Present(GPU, i, b);
                const char *route = mask == 16 ? (i ? "obj-b" : "obj-a") : (i ? "bg-b" : "bg-a");
                const GLuint tex = Movies->Display(p, GPU.NDS.NumFrames, 4, i != 0, route);
                if (!tex) continue;
                // The native compositor identifies the winning layer and any local effect.
                // Only presentation samples this mask; guest capture keeps its ordinary input.
                const int last = renderer->LastSpriteLine;
                renderer->LastSpriteLine = ystart;
                renderer->DoRenderSpritesNative(yend);
                renderer->LastSpriteLine = last;
                renderer->RenderNativePrepass(ystart, yend, true);
                plane = {tex, renderer->MovieMetaTex, renderer->NativeOBJLayerTex, mask, top, int(p.height), firstSprite, p.rgba888 != nullptr};
                break;
            }
            if (plane.mask) continue;
            if (!renderer || (engine.DispCnt & 0x30f07) != 0x10803) continue;
            u32 bank;
            const auto picture = Movies->Detector.Bitmap(GPU, i, bank);
            if (!picture.pixels || renderer->MovieBitmapBank(ystart, yend) != int(bank)) continue;
            if (const GLuint texture = Movies->Display(picture, GPU.NDS.NumFrames, bank, i != 0))
            {
                (i ? scaledSubInput : scaledMainInput) = texture;
                plane.bitmapColor = picture.rgba888 != nullptr;
            }
        }
    }
    bool scaledMainInputReplacesVRAMDisplay = false;
    int scaledMainVRAMDisplayBank = -1;
    bool movieDisplayed = false;
    bool fullColorMovie = false;
    ResetFinalVRAMDisplayTrace(FinalVRAMDisplayRenderTrace, -1);
    if (((DispCntA >> 16) & 0x3) == 2)
    {
        const u32 displayBank = (DispCntA >> 18) & 0x3;
        ResetFinalVRAMDisplayTrace(FinalVRAMDisplayRenderTrace,
                                   static_cast<int>(displayBank));

        GLuint replacementTex = 0;
        int replacementRejectReason = 0;
        bool replacementUsedEpoch = false;
        if (OpaqueMovies[0].Texture)
        {
            scaledMainInput = OpaqueMovies[0].Texture;
            fullColorMovie = OpaqueMovies[0].FullColor;
            scaledMainInputReplacesVRAMDisplay = movieDisplayed = true;
        }
        else if (Movies) {
            auto picture = Movies->Detector.Display(GPU, displayBank);
            int source = -1;
            if (!picture.pixels)
            {
                u32 base;
                auto p = Movies->Detector.Converted(GPU, displayBank, base);
                if (p.pixels && !base && p.height == 192)
                {
                    picture = Movies->Detector.Present(GPU, 0, displayBank);
                    source = 4;
                }
            }
            if (picture.pixels) {
                if (GLuint texture = Movies->Display(picture, GPU.NDS.NumFrames, source, false, "display")) {
                    scaledMainInput = texture;
                    fullColorMovie = picture.rgba888 != nullptr;
                    scaledMainInputReplacesVRAMDisplay = movieDisplayed = true;
                }
            }
        }
        if (!movieDisplayed && CanUseMainVRAMDisplayHighResCaptureReplacement(displayBank,
                                                           &replacementTex,
                                                           &replacementRejectReason,
                                                           &replacementUsedEpoch,
                                                           &FinalVRAMDisplayRenderTrace))
        {
            scaledMainInput = replacementTex;
            scaledMainInputReplacesVRAMDisplay = true;
            scaledMainVRAMDisplayBank = static_cast<int>(displayBank);
            MainVRAMDisplayReplacementActiveThisFrame = true;
            RecordFinalVRAMDisplayTraceAccepted(displayBank,
                                                replacementTex,
                                                replacementUsedEpoch);
        }
        else if (!movieDisplayed)
        {
            RecordFinalVRAMDisplayTraceRejected(replacementRejectReason);
        }
    }
    else
    {
        RecordFinalVRAMDisplayTraceRejected(1);
    }

    RenderFinalPassToFramebuffer(ystart, yend,
                                 FPOutputFB[backbuf],
                                 ScreenW, ScreenH, ScaleFactor,
                                 scaledMainInput,
                                 scaledSubInput,
                                 WholeSceneFinalPassPurpose::ScaledPresentation,
                                 scaledMainInputReplacesVRAMDisplay, fullColorMovie);
    bool blended = false;
    // Both endpoints use the original LCD extent. RenderWideWings
    // composes the margins from the finished picture below.
    if (Crossfade.Watching())
    {
        const u32 bank = (DispCntA >> 18) & 3;
        bool swap = false;
        if (!movieDisplayed && GPU.ScreensEnabled && !GPU.CaptureEnable &&
            !CapturePresentation::MasterActive(MasterBrightnessA) &&
            CanUpscaleMainVRAMDisplayNativeFallbackForRange(ystart, yend) &&
            GetFinalPassScreenSwapForRange(ystart, yend, swap) &&
            std::all_of(DisplayCaptureRows.begin(), DisplayCaptureRows.end(),
                [](const auto& row) { return row.acceptsScreenImage; }))
        {
            const int layer = swap ? 0 : 1;
            if (std::all_of(DisplayCaptureRows.begin(), DisplayCaptureRows.end(),
                [bank](const auto& row) { return row.allocation == int(bank * 4); }))
                Crossfade.Displayed(bank, layer);
            else if (Crossfade.Armed() && !scaledMainInputReplacesVRAMDisplay &&
                     std::all_of(DisplayCaptureRows.begin(), DisplayCaptureRows.end(),
                         [](const auto& row) { return row.allocation < 0; }))
            {
                auto plan = Crossfade.Observe(bank, layer, [&](int y) { return AuxInputBuffer[0] + y*256; },
                                              GPU.NDS.MainRAM, GPU.NDS.MainRAMMask + 1);
                if (plan)
                {
                    blended = PresentCrossfade(layer, *plan);
                    if (!blended) Crossfade.Reset();
                }
            }
            else if (Crossfade.Displaying()) Crossfade.Reset();
        }
        else if (Crossfade.Displaying()) Crossfade.Reset();
    }
    if (scaledMainInputReplacesVRAMDisplay &&
        scaledMainVRAMDisplayBank >= 0 &&
        scaledMainVRAMDisplayBank < 4)
    {
        const auto& epoch = MainVRAMDisplayEpoch[scaledMainVRAMDisplayBank];
        if (epoch.HasDirtyRows && epoch.DirtyYStart < epoch.DirtyYEnd)
            RenderMainVRAMDisplayNativeFallbackUpscale(backbuf, epoch.DirtyYStart, epoch.DirtyYEnd);
    }
    else if (!blended && !movieDisplayed && CanUpscaleMainVRAMDisplayNativeFallbackForRange(ystart, yend))
    {
        RenderMainVRAMDisplayNativeFallbackUpscale(backbuf, ystart, yend);
    }

    RenderWideWings(ystart, yend);
    AddWholeScenePhaseTiming(WholeSceneFrameTiming.RenderScreen, ElapsedUS(phaseStart));
}

bool GLRenderer::RenderPhysicalFinalUpscale()
{
    PhysicalFinalPostprocessApplied = false;
    PhysicalFinalPostprocessRejectReason = 0;

    if (!PhysicalFinalUpscale)
    {
        PhysicalFinalPostprocessRejectReason = 1;
        return false;
    }
    if (PhysicalFinalNativeValidRows < 192)
    {
        PhysicalFinalPostprocessRejectReason = 2;
        return false;
    }

    auto* scaler = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    if (!scaler)
    {
        PhysicalFinalPostprocessRejectReason = 3;
        return false;
    }

    const int backbuf = BackBuffer;
    for (int layer = 0; layer < 2; layer++)
    {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, NativeFPOutputLayerReadFB[layer]);
        glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                  NativeFPOutputTex[backbuf], 0, layer);
        glReadBuffer(GL_COLOR_ATTACHMENT0);

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, PhysicalFinalNativeFB[layer]);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);

        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_FALSE);

        glBlitFramebuffer(0, 0, 256, 192,
                          0, 0, 256, 192,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);

        scaler->RenderNativeFinalUpscaleToTexture(PhysicalFinalNativeTex[layer],
                                                  PhysicalFinalScaledTex[layer]);

        glBindFramebuffer(GL_READ_FRAMEBUFFER, PhysicalFinalScaledFB[layer]);
        glReadBuffer(GL_COLOR_ATTACHMENT0);

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, PhysicalFinalOutputLayerFB[layer]);
        glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                  FPOutputTex[backbuf], 0, layer);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);

        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_FALSE);

        glBlitFramebuffer(0, 0, ScreenW, ScreenH,
                          0, 0, ScreenW, ScreenH,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (auto* shadow = LCDRouteShadow::Current())
        for (unsigned lcd = 0; lcd < 2; ++lcd) shadow->ForwardNative(lcd, 0, 192);
    PhysicalFinalPostprocessApplied = true;
    return true;
}

void GLRenderer::VBlank()
{
    const auto phaseStart = std::chrono::steady_clock::now();

    ShadedCompositeReady = false;
    Rend2D_A->VBlank();
    Rend2D_B->VBlank();

    RenderScreen(LastLine, 192);
    ShadedCompositeReady = false;
    for (auto& movie : OpaqueMovies) movie = {};

    if (GPU.CaptureEnable)
        DoCapture(LastCapLine, 192);

    RenderPhysicalFinalUpscale();
    CopyWideCenter();
    if (PhysicalFinalUpscale)
        RecordPhysicalPostprocessPresentation(PhysicalFinalPostprocessApplied);

    LastLine = 0;
    LastCapLine = 0;
    AddWholeScenePhaseTiming(WholeSceneFrameTiming.VBlank, ElapsedUS(phaseStart));
}

void GLRenderer::VBlankEnd()
{
    const auto phaseStart = std::chrono::steady_clock::now();
    AuxUsageMask = 0;
    DisplayCaptureRows.fill({});
    AddWholeScenePhaseTiming(WholeSceneFrameTiming.VBlankEnd, ElapsedUS(phaseStart));
}


void GLRenderer::DoCapture(int ystart, int yend)
{
    const auto phaseStart = std::chrono::steady_clock::now();

    u32 dispcnt = DispCntA;
    u32 capcnt = CaptureCnt;
    const auto layout = DisplayCaptureLayout::Decode(capcnt);
    const auto sources = DisplayCaptureLayout::DecodeSources(capcnt);
    const u32 srcA = sources.Direct3D;
    const u32 srcB = sources.FIFO;
    const u32 srcBblock = (dispcnt >> 18) & 0x3;
    const u32 srcBoffset = DisplayCaptureLayout::SourceBOffset(capcnt, dispcnt);
    const u32 dstblock = layout.Bank;
    if (Movies) Movies->Detector.CaptureWrite(dstblock);
    const u32 dstoffset = layout.Start;
    const u32 capsize = layout.Size;
    const u32 dstmode = sources.Mode;
    const u32 eva = sources.EVA, evb = sources.EVB;

    const int dstwidth = layout.Width();
    const int dstheight = layout.Height();

    if (ystart >= dstheight)
    {
        AddWholeScenePhaseTiming(WholeSceneFrameTiming.DoCapture, ElapsedUS(phaseStart));
        return;
    }
    if (yend > dstheight)
        yend = dstheight;

    // A state can resume with a capture already in progress.
    SeedCaptureBankFromVRAM(dstblock, dstoffset, capsize);
    // Writes since allocation must precede this draw as well. A later
    // allocation must never replay them on top of the new capture.
    ApplyCaptureGuestEdits(dstblock);
    glUseProgram(CaptureShader);
    glUniform1i(CaptureQuantizeRGB555ULoc, ScaleFactor == 1);

    GLuint inputA;
    if (srcA)
        inputA = OutputTex3D;
    else
        inputA = OutputTex2D[0];

    FinalCaptureSourceDebug = {};
    FinalCaptureSourceDebug.SourceAKind =
        srcA ? FinalCaptureSourceKind::NormalOutputTex3D
             : FinalCaptureSourceKind::NormalOutputTex2D;

    auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    if (rendA && ystart == 0 && yend == 192 &&
        DisplayCaptureLayout::IsFullSourceAOnly(capcnt))
    {
        const auto& prepared = rendA->PreparedPresentation;
        if (ystart >= prepared.YStart && yend <= prepared.YEnd)
        {
            using Path = GLRenderer2D::WholeSceneRenderPath;
            const bool physical = PhysicalFinalUpscale && prepared.Path == Path::PhysicalFinalPostprocessInput &&
                                  prepared.PhysicalFinalNativeInputValid;
            GLuint nativeSource = 0;
            if (!srcA && physical)
                nativeSource = rendA->NativeOutputTex;
            else if (!srcA && PhysicalFinalUpscale && prepared.Path == Path::FinalNativeUpscale && prepared.NativeExactFinalValid)
                // The engine output texture has already passed through the screen scaler.
                nativeSource = rendA->NativeExactFinalTex;
            else if (!srcA && prepared.Path == Path::ConservativeHybridUpscale && prepared.NativeExactFinalValid &&
                     rendA->NativeBGCaptureEnd == yend)
                nativeSource = rendA->NativeExactFinalTex;
            else if (srcA && physical && prepared.Native3DResolveValid)
                nativeSource = rendA->NativeDirect3DTex;

            if (nativeSource)
            {
                inputA = nativeSource;
                FinalCaptureSourceDebug.SourceAKind = srcA ? FinalCaptureSourceKind::FinalNativeResolved3D
                                                          : FinalCaptureSourceKind::FinalNativeEngineOutput;
                FinalCaptureSourceDebug.SourceANativeSized = true;
                FinalCaptureSourceDebug.SourceARangeValid = true;
                FinalCaptureSourceDebug.SourceAUsed = true;
            }
        }
    }

    const bool useSrcB = sources.UsesB();

    GLuint inputB = AuxInputTex;
    u32 layerB = srcB;
    CaptureConfig.uSrcBColorFactor = 248.f;
    bool srcBUsesTrackedCapture = false;
    bool srcBSameDstBank = false;
    int srcBTrackedLayer = -1;

    int srcBVRAMCap = -1;
    if (useSrcB && srcB == 0 && (GPU.VRAMMap_LCDC & (1u << srcBblock)))
        srcBVRAMCap = GPU.GetCaptureBlock_LCDC((srcBblock << 17) + (srcBoffset << 15));

    const bool srcBWouldUseTrackedCapture =
        srcB == 0 &&
        srcBVRAMCap != -1 &&
        srcBblock < 4;
    const bool srcBHasTrackedCapture =
        srcBWouldUseTrackedCapture &&
        CaptureOutput256Valid[srcBblock];
    const bool reseedInvalidTrackedFeedback =
        useSrcB &&
        srcBWouldUseTrackedCapture &&
        !srcBHasTrackedCapture &&
        sources.Mixed();

    if (useSrcB && srcBHasTrackedCapture)
    {
        // hi-res VRAM
        srcBUsesTrackedCapture = true;
        srcBSameDstBank = dstblock == srcBblock;
        srcBTrackedLayer = srcBVRAMCap;
        if (dstblock == srcBblock)
        {
            // we are reading from the same block we are capturing to
            // on hardware, it would read the old VRAM contents, then write new stuff
            // but we can't do that with OpenGL
            // so we need to blit it to a temporary framebuffer

            int blitY0 = (srcBoffset * 64) + ystart;
            int blitY1 = (srcBoffset * 64) + yend;

            if (dstoffset != srcBoffset)
                Log(LogLevel::Error, "GPU_OpenGL: MISMATCHED VRAM OFFSETS ON SAME BANK!!! bank=%d src=%d dst=%d\n",
                       dstblock, srcBoffset, dstoffset);

            glBindFramebuffer(GL_READ_FRAMEBUFFER, CaptureOutput256FB[srcBblock]);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, CaptureVRAMFB);

            if (blitY1 > 256)
            {
                // wraparound
                glBlitFramebuffer(0, blitY0*ScaleFactor, 256*ScaleFactor, 256*ScaleFactor,
                                  0, blitY0*ScaleFactor, 256*ScaleFactor, 256*ScaleFactor,
                                  GL_COLOR_BUFFER_BIT, GL_NEAREST);
                glBlitFramebuffer(0, 0, 256*ScaleFactor, (blitY1-256)*ScaleFactor,
                                  0, 0, 256*ScaleFactor, (blitY1-256)*ScaleFactor,
                                  GL_COLOR_BUFFER_BIT, GL_NEAREST);
            }
            else
            {
                // straightforward
                glBlitFramebuffer(0, blitY0*ScaleFactor, 256*ScaleFactor, blitY1*ScaleFactor,
                                  0, blitY0*ScaleFactor, 256*ScaleFactor, blitY1*ScaleFactor,
                                  GL_COLOR_BUFFER_BIT, GL_NEAREST);
            }

            inputB = CaptureVRAMTex;
            layerB = 0;
        }
        else
        {
            // if it's a different bank, we can just use it as-is
            inputB = CaptureOutput256Tex;
            layerB = srcBblock;
        }

        CaptureConfig.uSrcBColorFactor = 255.f;
    }

    sLastDisplayCaptureDebug capture = {};
    capture.Valid = true;
    capture.CaptureCnt = capcnt;
    capture.YStart = ystart;
    capture.YEnd = yend;
    capture.DstWidth = dstwidth;
    capture.DstHeight = dstheight;
    capture.SrcA = srcA;
    capture.SrcB = srcB;
    capture.SrcBBlock = srcBblock;
    capture.SrcBOffset = srcBoffset;
    capture.DstBlock = dstblock;
    capture.DstOffset = dstoffset;
    capture.CapSize = capsize;
    capture.DstMode = dstmode;
    capture.EVA = eva;
    capture.EVB = evb;
    capture.UsesSrcB = useSrcB;
    capture.SrcBUsesTrackedCapture = srcBUsesTrackedCapture;
    capture.SrcBSameDstBank = srcBSameDstBank;
    capture.SrcBTrackedLayer = srcBTrackedLayer;
    capture.FinalNativeSourceA = FinalCaptureSourceDebug.SourceAUsed;
    capture.FinalNativeSourceAKind = static_cast<u32>(FinalCaptureSourceDebug.SourceAKind);
    RecordDisplayCaptureDebug(capture);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    if (capsize == 0)
    {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, CaptureOutput128FB[(dstblock << 2) | dstoffset]);
        glViewport(0, 0, 128*ScaleFactor, 128*ScaleFactor);
    }
    else
    {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, CaptureOutput256FB[dstblock]);
        glViewport(0, 0, 256*ScaleFactor, 256*ScaleFactor);
    }

    CaptureConfig.uInvCaptureSize[0] = 1.f / (float)dstwidth;
    CaptureConfig.uInvCaptureSize[1] = 1.f / (float)dstheight;

    CaptureConfig.uSrcALayer = srcA;

    if (srcB == 0)
        CaptureConfig.uSrcBOffset = 64 * srcBoffset;
    else
        CaptureConfig.uSrcBOffset = 0;

    CaptureConfig.uSrcBLayer = layerB;

    // After a renderer reset or savestate load, the CPU-side capture flags can
    // identify a feedback source before this GL capture layer has been rebuilt.
    // Do not seed the new high-res feedback chain from stale raw VRAM in that case.
    CaptureConfig.uDstMode = reseedInvalidTrackedFeedback ? 0 : dstmode;
    CaptureConfig.uBlendFactors[0] = eva;
    CaptureConfig.uBlendFactors[1] = evb;

    glBindBuffer(GL_UNIFORM_BUFFER, CaptureConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(CaptureConfig), &CaptureConfig);

    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputA);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_ARRAY, inputB);
    if (useSrcB && !reseedInvalidTrackedFeedback && inputB == AuxInputTex)
    {
        if (srcB == 0)
        {
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 256, 256, 1, GL_RGBA,
                            GL_UNSIGNED_SHORT_1_5_5_5_REV, AuxInputBuffer[0]);
        }
        else
        {
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 1, 256, 192, 1, GL_RGBA,
                            GL_UNSIGNED_SHORT_1_5_5_5_REV, AuxInputBuffer[1]);
        }
    }

    u16 vtxbuf[12 * 4];
    u16* vptr = vtxbuf;
    int numvtx;

    // y0/y1 = coordinates in destination buffer
    // t0/t1 = coordinates in source buffers
    // Each 128-wide GL layer starts at y=0; its DS bank offset is still significant.
    const int textureY = capsize == 0 ? 0 : dstoffset * 64;
    int y0 = textureY + ystart;
    int y1 = textureY + yend;
    int t0 = ystart;
    int t1 = yend;

    int bufferheight = (capsize == 0) ? 128 : 256;
    if (y1 > bufferheight)
    {
        // wraparound
        int y2 = bufferheight;
        int t2 = t0 + (y2 - y0);
        *vptr++ = 0;        *vptr++ = y2; *vptr++ = 0;         *vptr++ = t2;
        *vptr++ = dstwidth; *vptr++ = y0; *vptr++ = dstwidth;  *vptr++ = t0;
        *vptr++ = dstwidth; *vptr++ = y2; *vptr++ = dstwidth;  *vptr++ = t2;
        *vptr++ = 0;        *vptr++ = y2; *vptr++ = 0;         *vptr++ = t2;
        *vptr++ = 0;        *vptr++ = y0; *vptr++ = 0;         *vptr++ = t0;
        *vptr++ = dstwidth; *vptr++ = y0; *vptr++ = dstwidth;  *vptr++ = t0;

        y2 = y1 - bufferheight;
        *vptr++ = 0;        *vptr++ = y2; *vptr++ = 0;         *vptr++ = t1;
        *vptr++ = dstwidth; *vptr++ = 0;  *vptr++ = dstwidth;  *vptr++ = t2;
        *vptr++ = dstwidth; *vptr++ = y2; *vptr++ = dstwidth;  *vptr++ = t1;
        *vptr++ = 0;        *vptr++ = y2; *vptr++ = 0;         *vptr++ = t1;
        *vptr++ = 0;        *vptr++ = 0;  *vptr++ = 0;         *vptr++ = t2;
        *vptr++ = dstwidth; *vptr++ = 0;  *vptr++ = dstwidth;  *vptr++ = t2;

        numvtx = 12;
    }
    else
    {
        // straightforward
        *vptr++ = 0;        *vptr++ = y1; *vptr++ = 0;         *vptr++ = t1;
        *vptr++ = dstwidth; *vptr++ = y0; *vptr++ = dstwidth;  *vptr++ = t0;
        *vptr++ = dstwidth; *vptr++ = y1; *vptr++ = dstwidth;  *vptr++ = t1;
        *vptr++ = 0;        *vptr++ = y1; *vptr++ = 0;         *vptr++ = t1;
        *vptr++ = 0;        *vptr++ = y0; *vptr++ = 0;         *vptr++ = t0;
        *vptr++ = dstwidth; *vptr++ = y0; *vptr++ = dstwidth;  *vptr++ = t0;

        numvtx = 6;
    }

    glBindBuffer(GL_ARRAY_BUFFER, CaptureVtxBuffer);
    glBufferSubData(GL_ARRAY_BUFFER, 0, numvtx * 4 * sizeof(u16), vtxbuf);

    glBindVertexArray(CaptureVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, numvtx);

    if (auto* shadow = LCDRouteShadow::Current(); shadow && dstwidth == 256)
    {
        const auto event = shadow->authority.Producer(layout);
        for (int y = ystart; y < yend; ++y)
        {
            const auto row = layout.RowAddress(y) / VRAMDisplayAuthority::RowBytes;
            shadow->glBank[dstblock][row] = VRAMDisplayAuthority::ProductRow(event, dstblock, row);
        }
    }

    if (dstblock < 4)
    {
        // RenderScreen consumed the preceding LCD range before this write.
        // A later readback of overwritten texels cannot repair that old scanout.
        const u32 first = dstoffset * 64 + ystart * dstwidth / 256;
        const u32 end = dstoffset * 64 + (yend * dstwidth + 255) / 256;
        // The core also checks completion and ownership. Track backing
        // storage independently so a reload cannot expose empty GL layers.
        for (u32 row = first; row < end; row += 64 - (row & 63))
            CapturePagesReady |= 1u << (dstblock*4 + ((row/64)&3));
        const int allocation = (dstblock << 2) | dstoffset;
        for (int y = 0; y < int(DisplayCaptureRows.size()); ++y)
        {
            auto& binding = DisplayCaptureRows[y];
            const u32 relative = (y + binding.rowOffset - first) & 255;
            if (binding.allocation == allocation && relative < end - first)
                binding.pending = false;
        }
        CompletedCaptureReadback[dstblock] = 0;
        if (capsize == 0)
            CaptureOutput256Valid[dstblock] = false;
        else
            CaptureOutput256Valid[dstblock] = true;
    }

    if (CaptureLumaProbeEnabled && yend >= dstheight)
    {
        MeasureCaptureNativeLumaDebug(capcnt, dstblock, capture.DstOffset,
                                      dstwidth, dstheight, capsize,
                                      capsize == 0
                                          ? CaptureOutput128FB[(dstblock << 2) | capture.DstOffset]
                                          : CaptureOutput256FB[dstblock]);
    }

    RecordHighResDisplayCaptureEvent(capture);

    if (rendA)
    {
        WholeSceneCaptureInputTrace inputTrace = {};
        inputTrace.Observed = true;
        inputTrace.YStart = ystart;
        inputTrace.YEnd = yend;
        inputTrace.CaptureCnt = capcnt;
        switch (FinalCaptureSourceDebug.SourceAKind)
        {
        case FinalCaptureSourceKind::NormalOutputTex3D:
            inputTrace.Kind = WholeSceneCaptureInputKind::Output3D;
            inputTrace.AuthoritativePreMaster = true;
            break;
        case FinalCaptureSourceKind::FinalNativeEngineOutput:
            inputTrace.Kind = WholeSceneCaptureInputKind::NativeEngineOutput;
            inputTrace.AuthoritativePreMaster = true;
            break;
        case FinalCaptureSourceKind::FinalNativeResolved3D:
            inputTrace.Kind = WholeSceneCaptureInputKind::NativeResolved3D;
            inputTrace.AuthoritativePreMaster = true;
            break;
        case FinalCaptureSourceKind::NormalOutputTex2D:
        default:
            inputTrace.Kind = WholeSceneCaptureInputKind::Output2DPresentation;
            inputTrace.UsesSelectedPresentation = true;
            break;
        }
        inputTrace.NativeSized = FinalCaptureSourceDebug.SourceANativeSized;
        inputTrace.UsesSourceB = capture.UsesSrcB;
        inputTrace.SourceBTrackedCapture = capture.SrcBUsesTrackedCapture;
        inputTrace.SourceBSameDestination = capture.SrcBSameDstBank;
        inputTrace.EventValid = LastHighResDisplayCaptureEvent.Valid;
        inputTrace.EventSerial = LastHighResDisplayCaptureEvent.Serial;
        inputTrace.EventSourceKind =
            static_cast<u32>(LastHighResDisplayCaptureEvent.SourceKind);
        inputTrace.EventProductMask = LastHighResDisplayCaptureEvent.ProductMask;
        inputTrace.EventRejectReason =
            static_cast<u32>(LastHighResDisplayCaptureEvent.RejectReason);
        ObserveWholeSceneCaptureInput(rendA->WholeScenePlan,
                                      rendA->WholeSceneExecutionTrace,
                                      inputTrace);
    }

    AddWholeScenePhaseTiming(WholeSceneFrameTiming.DoCapture, ElapsedUS(phaseStart));
}

// A newly allocated capture is already tagged in guest VRAM, although the
// first scanout and feedback blend still read the preceding contents. On
// save or load those contents are authoritative in native VRAM. Seed the entire
// bank so partial and wrapping captures leave untouched rows available.
void GLRenderer::SeedCaptureBankFromVRAM(u32 bank, u32 start, u32 size)
{
    if (!CaptureBankSeedPending[bank])
        return;
    CaptureBankSeedPending[bank] = false;

    const auto blit = [&](GLuint destination, int width, const u8* pixels)
    {
        glBindTexture(GL_TEXTURE_2D, CaptureSyncTex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, width,
                        GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, pixels);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, destination);
        glBlitFramebuffer(0, 0, width, width, 0, 0, width * ScaleFactor,
                          width * ScaleFactor, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    };

    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, CaptureSyncFB);
    blit(CaptureOutput256FB[bank], 256, GPU.VRAM[bank]);
    if (auto* shadow = LCDRouteShadow::Current())
        for (unsigned y = 0; y < 256; ++y)
            shadow->glBank[bank][y] = shadow->authority.Read(bank, y, GPU.VRAMMap_LCDC);
    CaptureOutput256Valid[bank] = true;
    if (size == 0)
    {
        // A narrow capture uses a separate framebuffer for its packed block.
        blit(CaptureOutput128FB[(bank << 2) | start], 128,
             GPU.VRAM[bank] + start * DisplayCaptureLayout::BlockBytes);
    }
    if (scissor)
        glEnable(GL_SCISSOR_TEST);
}

// The destination tag for a new allocation is already live, but a same-bank
// feedback reader still needs the preceding contents. Repair only guest-written
// words, preserving the enhanced samples in the rest of the old image.
void GLRenderer::ApplyCaptureGuestEdits(u32 bank)
{
    auto& edits = CaptureEdits[bank];
    if (edits.EndRow == 0) return;
    const int first = edits.FirstRow;
    const int height = edits.EndRow - first;
    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DITHER);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, CaptureEditMaskTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 256, GL_RED_INTEGER, GL_UNSIGNED_INT,
                    edits.Mask.data());
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, CaptureSyncTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, first, 256, height, GL_RGBA,
                    GL_UNSIGNED_SHORT_1_5_5_5_REV, GPU.VRAM[bank] + first * 512);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, CaptureOutput256FB[bank]);
    glViewport(0, 0, 256 * ScaleFactor, 256 * ScaleFactor);
    glUseProgram(CaptureEditShader);
    glBindVertexArray(RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    edits = {};
}

void GLRenderer::AllocCapture(u32 bank, u32 start, u32 len)
{
    Crossfade.Capture(bank, start, len, GPU.CaptureCnt);
    if (bank < 4)
    {
        for (u32 i=0; i<(len ? len : 1); ++i)
            CapturePagesReady &= ~(1u << (bank*4 + ((start+i)&3)));
        SeedCaptureBankFromVRAM(bank, start, len);
        ApplyCaptureGuestEdits(bank);
        CompletedCaptureReadback[bank] = 0;
        WideFeedbackSerial[bank] = start == 0 && len == 3
            ? WideCapture[bank].Serial : 0;
        if (WideFeedbackSerial[bank]) WideCapture[bank].Serial = 0;
        else WideCapture[bank] = {};
        LastDisplayCapture256Debug[bank] = {};
        HighResDisplayCapture256Event[bank] = {};
        if (start != 0 || len != 3)
            MainVRAMDisplayExactProductEvent[bank] = {};
    }

    auto rend2D = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    rend2D->LayerConfigDirty = true;
    // Capture remapping can change decoded capture-backed sprites. An empty
    // decoded list has no capture consumer; later OAM/display changes still
    // invalidate it normally. Preserve an already-pending invalidation.
    if (rend2D->NumSprites != 0) rend2D->SpriteConfigDirty = true;
    rend2D = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
    rend2D->LayerConfigDirty = true;
    if (rend2D->NumSprites != 0) rend2D->SpriteConfigDirty = true;
}

void GLRenderer::DownscaleCapture(int width, int height, int layer)
{
    // downscale a hi-res capture buffer to 1x IR, and convert to RGBA5551
    // we need to do this with a shader so we can accurately downscale color components

    glUseProgram(CapDownShader);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, CaptureSyncFB);

    glViewport(0, 0, width, height);

    glActiveTexture(GL_TEXTURE0);
    if (width == 128)
        glBindTexture(GL_TEXTURE_2D_ARRAY, CaptureOutput128Tex);
    else
        glBindTexture(GL_TEXTURE_2D_ARRAY, CaptureOutput256Tex);
    glUniform1i(CapDownInputLayerULoc, layer);

    glBindBuffer(GL_ARRAY_BUFFER, RectVtxBuffer);
    glBindVertexArray(RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);
}

void GLRenderer::RecordVRAMDisplayWriteDebug(u32 bank, u32 offset, u32 bytes, bool changed)
{
    if (!WholeSceneDebugViewsActive.load(std::memory_order_relaxed) ||
        bank >= 4 ||
        bytes == 0)
        return;

    auto& debug = VRAMDisplayWriteDebug;
    debug.WriteCount++;
    debug.WriteBytes += bytes;
    debug.BankMask |= 1u << bank;
    if (changed)
    {
        debug.ChangedWriteCount++;
        debug.ChangedWriteBytes += bytes;
    }

    if (((DispCntA >> 16) & 0x3u) != 2)
        return;

    const u32 displayBank = (DispCntA >> 18) & 0x3u;
    debug.DisplayBank = displayBank;
    if (displayBank != bank)
        return;

    const u64 writeEnd = static_cast<u64>(offset) + bytes;
    if (offset >= MainVRAMDisplayCaptureVisibleBytes || writeEnd == 0)
        return;

    const u32 visibleStart = offset;
    const u32 visibleEnd = static_cast<u32>(std::min<u64>(writeEnd, MainVRAMDisplayCaptureVisibleBytes));
    if (visibleStart >= visibleEnd)
        return;

    const u32 visibleBytes = visibleEnd - visibleStart;
    debug.DisplayWriteCount++;
    debug.DisplayWriteBytes += visibleBytes;
    debug.DisplayFirstOffset = std::min(debug.DisplayFirstOffset, visibleStart);
    debug.DisplayLastEnd = std::max(debug.DisplayLastEnd, visibleEnd);

    if (!changed)
        return;

    debug.DisplayChangedWriteCount++;
    debug.DisplayChangedWriteBytes += visibleBytes;

    const u32 dirtyYStart = std::min<u32>(visibleStart / MainVRAMDisplayCaptureRowBytes, 191);
    const u32 dirtyYEnd = std::min<u32>(
        (visibleEnd + MainVRAMDisplayCaptureRowBytes - 1) / MainVRAMDisplayCaptureRowBytes,
        192);
    debug.DisplayDirtyYStart = std::min(debug.DisplayDirtyYStart, dirtyYStart);
    debug.DisplayDirtyYEnd = std::max(debug.DisplayDirtyYEnd, dirtyYEnd);
}

void GLRenderer::NotifyCaptureBankMapping(u32 bank, u8)
{
    if (Movies) Movies->Detector.BankMapping(bank);
}

MovieTextureAtlas GLRenderer::MovieAtlas() const
{
    return Movies ? Movies->Detector.TextureAtlas(GPU) : MovieTextureAtlas{};
}

GLRenderer::MovieTextureView GLRenderer::MoviePolygonTexture(const Polygon& polygon)
{
    if (!Movies) return {};
    const auto picture = Movies->Detector.Texture(GPU, polygon);
    if (!picture.pixels) return {};
    return {Movies->Polygon(picture, GPU.NDS.NumFrames), picture.width, picture.height};
}

void GLRenderer::NotifyVRAMWrite(u32 bank, u32 offset, u32 bytes, bool changed)
{
    if (Movies) Movies->Detector.Write(GPU, bank, offset, bytes);
    RecordVRAMDisplayWriteDebug(bank, offset, bytes, changed);

    if (!changed || bank >= 4)
        return;

    if (CaptureOutput256Valid[bank])
    {
        auto& edits = CaptureEdits[bank];
        const u32 endWord = (offset + bytes + 1) / 2;
        for (u32 word = offset / 2; word < endWord; ++word)
        {
            const unsigned row = (word >> 8) & 255;
            edits.FirstRow = std::min(edits.FirstRow, row);
            edits.EndRow = std::max(edits.EndRow, row + 1);
            edits.Mask[row][(word >> 5) & 7] |= 1u << (word & 31);
        }
    }

    CompletedCaptureReadback[bank] = 0;
    WideCapture[bank] = {};
    WideFeedbackSerial[bank] = 0;
    MainVRAMDisplayExactProductEvent[bank] = {};
    if (offset < MainVRAMDisplayCaptureVisibleBytes)
        HighResDisplayCapture256Event[bank] = {};

    auto& epoch = MainVRAMDisplayEpoch[bank];
    if (!epoch.Valid)
        return;

    const u32 captureStart = epoch.DstOffset * MainVRAMDisplayCaptureBlockBytes;
    const u32 captureEnd = captureStart + MainVRAMDisplayCaptureVisibleBytes;
    const u64 writeEnd = static_cast<u64>(offset) + bytes;
    if (offset >= captureEnd || writeEnd <= captureStart)
        return;

    const u32 dirtyStartByte = offset > captureStart ? offset - captureStart : 0;
    const u32 dirtyEndByte = static_cast<u32>(
        std::min<u64>(writeEnd, captureEnd) - captureStart);
    const u32 dirtyYStart = std::min<u32>(dirtyStartByte / MainVRAMDisplayCaptureRowBytes, 191);
    const u32 dirtyYEnd = std::min<u32>(
        (dirtyEndByte + MainVRAMDisplayCaptureRowBytes - 1) / MainVRAMDisplayCaptureRowBytes,
        192);

    if (!epoch.HasDirtyRows)
    {
        epoch.HasDirtyRows = true;
        epoch.DirtyYStart = dirtyYStart;
        epoch.DirtyYEnd = dirtyYEnd;
    }
    else
    {
        epoch.DirtyYStart = std::min(epoch.DirtyYStart, dirtyYStart);
        epoch.DirtyYEnd = std::max(epoch.DirtyYEnd, dirtyYEnd);
    }
}

void GLRenderer::ClearCopiedCaptures()
{
    CopiedCaptures.Reset();
    for (auto* engine : {Rend2D_A.get(), Rend2D_B.get()})
        if (engine)
            static_cast<GLRenderer2D*>(engine)->CopiedBitmapNativePresentationValid = false;
    for (auto& product : CopiedCaptureProducts)
    {
        glDeleteTextures(1, &product.Texture);
        glDeleteFramebuffers(1, &product.Framebuffer);
        glDeleteTextures(1, &product.WideTexture);
        glDeleteFramebuffers(1, &product.WideFramebuffer);
        product = {};
    }
}

void GLRenderer::NotifyDMA9Copy(u32 source, u32 destination, u32 bytes)
{
    if (ScaleFactor <= 1 && !WideMelon::Enabled()) return;

    const auto copy = GPU.ObserveCaptureCopy(CopiedCaptures, source, destination, bytes);
    if (!copy) return;
    // Avoid retaining GPU copies for indexed streams and unrelated readbacks.
    // Unsupported consumers remain native; no interpretation of RAM is guessed.
    bool hasBitmapConsumer = false;
    for (const auto* consumer : {static_cast<const GLRenderer2D*>(Rend2D_A.get()),
                                static_cast<const GLRenderer2D*>(Rend2D_B.get())})
        for (int layer = 2; layer < 4; ++layer)
        {
            const auto& cfg = consumer->LayerConfig.uBGConfig[layer];
            hasBitmapConsumer |= (consumer->LayerEnable & (1u << layer)) &&
                cfg.Type == 5 && cfg.Size[0] == 256 && cfg.Size[1] == 256;
        }
    if (!hasBitmapConsumer) return;
    const u32 bank = copy->Bank;
    const auto& event = HighResDisplayCapture256Event[bank];
    const auto* renderer = static_cast<const GLRenderer2D*>(Rend2D_A.get());
    const bool enhanced = renderer->WholeSceneScaleRequested && renderer->WholeSceneScaleCaptureBacked &&
        IsFullDisplayHighResCaptureEventRecord(event, bank) &&
        event.RejectReason == HighResCaptureRejectReason::None &&
        (event.ProductMask & HighResCaptureProductFullEquivalent) && HighResDisplayCaptureFullTex[bank];
    // The ordinary high-resolution capture exists even with 2D scaling off.
    // It is sufficient for fidelity; optional enhanced products are separate.
    if (!enhanced && (!CaptureOutput256Valid[bank] ||
        !IsFullDisplaySourceACaptureRecord(LastDisplayCapture256Debug[bank], bank))) return;
    const auto* data = copy->Data;
    // A full opaque bitmap can be reconstructed with the existing black/white
    // overlay endpoints. Transparent captures retain the ordinary native route.
    if (!CaptureCopyTracker::MatchesBank(data, GPU.VRAM[bank]) || !CaptureCopyTracker::IsOpaque(data)) return;

    const size_t slot = CopiedCaptures.Store(copy->RAMOffset, data);
    auto& product = CopiedCaptureProducts[slot];
    if (!RetainCopiedCaptureProduct(slot, bank, enhanced))
    {
        CopiedCaptures.Invalidate(slot);
        return;
    }
    product.EventSerial = event.Serial;
    product.Bank = bank;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}


bool GLRenderer::RetainCopiedCaptureProduct(size_t slot, u32 bank, bool enhanced)
{
    auto& product = CopiedCaptureProducts[slot];
    if (!product.Texture)
    {
        glGenTextures(1, &product.Texture);
        glBindTexture(GL_TEXTURE_2D, product.Texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &product.Framebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, product.Framebuffer);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, product.Texture, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, enhanced ? HighResDisplayCaptureFullFB[bank] : CaptureOutput256FB[bank]);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, product.Framebuffer);
    glDisable(GL_SCISSOR_TEST);
    if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    {
        glDeleteTextures(1, &product.Texture);
        glDeleteFramebuffers(1, &product.Framebuffer);
        glDeleteTextures(1, &product.WideTexture);
        glDeleteFramebuffers(1, &product.WideFramebuffer);
        product = {};
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return false;
    }
    glBlitFramebuffer(0, 0, ScreenW, ScreenH, 0, 0, ScreenW, ScreenH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    RetainCopiedWideCaptureProduct(slot, bank);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return true;
}

// Expanded pixels belong to the same capture generation as the native copy.
// Retain owned storage before a VRAM read invalidates/reuses the original bank.
void GLRenderer::RetainCopiedWideCaptureProduct(size_t slot, u32 bank)
{
    auto& product = CopiedCaptureProducts[slot];
    product.WideState = {};
    const auto& state = WideCapture[bank];
    if (!WideMelon::Enabled() || !WideCaptureTex[bank] || !state.Serial ||
        state.Serial != HighResDisplayCapture256Event[bank].Serial) return;
    const bool rectangular = WideMelon::Rectangular();
    const bool vertical = WideMelon::Vertical();
    const WideCaptureStrips strips {WideMelon::Width(), WideMelon::CaptureOverlap()};
    const int width = rectangular ? WideMelon::Width() * WideSourceScale :
        vertical ? ScreenW : state.FullWidth ? WideMelon::Width() * WideSourceScale :
        strips.PackedWidth() * ScaleFactor;
    const int height = rectangular ? WideMelon::Height() * WideSourceScale :
        vertical ? (WideMelon::Height() - 192 + 2 * WideMelon::VerticalCaptureOverlap()) * ScaleFactor :
        192 * (state.FullWidth ? WideSourceScale : ScaleFactor);
    if (!product.WideTexture || product.WideWidth != width || product.WideHeight != height)
    {
        // A failed resize must not leave an older, complete texture attached.
        glDeleteTextures(1, &product.WideTexture);
        glGenTextures(1, &product.WideTexture);
        if (!product.WideFramebuffer) glGenFramebuffers(1, &product.WideFramebuffer);
        glBindTexture(GL_TEXTURE_2D, WideCaptureTex[bank]);
        GLint minFilter, magFilter;
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minFilter);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &magFilter);
        glBindTexture(GL_TEXTURE_2D, product.WideTexture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magFilter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        product.WideWidth = width;
        product.WideHeight = height;
    }
    if (!WideCaptureReadFB) glGenFramebuffers(1, &WideCaptureReadFB);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, WideCaptureReadFB);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, WideCaptureTex[bank], 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, product.WideFramebuffer);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, product.WideTexture, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    {
        glDeleteTextures(1, &product.WideTexture);
        glDeleteFramebuffers(1, &product.WideFramebuffer);
        product.WideTexture = product.WideFramebuffer = 0;
        product.WideWidth = product.WideHeight = 0;
        return; // Optional margins must not discard the valid center product.
    }
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    product.WideState = state;
}

void GLRenderer::SyncVRAMCapture(u32 bank, u32 start, u32 len, bool complete, bool invalidate, CaptureSync reason)
{
    if (!complete)
        Log(LogLevel::Error, "GPU_OpenGL: !!! READING VRAM AS IT IS BEING CAPTURED TO\n");

    const u8 range = 1 + (start | (len << 2));
    const bool reuseReadback = complete && invalidate && reason == CaptureSync::BeforeWrite &&
        CompletedCaptureReadback[bank] == range;
    CompletedCaptureReadback[bank] = 0;

    if (invalidate && bank < 4)
    {
        WideCapture[bank] = {};
        WideFeedbackSerial[bank] = 0;
        LastDisplayCapture256Debug[bank] = {};
        HighResDisplayCapture256Event[bank] = {};
        if (reason != CaptureSync::BeforeWrite)
            InvalidateMainVRAMDisplayEpochForBank(bank, u32(reason), start, len, complete);
    }

    u8* vram = GPU.VRAM[bank];

    glDisable(GL_DITHER);

    if (len == 0) // 128x128
    {
        if (!reuseReadback)
        {
            DownscaleCapture(128, 128, (bank<<2) | start);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, CaptureSyncFB);
            glReadPixels(0, 0, 128, 128,
                         GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, &vram[start * 64 * 512]);
        }

        for (u32 j = start * 64; j < (start+1) * 64; j++)
            GPU.VRAMDirty[bank][j] = true;
    }
    else
    {
        if (!reuseReadback)
        {
            DownscaleCapture(256, 256, bank);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, CaptureSyncFB);
        }

        u32 pos = start;
        for (u32 i = 0; i < len;)
        {
            u32 end = pos + (len - i);
            if (end > 4)
                end = 4;

            if (!reuseReadback)
                glReadPixels(0, pos * 64, 256, (end - pos) * 64,
                             GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, &vram[pos * 64 * 512]);

            for (u32 j = pos * 64; j < end * 64; j++)
                GPU.VRAMDirty[bank][j] = true;

            i += (end - pos);
            pos += (end - pos);
            pos &= 3;
        }
    }

    // While capture ownership was live, DrawScanline could only stage the
    // CPU mirror. Refresh those samples now, before a guest write can change
    // the bank or invalidate its GPU texture. Later scanlines sample normally.
    const int allocation = (bank << 2) | start;
    for (int y = 0; y < int(DisplayCaptureRows.size()); ++y)
    {
        auto& binding = DisplayCaptureRows[y];
        if (binding.allocation != allocation) continue;
        const int row = y + binding.rowOffset;
        const VRAMDisplayRow request {bank, u32(row) * 512, true};
        if (!request.WordOffset({bank, start, len})) continue;
        if (binding.pending)
        {
            memcpy(&AuxInputBuffer[0][y * 256], &vram[row * 512], 512);
            binding.pending = false;
            if (auto* shadow = LCDRouteShadow::Current()) shadow->glAuxPending[y] = false;
        }
        if (invalidate) binding = {};
    }

    if (complete && !invalidate)
        CompletedCaptureReadback[bank] = range;
    Crossfade.OnSync(bank, start, len, complete, invalidate, reason, vram);
}


bool GLRenderer::GetFramebuffers(void** top, void** bottom)
{
    // since we use an array texture, we only need one of the pointer fields
    int frontbuf = BackBuffer ^ 1;
    *top = WideMelon::Enabled() ? &WideOutputTex[frontbuf] : &FPOutputTex[frontbuf];
    *bottom = nullptr;
    return false;
}

void GLRenderer::SwapBuffers()
{
    CaptureRollingFinalDebugFrame(BackBuffer);
    Renderer::SwapBuffers();
}

bool GLRenderer::IsEngineRoutedToFinalBottom(u32 engine) const
{
    return engine == (GPU.ScreenSwap ? 1u : 0u);
}

bool GLRenderer::GetFinalPassScreenSwapForRange(int ystart, int yend, bool& screenSwap) const
{
    int y0 = ystart;
    if (y0 < 0) y0 = 0;
    if (y0 > 191) y0 = 191;

    int y1 = yend;
    if (y1 < y0 + 1) y1 = y0 + 1;
    if (y1 > 192) y1 = 192;

    const bool firstSwap = FinalPassConfig.uScreenSwap[y0] != 0;
    for (int y = y0 + 1; y < y1; y++)
    {
        if ((FinalPassConfig.uScreenSwap[y] != 0) != firstSwap)
        {
            screenSwap = firstSwap;
            return false;
        }
    }

    screenSwap = firstSwap;
    return true;
}

bool GLRenderer::IsFinalPresentationTransitionGuardActiveForRange(int ystart, int yend) const
{
    bool screenSwap = false;
    if (!GetFinalPassScreenSwapForRange(ystart, yend, screenSwap))
        return true;

    return RouteGuard.Active();
}

bool GLRenderer::IsEngineRoutedToFinalBottom(u32 engine, int ystart, int yend) const
{
    bool screenSwap = GPU.ScreenSwap;
    GetFinalPassScreenSwapForRange(ystart, yend, screenSwap);
    return engine == (screenSwap ? 1u : 0u);
}

bool GLRenderer::IsMainVRAMDisplayFinalRouteForRange(int ystart, int yend) const
{
    const u32 finalDispModeA = (DispCntA >> 16) & 0x3u;
    return finalDispModeA == 2 && IsEngineRoutedToFinalBottom(0, ystart, yend);
}

bool GLRenderer::HasMainVRAMDisplayCaptureFinalRoute() const
{
    const u32 finalDispModeA = (DispCntA >> 16) & 0x3u;
    if (finalDispModeA != 2)
        return false;

    const u32 displayBank = (DispCntA >> 18) & 0x3u;
    return CanUseMainVRAMDisplayHighResCaptureReplacement(displayBank);
}

bool GLRenderer::IsAcceptedMainVRAMDisplayFullProductSource(HighResCaptureSourceKind sourceKind)
{
    return sourceKind == HighResCaptureSourceKind::CleanOutput3D ||
           sourceKind == HighResCaptureSourceKind::CleanEngineA2DOutput;
}

void GLRenderer::ResetFinalVRAMDisplayTrace(sFinalVRAMDisplayRenderTrace& trace, int displayBank)
{
    trace = {};
    trace.DisplayBank = displayBank;
}

void GLRenderer::RecordFinalVRAMDisplayTraceEvent(sFinalVRAMDisplayRenderTrace& trace,
                                                  const sHighResDisplayCaptureEvent& event,
                                                  GLuint fullTex,
                                                  bool eventMatches,
                                                  bool exactRouteMatches,
                                                  bool exactProductAvailable,
                                                  bool exactProductUsable)
{
    trace.EventValid = event.Valid ? 1 : 0;
    trace.EventSerial = event.Serial;
    trace.EventDstBlock = static_cast<int>(event.DstBlock);
    trace.EventDstOffset = static_cast<int>(event.DstOffset);
    trace.EventScreenSwap = event.ScreenSwap ? 1 : 0;
    trace.EventMainFinalBottom = event.MainEngineFinalBottom ? 1 : 0;
    trace.EventSourceOBJ = event.SourceOBJVisible ? 1 : 0;
    trace.EventSourceRenderedFullWholeScene = event.SourceRenderedFullWholeScene ? 1 : 0;
    trace.EventSourceKind = static_cast<u32>(event.SourceKind);
    trace.EventProductMask = event.ProductMask;
    trace.EventRejectReason = static_cast<u32>(event.RejectReason);
    trace.EventFullTex = static_cast<int>(fullTex);
    trace.EventMatchesNativeCapture = eventMatches ? 1 : 0;
    trace.ExactEventRouteMatches = exactRouteMatches ? 1 : 0;
    trace.ExactEventProductAvailable = exactProductAvailable ? 1 : 0;
    trace.ExactEventProductUsable = exactProductUsable ? 1 : 0;
}

void GLRenderer::RecordFinalVRAMDisplayTraceChosenEvent(sFinalVRAMDisplayRenderTrace& trace,
                                                        u32 displayBank,
                                                        GLuint texture,
                                                        const sHighResDisplayCaptureEvent& event)
{
    trace.ChosenBank = static_cast<int>(displayBank);
    trace.ChosenSerial = event.Serial;
    trace.ChosenSource3DSerial = event.Source3DSerial;
    trace.ChosenSource3DSceneHash = event.Source3DSceneHash;
    trace.ChosenSourcePresentationHash = event.SourcePresentationHash;
    trace.ChosenSourceKind = static_cast<u32>(event.SourceKind);
    trace.ChosenProductMask = event.ProductMask;
    trace.ChosenTex = static_cast<int>(texture);
}

void GLRenderer::RecordFinalVRAMDisplayTraceChosenEpoch(sFinalVRAMDisplayRenderTrace& trace,
                                                        u32 displayBank,
                                                        GLuint texture,
                                                        const sMainVRAMDisplayEpoch& epoch)
{
    trace.ChosenBank = static_cast<int>(displayBank);
    trace.ChosenSerial = epoch.Serial;
    trace.ChosenSource3DSerial = epoch.Source3DSerial;
    trace.ChosenSource3DSceneHash = epoch.Source3DSceneHash;
    trace.ChosenSourcePresentationHash = epoch.SourcePresentationHash;
    trace.ChosenSourceKind = static_cast<u32>(epoch.SourceKind);
    trace.ChosenProductMask = epoch.ProductMask;
    trace.ChosenTex = static_cast<int>(texture);
}

void GLRenderer::RecordFinalVRAMDisplayTraceAccepted(u32 displayBank,
                                                     GLuint texture,
                                                     bool usedEpoch)
{
    FinalVRAMDisplayRenderTrace.ReplacementEligible = 1;
    FinalVRAMDisplayRenderTrace.RejectReason = 0;
    FinalVRAMDisplayRenderTrace.UsedEpoch = usedEpoch ? 1 : 0;
    FinalVRAMDisplayRenderTrace.ChosenBank = static_cast<int>(displayBank);
    FinalVRAMDisplayRenderTrace.ChosenTex = static_cast<int>(texture);

    if (usedEpoch)
    {
        RecordFinalVRAMDisplayTraceChosenEpoch(FinalVRAMDisplayRenderTrace,
                                               displayBank,
                                               texture,
                                               MainVRAMDisplayEpoch[displayBank]);
    }
    else if (FinalVRAMDisplayRenderTrace.ChosenSerial == 0)
    {
        RecordFinalVRAMDisplayTraceChosenEvent(FinalVRAMDisplayRenderTrace,
                                               displayBank,
                                               texture,
                                               HighResDisplayCapture256Event[displayBank]);
    }
}

void GLRenderer::RecordFinalVRAMDisplayTraceRejected(int rejectReason)
{
    FinalVRAMDisplayRenderTrace.RejectReason = rejectReason;
}

bool GLRenderer::CanUseMainVRAMDisplayHighResCaptureReplacement(u32 displayBank,
                                                                GLuint* replacementTex,
                                                                int* rejectReason,
                                                                bool* usedEpoch,
                                                                sFinalVRAMDisplayRenderTrace* trace) const
{
    if (replacementTex)
        *replacementTex = 0;
    if (rejectReason)
        *rejectReason = 0;
    if (usedEpoch)
        *usedEpoch = false;
    if (trace)
    {
        ResetFinalVRAMDisplayTrace(*trace, static_cast<int>(displayBank));
    }

    const u32 finalDispModeA = (DispCntA >> 16) & 0x3u;
    if (finalDispModeA != 2)
    {
        if (rejectReason)
            *rejectReason = 1;
        return false;
    }

    if (displayBank >= 4)
    {
        if (rejectReason)
            *rejectReason = 3;
        return false;
    }

    const bool allRowsDisplayBank = std::all_of(
        DisplayCaptureRows.begin(), DisplayCaptureRows.end(),
        [displayBank](const DisplayCaptureBinding& row)
        {
            return row.acceptsScreenImage && row.displayBank == static_cast<s8>(displayBank);
        });
    if (!allRowsDisplayBank)
    {
        if (rejectReason)
            *rejectReason = 3;
        return false;
    }
    const bool allRowsCaptureMapped = std::all_of(
        DisplayCaptureRows.begin(), DisplayCaptureRows.end(),
        [displayBank](const DisplayCaptureBinding& row)
        {
            return row.allocation == static_cast<s8>(displayBank * 4);
        });

    const auto* rendA = dynamic_cast<const GLRenderer2D*>(Rend2D_A.get());
    if (!rendA ||
        !rendA->WholeSceneScaleRequested ||
        !rendA->WholeSceneScaleCaptureBacked ||
        rendA->CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale)
    {
        if (rejectReason)
            *rejectReason = 2;
        return false;
    }

    const bool windowingActive = (rendA->DispCnt & 0xE000u) != 0;
    if (IsGuaranteedFullScreenBrightnessEndpoint(rendA->BlendCnt,
                                                  rendA->EVY,
                                                  windowingActive))
    {
        if (rejectReason)
            *rejectReason = 11;
        return false;
    }

    const auto& capture = LastDisplayCapture256Debug[displayBank];
    const auto& event = HighResDisplayCapture256Event[displayBank];
    const auto& retainedExactEvent = MainVRAMDisplayExactProductEvent[displayBank];
    MainVRAMDisplayEventMatchInputs eventMatchInputs = {};
    eventMatchInputs.NativeCaptureRecordValid =
        IsFullDisplaySourceACaptureRecord(capture, displayBank);
    eventMatchInputs.HighResEventRecordValid =
        IsFullDisplayHighResCaptureEventRecord(event, displayBank);
    eventMatchInputs.NativeCaptureDstOffset = capture.DstOffset;
    eventMatchInputs.HighResEventDstOffset = event.DstOffset;
    eventMatchInputs.NativeCaptureCnt = capture.CaptureCnt;
    eventMatchInputs.HighResEventCaptureCnt = event.CaptureCnt;
    const bool eventMatches =
        DoesMainVRAMDisplayEventMatchNativeCapture(eventMatchInputs);
    bool screenSwap = GPU.ScreenSwap;
    GetFinalPassScreenSwapForRange(0, 192, screenSwap);
    const bool mainEngineFinalBottom = IsEngineRoutedToFinalBottom(0, 0, 192);
    const sHighResDisplayCaptureEvent* exactEvent = &event;
    if (!IsFullDisplayHighResCaptureExactReplacementRecord(*exactEvent, displayBank) &&
        IsFullDisplayHighResCaptureExactReplacementRecord(retainedExactEvent, displayBank))
    {
        exactEvent = &retainedExactEvent;
    }
    const bool exactFullEventRouteMatches =
        exactEvent->ScreenSwap == screenSwap &&
        exactEvent->MainEngineFinalBottom == mainEngineFinalBottom;
    const bool exactFullEventRecordValid =
        IsFullDisplayHighResCaptureExactReplacementRecord(*exactEvent, displayBank);
    const bool exactFullEventDstOffsetZero = exactEvent->DstOffset == 0;
    const bool exactFullEventAccepted =
        exactEvent->RejectReason == HighResCaptureRejectReason::None;
    const bool exactFullEventFullEquivalent =
        (exactEvent->ProductMask & HighResCaptureProductFullEquivalent) != 0;
    const bool exactFullEventAcceptedSource =
        IsAcceptedMainVRAMDisplayFullProductSource(exactEvent->SourceKind);
    const bool exactFullEventHasFullTexture =
        HighResDisplayCaptureFullTex[displayBank] != 0;
    const bool exactFullEventProductAvailable =
        exactFullEventRecordValid &&
        exactFullEventDstOffsetZero &&
        exactFullEventAccepted &&
        exactFullEventFullEquivalent &&
        exactFullEventAcceptedSource &&
        exactFullEventHasFullTexture;
    MainVRAMDisplayExactEventReplacementInputs exactEventInputs = {};
    exactEventInputs.EventRecordValid = exactFullEventRecordValid;
    exactEventInputs.EventDstOffsetZero = exactFullEventDstOffsetZero;
    exactEventInputs.EventAccepted = exactFullEventAccepted;
    exactEventInputs.EventFullEquivalent = exactFullEventFullEquivalent;
    exactEventInputs.EventAcceptedSource = exactFullEventAcceptedSource;
    exactEventInputs.HasFullTexture = exactFullEventHasFullTexture;
    exactEventInputs.EventRouteMatches = exactFullEventRouteMatches;
    exactEventInputs.EventSourceOBJVisible = exactEvent->SourceOBJVisible;
    exactEventInputs.EventSourceRenderedFullWholeScene =
        exactEvent->SourceRenderedFullWholeScene;
    const bool exactFullEventProductUsable =
        allRowsCaptureMapped &&
        CanUseMainVRAMDisplayExactEventReplacement(exactEventInputs);

    if (trace)
    {
        RecordFinalVRAMDisplayTraceEvent(*trace,
                                         *exactEvent,
                                         HighResDisplayCaptureFullTex[displayBank],
                                         eventMatches,
                                         exactFullEventRouteMatches,
                                         exactFullEventProductAvailable,
                                         exactFullEventProductUsable);
    }

    if (exactFullEventProductUsable)
    {
        if (replacementTex)
            *replacementTex = HighResDisplayCaptureFullTex[displayBank];
        if (trace)
            RecordFinalVRAMDisplayTraceChosenEvent(*trace,
                                                   displayBank,
                                                   HighResDisplayCaptureFullTex[displayBank],
                                                   *exactEvent);
        return true;
    }

    if (eventMatches)
    {
        if (event.RejectReason != HighResCaptureRejectReason::None)
        {
            if (rejectReason)
            {
                MainVRAMDisplayMixedOrOBJRejectInputs mixedRejectInputs = {};
                mixedRejectInputs.DirtyOrPartialSourceReject =
                    event.RejectReason == HighResCaptureRejectReason::DirtyOrPartialSource;
                mixedRejectInputs.NativeOnlyOutput2DSource =
                    event.SourceKind == HighResCaptureSourceKind::NativeOnlyOutput2D;
                mixedRejectInputs.SourceDirect3DVisible = event.SourceDirect3DVisible;
                mixedRejectInputs.SourceHasNoVisibleBitmap =
                    event.SourceVisibleBitmapMask == 0;
                mixedRejectInputs.SourceBG0Visible =
                    (event.SourceLayerEnable & (1u << 0)) != 0;
                mixedRejectInputs.SourceOBJVisible = event.SourceOBJVisible;
                mixedRejectInputs.SourceOtherBGVisible =
                    (event.SourceLayerEnable & 0x0Eu) != 0;
                const bool mixedOrOBJFullFrameCapture =
                    IsMainVRAMDisplayMixedOrOBJReject(mixedRejectInputs);
                *rejectReason = mixedOrOBJFullFrameCapture ? 8 : 5;
            }
            return false;
        }

        if (!(event.ProductMask & HighResCaptureProductFullEquivalent))
        {
            if (rejectReason)
                *rejectReason = 6;
            return false;
        }

        if (!IsAcceptedMainVRAMDisplayFullProductSource(event.SourceKind))
        {
            if (event.SourceKind != HighResCaptureSourceKind::DerivedMainVRAMDisplayEpoch)
            {
                if (rejectReason)
                    *rejectReason = 7;
                return false;
            }
        }
        else if (!HighResDisplayCaptureFullTex[displayBank])
        {
            if (rejectReason)
                *rejectReason = 6;
            return false;
        }
    }

    const auto& epoch = MainVRAMDisplayEpoch[displayBank];
    MainVRAMDisplayEpochReplacementInputs epochInputs = {};
    epochInputs.EpochValid = epoch.Valid;
    epochInputs.EpochCaptureBank = epoch.CaptureBank;
    epochInputs.DisplayBank = displayBank;
    epochInputs.EpochDstOffset = epoch.DstOffset;
    epochInputs.EpochHasFullDirtyRows =
        epoch.HasDirtyRows &&
        epoch.DirtyYStart == 0 &&
        epoch.DirtyYEnd >= 192;
    epochInputs.EpochFullEquivalent =
        (epoch.ProductMask & HighResCaptureProductFullEquivalent) != 0;
    epochInputs.EpochAcceptedSource =
        IsAcceptedMainVRAMDisplayFullProductSource(epoch.SourceKind);
    epochInputs.HasEpochTexture = MainVRAMDisplayEpochTex[displayBank] != 0;
    const int epochRejectReason =
        MainVRAMDisplayEpochReplacementRejectReason(epochInputs);
    if (epochRejectReason != 0)
    {
        if (rejectReason)
            *rejectReason = epochRejectReason;
        return false;
    }

    if (replacementTex)
        *replacementTex = MainVRAMDisplayEpochTex[displayBank];
    if (usedEpoch)
        *usedEpoch = true;
    return true;
}

void GLRenderer::RecordDisplayCaptureDebug(const sLastDisplayCaptureDebug& capture)
{
    LastDisplayCaptureDebug = capture;

    if (capture.CapSize == 0)
    {
        LastDisplayCapture128Debug[(capture.DstBlock << 2) | capture.DstOffset] = capture;
        LastDisplayCapture256Debug[capture.DstBlock].Valid = false;
    }
    else
    {
        LastDisplayCapture256Debug[capture.DstBlock] = capture;
    }
}

GLRenderer::sHighResDisplayCaptureEvent GLRenderer::BuildHighResDisplayCaptureEventMetadata(
    const sLastDisplayCaptureDebug& capture,
    GLRenderer2D*& sourceRenderer)
{
    sHighResDisplayCaptureEvent event = {};
    event.Valid = true;
    event.Serial = ++HighResDisplayCaptureEventSerial;
    event.Source3DSerial = Output3DSerial;
    event.Source3DSceneHash = Output3DSceneHash;
    event.CaptureCnt = capture.CaptureCnt;
    event.YStart = capture.YStart;
    event.YEnd = capture.YEnd;
    event.DstWidth = capture.DstWidth;
    event.DstHeight = capture.DstHeight;
    event.SrcA = capture.SrcA;
    event.SrcB = capture.SrcB;
    event.DstBlock = capture.DstBlock;
    event.DstOffset = capture.DstOffset;
    event.CapSize = capture.CapSize;
    event.DstMode = capture.DstMode;
    event.ScreenSwap = GPU.ScreenSwap;
    GetFinalPassScreenSwapForRange(capture.YStart, capture.YEnd, event.ScreenSwap);
    event.MainEngineFinalBottom = IsEngineRoutedToFinalBottom(0, capture.YStart, capture.YEnd);
    event.MainDisplayMode = (DispCntA >> 16) & 0x3u;
    event.SourceKind = HighResCaptureSourceKind::Unknown;
    event.RejectReason = HighResCaptureRejectReason::None;

    sourceRenderer = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    if (sourceRenderer)
    {
        event.SourceLayerEnable = sourceRenderer->LayerEnable;
        event.SourceBGMode = sourceRenderer->DispCnt & 0x7u;
        event.SourceVisibleBitmapMask = sourceRenderer->VisibleBitmapBGLayerMask();
        event.SourceDirect3DVisible =
            (sourceRenderer->DispCnt & (1 << 3)) && (sourceRenderer->LayerEnable & (1 << 0));
        event.SourceOBJVisible =
            (sourceRenderer->LayerEnable & (1 << 4)) && sourceRenderer->OBJEnable && sourceRenderer->NumSprites > 0;
        event.SourceWholeScenePath = static_cast<u32>(sourceRenderer->PreparedPresentation.Path);
        event.SourceWholeSceneYStart = sourceRenderer->PreparedPresentation.YStart;
        event.SourceWholeSceneYEnd = sourceRenderer->PreparedPresentation.YEnd;
        event.SourceVisibleBGLayers = sourceRenderer->LayerEnable & 0x0Fu;
        for (int layer = 0; layer < 4; layer++)
        {
            event.SourceBGLayerTypes |=
                (sourceRenderer->LayerConfig.uBGConfig[layer].Type & 0xFFu) << (layer * 8);
        }
        event.SourceRenderedFullWholeScene =
            sourceRenderer->PreparedPresentation.YStart <= 0 &&
            sourceRenderer->PreparedPresentation.YEnd >= 192 &&
            IsFullWholeSceneSourcePath(sourceRenderer->PreparedPresentation.Path);
        event.SourcePresentationHash = sourceRenderer->CapturePresentationHash();
    }

    return event;
}

void GLRenderer::ClassifyHighResDisplayCaptureEvent(const sLastDisplayCaptureDebug& capture,
                                                    GLRenderer2D* sourceRenderer,
                                                    bool fullDisplay,
                                                    bool sourceAOnly,
                                                    sHighResDisplayCaptureEvent& event)
{
    const bool trackedSourceBBlend =
        !sourceAOnly &&
        capture.UsesSrcB &&
        capture.SrcBUsesTrackedCapture &&
        capture.CapSize == 3 &&
        capture.DstOffset == 0;
    const bool allowBackgroundProduct = sourceAOnly;

    if (!fullDisplay)
        event.RejectReason = HighResCaptureRejectReason::NotFullDisplay;
    else if (!sourceAOnly && !trackedSourceBBlend)
    {
        event.RejectReason = capture.UsesSrcB
            ? HighResCaptureRejectReason::UsesSourceB
            : HighResCaptureRejectReason::BlendedOrFeedback;
    }
    else if (capture.SrcBSameDstBank && !trackedSourceBBlend)
        event.RejectReason = HighResCaptureRejectReason::SameBankReadWrite;

    if (event.RejectReason != HighResCaptureRejectReason::None)
        return;

    if (capture.SrcA)
    {
        event.SourceKind = HighResCaptureSourceKind::CleanOutput3D;
        event.ProductMask = HighResCaptureProductFullEquivalent;
        if (allowBackgroundProduct)
            event.ProductMask |= HighResCaptureProductBackground3DUnderlay;
        return;
    }

    if (!sourceRenderer)
    {
        event.SourceKind = HighResCaptureSourceKind::Unknown;
        event.RejectReason = HighResCaptureRejectReason::MissingSourceTexture;
        return;
    }

    const u32 visibleBGLayers = event.SourceVisibleBGLayers;
    const bool direct3DOnlyBackground =
        event.SourceDirect3DVisible &&
        visibleBGLayers == (1u << 0) &&
        event.SourceVisibleBitmapMask == 0;
    event.SourceDirect3DOnlyBackground = direct3DOnlyBackground;
    const auto sourcePath = static_cast<GLRenderer2D::WholeSceneRenderPath>(event.SourceWholeScenePath);
    if (direct3DOnlyBackground)
    {
        event.SourceKind = HighResCaptureSourceKind::CleanEngineA2DOutput;
        event.ProductMask = HighResCaptureProductFullEquivalent;
        if (allowBackgroundProduct)
            event.ProductMask |= HighResCaptureProductBackground3DUnderlay;
    }
    else if (sourcePath == GLRenderer2D::WholeSceneRenderPath::CaptureBackedHandoff)
    {
        event.SourceKind = HighResCaptureSourceKind::RecursiveHandoffOutput;
        event.RejectReason = HighResCaptureRejectReason::RecursiveSource;
    }
    else if (sourcePath == GLRenderer2D::WholeSceneRenderPath::SourceACaptureReplacement ||
             sourcePath == GLRenderer2D::WholeSceneRenderPath::CaptureEpochOverlay)
    {
        event.SourceKind = HighResCaptureSourceKind::RecursiveSourceReplacementOutput;
        event.RejectReason = HighResCaptureRejectReason::RecursiveSource;
    }
    else if (trackedSourceBBlend && event.SourceRenderedFullWholeScene)
    {
        event.SourceKind = HighResCaptureSourceKind::CleanEngineA2DOutput;
        event.ProductMask = HighResCaptureProductFullEquivalent;
    }
    else
    {
        bool direct3DWithTextBGShapeFullEquivalent =
            event.SourceDirect3DVisible &&
            event.SourceVisibleBitmapMask == 0 &&
            (visibleBGLayers & (1u << 0)) != 0;
        for (int layer = 0; direct3DWithTextBGShapeFullEquivalent && layer < 4; layer++)
        {
            if (!(visibleBGLayers & (1u << layer)))
                continue;

            const u32 type = sourceRenderer->LayerConfig.uBGConfig[layer].Type;
            if (layer == 0)
                direct3DWithTextBGShapeFullEquivalent = type == 6;
            else
                direct3DWithTextBGShapeFullEquivalent = type <= 1;
        }
        const bool direct3DWithTextBGFullEquivalent =
            direct3DWithTextBGShapeFullEquivalent && !event.SourceOBJVisible;
        const bool direct3DWithTextBGAndOBJFullEquivalent =
            direct3DWithTextBGShapeFullEquivalent &&
            event.SourceOBJVisible &&
            event.SourceRenderedFullWholeScene;
        event.SourceTextBGShapeFullEquivalent = direct3DWithTextBGShapeFullEquivalent;
        event.SourceTextBGFullEquivalent =
            direct3DWithTextBGFullEquivalent || direct3DWithTextBGAndOBJFullEquivalent;

        // Also accept full-frame ConservativeHybridUpscale Engine A captures
        // combining 3D with non-captured 2D BGs (including indexed/direct
        // bitmaps) for FullEquivalent display holds only — never as a pure
        // 3D Background3DUnderlay.
        bool hybridNonCapturedFullEquivalent =
            sourceAOnly &&
            sourcePath == GLRenderer2D::WholeSceneRenderPath::ConservativeHybridUpscale &&
            event.SourceRenderedFullWholeScene &&
            event.SourceDirect3DVisible &&
            (visibleBGLayers & (1u << 0)) != 0;
        for (int layer = 0; hybridNonCapturedFullEquivalent && layer < 4; layer++)
        {
            if (!(visibleBGLayers & (1u << layer)))
                continue;

            const u32 type = sourceRenderer->LayerConfig.uBGConfig[layer].Type;
            if (layer == 0)
                hybridNonCapturedFullEquivalent = type == 6;
            else
                hybridNonCapturedFullEquivalent = type <= 5;
        }
        if (hybridNonCapturedFullEquivalent && event.SourceOBJVisible)
        {
            for (int i = 0; i < sourceRenderer->NumSprites; ++i)
            {
                const u32 spriteType = sourceRenderer->SpriteConfig.uOAM[i].Type;
                if (spriteType == 3 || spriteType == 4)
                {
                    hybridNonCapturedFullEquivalent = false;
                    break;
                }
            }
        }

        if (event.SourceTextBGFullEquivalent || hybridNonCapturedFullEquivalent)
        {
            event.SourceKind = HighResCaptureSourceKind::CleanEngineA2DOutput;
            event.ProductMask = HighResCaptureProductFullEquivalent;
        }
        else
        {
            event.SourceKind = HighResCaptureSourceKind::NativeOnlyOutput2D;
            event.RejectReason = HighResCaptureRejectReason::DirtyOrPartialSource;
            event.SourceOBJOnlyDirtyOrPartial =
                direct3DWithTextBGShapeFullEquivalent && event.SourceOBJVisible;
        }
    }
}

void GLRenderer::StoreHighResDisplayCaptureEventProducts(const sLastDisplayCaptureDebug& capture,
                                                         sHighResDisplayCaptureEvent& event)
{
    if ((event.ProductMask & HighResCaptureProductBackground3DUnderlay) &&
        !(capture.SrcA
              ? StoreHighResDisplayCaptureBackgroundProductFromCaptureOutput(capture.DstBlock)
              : StoreHighResDisplayCaptureBackgroundProduct(capture.DstBlock, OutputTex3D)))
    {
        event.ProductMask &= ~HighResCaptureProductBackground3DUnderlay;
    }

    if (event.ProductMask & HighResCaptureProductFullEquivalent)
    {
        if (!StoreHighResDisplayCaptureFullProductFromCaptureOutput(capture.DstBlock))
            event.ProductMask &= ~HighResCaptureProductFullEquivalent;
    }

    if (event.ProductMask == 0 &&
        event.RejectReason == HighResCaptureRejectReason::None)
    {
        event.SourceKind = HighResCaptureSourceKind::Unknown;
        event.RejectReason = HighResCaptureRejectReason::MissingSourceTexture;
    }
}

bool GLRenderer::TryPromoteCaptureEventFromMainVRAMDisplayEpoch(const sLastDisplayCaptureDebug& capture,
                                                                bool fullDisplay,
                                                                bool sourceAOnly,
                                                                sHighResDisplayCaptureEvent& event)
{
    if (!fullDisplay ||
        !sourceAOnly ||
        capture.DstBlock >= 4 ||
        capture.DstOffset != 0 ||
        capture.UsesSrcB ||
        capture.SrcBUsesTrackedCapture ||
        capture.SrcBSameDstBank ||
        event.RejectReason != HighResCaptureRejectReason::DirtyOrPartialSource ||
        event.SourceKind != HighResCaptureSourceKind::NativeOnlyOutput2D ||
        event.ProductMask != 0)
    {
        return false;
    }

    const auto& epoch = MainVRAMDisplayEpoch[capture.DstBlock];
    if (!epoch.Valid ||
        epoch.CaptureBank != capture.DstBlock ||
        epoch.DstOffset != 0 ||
        epoch.ScreenSwap != event.ScreenSwap ||
        epoch.MainEngineFinalBottom != event.MainEngineFinalBottom ||
        epoch.HasDirtyRows ||
        !(epoch.ProductMask & HighResCaptureProductFullEquivalent) ||
        !IsAcceptedMainVRAMDisplayFullProductSource(epoch.SourceKind) ||
        !MainVRAMDisplayEpochTex[capture.DstBlock])
    {
        return false;
    }

    if (!StoreHighResDisplayCaptureFullProduct(capture.DstBlock,
                                               MainVRAMDisplayEpochTex[capture.DstBlock]))
    {
        return false;
    }

    if (auto* shadow = LCDRouteShadow::Current())
        shadow->glFull[capture.DstBlock] = shadow->glEpoch[capture.DstBlock];
    event.Source3DSerial = epoch.Source3DSerial;
    event.Source3DSceneHash = epoch.Source3DSceneHash;
    event.SourceLayerEnable = epoch.SourceLayerEnable;
    event.SourceBGMode = epoch.SourceBGMode;
    event.SourceVisibleBitmapMask = epoch.SourceVisibleBitmapMask;
    event.SourceDirect3DVisible = epoch.SourceDirect3DVisible;
    event.SourceOBJVisible = epoch.SourceOBJVisible;
    event.SourcePresentationHash = epoch.SourcePresentationHash;
    event.SourceKind = HighResCaptureSourceKind::DerivedMainVRAMDisplayEpoch;
    event.ProductMask = HighResCaptureProductFullEquivalent;
    event.RejectReason = HighResCaptureRejectReason::None;
    return true;
}

void GLRenderer::PublishHighResDisplayCaptureEvent(const sLastDisplayCaptureDebug& capture,
                                                   const sHighResDisplayCaptureEvent& event,
                                                   bool fullDisplay)
{
    StoreWideCapture(capture, event);
    if (capture.CapSize == 0)
    {
        if (capture.DstBlock < 4)
        {
            HighResDisplayCapture256Event[capture.DstBlock] = {};
            MainVRAMDisplayExactProductEvent[capture.DstBlock] = {};
            InvalidateMainVRAMDisplayEpochForBank(capture.DstBlock, 2,
                                                   capture.DstOffset,
                                                   capture.CapSize,
                                                   true);
            InvalidateCaptureBackgroundEpochForBank(capture.DstBlock);
        }
        LastHighResDisplayCaptureEvent = event;
        return;
    }

    if (capture.DstBlock < 4 &&
        (!fullDisplay ||
         capture.DstOffset != 0 ||
         event.RejectReason != HighResCaptureRejectReason::None ||
         !(event.ProductMask & HighResCaptureProductFullEquivalent) ||
         !IsAcceptedMainVRAMDisplayFullProductSource(event.SourceKind) ||
         HighResDisplayCaptureFullTex[capture.DstBlock] == 0))
    {
        MainVRAMDisplayExactProductEvent[capture.DstBlock] = {};
    }

    if (event.RejectReason != HighResCaptureRejectReason::None ||
        !(event.ProductMask & HighResCaptureProductBackground3DUnderlay))
    {
        InvalidateCaptureBackgroundEpochForBank(capture.DstBlock);
        InvalidateMainVRAMDisplayEpochForBank(capture.DstBlock, 3,
                                               capture.DstOffset,
                                               capture.CapSize,
                                               true);
        if (fullDisplay)
            InvalidateCaptureBackgroundEpoch();
    }

    HighResDisplayCapture256Event[capture.DstBlock] = event;
    if (capture.DstBlock < 4 &&
        fullDisplay &&
        capture.DstOffset == 0 &&
        event.RejectReason == HighResCaptureRejectReason::None &&
        (event.ProductMask & HighResCaptureProductFullEquivalent) &&
        IsAcceptedMainVRAMDisplayFullProductSource(event.SourceKind) &&
        HighResDisplayCaptureFullTex[capture.DstBlock] != 0)
    {
        MainVRAMDisplayExactProductEvent[capture.DstBlock] = event;
    }
    if (event.RejectReason == HighResCaptureRejectReason::None &&
        (event.ProductMask & HighResCaptureProductFullEquivalent))
    {
        UpdateMainVRAMDisplayEpochFromEvent(event);
    }
    if (event.RejectReason == HighResCaptureRejectReason::None &&
        (event.ProductMask & HighResCaptureProductBackground3DUnderlay))
    {
        const int routeSlot = event.MainEngineFinalBottom ? 1 : 0;
        UpdateCaptureBackgroundEpochForRoute(routeSlot, event);
    }
    LastHighResDisplayCaptureEvent = event;
}

void GLRenderer::RecordHighResDisplayCaptureEvent(const sLastDisplayCaptureDebug& capture)
{
    GLRenderer2D* sourceRenderer = nullptr;
    sHighResDisplayCaptureEvent event =
        BuildHighResDisplayCaptureEventMetadata(capture, sourceRenderer);

    const bool fullDisplay =
        capture.CapSize == 3 &&
        capture.DstWidth == 256 &&
        capture.DstHeight == 192 &&
        capture.YStart == 0 &&
        capture.YEnd >= 192;
    const bool sourceAOnly = DisplayCaptureLayout::IsFullSourceAOnly(capture.CaptureCnt) && !capture.UsesSrcB;
    const auto storeCapturedRouteProduct = [&]()
    {
        if (!sourceRenderer ||
            !fullDisplay ||
            !sourceAOnly ||
            capture.DstBlock >= 4 ||
            event.RejectReason != HighResCaptureRejectReason::None ||
            !(event.ProductMask & HighResCaptureProductFullEquivalent) ||
            !event.SourceRenderedFullWholeScene ||
            !IsAcceptedMainVRAMDisplayFullProductSource(event.SourceKind) ||
            event.Source3DSerial == 0 ||
            event.Source3DSceneHash == 0 ||
            event.SourcePresentationHash == 0)
        {
            return;
        }

        const GLuint fullProductTex = HighResDisplayCaptureFullTex[event.DstBlock];
        if (!fullProductTex)
            return;

        sourceRenderer->StoreRawCaptureBackedRouteProduct(
            event.MainEngineFinalBottom ? 1 : 0,
            fullProductTex,
            0,
            event.Source3DSerial,
            event.Source3DSceneHash,
            event.DstBlock,
            event.SourcePresentationHash,
            event.SourcePresentationHash,
            0,
            192);
    };
    const auto tagCapturedRouteProduct = [&]()
    {
        if (!sourceRenderer ||
            !fullDisplay ||
            capture.DstBlock >= 4 ||
            event.RejectReason != HighResCaptureRejectReason::None ||
            !(event.ProductMask & HighResCaptureProductFullEquivalent))
        {
            return;
        }

        const int routeSlot = event.MainEngineFinalBottom ? 1 : 0;
        sourceRenderer->NoteCaptureBackedRouteProductCaptured(routeSlot,
                                                              event.Serial,
                                                              event.DstBlock,
                                                              event.SourcePresentationHash,
                                                              event.Source3DSerial,
                                                              event.Source3DSceneHash);
    };

    if (capture.CapSize == 0)
    {
        event.RejectReason = HighResCaptureRejectReason::UnsupportedSize;
        PublishHighResDisplayCaptureEvent(capture, event, fullDisplay);
        tagCapturedRouteProduct();
        return;
    }

    if (capture.DstBlock >= 4)
    {
        event.Valid = false;
        event.RejectReason = HighResCaptureRejectReason::BankInvalidated;
        LastHighResDisplayCaptureEvent = event;
        return;
    }

    if (capture.FinalNativeSourceA)
    {
        event.SourceKind = HighResCaptureSourceKind::Unknown;
        event.ProductMask = 0;
        event.RejectReason = HighResCaptureRejectReason::FinalNativePostprocessSource;
        PublishHighResDisplayCaptureEvent(capture, event, fullDisplay);
        tagCapturedRouteProduct();
        return;
    }

    ClassifyHighResDisplayCaptureEvent(capture, sourceRenderer, fullDisplay, sourceAOnly, event);
    StoreHighResDisplayCaptureEventProducts(capture, event);
    TryPromoteCaptureEventFromMainVRAMDisplayEpoch(capture, fullDisplay, sourceAOnly, event);
    PublishHighResDisplayCaptureEvent(capture, event, fullDisplay);
    storeCapturedRouteProduct();
    tagCapturedRouteProduct();
}

bool GLRenderer::StoreHighResDisplayCaptureBackgroundProduct(u32 captureBank, GLuint sourceTex)
{
    if (captureBank >= 4)
        return false;

    return StoreHighResDisplayCaptureProduct(HighResDisplayCaptureBackgroundFB[captureBank],
                                             HighResDisplayCaptureBackgroundTex[captureBank],
                                             HighResDisplayCaptureBackgroundReadFB,
                                             sourceTex);
}

bool GLRenderer::StoreHighResDisplayCaptureFullProduct(u32 captureBank, GLuint sourceTex)
{
    if (captureBank >= 4)
        return false;

    return StoreHighResDisplayCaptureProduct(HighResDisplayCaptureFullFB[captureBank],
                                             HighResDisplayCaptureFullTex[captureBank],
                                              HighResDisplayCaptureFullReadFB,
                                              sourceTex);
}

bool GLRenderer::StoreHighResDisplayCaptureBackgroundProductFromCaptureOutput(u32 captureBank)
{
    if (captureBank >= 4)
        return false;

    return StoreHighResDisplayCaptureProductFromFramebuffer(HighResDisplayCaptureBackgroundFB[captureBank],
                                                           HighResDisplayCaptureBackgroundTex[captureBank],
                                                           CaptureOutput256FB[captureBank]);
}

bool GLRenderer::StoreHighResDisplayCaptureFullProductFromCaptureOutput(u32 captureBank)
{
    if (captureBank >= 4)
        return false;

    const bool stored = StoreHighResDisplayCaptureProductFromFramebuffer(HighResDisplayCaptureFullFB[captureBank],
                                                                         HighResDisplayCaptureFullTex[captureBank],
                                                                         CaptureOutput256FB[captureBank]);
    if (auto* shadow = LCDRouteShadow::Current(); shadow && stored)
        shadow->glFull[captureBank] = shadow->FullGLBankEvent(captureBank);
    return stored;
}

bool GLRenderer::UpdateCaptureBackgroundEpochForRoute(int routeSlot,
                                                      const sHighResDisplayCaptureEvent& event)
{
    if (routeSlot < 0 ||
        routeSlot >= 2 ||
        event.DstBlock >= 4 ||
        !ActiveCaptureBackgroundEpochTex[routeSlot] ||
        !ActiveCaptureBackgroundEpochFB[routeSlot] ||
        !IsFullDisplayHighResCaptureEventRecord(event, event.DstBlock) ||
        !(event.ProductMask & HighResCaptureProductBackground3DUnderlay))
    {
        return false;
    }

    if (!StoreHighResDisplayCaptureProduct(ActiveCaptureBackgroundEpochFB[routeSlot],
                                           ActiveCaptureBackgroundEpochTex[routeSlot],
                                           HighResDisplayCaptureBackgroundReadFB,
                                           HighResDisplayCaptureBackgroundTex[event.DstBlock]))
    {
        return false;
    }

    auto& epoch = ActiveCaptureBackgroundEpoch[routeSlot];
    epoch.Valid = true;
    epoch.Serial = event.Serial;
    epoch.Source3DSerial = event.Source3DSerial;
    epoch.Source3DSceneHash = event.Source3DSceneHash;
    epoch.CaptureBank = event.DstBlock;
    epoch.DstBlock = event.DstBlock;
    epoch.DstOffset = event.DstOffset;
    epoch.ScreenSwap = event.ScreenSwap;
    epoch.MainEngineFinalBottom = event.MainEngineFinalBottom;
    epoch.ConsumerRouteSlot = static_cast<u32>(routeSlot);
    epoch.SourceKind = event.SourceKind;
    epoch.ProductMask = event.ProductMask;
    epoch.SourceLayerEnable = event.SourceLayerEnable;
    epoch.SourceBGMode = event.SourceBGMode;
    epoch.SourceVisibleBitmapMask = event.SourceVisibleBitmapMask;
    epoch.SourceDirect3DVisible = event.SourceDirect3DVisible;
    epoch.SourceOBJVisible = event.SourceOBJVisible;
    epoch.SourcePresentationHash = event.SourcePresentationHash;
    return true;
}

void GLRenderer::InvalidateCaptureBackgroundEpochForBank(u32 captureBank)
{
    if (captureBank >= 4)
        return;

    for (auto& epoch : ActiveCaptureBackgroundEpoch)
    {
        if (epoch.Valid && epoch.DstBlock == captureBank)
            epoch = {};
    }
}

void GLRenderer::InvalidateCaptureBackgroundEpoch(int routeSlot)
{
    if (routeSlot >= 0 && routeSlot < 2)
    {
        ActiveCaptureBackgroundEpoch[routeSlot] = {};
        return;
    }

    for (auto& epoch : ActiveCaptureBackgroundEpoch)
        epoch = {};
}

bool GLRenderer::StoreHighResDisplayCaptureProduct(GLuint dstFB,
                                                   GLuint dstTex,
                                                   GLuint readFB,
                                                   GLuint sourceTex)
{
    if (!dstFB ||
        !dstTex ||
        !readFB ||
        !sourceTex ||
        !glBlitFramebuffer)
    {
        return false;
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFB);
    glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, sourceTex, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dstFB);
    glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, dstTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glBlitFramebuffer(0, 0, ScreenW, ScreenH,
                      0, 0, ScreenW, ScreenH,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    return true;
}

bool GLRenderer::StoreHighResDisplayCaptureProductFromFramebuffer(GLuint dstFB,
                                                                  GLuint dstTex,
                                                                  GLuint sourceFB)
{
    if (!dstFB ||
        !dstTex ||
        !sourceFB ||
        !glBlitFramebuffer)
    {
        return false;
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, sourceFB);
    glReadBuffer(GL_COLOR_ATTACHMENT0);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dstFB);
    glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, dstTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glBlitFramebuffer(0, 0, ScreenW, ScreenH,
                      0, 0, ScreenW, ScreenH,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    return true;
}

bool GLRenderer::UpdateMainVRAMDisplayEpochFromEvent(const sHighResDisplayCaptureEvent& event)
{
    if (event.DstBlock >= 4 ||
        event.DstOffset != 0 ||
        event.RejectReason != HighResCaptureRejectReason::None ||
        !(event.ProductMask & HighResCaptureProductFullEquivalent) ||
        !IsAcceptedMainVRAMDisplayFullProductSource(event.SourceKind) ||
        !HighResDisplayCaptureFullTex[event.DstBlock] ||
        !MainVRAMDisplayEpochTex[event.DstBlock] ||
        !MainVRAMDisplayEpochFB[event.DstBlock])
    {
        if (event.DstBlock < 4)
            InvalidateMainVRAMDisplayEpochForBank(event.DstBlock, 4,
                                                   event.DstOffset,
                                                   event.CapSize,
                                                   true);
        return false;
    }

    if (event.SourceOBJVisible)
        return false;

    if (!StoreHighResDisplayCaptureProduct(MainVRAMDisplayEpochFB[event.DstBlock],
                                           MainVRAMDisplayEpochTex[event.DstBlock],
                                           HighResDisplayCaptureFullReadFB,
                                           HighResDisplayCaptureFullTex[event.DstBlock]))
    {
        InvalidateMainVRAMDisplayEpochForBank(event.DstBlock, 5,
                                               event.DstOffset,
                                               event.CapSize,
                                               true);
        return false;
    }

    if (auto* shadow = LCDRouteShadow::Current())
        shadow->glEpoch[event.DstBlock] = shadow->glFull[event.DstBlock];
    auto& epoch = MainVRAMDisplayEpoch[event.DstBlock];
    epoch.Valid = true;
    epoch.Serial = event.Serial;
    epoch.Source3DSerial = event.Source3DSerial;
    epoch.Source3DSceneHash = event.Source3DSceneHash;
    epoch.CaptureCnt = event.CaptureCnt;
    epoch.CaptureBank = event.DstBlock;
    epoch.DstOffset = event.DstOffset;
    epoch.ScreenSwap = event.ScreenSwap;
    epoch.MainEngineFinalBottom = event.MainEngineFinalBottom;
    epoch.SourceKind = event.SourceKind;
    epoch.ProductMask = event.ProductMask;
    epoch.SourceLayerEnable = event.SourceLayerEnable;
    epoch.SourceBGMode = event.SourceBGMode;
    epoch.SourceVisibleBitmapMask = event.SourceVisibleBitmapMask;
    epoch.SourceDirect3DVisible = event.SourceDirect3DVisible;
    epoch.SourceOBJVisible = event.SourceOBJVisible;
    epoch.SourcePresentationHash = event.SourcePresentationHash;
    epoch.HasDirtyRows = false;
    epoch.DirtyYStart = 192;
    epoch.DirtyYEnd = 0;
    return true;
}

void GLRenderer::InvalidateMainVRAMDisplayEpochForBank(u32 captureBank,
                                                       u32 reason,
                                                       u32 start,
                                                       u32 len,
                                                       bool complete)
{
    if (captureBank >= 4)
        return;

    MainVRAMDisplayEpochInvalidationDebug.Reason = reason;
    MainVRAMDisplayEpochInvalidationDebug.Bank = captureBank;
    MainVRAMDisplayEpochInvalidationDebug.Start = start;
    MainVRAMDisplayEpochInvalidationDebug.Len = len;
    MainVRAMDisplayEpochInvalidationDebug.Complete = complete;
    MainVRAMDisplayEpoch[captureBank] = {};
}

bool GLRenderer::IsFullDisplaySourceACaptureRecord(const sLastDisplayCaptureDebug& capture,
                                                   u32 expectedBlock) const
{
    return capture.Valid &&
           capture.DstBlock == expectedBlock &&
           capture.DstWidth == 256 &&
           capture.DstHeight == 192 &&
           capture.YStart == 0 &&
           capture.YEnd >= 192 &&
           DisplayCaptureLayout::IsFullSourceAOnly(capture.CaptureCnt);
}

bool GLRenderer::IsFullDisplayHighResCaptureEventRecord(const sHighResDisplayCaptureEvent& event,
                                                        u32 expectedBlock) const
{
    return event.Valid &&
           event.DstBlock == expectedBlock &&
           event.DstWidth == 256 &&
           event.DstHeight == 192 &&
           event.YStart == 0 &&
           event.YEnd >= 192 &&
           DisplayCaptureLayout::IsFullSourceAOnly(event.CaptureCnt);
}

bool GLRenderer::IsFullDisplayHighResCaptureExactReplacementRecord(
    const sHighResDisplayCaptureEvent& event,
    u32 expectedBlock) const
{
    return event.Valid &&
           event.DstBlock == expectedBlock &&
           event.DstWidth == 256 &&
           event.DstHeight == 192 &&
           event.YStart == 0 &&
           event.YEnd >= 192;
}

u32 GLRenderer::DisplayCapture256ValidMask() const
{
    u32 mask = 0;
    for (u32 block = 0; block < 4; block++)
    {
        if (LastDisplayCapture256Debug[block].Valid)
            mask |= 1u << block;
    }

    return mask;
}

u32 GLRenderer::DisplayCapture256FullSourceAMask() const
{
    u32 mask = 0;
    for (u32 block = 0; block < 4; block++)
    {
        if (IsFullDisplaySourceACaptureRecord(LastDisplayCapture256Debug[block], block))
            mask |= 1u << block;
    }

    return mask;
}

u32 GLRenderer::HighResDisplayCapture256ValidMask() const
{
    u32 mask = 0;
    for (u32 block = 0; block < 4; block++)
    {
        if (HighResDisplayCapture256Event[block].Valid)
            mask |= 1u << block;
    }

    return mask;
}

u32 GLRenderer::HighResDisplayCapture256SourceKindMask(HighResCaptureSourceKind sourceKind) const
{
    u32 mask = 0;
    for (u32 block = 0; block < 4; block++)
    {
        if (HighResDisplayCapture256Event[block].Valid &&
            HighResDisplayCapture256Event[block].SourceKind == sourceKind)
        {
            mask |= 1u << block;
        }
    }

    return mask;
}

u32 GLRenderer::HighResDisplayCapture256ProductMask(u32 productMask) const
{
    u32 mask = 0;
    for (u32 block = 0; block < 4; block++)
    {
        if (HighResDisplayCapture256Event[block].Valid &&
            (HighResDisplayCapture256Event[block].ProductMask & productMask))
        {
            mask |= 1u << block;
        }
    }

    return mask;
}

bool GLRenderer::GetHighResDisplayCaptureEventForBG(u32 type,
                                                    u32 tileOffset,
                                                    u64& serial,
                                                    u32& sourceKind,
                                                    u32& productMask,
                                                    u32& rejectReason) const
{
    serial = 0;
    sourceKind = static_cast<u32>(HighResCaptureSourceKind::None);
    productMask = 0;
    rejectReason = static_cast<u32>(HighResCaptureRejectReason::None);

    if (type != 8)
    {
        rejectReason = static_cast<u32>(HighResCaptureRejectReason::UnsupportedSize);
        return false;
    }

    const u32 captureBank = tileOffset & 0x3;
    const auto& event = HighResDisplayCapture256Event[captureBank];
    serial = event.Serial;
    sourceKind = static_cast<u32>(event.SourceKind);
    productMask = event.ProductMask;
    rejectReason = static_cast<u32>(event.RejectReason);

    if (!IsFullDisplayHighResCaptureEventRecord(event, captureBank))
    {
        if (rejectReason == static_cast<u32>(HighResCaptureRejectReason::None))
            rejectReason = static_cast<u32>(HighResCaptureRejectReason::BankInvalidated);
        return false;
    }

    return true;
}

GLuint GLRenderer::GetHighResDisplayCaptureBackgroundTexForBG(u32 type,
                                                              u32 tileOffset,
                                                              u64& serial,
                                                              u32& sourceKind,
                                                              u32& productMask,
                                                              u32& rejectReason) const
{
    if (!GetHighResDisplayCaptureEventForBG(type, tileOffset, serial, sourceKind, productMask, rejectReason))
        return 0;

    if ((productMask & HighResCaptureProductBackground3DUnderlay) == 0)
        return 0;

    const u32 captureBank = tileOffset & 0x3;
    if (captureBank >= 4)
        return 0;

    return HighResDisplayCaptureBackgroundTex[captureBank];
}

GLuint GLRenderer::GetHighResDisplayCaptureFullTexForBG(u32 type,
                                                        u32 tileOffset,
                                                        u64& serial,
                                                        u32& sourceKind,
                                                        u32& productMask,
                                                        u32& rejectReason) const
{
    if (!GetHighResDisplayCaptureEventForBG(type, tileOffset, serial, sourceKind, productMask, rejectReason))
        return 0;

    if ((productMask & HighResCaptureProductFullEquivalent) == 0)
        return 0;

    const u32 captureBank = tileOffset & 0x3;
    if (captureBank >= 4)
        return 0;

    return HighResDisplayCaptureFullTex[captureBank];
}

bool GLRenderer::IsCurrentSourceAOnlyFullDisplayCaptureBlock(u32 captureBank) const
{
    const u32 currentDstBank = DisplayCaptureLayout::Decode(GPU.CaptureCnt).Bank;
    if (GPU.CaptureEnable &&
        currentDstBank == captureBank &&
        DisplayCaptureLayout::IsFullCompositeAOnly(GPU.CaptureCnt))
        return true;

    return LastDisplayCaptureDebug.Valid &&
           LastDisplayCaptureDebug.DstBlock == captureBank &&
           DisplayCaptureLayout::IsFullCompositeAOnly(LastDisplayCaptureDebug.CaptureCnt);
}

bool GLRenderer::IsCurrentSourceAOnlyFullDisplayCaptureBG(u32 type, u32 tileOffset) const
{
    if (type != 8)
        return false;

    return IsCurrentSourceAOnlyFullDisplayCaptureBlock(tileOffset & 0x3);
}

bool GLRenderer::IsCurrentSourceAOnlyFullDisplayCaptureOBJ(u32 type, u32 tileStride) const
{
    if (type == 3)
        return IsCurrentSourceAOnlyFullDisplayCaptureBlock((tileStride >> 2) & 0x3);
    if (type == 4)
        return IsCurrentSourceAOnlyFullDisplayCaptureBlock(tileStride & 0x3);
    return false;
}

bool GLRenderer::IsCurrentFullDisplayCaptureFromSourceABlock(u32 captureBank) const
{
    const u32 currentDstBank = DisplayCaptureLayout::Decode(GPU.CaptureCnt).Bank;
    if (GPU.CaptureEnable &&
        currentDstBank == captureBank &&
        DisplayCaptureLayout::IsFullSourceAOnly(GPU.CaptureCnt))
        return true;

    if (captureBank >= 4)
        return false;

    return IsFullDisplaySourceACaptureRecord(LastDisplayCapture256Debug[captureBank], captureBank);
}

bool GLRenderer::IsCurrentFullDisplayCaptureFromSourceABG(u32 type, u32 tileOffset) const
{
    if (type != 8)
        return false;

    return IsCurrentFullDisplayCaptureFromSourceABlock(tileOffset & 0x3);
}

bool GLRenderer::NeedsShaderCompile()
{
    return Rend3D->NeedsShaderCompile();
}

void GLRenderer::ShaderCompileStep(int& current, int& count)
{
    Rend3D->ShaderCompileStep(current, count);
    if (RestoreRasterAfterCompile && !NeedsShaderCompile())
    {
        RestoreRasterAfterCompile = false;
        Start3DRendering();
    }
}

}
