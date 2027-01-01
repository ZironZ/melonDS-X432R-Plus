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

#include "OBJSourceLayout.h"
#include "OBJSourceLayoutShader.h"
#include "OBJSourceSamplingShader.h"
#include "SourceReconstructionShader.h"
#include "PixelCenterSamplingShader.h"
#include "PixelCenterSampling.h"
#include "AffineScanlinePresentation.h"
#include "OBJGeometry.h"
#include "LocalizedOBJPresentation.h"
#include "TextBGScanline.h"
#include <algorithm>
#include <assert.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include "GPU_OpenGL.h"
#include "CapturePresentation.h"
#include "GPU2D_OpenGL.h"
#include "AffineLayerStack.h"
#include "BGSourceShader.h"
#include "LCDRouteShadow.h"
#include "GPU2D_OpenGL_Internal.h"
#include "BitmapRowSampling.h"
#include "WholeSceneOpaqueAssemblyPolicy.h"
#include "WideWindowPolicy.h"
#include "WindowScanlineLatch.h"
#include "WideMelon.h"
#include "WideCoverPolicy.h"
#include "WideCoverOBJ.h"
#include "GPU.h"
#include "GPU3D.h"
#include "OpenGLSupport.h"
#include "OpenGLProgramBatch.h"
#include "WholeSceneCompositorInput.h"
#include "ResolvedOBJShader.h"
#include "LayerCompositionShader.h"
#include "BGSourceFilteringShader.h"
namespace melonDS
{

using GL2D::glDefaultTexParams;
using Platform::Log;
using Platform::LogLevel;

#include "OpenGL_shaders/2DLayerPreVS.h"
#include "OpenGL_shaders/2DLayerPreFS.h"
#include "OpenGL_shaders/2DSpritePreVS.h"
#include "OpenGL_shaders/2DSpritePreFS.h"
#include "OpenGL_shaders/2DSpriteVS.h"
#include "OpenGL_shaders/2DSpriteFS.h"
#include "OpenGL_shaders/2DCompositorVS.h"
#include "OpenGL_shaders/2DCompositorFS.h"
#include "OpenGL_shaders/2DNativePrepassFS.h"
#include "OpenGL_shaders/2DFilterInputChangeFS.h"
#include "OpenGL_shaders/2DNativeUpscaleFS.h"
#include "OpenGL_shaders/2DNativeBoundaryGuardFS.h"
#include "OpenGL_shaders/2DNativeResolveFS.h"
#include "OpenGL_shaders/2DOrdinaryOBJBandPresentationFS.h"
#include "OpenGL_shaders/2DOrdinaryOBJSpecialCompositeFS.h"
#include "OpenGL_shaders/2DResolvedOBJMergeFS.h"
#include "OpenGL_shaders/2DStrictAffineOrdinaryOBJCompositeFS.h"
#include "OpenGL_shaders/2DStrictAffineMaskedOBJMaskFS.h"
#include "OpenGL_shaders/2DStrictAffineMaskedOBJMLAAFS.h"
#include "OpenGL_shaders/2DAffineOBJPresentationCompositeFS.h"
#include "OpenGL_shaders/2DNative3DResolveFS.h"
#include "OpenGL_shaders/2DOverlayEndpointFS.h"
#include "OpenGL_shaders/2DOverlayBaselineCompositeFS.h"
#include "OpenGL_shaders/2DOverlayCompositeFS.h"
#include "OpenGL_shaders/2DOverlayDebugFS.h"
#include "OpenGL_shaders/2DMasterBrightnessFS.h"
#include "OpenGL_shaders/2DFullscreenPassVS.h"
#include "OpenGL_shaders/2DRGBAToYUVAFS.h"
#include "OpenGL_shaders/2DSpline36FS.h"
#include "OpenGL_shaders/2DArtCNN_YUVAToRGBA2xFS.h"
#include "OpenGL_shaders/2DAlphaReplaceFS.h"
#include "OpenGL_shaders/2DMidpointAlphaFS.h"
#include "OpenGL_shaders/2DReconstructionAlphaFS.h"
#include "OpenGL_shaders/2DTransparentRGBPadFS.h"
#include "OpenGL_shaders/2DOpaqueOBJAssemblyFS.h"
#include "OpenGL_shaders/2DXBRZ_PreprocessFS.h"
#include "OpenGL_shaders/2DXBRZ_FreescaleFS.h"

namespace
{
constexpr u32 kDisplayWindowMask = 0xE000u; // WIN0, WIN1, OBJ window
constexpr u32 kWholeSceneDirtyDispCntLayer = 1u << 0;
constexpr u32 kWholeSceneDirtyDispCntCompositor = 1u << 1;
constexpr u32 kWholeSceneDirtyLayerEnable = 1u << 2;
constexpr u32 kWholeSceneDirtyUnitEnable = 1u << 3;
constexpr u32 kWholeSceneDirtyForcedBlank = 1u << 4;
constexpr u32 kWholeSceneDirtyBGCntLayer = 1u << 5;
constexpr u32 kWholeSceneDirtyBGCntCompositor = 1u << 6;
constexpr u32 kWholeSceneDirtyBlend = 1u << 7;
constexpr u32 kWholeSceneDirtyParentPartial = 1u << 8;

constexpr u32 kWholeSceneMiscUnitEnable = 1u << 0;
constexpr u32 kWholeSceneMiscForcedBlank = 1u << 1;
constexpr u32 kWholeSceneMiscBlendCnt = 1u << 2;
constexpr u32 kWholeSceneMiscEVA = 1u << 3;
constexpr u32 kWholeSceneMiscEVB = 1u << 4;
constexpr u32 kWholeSceneMiscEVY = 1u << 5;
constexpr u32 kWholeSceneMiscParentPartial = 1u << 6;

// Decoded tiles (2/3) and VRAM bitmaps (4/5) share affine sampling.
// Live 3D and retained captures have independent source lifetimes.
constexpr bool IsAffineBGSource(u32 type)
{
    return type >= 2 && type <= 5;
}

// Keep these values synchronized with AffineOBJCoverage_* in 2DSpriteFS.
constexpr int kAffineOBJCoverageWindow = 10;
constexpr int kAffineOBJCoverageScalerAlpha = 1;
constexpr int kAffineOBJCoverageNativeAlpha = 5;
constexpr int kAffineOBJCoverageScalerContour = 6;
constexpr int kAffineOBJCoverageSpline36Contour = 7;

int ChooseAffineOBJOutputGridCoverageMode(bool xbrzSource)
{
    // xBRZ's RGB and alpha are one coherent edge-directed reconstruction.
    // Other scaler families require an explicit presentation option before
    // reconstructed alpha may replace native DS silhouette authority.
    return xbrzSource ? kAffineOBJCoverageScalerAlpha
                      : kAffineOBJCoverageNativeAlpha;
}

int ChooseAffineOBJSubpixelCoverageMode(bool scalerAlpha)
{
    // Spline36 reconstructs a continuous source-mask signal, not transformed
    // output-pixel area coverage. Its positive exterior lobes become a dark
    // ridge when they are blended and DS-quantized before the 2x box resolve.
    // Use the reconstructed 0.5 contour as binary subpixel support instead;
    // the four completed subpixels then own the final area integration.
    return scalerAlpha ? 0 : kAffineOBJCoverageSpline36Contour;
}

u32 HashPresentationValue(u32 hash, u32 value)
{
    hash ^= value;
    hash *= 16777619u;
    return hash;
}

u64 ElapsedUS(std::chrono::steady_clock::time_point start)
{
    return static_cast<u64>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count());
}

constexpr u32 kWholeSceneHybridFragmentationGuardThreshold = 8;
constexpr u32 kWholeSceneStreamingBitmapFragmentationGuardThreshold =
    kWholeSceneHybridFragmentationGuardThreshold;
constexpr u32 kWholeSceneCurrentFragmentationGuardThreshold = 64;
constexpr u32 kWholeSceneHybridFragmentationGuardHoldFrames = 12;
constexpr u32 kWholeSceneCurrentFragmentationGuardHoldFrames = 12;

}



GLRenderer2D::GLRenderer2D(melonDS::GPU2D& gpu2D, GLRenderer& parent)
    : Renderer2D(gpu2D), Parent(parent)
{
    ScaleFactor = 0;
    WholeSceneScaleRequested = false;
    WholeSceneScaleSourceBoundaryGuard = false;
    WholeSceneScaleMode = RendererSettings::WholeScene2DScaleMode::LegacyNativeUpscale;
    WholeSceneScaleAlgorithm = RendererSettings::GLScaleAlgorithm::Spline36;
    WholeSceneScaleFragmentationFallback = RendererSettings::WholeScene2DFragmentationFallback::Off;
    WholeSceneScaleExactFinalFallback = false;
    WholeSceneScaleForegroundOverlay = false;
    WholeSceneScaleCaptureBacked = false;
    WholeSceneScaleDebugTint = false;
    WholeSceneScaleNoWrapFilterTaps = true;
    WholeSceneScaleFinalUpscaleRender3DNative = false;
    WholeSceneScaleFinalUpscale3DFilter = RendererSettings::FinalUpscale3DDownsampleFilter::Area;
    WholeSceneScaleFinalUpscale3DCoverageAware = false;
    WholeSceneScaleFinalUpscale3DRepresentativeSemantics = true;
    WholeSceneScaleFinalUpscale3DSplitSemantics = false;
    WholeSceneScaleFinalUpscale3DSharpenSplitCoverage = false;
    WholeSceneScaleOverlayLegacyUnderlay = false;
    WholeSceneScaleHybridWindowEdgeAssist = false;
    WholeSceneScaleHybridTarget2AlphaBlendAssist = false;
    WholeSceneScaleHybridNativeEffectGuard = true;
    WholeSceneScaleHybridForeground2DBase = false;
    WholeSceneScaleHybridCleanLegacyCandidate = false;
    WholeSceneScaleHybridStrictAffineHighRes = false;
    WholeSceneScaleHybridStrictAffineSourceEnhancement = false;
    WholeSceneScaleHybridStrictAffineOBJSubpixel2x = false;
    WholeSceneScaleHybridStrictAffineTopTextBG = false;
    WholeSceneScaleHybridStrictAffineMaskedOBJMLAA = false;
    ResetStrictAffineGeometryDemand();
    WholeSceneDebugViewsActive.store(false, std::memory_order_relaxed);
    WholeSceneScaleState = WholeSceneScaleEligibility::ScreenUnavailable;
    PreparedPresentation = {};
    WholeSceneTrace = {};
    WholeScenePlan = {};
    WholeSceneExecutionTrace = {};
    StrictAffineOrderedAssessment = {};
    WholeScenePhysicalPresentationBrightnessActive = false;
    WholeScenePhysicalPresentationBrightnessNextActive = false;
    WholeScenePhysicalPresentationBrightnessState = 0;
    WholeScenePhysicalPresentationBrightnessNextState = 0;
    WholeSceneDebugPoison = {};
    WholeSceneUpdateTiming = {};
    WholeSceneCurrentUpdateDebugTrace = {};
    WholeScenePreviousUpdateDebugTrace = {};
    WholeSceneCurrentFramePartialComposites = 0;
    WholeScenePreviousFramePartialComposites = 0;
    WholeSceneHybridFragmentationGuardFrames = 0;
    WholeSceneCurrentFragmentationGuardFrames = 0;
    WholeSceneCaptureBackedHandoffGuardFrames = 0;
    WholeSceneHybridFragmentationGuardTripped = false;
    WholeSceneCurrentFragmentationGuardTripped = false;
    WholeSceneFullFrameFinalizerUnsafeFrame = false;
    WholeSceneOverlayEndpointsValid = false;
    WholeSceneOverlayEndpointSourceTex = 0;
    WholeSceneSourceABlitFB = 0;
    for (int i = 0; i < kCaptureBackedHandoffRouteSlots; i++)
    {
        CaptureBackedRouteGL[i] = {};
        CaptureBackedRoute[i] = {};
    }
    CaptureBackedHandoff.CurrentKey = {};
    CaptureBackedHandoff.ReuseDecision = CaptureBackedHandoffReuseReason::None;
    CaptureBackedHandoff.FrameSerial = 0;
    CaptureBackedHandoff.BackgroundUpdated = false;
    CaptureBackedHandoff.CurrentSlot = 0;
    DeferredLayerPrerenderDirty = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        DeferredLayerPrerenderFirstRow[layer] = -1;
        DeferredLayerPrerenderLastRow[layer] = -1;
    }
}

static std::string WithCachedOBJArtwork(std::string source)
{
#include "OpenGL_shaders/CachedOBJArtwork.h"
    const std::string marker = "// CACHED_OBJ_ARTWORK";
    source.replace(source.find(marker), marker.size(), kCachedOBJArtwork);
    return source;
}

static std::string CompositorFragmentSource(bool enhanced)
{
#include "OpenGL_shaders/AffineOBJStack.h"
    std::string source = k2DCompositorFS;
    if (!enhanced)
        source.insert(source.find('\n') + 1, "#define STANDARD_COMPOSITOR\n");
    const std::string marker = "// AFFINE_OBJ_STACK";
    source.replace(source.find(marker), marker.size(), kAffineOBJStack);
    return WithCachedOBJArtwork(WithPixelCenterSampling(WithResolvedOrdinaryOBJ(
        WithBGSourceFiltering(WithLayerCompositionRules(source)))));
}

static bool AddCompositor(OpenGL::ProgramBatch& programs, GLuint& shader, bool enhanced)
{
    return programs.Add(shader,
                      k2DCompositorVS, CompositorFragmentSource(enhanced).c_str(),
                      enhanced ? "2DCompositorShader" : "2DStandardCompositorShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0},
                       {"oPresentation", 1},
                       {"oPresentationUnderlay", 2},
                       {"oOverlapSemantic", 3},
                       {"oOverlapUnderlay", 4},
                       {"oOverlapDecisions", 5}});
}

void GLRenderer2D::CompositorProgram::BindInputs()
{
    GLint uniloc;
    glUseProgram(Shader);

    uniloc = glGetUniformLocation(Shader, "BGLayerTex[0]");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(Shader, "BGLayerTex[1]");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(Shader, "BGLayerTex[2]");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(Shader, "BGLayerTex[3]");
    glUniform1i(uniloc, 3);
    uniloc = glGetUniformLocation(Shader, "OBJLayerTex");
    glUniform1i(uniloc, 4);
    uniloc = glGetUniformLocation(Shader, "Capture128Tex");
    glUniform1i(uniloc, 5);
    uniloc = glGetUniformLocation(Shader, "Capture256Tex");
    glUniform1i(uniloc, 6);
    uniloc = glGetUniformLocation(Shader, "StackArtwork");
    glUniform1i(uniloc, 7);
    uniloc = glGetUniformLocation(Shader, "BGLayerMetaTex[0]");
    glUniform1i(uniloc, 8);
    uniloc = glGetUniformLocation(Shader, "BGLayerMetaTex[1]");
    glUniform1i(uniloc, 9);
    uniloc = glGetUniformLocation(Shader, "BGLayerMetaTex[2]");
    glUniform1i(uniloc, 10);
    uniloc = glGetUniformLocation(Shader, "BGLayerMetaTex[3]");
    glUniform1i(uniloc, 11);
    uniloc = glGetUniformLocation(Shader, "Direct3DCoverageTex");
    glUniform1i(uniloc, 12);
    uniloc = glGetUniformLocation(Shader, "EnhancedBGLayerTex[0]");
    glUniform1i(uniloc, 13);
    uniloc = glGetUniformLocation(Shader, "EnhancedBGLayerTex[1]");
    glUniform1i(uniloc, 14);
    uniloc = glGetUniformLocation(Shader, "EnhancedBGLayerTex[2]");
    glUniform1i(uniloc, 15);
    uniloc = glGetUniformLocation(Shader, "EnhancedBGLayerTex[3]");
    glUniform1i(uniloc, 16);
    uniloc = glGetUniformLocation(Shader,
                                 "XBRZPresentationOBJLayerTex");
    glUniform1i(uniloc, 17);
    glUniform1i(glGetUniformLocation(Shader, "OrdinaryPresentationTex"), 18);
    glUniform1i(glGetUniformLocation(Shader, "NativeOrdinaryOBJLayerTex"), 19);
    const GLuint spriteBlock = glGetUniformBlockIndex(Shader, "ubSpriteConfig");
    if (spriteBlock != GL_INVALID_INDEX)
        glUniformBlockBinding(Shader, spriteBlock, 21);
    StackSettings = glGetUniformLocation(Shader, "uStackSettings");
    StackBounds = glGetUniformLocation(Shader, "uStackBounds");
    StackSources = glGetUniformLocation(Shader, "uStackSources");
    IsolatedAffineULoc = glGetUniformLocation(Shader, "uIsolatedAffine");
    OrdinaryUnderlayULoc = glGetUniformLocation(Shader, "uOrdinaryUnderlay");

    uniloc = glGetUniformBlockIndex(Shader, "ubBGConfig");
    glUniformBlockBinding(Shader, uniloc, 20);
    uniloc = glGetUniformBlockIndex(Shader, "ubScanlineConfig");
    glUniformBlockBinding(Shader, uniloc, 22);
    uniloc = glGetUniformBlockIndex(Shader, "ubCompositorConfig");
    glUniformBlockBinding(Shader, uniloc, 23);

    ScaleULoc = glGetUniformLocation(Shader, "uScaleFactor");
    OBJNativeResolutionULoc = glGetUniformLocation(Shader, "uOBJNativeResolution");
    LayerFilterModeULoc = glGetUniformLocation(Shader, "uLayerFilterMode");
    LayerFilterNoWrapULoc = glGetUniformLocation(Shader, "uLayerFilterNoWrap");
    AffineSourceEnhancementOnlyULoc =
        glGetUniformLocation(Shader, "uAffineSourceEnhancementOnly");
    EnhancedBGMaskULoc =
        glGetUniformLocation(Shader, "uEnhancedBGMask");
    DebugTintULoc = glGetUniformLocation(Shader, "uDebugTintBySource");
    Split3DSemanticsULoc = glGetUniformLocation(Shader, "uSplit3DSemantics");
    SharpenSplit3DCoverageULoc = glGetUniformLocation(Shader, "uSharpenSplit3DCoverage");
    UseEnhancedOBJPresentationCoverageULoc =
        glGetUniformLocation(Shader,
                             "uUseEnhancedOBJPresentationCoverage");
    UseXBRZPresentationContourULoc =
        glGetUniformLocation(Shader,
                             "uUseXBRZPresentationContour");
    PresentationContourPremultipliedULoc =
        glGetUniformLocation(Shader,
                             "uPresentationContourPremultiplied");
    BilinearAffineBGPresentationULoc =
        glGetUniformLocation(Shader,
                             "uBilinearAffineBGPresentation");
    WindowedAffineFilterInputULoc = glGetUniformLocation(Shader, "uWindowedAffineFilterInput");
    EnhancedBGCoverageMaskULoc =
        glGetUniformLocation(Shader,
                             "uEnhancedBGCoverageMask");
    ReconstructedBGCandidateMaskULoc =
        glGetUniformLocation(Shader,
                             "uReconstructedBGCandidateMask");
    AffineConstantBackdropProofMaskULoc =
        glGetUniformLocation(Shader,
                             "uAffineConstantBackdropProofMask");
    Direct3DEndpointModeULoc =
        glGetUniformLocation(Shader, "uDirect3DEndpointMode");
    UseScanlineStateULoc =
        glGetUniformLocation(Shader,
                             "uUseScanlineCompositorState");
    UseScanlineBlendStateULoc = glGetUniformLocation(Shader, "uUseScanlineBlendState");
    ForceOBJDisabledULoc =
        glGetUniformLocation(Shader, "uForceOBJDisabled");
}

bool GLRenderer2D::SelectCompositor(bool enhanced, GLRenderer2D& other)
{
    auto& selected = enhanced ? EnhancedCompositor : StandardCompositor;
    if (!selected.Shader)
    {
        OpenGL::ProgramBatch programs;
        if (!AddCompositor(programs, selected.Shader, enhanced) || !programs.Finish())
            return false;
        selected.BindInputs();
    }
    Compositor = other.Compositor = &selected;
    return true;
}

bool GLRenderer2D::InitShaders(bool enhanced)
{
    GLint uniloc;

    OpenGL::ProgramBatch programs;

    if (!programs.Add(LayerPreShader,
                      k2DLayerPreVS, WithBGSourceTexel(k2DLayerPreFS),
                      "2DLayerPreShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}, {"oMeta", 1}}))
        return false;

    if (!programs.Add(SpritePreShader,
                      k2DSpritePreVS, WithOBJSourceLayout(k2DSpritePreFS).c_str(),
                      "2DSpritePreShader",
                      {{"vPosition", 0}, {"vSpriteIndex", 1}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(SpriteShader,
                      k2DSpriteVS, WithCachedOBJArtwork(WithOBJSourceSampling(WithPixelCenterSampling(k2DSpriteFS))).c_str(),
                      "2DSpriteShader",
                      {{"vPosition", 0}, {"vTexcoord", 1}, {"vSpriteIndex", 2}},
                      {{"oColor", 0}, {"oFlags", 1}, {"oCoverage", 2}}))
        return false;

    Compositor = enhanced ? &EnhancedCompositor : &StandardCompositor;
    if (!AddCompositor(programs, Compositor->Shader, enhanced)) return false;

    if (!programs.Add(NativePrepassShader,
                      k2DCompositorVS, k2DNativePrepassFS,
                      "2DNativePrepassShader",
                      {{"vPosition", 0}},
                      {{"oFinalColor", 0}, {"oTopColor", 1},
                       {"oSecondColor", 2}, {"oMeta", 3}}))
        return false;

    if (!programs.Add(NativeUpscaleShader,
                      k2DCompositorVS, k2DNativeUpscaleFS,
                      "2DNativeUpscaleShader",
                      {{"vPosition", 0}},
                      {{"oTopColor", 0}, {"oSecondColor", 1}, {"oMeta", 2}, {"oCoverage", 3}}))
        return false;

    if (!programs.Add(NativeBoundaryGuardShader,
                      k2DCompositorVS, k2DNativeBoundaryGuardFS,
                      "2DNativeBoundaryGuardShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(NativeResolveShader,
                      k2DCompositorVS, WithLayerCompositionRules(k2DNativeResolveFS).c_str(),
                      "2DNativeResolveShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(
            OrdinaryOBJBandPresentationShader,
            k2DFullscreenPassVS,
            k2DOrdinaryOBJBandPresentationFS,
            "2DOrdinaryOBJBandPresentationShader",
            {{"vPosition", 0}},
            {{"oColor", 0}}))
        return false;

    if (!programs.Add(
            OrdinaryOBJSpecialCompositeShader,
            k2DFullscreenPassVS,
            k2DOrdinaryOBJSpecialCompositeFS,
            "2DOrdinaryOBJSpecialCompositeShader",
            {{"vPosition", 0}},
            {{"oColor", 0}}))
        return false;

    if (!programs.Add(
            ResolvedOBJMergeShader,
            k2DFullscreenPassVS,
            k2DResolvedOBJMergeFS,
            "2DResolvedOBJMergeShader",
            {{"vPosition", 0}},
            {{"oColor", 0}, {"oFlags", 1}, {"oCoverage", 2}}))
        return false;

    if (!programs.Add(
            StrictAffineOrdinaryOBJCompositeShader,
            k2DFullscreenPassVS,
            k2DStrictAffineOrdinaryOBJCompositeFS,
            "2DStrictAffineOrdinaryOBJCompositeShader",
            {{"vPosition", 0}},
            {{"oColor", 0}}))
        return false;

    if (!programs.Add(
            AffineOBJPresentationCompositeShader,
            k2DFullscreenPassVS,
            k2DAffineOBJPresentationCompositeFS,
            "2DAffineOBJPresentationCompositeShader",
            {{"vPosition", 0}},
            {{"oColor", 0}}))
        return false;

    if (!programs.Add(
            StrictAffineMaskedOBJMaskShader,
            k2DFullscreenPassVS,
            k2DStrictAffineMaskedOBJMaskFS,
            "2DStrictAffineMaskedOBJMaskShader",
            {{"vPosition", 0}},
            {{"oColor", 0}}))
        return false;

    if (!programs.Add(
            StrictAffineMaskedOBJMLAAShader,
            k2DFullscreenPassVS,
            k2DStrictAffineMaskedOBJMLAAFS,
            "2DStrictAffineMaskedOBJMLAAShader",
            {{"vPosition", 0}},
            {{"oColor", 0}}))
        return false;

    if (!programs.Add(Native3DResolveShader,
                      k2DCompositorVS, k2DNative3DResolveFS,
                      "2DNative3DResolveShader",
                      {{"vPosition", 0}},
                      {{"oVisualResolve", 0}, {"oSemantics", 1}, {"oCompositorInput", 2}}))
        return false;

    if (!programs.Add(OverlayEndpointShader,
                      k2DFullscreenPassVS, k2DOverlayEndpointFS,
                      "2DOverlayEndpointShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(OverlayCompositeShader,
                      k2DFullscreenPassVS, k2DOverlayBaselineCompositeFS,
                      "2DOverlayCompositeShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(OverlayHybridCompositeShader,
                      k2DFullscreenPassVS, k2DOverlayCompositeFS,
                      "2DOverlayHybridCompositeShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(OverlayDebugShader,
                      k2DFullscreenPassVS, k2DOverlayDebugFS,
                      "2DOverlayDebugShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(MasterBrightnessShader,
                      k2DFullscreenPassVS, k2DMasterBrightnessFS,
                      "2DMasterBrightnessShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(RGBAToYUVAShader,
                      k2DFullscreenPassVS, k2DRGBAToYUVAFS,
                      "2DRGBAToYUVAShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(FilterInputChangeShader,
                      k2DFullscreenPassVS, k2DFilterInputChangeFS,
                      "2DFilterInputChangeShader", {{"vPosition", 0}}, {}))
        return false;
    if (!programs.Add(Spline36Shader,
                      k2DFullscreenPassVS, k2DSpline36FS,
                      "2DSpline36Shader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(ArtCNNYUVAToRGBA2xShader,
                      k2DFullscreenPassVS, k2DArtCNN_YUVAToRGBA2xFS,
                      "2DArtCNNYUVAToRGBA2xShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(AlphaReplaceShader,
                      k2DFullscreenPassVS, k2DAlphaReplaceFS,
                      "2DAlphaReplaceShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(ReconstructionAlphaShader,
            k2DFullscreenPassVS, k2DReconstructionAlphaFS, "2DReconstructionAlphaShader",
            {{"vPosition", 0}}, {{"oColor", 0}})) return false;

    if (!programs.Add(MidpointAlphaShader,
                      k2DFullscreenPassVS, k2DMidpointAlphaFS,
                      "2DMidpointAlphaShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(OpaqueOBJAssemblyShader,
            k2DFullscreenPassVS, k2DOpaqueOBJAssemblyFS, "2DOpaqueOBJAssemblyShader",
            {{"vPosition", 0}}, {{"oColor", 0}})) return false;

    if (!programs.Add(TransparentRGBPadShader,
                      k2DFullscreenPassVS, WithTransparentRGBPadding(k2DTransparentRGBPadFS).c_str(),
                      "2DTransparentRGBPadShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(XBRZPreprocessShader,
                      k2DFullscreenPassVS, k2DXBRZ_PreprocessFS,
                      "2DXBRZPreprocessShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Add(XBRZFreescaleShader,
                      k2DFullscreenPassVS, k2DXBRZ_FreescaleFS,
                      "2DXBRZFreescaleShader",
                      {{"vPosition", 0}},
                      {{"oColor", 0}}))
        return false;

    if (!programs.Finish()) return false;

    glUseProgram(FilterInputChangeShader);
    const GLint inputUnits[] = {0, 1, 2};
    glUniform1iv(glGetUniformLocation(FilterInputChangeShader, "Current[0]"), 3, inputUnits);
    const GLint historyUnits[] = {3, 4, 5};
    glUniform1iv(glGetUniformLocation(FilterInputChangeShader, "Previous[0]"), 3, historyUnits);
    FilterPlaneCountLoc = glGetUniformLocation(FilterInputChangeShader, "PlaneCount");

    // set up uniforms

    glUseProgram(LayerPreShader);

    uniloc = glGetUniformLocation(LayerPreShader, "VRAMTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(LayerPreShader, "PalTex");
    glUniform1i(uniloc, 1);

    uniloc = glGetUniformBlockIndex(LayerPreShader, "ubBGConfig");
    glUniformBlockBinding(LayerPreShader, uniloc, 20);

    LayerPreCurBGULoc = glGetUniformLocation(LayerPreShader, "uCurBG");


    glUseProgram(SpritePreShader);

    uniloc = glGetUniformLocation(SpritePreShader, "VRAMTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(SpritePreShader, "PalTex");
    glUniform1i(uniloc, 1);

    uniloc = glGetUniformBlockIndex(SpritePreShader, "ubSpriteConfig");
    glUniformBlockBinding(SpritePreShader, uniloc, 21);


    glUseProgram(SpriteShader);

    uniloc = glGetUniformLocation(SpriteShader, "SpriteTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(SpriteShader, "Capture128Tex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(SpriteShader, "Capture256Tex");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(SpriteShader, "EnhancedSpriteTex");
    glUniform1i(uniloc, 3);
    glUniform1i(glGetUniformLocation(SpriteShader, "AssembledSpriteTex"), 4);
    SpriteUseAssembledSourceULoc = glGetUniformLocation(SpriteShader, "uUseAssembledSource");
    SpriteAssembledSlotsULoc = glGetUniformLocation(SpriteShader, "uAssembledSlots");

    uniloc = glGetUniformBlockIndex(SpriteShader, "ubSpriteConfig");
    glUniformBlockBinding(SpriteShader, uniloc, 21);
    uniloc = glGetUniformBlockIndex(SpriteShader, "ubSpriteScanlineConfig");
    glUniformBlockBinding(SpriteShader, uniloc, 24);

    SpriteRenderTransULoc = glGetUniformLocation(SpriteShader, "uRenderTransparent");
    SpriteFilterModeULoc = glGetUniformLocation(SpriteShader, "uSpriteFilterMode");
    SpriteOutputScaleULoc = glGetUniformLocation(SpriteShader, "uSpriteOutputScale");
    SpriteAffineSourceEnhancementOnlyULoc =
        glGetUniformLocation(SpriteShader, "uAffineSourceEnhancementOnly");
    SpriteUseEnhancedSourceULoc =
        glGetUniformLocation(SpriteShader, "uUseEnhancedSpriteSource");
    SpriteEnhancedSourceScaleULoc =
        glGetUniformLocation(SpriteShader, "uEnhancedSpriteSourceScale");
    SpriteLinearEnhancedSourceULoc =
        glGetUniformLocation(SpriteShader, "uLinearEnhancedSpriteSource");
    SpriteXBRZPresentationOnlyULoc =
        glGetUniformLocation(SpriteShader, "uXBRZPresentationOnly");
    SpriteAffineOBJPresentationCoverageModeULoc =
        glGetUniformLocation(SpriteShader,
                             "uAffineOBJPresentationCoverageMode");
    SpriteOrderedPresentationBandULoc =
        glGetUniformLocation(SpriteShader, "uOrderedPresentationBand");


    Compositor->BindInputs();

    glUseProgram(NativePrepassShader);

    uniloc = glGetUniformLocation(NativePrepassShader, "BGLayerTex[0]");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(NativePrepassShader, "BGLayerTex[1]");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(NativePrepassShader, "BGLayerTex[2]");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(NativePrepassShader, "BGLayerTex[3]");
    glUniform1i(uniloc, 3);
    uniloc = glGetUniformLocation(NativePrepassShader, "OBJLayerTex");
    glUniform1i(uniloc, 4);
    uniloc = glGetUniformLocation(NativePrepassShader, "Capture128Tex");
    glUniform1i(uniloc, 5);
    uniloc = glGetUniformLocation(NativePrepassShader, "Capture256Tex");
    glUniform1i(uniloc, 6);
    uniloc = glGetUniformLocation(NativePrepassShader, "MosaicTex");
    glUniform1i(uniloc, 7);

    uniloc = glGetUniformBlockIndex(NativePrepassShader, "ubBGConfig");
    glUniformBlockBinding(NativePrepassShader, uniloc, 20);
    uniloc = glGetUniformBlockIndex(NativePrepassShader, "ubScanlineConfig");
    glUniformBlockBinding(NativePrepassShader, uniloc, 22);
    uniloc = glGetUniformBlockIndex(NativePrepassShader, "ubCompositorConfig");
    glUniformBlockBinding(NativePrepassShader, uniloc, 23);

    NativePrepassScaleULoc = glGetUniformLocation(NativePrepassShader, "uScaleFactor");
    NativePrepassDebugLayerULoc = glGetUniformLocation(NativePrepassShader, "uDebugLayer");
    NativePrepassUseScanlineBlendStateULoc = glGetUniformLocation(NativePrepassShader, "uUseScanlineBlendState");
    glUniform1i(NativePrepassDebugLayerULoc, -1);

    glUseProgram(NativeUpscaleShader);

    uniloc = glGetUniformLocation(NativeUpscaleShader, "NativeTopColorTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(NativeUpscaleShader, "NativeSecondColorTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(NativeUpscaleShader, "NativeMetaTex");
    glUniform1i(uniloc, 2);

    NativeUpscaleScaleULoc = glGetUniformLocation(NativeUpscaleShader, "uScaleFactor");
    NativeUpscaleLegacyFilterULoc = glGetUniformLocation(NativeUpscaleShader, "uLegacyFilterBehavior");

    glUseProgram(NativeBoundaryGuardShader);

    uniloc = glGetUniformLocation(NativeBoundaryGuardShader, "ScaledColorTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(NativeBoundaryGuardShader, "NativeColorTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(NativeBoundaryGuardShader, "UpscaledCoverageTex");
    glUniform1i(uniloc, 2);

    glUseProgram(NativeResolveShader);

    uniloc = glGetUniformLocation(NativeResolveShader, "UpscaledTopColorTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(NativeResolveShader, "UpscaledSecondColorTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(NativeResolveShader, "UpscaledMetaTex");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(NativeResolveShader, "UpscaledCoverageTex");
    glUniform1i(uniloc, 3);
    uniloc = glGetUniformLocation(NativeResolveShader, "UpscaledExactFinalTex");
    glUniform1i(uniloc, 4);
    uniloc = glGetUniformLocation(NativeResolveShader, "Direct3DTexture");
    glUniform1i(uniloc, 5);
    uniloc = glGetUniformLocation(NativeResolveShader, "NativeDirect3DCoverageTex");
    glUniform1i(uniloc, 6);

    uniloc = glGetUniformBlockIndex(NativeResolveShader, "ubCompositorConfig");
    glUniformBlockBinding(NativeResolveShader, uniloc, 23);

    uniloc = glGetUniformBlockIndex(NativeResolveShader, "ubScanlineConfig");
    glUniformBlockBinding(NativeResolveShader, uniloc, 22);

    NativeResolveScaleULoc = glGetUniformLocation(NativeResolveShader, "uScaleFactor");
    NativeResolveUseExactFinalFallbackULoc = glGetUniformLocation(NativeResolveShader, "uUseExactFinalFallback");
    NativeResolveUseForegroundOverlayULoc = glGetUniformLocation(NativeResolveShader, "uUseForegroundOverlay");
    NativeResolveDebugTintULoc = glGetUniformLocation(NativeResolveShader, "uDebugTintBySource");
    NativeResolveNativeExactOutputULoc = glGetUniformLocation(NativeResolveShader, "uNativeExactOutput");
    NativeResolveSplit3DCoverageULoc = glGetUniformLocation(NativeResolveShader, "uNativeSplit3DCoverage");
    NativeResolveSharpenSplit3DCoverageULoc = glGetUniformLocation(NativeResolveShader, "uNativeSharpenSplit3DCoverage");

    glUseProgram(StrictAffineOrdinaryOBJCompositeShader);

    uniloc = glGetUniformLocation(StrictAffineOrdinaryOBJCompositeShader,
                                 "StrictAffineBaseTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(StrictAffineOrdinaryOBJCompositeShader,
                                 "UpscaledTopColorTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(StrictAffineOrdinaryOBJCompositeShader,
                                 "UpscaledSecondColorTex");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(StrictAffineOrdinaryOBJCompositeShader,
                                 "UpscaledMetaTex");
    glUniform1i(uniloc, 3);
    uniloc = glGetUniformLocation(StrictAffineOrdinaryOBJCompositeShader,
                                 "UpscaledCoverageTex");
    glUniform1i(uniloc, 4);
    uniloc = glGetUniformLocation(StrictAffineOrdinaryOBJCompositeShader,
                                 "NativeOBJLayerTex");
    glUniform1i(uniloc, 5);
    uniloc = glGetUniformLocation(StrictAffineOrdinaryOBJCompositeShader,
                                 "StrictAffineOBJLayerTex");
    glUniform1i(uniloc, 6);
    uniloc = glGetUniformBlockIndex(StrictAffineOrdinaryOBJCompositeShader,
                                   "ubCompositorConfig");
    glUniformBlockBinding(StrictAffineOrdinaryOBJCompositeShader, uniloc, 23);
    StrictAffineOrdinaryOBJCompositeScaleULoc = glGetUniformLocation(
        StrictAffineOrdinaryOBJCompositeShader, "uScaleFactor");
    StrictAffineOrdinaryOBJCompositeNativeStackBGMaskULoc =
        glGetUniformLocation(StrictAffineOrdinaryOBJCompositeShader,
                             "uNativeStackBGMask");
    StrictAffineOrdinaryOBJCompositeDebugTintULoc = glGetUniformLocation(
        StrictAffineOrdinaryOBJCompositeShader, "uDebugTintBySource");
    StrictAffineOrdinaryOBJCompositeBuildUnderlayULoc = glGetUniformLocation(
        StrictAffineOrdinaryOBJCompositeShader, "uBuildAffineUnderlay");
    StrictAffineOrdinaryOBJCompositeOrdinaryEquivalentMaskULoc =
        glGetUniformLocation(StrictAffineOrdinaryOBJCompositeShader,
                             "uOrdinaryEquivalentAffineMask");
    glUseProgram(OrdinaryOBJBandPresentationShader);
    uniloc = glGetUniformLocation(OrdinaryOBJBandPresentationShader,
                                 "BaseTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(OrdinaryOBJBandPresentationShader,
                                 "ScaledBandTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(OrdinaryOBJBandPresentationShader,
                                 "UpscaledMetaTex");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformBlockIndex(OrdinaryOBJBandPresentationShader,
                                   "ubCompositorConfig");
    glUniformBlockBinding(OrdinaryOBJBandPresentationShader, uniloc, 23);
    uniloc = glGetUniformBlockIndex(OrdinaryOBJBandPresentationShader,
                                   "ubScanlineConfig");
    glUniformBlockBinding(OrdinaryOBJBandPresentationShader, uniloc, 22);

    glUseProgram(ResolvedOBJMergeShader);
    uniloc = glGetUniformLocation(ResolvedOBJMergeShader,
                                 "SemanticOBJLayerTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(ResolvedOBJMergeShader,
                                 "OrdinaryPresentationTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(ResolvedOBJMergeShader,
                                 "NativeOrdinaryOBJLayerTex");
    glUniform1i(uniloc, 2);
    ResolvedOBJMergeScaleULoc = glGetUniformLocation(
        ResolvedOBJMergeShader, "uScaleFactor");

    glUseProgram(OrdinaryOBJSpecialCompositeShader);
    uniloc = glGetUniformLocation(OrdinaryOBJSpecialCompositeShader,
                                 "BaseTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(OrdinaryOBJSpecialCompositeShader,
                                 "SpecialOBJLayerTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(OrdinaryOBJSpecialCompositeShader,
                                 "ScaledPresentationTex");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(OrdinaryOBJSpecialCompositeShader,
                                 "UpscaledMetaTex");
    glUniform1i(uniloc, 3);
    uniloc = glGetUniformBlockIndex(OrdinaryOBJSpecialCompositeShader,
                                   "ubScanlineConfig");
    glUniformBlockBinding(OrdinaryOBJSpecialCompositeShader, uniloc, 22);

    glUseProgram(StrictAffineMaskedOBJMaskShader);
    uniloc = glGetUniformLocation(StrictAffineMaskedOBJMaskShader,
                                 "UpscaledMetaTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(StrictAffineMaskedOBJMaskShader,
                                 "NativeOBJLayerTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(StrictAffineMaskedOBJMaskShader,
                                 "StrictAffineOBJLayerTex");
    glUniform1i(uniloc, 2);
    StrictAffineMaskedOBJMaskScaleULoc = glGetUniformLocation(
        StrictAffineMaskedOBJMaskShader, "uScaleFactor");
    StrictAffineMaskedOBJMaskOwnerULoc = glGetUniformLocation(
        StrictAffineMaskedOBJMaskShader, "uOwnerMask");

    glUseProgram(StrictAffineMaskedOBJMLAAShader);
    uniloc = glGetUniformLocation(StrictAffineMaskedOBJMLAAShader,
                                 "FinalColorTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(StrictAffineMaskedOBJMLAAShader,
                                 "OBJMaskTex");
    glUniform1i(uniloc, 1);
    StrictAffineMaskedOBJMLAAScaleULoc = glGetUniformLocation(
        StrictAffineMaskedOBJMLAAShader, "uScaleFactor");
    StrictAffineMaskedOBJMLAADebugCoverageULoc = glGetUniformLocation(
        StrictAffineMaskedOBJMLAAShader, "uDebugCoverage");

    glUseProgram(AffineOBJPresentationCompositeShader);
    uniloc = glGetUniformLocation(AffineOBJPresentationCompositeShader,
                                 "BaseTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(AffineOBJPresentationCompositeShader,
                                 "PresentationOBJLayerTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(AffineOBJPresentationCompositeShader,
                                 "UpscaledMetaTex");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(AffineOBJPresentationCompositeShader,
                                 "NativeOBJLayerTex");
    glUniform1i(uniloc, 3);
    uniloc = glGetUniformLocation(AffineOBJPresentationCompositeShader,
                                 "StrictAffineOBJLayerTex");
    glUniform1i(uniloc, 4);
    uniloc = glGetUniformLocation(AffineOBJPresentationCompositeShader,
                                 "AffineUnderlayTex");
    glUniform1i(uniloc, 5);
    uniloc = glGetUniformLocation(AffineOBJPresentationCompositeShader,
                                 "SubpixelPresentationOBJLayerTex");
    glUniform1i(uniloc, 6);
    uniloc = glGetUniformBlockIndex(AffineOBJPresentationCompositeShader,
                                   "ubCompositorConfig");
    glUniformBlockBinding(AffineOBJPresentationCompositeShader, uniloc, 23);
    AffineOBJPresentationCompositeScaleULoc = glGetUniformLocation(
        AffineOBJPresentationCompositeShader, "uScaleFactor");
    AffineOBJPresentationCompositeSubpixelCoverageULoc =
        glGetUniformLocation(AffineOBJPresentationCompositeShader,
                             "uSubpixelPresentationCoverage");
    AffineOBJPresentationCompositePremultipliedSubpixelULoc =
        glGetUniformLocation(AffineOBJPresentationCompositeShader,
                             "uPremultipliedSubpixelPresentation");

    glUseProgram(Native3DResolveShader);

    uniloc = glGetUniformLocation(Native3DResolveShader, "Source3DTex");
    glUniform1i(uniloc, 0);

    Native3DResolveFilterModeULoc = glGetUniformLocation(Native3DResolveShader, "uFilterMode");
    Native3DResolveCoverageAwareULoc = glGetUniformLocation(Native3DResolveShader, "uCoverageAware");
    Native3DResolveRepresentativeSemanticsULoc = glGetUniformLocation(Native3DResolveShader, "uRepresentativeSemantics");
    Native3DResolveSplitSemanticsULoc = glGetUniformLocation(Native3DResolveShader, "uSplitSemantics");

    glUseProgram(OverlayEndpointShader);

    uniloc = glGetUniformLocation(OverlayEndpointShader, "Source3DTex");
    glUniform1i(uniloc, 0);
    OverlayEndpointWhiteULoc = glGetUniformLocation(OverlayEndpointShader, "uWhiteEndpoint");

    glUseProgram(OverlayCompositeShader);

    uniloc = glGetUniformLocation(OverlayCompositeShader, "OverlayBlackTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(OverlayCompositeShader, "OverlayWhiteTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(OverlayCompositeShader, "Direct3DTexture");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(OverlayCompositeShader,
                                 "OverlayOpaqueWhiteTex");
    glUniform1i(uniloc, 3);
    uniloc = glGetUniformLocation(OverlayCompositeShader,
                                 "Native3DSemanticsTex");
    glUniform1i(uniloc, 4);
    uniloc = glGetUniformLocation(OverlayCompositeShader,
                                 "Native3DOperatorTex");
    glUniform1i(uniloc, 5);

    uniloc = glGetUniformBlockIndex(OverlayCompositeShader, "ubScanlineConfig");
    glUniformBlockBinding(OverlayCompositeShader, uniloc, 22);

    OverlayCompositeScaleULoc = glGetUniformLocation(OverlayCompositeShader, "uScaleFactor");
    OverlayCompositeDebugTintULoc = glGetUniformLocation(OverlayCompositeShader, "uDebugTintBySource");
    OverlayCompositeLegacyUnderlayULoc = glGetUniformLocation(OverlayCompositeShader, "uLegacyUnderlayEndpoint");
    OverlayCompositeDirect3DPresentationSpaceULoc = glGetUniformLocation(OverlayCompositeShader, "uDirect3DPresentationSpace");
    OverlayCompositeStraightDirect3DColorULoc = glGetUniformLocation(OverlayCompositeShader, "uStraightDirect3DColor");
    OverlayCompositeOperatorULoc =
        glGetUniformLocation(OverlayCompositeShader,
                             "uOverlayOperator");

    glUseProgram(OverlayHybridCompositeShader);

    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "OverlayBlackTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "OverlayWhiteTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "Direct3DTexture");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "NativeMetaTex");
    glUniform1i(uniloc, 3);
    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "NativeTopColorTex");
    glUniform1i(uniloc, 4);
    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "HybridForegroundTex");
    glUniform1i(uniloc, 5);
    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "HybridNativeFallbackTex");
    glUniform1i(uniloc, 6);
    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "NativeRole3DTex");
    glUniform1i(uniloc, 7);
    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "Hybrid2DBaseTex");
    glUniform1i(uniloc, 8);
    uniloc = glGetUniformLocation(OverlayHybridCompositeShader, "HybridLegacyCandidateTex");
    glUniform1i(uniloc, 9);

    uniloc = glGetUniformBlockIndex(OverlayHybridCompositeShader, "ubScanlineConfig");
    glUniformBlockBinding(OverlayHybridCompositeShader, uniloc, 22);
    uniloc = glGetUniformBlockIndex(OverlayHybridCompositeShader, "ubCompositorConfig");
    glUniformBlockBinding(OverlayHybridCompositeShader, uniloc, 23);

    OverlayHybridCompositeScaleULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uScaleFactor");
    OverlayHybridCompositeDebugTintULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uDebugTintBySource");
    OverlayHybridCompositeLegacyUnderlayULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uLegacyUnderlayEndpoint");
    OverlayHybridCompositeDirect3DPresentationSpaceULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uDirect3DPresentationSpace");
    OverlayHybridCompositeConservativeHybridULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uConservativeHybrid");
    OverlayHybridCompositeWindowEdgeAssistULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uHybridWindowEdgeAssist");
    OverlayHybridCompositeTarget2AlphaBlendAssistULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uHybridTarget2AlphaBlendAssist");
    OverlayHybridCompositeNativeEffectGuardULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uHybridNativeEffectGuard");
    OverlayHybridCompositeForeground2DBaseULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uHybridForeground2DBase");
    OverlayHybridCompositeLegacyCandidateULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uHybridLegacyCandidate");
    OverlayHybridCompositeForceOverlayAssistULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uHybridForceOverlayAssist");
    OverlayHybridCompositeDebugModeULoc = glGetUniformLocation(OverlayHybridCompositeShader, "uHybridDebugMode");

    glUseProgram(OverlayDebugShader);

    uniloc = glGetUniformLocation(OverlayDebugShader, "OverlayBlackTex");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(OverlayDebugShader, "OverlayWhiteTex");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(OverlayDebugShader, "Direct3DTexture");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(OverlayDebugShader, "NativeFinalTex");
    glUniform1i(uniloc, 3);

    uniloc = glGetUniformBlockIndex(OverlayDebugShader, "ubScanlineConfig");
    glUniformBlockBinding(OverlayDebugShader, uniloc, 22);

    OverlayDebugModeULoc = glGetUniformLocation(OverlayDebugShader, "uDebugMode");
    OverlayDebugLegacyUnderlayULoc = glGetUniformLocation(OverlayDebugShader, "uLegacyUnderlayEndpoint");

    glUseProgram(MasterBrightnessShader);
    uniloc = glGetUniformLocation(MasterBrightnessShader, "SourceTex");
    glUniform1i(uniloc, 0);
    MasterBrightnessModeULoc = glGetUniformLocation(MasterBrightnessShader, "uBrightMode");
    MasterBrightnessFactorULoc = glGetUniformLocation(MasterBrightnessShader, "uBrightFactor");

    glUseProgram(RGBAToYUVAShader);
    uniloc = glGetUniformLocation(RGBAToYUVAShader, "Source");
    glUniform1i(uniloc, 0);

    glUseProgram(Spline36Shader);
    uniloc = glGetUniformLocation(Spline36Shader, "Source");
    glUniform1i(uniloc, 0);

    glUseProgram(ArtCNNYUVAToRGBA2xShader);
    uniloc = glGetUniformLocation(ArtCNNYUVAToRGBA2xShader, "Source");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(ArtCNNYUVAToRGBA2xShader, "artcnn_luma");
    glUniform1i(uniloc, 1);
    uniloc = glGetUniformLocation(ArtCNNYUVAToRGBA2xShader, "AlphaSource");
    glUniform1i(uniloc, 2);
    uniloc = glGetUniformLocation(ArtCNNYUVAToRGBA2xShader, "uUseAlphaSource");
    glUniform1i(uniloc, 0);

    glUseProgram(AlphaReplaceShader);
    uniloc = glGetUniformLocation(AlphaReplaceShader, "Source");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(AlphaReplaceShader, "AlphaSource");
    glUniform1i(uniloc, 1);

    glUseProgram(MidpointAlphaShader);
    uniloc = glGetUniformLocation(MidpointAlphaShader, "Source");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(MidpointAlphaShader, "AlphaSource");
    glUniform1i(uniloc, 1);

    glUseProgram(TransparentRGBPadShader);
    uniloc = glGetUniformLocation(TransparentRGBPadShader, "Source");
    glUniform1i(uniloc, 0);

    glUseProgram(XBRZPreprocessShader);
    uniloc = glGetUniformLocation(XBRZPreprocessShader, "Source");
    glUniform1i(uniloc, 0);

    glUseProgram(XBRZFreescaleShader);
    uniloc = glGetUniformLocation(XBRZFreescaleShader, "Source");
    glUniform1i(uniloc, 0);
    uniloc = glGetUniformLocation(XBRZFreescaleShader, "InfoTex");
    glUniform1i(uniloc, 1);

    // generate mosaic lookup texture

    u8* mosaic_tex = new u8[256 * 16];
    for (int m = 0; m < 16; m++)
    {
        for (int x = 0; x < 256; x++)
            mosaic_tex[(m * 256) + x] = HorizontalMosaicPhase(x, m);
    }

    glGenTextures(1, &MosaicTex);
    glBindTexture(GL_TEXTURE_2D, MosaicTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8I, 256, 16, 0, GL_RED_INTEGER, GL_BYTE, mosaic_tex);

    delete[] mosaic_tex;
    return true;
}

bool GLRenderer2D::InitShaders(GLRenderer2D& other)
{
    LayerPreShader = other.LayerPreShader;
    SpritePreShader = other.SpritePreShader;
    SpriteShader = other.SpriteShader;
    Compositor = other.Compositor;
    FilterInputChangeShader = other.FilterInputChangeShader;
    FilterPlaneCountLoc = other.FilterPlaneCountLoc;
    NativePrepassShader = other.NativePrepassShader;
    NativeUpscaleShader = other.NativeUpscaleShader;
    NativeBoundaryGuardShader = other.NativeBoundaryGuardShader;
    NativeResolveShader = other.NativeResolveShader;
    OrdinaryOBJBandPresentationShader =
        other.OrdinaryOBJBandPresentationShader;
    OrdinaryOBJSpecialCompositeShader =
        other.OrdinaryOBJSpecialCompositeShader;
    ResolvedOBJMergeShader = other.ResolvedOBJMergeShader;
    ResolvedOBJMergeScaleULoc = other.ResolvedOBJMergeScaleULoc;
    StrictAffineOrdinaryOBJCompositeShader =
        other.StrictAffineOrdinaryOBJCompositeShader;
    StrictAffineMaskedOBJMaskShader = other.StrictAffineMaskedOBJMaskShader;
    StrictAffineMaskedOBJMLAAShader = other.StrictAffineMaskedOBJMLAAShader;
    AffineOBJPresentationCompositeShader =
        other.AffineOBJPresentationCompositeShader;
    Native3DResolveShader = other.Native3DResolveShader;
    OverlayEndpointShader = other.OverlayEndpointShader;
    OverlayCompositeShader = other.OverlayCompositeShader;
    OverlayHybridCompositeShader = other.OverlayHybridCompositeShader;
    OverlayDebugShader = other.OverlayDebugShader;
    MasterBrightnessShader = other.MasterBrightnessShader;
    RGBAToYUVAShader = other.RGBAToYUVAShader;
    Spline36Shader = other.Spline36Shader;
    ArtCNNYUVAToRGBA2xShader = other.ArtCNNYUVAToRGBA2xShader;
    AlphaReplaceShader = other.AlphaReplaceShader;
    ReconstructionAlphaShader = other.ReconstructionAlphaShader;
    MidpointAlphaShader = other.MidpointAlphaShader;
    TransparentRGBPadShader = other.TransparentRGBPadShader;
    OpaqueOBJAssemblyShader = other.OpaqueOBJAssemblyShader;
    XBRZPreprocessShader = other.XBRZPreprocessShader;
    XBRZFreescaleShader = other.XBRZFreescaleShader;

    LayerPreCurBGULoc = other.LayerPreCurBGULoc;
    SpriteRenderTransULoc = other.SpriteRenderTransULoc;
    SpriteFilterModeULoc = other.SpriteFilterModeULoc;
    SpriteOutputScaleULoc = other.SpriteOutputScaleULoc;
    SpriteAffineSourceEnhancementOnlyULoc = other.SpriteAffineSourceEnhancementOnlyULoc;
    SpriteUseEnhancedSourceULoc = other.SpriteUseEnhancedSourceULoc;
    SpriteEnhancedSourceScaleULoc = other.SpriteEnhancedSourceScaleULoc;
    SpriteLinearEnhancedSourceULoc = other.SpriteLinearEnhancedSourceULoc;
    SpriteUseAssembledSourceULoc = other.SpriteUseAssembledSourceULoc;
    SpriteAssembledSlotsULoc = other.SpriteAssembledSlotsULoc;
    SpriteXBRZPresentationOnlyULoc =
        other.SpriteXBRZPresentationOnlyULoc;
    SpriteAffineOBJPresentationCoverageModeULoc =
        other.SpriteAffineOBJPresentationCoverageModeULoc;
    SpriteOrderedPresentationBandULoc =
        other.SpriteOrderedPresentationBandULoc;
    StrictAffineOrdinaryOBJCompositeScaleULoc =
        other.StrictAffineOrdinaryOBJCompositeScaleULoc;
    StrictAffineOrdinaryOBJCompositeNativeStackBGMaskULoc =
        other.StrictAffineOrdinaryOBJCompositeNativeStackBGMaskULoc;
    StrictAffineOrdinaryOBJCompositeDebugTintULoc =
        other.StrictAffineOrdinaryOBJCompositeDebugTintULoc;
    StrictAffineOrdinaryOBJCompositeBuildUnderlayULoc =
        other.StrictAffineOrdinaryOBJCompositeBuildUnderlayULoc;
    StrictAffineOrdinaryOBJCompositeOrdinaryEquivalentMaskULoc =
        other.StrictAffineOrdinaryOBJCompositeOrdinaryEquivalentMaskULoc;
    StrictAffineMaskedOBJMaskScaleULoc =
        other.StrictAffineMaskedOBJMaskScaleULoc;
    StrictAffineMaskedOBJMaskOwnerULoc =
        other.StrictAffineMaskedOBJMaskOwnerULoc;
    StrictAffineMaskedOBJMLAAScaleULoc =
        other.StrictAffineMaskedOBJMLAAScaleULoc;
    StrictAffineMaskedOBJMLAADebugCoverageULoc =
        other.StrictAffineMaskedOBJMLAADebugCoverageULoc;
    AffineOBJPresentationCompositeScaleULoc =
        other.AffineOBJPresentationCompositeScaleULoc;
    AffineOBJPresentationCompositeSubpixelCoverageULoc =
        other.AffineOBJPresentationCompositeSubpixelCoverageULoc;
    AffineOBJPresentationCompositePremultipliedSubpixelULoc =
        other.AffineOBJPresentationCompositePremultipliedSubpixelULoc;
    NativePrepassScaleULoc = other.NativePrepassScaleULoc;
    NativePrepassDebugLayerULoc = other.NativePrepassDebugLayerULoc;
    NativePrepassUseScanlineBlendStateULoc = other.NativePrepassUseScanlineBlendStateULoc;
    NativeUpscaleScaleULoc = other.NativeUpscaleScaleULoc;
    NativeUpscaleLegacyFilterULoc = other.NativeUpscaleLegacyFilterULoc;
    NativeResolveScaleULoc = other.NativeResolveScaleULoc;
    NativeResolveUseExactFinalFallbackULoc = other.NativeResolveUseExactFinalFallbackULoc;
    NativeResolveUseForegroundOverlayULoc = other.NativeResolveUseForegroundOverlayULoc;
    NativeResolveDebugTintULoc = other.NativeResolveDebugTintULoc;
    NativeResolveNativeExactOutputULoc = other.NativeResolveNativeExactOutputULoc;
    NativeResolveSplit3DCoverageULoc = other.NativeResolveSplit3DCoverageULoc;
    NativeResolveSharpenSplit3DCoverageULoc = other.NativeResolveSharpenSplit3DCoverageULoc;
    Native3DResolveFilterModeULoc = other.Native3DResolveFilterModeULoc;
    Native3DResolveCoverageAwareULoc = other.Native3DResolveCoverageAwareULoc;
    Native3DResolveRepresentativeSemanticsULoc = other.Native3DResolveRepresentativeSemanticsULoc;
    Native3DResolveSplitSemanticsULoc = other.Native3DResolveSplitSemanticsULoc;
    OverlayEndpointWhiteULoc = other.OverlayEndpointWhiteULoc;
    OverlayCompositeScaleULoc = other.OverlayCompositeScaleULoc;
    OverlayCompositeDebugTintULoc = other.OverlayCompositeDebugTintULoc;
    OverlayCompositeLegacyUnderlayULoc = other.OverlayCompositeLegacyUnderlayULoc;
    OverlayCompositeDirect3DPresentationSpaceULoc = other.OverlayCompositeDirect3DPresentationSpaceULoc;
    OverlayCompositeStraightDirect3DColorULoc = other.OverlayCompositeStraightDirect3DColorULoc;
    OverlayCompositeOperatorULoc =
        other.OverlayCompositeOperatorULoc;
    OverlayHybridCompositeScaleULoc = other.OverlayHybridCompositeScaleULoc;
    OverlayHybridCompositeDebugTintULoc = other.OverlayHybridCompositeDebugTintULoc;
    OverlayHybridCompositeLegacyUnderlayULoc = other.OverlayHybridCompositeLegacyUnderlayULoc;
    OverlayHybridCompositeDirect3DPresentationSpaceULoc = other.OverlayHybridCompositeDirect3DPresentationSpaceULoc;
    OverlayHybridCompositeConservativeHybridULoc = other.OverlayHybridCompositeConservativeHybridULoc;
    OverlayHybridCompositeWindowEdgeAssistULoc = other.OverlayHybridCompositeWindowEdgeAssistULoc;
    OverlayHybridCompositeTarget2AlphaBlendAssistULoc = other.OverlayHybridCompositeTarget2AlphaBlendAssistULoc;
    OverlayHybridCompositeNativeEffectGuardULoc = other.OverlayHybridCompositeNativeEffectGuardULoc;
    OverlayHybridCompositeForeground2DBaseULoc = other.OverlayHybridCompositeForeground2DBaseULoc;
    OverlayHybridCompositeLegacyCandidateULoc = other.OverlayHybridCompositeLegacyCandidateULoc;
    OverlayHybridCompositeForceOverlayAssistULoc = other.OverlayHybridCompositeForceOverlayAssistULoc;
    OverlayHybridCompositeDebugModeULoc = other.OverlayHybridCompositeDebugModeULoc;
    OverlayDebugModeULoc = other.OverlayDebugModeULoc;
    OverlayDebugLegacyUnderlayULoc = other.OverlayDebugLegacyUnderlayULoc;
    MasterBrightnessModeULoc = other.MasterBrightnessModeULoc;
    MasterBrightnessFactorULoc = other.MasterBrightnessFactorULoc;

    MosaicTex = other.MosaicTex;

    return true;
}

bool GLRenderer2D::Init()
{
    glGenQueries(1, &FilterInputQuery);
    const GLenum fbassign2[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    const GLenum fbassign3[] = {
        GL_COLOR_ATTACHMENT0,
        GL_COLOR_ATTACHMENT1,
        GL_COLOR_ATTACHMENT2,
    };
    const GLenum fbassign4[] = {
        GL_COLOR_ATTACHMENT0,
        GL_COLOR_ATTACHMENT1,
        GL_COLOR_ATTACHMENT2,
        GL_COLOR_ATTACHMENT3,
    };
    const GLenum fbassign5[] = {
        GL_COLOR_ATTACHMENT0,
        GL_COLOR_ATTACHMENT1,
        GL_COLOR_ATTACHMENT2,
        GL_COLOR_ATTACHMENT3,
        GL_COLOR_ATTACHMENT4,
    };

    // sprite prerender vertex data: 2x position, 1x sprite index
    int sprdatasize = (3 * 6) * 128;

    glGenBuffers(1, &SpritePreVtxBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, SpritePreVtxBuffer);
    glBufferData(GL_ARRAY_BUFFER, sprdatasize * sizeof(u16), nullptr, GL_STREAM_DRAW);

    glGenVertexArrays(1, &SpritePreVtxArray);
    glBindVertexArray(SpritePreVtxArray);
    glEnableVertexAttribArray(0); // position
    glVertexAttribIPointer(0, 2, GL_SHORT, 3 * sizeof(u16), (void*)0);
    glEnableVertexAttribArray(1); // sprite index
    glVertexAttribIPointer(1, 1, GL_SHORT, 3 * sizeof(u16), (void*)(2 * sizeof(u16)));

    // sprite vertex data: 2x position, 2x texcoord, 1x index
    sprdatasize = (5 * 6) * 256;

    glGenBuffers(1, &SpriteVtxBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, SpriteVtxBuffer);
    glBufferData(GL_ARRAY_BUFFER, sprdatasize * sizeof(u16), nullptr, GL_STREAM_DRAW);

    glGenVertexArrays(1, &SpriteVtxArray);
    glBindVertexArray(SpriteVtxArray);
    glEnableVertexAttribArray(0); // position
    glVertexAttribIPointer(0, 2, GL_SHORT, 5 * sizeof(u16), (void*)0);
    glEnableVertexAttribArray(1); // texcoord
    glVertexAttribIPointer(1, 2, GL_SHORT, 5 * sizeof(u16), (void*)(2 * sizeof(u16)));
    glEnableVertexAttribArray(2); // sprite index
    glVertexAttribIPointer(2, 1, GL_SHORT, 5 * sizeof(u16), (void*)(4 * sizeof(u16)));

    // generate textures to hold raw BG and OBJ VRAM and palettes

    int bgheight = (GPU2D.Num == 0) ? 512 : 128;
    int objheight = (GPU2D.Num == 0) ? 256 : 128;
    UploadedOBJVRAM.assign(objheight * 1024, 0);

    glGenTextures(1, &VRAMTex_BG);
    glBindTexture(GL_TEXTURE_2D, VRAMTex_BG);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8UI, 1024, bgheight, 0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &VRAMTex_OBJ);
    glBindTexture(GL_TEXTURE_2D, VRAMTex_OBJ);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8UI, 1024, objheight, 0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &PalTex_BG);
    glBindTexture(GL_TEXTURE_2D, PalTex_BG);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5_A1, 256, 1+(4*16), 0, GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, nullptr);

    glGenTextures(1, &PalTex_OBJ);
    glBindTexture(GL_TEXTURE_2D, PalTex_OBJ);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5_A1, 256, 1+16, 0, GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, nullptr);

    glGenTextures(1, &BlankColorTex);
    glBindTexture(GL_TEXTURE_2D, BlankColorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    const u32 blankPixel = 0;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &blankPixel);

    // generate texture to hold pre-rendered BG layers

    std::fill(std::begin(NativeBGPrerenderTexture), std::end(NativeBGPrerenderTexture), 0);
    glGenTextures(22, AllBGLayerTex);
    glGenTextures(22, AllBGLayerMetaTex);
    glGenFramebuffers(22, AllBGLayerFB);

    const u16 bgsizes[8][3] = {
        {128, 128, 2},
        {256, 256, 4},
        {256, 512, 4},
        {512, 256, 4},
        {512, 512, 4},
        {512, 1024, 1},
        {1024, 512, 1},
        {1024, 1024, 2}
    };

    int l = 0;
    for (int j = 0; j < 8; j++)
    {
        const u16* sz = bgsizes[j];

        for (int k = 0; k < sz[2]; k++)
        {
            glBindTexture(GL_TEXTURE_2D, AllBGLayerTex[l]);
            glDefaultTexParams(GL_TEXTURE_2D);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, sz[0], sz[1], 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

            glBindTexture(GL_TEXTURE_2D, AllBGLayerMetaTex[l]);
            glDefaultTexParams(GL_TEXTURE_2D);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, sz[0], sz[1], 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

            glBindFramebuffer(GL_FRAMEBUFFER, AllBGLayerFB[l]);
            glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, AllBGLayerTex[l], 0);
            glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, AllBGLayerMetaTex[l], 0);
            glDrawBuffers(2, fbassign2);

            l++;
        }
    }

    glGenTextures(4, EnhancedBGLayerTex);
    glGenFramebuffers(4, EnhancedBGLayerFB);
    constexpr int historicalTextureCount =
        DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs * 4;
    glGenTextures(
        historicalTextureCount,
        &DeferredStrictAffineHistoricalBGLayerTex[0][0]);
    glGenTextures(
        historicalTextureCount,
        &DeferredStrictAffineHistoricalBGLayerMetaTex[0][0]);
    glGenFramebuffers(1, &HistoricalBGReadFB);
    glGenTextures(
        HistoricalEnhancedSlots * 4,
        &DeferredStrictAffineHistoricalEnhancedBGLayerTex[0][0]);
    glGenFramebuffers(
        HistoricalEnhancedSlots * 4,
        &DeferredStrictAffineHistoricalEnhancedBGLayerFB[0][0]);
    for (int i = 0; i < 4; i++)
    {
        glBindTexture(GL_TEXTURE_2D, EnhancedBGLayerTex[i]);
        glDefaultTexParams(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 1, 1, 0, GL_RGBA,
                     GL_HALF_FLOAT, nullptr);
        EnhancedBGLayerWidth[i] = 1;
        EnhancedBGLayerHeight[i] = 1;

        glBindFramebuffer(GL_FRAMEBUFFER, EnhancedBGLayerFB[i]);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                             EnhancedBGLayerTex[i], 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);

        for (u32 epoch = 0;
             epoch < DeferredScanlineStrictAffineInputs::
                         MaxHistoricalSourceEpochs;
             epoch++)
        {
            // Define storage at its actual size on first use. Redefining a
            // placeholder already attached to a framebuffer stalls some drivers.
            glBindTexture(GL_TEXTURE_2D, DeferredStrictAffineHistoricalBGLayerTex[epoch][i]);
            glDefaultTexParams(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, DeferredStrictAffineHistoricalBGLayerMetaTex[epoch][i]);
            glDefaultTexParams(GL_TEXTURE_2D);
            DeferredStrictAffineHistoricalBGLayerWidth[epoch][i] = 0;
            DeferredStrictAffineHistoricalBGLayerHeight[epoch][i] = 0;

            if (epoch >= HistoricalEnhancedSlots)
                continue;
            glBindTexture(GL_TEXTURE_2D, DeferredStrictAffineHistoricalEnhancedBGLayerTex[epoch][i]);
            glDefaultTexParams(GL_TEXTURE_2D);
            DeferredStrictAffineHistoricalEnhancedBGLayerWidth[epoch][i] = 0;
            DeferredStrictAffineHistoricalEnhancedBGLayerHeight[epoch][i] = 0;
        }
    }

    glGenTextures(1, &EnhancedBGInputTex);
    glBindTexture(GL_TEXTURE_2D, EnhancedBGInputTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &EnhancedBGInputFB);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedBGInputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedBGInputTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glGenTextures(1, &EnhancedBGPreparedTex);
    glBindTexture(GL_TEXTURE_2D, EnhancedBGPreparedTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &EnhancedBGPreparedFB);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedBGPreparedFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedBGPreparedTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glGenTextures(1, &EnhancedBGScaledTex);
    glBindTexture(GL_TEXTURE_2D, EnhancedBGScaledTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 2, 2, 0, GL_RGBA,
                 GL_HALF_FLOAT, nullptr);
    glGenFramebuffers(1, &EnhancedBGScaledFB);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedBGScaledFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedBGScaledTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    EnhancedBGScratchWidth = 1;
    EnhancedBGScratchHeight = 1;
    EnhancedBGScratchScale = 2;

    // generate texture to hold pre-rendered sprites

    glGenTextures(1, &SpriteTex);
    glBindTexture(GL_TEXTURE_2D, SpriteTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1024, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &SpriteFB);
    glBindFramebuffer(GL_FRAMEBUFFER, SpriteFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, SpriteTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    // Cached source-art products for affine OBJ enhancement. At output scale
    // four, CuNNy completes its product with Spline36 after the neural two-
    // times pass, while NNEDI3 runs its second reconstruction pair. The atlas
    // keeps the existing 128 OAM-slot topology, and the scratch textures
    // isolate one slot while a multipass scaler runs so neighboring sprite
    // art can never enter its reconstruction footprint.
    glGenTextures(1, &EnhancedSpriteTex);
    glBindTexture(GL_TEXTURE_2D, EnhancedSpriteTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2048, 1024, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &EnhancedSpriteFB);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedSpriteFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedSpriteTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glGenTextures(1, &EnhancedSpriteInputTex);
    glBindTexture(GL_TEXTURE_2D, EnhancedSpriteInputTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &EnhancedSpriteInputFB);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedSpriteInputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedSpriteInputTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glGenTextures(1, &EnhancedSpritePreparedTex);
    glBindTexture(GL_TEXTURE_2D, EnhancedSpritePreparedTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &EnhancedSpritePreparedFB);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedSpritePreparedFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedSpritePreparedTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glGenTextures(1, &EnhancedSpriteScaledRGBTex);
    glBindTexture(GL_TEXTURE_2D, EnhancedSpriteScaledRGBTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 128, 128, 0, GL_RGBA,
                 GL_HALF_FLOAT, nullptr);

    glGenFramebuffers(1, &EnhancedSpriteScaledRGBFB);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedSpriteScaledRGBFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedSpriteScaledRGBTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glGenTextures(1, &EnhancedSpriteScaledRGBATex);
    glBindTexture(GL_TEXTURE_2D, EnhancedSpriteScaledRGBATex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 128, 128, 0, GL_RGBA,
                 GL_HALF_FLOAT, nullptr);

    glGenFramebuffers(1, &EnhancedSpriteScaledRGBAFB);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedSpriteScaledRGBAFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedSpriteScaledRGBATex, 0);

    // generate texture to hold final (upscaled) sprites

    glGenTextures(1, &OBJLayerTex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, OBJLayerTex);
    glDefaultTexParams(GL_TEXTURE_2D_ARRAY);

    glGenTextures(1, &OBJDepthTex);
    glBindTexture(GL_TEXTURE_2D, OBJDepthTex);
    glDefaultTexParams(GL_TEXTURE_2D);

    glGenFramebuffers(1, &OBJLayerFB);

    // generate texture for the compositor output

    glGenTextures(1, &OutputTex);
    glBindTexture(GL_TEXTURE_2D, OutputTex);
    glDefaultTexParams(GL_TEXTURE_2D);

    glGenFramebuffers(1, &OutputFB);

    Parent.OutputTex2D[GPU2D.Num] = OutputTex;

    glGenTextures(1, &StrictAffineCandidateTex);
    glBindTexture(GL_TEXTURE_2D, StrictAffineCandidateTex);
    glDefaultTexParams(GL_TEXTURE_2D);

    glGenFramebuffers(1, &StrictAffineCandidateFB);

    glGenTextures(1, &StrictAffineMaskedOBJMaskTex);
    glBindTexture(GL_TEXTURE_2D, StrictAffineMaskedOBJMaskTex);
    glDefaultTexParams(GL_TEXTURE_2D);

    glGenFramebuffers(1, &StrictAffineMaskedOBJMaskFB);

    // Private output-resolution OBJ product used by the strict-affine split:
    // affine sprites and OBJ-window semantics are rendered here without the
    // ordinary sprites that the native-stack branch will reconstruct.
    glGenTextures(1, &StrictAffineOBJLayerTex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, StrictAffineOBJLayerTex);
    glDefaultTexParams(GL_TEXTURE_2D_ARRAY);

    glGenTextures(1, &StrictAffineOBJDepthTex);
    glBindTexture(GL_TEXTURE_2D, StrictAffineOBJDepthTex);
    glDefaultTexParams(GL_TEXTURE_2D);

    glGenFramebuffers(1, &StrictAffineOBJLayerFB);

    // Private presentation operand for recovered affine-OBJ fringe coverage.
    // It is never sampled by the semantic compositor.
    glGenTextures(1, &AffinePresentationOBJLayerTex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, AffinePresentationOBJLayerTex);
    glDefaultTexParams(GL_TEXTURE_2D_ARRAY);

    glGenTextures(1, &AffinePresentationOBJDepthTex);
    glBindTexture(GL_TEXTURE_2D, AffinePresentationOBJDepthTex);
    glDefaultTexParams(GL_TEXTURE_2D);

    glGenFramebuffers(1, &AffinePresentationOBJLayerFB);

    glGenTextures(1, &AffinePresentationUnderlayTex);
    glBindTexture(GL_TEXTURE_2D, AffinePresentationUnderlayTex);
    glDefaultTexParams(GL_TEXTURE_2D);

    glGenFramebuffers(1, &AffinePresentationUnderlayFB);

    // generate native-resolution textures for the whole-scene prepass path

    glGenTextures(1, &NativeOBJLayerTex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, NativeOBJLayerTex);
    glDefaultTexParams(GL_TEXTURE_2D_ARRAY);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, 256, 192, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeOBJDepthTex);
    glBindTexture(GL_TEXTURE_2D, NativeOBJDepthTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, 256, 192, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);

    glGenFramebuffers(1, &NativeOBJLayerFB);
    glBindFramebuffer(GL_FRAMEBUFFER, NativeOBJLayerFB);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeOBJLayerTex, 0, 0);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, NativeOBJLayerTex, 0, 1);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, NativeOBJLayerTex, 0, 2);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, NativeOBJDepthTex, 0);
    glDrawBuffers(3, fbassign3);

    // Native-resolution OBJ stack with the ordered presentation suffix that
    // begins at the first strict affine operand removed. It feeds black/white
    // endpoint finals while retaining the ordinary prefix as one completed
    // whole-scene scaler input; the removed suffix is reinserted in order.
    glGenTextures(1, &NativeOperandExcludedOBJLayerTex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, NativeOperandExcludedOBJLayerTex);
    glDefaultTexParams(GL_TEXTURE_2D_ARRAY);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, 256, 192, 3, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeOperandExcludedOBJDepthTex);
    glBindTexture(GL_TEXTURE_2D, NativeOperandExcludedOBJDepthTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, 256, 192, 0,
                 GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);

    glGenFramebuffers(1, &NativeOperandExcludedOBJLayerFB);
    glBindFramebuffer(GL_FRAMEBUFFER, NativeOperandExcludedOBJLayerFB);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                              NativeOperandExcludedOBJLayerTex, 0, 0);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                              NativeOperandExcludedOBJLayerTex, 0, 1);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2,
                              NativeOperandExcludedOBJLayerTex, 0, 2);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                         NativeOperandExcludedOBJDepthTex, 0);
    glDrawBuffers(3, fbassign3);

    glGenTextures(1, &NativeOutputTex);
    glBindTexture(GL_TEXTURE_2D, NativeOutputTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeTopColorTex);
    glBindTexture(GL_TEXTURE_2D, NativeTopColorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeSecondColorTex);
    glBindTexture(GL_TEXTURE_2D, NativeSecondColorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeMetaTex);
    glBindTexture(GL_TEXTURE_2D, NativeMetaTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeOrdinaryOBJRGBATex);
    glBindTexture(GL_TEXTURE_2D, NativeOrdinaryOBJRGBATex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeOrdinaryOBJPreparedTex);
    glBindTexture(GL_TEXTURE_2D, NativeOrdinaryOBJPreparedTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeLayerDebugTex);
    glBindTexture(GL_TEXTURE_2D, NativeLayerDebugTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeExactFinalTex);
    glBindTexture(GL_TEXTURE_2D, NativeExactFinalTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeDirect3DTex);
    glBindTexture(GL_TEXTURE_2D, NativeDirect3DTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeDirect3DSemanticsTex);
    glBindTexture(GL_TEXTURE_2D, NativeDirect3DSemanticsTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeDirect3DOperatorTex);
    glBindTexture(GL_TEXTURE_2D, NativeDirect3DOperatorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 256, 192, 0, GL_RED,
                 GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeDirect3DCompositorTex);
    glBindTexture(GL_TEXTURE_2D, NativeDirect3DCompositorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeOverlayBlack3DTex);
    glBindTexture(GL_TEXTURE_2D, NativeOverlayBlack3DTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeOverlayWhite3DTex);
    glBindTexture(GL_TEXTURE_2D, NativeOverlayWhite3DTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    auto initCaptureEndpointTex = [](GLuint& tex, int size, int layers, u32 color)
    {
        std::vector<u32> pixels(static_cast<size_t>(size) * size * layers, color);
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D_ARRAY, tex);
        glDefaultTexParams(GL_TEXTURE_2D_ARRAY);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, size, size, layers, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    };
    initCaptureEndpointTex(NativeOverlayBlackCapture128Tex, 128, 16, 0xFF000000u);
    initCaptureEndpointTex(NativeOverlayWhiteCapture128Tex, 128, 16, 0xFFFFFFFFu);
    initCaptureEndpointTex(NativeOverlayBlackCapture256Tex, 256, 4, 0xFF000000u);
    initCaptureEndpointTex(NativeOverlayWhiteCapture256Tex, 256, 4, 0xFFFFFFFFu);

    glGenTextures(1, &NativeOverlayTrueFinalTex);
    glBindTexture(GL_TEXTURE_2D, NativeOverlayTrueFinalTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeOverlayReconstructedTex);
    glBindTexture(GL_TEXTURE_2D, NativeOverlayReconstructedTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeOverlayErrorTex);
    glBindTexture(GL_TEXTURE_2D, NativeOverlayErrorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &NativeOverlayConfidenceTex);
    glBindTexture(GL_TEXTURE_2D, NativeOverlayConfidenceTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &NativeOutputFB);
    glBindFramebuffer(GL_FRAMEBUFFER, NativeOutputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeOutputTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, NativeTopColorTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, NativeSecondColorTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, NativeMetaTex, 0);
    glDrawBuffers(4, fbassign4);

    glGenFramebuffers(1, &NativeLayerDebugFB);
    glBindFramebuffer(GL_FRAMEBUFFER, NativeLayerDebugFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeLayerDebugTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glGenFramebuffers(1, &NativeExactFinalFB);
    glBindFramebuffer(GL_FRAMEBUFFER, NativeExactFinalFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeExactFinalTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glGenFramebuffers(1, &NativeDirect3DFB);
    glBindFramebuffer(GL_FRAMEBUFFER, NativeDirect3DFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeDirect3DTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, NativeDirect3DSemanticsTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, NativeDirect3DCompositorTex, 0);
    glDrawBuffers(3, fbassign3);

    glGenTextures(1, &UpscaledTopColorTex);
    glBindTexture(GL_TEXTURE_2D, UpscaledTopColorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &UpscaledSecondColorTex);
    glBindTexture(GL_TEXTURE_2D, UpscaledSecondColorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &UpscaledMetaTex);
    glBindTexture(GL_TEXTURE_2D, UpscaledMetaTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &UpscaledCoverageTex);
    glBindTexture(GL_TEXTURE_2D, UpscaledCoverageTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &UpscaledOrdinaryOBJRGBATex);
    glBindTexture(GL_TEXTURE_2D, UpscaledOrdinaryOBJRGBATex);
    glDefaultTexParams(GL_TEXTURE_2D);
    const int artworkScale = CachedArtworkSourceScale(ScaleFactor);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 256 * artworkScale, 192 * artworkScale, 0,
                 GL_RGBA, GL_HALF_FLOAT, nullptr);

    glGenTextures(1, &UpscaledExactFinalTex);
    glBindTexture(GL_TEXTURE_2D, UpscaledExactFinalTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &UpscaledOverlayOpaqueWhiteTex);
    glBindTexture(GL_TEXTURE_2D, UpscaledOverlayOpaqueWhiteTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &UpscaledGuardColorTex);
    glBindTexture(GL_TEXTURE_2D, UpscaledGuardColorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &UpscaledOverlayUnderlayWeightTex);
    glBindTexture(GL_TEXTURE_2D, UpscaledOverlayUnderlayWeightTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &UpscaledOverlayOwnershipTex);
    glBindTexture(GL_TEXTURE_2D, UpscaledOverlayOwnershipTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &HybridForegroundTex);
    glBindTexture(GL_TEXTURE_2D, HybridForegroundTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &HybridNativeFallbackTex);
    glBindTexture(GL_TEXTURE_2D, HybridNativeFallbackTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &Hybrid2DBaseTex);
    glBindTexture(GL_TEXTURE_2D, Hybrid2DBaseTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &HybridLegacyCandidateTex);
    glBindTexture(GL_TEXTURE_2D, HybridLegacyCandidateTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &HybridSelectorTex);
    glBindTexture(GL_TEXTURE_2D, HybridSelectorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &HybridCoverageMissTex);
    glBindTexture(GL_TEXTURE_2D, HybridCoverageMissTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &HybridForegroundAlphaTex);
    glBindTexture(GL_TEXTURE_2D, HybridForegroundAlphaTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenTextures(1, &HybridFinalSourceTex);
    glBindTexture(GL_TEXTURE_2D, HybridFinalSourceTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &WholeSceneSourceABlitFB);

    for (int i = 0; i < kCaptureBackedHandoffRouteSlots; i++)
    {
        glGenTextures(1, &CaptureBackedRouteGL[i].Handoff3DTex);
        glGenFramebuffers(1, &CaptureBackedRouteGL[i].Handoff3DFB);
        glGenTextures(1, &CaptureBackedRouteGL[i].ProductTex);
        glGenFramebuffers(1, &CaptureBackedRouteGL[i].ProductFB);
        glGenTextures(1, &CaptureBackedRouteGL[i].EventProductTex);
        glGenFramebuffers(1, &CaptureBackedRouteGL[i].EventProductFB);

        glBindTexture(GL_TEXTURE_2D, CaptureBackedRouteGL[i].Handoff3DTex);
        glDefaultTexParams(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, CaptureBackedRouteGL[i].Handoff3DFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureBackedRouteGL[i].Handoff3DTex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);

        glBindTexture(GL_TEXTURE_2D, CaptureBackedRouteGL[i].ProductTex);
        glDefaultTexParams(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, CaptureBackedRouteGL[i].ProductFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureBackedRouteGL[i].ProductTex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);

        glBindTexture(GL_TEXTURE_2D, CaptureBackedRouteGL[i].EventProductTex);
        glDefaultTexParams(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        glBindFramebuffer(GL_FRAMEBUFFER, CaptureBackedRouteGL[i].EventProductFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureBackedRouteGL[i].EventProductTex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
    }

    glGenFramebuffers(1, &UpscaledStateFB);
    glBindFramebuffer(GL_FRAMEBUFFER, UpscaledStateFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, UpscaledTopColorTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, UpscaledSecondColorTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, UpscaledMetaTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, UpscaledCoverageTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT4, UpscaledExactFinalTex, 0);
    glDrawBuffers(5, fbassign5);

    glGenTextures(1, &NNEDI3VerticalTex);
    glBindTexture(GL_TEXTURE_2D, NNEDI3VerticalTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 256, 384, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);

    glGenTextures(1, &NNEDI3Vertical4xTex);
    glBindTexture(GL_TEXTURE_2D, NNEDI3Vertical4xTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 512, 768, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);

    glGenTextures(1, &NNEDI3Luma4xTex);
    glBindTexture(GL_TEXTURE_2D, NNEDI3Luma4xTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 1024, 768, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);

    glGenFramebuffers(1, &ArtCNNOutputFB);

    glGenTextures(1, &XBRZInfoTex);
    glBindTexture(GL_TEXTURE_2D, XBRZInfoTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    XBRZInfoWidth = 256;
    XBRZInfoHeight = 192;

    glGenFramebuffers(1, &XBRZInfoFB);
    glBindFramebuffer(GL_FRAMEBUFFER, XBRZInfoFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, XBRZInfoTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    // generate UBOs

    glGenBuffers(1, &LayerConfigUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, LayerConfigUBO);
    static_assert((sizeof(sLayerConfig) & 15) == 0);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(sLayerConfig), nullptr, GL_STREAM_DRAW);

    glGenBuffers(1, &SpriteConfigUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, SpriteConfigUBO);
    static_assert((sizeof(sSpriteConfig) & 15) == 0);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(sSpriteConfig), nullptr, GL_STREAM_DRAW);

    glGenBuffers(1, &ScanlineConfigUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, ScanlineConfigUBO);
    static_assert((sizeof(sScanlineConfig) & 15) == 0);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(sScanlineConfig), nullptr, GL_STREAM_DRAW);

    glGenBuffers(1, &SpriteScanlineConfigUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, SpriteScanlineConfigUBO);
    static_assert((sizeof(sSpriteScanlineConfig) & 15) == 0);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(sSpriteScanlineConfig), nullptr, GL_STREAM_DRAW);

    glGenBuffers(1, &CompositorConfigUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, CompositorConfigUBO);
    static_assert((sizeof(sCompositorConfig) & 15) == 0);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(sCompositorConfig), nullptr, GL_STREAM_DRAW);

    return true;
}

void GLRenderer2D::DeleteShaders()
{
    glDeleteProgram(LayerPreShader);
    glDeleteProgram(SpritePreShader);
    glDeleteProgram(SpriteShader);
    glDeleteProgram(StandardCompositor.Shader);
    glDeleteProgram(EnhancedCompositor.Shader);
    glDeleteProgram(NativePrepassShader);
    glDeleteProgram(NativeUpscaleShader);
    glDeleteProgram(NativeBoundaryGuardShader);
    glDeleteProgram(NativeResolveShader);
    glDeleteProgram(OrdinaryOBJBandPresentationShader);
    glDeleteProgram(OrdinaryOBJSpecialCompositeShader);
    glDeleteProgram(ResolvedOBJMergeShader);
    glDeleteProgram(StrictAffineOrdinaryOBJCompositeShader);
    glDeleteProgram(StrictAffineMaskedOBJMaskShader);
    glDeleteProgram(StrictAffineMaskedOBJMLAAShader);
    glDeleteProgram(AffineOBJPresentationCompositeShader);
    glDeleteProgram(Native3DResolveShader);
    glDeleteProgram(OverlayEndpointShader);
    glDeleteProgram(OverlayCompositeShader);
    glDeleteProgram(OverlayHybridCompositeShader);
    glDeleteProgram(OverlayDebugShader);
    glDeleteProgram(MasterBrightnessShader);
    glDeleteProgram(RGBAToYUVAShader);
    glDeleteProgram(FilterInputChangeShader);
    glDeleteProgram(Spline36Shader);
    glDeleteProgram(ArtCNNYUVAToRGBA2xShader);
    glDeleteProgram(AlphaReplaceShader);
    glDeleteProgram(ReconstructionAlphaShader);
    glDeleteProgram(MidpointAlphaShader);
    glDeleteProgram(TransparentRGBPadShader);
    glDeleteProgram(OpaqueOBJAssemblyShader);
    glDeleteProgram(XBRZPreprocessShader);
    glDeleteProgram(XBRZFreescaleShader);

    glDeleteTextures(1, &MosaicTex);
}

GLRenderer2D::~GLRenderer2D()
{
    if (NativeSpline4xProgram) glDeleteProgram(NativeSpline4xProgram);
    glDeleteTextures(2, NativeSpline4xRows);
    glDeleteFramebuffers(1, &NativeSpline4xFB);
    if (LayerReuseCount || BandReuseCount || ForegroundReuseCount)
        Log(LogLevel::Debug, "OpenGL engine %d reused %llu layer filters, %llu sprite bands, %llu foregrounds from producer inputs\n",
            GPU2D.Num, static_cast<unsigned long long>(LayerReuseCount), static_cast<unsigned long long>(BandReuseCount),
            static_cast<unsigned long long>(ForegroundReuseCount));
    glDeleteQueries(1, &FilterInputQuery);
    glDeleteTextures(1, &AlternateCoverageTex);
    glDeleteFramebuffers(1, &AlternateNativeFB);
    glDeleteTextures(3, LayerFilterHistory.Inputs.data());
    for (const auto& band : BandFilterHistory)
        glDeleteTextures(1, band.Inputs.data());
    glDeleteTextures(1, &Spline36RowTexture);
    glDeleteTextures(1, &BitmapRowVRAMTex);
    glDeleteTextures(1, &BitmapRowColorTex);
    glDeleteFramebuffers(1, &BitmapRowFB);
    // Scratch textures belong to each engine; only shader programs are shared.
    glDeleteTextures(1, &OpaqueOBJAssemblyTex);
    glDeleteFramebuffers(1, &OpaqueOBJAssemblyFB);
    glDeleteBuffers(1, &SpritePreVtxBuffer);
    glDeleteVertexArrays(1, &SpritePreVtxArray);

    glDeleteBuffers(1, &SpriteVtxBuffer);
    glDeleteVertexArrays(1, &SpriteVtxArray);

    glDeleteBuffers(1, &LayerConfigUBO);
    glDeleteBuffers(1, &SpriteConfigUBO);

    glDeleteTextures(1, &VRAMTex_BG);
    glDeleteTextures(1, &VRAMTex_OBJ);
    glDeleteTextures(1, &PalTex_BG);
    glDeleteTextures(1, &PalTex_OBJ);
    glDeleteTextures(1, &BlankColorTex);

    glDeleteTextures(22, AllBGLayerTex);
    glDeleteTextures(22, AllBGLayerMetaTex);
    glDeleteFramebuffers(22, AllBGLayerFB);
    glDeleteTextures(4, EnhancedBGLayerTex);
    glDeleteFramebuffers(4, EnhancedBGLayerFB);
    constexpr int historicalTextureCount =
        DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs * 4;
    glDeleteTextures(
        historicalTextureCount,
        &DeferredStrictAffineHistoricalBGLayerTex[0][0]);
    glDeleteTextures(
        historicalTextureCount,
        &DeferredStrictAffineHistoricalBGLayerMetaTex[0][0]);
    glDeleteTextures(2, HistoricalTextStripTex);
    glDeleteFramebuffers(1, &HistoricalBGReadFB);
    glDeleteTextures(
        HistoricalEnhancedSlots * 4,
        &DeferredStrictAffineHistoricalEnhancedBGLayerTex[0][0]);
    glDeleteFramebuffers(
        HistoricalEnhancedSlots * 4,
        &DeferredStrictAffineHistoricalEnhancedBGLayerFB[0][0]);
    glDeleteTextures(1, &EnhancedBGInputTex);
    glDeleteFramebuffers(1, &EnhancedBGInputFB);
    glDeleteTextures(1, &EnhancedBGPreparedTex);
    glDeleteFramebuffers(1, &EnhancedBGPreparedFB);
    glDeleteTextures(1, &EnhancedBGScaledTex);
    glDeleteFramebuffers(1, &EnhancedBGScaledFB);

    glDeleteTextures(1, &SpriteTex);
    glDeleteFramebuffers(1, &SpriteFB);
    glDeleteTextures(1, &EnhancedSpriteTex);
    glDeleteFramebuffers(1, &EnhancedSpriteFB);
    glDeleteTextures(1, &EnhancedSpriteInputTex);
    glDeleteFramebuffers(1, &EnhancedSpriteInputFB);
    glDeleteTextures(1, &EnhancedSpritePreparedTex);
    glDeleteFramebuffers(1, &EnhancedSpritePreparedFB);
    glDeleteTextures(1, &EnhancedSpriteScaledRGBTex);
    glDeleteFramebuffers(1, &EnhancedSpriteScaledRGBFB);
    glDeleteTextures(1, &EnhancedSpriteScaledRGBATex);
    glDeleteFramebuffers(1, &EnhancedSpriteScaledRGBAFB);

    glDeleteTextures(1, &OBJLayerTex);
    glDeleteTextures(1, &OBJDepthTex);
    glDeleteFramebuffers(1, &OBJLayerFB);

    glDeleteTextures(1, &OutputTex);
    glDeleteFramebuffers(1, &OutputFB);
    glDeleteTextures(1, &StrictAffineCandidateTex);
    glDeleteFramebuffers(1, &StrictAffineCandidateFB);
    glDeleteTextures(1, &StrictAffineMaskedOBJMaskTex);
    glDeleteFramebuffers(1, &StrictAffineMaskedOBJMaskFB);
    glDeleteTextures(1, &StrictAffineSupersamplePresentationOBJLayerTex);
    glDeleteTextures(1, &StrictAffineSupersamplePresentationOBJDepthTex);
    glDeleteFramebuffers(1,
                         &StrictAffineSupersamplePresentationOBJLayerFB);
    glDeleteTextures(1, &StrictAffineOBJLayerTex);
    glDeleteTextures(1, &StrictAffineOBJDepthTex);
    glDeleteFramebuffers(1, &StrictAffineOBJLayerFB);
    glDeleteTextures(1, &AffinePresentationOBJLayerTex);
    glDeleteTextures(1, &AffinePresentationOBJDepthTex);
    glDeleteFramebuffers(1, &AffinePresentationOBJLayerFB);
    glDeleteTextures(1, &AffineOverlapDebugTex);
    glDeleteTextures(1, &AffineOverlapInputDebugTex);
    glDeleteFramebuffers(1, &AffineOverlapCopyFB);
    glDeleteTextures(1, &AffinePresentationUnderlayTex);
    glDeleteFramebuffers(1, &AffinePresentationUnderlayFB);

    glDeleteTextures(1, &NativeOBJLayerTex);
    glDeleteTextures(1, &NativeOBJDepthTex);
    glDeleteFramebuffers(1, &NativeOBJLayerFB);
    glDeleteTextures(1, &NativeOperandExcludedOBJLayerTex);
    glDeleteTextures(1, &NativeOperandExcludedOBJDepthTex);
    glDeleteFramebuffers(1, &NativeOperandExcludedOBJLayerFB);
    glDeleteTextures(1, &OrdinaryOBJBandLayerTex);
    glDeleteFramebuffers(1, &OrdinaryOBJBandLayerFB);
    glDeleteTextures(1, &OrdinaryOBJBandScaledTex);
    glDeleteFramebuffers(1, &OrdinaryOBJBandScaledFB);
    glDeleteTextures(1, &ResolvedOrdinaryOBJNativeLayerTex);
    glDeleteFramebuffers(1, &ResolvedOrdinaryOBJNativeLayerFB);
    glDeleteTextures(1, &ResolvedOrdinaryOBJTex);
    glDeleteFramebuffers(1, &ResolvedOrdinaryOBJFB);

    glDeleteTextures(1, &NativeOutputTex);
    glDeleteTextures(1, &NativeTopColorTex);
    glDeleteTextures(1, &NativeSecondColorTex);
    glDeleteTextures(1, &MovieMetaTex);
    glDeleteFramebuffers(1, &MovieMetaFB);
    glDeleteTextures(1, &NativeMetaTex);
    glDeleteTextures(1, &NativeOrdinaryOBJRGBATex);
    glDeleteTextures(1, &NativeOrdinaryOBJPreparedTex);
    glDeleteTextures(1, &NativeLayerDebugTex);
    glDeleteTextures(1, &NativeExactFinalTex);
    glDeleteTextures(1, &NativeDirect3DTex);
    glDeleteTextures(1, &NativeDirect3DSemanticsTex);
    glDeleteTextures(1, &NativeDirect3DOperatorTex);
    glDeleteTextures(1, &NativeDirect3DCompositorTex);
    glDeleteTextures(1, &NativeOverlayBlack3DTex);
    glDeleteTextures(1, &NativeOverlayWhite3DTex);
    glDeleteTextures(1, &NativeOverlayBlackCapture128Tex);
    glDeleteTextures(1, &NativeOverlayWhiteCapture128Tex);
    glDeleteTextures(2, CopiedBitmapEndpointTex);
    glDeleteTextures(1, &CopiedBitmapNativePresentationTex);
    glDeleteTextures(1, &NativeOverlayBlackCapture256Tex);
    glDeleteTextures(1, &NativeOverlayWhiteCapture256Tex);
    glDeleteTextures(1, &NativeOverlayTrueFinalTex);
    glDeleteTextures(1, &NativeOverlayReconstructedTex);
    glDeleteTextures(1, &NativeOverlayErrorTex);
    glDeleteTextures(1, &NativeOverlayConfidenceTex);
    glDeleteFramebuffers(1, &NativeOutputFB);
    glDeleteFramebuffers(1, &NativeLayerDebugFB);
    glDeleteFramebuffers(1, &NativeExactFinalFB);
    glDeleteFramebuffers(1, &NativeDirect3DFB);

    glDeleteTextures(1, &UpscaledTopColorTex);
    glDeleteTextures(1, &UpscaledSecondColorTex);
    glDeleteTextures(1, &UpscaledMetaTex);
    glDeleteTextures(1, &UpscaledCoverageTex);
    glDeleteTextures(1, &UpscaledOrdinaryOBJRGBATex);
    glDeleteTextures(1, &UpscaledExactFinalTex);
    glDeleteTextures(1, &UpscaledOverlayOpaqueWhiteTex);
    glDeleteTextures(1, &UpscaledGuardColorTex);
    glDeleteTextures(1, &UpscaledOverlayUnderlayWeightTex);
    glDeleteTextures(1, &UpscaledOverlayOwnershipTex);
    glDeleteTextures(1, &HybridForegroundTex);
    glDeleteTextures(1, &HybridNativeFallbackTex);
    glDeleteTextures(1, &Hybrid2DBaseTex);
    glDeleteTextures(1, &HybridLegacyCandidateTex);
    glDeleteTextures(1, &HybridSelectorTex);
    glDeleteTextures(1, &HybridCoverageMissTex);
    glDeleteTextures(1, &HybridForegroundAlphaTex);
    glDeleteTextures(1, &HybridFinalSourceTex);
    glDeleteFramebuffers(1, &WholeSceneSourceABlitFB);
    for (int i = 0; i < kCaptureBackedHandoffRouteSlots; i++)
    {
        glDeleteTextures(1, &CaptureBackedRouteGL[i].Handoff3DTex);
        glDeleteFramebuffers(1, &CaptureBackedRouteGL[i].Handoff3DFB);
        glDeleteTextures(1, &CaptureBackedRouteGL[i].ProductTex);
        glDeleteFramebuffers(1, &CaptureBackedRouteGL[i].ProductFB);
        glDeleteTextures(1, &CaptureBackedRouteGL[i].EventProductTex);
        glDeleteFramebuffers(1, &CaptureBackedRouteGL[i].EventProductFB);
    }
    glDeleteFramebuffers(1, &UpscaledStateFB);

    ScreenWork.Release();
    ArtworkWork.Release();
    glDeleteTextures(1, &NNEDI3VerticalTex);
    glDeleteTextures(1, &NNEDI3Vertical4xTex);
    glDeleteTextures(1, &NNEDI3Luma4xTex);
    glDeleteFramebuffers(1, &ArtCNNOutputFB);
    glDeleteTextures(1, &XBRZInfoTex);
    glDeleteFramebuffers(1, &XBRZInfoFB);

    glDeleteBuffers(1, &ScanlineConfigUBO);
    glDeleteBuffers(1, &SpriteScanlineConfigUBO);
    glDeleteBuffers(1, &CompositorConfigUBO);
}

void GLRenderer2D::Reset()
{
    WholeSceneBatchedBlend = false;
    WindowBatchLimit = 0;
    CurrentNativeInput = FilteredNativeInput = RetainedForegroundInput = 0;
    SpriteInputRows = {};
    BGTextureRevisions = {};
    LayerFilterHistory.Valid = false;
    for (auto& band : BandFilterHistory) band.Valid = false;
    CopiedBitmapProof = {};
    CopiedBitmapLayer = -1;
    CopiedBitmapAppliedGeneration = CopiedBitmapAppliedEvent = 0;
    CopiedBitmapNativePresentationValid = false;
    CopiedBitmapAppliedBank = -1;
    BitmapRowCandidate = BitmapRowDeferred = BitmapRowRendering = false;
    BitmapRowLayer = -1;
    BitmapRowEnd = 0;
    WholeSceneDebugProducts = {};
    memset(BGLayerFB, 0, sizeof(BGLayerFB));
    memset(BGLayerTex, 0, sizeof(BGLayerTex));
    memset(BGLayerMetaTex, 0, sizeof(BGLayerMetaTex));

    memset(&LayerConfig, 0, sizeof(LayerConfig));
    memset(&SpriteConfig, 0, sizeof(SpriteConfig));
    memset(&ScanlineConfig, 0, sizeof(ScanlineConfig));
    PreviousAffineScanline = {};
    memset(&SpriteScanlineConfig, 0, sizeof(SpriteScanlineConfig));
    memset(&CompositorConfig, 0, sizeof(CompositorConfig));

    int bgheight = (GPU2D.Num == 0) ? 512 : 128;
    int objheight = (GPU2D.Num == 0) ? 256 : 128;
    LayerConfig.uVRAMMask = bgheight - 1;
    SpriteConfig.uVRAMMask = objheight - 1;
    UploadedOBJVRAM.assign(objheight * 1024, 0);
    std::fill(std::begin(UploadedOBJPalette), std::end(UploadedOBJPalette), 0);
    for (auto& pixels : SpriteArtworkPixels) pixels.clear();
    ResolvedOrdinaryOBJValid = false;
    ResolvedOrdinaryOBJArtworkChecked = false;
    ResolvedOrdinaryOBJArtwork.clear();
    ResolvedOrdinaryOBJLayout.clear();
    ++ResolvedOrdinaryOBJArtworkGeneration;
    std::fill(std::begin(ConnectedOBJSourcePartnerPlusOne), std::end(ConnectedOBJSourcePartnerPlusOne), 0);

    LastLine = 0;

    UnitEnabled = false;

    DispCnt = 0;
    LayerEnable = 0;
    OBJEnable = 0;
    ForcedBlank = 0;
    memset(BGCnt, 0, sizeof(BGCnt));
    BlendCnt = 0;
    EVA = 0; EVB = 0; EVY = 0;

    memset(BGVRAMRange, 0xFF, sizeof(BGVRAMRange));
    BGVRAMUploadCache.Reset();
    PendingTextBGWrites.Clear();
    JoinedTextBGRows = false;

    LayerConfigDirty = true;
    DeferredLayerPrerenderDirty = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        DeferredLayerPrerenderFirstRow[layer] = -1;
        DeferredLayerPrerenderLastRow[layer] = -1;
    }

    LastSpriteLine = 0;
    memset(OAM, 0, sizeof(OAM));
    WideOBJWindowProofBits = 0;
    NumSprites = 0;
    SpriteUseMosaic = false;

    SpriteDispCnt = 0;
    SpriteConfigDirty = true;
    SpriteDirty = true;
    SpriteVRAMPending = false;
    SpriteBandCount = 0;
    SpriteBandsInvalid = false;
    SpriteSourceGeneration++;
    InvalidateEnhancedOBJSources();
    for (int layer = 0; layer < 4; layer++)
    {
        BGLayerSourceGeneration[layer]++;
        BGLayerArtworkGeneration[layer]++;
        BGArtworkCache[layer].Reset();
        NativeBGPrerenderTexture[layer] = 0;
        EnhancedBGLayerSourceGeneration[layer] = 0;
    }

    memset(TempPalBuffer, 0, sizeof(TempPalBuffer));
    memset(UploadedBGPalette, 0, sizeof(UploadedBGPalette));
    UploadedBGPaletteValid = false;

    WholeSceneScaleState = WholeSceneScaleEligibility::ScreenUnavailable;
    PreparedPresentation = {};
    WholeSceneTrace = {};
    WholeScenePlan = {};
    WholeSceneExecutionTrace = {};
    StrictAffineOrderedAssessment = {};
    WholeScenePhysicalPresentationBrightnessActive = false;
    WholeScenePhysicalPresentationBrightnessNextActive = false;
    WholeScenePhysicalPresentationBrightnessState = 0;
    WholeScenePhysicalPresentationBrightnessNextState = 0;
    WholeSceneDebugPoison = {};
    ResetWholeSceneNativeProductTracking();
    ResetStrictAffineGeometryDemand();
}

void GLRenderer2D::SetScaleFactor(int scale)
{
    if (scale == ScaleFactor)
        return;

    WholeSceneDebugProducts = {};
    CurrentNativeInput = FilteredNativeInput = RetainedForegroundInput = 0;
    SpriteInputRows = {};
    LayerFilterHistory.Valid = false;
    for (auto& band : BandFilterHistory) band.Valid = false;
    glDeleteTextures(1, &AlternateCoverageTex);
    AlternateCoverageTex = 0;
    FilteredCoverageDisplaced = false;
    ScaleFactor = scale;
    ScreenW = 256 * scale;
    ScreenH = 192 * scale;

    const GLenum fbassign2[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    const GLenum fbassign3[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
    const GLenum fbassign5[] = {
        GL_COLOR_ATTACHMENT0,
        GL_COLOR_ATTACHMENT1,
        GL_COLOR_ATTACHMENT2,
        GL_COLOR_ATTACHMENT3,
        GL_COLOR_ATTACHMENT4,
    };

    glUseProgram(Compositor->Shader);
    glUniform1i(Compositor->ScaleULoc, ScaleFactor);
    glUseProgram(NativeUpscaleShader);
    glUniform1i(NativeUpscaleScaleULoc, ScaleFactor);
    glUseProgram(NativeResolveShader);
    glUniform1i(NativeResolveScaleULoc, ScaleFactor);
    glUseProgram(OverlayCompositeShader);
    glUniform1i(OverlayCompositeScaleULoc, ScaleFactor);
    glUseProgram(OverlayHybridCompositeShader);
    glUniform1i(OverlayHybridCompositeScaleULoc, ScaleFactor);

    glBindTexture(GL_TEXTURE_2D_ARRAY, OBJLayerTex);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, ScreenW, ScreenH, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, OBJDepthTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, ScreenW, ScreenH, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);

    glBindFramebuffer(GL_FRAMEBUFFER, OBJLayerFB);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, OBJLayerTex, 0, 0);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, OBJLayerTex, 0, 1);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, OBJLayerTex, 0, 2);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, OBJDepthTex, 0);
    glDrawBuffers(3, fbassign3);

    glBindTexture(GL_TEXTURE_2D_ARRAY, StrictAffineOBJLayerTex);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, ScreenW, ScreenH, 3,
                 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, StrictAffineOBJDepthTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, ScreenW, ScreenH,
                 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);

    glBindFramebuffer(GL_FRAMEBUFFER, StrictAffineOBJLayerFB);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                              StrictAffineOBJLayerTex, 0, 0);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                              StrictAffineOBJLayerTex, 0, 1);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2,
                              StrictAffineOBJLayerTex, 0, 2);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                         StrictAffineOBJDepthTex, 0);
    glDrawBuffers(3, fbassign3);

    glBindTexture(GL_TEXTURE_2D_ARRAY, AffinePresentationOBJLayerTex);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, ScreenW, ScreenH, 3,
                 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, AffinePresentationOBJDepthTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, ScreenW, ScreenH,
                 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);

    glBindFramebuffer(GL_FRAMEBUFFER, AffinePresentationOBJLayerFB);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                              AffinePresentationOBJLayerTex, 0, 0);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                              AffinePresentationOBJLayerTex, 0, 1);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2,
                              AffinePresentationOBJLayerTex, 0, 2);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                         AffinePresentationOBJDepthTex, 0);
    glDrawBuffers(3, fbassign3);

    glBindTexture(GL_TEXTURE_2D, AffinePresentationUnderlayTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, AffinePresentationUnderlayFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         AffinePresentationUnderlayTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glBindTexture(GL_TEXTURE_2D, OutputTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, StrictAffineCandidateTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, StrictAffineCandidateFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, StrictAffineCandidateTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glBindTexture(GL_TEXTURE_2D, StrictAffineMaskedOBJMaskTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, StrictAffineMaskedOBJMaskFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         StrictAffineMaskedOBJMaskTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glBindTexture(GL_TEXTURE_2D, UpscaledTopColorTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, UpscaledSecondColorTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, UpscaledMetaTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, UpscaledCoverageTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, UpscaledOrdinaryOBJRGBATex);
    const int artworkScale = CachedArtworkSourceScale(ScaleFactor);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 256 * artworkScale, 192 * artworkScale, 0,
                 GL_RGBA, GL_HALF_FLOAT, nullptr);

    glBindTexture(GL_TEXTURE_2D, UpscaledExactFinalTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, UpscaledOverlayOpaqueWhiteTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, UpscaledGuardColorTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, UpscaledOverlayUnderlayWeightTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, UpscaledOverlayOwnershipTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, HybridForegroundTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, HybridNativeFallbackTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, Hybrid2DBaseTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, HybridLegacyCandidateTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, HybridSelectorTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, HybridCoverageMissTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, HybridForegroundAlphaTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, HybridFinalSourceTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    for (int i = 0; i < kCaptureBackedHandoffRouteSlots; i++)
    {
        glBindTexture(GL_TEXTURE_2D, CaptureBackedRouteGL[i].Handoff3DTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, CaptureBackedRouteGL[i].Handoff3DFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureBackedRouteGL[i].Handoff3DTex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);

        glBindTexture(GL_TEXTURE_2D, CaptureBackedRouteGL[i].ProductTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, CaptureBackedRouteGL[i].ProductFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureBackedRouteGL[i].ProductTex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);

        glBindTexture(GL_TEXTURE_2D, CaptureBackedRouteGL[i].EventProductTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ScreenW, ScreenH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, CaptureBackedRouteGL[i].EventProductFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureBackedRouteGL[i].EventProductTex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
    }
    InvalidateCaptureBackedHandoffSnapshot();

    glBindFramebuffer(GL_FRAMEBUFFER, OutputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, OutputTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glBindFramebuffer(GL_FRAMEBUFFER, UpscaledStateFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, UpscaledTopColorTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, UpscaledSecondColorTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, UpscaledMetaTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, UpscaledCoverageTex, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT4, UpscaledExactFinalTex, 0);
    glDrawBuffers(5, fbassign5);
}

bool GLRenderer2D::EnsureStrictAffineSupersampleTargets(int width, int height)
{
    if (width <= 0 || height <= 0)
        return false;
    if (StrictAffineSupersampleWidth == static_cast<u32>(width) &&
        StrictAffineSupersampleHeight == static_cast<u32>(height) &&
        StrictAffineSupersamplePresentationOBJLayerTex != 0)
    {
        return true;
    }

    const GLint maxTextureSize = Parent.MaxTextureSize();
    if (width > maxTextureSize || height > maxTextureSize)
        return false;

    if (StrictAffineSupersamplePresentationOBJLayerTex == 0)
    {
        glGenTextures(1, &StrictAffineSupersamplePresentationOBJLayerTex);
        glGenTextures(1, &StrictAffineSupersamplePresentationOBJDepthTex);
        glGenFramebuffers(1,
                          &StrictAffineSupersamplePresentationOBJLayerFB);
    }

    glBindTexture(GL_TEXTURE_2D_ARRAY,
                  StrictAffineSupersamplePresentationOBJLayerTex);
    glDefaultTexParams(GL_TEXTURE_2D_ARRAY);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, width, height, 3, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindTexture(GL_TEXTURE_2D,
                  StrictAffineSupersamplePresentationOBJDepthTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, width, height, 0,
                 GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER,
                      StrictAffineSupersamplePresentationOBJLayerFB);
    glFramebufferTextureLayer(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        StrictAffineSupersamplePresentationOBJLayerTex, 0, 0);
    glFramebufferTextureLayer(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
        StrictAffineSupersamplePresentationOBJLayerTex, 0, 1);
    glFramebufferTextureLayer(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2,
        StrictAffineSupersamplePresentationOBJLayerTex, 0, 2);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                         StrictAffineSupersamplePresentationOBJDepthTex, 0);
    const GLenum objBuffers[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
    glDrawBuffers(3, objBuffers);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        return false;

    StrictAffineSupersampleWidth = static_cast<u32>(width);
    StrictAffineSupersampleHeight = static_cast<u32>(height);
    return true;
}

void GLRenderer2D::SetRenderSettings(int scale, const RendererSettings::WholeScene2DScaleSettings& settings)
{
    RetainedForegroundInput = 0;
    WholeSceneDebugProducts = {};
    const bool trackedArtwork = TracksSpriteArtwork();
    SetScaleFactor(scale);
    SetWholeSceneScaleRequested(settings.Enabled);
    SetWholeSceneScaleSourceBoundaryGuard(settings.SourceBoundaryGuard);
    SetWholeSceneScaleMode(settings.Mode);
    SetWholeSceneScaleAlgorithm(settings.Algorithm);
    SetWholeSceneScaleFragmentationFallback(settings.FragmentationFallback);
    SetWholeSceneScaleExactFinalFallback(settings.ExactFinalFallback);
    SetWholeSceneScaleForegroundOverlay(settings.ForegroundOverlay);
    SetWholeSceneScaleCaptureBacked(settings.CaptureBacked);
    SetWholeSceneScaleDebugTint(settings.DebugTint);
    SetWholeSceneScaleNoWrapFilterTaps(settings.NoWrapFilterTaps);
    SetWholeSceneScaleFinalUpscaleRender3DNative(settings.FinalUpscaleRender3DNative);
    SetWholeSceneScaleFinalUpscale3DFilter(settings.FinalUpscale3DFilter);
    SetWholeSceneScaleFinalUpscale3DCoverageAware(settings.FinalUpscale3DCoverageAware);
    SetWholeSceneScaleFinalUpscale3DRepresentativeSemantics(settings.FinalUpscale3DRepresentativeSemantics);
    SetWholeSceneScaleFinalUpscale3DSplitSemantics(settings.FinalUpscale3DSplitSemantics);
    LegacyFilteredCapture = settings.LegacyFilteredCapture;
    SetWholeSceneScaleFinalUpscale3DSharpenSplitCoverage(settings.FinalUpscale3DSharpenSplitCoverage);
    SetWholeSceneScaleOverlayLegacyUnderlay(settings.OverlayLegacyUnderlay);
    SetWholeSceneScaleHybridWindowEdgeAssist(settings.HybridWindowEdgeAssist);
    SetWholeSceneScaleHybridTarget2AlphaBlendAssist(settings.HybridTarget2AlphaBlendAssist);
    SetWholeSceneScaleHybridNativeEffectGuard(settings.HybridNativeEffectGuard);
    SetWholeSceneScaleHybridForeground2DBase(settings.HybridForeground2DBase);
    SetWholeSceneScaleHybridCleanLegacyCandidate(settings.HybridCleanLegacyCandidate);
    SetWholeSceneScaleHybridStrictAffineHighRes(settings.HybridStrictAffineHighRes);
    SetWholeSceneScaleHybridStrictAffineSourceEnhancement(
        settings.HybridStrictAffineSourceEnhancement);
    const auto alpha = RendererSettings::ResolveAffineAlphaReconstruction(settings.HybridAffineAlpha, settings.Algorithm);
    if (AffineAlpha != alpha || AffineSampleGrid != settings.HybridAffineSampling ||
        NNEDI3PremultipliedRGB != settings.HybridNNEDI3PremultipliedRGB)
    {
        InvalidateEnhancedOBJSources();
        for (int layer = 0; layer < 4; ++layer) EnhancedBGLayerSourceGeneration[layer] = 0;
        ResolvedOrdinaryOBJValid = false;
        OrdinaryOBJBandScaledProductsValid = false;
    }
    AffineAlpha = alpha;
    AffineSampleGrid = settings.HybridAffineSampling;
    NNEDI3PremultipliedRGB = settings.HybridNNEDI3PremultipliedRGB;
    SetWholeSceneScaleHybridStrictAffineOBJSubpixel2x(
        AffineSampleGrid == RendererSettings::AffineSampling::Supersample2x);
    SetWholeSceneScaleHybridStrictAffineConnectedSources(
        settings.HybridStrictAffineConnectedSources);
    WholeSceneScaleHybridStrictAffineOpaqueAssemblies = settings.HybridStrictAffineOpaqueAssemblies;
    SetWholeSceneScaleHybridStrictAffineTopTextBG(
        settings.HybridStrictAffineTopTextBG);
    SetWholeSceneScaleHybridStrictAffineMaskedOBJMLAA(
        settings.HybridStrictAffineMaskedOBJMLAA);

    // Native artwork may have changed while no enhanced consumer needed it.
    // Refresh the keys even if the guest never redraws after this switch.
    if (!trackedArtwork && TracksSpriteArtwork())
        UpdateSpriteArtworkGenerations();
}

void GLRenderer2D::SetWholeSceneScaleRequested(bool enable)
{
    WholeSceneScaleRequested = enable;
    if (!enable)
    {
        WholeSceneCurrentFramePartialComposites = 0;
        WholeScenePreviousFramePartialComposites = 0;
        WholeSceneCurrentUpdateDebugTrace = {};
        WholeScenePreviousUpdateDebugTrace = {};
        WholeSceneHybridFragmentationGuardFrames = 0;
        WholeSceneCurrentFragmentationGuardFrames = 0;
        WholeSceneCaptureBackedHandoffGuardFrames = 0;
        InvalidateCaptureBackedHandoffSnapshot();
        WholeSceneHybridFragmentationGuardTripped = false;
        WholeSceneCurrentFragmentationGuardTripped = false;
        ResetWholeSceneNativeProductTracking();
    }
}

void GLRenderer2D::SetWholeSceneScaleSourceBoundaryGuard(bool enable)
{
    WholeSceneScaleSourceBoundaryGuard = enable;
}

void GLRenderer2D::SetWholeSceneScaleMode(RendererSettings::WholeScene2DScaleMode mode)
{
    if (WholeSceneScaleMode != mode)
    {
        WholeSceneCurrentFramePartialComposites = 0;
        WholeScenePreviousFramePartialComposites = 0;
        WholeSceneCurrentUpdateDebugTrace = {};
        WholeScenePreviousUpdateDebugTrace = {};
        WholeSceneHybridFragmentationGuardFrames = 0;
        WholeSceneCurrentFragmentationGuardFrames = 0;
        WholeSceneCaptureBackedHandoffGuardFrames = 0;
        InvalidateCaptureBackedHandoffSnapshot();
        WholeSceneHybridFragmentationGuardTripped = false;
        WholeSceneCurrentFragmentationGuardTripped = false;
        ResetWholeSceneNativeProductTracking();
    }
    WholeSceneScaleMode = mode;
}

void GLRenderer2D::SetWholeSceneScaleAlgorithm(RendererSettings::GLScaleAlgorithm algorithm)
{
    WholeSceneScaleAlgorithm = algorithm;
}

void GLRenderer2D::SetWholeSceneScaleFragmentationFallback(RendererSettings::WholeScene2DFragmentationFallback fallback)
{
    if (WholeSceneScaleFragmentationFallback != fallback)
    {
        WholeSceneCurrentFramePartialComposites = 0;
        WholeScenePreviousFramePartialComposites = 0;
        WholeSceneCurrentUpdateDebugTrace = {};
        WholeScenePreviousUpdateDebugTrace = {};
        WholeSceneHybridFragmentationGuardFrames = 0;
        WholeSceneCurrentFragmentationGuardFrames = 0;
        WholeSceneCaptureBackedHandoffGuardFrames = 0;
        InvalidateCaptureBackedHandoffSnapshot();
        WholeSceneHybridFragmentationGuardTripped = false;
        WholeSceneCurrentFragmentationGuardTripped = false;
        ResetWholeSceneNativeProductTracking();
    }
    WholeSceneScaleFragmentationFallback = fallback;
}

void GLRenderer2D::SetWholeSceneScaleExactFinalFallback(bool enable)
{
    WholeSceneScaleExactFinalFallback = enable;
}

void GLRenderer2D::SetWholeSceneScaleForegroundOverlay(bool enable)
{
    WholeSceneScaleForegroundOverlay = enable;
}

void GLRenderer2D::SetWholeSceneScaleCaptureBacked(bool enable)
{
    if (WholeSceneScaleCaptureBacked != enable)
    {
        WholeSceneCaptureBackedHandoffGuardFrames = 0;
        InvalidateCaptureBackedHandoffSnapshot();
    }
    WholeSceneScaleCaptureBacked = enable;
}

void GLRenderer2D::SetWholeSceneScaleDebugTint(bool enable)
{
    WholeSceneScaleDebugTint = enable;
}

void GLRenderer2D::SetWholeSceneScaleNoWrapFilterTaps(bool enable)
{
    WholeSceneScaleNoWrapFilterTaps = enable;
}

void GLRenderer2D::SetWholeSceneScaleFinalUpscaleRender3DNative(bool enable)
{
    WholeSceneScaleFinalUpscaleRender3DNative = enable;
}

void GLRenderer2D::SetWholeSceneScaleFinalUpscale3DFilter(RendererSettings::FinalUpscale3DDownsampleFilter filter)
{
    WholeSceneScaleFinalUpscale3DFilter = filter;
}

void GLRenderer2D::SetWholeSceneScaleFinalUpscale3DCoverageAware(bool enable)
{
    WholeSceneScaleFinalUpscale3DCoverageAware = enable;
}

void GLRenderer2D::SetWholeSceneScaleFinalUpscale3DRepresentativeSemantics(bool enable)
{
    WholeSceneScaleFinalUpscale3DRepresentativeSemantics = enable;
}

void GLRenderer2D::SetWholeSceneScaleFinalUpscale3DSplitSemantics(bool enable)
{
    WholeSceneScaleFinalUpscale3DSplitSemantics = enable;
}

void GLRenderer2D::SetWholeSceneScaleFinalUpscale3DSharpenSplitCoverage(bool enable)
{
    WholeSceneScaleFinalUpscale3DSharpenSplitCoverage = enable;
}

void GLRenderer2D::SetWholeSceneScaleOverlayLegacyUnderlay(bool enable)
{
    WholeSceneScaleOverlayLegacyUnderlay = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridWindowEdgeAssist(bool enable)
{
    WholeSceneScaleHybridWindowEdgeAssist = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridTarget2AlphaBlendAssist(bool enable)
{
    WholeSceneScaleHybridTarget2AlphaBlendAssist = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridNativeEffectGuard(bool enable)
{
    WholeSceneScaleHybridNativeEffectGuard = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridForeground2DBase(bool enable)
{
    WholeSceneScaleHybridForeground2DBase = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridCleanLegacyCandidate(bool enable)
{
    if (WholeSceneScaleHybridCleanLegacyCandidate != enable)
    {
        WholeSceneCurrentFramePartialComposites = 0;
        WholeScenePreviousFramePartialComposites = 0;
        WholeSceneCurrentUpdateDebugTrace = {};
        WholeScenePreviousUpdateDebugTrace = {};
        WholeSceneHybridFragmentationGuardFrames = 0;
        WholeSceneCurrentFragmentationGuardFrames = 0;
        WholeSceneCaptureBackedHandoffGuardFrames = 0;
        InvalidateCaptureBackedHandoffSnapshot();
        WholeSceneHybridFragmentationGuardTripped = false;
        WholeSceneCurrentFragmentationGuardTripped = false;
        ResetWholeSceneNativeProductTracking();
    }
    WholeSceneScaleHybridCleanLegacyCandidate = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridStrictAffineHighRes(bool enable)
{
    if (WholeSceneScaleHybridStrictAffineHighRes != enable)
        ResetStrictAffineGeometryDemand();
    WholeSceneScaleHybridStrictAffineHighRes = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridStrictAffineSourceEnhancement(bool enable)
{
    WholeSceneScaleHybridStrictAffineSourceEnhancement = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridStrictAffineOBJSubpixel2x(bool enable)
{

    WholeSceneScaleHybridStrictAffineOBJSubpixel2x = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridStrictAffineConnectedSources(bool enable)
{
    if (WholeSceneScaleHybridStrictAffineConnectedSources != enable)
    {
        InvalidateEnhancedOBJSources();
        std::fill(&ConnectedOBJSourceHashes[0], &ConnectedOBJSourceHashes[128], 0);
        std::fill(std::begin(ConnectedOBJSourcePartnerPlusOne), std::end(ConnectedOBJSourcePartnerPlusOne), 0);
        std::memset(EnhancedOBJSourceRegions, 0, sizeof(EnhancedOBJSourceRegions));
    }
    WholeSceneScaleHybridStrictAffineConnectedSources = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridStrictAffineTopTextBG(bool enable)
{
    WholeSceneScaleHybridStrictAffineTopTextBG = enable;
}

void GLRenderer2D::SetWholeSceneScaleHybridStrictAffineMaskedOBJMLAA(bool enable)
{
    WholeSceneScaleHybridStrictAffineMaskedOBJMLAA = enable;
}

void GLRenderer2D::BeginWholeScenePresentation()
{
    PreparedPresentation = {};
    OrdinaryOBJBandProducts = {};
    OrdinaryOBJOperandPlanHash = 0;
    OrdinaryOBJBandProductsValid = false;
    OrdinaryOBJBandScaledProductsValid = false;
    OrdinaryOBJBandPresentationConsumed = false;
    ResetWholeSceneRenderTrace();
}

void GLRenderer2D::ResetWholeSceneRenderTrace()
{
    WholeSceneDebugProducts = {};
    WholeSceneTrace = {};
    UpdateWholeSceneTraceFrameSplitState();
}

void GLRenderer2D::ResetWholeSceneNativeProductTracking()
{
    NativeProducts.Reset();
    NativeBGCaptureEnd = 0;
    WholeSceneOverlayEndpointsValid = false;
    WholeSceneOverlayEndpointSourceTex = 0;
    for (auto& epoch : DeferredStrictAffineHistoricalSourceEpochs)
        epoch = {};
    DeferredStrictAffineHistoricalSourceEpochCount = 0;
    DeferredStrictAffineHistoricalSourceEpochOverflow = false;
    UpdateWholeSceneTraceFrameSplitState();
}

void GLRenderer2D::UpdateWholeSceneTraceFrameSplitState()
{
    const auto& state = NativeProducts.State();
    WholeSceneTrace.NativeChunkAccumulationPasses = state.ChunkPasses;
    WholeSceneTrace.FullFrameFinalizerPasses = state.FinalizerPasses;
    WholeSceneTrace.NativeProductValidRows = state.ValidRows;
    WholeSceneTrace.NativeProductsFrameComplete = state.PixelsComplete();
    WholeSceneTrace.NativeProductRowIdentityValid = state.RowIdentityValid;
    WholeSceneTrace.NativeProductRowIdentityInvalidReason = state.RowIdentityFailure;
    WholeSceneTrace.NativeProductIdentityRows = state.IdentityRows;
    WholeSceneTrace.NativeProductFrameIdentity = state.FrameIdentity;
    WholeSceneTrace.NativeProductEpochValid = state.EpochValid;
    WholeSceneTrace.NativeProductEpochInvalidReason = state.EpochInvalidReason;
    WholeSceneTrace.NativeProductFrameEligibility = state.FrameEligibility;
    WholeSceneTrace.NativeProductLastEligibility = state.LastEligibility;
    WholeSceneTrace.NativeProductFramePath = state.FramePath;
    WholeSceneTrace.NativeProductLastPath = state.LastPath;
    WholeSceneTrace.NativeProductFinalizerPathSeen = state.FinalizerPathSeen;
}

bool GLRenderer2D::IsBenignMainVRAMDisplayNativeProductEligibilityTransition(
    WholeSceneScaleEligibility eligibility) const
{
    if (GPU2D.Num ||
        CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        !WholeSceneScaleCaptureBacked ||
        WholeSceneFullFrameFinalizerUnsafeFrame ||
        WholeSceneCurrentFramePartialComposites != 0 ||
        NativeProducts.State().FrameEligibility != WholeSceneScaleEligibility::MainEngineVRAMDisplay ||
        eligibility != WholeSceneScaleEligibility::Eligible)
    {
        return false;
    }

    const u32 dispmode = (DispCnt >> 16) & 0x3u;
    if (dispmode != 2)
        return false;

    const u32 displayBank = (DispCnt >> 18) & 0x3u;
    return Parent.CanUseMainVRAMDisplayHighResCaptureReplacement(displayBank);
}

void GLRenderer2D::RecordWholeSceneNativeProductEligibility(WholeSceneScaleEligibility eligibility)
{
    const bool benignTransition = NativeProducts.EligibilityChanged(eligibility) &&
        IsBenignMainVRAMDisplayNativeProductEligibilityTransition(eligibility);
    NativeProducts.RecordEligibility(eligibility, benignTransition);
    UpdateWholeSceneTraceFrameSplitState();
}

void GLRenderer2D::RecordWholeSceneNativeProductRenderPath(WholeSceneRenderPath path, int ystart, int yend)
{
    if (ystart >= yend)
        return;

    NativeProducts.RecordPath(path);
    UpdateWholeSceneTraceFrameSplitState();
}

bool GLRenderer2D::HasSupportedDeferredStrictAffineRecordedState() const
{
    // These differences accumulate with OR until the frame is reset. Once
    // rejected, later scanlines cannot make the deferred executor eligible.
    // Share this exact contract with historical-source preparation so we can
    // avoid expensive reconstruction without predicting future row state or
    // delaying work on frames whose historical sources may still be needed.
    const auto& trace = WholeSceneCurrentUpdateDebugTrace;
    // A window disabled before row zero belongs to the preceding frame.
    // Keep its dirty bits for invalidation, but allow the window-free rows
    // to use the same affine path as the next frame.
    const u32 allowedDispCnt = 0x1F00u |
        (trace.WindowsDisabledAtFrameStart ? kDisplayWindowMask : 0u);
    const u32 allowedDirtyReasons =
        kWholeSceneDirtyLayerEnable | kWholeSceneDirtyBlend |
        (trace.WindowsDisabledAtFrameStart ? kWholeSceneDirtyDispCntCompositor : 0u);
    constexpr u32 allowedMiscDiffs =
        kWholeSceneMiscBlendCnt | kWholeSceneMiscEVA |
        kWholeSceneMiscEVB | kWholeSceneMiscEVY;
    return (trace.StateDirtyDispCntDiff & ~allowedDispCnt) == 0 &&
        trace.StateDirtyBGCntDiff[0] == 0 &&
        trace.StateDirtyBGCntDiff[1] == 0 &&
        trace.StateDirtyBGCntDiff[2] == 0 &&
        trace.StateDirtyBGCntDiff[3] == 0 &&
        (trace.StateDirtyReasonMask & ~allowedDirtyReasons) == 0 &&
        (trace.StateDirtyMiscDiffMask & ~allowedMiscDiffs) == 0;
}

GLRenderer2D::DeferredScanlineStrictAffinePlan
GLRenderer2D::BuildDeferredScanlineStrictAffinePlan() const
{
    DeferredScanlineStrictAffinePlan plan = {};
    DeferredScanlineStrictAffineInputs assessmentInputs = {};
    assessmentInputs.FeatureEnabled =
        WholeSceneScaleHybridStrictAffineHighRes;
    assessmentInputs.ConservativeHybridMode =
        CompositionMode() ==
        RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    assessmentInputs.OutputScale = ScaleFactor;
    assessmentInputs.CandidateTargetAvailable =
        StrictAffineCandidateTex != 0 && StrictAffineCandidateFB != 0;
    assessmentInputs.NativeFrameComplete =
        NativeProducts.State().PixelsComplete();
    assessmentInputs.NativeRowIdentityValid =
        NativeProducts.State().IdentityComplete();

    bool screenSwap = GPU.ScreenSwap;
    const bool routeUniform =
        Parent.GetFinalPassScreenSwapForRange(0, 192, screenSwap);
    const u32 displayMode =
        (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    assessmentInputs.RouteAndPresentationUniform =
        routeUniform && displayMode == 1 &&
        HasSupportedDeferredStrictAffineRecordedState() &&
        !WholeSceneFullFrameFinalizerUnsafeFrame;

    bool hasAffineOBJ = false;
    bool hasOrdinaryOBJ = false;
    bool hasUnsupportedOrdinaryOBJPresentation = false;
    bool hasSemiTransparentOrdinaryOBJ = false;
    bool hasSemiTransparentAffineOBJ = false;
    bool hasBitmapOrdinaryOBJ = false;
    bool hasBitmapAffineOBJ = false;
    bool hasUnsupportedSemiTransparentOBJ = false;
    for (int sprite = 0; sprite < NumSprites; sprite++)
    {
        const auto& source = SpriteConfig.uOAM[sprite];
        const bool ordinary =
            source.Rotscale == static_cast<u32>(-1);
        hasAffineOBJ |= !ordinary && source.OBJMode != 2;
        if (ordinary && source.OBJMode != 2)
        {
            hasOrdinaryOBJ = true;
            hasUnsupportedOrdinaryOBJPresentation |=
                source.OBJMode != 0 || source.Type >= 2 || source.Mosaic;
        }
        if (source.OBJMode == 1)
        {
            hasSemiTransparentOrdinaryOBJ |= ordinary;
            hasSemiTransparentAffineOBJ |= !ordinary;
        }
        else if (source.OBJMode == 3)
        {
            if (source.Type == 2)
            {
                hasBitmapOrdinaryOBJ |= ordinary;
                hasBitmapAffineOBJ |= !ordinary;
            }
            else
            {
                hasUnsupportedSemiTransparentOBJ = true;
            }
        }
    }
    plan.HasAffineOBJ = hasAffineOBJ;
    plan.HasOrdinaryOBJ = hasOrdinaryOBJ;

    bool allRowsSupported = assessmentInputs.RouteAndPresentationUniform;
    bool transformedAffineBG = false;
    u64 previousRowSourceGeneration = 0;
    for (int y = 0; y < 192; y++)
    {
        assessmentInputs.RowValid[y] = NativeProducts.RowIdentified(y);
        assessmentInputs.RowSourceGeneration[y] =
            NativeProducts.RowSourceGeneration(y);
        assessmentInputs.LiveRowSourceGeneration[y] =
            BuildWholeSceneRowSourceGeneration(y);
        const u64 rowSourceGeneration =
            assessmentInputs.RowSourceGeneration[y];
        if (y == 0)
        {
            plan.FirstRowSourceGeneration = rowSourceGeneration;
            plan.SourceEpochCount = rowSourceGeneration != 0 ? 1u : 0u;
        }
        else if (rowSourceGeneration != previousRowSourceGeneration)
        {
            plan.SourceEpochCount++;
            if (plan.FirstSourceTransitionY < 0)
                plan.FirstSourceTransitionY = y;
        }
        previousRowSourceGeneration = rowSourceGeneration;

        const auto& row = ScanlineConfig.uScanline[y];
        StrictAffineHighResEligibilityInputs rowInputs = {};
        rowInputs.FeatureEnabled = true;
        rowInputs.ConservativeHybridMode = true;
        rowInputs.ScalePathAvailable = true;
        rowInputs.OutputScale = std::max(ScaleFactor, 2);
        rowInputs.YStart = 0;
        rowInputs.YEnd = 192;
        rowInputs.DisplayModeComposited = true;
        rowInputs.SnapshotCoherent = true;
        rowInputs.CandidateTargetAvailable = true;
        rowInputs.HighResolutionGeometryRequired = true;

        u32 participantCount = 0;
        bool paletteSource = false;
        for (int layer = 0; layer < 4; layer++)
        {
            if (row.BGPrio[layer] == 0xFFFFFFFFu)
                continue;
            const u32 layerBit = 1u << layer;
            const u32 type = LayerConfig.uBGConfig[layer].Type;
            rowInputs.VisibleLayerMask |= layerBit;
            plan.VisibleBGMask |= layerBit;
            participantCount++;
            if (type == 2)
            {
                rowInputs.TiledAffineBGMask |= layerBit;
                plan.AffineBGMask |= layerBit;
                rowInputs.RequiredChannels |= static_cast<u64>(
                    WholeSceneOutputChannel::AffineBGGeometry);
                paletteSource = true;
            }
            else if (type == 3)
            {
                rowInputs.ExtendedTiledAffineBGMask |= layerBit;
                plan.AffineBGMask |= layerBit;
                rowInputs.RequiredChannels |= static_cast<u64>(
                    WholeSceneOutputChannel::AffineBGGeometry);
                paletteSource = true;
            }
            else if (type <= 1)
            {
                rowInputs.TextTiledBGMask |= layerBit;
                plan.TextBGMask |= layerBit;
                rowInputs.RequiredChannels |= static_cast<u64>(
                    WholeSceneOutputChannel::TextBGGeometry);
                paletteSource = true;
            }
            else if (type == 6)
            {
                rowInputs.Direct3DLayerMask |= layerBit;
                rowInputs.RequiredChannels |= static_cast<u64>(
                    WholeSceneOutputChannel::Direct3D);
            }
            else
            {
                allRowsSupported = false;
            }

            if ((row.BGMosaicEnable[layer] && row.MosaicSize[0] > 0))
                rowInputs.RequiredChannels |= static_cast<u64>(
                    WholeSceneOutputChannel::Mosaic);

            if ((plan.AffineBGMask & layerBit) != 0 &&
                !IsStrictAffineBGIdentityEquivalentForRange(layer, y, y + 1))
            {
                transformedAffineBG = true;
            }
        }

        const bool objVisible =
            row.EnableOBJ && OBJEnable && NumSprites > 0;
        if (objVisible)
        {
            rowInputs.VisibleLayerMask |= 1u << 4;
            rowInputs.RequiredChannels |= static_cast<u64>(
                WholeSceneOutputChannel::OBJGeometry);
            if (hasAffineOBJ)
                rowInputs.RequiredChannels |= static_cast<u64>(
                    WholeSceneOutputChannel::AffineOBJGeometry);
            if (hasSemiTransparentOrdinaryOBJ ||
                hasSemiTransparentAffineOBJ ||
                hasBitmapOrdinaryOBJ || hasBitmapAffineOBJ ||
                hasUnsupportedSemiTransparentOBJ)
            {
                rowInputs.RequiredChannels |= static_cast<u64>(
                    WholeSceneOutputChannel::SemiTransparentOBJ);
            }
            participantCount++;
            paletteSource = true;
            plan.OBJVisible = true;
        }
        if (participantCount > 1)
            rowInputs.RequiredChannels |= static_cast<u64>(
                WholeSceneOutputChannel::Priority);
        if (paletteSource)
            rowInputs.RequiredChannels |= static_cast<u64>(
                WholeSceneOutputChannel::Palette);

        rowInputs.AlphaBlendTarget1Mask = row.BlendCnt & 0x3Fu;
        rowInputs.AlphaBlendTarget2Mask = (row.BlendCnt >> 8) & 0x3Fu;
        rowInputs.ColorEffectMode = (row.BlendCnt >> 6) & 0x3u;
        rowInputs.ColorEffectFactor =
            std::min<u32>(row.BlendCoef[2], 16u);
        if (rowInputs.ColorEffectMode == 1 &&
            rowInputs.AlphaBlendTarget1Mask != 0 &&
            rowInputs.AlphaBlendTarget2Mask != 0)
        {
            rowInputs.RequiredChannels |= static_cast<u64>(
                WholeSceneOutputChannel::AlphaBlend);
        }
        else if ((rowInputs.ColorEffectMode == 2 ||
                  rowInputs.ColorEffectMode == 3) &&
                 rowInputs.ColorEffectFactor > 0 &&
                 rowInputs.AlphaBlendTarget1Mask != 0)
        {
            rowInputs.RequiredChannels |= static_cast<u64>(
                WholeSceneOutputChannel::ColorEffect);
        }
        rowInputs.RequiredChannels |= static_cast<u64>(
            WholeSceneOutputChannel::DisplaySelection);
        rowInputs.RequiredChannels |= static_cast<u64>(
            WholeSceneOutputChannel::PhysicalRouting);

        // Unlike the ordinary path-12 presentation recipe, this bounded
        // deferred executor does not remove ordinary OBJ and reinsert a
        // reconstructed surface later. The complete OBJ layer participates
        // directly in the output-resolution row compositor, so the
        // excluded-ordinary-OBJ priority restriction does not apply.
        rowInputs.HasOrdinaryOBJ = false;
        rowInputs.HasSemiTransparentOrdinaryOBJ =
            objVisible && hasSemiTransparentOrdinaryOBJ;
        rowInputs.HasSemiTransparentAffineOBJ =
            objVisible && hasSemiTransparentAffineOBJ;
        rowInputs.HasBitmapOrdinaryOBJ =
            objVisible && hasBitmapOrdinaryOBJ;
        rowInputs.HasBitmapAffineOBJ = objVisible && hasBitmapAffineOBJ;
        rowInputs.HasUnsupportedSemiTransparentOBJ =
            objVisible && hasUnsupportedSemiTransparentOBJ;
        rowInputs.AlphaBlendOrdinaryOBJPrioritySafe = true;

        plan.RequiredChannels |= rowInputs.RequiredChannels;
        const u32 affineMask = rowInputs.TiledAffineBGMask |
            rowInputs.ExtendedTiledAffineBGMask;
        if (affineMask != 0)
        {
            const StrictAffineHighResBlockReason rowReason =
                ChooseStrictAffineHighResBlockReason(rowInputs);
            allRowsSupported &=
                rowReason == StrictAffineHighResBlockReason::None;
        }
        else
        {
            // A row may temporarily expose only a text/OBJ companion. The
            // row-state compositor models that subset, but it must not gain
            // windows, mosaic, Direct3D, bitmap material alpha or another
            // unsupported channel while the affine owner is absent.
            const u64 unsupported =
                static_cast<u64>(WholeSceneOutputChannel::Windows) |
                static_cast<u64>(WholeSceneOutputChannel::OBJWindow) |
                static_cast<u64>(WholeSceneOutputChannel::Mosaic) |
                static_cast<u64>(WholeSceneOutputChannel::Direct3D) |
                static_cast<u64>(WholeSceneOutputChannel::DisplayCapture) |
                static_cast<u64>(WholeSceneOutputChannel::CaptureFeedback) |
                static_cast<u64>(WholeSceneOutputChannel::VRAMDisplay);
            allRowsSupported &=
                (rowInputs.RequiredChannels & unsupported) == 0 &&
                !rowInputs.HasBitmapOrdinaryOBJ &&
                !rowInputs.HasBitmapAffineOBJ &&
                !rowInputs.HasUnsupportedSemiTransparentOBJ;
        }
    }

    if (DispCnt & ((1u << 13) | (1u << 14) | (1u << 15)))
        allRowsSupported = false;
    if (SpriteUseMosaic)
        allRowsSupported = false;
    if (!GPU2D.Num && GPU.CaptureEnable)
        allRowsSupported = false;

    const u16 masterBrightness = GPU2D.Num
        ? Parent.MasterBrightnessB
        : Parent.MasterBrightnessA;
    if (CapturePresentation::MasterActive(masterBrightness))
    {
        plan.RequiredChannels |= static_cast<u64>(
            WholeSceneOutputChannel::MasterBrightness);
    }

    assessmentInputs.AllRowsSupported = allRowsSupported;
    const StrictAffineSourceEnhancementDecision sourceEnhancement =
        CurrentStrictAffineSourceEnhancementDecision(true);
    const StrictAffineSourceEnhancementDecision ordinaryScaling =
        CurrentStrictAffineOrdinaryScalingDecision(true);
    const bool reconstructedSourcePresentation =
        ordinaryScaling ==
            StrictAffineSourceEnhancementDecision::Spline36Inline ||
        ordinaryScaling ==
            StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources ||
        ordinaryScaling ==
            StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources ||
        ordinaryScaling ==
            StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources ||
        ordinaryScaling ==
            StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources;
    plan.RequiresResolvedOrdinaryOBJ =
        plan.OBJVisible && hasOrdinaryOBJ && reconstructedSourcePresentation;
    assessmentInputs.OrdinaryOBJPresentationRequired =
        plan.RequiresResolvedOrdinaryOBJ;
    assessmentInputs.OrdinaryOBJPresentationSupported =
        !hasUnsupportedOrdinaryOBJPresentation;
    assessmentInputs.HighResolutionGeometryRequired =
        transformedAffineBG || hasAffineOBJ;
    assessmentInputs.LiveSourceGeneration =
        BuildWholeSceneRepresentationSourceGeneration();
    plan.LiveSourceGeneration = assessmentInputs.LiveSourceGeneration;
    assessmentInputs.HistoricalSourceEpochCount =
        DeferredStrictAffineHistoricalSourceEpochOverflow
            ? DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs + 1
            : DeferredStrictAffineHistoricalSourceEpochCount;
    for (u32 epochIndex = 0;
         epochIndex < DeferredStrictAffineHistoricalSourceEpochCount;
         epochIndex++)
    {
        const auto& epoch =
            DeferredStrictAffineHistoricalSourceEpochs[epochIndex];
        assessmentInputs.HistoricalSourceEpochAvailable[epochIndex] =
            epoch.Valid &&
            epoch.SpriteGeneration == SpriteSourceGeneration &&
            epoch.SourceEnhancement == sourceEnhancement &&
            epoch.YStart >= 0 && epoch.YEnd > epoch.YStart &&
            epoch.YEnd < 192;
        assessmentInputs.HistoricalSourceEpochYStart[epochIndex] =
            epoch.YStart;
        assessmentInputs.HistoricalSourceEpochYEnd[epochIndex] = epoch.YEnd;
        assessmentInputs.HistoricalSourceEpochGeneration[epochIndex] =
            epoch.SourceGeneration;
        if (!assessmentInputs.HistoricalSourceEpochAvailable[epochIndex])
            continue;
        // Unchanged layers are bound from the live textures during the draw.
        // Validate the generations of the operands that this band will sample.
        u64 bgGenerations[4];
        for (int layer = 0; layer < 4; ++layer)
            bgGenerations[layer] = epoch.NativeBGMask & (1u << layer)
                ? epoch.BGLayerGeneration[layer] : BGLayerSourceGeneration[layer];
        for (int y = epoch.YStart; y < epoch.YEnd; ++y)
            assessmentInputs.HistoricalRowSourceGeneration[y] =
                BuildWholeSceneRowSourceGeneration(y, bgGenerations, epoch.SpriteGeneration);
    }
    plan.Assessment =
        AssessDeferredScanlineStrictAffine(assessmentInputs);
    return plan;
}

void GLRenderer2D::RecordWholeSceneNativeProductChunk(
    int ystart,
    int yend,
    const WholeSceneOutputRepresentationProduct& product)
{
    if (NativeProducts.RecordChunk(ystart, yend, product, WholeScenePlan.SelectedPath,
                                  [this](int y) { return BuildWholeSceneRowSourceGeneration(y); }))
    {
        UpdateWholeSceneTraceFrameSplitState();
    }
}

void GLRenderer2D::RecordWholeScenePresentation(WholeSceneRenderPath path,
                                               int ystart,
                                               int yend,
                                               bool highRes3D,
                                               bool linear3D,
                                               bool resolve3D,
                                               GLuint nativeStage3DTex,
                                               bool hybridFragmentationFallback,
                                               bool currentFragmentationFallback)
{
    if (auto* shadow = LCDRouteShadow::Hybrid())
    {
        shadow->logical = true;
        for (int y = ystart; y < yend; ++y)
        {
            auto& row = shadow->rows[GPU2D.Num][y];
            using R = HybridDemandShadow::Route;
            switch (path)
            {
            case WholeSceneRenderPath::HighResCompositor: row.route = R::DirectComposition; break;
            case WholeSceneRenderPath::LegacyNativeUpscale:
            case WholeSceneRenderPath::FinalNativeUpscale: row.route = R::NativeUpscale; break;
            case WholeSceneRenderPath::PhysicalFinalPostprocessInput: row.route = R::PhysicalNative; break;
            case WholeSceneRenderPath::StrictAffineHighRes: row.route = R::StrictAffine; break;
            case WholeSceneRenderPath::CaptureBackedHandoff:
            case WholeSceneRenderPath::SourceACaptureReplacement:
            case WholeSceneRenderPath::CaptureEpochOverlay: row.route = R::CapturePresentation; break;
            default: row.route = R::Other; break;
            }
            row.baseEnabled = row.legacyWinsBase = false;
        }
    }
    PreparedPresentation.Path = path;
    PreparedPresentation.YStart = ystart;
    PreparedPresentation.YEnd = yend;
    WholeSceneTrace.OutputTex3D = static_cast<int>(Parent.OutputTex3D);
    PreparedPresentation.NativeStage3D = nativeStage3DTex;
    WholeSceneTrace.HighRes3D = highRes3D;
    WholeSceneTrace.Linear3D = linear3D;
    WholeSceneTrace.Resolve3D = resolve3D;
    WholeSceneTrace.HybridFragmentationFallback = hybridFragmentationFallback;
    WholeSceneTrace.CurrentFragmentationFallback = currentFragmentationFallback;
    WholeSceneTrace.VisibleOBJCapture = BuildVisibleOBJCaptureDebug();
    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    WholeSceneTrace.DirectFinalDisplayConsumer = dispmode == 1;
    WholeSceneTrace.DirectFinalBottomConsumer =
        WholeSceneTrace.DirectFinalDisplayConsumer &&
        Parent.IsEngineRoutedToFinalBottom(GPU2D.Num, ystart, yend);
    const u32 activeCapCnt = GPU.CaptureCnt;
    WholeSceneTrace.ActiveDisplayCaptureDstBank =
        GPU.CaptureEnable ? static_cast<int>((activeCapCnt >> 16) & 0x3u) : -1;
    WholeSceneTrace.ActiveDisplayCaptureDstOffset =
        GPU.CaptureEnable ? static_cast<int>((activeCapCnt >> 18) & 0x3u) : -1;
    WholeSceneTrace.ActiveDisplayCaptureSourceA2D =
        !GPU2D.Num &&
        GPU.CaptureEnable &&
        (((activeCapCnt >> 24) & 0x1u) == 0);
    WholeSceneTrace.ActiveFullDisplayCaptureSourceA =
        WholeSceneTrace.ActiveDisplayCaptureSourceA2D &&
        DisplayCaptureLayout::IsFullSourceAOnly(activeCapCnt);
    RecordWholeSceneNativeProductRenderPath(path, ystart, yend);
    UpdateWholeSceneTraceFrameSplitState();
}

void GLRenderer2D::RecordOutputPresentationMasterBrightness(WholeSceneCaptureEffectOwner owner,
                                                            u16 masterBrightness)
{
    if (!CapturePresentation::MasterActive(masterBrightness))
        return;

    WholeSceneTrace.OutputPresentationMasterBrightnessApplied = true;
    WholeSceneTrace.OutputPresentationEffectOwner = static_cast<u32>(owner);
    WholeSceneTrace.OutputPresentationEffectState =
        CapturePresentation::PackedMaster(masterBrightness);
    WholeSceneTrace.OutputPresentationTex = static_cast<int>(OutputTex);
}

HybridSourceDecisionInputs GLRenderer2D::GatherWholeSceneHybridSourceFacts() const
{
    HybridSourceDecisionInputs inputs = {};
    inputs.ConservativeHybridRequested =
        CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    inputs.OverlaySuppressedDirect3D =
        inputs.ConservativeHybridRequested &&
        ShouldUseWholeSceneHybridOverlayForSuppressedDirect3DAlphaBlend();
    inputs.ActiveDirect3D =
        !GPU2D.Num && (DispCnt & (1 << 3)) && (LayerEnable & (1 << 0));
    inputs.Foreground2DBaseEnabled = WholeSceneScaleHybridForeground2DBase;

    return inputs;
}

void GLRenderer2D::RecordWholeSceneCaptureSemantics(WholeSceneCaptureBackedPlanRole role,
                                                    WholeSceneCaptureRequestKind request,
                                                    WholeSceneCaptureProductKind product,
                                                    WholeSceneCaptureProofKind proof,
                                                    WholeSceneCaptureRenderAction action)
{
    WholeSceneTrace.CaptureRole = role;
    WholeSceneTrace.CaptureRequestKind = request;
    WholeSceneTrace.CaptureProductKind = product;
    WholeSceneTrace.CaptureProofKind = proof;
    WholeSceneTrace.CaptureRenderAction = action;
}

void GLRenderer2D::ResetWholeSceneUpdateTiming()
{
    WholeSceneDebugProducts = {};
    CaptureBackedHandoff.FrameSerial++;
    CaptureBackedHandoff.BackgroundUpdated = false;
    CaptureBackedHandoff.ReuseDecision = CaptureBackedHandoffReuseReason::None;
    CaptureBackedHandoff.CurrentKey = {};

    WholeScenePreviousUpdateDebugTrace = WholeSceneCurrentUpdateDebugTrace;
    WholeScenePreviousFramePartialComposites = WholeSceneUpdateTiming.PartialComposite.Count;
    if (ShouldArmWholeSceneCurrentFragmentationGuard(WholeScenePreviousFramePartialComposites))
    {
        WholeSceneCurrentFragmentationGuardFrames =
            std::max(WholeSceneCurrentFragmentationGuardFrames,
                     kWholeSceneCurrentFragmentationGuardHoldFrames);
    }
    else if (WholeSceneCurrentFragmentationGuardFrames > 0)
    {
        WholeSceneCurrentFragmentationGuardFrames--;
    }

    if (ShouldArmWholeSceneFinalNativeFragmentationGuard(WholeScenePreviousFramePartialComposites))
    {
        WholeSceneHybridFragmentationGuardFrames =
            std::max(WholeSceneHybridFragmentationGuardFrames,
                     kWholeSceneHybridFragmentationGuardHoldFrames);
    }
    else if (WholeSceneHybridFragmentationGuardFrames > 0)
    {
        WholeSceneHybridFragmentationGuardFrames--;
    }

    if (WholeSceneCaptureBackedHandoffGuardFrames > 0)
    {
        WholeSceneCaptureBackedHandoffGuardFrames--;
        if (WholeSceneCaptureBackedHandoffGuardFrames == 0)
            InvalidateCaptureBackedHandoffSnapshot();
    }

    WholeSceneCurrentFramePartialComposites = 0;
    WholeSceneHybridFragmentationGuardTripped = false;
    WholeSceneCurrentFragmentationGuardTripped = false;
    WholeSceneFullFrameFinalizerUnsafeFrame = false;
    ResetWholeSceneNativeProductTracking();
    WholeSceneUpdateTiming = {};
    WholeSceneCurrentUpdateDebugTrace = {};
}

void GLRenderer2D::AddWholeSceneUpdateTiming(WholeSceneUpdatePhaseTiming& phase, u64 elapsedUS)
{
    phase.TotalUS += elapsedUS;
    if (elapsedUS > phase.MaxUS)
        phase.MaxUS = elapsedUS;
    phase.Count++;
}

bool GLRenderer2D::IsWholeSceneHybridFragmentationGuardActive() const
{
    if (WholeSceneScaleFragmentationFallback == RendererSettings::WholeScene2DFragmentationFallback::Off)
        return false;
    if (WholeSceneScaleFragmentationFallback == RendererSettings::WholeScene2DFragmentationFallback::AutoCurrentForBitmap)
        return false;

    if (CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        WholeSceneHybridFragmentationGuardFrames == 0)
        return false;

    return true;
}

bool GLRenderer2D::IsWholeSceneCurrentFragmentationGuardActive() const
{
    if (WholeSceneCurrentFragmentationGuardFrames == 0)
        return false;

    if (WholeSceneScaleFragmentationFallback == RendererSettings::WholeScene2DFragmentationFallback::AutoCurrentForBitmap)
        return IsWholeSceneStreamingBitmapFragmentationCandidate();

    return WholeSceneScaleFragmentationFallback == RendererSettings::WholeScene2DFragmentationFallback::CurrentForSevere;
}

bool GLRenderer2D::IsWholeSceneHybridPresentationGuardActive(int ystart, int yend) const
{
    if (CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        !CanUseWholeSceneScalePath())
    {
        return false;
    }

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    if (!GPU2D.Num &&
        dispmode == 2 &&
        CanScaleMainEngineVRAMDisplayCaptureSourceA(dispmode))
    {
        return false;
    }

    if (GPU2D.Num &&
        dispmode == 1 &&
        Parent.HasMainVRAMDisplayCaptureFinalRoute() &&
        CanUseWholeSceneCaptureOnlyHighResPath(ystart, yend))
    {
        bool screenSwap = false;
        if (Parent.GetFinalPassScreenSwapForRange(ystart, yend, screenSwap))
            return false;
    }

    if (dispmode == 1 &&
        Parent.HasRecentMainVRAMDisplayCaptureReplacementBypass())
    {
        bool screenSwap = false;
        const auto* mainRenderer = dynamic_cast<const GLRenderer2D*>(Parent.Rend2D_A.get());
        if (mainRenderer &&
            (((mainRenderer->DispCnt >> 16) & 0x3u) == 1) &&
            Parent.GetFinalPassScreenSwapForRange(ystart, yend, screenSwap))
        {
            return false;
        }
    }

    if (!Parent.IsFinalPresentationTransitionGuardActiveForRange(ystart, yend))
        return false;

    return !CanBypassWholeSceneHybridPresentationGuardForDirect2D(ystart, yend);
}

bool GLRenderer2D::CanBypassWholeSceneHybridPresentationGuardForDirect2D(int ystart, int yend) const
{
    bool screenSwap = false;
    if (!Parent.GetFinalPassScreenSwapForRange(ystart, yend, screenSwap))
        return false;
    // A uniform screen-swap-only transition is still direct A/B output. The
    // final pass owns physical routing, so the temporal excursion heuristic
    // must not override otherwise-current direct-output products here.
    (void)screenSwap;

    // Master brightness is applied by the final pass, so it does not change
    // which direct-2D renderer owns the physical screen.
    if (GPU.CaptureEnable ||
        Parent.HasMainVRAMDisplayCaptureFinalRoute())
    {
        return false;
    }

    const auto* mainRenderer = dynamic_cast<const GLRenderer2D*>(Parent.Rend2D_A.get());
    const auto* subRenderer = dynamic_cast<const GLRenderer2D*>(Parent.Rend2D_B.get());
    if (!mainRenderer || !subRenderer)
        return false;

    const u32 mainDispMode = (mainRenderer->DispCnt >> 16) & 0x3u;
    const u32 subDispMode = (subRenderer->DispCnt >> 16) & 0x1u;
    if (mainDispMode != 1 || subDispMode != 1)
        return false;

    return mainRenderer->CompositionMode() ==
               RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale &&
           subRenderer->CompositionMode() ==
               RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale &&
           mainRenderer->CanUseWholeSceneScalePath() &&
           subRenderer->CanUseWholeSceneScalePath();
}

bool GLRenderer2D::ShouldUseWholeSceneHybridOverlayForSuppressedDirect3DAlphaBlend() const
{
    if (CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        !CanUseWholeSceneScalePath() ||
        GPU2D.Num)
        return false;

    const u32 dispmode = (DispCnt >> 16) & 0x3u;
    if (dispmode != 1)
        return false;

    const u32 direct3DMask = 1u << 0;
    const u32 bg2DLayerMask = (1u << 1) | (1u << 2) | (1u << 3);
    const u32 objMask = 1u << 4;
    if (!(DispCnt & (1 << 3)) || !(LayerEnable & direct3DMask))
        return false;

    u32 visibleNativeLayers = LayerEnable & bg2DLayerMask;
    if ((LayerEnable & objMask) && OBJEnable && NumSprites > 0)
        visibleNativeLayers |= objMask;

    return ShouldUseSuppressedDirect3DPresentationOverlay(
        BlendCnt,
        EVA,
        EVB,
        visibleNativeLayers);
}

bool GLRenderer2D::IsWholeSceneCaptureBackedHandoffGuardActive() const
{
    return WholeSceneCaptureBackedHandoffGuardFrames > 0 &&
           WholeSceneScaleRequested &&
           CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale &&
           WholeSceneScaleCaptureBacked &&
           !GPU2D.Num;
}

bool GLRenderer2D::IsWholeSceneCaptureBackedHandoffCandidate() const
{
    if (!WholeSceneScaleRequested ||
        CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        !WholeSceneScaleCaptureBacked ||
        GPU2D.Num)
        return false;

    const u32 dispmode = (DispCnt >> 16) & 0x3u;
    if (dispmode != 1)
        return false;

    const bool objVisible = (LayerEnable & (1 << 4)) && OBJEnable && NumSprites > 0;
    if (!objVisible)
        return false;

    const u32 captureLayerMask = (1 << 2) | (1 << 3);
    const bool visibleDirect3DLayer = (DispCnt & (1 << 3)) && (LayerEnable & (1 << 0));
    const u32 visibleBGLayers = LayerEnable & 0x0Fu;
    const bool direct3DOnlyLiveBackground =
        visibleDirect3DLayer && visibleBGLayers == (1u << 0);
    const bool visibleFullDisplaySourceACaptureBG =
        (VisibleFullDisplayCaptureFromSourceABGLayerMask() & captureLayerMask) != 0;
    const bool fullScreenBitmapUpload =
        WholeSceneCurrentUpdateDebugTrace.BGUploadRows >= 192 &&
        (WholeSceneCurrentUpdateDebugTrace.LayerDirtyMask & captureLayerMask);
    const bool maintainingKnownCaptureRoute =
        CaptureBackedRoute[0].HasCapturedPhase ||
        CaptureBackedRoute[1].HasCapturedPhase;
    const int currentRouteSlot = Parent.IsEngineRoutedToFinalBottom(GPU2D.Num, 0, 192) ? 1 : 0;
    const bool hasProvenRouteProduct =
        CaptureBackedRoute[currentRouteSlot].Product.Valid &&
        CaptureBackedRoute[currentRouteSlot].Product.CapturedEventSerial;
    HandoffStableLiveCandidateInputs stableLiveInputs = {};
    stableLiveInputs.Direct3DOnlyLiveBackground = direct3DOnlyLiveBackground;
    stableLiveInputs.HasProvenRouteProduct = hasProvenRouteProduct;
    stableLiveInputs.RouteHasCapturedPhase =
        CaptureBackedRoute[currentRouteSlot].HasCapturedPhase;
    stableLiveInputs.CurrentCaptureEventMatchesRoute =
        CurrentCaptureEventMatchesHandoffRoute(currentRouteSlot);
    stableLiveInputs.CurrentCaptureEventFresh =
        CurrentCaptureEventIsFreshForHandoffRoute(currentRouteSlot);
    stableLiveInputs.HasNoBGUpload =
        WholeSceneCurrentUpdateDebugTrace.BGUploadRows == 0;
    stableLiveInputs.NativeProductEpochValid = NativeProducts.State().EpochValid;
    const bool stableKnownLiveRoute =
        ::melonDS::IsHandoffStableLiveCandidate(stableLiveInputs);

    return visibleFullDisplaySourceACaptureBG ||
           stableKnownLiveRoute ||
           (visibleDirect3DLayer && fullScreenBitmapUpload && maintainingKnownCaptureRoute);
}

bool GLRenderer2D::ShouldUseWholeSceneCaptureBackedHandoffForRange(int ystart, int yend) const
{
    if (!IsWholeSceneCaptureBackedHandoffGuardActive())
        return false;

    const CaptureBackedHandoffRouteKey key = BuildCaptureBackedHandoffRouteKey(ystart, yend);
    const int slot = CaptureBackedHandoffRouteSlot(key);
    if (slot < 0 || slot >= kCaptureBackedHandoffRouteSlots)
        return false;

    HandoffPresentationEligibilityInputs inputs = {};
    inputs.Phase = key.Phase;
    inputs.RouteHasCapturedPhase = CaptureBackedRoute[slot].HasCapturedPhase;
    inputs.CurrentCaptureEventMatchesRoute =
        CurrentCaptureEventMatchesHandoffRoute(slot);
    inputs.CurrentCaptureEventFresh =
        CurrentCaptureEventIsFreshForHandoffRoute(slot);
    inputs.HasOnlyFullDisplaySourceACapture =
        HasOnlyFullDisplayCaptureFromSourceABGLayers();
    return ::melonDS::ShouldUseHandoffPresentation(inputs);
}

void GLRenderer2D::UpdateWholeSceneCaptureBackedHandoffGuard()
{
    if (!IsWholeSceneCaptureBackedHandoffCandidate())
        return;

    WholeSceneCaptureBackedHandoffGuardFrames =
        std::max<u32>(WholeSceneCaptureBackedHandoffGuardFrames, 12);
}

GLRenderer2D::CaptureBackedHandoffPhase GLRenderer2D::CurrentCaptureBackedHandoffPhase() const
{
    const bool direct3DLayerVisible =
        !GPU2D.Num && (DispCnt & (1 << 3)) && (LayerEnable & (1 << 0));
    const bool capturedBitmapVisible =
        (VisibleBitmapBGLayerMask() & ((1 << 2) | (1 << 3))) != 0;

    if (direct3DLayerVisible && !capturedBitmapVisible)
        return CaptureBackedHandoffPhase::Live3D;
    if (capturedBitmapVisible)
        return CaptureBackedHandoffPhase::CapturedBitmap;
    return CaptureBackedHandoffPhase::Other;
}

GLRenderer2D::CaptureBackedHandoffRouteKey GLRenderer2D::BuildCaptureBackedHandoffRouteKey(int ystart, int yend) const
{
    CaptureBackedHandoffRouteKey key = {};
    key.Engine = GPU2D.Num;
    bool finalPassScreenSwap = GPU.ScreenSwap;
    Parent.GetFinalPassScreenSwapForRange(ystart, yend, finalPassScreenSwap);
    key.ScreenSwap = finalPassScreenSwap;
    key.EngineFinalBottom = Parent.IsEngineRoutedToFinalBottom(GPU2D.Num, ystart, yend);
    key.EngineFinalTop = !key.EngineFinalBottom;
    key.DisplayMode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    key.BGMode = DispCnt & 0x7u;
    key.LayerEnable = LayerEnable;
    key.VisibleBitmapMask = VisibleBitmapBGLayerMask();
    key.BGUploadRows = WholeSceneCurrentUpdateDebugTrace.BGUploadRows;
    key.FrameSerial = CaptureBackedHandoff.FrameSerial;
    key.YStart = ystart;
    key.YEnd = yend;
    key.Phase = CurrentCaptureBackedHandoffPhase();
    return key;
}

int GLRenderer2D::BeginCaptureBackedHandoffRoute(int ystart, int yend)
{
    CaptureBackedHandoff.CurrentKey = BuildCaptureBackedHandoffRouteKey(ystart, yend);
    const int handoffSlot = CaptureBackedHandoffRouteSlot(CaptureBackedHandoff.CurrentKey);
    CaptureBackedHandoff.CurrentSlot = static_cast<u8>(handoffSlot);
    CaptureBackedHandoff.BackgroundUpdated = false;
    CaptureBackedHandoff.ReuseDecision = CaptureBackedHandoffReuseReason::None;
    return handoffSlot;
}

int GLRenderer2D::CaptureBackedHandoffRouteSlot(const CaptureBackedHandoffRouteKey& key) const
{
    return key.EngineFinalBottom ? 1 : 0;
}

bool GLRenderer2D::CurrentCaptureEventMatchesHandoffRoute(int slot) const
{
    if (slot < 0 || slot >= kCaptureBackedHandoffRouteSlots)
        return false;

    const auto& event = Parent.LastHighResDisplayCaptureEvent;
    const auto& product = CaptureBackedRoute[slot].Product;
    return event.Valid &&
           event.Serial != 0 &&
           event.RejectReason == GLRenderer::HighResCaptureRejectReason::None &&
           event.MainEngineFinalBottom == (slot == 1) &&
           product.Valid &&
           product.CapturedEventSerial == event.Serial &&
           product.Identity.CaptureBank == event.DstBlock &&
           product.Identity.Source3DSerial == event.Source3DSerial &&
           product.Identity.Source3DSceneHash == event.Source3DSceneHash &&
           product.Identity.CapturePresentationHash ==
               event.SourcePresentationHash;
}

bool GLRenderer2D::CurrentCaptureEventIsFreshForHandoffRoute(int slot) const
{
    if (slot < 0 || slot >= kCaptureBackedHandoffRouteSlots)
        return false;

    const auto& product = CaptureBackedRoute[slot].Product;
    return product.Valid &&
           product.CapturedEventSerial != 0 &&
           CaptureBackedHandoff.FrameSerial -
                   product.CapturedEventFrameSerial <=
               1;
}

bool GLRenderer2D::IsStableCaptureBackedHandoffLiveUpdate(const CaptureBackedHandoffRouteKey& key) const
{
    return key.Phase == CaptureBackedHandoffPhase::Live3D &&
           key.BGUploadRows == 0 &&
           NativeProducts.State().EpochValid;
}

bool GLRenderer2D::CanReuseCaptureBackedHandoffSnapshot(const CaptureBackedHandoffRouteKey& key,
                                                        int slot,
                                                        CaptureBackedHandoffReuseReason& reason) const
{
    if (slot < 0 || slot >= kCaptureBackedHandoffRouteSlots)
    {
        reason = CaptureBackedHandoffReuseReason::RejectedRouteChanged;
        return false;
    }

    if (!CaptureBackedRoute[slot].Handoff3DValid)
    {
        reason = CaptureBackedHandoffReuseReason::RejectedNoSnapshot;
        return false;
    }

    const auto& latched = CaptureBackedRoute[slot].HandoffLatchedKey;

    if (key.Engine != latched.Engine)
    {
        reason = CaptureBackedHandoffReuseReason::RejectedEngineChanged;
        return false;
    }
    if (key.ScreenSwap != latched.ScreenSwap)
    {
        reason = CaptureBackedHandoffReuseReason::RejectedScreenSwapChanged;
        return false;
    }
    if (key.EngineFinalTop != latched.EngineFinalTop ||
        key.EngineFinalBottom != latched.EngineFinalBottom)
    {
        reason = CaptureBackedHandoffReuseReason::RejectedPhysicalScreenChanged;
        return false;
    }
    if (key.YStart != latched.YStart || key.YEnd != latched.YEnd)
    {
        reason = CaptureBackedHandoffReuseReason::RejectedYRangeChanged;
        return false;
    }
    if (key.DisplayMode != latched.DisplayMode)
    {
        reason = CaptureBackedHandoffReuseReason::RejectedRouteChanged;
        return false;
    }

    if (key.Phase == latched.Phase &&
        key.BGMode == latched.BGMode &&
        key.LayerEnable == latched.LayerEnable &&
        key.VisibleBitmapMask == latched.VisibleBitmapMask)
    {
        reason = CaptureBackedHandoffReuseReason::ExactKeyMatch;
        return true;
    }

    const bool liveToCapturePair =
        latched.Phase == CaptureBackedHandoffPhase::Live3D &&
        key.Phase == CaptureBackedHandoffPhase::CapturedBitmap &&
        (latched.LayerEnable & (1 << 0)) &&
        (latched.LayerEnable & (1 << 4)) &&
        (key.LayerEnable & (1 << 4)) &&
        (key.VisibleBitmapMask & ((1 << 2) | (1 << 3)));
    if (!liveToCapturePair)
    {
        reason = CaptureBackedHandoffReuseReason::RejectedPhaseNotEquivalent;
        return false;
    }

    const u32 frameAge = key.FrameSerial - latched.FrameSerial;
    if (frameAge > 12)
    {
        reason = CaptureBackedHandoffReuseReason::RejectedEpochChanged;
        return false;
    }

    reason = CaptureBackedHandoffReuseReason::AllowedLiveToCapturePair;
    return true;
}

void GLRenderer2D::ClearCaptureBackedRouteProductState(int slot)
{
    if (slot < 0 || slot >= kCaptureBackedHandoffRouteSlots)
        return;

    CaptureBackedRoute[slot].Product = {};
    CaptureBackedRoute[slot].EventProduct = {};
    CaptureBackedRoute[slot].PendingEvent = {};
}

void GLRenderer2D::ClearCaptureBackedRouteState(int slot)
{
    if (slot < 0 || slot >= kCaptureBackedHandoffRouteSlots)
        return;

    CaptureBackedRoute[slot].Handoff3DValid = false;
    CaptureBackedRoute[slot].HandoffLatchedKey = {};
    CaptureBackedRoute[slot].Presentation = {};
    ClearCaptureBackedRouteProductState(slot);
    CaptureBackedRoute[slot].HasCapturedPhase = false;
}

void GLRenderer2D::LatchCaptureBackedHandoffSnapshot(int slot, const CaptureBackedHandoffRouteKey& key)
{
    if (slot < 0 || slot >= kCaptureBackedHandoffRouteSlots)
        return;

    CaptureBackedRoute[slot].Handoff3DValid = true;
    CaptureBackedRoute[slot].HandoffLatchedKey = key;
}

void GLRenderer2D::MarkCaptureBackedRouteCapturedPhase(int slot)
{
    if (slot < 0 || slot >= kCaptureBackedHandoffRouteSlots)
        return;

    CaptureBackedRoute[slot].HasCapturedPhase = true;
}

void GLRenderer2D::InvalidateCaptureBackedHandoffSnapshot(int slot)
{
    if (slot >= 0 && slot < kCaptureBackedHandoffRouteSlots)
    {
        ClearCaptureBackedRouteState(slot);
        return;
    }

    for (int i = 0; i < kCaptureBackedHandoffRouteSlots; i++)
        ClearCaptureBackedRouteState(i);
}

void GLRenderer2D::UpdateCaptureBackedRoutePresentation(int slot,
                                                        CaptureBackedRoutePresentationMode mode,
                                                        u64 serial,
                                                        u32 captureBank,
                                                        u32 source3DSceneHash,
                                                        u32 sourcePresentationHash,
                                                        u32 currentOverlayPresentationHash)
{
    if (slot < 0 || slot >= kCaptureBackedHandoffRouteSlots)
        return;

    auto& state = CaptureBackedRoute[slot].Presentation;
    const bool sameSource =
        state.Valid &&
        state.CaptureBank == captureBank &&
        state.Source3DSceneHash == source3DSceneHash &&
        state.SourcePresentationHash == sourcePresentationHash;
    const u32 stableFrames = sameSource ? std::min<u32>(state.StableFrames + 1, 0xFFFFu) : 0;

    state.Valid = true;
    state.Mode = mode;
    state.Serial = serial;
    state.CaptureBank = captureBank;
    state.Source3DSceneHash = source3DSceneHash;
    state.SourcePresentationHash = sourcePresentationHash;
    state.CurrentOverlayPresentationHash = currentOverlayPresentationHash;
    state.StableFrames = stableFrames;
}

int GLRenderer2D::VisibleSingleDisplayCaptureBank() const
{
    const u32 visibleBGMask = LayerEnable & 0x0Fu;
    if (visibleBGMask == 0)
        return -1;

    int visibleBank = -1;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((visibleBGMask & (1u << layer)) == 0)
            continue;

        const auto& cfg = LayerConfig.uBGConfig[layer];
        if (cfg.Type != 8)
            return -1;

        const int captureBank = static_cast<int>(cfg.TileOffset & 0x3);
        if (visibleBank >= 0 && visibleBank != captureBank)
            return -1;

        visibleBank = captureBank;
    }

    return visibleBank;
}

int GLRenderer2D::VisibleSingleDisplayCaptureOBJBank() const
{
    if ((LayerEnable & (1 << 4)) == 0 || !OBJEnable || NumSprites <= 0)
        return -1;
    if ((LayerEnable & 0x0Fu) != 0)
        return -1;

    int visibleBank = -1;
    bool found = false;
    for (int i = 0; i < NumSprites; i++)
    {
        const auto& sprite = SpriteConfig.uOAM[i];
        int captureBank = -1;
        if (sprite.Type == 3)
            captureBank = static_cast<int>((sprite.TileStride >> 2) & 0x3);
        else if (sprite.Type == 4)
            captureBank = static_cast<int>(sprite.TileStride & 0x3);
        else
            continue;

        const auto& event = Parent.HighResDisplayCapture256Event[captureBank];
        if (!Parent.IsFullDisplayHighResCaptureEventRecord(event, static_cast<u32>(captureBank)) ||
            !(event.ProductMask & GLRenderer::HighResCaptureProductFullEquivalent) ||
            !Parent.HighResDisplayCaptureFullTex[captureBank])
        {
            return -1;
        }

        if (visibleBank >= 0 && visibleBank != captureBank)
            return -1;

        visibleBank = captureBank;
        found = true;
    }

    return found ? visibleBank : -1;
}

int GLRenderer2D::VisibleSingleHighResCaptureBank() const
{
    int visibleBank = VisibleSingleDisplayCaptureBank();
    if (visibleBank < 0)
        visibleBank = VisibleSingleDisplayCaptureOBJBank();
    if (visibleBank < 0)
        return -1;

    const auto& event = Parent.HighResDisplayCapture256Event[visibleBank];
    if (!Parent.IsFullDisplayHighResCaptureEventRecord(event, static_cast<u32>(visibleBank)))
        return -1;

    return visibleBank;
}

GLuint GLRenderer2D::VisibleHighResCaptureBackgroundTex() const
{
    const u32 visibleBGMask = LayerEnable & 0x0Fu;
    if (visibleBGMask == 0)
        return 0;

    GLuint backgroundTex = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((visibleBGMask & (1u << layer)) == 0)
            continue;

        const auto& cfg = LayerConfig.uBGConfig[layer];
        u64 serial = 0;
        u32 sourceKind = 0;
        u32 productMask = 0;
        u32 rejectReason = 0;
        const GLuint layerTex = Parent.GetHighResDisplayCaptureBackgroundTexForBG(cfg.Type,
                                                                                  cfg.TileOffset,
                                                                                  serial,
                                                                                  sourceKind,
                                                                                  productMask,
                                                                                  rejectReason);
        if (!layerTex)
            return 0;
        if (backgroundTex && backgroundTex != layerTex)
            return 0;

        backgroundTex = layerTex;
    }

    return backgroundTex;
}

GLuint GLRenderer2D::VisibleHighResCaptureFullTex() const
{
    const u32 visibleBGMask = LayerEnable & 0x0Fu;
    if (visibleBGMask == 0)
    {
        const int objBank = VisibleSingleDisplayCaptureOBJBank();
        if (objBank < 0)
            return 0;
        return Parent.HighResDisplayCaptureFullTex[objBank];
    }

    GLuint fullTex = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((visibleBGMask & (1u << layer)) == 0)
            continue;

        const auto& cfg = LayerConfig.uBGConfig[layer];
        u64 serial = 0;
        u32 sourceKind = 0;
        u32 productMask = 0;
        u32 rejectReason = 0;
        const GLuint layerTex = Parent.GetHighResDisplayCaptureFullTexForBG(cfg.Type,
                                                                            cfg.TileOffset,
                                                                            serial,
                                                                            sourceKind,
                                                                            productMask,
                                                                            rejectReason);
        if (!layerTex)
            return 0;
        if (fullTex && fullTex != layerTex)
            return 0;

        fullTex = layerTex;
    }

    return fullTex;
}

u32 GLRenderer2D::VisibleFullDisplayCaptureBGLayerMask(bool accept3DSourceA) const
{
    u32 mask = 0;

    for (int layer = 0; layer < 4; layer++)
    {
        if ((LayerEnable & (1 << layer)) == 0)
            continue;

        const auto& cfg = LayerConfig.uBGConfig[layer];
        const bool isFullDisplayCapture = accept3DSourceA
            ? Parent.IsCurrentFullDisplayCaptureFromSourceABG(cfg.Type, cfg.TileOffset)
            : Parent.IsCurrentSourceAOnlyFullDisplayCaptureBG(cfg.Type, cfg.TileOffset);
        if (isFullDisplayCapture)
            mask |= 1u << layer;
    }

    return mask;
}

u32 GLRenderer2D::VisibleSourceAOnlyFullDisplayCaptureBGLayerMask() const
{
    return VisibleFullDisplayCaptureBGLayerMask(false);
}

u32 GLRenderer2D::VisibleFullDisplayCaptureFromSourceABGLayerMask() const
{
    return VisibleFullDisplayCaptureBGLayerMask(true);
}

bool GLRenderer2D::HasOnlyFullDisplayCaptureFromSourceABGLayers() const
{
    const u32 visibleBGMask = LayerEnable & 0x0Fu;
    if (visibleBGMask == 0)
        return false;

    const u32 captureMask = VisibleFullDisplayCaptureFromSourceABGLayerMask();
    return captureMask != 0 && (visibleBGMask & ~captureMask) == 0;
}

bool GLRenderer2D::HasWholeSceneHighResCaptureBackedOBJReplacement(int ystart, int yend) const
{
    if (ystart < 0 || ystart >= yend || yend > 192 || (DispCnt & 0xE000u) != 0)
        return false;

    for (int y = ystart; y < yend; ++y)
    {
        const auto& row = ScanlineConfig.uScanline[y];
        if (row.WinMask || (row.OBJWindowEnabled & 1u))
            return false;

        using namespace CapturePresentation;
        const auto effect = ClassifyEffect(0xD0u, 32u, row.BlendCnt,
                                           row.BlendCoef[0], row.BlendCoef[1], row.BlendCoef[2]);
        if (Select(false, effect, Effect::None, false, false) == Product::Native)
            return false;
    }

    const VisibleOBJCaptureDebug debug = BuildVisibleOBJCaptureDebug();
    const bool fullFrameRange = ystart == 0 && yend == 192;
    const bool trackedVRAMDisplayRoute =
        fullFrameRange &&
        Parent.IsMainVRAMDisplayFinalRouteForRange(ystart, yend);
    const bool fullWidthSourceAProduct =
        debug.FullWidthTopStrip &&
        debug.CurrentFullSourceA &&
        debug.EventRejectReason == 0 &&
        debug.ProductAvailable &&
        trackedVRAMDisplayRoute;

    const bool exactOBJReplacement =
        debug.NonCaptureSpriteCount == 0 &&
        (debug.FullScreen || fullWidthSourceAProduct);

    return debug.Found &&
           !debug.MixedBank &&
           debug.CurrentSourceAOnly &&
           exactOBJReplacement &&
           debug.ProductAvailable;
}

bool GLRenderer2D::CanUseWholeSceneCaptureOnlyHighResPath(int ystart, int yend) const
{
    if (CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        !WholeSceneScaleCaptureBacked)
        return false;

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    if (dispmode != 1)
        return false;

    if (GPU2D.Num && Parent.HasMainVRAMDisplayCaptureFinalRoute())
    {
        bool screenSwap = false;
        if (!Parent.GetFinalPassScreenSwapForRange(ystart, yend, screenSwap))
            return false;
    }

    const bool objVisible = (LayerEnable & (1 << 4)) && OBJEnable && NumSprites > 0;
    if (objVisible && !HasWholeSceneHighResCaptureBackedOBJReplacement(ystart, yend))
        return false;

    return VisibleHighResCaptureFullTex() != 0 ||
           CanUseSourceABackgroundCurrentOverlayPath();
}

bool GLRenderer2D::IsWholeSceneStreamingBitmapFragmentationCandidate() const
{
    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);

    if (!GPU2D.Num && dispmode == 2 && CanScaleMainEngineVRAMDisplayCaptureSourceA(dispmode))
        return true;

    if (dispmode != 1)
        return false;

    const bool visibleDirect3DLayer = !GPU2D.Num &&
                                      (DispCnt & (1 << 3)) &&
                                      (LayerEnable & (1 << 0));
    if (visibleDirect3DLayer)
        return false;

    if ((LayerEnable & 0xFu) == 0 && (LayerEnable & (1 << 4)) && OBJEnable && NumSprites > 0)
    {
        int minX = 256;
        int minY = 192;
        int maxX = 0;
        int maxY = 0;
        int area = 0;

        for (int i = 0; i < NumSprites; i++)
        {
            const auto& sprite = SpriteConfig.uOAM[i];
            const int x0 = std::max(0, sprite.Position[0]);
            const int y0 = std::max(0, sprite.Position[1]);
            const int x1 = std::min(256, sprite.Position[0] + sprite.BoundSize[0]);
            const int y1 = std::min(192, sprite.Position[1] + sprite.BoundSize[1]);
            if (x1 <= x0 || y1 <= y0)
                continue;

            minX = std::min(minX, x0);
            minY = std::min(minY, y0);
            maxX = std::max(maxX, x1);
            maxY = std::max(maxY, y1);
            area += (x1 - x0) * (y1 - y0);
        }

        const int boundsWidth = maxX - minX;
        const int boundsHeight = maxY - minY;
        constexpr int screenArea = 256 * 192;

        if ((boundsWidth >= 240 && boundsHeight >= 176) ||
            (area >= (screenArea * 3) / 4))
            return true;
    }

    for (int layer = 0; layer < 4; layer++)
    {
        if ((LayerEnable & (1 << layer)) && IsFullScreenBitmapBGLayer(layer))
            return true;
    }

    return false;
}

bool GLRenderer2D::IsBitmapLikeBGLayer(int layer) const
{
    const auto& cfg = LayerConfig.uBGConfig[layer];
    return (cfg.Type == 4) || (cfg.Type == 5) ||
           (cfg.Type == 7) || (cfg.Type == 8);
}

bool GLRenderer2D::IsFullScreenBitmapBGLayer(int layer) const
{
    const auto& cfg = LayerConfig.uBGConfig[layer];
    return IsBitmapLikeBGLayer(layer) && cfg.Size[0] >= 256 && cfg.Size[1] >= 192;
}

bool GLRenderer2D::DirectColorBitmapLayerCoversRange(int layer, int ystart, int yend, const u8* bgvram, u32 bgvrammask) const
{
    if (layer < 2 || ystart >= yend || bgvram == nullptr)
        return false;

    const auto& cfg = LayerConfig.uBGConfig[layer];
    if (cfg.Type != 5 || !IsFullScreenBitmapBGLayer(layer))
        return false;

    if (BGCnt[layer] & (1 << 6))
        return false;

    u32 xmask, ymask, yshift;
    switch ((BGCnt[layer] >> 14) & 0x3)
    {
    case 0: xmask = 0x07FFF; ymask = 0x07FFF; yshift = 7; break;
    case 1: xmask = 0x0FFFF; ymask = 0x0FFFF; yshift = 8; break;
    case 2: xmask = 0x1FFFF; ymask = 0x0FFFF; yshift = 9; break;
    default: xmask = 0x1FFFF; ymask = 0x1FFFF; yshift = 9; break;
    }

    const u32 ofxmask = (BGCnt[layer] & (1 << 13)) ? 0 : ~xmask;
    const u32 ofymask = (BGCnt[layer] & (1 << 13)) ? 0 : ~ymask;
    const int rotIndex = layer - 2;

    ystart = std::max(ystart, 0);
    yend = std::min(yend, 192);

    for (int y = ystart; y < yend; y++)
    {
        const auto& scanline = ScanlineConfig.uScanline[y];
        s32 rotX = scanline.BGOffset[layer][0];
        s32 rotY = scanline.BGOffset[layer][1];
        const s16 rotA = static_cast<s16>(scanline.BGRotscale[rotIndex][0]);
        const s16 rotC = static_cast<s16>(scanline.BGRotscale[rotIndex][2]);

        for (int x = 0; x < 256; x++)
        {
            if ((rotX & ofxmask) || (rotY & ofymask))
                return false;

            const u32 srcX = (rotX & xmask) >> 8;
            const u32 srcY = (rotY & ymask) >> 8;
            const u32 offset = cfg.MapOffset + (((srcY << yshift) + srcX) << 1);
            const u32 addr = offset & bgvrammask;
            const u16 color = bgvram[addr] | (bgvram[(addr + 1) & bgvrammask] << 8);
            if (!(color & 0x8000))
                return false;

            rotX += rotA;
            rotY += rotC;
        }
    }

    return true;
}

u8 GLRenderer2D::CoveredByOpaqueBitmapBGLayerMask(int ystart, int yend, const u8* bgvram, u32 bgvrammask) const
{
    if (ystart >= yend)
        return 0;

    if ((DispCnt & 0xE000) || ((BlendCnt >> 6) & 0x3))
        return 0;

    bool testedCover[4] = {};
    bool opaqueCover[4] = {};
    u8 covered = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        if (!(LayerEnable & (1 << layer)) || !IsBitmapLikeBGLayer(layer))
            continue;

        const int prio = BGCnt[layer] & 0x3;
        for (int upper = 0; upper < 4; upper++)
        {
            if (upper == layer || !(LayerEnable & (1 << upper)) ||
                (BGCnt[upper] & 0x3) >= prio)
                continue;
            // Prove opacity only when a lower-priority bitmap could be hidden.
            // A lone streaming bitmap otherwise rescans an ever-growing range
            // of retained rows without having any layer to suppress.
            if (!testedCover[upper])
            {
                testedCover[upper] = true;
                opaqueCover[upper] = DirectColorBitmapLayerCoversRange(
                    upper, ystart, yend, bgvram, bgvrammask);
            }
            if (opaqueCover[upper])
            {
                covered |= (1 << layer);
                break;
            }
        }
    }

    return covered;
}

u32 GLRenderer2D::VisibleBitmapBGLayerMask() const
{
    u32 mask = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((LayerEnable & (1 << layer)) && IsBitmapLikeBGLayer(layer))
            mask |= (1u << layer);
    }
    return mask;
}

void GLRenderer2D::RecordWholeSceneLayerDirty(int line, u8 layerPreDirty)
{
    if (!layerPreDirty)
        return;

    auto& trace = WholeSceneCurrentUpdateDebugTrace;
    trace.LayerDirtyEvents++;
    trace.LayerDirtyMask |= layerPreDirty;

    const u32 index = trace.LayerDirtyEvents - 1;
    if (index < kWholeSceneDebugRangeRecordLimit)
    {
        trace.LayerDirtyLine[index] = line;
        trace.LayerDirtyEventMask[index] = layerPreDirty;
    }
    else
        trace.LayerDirtyOverflow++;
}

void GLRenderer2D::RecordWholeSceneBGUploadCall()
{
    WholeSceneCurrentUpdateDebugTrace.BGUploadCalls++;
}

void GLRenderer2D::RecordWholeSceneBGUploadRange(int line, int startRow, int endRow)
{
    auto& trace = WholeSceneCurrentUpdateDebugTrace;
    trace.BGUploadRangeCount++;
    trace.BGUploadRows += std::max(0, endRow - startRow);
    if (trace.BGUploadFirstRow < 0 || startRow < trace.BGUploadFirstRow)
        trace.BGUploadFirstRow = startRow;
    if (endRow > trace.BGUploadLastRow)
        trace.BGUploadLastRow = endRow;

    const u32 index = trace.BGUploadRangeCount - 1;
    if (index < kWholeSceneDebugRangeRecordLimit)
    {
        trace.BGUploadLine[index] = line;
        trace.BGUploadStartRow[index] = startRow;
        trace.BGUploadEndRow[index] = endRow;
    }
    else
        trace.BGUploadRangeOverflow++;
}

void GLRenderer2D::RecordWholeSceneLayerPrerender(int line, u8 layerPreDirty)
{
    if (!layerPreDirty)
        return;

    auto& trace = WholeSceneCurrentUpdateDebugTrace;
    trace.LayerPrerenderCalls++;
    trace.LayerPrerenderMask |= layerPreDirty;
    trace.LayerPrerenderBitmapMask |= layerPreDirty & VisibleBitmapBGLayerMask();

    const u32 index = trace.LayerPrerenderCalls - 1;
    if (index < kWholeSceneDebugRangeRecordLimit)
    {
        trace.LayerPrerenderLine[index] = line;
        trace.LayerPrerenderEventMask[index] = layerPreDirty;
    }
    else
        trace.LayerPrerenderOverflow++;
}

bool GLRenderer2D::DirtyBitmapSourceRowsForLayer(int layer,
                                                 const NonStupidBitField<1024>& bgDirty,
                                                 int& firstRow,
                                                 int& lastRow) const
{
    firstRow = -1;
    lastRow = -1;

    if (layer < 0 || layer >= 4)
        return false;

    const auto& cfg = LayerConfig.uBGConfig[layer];
    if ((cfg.Type != 4 && cfg.Type != 5) ||
        cfg.Size[0] <= 0 || cfg.Size[1] <= 0)
        return false;

    const u32 bytesPerPixel = (cfg.Type == 5) ? 2 : 1;
    const u32 bytesPerRow = cfg.Size[0] * bytesPerPixel;
    if (bytesPerRow == 0)
        return false;

    const u32 vramBytes = GPU2D.Num ? (128 * 1024) : (512 * 1024);
    const u32 bitmapStart = cfg.MapOffset & (vramBytes - 1);
    const u32 bitmapBytes = cfg.Size[1] * bytesPerRow;
    if (bitmapBytes == 0)
        return false;

    // Keep the first detector narrow. Wrapping bitmap sources can be handled
    // later, but the first FMV test should not report misleading row spans.
    if (bitmapStart + bitmapBytes > vramBytes)
    {
        const u32 startBit = bitmapStart / VRAMDirtyGranularity;
        const u32 bitsCount = (vramBytes - bitmapStart + VRAMDirtyGranularity - 1) / VRAMDirtyGranularity;
        bool dirty = false;
        for (u32 bit = startBit; bit < startBit + bitsCount; bit++)
        {
            if (bgDirty[bit])
            {
                dirty = true;
                break;
            }
        }
        if (!dirty)
            return false;

        firstRow = 0;
        lastRow = cfg.Size[1];
        return true;
    }

    const u32 bitmapEnd = bitmapStart + bitmapBytes;
    const u32 dirtyBitLimit = GPU2D.Num ? 256 : 1024;
    for (u32 bit = 0; bit < dirtyBitLimit; bit++)
    {
        if (!bgDirty[bit])
            continue;

        const u32 dirtyStart = bit * VRAMDirtyGranularity;
        const u32 dirtyEnd = dirtyStart + VRAMDirtyGranularity;
        const u32 overlapStart = std::max(dirtyStart, bitmapStart);
        const u32 overlapEnd = std::min(dirtyEnd, bitmapEnd);
        if (overlapStart >= overlapEnd)
            continue;

        const int rowStart = std::clamp<int>((overlapStart - bitmapStart) / bytesPerRow,
                                             0, cfg.Size[1]);
        const int rowEnd = std::clamp<int>(((overlapEnd - bitmapStart) + bytesPerRow - 1) / bytesPerRow,
                                           0, cfg.Size[1]);
        if (rowStart >= rowEnd)
            continue;

        if (firstRow < 0 || rowStart < firstRow)
            firstRow = rowStart;
        if (rowEnd > lastRow)
            lastRow = rowEnd;
    }

    return firstRow >= 0 && lastRow > firstRow;
}

bool GLRenderer2D::VisibleBitmapDirtyRowsCoveredByOpaqueUpperLayer(int layer,
                                                                    int firstRow,
                                                                    int lastRow,
                                                                    const u8* bgvram,
                                                                    u32 bgvrammask) const
{
    if (layer < 0 || layer >= 4 || firstRow < 0 || lastRow <= firstRow)
        return false;
    if (!(LayerEnable & (1 << layer)) || !IsBitmapLikeBGLayer(layer))
        return false;

    firstRow = std::clamp(firstRow, 0, 192);
    lastRow = std::clamp(lastRow, firstRow, 192);
    if (lastRow <= firstRow)
        return false;

    const int prio = BGCnt[layer] & 0x3;
    for (int upper = 0; upper < 4; upper++)
    {
        if (upper == layer || !(LayerEnable & (1 << upper)))
            continue;
        if ((BGCnt[upper] & 0x3) >= prio)
            continue;
        if (DirectColorBitmapLayerCoversRange(upper, firstRow, lastRow, bgvram, bgvrammask))
            return true;
    }

    return false;
}

void GLRenderer2D::MarkLayerPrerenderDeferred(int layer, int firstRow, int lastRow)
{
    if (layer < 0 || layer >= 4)
        return;

    const u32 layerMask = 1u << layer;
    DeferredLayerPrerenderDirty |= layerMask;

    // No row range means an unknown/full pending prerender, used by the older
    // hidden-layer deferral path. Row ranges are for covered bitmap dirty rows.
    if (firstRow < 0 || lastRow <= firstRow)
    {
        DeferredLayerPrerenderFirstRow[layer] = -1;
        DeferredLayerPrerenderLastRow[layer] = -1;
        return;
    }

    if (DeferredLayerPrerenderFirstRow[layer] < 0 ||
        firstRow < DeferredLayerPrerenderFirstRow[layer])
        DeferredLayerPrerenderFirstRow[layer] = firstRow;
    if (lastRow > DeferredLayerPrerenderLastRow[layer])
        DeferredLayerPrerenderLastRow[layer] = lastRow;
}

void GLRenderer2D::ClearLayerPrerenderDeferred(u8 layerMask)
{
    DeferredLayerPrerenderDirty &= ~layerMask;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((layerMask & (1 << layer)) == 0)
            continue;

        DeferredLayerPrerenderFirstRow[layer] = -1;
        DeferredLayerPrerenderLastRow[layer] = -1;
    }
}

void GLRenderer2D::SyncPendingDisplayCapturesForFlatVRAMBGs()
{
    // Display captures stay GPU-side until something reads the VRAM they
    // landed in. Only direct-color bitmap BGs get capture-classified (layer
    // types 7/8) and sample the GPU-side capture texture; every other BG
    // shape is composited from the flat VRAM mirror, which still holds
    // pre-capture content until a sync runs. Read-sync capture blocks that
    // overlap such a layer so the flatten below picks up the real captured
    // data. A read sync keeps the GPU-side capture products valid, and
    // already-synced blocks return immediately.
    const u8 enabledLayers = (LayerEnable | GPU2D.LayerEnable) & 0xF;
    if (!enabledLayers)
        return;

    const int capturemask = GPU2D.Num ? 0x7 : 0x1F;
    int captureinfo[32];
    GPU2D.GetCaptureInfo_BG(captureinfo);

    u32 syncedLayerMask = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((enabledLayers & (1 << layer)) == 0)
            continue;

        const auto& cfg = LayerConfig.uBGConfig[layer];
        if (cfg.Type == 6 || cfg.Type == 7 || cfg.Type == 8)
            continue;

        const u32* rangeinfo = BGVRAMRange[layer];
        for (int r = 0; r < 4; r += 2)
        {
            if (rangeinfo[r] == 0xFFFFFFFF)
                continue;

            const u32 start = rangeinfo[r] >> 14;
            const u32 end = (rangeinfo[r] + rangeinfo[r + 1] + 0x3FFF) >> 14;
            for (u32 b = start; b < end; b++)
            {
                const int blk = captureinfo[b & capturemask];
                if (blk < 0 || !GPU.HasUnsyncedVRAMCaptureBlock(blk))
                    continue;

                GPU.SyncVRAMCaptureBlockForRead(blk);
                syncedLayerMask |= 1u << layer;
            }
        }
    }

    if (syncedLayerMask)
        WholeSceneCurrentUpdateDebugTrace.FlatVRAMCaptureSyncLayerMask |= syncedLayerMask;
}

bool GLRenderer2D::FlatVRAMLayerHasFullWholeSceneCaptureProvenance(int layer) const
{
    // The recorded Infinite Space case is specifically Engine B BG2 using an
    // ordinary direct-color bitmap after bank C's capture has been flattened.
    // Do not infer provenance for unrelated flat-VRAM layer shapes.
    if (GPU2D.Num == 0 || layer != 2)
        return false;

    const auto& cfg = LayerConfig.uBGConfig[layer];
    if (cfg.Type != 5)
        return false;

    // A completed capture may have been synchronized into flat VRAM before
    // this bitmap rebuild, so capture flags are no longer sufficient. Retain
    // the event only when BG2's current VRAM mapping still reads its bank.
    const auto* mainRenderer =
        dynamic_cast<const GLRenderer2D*>(Parent.Rend2D_A.get());
    const auto& lastEvent = Parent.LastHighResDisplayCaptureEvent;
    if (!mainRenderer ||
        !mainRenderer->WholeSceneScaleRequested ||
        !lastEvent.Valid ||
        lastEvent.DstBlock >= 4 ||
        lastEvent.DstOffset != 0 ||
        lastEvent.YStart != 0 ||
        lastEvent.YEnd != 192 ||
        lastEvent.SrcA != 0 ||
        lastEvent.RejectReason != GLRenderer::HighResCaptureRejectReason::None ||
        !(lastEvent.ProductMask & GLRenderer::HighResCaptureProductFullEquivalent) ||
        !lastEvent.SourceRenderedFullWholeScene)
        return false;

    const u32* rangeinfo = BGVRAMRange[layer];
    for (int r = 0; r < 4; r += 2)
    {
        if (rangeinfo[r] == 0xFFFFFFFF)
            continue;

        const u32 start = rangeinfo[r] >> 14;
        const u32 end = (rangeinfo[r] + rangeinfo[r + 1] + 0x3FFF) >> 14;
        for (u32 block = start; block < end; block++)
        {
            if (GPU.VRAMMap_BBG[block & 0x7] & (1u << lastEvent.DstBlock))
                return true;
        }
    }

    return false;
}

void GLRenderer2D::RecordWholeSceneVisibleBitmapDirtyRows(int layer, int line, int firstRow, int lastRow)
{
    if (layer < 0 || layer >= 4 || firstRow < 0 || lastRow <= firstRow)
        return;

    auto& trace = WholeSceneCurrentUpdateDebugTrace;
    const u32 layerMask = 1u << layer;

    trace.VisibleBitmapVRAMDirtyMask |= layerMask;
    trace.VisibleBitmapLayerFirstRow[layer] = firstRow;
    trace.VisibleBitmapLayerLastRow[layer] = lastRow;

    if (trace.VisibleBitmapDirtyFirstRow < 0 || firstRow < trace.VisibleBitmapDirtyFirstRow)
        trace.VisibleBitmapDirtyFirstRow = firstRow;
    if (lastRow > trace.VisibleBitmapDirtyLastRow)
        trace.VisibleBitmapDirtyLastRow = lastRow;

    if (firstRow < line)
        trace.VisibleBitmapDirtyBeforeLineMask |= layerMask;
    if (lastRow > line)
        trace.VisibleBitmapDirtyAfterLineMask |= layerMask;
    if (firstRow < line && lastRow > line)
        trace.VisibleBitmapDirtyCrossesLineMask |= layerMask;
}

void GLRenderer2D::UpdateCachedRegistersAndLayerConfig(u8 layerPreDirty)
{
    UnitEnabled = GPU2D.Enabled;
    DispCnt = GPU2D.DispCnt;
    LayerEnable = GPU2D.LayerEnable;
    OBJEnable = GPU2D.OBJEnable;
    ForcedBlank = GPU2D.ForcedBlank;
    for (int layer = 0; layer < 4; layer++)
        BGCnt[layer] = GPU2D.BGCnt[layer];
    BlendCnt = GPU2D.BlendCnt;
    EVA = GPU2D.EVA;
    EVB = GPU2D.EVB;
    EVY = GPU2D.EVY;

    if (layerPreDirty || LayerConfigDirty)
        UpdateLayerConfig();
    LayerConfigDirty = false;
}

bool GLRenderer2D::CanDeferTextBGWrites(int line, const u8* vram, u32 bytes) const
{
    if (line <= 0 || line >= 192 || GPU.VCount != line || !(LayerEnable & 15) ||
        GPU.CaptureEnable || Parent.NeedPartialRender || WideMelon::Enabled() ||
        ScaleFactor <= 1 || !WholeSceneScaleHybridStrictAffineHighRes ||
        !WholeSceneScaleHybridStrictAffineTopTextBG ||
        CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        WholeSceneScaleHybridStrictAffineMaskedOBJMLAA || WholeSceneScaleDebugTint ||
        WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
        return false;

    const int margin = TextBGFilterMargin(WholeSceneScaleAlgorithm, AffineAlpha, CachedArtworkSourceScale(ScaleFactor));
    const auto& uploaded = BGVRAMUploadCache.UploadedBytes();
    if (uploaded.size() != bytes) return false;
    for (int i = 0; i < 4; ++i)
    {
        if (!(LayerEnable & (1u << i))) continue;
        const auto& bg = LayerConfig.uBGConfig[i];
        const TiledBGSourceLayout layout {bg.Size[0], bg.Size[1], bg.Type, bg.PalOffset,
                                          bg.TileOffset, bg.MapOffset, bg.Clamp};
        const u32 y = GPU2D.BGYPos[i] + ((GPU2D.BGCnt[i] & 64) ? GPU2D.BGMosaicLine : line);
        if (!TextBGScanlineUnchanged(layout, y, uploaded.data(), vram, bytes, margin, &BGVRAMUploadCache))
            return false;
    }
    return true;
}

void GLRenderer2D::UploadBGVRAM(NonStupidBitField<1024>& bgDirty, int line)
{
    int dirtybits = GPU2D.Num ? 256 : 1024;
    if (!bgDirty.CheckRange(0, dirtybits))
        return;

    RecordWholeSceneBGUploadCall();

    // TODO: only do it for active layers?
    // this would require keeping track of the dirty state for areas not included in any layer

    u8 *vram;
    u32 vrammask;
    GPU2D.GetBGVRAM(vram, vrammask);

    glBindTexture(GL_TEXTURE_2D, VRAMTex_BG);

    // Keep at most the old number of GL transfers: merge consecutive dirty
    // bitfield words, but trim unchanged rows at the two ends. Sparse writes
    // inside a word must not turn one upload into dozens of small transfers.
    const int words = dirtybits / 64;
    for (int word = 0; word < words; )
    {
        if (!bgDirty.Data[word])
        {
            ++word;
            continue;
        }
        const u32 firstBlock = word * 64 + __builtin_ctzll(bgDirty.Data[word]);
        do { ++word; } while (word < words && bgDirty.Data[word]);
        const u32 lastBlock = (word - 1) * 64 + 64 - __builtin_clzll(bgDirty.Data[word - 1]);
        // Dirty bits cover 512 bytes; GL texture rows cover 1024 bytes.
        const u32 start = firstBlock / 2;
        const u32 end = (lastBlock + 1) / 2;
        RecordWholeSceneBGUploadRange(line, start, end);
        glTexSubImage2D(GL_TEXTURE_2D, 0,
                        0, start, 1024, end - start,
                        GL_RED_INTEGER, GL_UNSIGNED_BYTE,
                        &vram[start * 1024]);
        BGVRAMUploadCache.RecordUpload(vram, start * 1024, (end - start) * 1024);
    }

}

void GLRenderer2D::UploadBGPalette(u32 paletteDirty, NonStupidBitField<64>& bgExtPalDirty)
{
    if (!paletteDirty && !bgExtPalDirty.CheckRange(0, 64))
        return;

    memcpy(&TempPalBuffer[0], &GPU.Palette[GPU2D.Num ? 0x400 : 0], 256*2);
    for (int s = 0; s < 4; s++)
    {
        for (int p = 0; p < 16; p++)
        {
            u16 *pal = GPU2D.GetBGExtPal(s, p);
            memcpy(&TempPalBuffer[(1 + ((s*16)+p)) * 256], pal, 256*2);
        }
    }

    glBindTexture(GL_TEXTURE_2D, PalTex_BG);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1+(4*16), GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV,
                    TempPalBuffer);
    std::memcpy(UploadedBGPalette, TempPalBuffer, sizeof(UploadedBGPalette));
    UploadedBGPaletteValid = true;
}

void GLRenderer2D::PrerenderDirtyLayers(u8 layerPreDirty,
                                         u8 rowLimitedBitmapMask,
                                         const int rowLimitedFirstRow[4],
                                         const int rowLimitedLastRow[4],
                                         int line)
{
    if (!layerPreDirty)
        return;

    RecordWholeSceneLayerPrerender(line, layerPreDirty);

    glUseProgram(LayerPreShader);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glBindBufferBase(GL_UNIFORM_BUFFER, 20, LayerConfigUBO);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, VRAMTex_BG);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, PalTex_BG);

    for (int layer = 0; layer < 4; layer++)
    {
        if (!(layerPreDirty & (1 << layer)))
            continue;

        if ((rowLimitedBitmapMask & (1 << layer)) &&
            rowLimitedFirstRow[layer] >= 0 &&
            rowLimitedLastRow[layer] > rowLimitedFirstRow[layer])
            PrerenderLayerRows(layer, rowLimitedFirstRow[layer], rowLimitedLastRow[layer]);
        else
            PrerenderLayer(layer);
    }
}

bool GLRenderer2D::ShouldArmWholeSceneFinalNativeFragmentationGuard(u32 partialComposites) const
{
    if (CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale)
        return false;

    switch (WholeSceneScaleFragmentationFallback)
    {
    case RendererSettings::WholeScene2DFragmentationFallback::FinalNative:
    case RendererSettings::WholeScene2DFragmentationFallback::CurrentForSevere:
        return partialComposites >= kWholeSceneHybridFragmentationGuardThreshold;
    case RendererSettings::WholeScene2DFragmentationFallback::AutoCurrentForBitmap:
    case RendererSettings::WholeScene2DFragmentationFallback::Off:
    default:
        return false;
    }
}

bool GLRenderer2D::ShouldArmWholeSceneCurrentFragmentationGuard(u32 partialComposites) const
{
    switch (WholeSceneScaleFragmentationFallback)
    {
    case RendererSettings::WholeScene2DFragmentationFallback::AutoCurrentForBitmap:
        return partialComposites >= kWholeSceneStreamingBitmapFragmentationGuardThreshold &&
               IsWholeSceneStreamingBitmapFragmentationCandidate();
    case RendererSettings::WholeScene2DFragmentationFallback::CurrentForSevere:
        return partialComposites >= kWholeSceneCurrentFragmentationGuardThreshold;
    case RendererSettings::WholeScene2DFragmentationFallback::FinalNative:
    case RendererSettings::WholeScene2DFragmentationFallback::Off:
    default:
        return false;
    }
}

void GLRenderer2D::CountWholeScenePartialComposite(int ystart, int yend)
{
    WholeSceneCurrentFramePartialComposites++;
    auto& trace = WholeSceneCurrentUpdateDebugTrace;
    trace.PartialCompositeRangeCount++;
    const u32 index = trace.PartialCompositeRangeCount - 1;
    if (index < kWholeSceneDebugRangeRecordLimit)
    {
        trace.PartialCompositeStart[index] = ystart;
        trace.PartialCompositeEnd[index] = yend;
    }
    else
        trace.PartialCompositeRangeOverflow++;

    if (!CanUseWholeSceneScalePath() ||
        WholeSceneScaleFragmentationFallback == RendererSettings::WholeScene2DFragmentationFallback::Off)
        return;

    if (!WholeSceneCurrentFragmentationGuardTripped &&
        ShouldArmWholeSceneCurrentFragmentationGuard(WholeSceneCurrentFramePartialComposites))
    {
        WholeSceneCurrentFragmentationGuardFrames =
            std::max(WholeSceneCurrentFragmentationGuardFrames,
                     kWholeSceneCurrentFragmentationGuardHoldFrames);
        WholeSceneCurrentFragmentationGuardTripped = true;
    }

    if (!WholeSceneHybridFragmentationGuardTripped &&
        ShouldArmWholeSceneFinalNativeFragmentationGuard(WholeSceneCurrentFramePartialComposites))
    {
        WholeSceneHybridFragmentationGuardFrames =
            std::max(WholeSceneHybridFragmentationGuardFrames,
                     kWholeSceneHybridFragmentationGuardHoldFrames);
        WholeSceneHybridFragmentationGuardTripped = true;
    }
}

bool GLRenderer2D::IsScreenOn() const
{
    if (!GPU.ScreensEnabled) return false;
    if (!GPU2D.Enabled) return false;
    if (GPU2D.ForcedBlank) return false;

    u16 masterbright = GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
    u16 brightmode = masterbright >> 14;
    u16 brightness = masterbright & 0x1F;
    if ((brightmode == 1 || brightmode == 2) && brightness >= 16)
        return false;

    u16 layers = GPU2D.LayerEnable | 0x20;
    u16 bldeffect = (GPU2D.BlendCnt >> 6) & 0x3;
    u16 bldlayers = GPU2D.BlendCnt & layers & 0x3F;
    if ((bldeffect == 2 || bldeffect == 3) && bldlayers == layers && GPU2D.EVY >= 16 &&
        !(GPU2D.DispCnt & 0xE000))
        return false;

    u32 dispmode = (GPU2D.DispCnt >> 16) & 0x3;
    if (dispmode != 1)
    {
        if (GPU2D.Num) return false;
        if (!GPU.CaptureEnable) return false;
    }

    return true;
}

GLRenderer2D::WholeSceneScaleEligibility GLRenderer2D::ClassifyWholeSceneScalePath() const
{
    if (!GPU.ScreensEnabled || !UnitEnabled || ForcedBlank)
        return WholeSceneScaleEligibility::ScreenUnavailable;

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    if (dispmode == 0)
        return WholeSceneScaleEligibility::ScreenUnavailable;

    const bool finalImageUpscale =
        CompositionMode() == RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale;
    const bool scaleMainVRAMCaptureSourceA = CanScaleMainEngineVRAMDisplayCaptureSourceA(dispmode);
    const bool finalUpscaleMainVRAMDisplay =
        !GPU2D.Num &&
        dispmode == 2 &&
        finalImageUpscale;

    if (!GPU2D.Num)
    {
        if (dispmode == 2 && !scaleMainVRAMCaptureSourceA && !finalUpscaleMainVRAMDisplay)
            return WholeSceneScaleEligibility::MainEngineVRAMDisplay;
        if (dispmode == 3)
            return WholeSceneScaleEligibility::MainEngineDisplayFIFO;

        // Capture-backed scenes can alternate between multiple internal
        // representations. The opt-in path is intended for presentation UI
        // overlays, not for active display captures or full-screen feedback
        // copies of another engine's final output.
        if (GPU.CaptureEnable && !WholeSceneScaleCaptureBacked)
            return WholeSceneScaleEligibility::CaptureActive;
    }

    if (dispmode != 1 && !scaleMainVRAMCaptureSourceA && !finalUpscaleMainVRAMDisplay)
        return WholeSceneScaleEligibility::UnsupportedDisplayMode;

    if (!GPU2D.Num &&
        WholeSceneScaleCaptureBacked &&
        CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale)
    {
        auto hasVisibleFullScreenBitmapBG = [](u32 dispCnt, const u16* bgCnt, u32 layerEnable)
        {
            int layerType[4] = {1, 1, 0, 0};
            switch (dispCnt & 0x7)
            {
            case 0: layerType[2] = 1; layerType[3] = 1; break;
            case 1: layerType[2] = 1; layerType[3] = 2; break;
            case 2: layerType[2] = 2; layerType[3] = 2; break;
            case 3: layerType[2] = 1; layerType[3] = 3; break;
            case 4: layerType[2] = 2; layerType[3] = 3; break;
            case 5: layerType[2] = 3; layerType[3] = 3; break;
            case 6: layerType[0] = 0; layerType[1] = 0; layerType[2] = 4; layerType[3] = 0; break;
            case 7: layerType[2] = 0; layerType[3] = 0; break;
            }

            for (int layer = 0; layer < 4; layer++)
            {
                if ((layerEnable & (1 << layer)) == 0)
                    continue;

                int width = 0;
                int height = 0;
                if (layerType[layer] == 3)
                {
                    if ((bgCnt[layer] & (1 << 7)) == 0)
                        continue;

                    switch (bgCnt[layer] >> 14)
                    {
                    case 0: width = 128; height = 128; break;
                    case 1: width = 256; height = 256; break;
                    case 2: width = 512; height = 256; break;
                    case 3: width = 512; height = 512; break;
                    }
                }
                else if (layerType[layer] == 4)
                {
                    width = 256;
                    height = 192;
                }
                else
                    continue;

                if (width >= 256 && height >= 192)
                    return true;
            }

            return false;
        };

        const u32 cachedEnabledLayers = (DispCnt >> 8) & 0x1Fu;
        const u32 liveEnabledLayers = (GPU2D.DispCnt >> 8) & 0x1Fu;
        const bool cachedDirect3DVisible = (DispCnt & (1 << 3)) && (cachedEnabledLayers & (1 << 0));
        const bool liveDirect3DVisible = (GPU2D.DispCnt & (1 << 3)) && (liveEnabledLayers & (1 << 0));
        const bool visibleLayerHandoff = (cachedEnabledLayers ^ liveEnabledLayers) & 0xFu;
        if (visibleLayerHandoff && (cachedDirect3DVisible || liveDirect3DVisible))
        {
            const bool cachedFullScreenBitmapVisible =
                hasVisibleFullScreenBitmapBG(DispCnt, BGCnt, cachedEnabledLayers);
            const bool liveFullScreenBitmapVisible =
                hasVisibleFullScreenBitmapBG(GPU2D.DispCnt, GPU2D.BGCnt, liveEnabledLayers);
            if (cachedFullScreenBitmapVisible || liveFullScreenBitmapVisible)
                return WholeSceneScaleEligibility::CaptureBackedBG;
        }
    }

    for (int layer = 0; layer < 4; layer++)
    {
        const auto& cfg = LayerConfig.uBGConfig[layer];
        if (cfg.Type >= 7)
        {
            const bool cachedLayerVisible = (LayerEnable & (1 << layer)) != 0;
            const bool liveLayerVisible = (GPU2D.LayerEnable & (1 << layer)) != 0;
            if (!cachedLayerVisible && !liveLayerVisible)
                continue;
            if (!WholeSceneScaleCaptureBacked ||
                (cachedLayerVisible && !liveLayerVisible) ||
                (Parent.IsCurrentSourceAOnlyFullDisplayCaptureBG(cfg.Type, cfg.TileOffset) &&
                 !CanUseWholeSceneMixedSourceACaptureBGPath()))
                return WholeSceneScaleEligibility::CaptureBackedBG;
        }
    }

    const bool cachedOBJVisible = OBJEnable && ((LayerEnable & 16u) || (DispCnt & 0x8000u));
    const bool liveOBJVisible = GPU2D.OBJEnable && ((GPU2D.LayerEnable & 16u) || (GPU2D.DispCnt & 0x8000u));
    if (!cachedOBJVisible && !liveOBJVisible)
        return WholeSceneScaleEligibility::Eligible;

    const bool mixedCaptureBackedOBJOverlayPath =
        CanUseWholeSceneMixedCaptureBackedOBJOverlayPath();
    for (int i = 0; i < NumSprites; i++)
    {
        if ((SpriteConfig.uOAM[i].Type >= 3) &&
            !mixedCaptureBackedOBJOverlayPath &&
            (!WholeSceneScaleCaptureBacked ||
             !Parent.IsEngineRoutedToFinalBottom(GPU2D.Num) ||
             HasOnlyCaptureBackedOBJPresentation() ||
             HasFullScreenSourceACaptureBackedOBJ()))
            return WholeSceneScaleEligibility::CaptureBackedOBJ;
    }

    return WholeSceneScaleEligibility::Eligible;
}

bool GLRenderer2D::HasOnlyCaptureBackedOBJPresentation() const
{
    bool foundCaptureBackedOBJ = false;
    for (int i = 0; i < NumSprites; i++)
    {
        if (SpriteConfig.uOAM[i].Type >= 3)
        {
            foundCaptureBackedOBJ = true;
            break;
        }
    }

    if (!foundCaptureBackedOBJ)
        return false;

    for (int layer = 0; layer < 4; layer++)
    {
        if (!(LayerEnable & (1 << layer)))
            continue;

        if (LayerConfig.uBGConfig[layer].Type < 7)
            return false;
    }

    return true;
}

bool GLRenderer2D::HasFullScreenSourceACaptureBackedOBJ() const
{
    int minX = 256;
    int minY = 192;
    int maxX = 0;
    int maxY = 0;
    int area = 0;
    bool found = false;

    for (int i = 0; i < NumSprites; i++)
    {
        const auto& sprite = SpriteConfig.uOAM[i];
        if (sprite.Type < 3 ||
            !Parent.IsCurrentSourceAOnlyFullDisplayCaptureOBJ(sprite.Type, sprite.TileStride))
            continue;

        const int x0 = std::max(0, sprite.Position[0]);
        const int y0 = std::max(0, sprite.Position[1]);
        const int x1 = std::min(256, sprite.Position[0] + sprite.BoundSize[0]);
        const int y1 = std::min(192, sprite.Position[1] + sprite.BoundSize[1]);
        if (x1 <= x0 || y1 <= y0)
            continue;

        found = true;
        minX = std::min(minX, x0);
        minY = std::min(minY, y0);
        maxX = std::max(maxX, x1);
        maxY = std::max(maxY, y1);
        area += (x1 - x0) * (y1 - y0);
    }

    if (!found)
        return false;

    const int boundsWidth = maxX - minX;
    const int boundsHeight = maxY - minY;
    constexpr int screenArea = 256 * 192;

    return (boundsWidth >= 240 && boundsHeight >= 176) ||
           (area >= (screenArea * 3) / 4);
}

bool GLRenderer2D::CanScaleMainEngineVRAMDisplayCaptureSourceA(u32 dispmode) const
{
    MainVRAMDisplayCaptureScaleInputs inputs = {};
    inputs.MainEngine = !GPU2D.Num;
    inputs.DisplayMode = dispmode;
    inputs.ConservativeHybridMode =
        CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    inputs.CaptureBackedScalingEnabled = WholeSceneScaleCaptureBacked;
    inputs.CaptureEnabled = GPU.CaptureEnable;
    inputs.CaptureCnt = GPU.CaptureCnt;

    if (inputs.MainEngine &&
        inputs.DisplayMode == 2 &&
        inputs.ConservativeHybridMode &&
        inputs.CaptureBackedScalingEnabled)
    {
        inputs.DisplayBank = (DispCnt >> 18) & 0x3;
        inputs.HasAcceptedDisplayReplacement =
            Parent.CanUseMainVRAMDisplayHighResCaptureReplacement(inputs.DisplayBank);
    }

    return ::melonDS::CanScaleMainVRAMDisplayCaptureSourceA(inputs);
}

bool GLRenderer2D::CanUseWholeSceneMixedSourceACaptureBGPath() const
{
    if (!WholeSceneScaleCaptureBacked || GPU.CaptureEnable)
        return false;

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    if (dispmode != 1)
        return false;

    if (!GPU2D.Num && (DispCnt & (1 << 3)) && (LayerEnable & (1 << 0)))
        return false;

    const u32 visibleBGMask = LayerEnable & 0x0Fu;
    const u32 captureBGMask = VisibleSourceAOnlyFullDisplayCaptureBGLayerMask();
    if (captureBGMask == 0 || (visibleBGMask & ~captureBGMask) == 0)
        return false;

    for (int layer = 0; layer < 4; layer++)
    {
        if ((visibleBGMask & (1u << layer)) == 0)
            continue;

        const auto& cfg = LayerConfig.uBGConfig[layer];
        if (cfg.Type < 7)
            continue;

        if ((captureBGMask & (1u << layer)) == 0)
            return false;

        u64 serial = 0;
        u32 sourceKind = 0;
        u32 productMask = 0;
        u32 rejectReason = 0;
        const GLuint fullProductTex =
            Parent.GetHighResDisplayCaptureFullTexForBG(cfg.Type,
                                                         cfg.TileOffset,
                                                         serial,
                                                         sourceKind,
                                                         productMask,
                                                         rejectReason);
        if (!fullProductTex ||
            rejectReason != static_cast<u32>(GLRenderer::HighResCaptureRejectReason::None) ||
            sourceKind != static_cast<u32>(GLRenderer::HighResCaptureSourceKind::CleanEngineA2DOutput) ||
            (productMask & GLRenderer::HighResCaptureProductFullEquivalent) == 0)
        {
            return false;
        }
    }

    return true;
}

bool GLRenderer2D::CanUseWholeSceneMixedCaptureBackedOBJOverlayPath() const
{
    if (!WholeSceneScaleRequested ||
        CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        !WholeSceneScaleCaptureBacked ||
        GPU.CaptureEnable)
    {
        return false;
    }

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    if (dispmode != 1)
        return false;

    if (!GPU2D.Num && (DispCnt & (1 << 3)) && (LayerEnable & (1 << 0)))
        return false;

    const u32 visibleBGMask = LayerEnable & 0x0Fu;
    if (visibleBGMask == 0 || VisibleBitmapBGLayerMask() != 0)
        return false;

    for (int layer = 0; layer < 4; layer++)
    {
        if ((visibleBGMask & (1u << layer)) == 0)
            continue;

        if (LayerConfig.uBGConfig[layer].Type >= 7)
            return false;
    }

    const VisibleOBJCaptureDebug debug = BuildVisibleOBJCaptureDebug();
    if (!debug.Found ||
        debug.RejectReason != 2 ||
        debug.Bank < 0 ||
        debug.Bank >= 4 ||
        debug.MixedBank ||
        debug.NonCaptureSpriteCount != 0 ||
        debug.CaptureSpriteCount == 0 ||
        (!debug.FullScreen && !debug.FullWidthTopStrip) ||
        !debug.CurrentFullSourceA ||
        !debug.EventValid ||
        debug.EventSourceOBJ ||
        debug.EventRejectReason != static_cast<u32>(GLRenderer::HighResCaptureRejectReason::None) ||
        (debug.EventProductMask & GLRenderer::HighResCaptureProductFullEquivalent) == 0 ||
        !debug.ProductAvailable)
    {
        return false;
    }

    const auto& event = Parent.HighResDisplayCapture256Event[debug.Bank];
    return event.SourceKind == GLRenderer::HighResCaptureSourceKind::CleanEngineA2DOutput &&
           Parent.HighResDisplayCaptureFullTex[debug.Bank] != 0;
}

bool GLRenderer2D::CanUseSourceABackgroundCurrentOverlayPath() const
{
    if (CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        !WholeSceneScaleCaptureBacked ||
        GPU.CaptureEnable)
    {
        return false;
    }

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    if (dispmode != 1)
        return false;

    const u32 visibleBGMask = LayerEnable & 0x0Fu;
    const u32 captureBGMask = VisibleFullDisplayCaptureFromSourceABGLayerMask();
    if (visibleBGMask == 0 || (visibleBGMask & ~captureBGMask) != 0)
        return false;

    const int captureBank = VisibleSingleHighResCaptureBank();
    if (captureBank < 0 || captureBank >= 4)
        return false;

    const auto& event = Parent.HighResDisplayCapture256Event[captureBank];
    if (event.RejectReason != GLRenderer::HighResCaptureRejectReason::None ||
        event.SourceKind != GLRenderer::HighResCaptureSourceKind::CleanEngineA2DOutput ||
        (event.ProductMask & GLRenderer::HighResCaptureProductBackground3DUnderlay) == 0 ||
        !VisibleHighResCaptureBackgroundTex())
    {
        return false;
    }

    const GLRenderer2D* mainRenderer = dynamic_cast<GLRenderer2D*>(Parent.Rend2D_A.get());
    return mainRenderer &&
           mainRenderer->CanRenderCurrentOverlayForCaptureSource(event.SourceLayerEnable,
                                                                 event.SourceBGMode,
                                                                 event.SourceVisibleBitmapMask,
                                                                 event.SourceDirect3DVisible);
}

bool GLRenderer2D::CanUseSourceAExactFullProductBridgePath(int ystart, int yend) const
{
    if (CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        !WholeSceneScaleCaptureBacked ||
        GPU.CaptureEnable)
    {
        return false;
    }

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    if (dispmode != 1 ||
        !Parent.IsEngineRoutedToFinalBottom(GPU2D.Num, ystart, yend))
    {
        return false;
    }

    const bool objVisible = (LayerEnable & (1 << 4)) && OBJEnable && NumSprites > 0;
    if (objVisible)
        return false;

    const u32 visibleBGMask = LayerEnable & 0x0Fu;
    const u32 captureBGMask = VisibleFullDisplayCaptureFromSourceABGLayerMask();
    if (visibleBGMask == 0 || (visibleBGMask & ~captureBGMask) != 0)
        return false;

    const int captureBank = VisibleSingleHighResCaptureBank();
    if (captureBank < 0 || captureBank >= 4 || !VisibleHighResCaptureFullTex())
        return false;

    const auto& event = Parent.HighResDisplayCapture256Event[captureBank];
    if (event.RejectReason != GLRenderer::HighResCaptureRejectReason::None ||
        event.SourceKind != GLRenderer::HighResCaptureSourceKind::CleanEngineA2DOutput ||
        (event.ProductMask & GLRenderer::HighResCaptureProductFullEquivalent) == 0)
    {
        return false;
    }

    return true;
}

bool GLRenderer2D::CanUseWholeSceneScalePath() const
{
    return WholeSceneScaleRequested &&
           WholeSceneScaleState == WholeSceneScaleEligibility::Eligible;
}

bool GLRenderer2D::CanUseWholeSceneLegacyPath() const
{
    return CanUseWholeSceneScalePath() &&
           CompositionMode() == RendererSettings::WholeScene2DScaleMode::LegacyNativeUpscale;
}

bool GLRenderer2D::CanUseWholeSceneHighResPath() const
{
    return CanUseWholeSceneScalePath() &&
           CompositionMode() == RendererSettings::WholeScene2DScaleMode::HighResCompositor;
}

bool GLRenderer2D::CanUseWholeSceneOverlayOperatorPath() const
{
    return CanUseWholeSceneScalePath() &&
           (CompositionMode() == RendererSettings::WholeScene2DScaleMode::OverlayOperatorUpscale ||
            CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale);
}

int GLRenderer2D::RectangularWindowBatchLimit(int line) const
{
    // WININ, WINOUT and the latched boundaries are already in the scanline
    // buffer. Only join a stable text/OBJ stack over live BG0. Other paths
    // may rebuild the base using the final window registers.
    if (GPU2D.Num || !(DispCnt & 8u) || (DispCnt & 0x8000u) ||
        ((DispCnt >> 16) & 3u) != 1 || (LayerEnable & 17u) != 17u || !OBJEnable ||
        (BlendCnt & 0xc0u) || GPU.CaptureEnable || ((GPU.CaptureCnt | Parent.CaptureCnt) & 0x80000000u) ||
        LastLine || WholeSceneCurrentFramePartialComposites || WholeSceneBatchedBlend ||
        JoinedTextBGRows || SpriteBandCount || SpriteBandsInvalid || FirstSpriteGeneration != SpriteSourceGeneration ||
        !WholeSceneScaleHybridStrictAffineHighRes || ScaleFactor <= 1 || ScreenW != 256 * ScaleFactor ||
        CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        WholeSceneScaleFragmentationFallback != RendererSettings::WholeScene2DFragmentationFallback::Off ||
        !CanUseWholeSceneScalePath() || WholeSceneScaleDebugTint ||
        WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
        return 0;

    // Never join the tail of a window whose earlier rows we didn't check.
    if (DispCnt & 0x6000u)
        return WindowBatchLimit && !(GPU2D.DispCnt & 0x6000u) ? 192 : 0;

    for (int bg = 1; bg < 4; ++bg)
        if ((LayerEnable & (1u << bg)) && (LayerConfig.uBGConfig[bg].Type > 1 || (BGCnt[bg] & 64u)))
            return 0;

    int limit = 192;
    bool affine = false;
    for (int i = 0; i < NumSprites; ++i)
    {
        const auto& sprite = SpriteConfig.uOAM[i];
        if (sprite.OBJMode || sprite.Type >= 2 || sprite.Mosaic) return 0;
        affine |= sprite.Rotscale != ~0u;
        // WINOUT can hide OBJ even outside the horizontal window. Include
        // double-size bounds and the wrapped portion at the top of the LCD.
        const int top = sprite.Position[1] & 255;
        if (((line - top) & 255) < sprite.BoundSize[1]) return 0;
        if (top > line) limit = std::min(limit, top);
    }
    return affine ? limit : 0;
}

bool GLRenderer2D::CanBatchWholeSceneBlendChanges() const
{
    // The windowed path already batches all blend state. Without windows,
    // only vary EVA/EVB within the same alpha equation. A new target, effect
    // or brightness coefficient still ends the current range.
    if (!(DispCnt & 0x6000u) &&
        ((BlendCnt & 0xC0u) != 0x40u || GPU2D.BlendCnt != BlendCnt || GPU2D.EVY != EVY))
        return false;

    if (CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        WholeSceneScaleFragmentationFallback != RendererSettings::WholeScene2DFragmentationFallback::Off ||
        (DispCnt & 0x8008u) || !CanUseWholeSceneOverlayOperatorPath() ||
        ((DispCnt >> 16) & (GPU2D.Num ? 1u : 3u)) != 1u ||
        GPU.CaptureEnable || ((GPU.CaptureCnt | Parent.CaptureCnt) & 0x80000000u) ||
        WholeSceneScaleDebugTint || WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
        return false;

    return VisibleBitmapBGLayerMask() == 0;
}

bool GLRenderer2D::CanUseWholeSceneFinalUpscalePath() const
{
    return CanUseWholeSceneScalePath() &&
           CompositionMode() == RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale;
}

bool GLRenderer2D::CanUseWholeSceneNativeExactFloorPath() const
{
    if (!WholeSceneScaleRequested || ScaleFactor <= 1 ||
        !GPU.ScreensEnabled || !UnitEnabled || ForcedBlank)
    {
        return false;
    }

    const u32 dispmode =
        (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    return dispmode == 1;
}

bool GLRenderer2D::CanUsePhysicalFinalPostprocessNativeInputPath() const
{
    if (!Parent.PhysicalFinalUpscale ||
        !WholeSceneScaleRequested ||
        CompositionMode() != RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale)
        return false;

    if (!GPU.ScreensEnabled || !UnitEnabled || ForcedBlank)
        return false;

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    return dispmode == 1;
}

bool GLRenderer2D::ForceHybridOverlayAssist() const
{
    return WholeSceneScaleCaptureBacked && !GPU2D.Num && ((DispCnt >> 16) & 3u) == 2;
}

bool GLRenderer2D::CanUseWholeSceneHybridCleanLegacyCandidatePath() const
{
    // Decision logic lives in ChooseHybridCleanLegacyBlockReason
    // (WholeSceneScalePolicy.cpp); this wrapper only gathers frame facts.
    return CanUseHybridCleanLegacyCandidate(BuildHybridCleanLegacyEligibilityInputs());
}

bool GLRenderer2D::CanUseWholeSceneIdentityEquivalentAffineFallbackPath() const
{
    return WholeScenePlan.SelectedPath ==
               WholeSceneRenderPath::LegacyNativeUpscale &&
           WholeScenePlan.StrictAffineBlockReason ==
               StrictAffineHighResBlockReason::
                   HighResolutionGeometryNotRequired;
}

HybridCleanLegacyEligibilityInputs GLRenderer2D::BuildHybridCleanLegacyEligibilityInputs() const
{
    HybridCleanLegacyEligibilityInputs inputs = {};
    inputs.ScalePathAvailable = CanUseWholeSceneScalePath();
    inputs.ConservativeHybridMode =
        CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    inputs.CandidateEnabled = WholeSceneScaleHybridCleanLegacyCandidate;
    inputs.MainEngine = GPU2D.Num == 0;
    inputs.DispCnt = DispCnt;
    inputs.LayerEnable = LayerEnable;
    inputs.HasRenderedPolygons = GPU.GPU3D.RenderNumPolygons != 0;
    inputs.FinalUpscaleRender3DNative = WholeSceneScaleFinalUpscaleRender3DNative;
    inputs.CaptureTransportBlocksCandidate = GPU.CaptureEnable;
    inputs.BlendCnt = BlendCnt;
    inputs.EVA = EVA;
    inputs.EVB = EVB;

    for (int layer = 0; layer < 4; layer++)
    {
        if ((LayerEnable & (1 << layer)) && LayerConfig.uBGConfig[layer].Type >= 7)
            inputs.AnyEnabledCaptureBackedBGLayer = true;
    }

    for (int i = 0; i < NumSprites; i++)
    {
        if (SpriteConfig.uOAM[i].Type >= 3)
            inputs.AnyCaptureBackedSprite = true;
    }

    return inputs;
}

bool GLRenderer2D::CanUseWholeSceneFullFrameFinalizerPath() const
{
    if (CanUseWholeSceneFinalUpscalePath())
        return true;

    if (!CanUseWholeSceneOverlayOperatorPath())
        return false;

    if (CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale &&
        IsWholeSceneHybridFragmentationGuardActive())
        return true;

    return true;
}

bool GLRenderer2D::CanUseWholeSceneRowOwnedDeferredFinalizerPath() const
{
    return WholeSceneFullFrameFinalizerUnsafeFrame &&
           CanUseWholeSceneFullFrameFinalizerPath() &&
           !IsWholeSceneCaptureBackedHandoffGuardActive();
}

bool GLRenderer2D::CanUseWholeSceneSplitLegacyFallbackPath() const
{
    return CanUseWholeSceneScalePath() &&
           WholeSceneFullFrameFinalizerUnsafeFrame &&
           !CanUseWholeSceneRowOwnedDeferredFinalizerPath() &&
           !IsWholeSceneCurrentFragmentationGuardActive() &&
           WholeSceneCurrentFramePartialComposites < kWholeSceneHybridFragmentationGuardThreshold;
}

bool GLRenderer2D::CanUseWholeSceneForegroundOverlayPath() const
{
    if (!WholeSceneScaleForegroundOverlay || !CanUseWholeSceneLegacyPath())
        return false;
    if (GPU2D.Num != 0)
        return false;

    const u32 dispmode = (DispCnt >> 16) & 0x3u;
    if (dispmode != 1)
        return false;
    if (!(DispCnt & (1 << 3)))
        return false;
    if (GPU.GPU3D.RenderNumPolygons == 0)
        return false;
    if (GPU.CaptureEnable)
        return false;

    for (int layer = 0; layer < 4; layer++)
    {
        if (LayerConfig.uBGConfig[layer].Type >= 7)
            return false;
    }

    bool specialOBJ = false;
    for (int i = 0; i < NumSprites; i++)
    {
        if (SpriteConfig.uOAM[i].Type >= 3)
            return false;

        specialOBJ |= SpriteConfig.uOAM[i].OBJMode == 1 || SpriteConfig.uOAM[i].OBJMode == 3;
    }

    return AllowsNativeForegroundOverlayBlend(BlendCnt, specialOBJ);
}

int GLRenderer2D::WholeSceneHighResLayerFilterMode() const
{
    if (!CanUseWholeSceneHighResPath())
        return 0;

    if (WholeSceneScaleAlgorithm == RendererSettings::GLScaleAlgorithm::Spline36)
        return 1;

    return 0;
}

bool GLRenderer2D::WholeSceneHighResLayerFilterNoWrap() const
{
    return WholeSceneHighResLayerFilterMode() != 0 && WholeSceneScaleNoWrapFilterTaps;
}

int GLRenderer2D::WholeSceneHighResSpriteFilterMode() const
{
    return WholeSceneHighResLayerFilterMode();
}

StrictAffineSourceEnhancementDecision
GLRenderer2D::CurrentStrictAffineSourceEnhancementDecision(
    bool strictPathSelectedOverride) const
{
    return ChooseStrictAffineSourceEnhancement(WholeSceneScaleHybridStrictAffineSourceEnhancement,
        strictPathSelectedOverride || WholeScenePlan.SelectedPath == WholeSceneRenderPath::StrictAffineHighRes,
        WholeSceneScaleAlgorithm);
}

StrictAffineSourceEnhancementDecision
GLRenderer2D::CurrentStrictAffineOrdinaryScalingDecision(
    bool strictPathSelectedOverride) const
{
    // Strict-affine source enhancement controls only the source sampled by
    // transformed geometry. Ordinary scene operands retain the selected
    // whole-scene scaler independently, matching the established 2x affine
    // supersampling configuration without forcing reconstructed affine edges.
    return ChooseStrictAffineSourceEnhancement({
        true,
        strictPathSelectedOverride ||
            WholeScenePlan.SelectedPath == WholeSceneRenderPath::StrictAffineHighRes,
        WholeSceneScaleAlgorithm == RendererSettings::GLScaleAlgorithm::Spline36,
        RendererSettings::IsGLArtCNNAlgorithm(WholeSceneScaleAlgorithm),
        RendererSettings::IsGLCuNNyAlgorithm(WholeSceneScaleAlgorithm),
        RendererSettings::IsGLNNEDI3Algorithm(WholeSceneScaleAlgorithm),
        WholeSceneScaleAlgorithm == RendererSettings::GLScaleAlgorithm::XBRZ,
    });
}

int GLRenderer2D::WholeSceneArtCNNModelIndex() const
{
    return RendererSettings::GetGLArtCNNModelIndex(WholeSceneScaleAlgorithm);
}


void GLRenderer2D::UpdateAndRender(int line)
{
    FlushBitmapRowsBeforeGap(line);
    // DrawSprites latches OBJ memory before this scanline's layer enables
    // are known. Rebuild the latest upload at the first possible consumer,
    // including OBJ windows, before deciding whether to batch this row.
    if (SpriteVRAMPending && ((GPU2D.LayerEnable & 16u) || (GPU2D.DispCnt & 0x8000u)))
        SpriteDirty = true;

    if (line == 0)
    {
        WholeSceneBatchedBlend = false;
        WindowBatchLimit = 0;
        JoinedTextBGRows = false;
        BitmapRowCandidate = BitmapRowDeferred = BitmapRowRendering = false;
        BitmapRowLayer = -1;
        BitmapRowEnd = 0;
    }
    u32 palmask = 1 << (GPU2D.Num * 2);

    // check if any 'critical' registers were modified
    auto phaseStart = std::chrono::steady_clock::now();

    u32 dispcnt_diff;
    u8 layer_diff;
    u16 bgcnt_diff[4];

    dispcnt_diff = GPU2D.DispCnt ^ DispCnt;
    layer_diff = GPU2D.LayerEnable ^ LayerEnable;
    for (int layer = 0; layer < 4; layer++)
        bgcnt_diff[layer] = GPU2D.BGCnt[layer] ^ BGCnt[layer];

    u8 layer_pre_dirty = 0;
    bool comp_dirty = false;
    u32 state_dirty_reason_mask = 0;
    u32 state_dirty_misc_diff_mask = 0;
    bool screenon = IsScreenOn();

    if (UnitEnabled != GPU2D.Enabled)
    {
        state_dirty_reason_mask |= kWholeSceneDirtyUnitEnable;
        state_dirty_misc_diff_mask |= kWholeSceneMiscUnitEnable;
    }
    if (ForcedBlank != GPU2D.ForcedBlank)
    {
        state_dirty_reason_mask |= kWholeSceneDirtyForcedBlank;
        state_dirty_misc_diff_mask |= kWholeSceneMiscForcedBlank;
    }
    if (layer_diff & 0x1F)
        state_dirty_reason_mask |= kWholeSceneDirtyLayerEnable;

    if (dispcnt_diff & 0x8)
    {
        layer_pre_dirty |= 0x1;
        state_dirty_reason_mask |= kWholeSceneDirtyDispCntLayer;
    }
    if (dispcnt_diff & 0x7)
    {
        layer_pre_dirty |= 0xC;
        state_dirty_reason_mask |= kWholeSceneDirtyDispCntLayer;
    }
    if (dispcnt_diff & 0x7F000000)
    {
        layer_pre_dirty |= 0xF;
        state_dirty_reason_mask |= kWholeSceneDirtyDispCntLayer;
    }

    if (dispcnt_diff & (kDisplayWindowMask | 0x8u))
    {
        comp_dirty = true;
        state_dirty_reason_mask |= kWholeSceneDirtyDispCntCompositor;
    }
    else if (layer_diff & 0x1F)
    {
        comp_dirty = true;
        state_dirty_reason_mask |= kWholeSceneDirtyLayerEnable;
    }
    else if (UnitEnabled != GPU2D.Enabled)
    {
        comp_dirty = true;
        state_dirty_reason_mask |= kWholeSceneDirtyUnitEnable;
        state_dirty_misc_diff_mask |= kWholeSceneMiscUnitEnable;
    }
    else if (ForcedBlank != GPU2D.ForcedBlank)
    {
        comp_dirty = true;
        state_dirty_reason_mask |= kWholeSceneDirtyForcedBlank;
        state_dirty_misc_diff_mask |= kWholeSceneMiscForcedBlank;
    }

    for (int layer = 0; layer < 4; layer++)
    {
        u16 mask = 0xDFBC;
        if (layer < 2) mask |= (1 << 13);
        bool bgcntLayerDirty = false;
        if (bgcnt_diff[layer] & mask)
        {
            layer_pre_dirty |= (1 << layer);
            bgcntLayerDirty = true;
        }
        if (bgcnt_diff[layer] & (~mask))
        {
            comp_dirty = true;
            state_dirty_reason_mask |= kWholeSceneDirtyBGCntCompositor;
        }
        if (bgcntLayerDirty)
            state_dirty_reason_mask |= kWholeSceneDirtyBGCntLayer;
    }

    if (GPU2D.BlendCnt != BlendCnt)
        state_dirty_misc_diff_mask |= kWholeSceneMiscBlendCnt;
    if (GPU2D.EVA != EVA)
        state_dirty_misc_diff_mask |= kWholeSceneMiscEVA;
    if (GPU2D.EVB != EVB)
        state_dirty_misc_diff_mask |= kWholeSceneMiscEVB;
    if (GPU2D.EVY != EVY)
        state_dirty_misc_diff_mask |= kWholeSceneMiscEVY;
    if (state_dirty_misc_diff_mask &
        (kWholeSceneMiscBlendCnt | kWholeSceneMiscEVA |
         kWholeSceneMiscEVB | kWholeSceneMiscEVY))
    {
        comp_dirty = true;
        state_dirty_reason_mask |= kWholeSceneDirtyBlend;
    }

    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.StateDiff, ElapsedUS(phaseStart));

    // check if VRAM was modified, and flatten it as needed
    phaseStart = std::chrono::steady_clock::now();

    static_assert(VRAMDirtyGranularity == GLBGVRAMUploadCache::BlockSize);
    NonStupidBitField<1024> bgDirty;
    NonStupidBitField<64> bgExtPalDirty;
    NonStupidBitField<16> objExtPalDirty;

    if (screenon)
    {
        SyncPendingDisplayCapturesForFlatVRAMBGs();

        if (GPU2D.Num == 0)
        {
            bgDirty = GPU.VRAMDirty_ABG.DeriveState(GPU.VRAMMap_ABG, GPU);
            GPU.MakeVRAMFlat_ABGCoherent(bgDirty);

            bgExtPalDirty = GPU.VRAMDirty_ABGExtPal.DeriveState(GPU.VRAMMap_ABGExtPal, GPU);
            GPU.MakeVRAMFlat_ABGExtPalCoherent(bgExtPalDirty);
            objExtPalDirty = GPU.VRAMDirty_AOBJExtPal.DeriveState(&GPU.VRAMMap_AOBJExtPal, GPU);
            GPU.MakeVRAMFlat_AOBJExtPalCoherent(objExtPalDirty);
        }
        else
        {
            auto _bgDirty = GPU.VRAMDirty_BBG.DeriveState(GPU.VRAMMap_BBG, GPU);
            GPU.MakeVRAMFlat_BBGCoherent(_bgDirty);
            for (int i = 0; i < 1024; i += 256)
                memcpy(&bgDirty.Data[i>>6], _bgDirty.Data, 256>>3);

            bgExtPalDirty = GPU.VRAMDirty_BBGExtPal.DeriveState(GPU.VRAMMap_BBGExtPal, GPU);
            GPU.MakeVRAMFlat_BBGExtPalCoherent(bgExtPalDirty);
            objExtPalDirty = GPU.VRAMDirty_BOBJExtPal.DeriveState(&GPU.VRAMMap_BOBJExtPal, GPU);
            GPU.MakeVRAMFlat_BOBJExtPalCoherent(objExtPalDirty);
        }
    }
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.VRAMFlatten, ElapsedUS(phaseStart));

    // for each layer, check if the VRAM and palettes involved are dirty
    phaseStart = std::chrono::steady_clock::now();

    u8* bgvram = nullptr;
    u32 bgvrammask = 0;
    if (screenon)
        GPU2D.GetBGVRAM(bgvram, bgvrammask);

    // Compare after flattening/remapping, before invalidating layer products.
    // Register, palette and deferred dirtiness remain independent of VRAM.
    if (screenon)
    {
        // Flattening consumes the GPU dirty bits. Recheck deferred blocks
        // against the last upload even on lines without a new VRAM write.
        bgDirty |= PendingTextBGWrites;
        PendingTextBGWrites.Clear();
        BGVRAMUploadCache.FilterUnchanged(bgvram, bgvrammask + 1, bgDirty);
        if (bgDirty && !WindowBatchLimit && !layer_pre_dirty && !layer_diff && !dispcnt_diff &&
            !(DeferredLayerPrerenderDirty & LayerEnable) &&
            !(GPU.PaletteDirty & palmask) && !bgExtPalDirty &&
            CanDeferTextBGWrites(line, bgvram, bgvrammask + 1))
        {
            JoinedTextBGRows = true;
            PendingTextBGWrites = bgDirty;
            bgDirty.Clear();
        }
    }

    const u8 covered_layers = CoveredByOpaqueBitmapBGLayerMask(LastLine, line, bgvram, bgvrammask);
    const u8 register_layer_pre_dirty = layer_pre_dirty;
    const u8 visible_layers = (LayerEnable | GPU2D.LayerEnable) & 0xF;
    const u8 contributing_layers = visible_layers & ~covered_layers;
    u8 deferred_layer_pre_dirty = DeferredLayerPrerenderDirty & contributing_layers;
    u8 covered_deferred_layer_pre_dirty = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        const u8 layer_mask = 1 << layer;
        if ((deferred_layer_pre_dirty & layer_mask) == 0)
            continue;

        const int firstRow = DeferredLayerPrerenderFirstRow[layer];
        const int lastRow = DeferredLayerPrerenderLastRow[layer];
        if (firstRow < 0 || lastRow <= firstRow)
            continue;

        if (!VisibleBitmapDirtyRowsCoveredByOpaqueUpperLayer(layer, firstRow, lastRow, bgvram, bgvrammask))
            continue;

        deferred_layer_pre_dirty &= ~layer_mask;
        covered_deferred_layer_pre_dirty |= layer_mask;
    }
    layer_pre_dirty |= deferred_layer_pre_dirty;
    u8 vram_layer_pre_dirty = 0;
    u8 palette_layer_pre_dirty = 0;

    for (int layer = 0; layer < 4; layer++)
    {
        const u32* rangeinfo = BGVRAMRange[layer];

        // to consider: only check the tileset range that is actually used
        // (would require parsing the tilemap)
        for (int r = 0; r < 4; r+=2)
        {
            if (rangeinfo[r] == 0xFFFFFFFF)
                continue;

            bool dirty = false;
            u32 rstart = (rangeinfo[r] >> 9) & 0x3FF;
            u32 rcount = (rangeinfo[r+1] >> 9);
            if ((rstart + rcount) > 1024)
            {
                dirty = bgDirty.CheckRange(rstart, 1024-rstart) ||
                        bgDirty.CheckRange(0, rcount-(1024-rstart));
            }
            else
                dirty = bgDirty.CheckRange(rstart, rcount);

            if (dirty)
            {
                layer_pre_dirty |= (1 << layer);
                vram_layer_pre_dirty |= (1 << layer);
            }
        }

        auto& cfg = LayerConfig.uBGConfig[layer];
        if ((cfg.Type == 1 || cfg.Type == 3) && (cfg.PalOffset > 0))
        {
            u32 pal = cfg.PalOffset - 1;
            if (bgExtPalDirty.CheckRange(pal, 16))
            {
                layer_pre_dirty |= (1 << layer);
                palette_layer_pre_dirty |= (1 << layer);
            }
        }
        else if (cfg.Type <= 4)
        {
            if (GPU.PaletteDirty & palmask)
            {
                layer_pre_dirty |= (1 << layer);
                palette_layer_pre_dirty |= (1 << layer);
            }
        }
    }

    // Hidden BG layers can be streamed while another layer is displayed.
    // Upload their VRAM now, but defer prerendering until they become visible.
    // Enabled bitmap BGs can use the same path when an opaque higher-priority
    // bitmap BG covers the chunk that would otherwise be composited.
    const u8 inactive_layer_pre_dirty =
        (layer_pre_dirty & ~register_layer_pre_dirty) & ~contributing_layers;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((inactive_layer_pre_dirty & (1 << layer)) == 0)
            continue;
        MarkLayerPrerenderDeferred(layer);
    }
    layer_pre_dirty &= ~inactive_layer_pre_dirty;

    auto& debugTrace = WholeSceneCurrentUpdateDebugTrace;
    const u32 visible_bitmap_mask = VisibleBitmapBGLayerMask();
    debugTrace.RegisterLayerDirtyMask |= register_layer_pre_dirty;
    debugTrace.VRAMLayerDirtyMask |= vram_layer_pre_dirty;
    debugTrace.PaletteLayerDirtyMask |= palette_layer_pre_dirty;
    debugTrace.DeferredLayerDirtyMask |= deferred_layer_pre_dirty;
    debugTrace.InactiveDeferredLayerDirtyMask |= inactive_layer_pre_dirty;
    debugTrace.VisibleBitmapCoveredDirtyDeferredMask |= covered_deferred_layer_pre_dirty;
    debugTrace.CoveredBitmapMask |= covered_layers;
    debugTrace.ContributingLayerMask |= contributing_layers;
    debugTrace.VisibleBitmapDirtyMask |= layer_pre_dirty & contributing_layers & visible_bitmap_mask;

    const u8 visible_bitmap_vram_dirty = vram_layer_pre_dirty & contributing_layers & visible_bitmap_mask;
    const u8 non_vram_layer_pre_dirty =
        register_layer_pre_dirty | palette_layer_pre_dirty | deferred_layer_pre_dirty;
    u8 row_limited_bitmap_prerender = 0;
    u8 crossing_full_whole_scene_capture = 0;
    int row_limited_bitmap_first[4] = {-1, -1, -1, -1};
    int row_limited_bitmap_last[4] = {-1, -1, -1, -1};
    for (int layer = 0; layer < 4; layer++)
    {
        const u8 layer_mask = 1 << layer;
        if ((visible_bitmap_vram_dirty & layer_mask) == 0)
            continue;

        int firstRow = -1;
        int lastRow = -1;
        if (DirtyBitmapSourceRowsForLayer(layer, bgDirty, firstRow, lastRow))
        {
            RecordWholeSceneVisibleBitmapDirtyRows(layer, line, firstRow, lastRow);
            if (firstRow < line &&
                lastRow > line &&
                FlatVRAMLayerHasFullWholeSceneCaptureProvenance(layer))
                crossing_full_whole_scene_capture |= layer_mask;

            if ((non_vram_layer_pre_dirty & layer_mask) == 0 &&
                VisibleBitmapDirtyRowsCoveredByOpaqueUpperLayer(layer, firstRow, lastRow, bgvram, bgvrammask))
            {
                layer_pre_dirty &= ~layer_mask;
                MarkLayerPrerenderDeferred(layer, firstRow, lastRow);
                debugTrace.VisibleBitmapCoveredDirtyDeferredMask |= layer_mask;
                continue;
            }

            if ((non_vram_layer_pre_dirty & layer_mask) == 0)
            {
                row_limited_bitmap_prerender |= layer_mask;
                row_limited_bitmap_first[layer] = firstRow;
                row_limited_bitmap_last[layer] = lastRow;
                debugTrace.VisibleBitmapRowLimitedPrerenderMask |= layer_mask;
                debugTrace.VisibleBitmapRowLimitedFirstRow[layer] = firstRow;
                debugTrace.VisibleBitmapRowLimitedLastRow[layer] = lastRow;
            }
        }
    }

    if (layer_pre_dirty)
        comp_dirty = true;

    // Widescreen cover proofs read the current source. If it changed during
    // this frame, older rows need a historical source rather than these bytes.
    if (line > 0) WideCoverUnstableBGMask |= layer_pre_dirty;

    RecordWholeSceneLayerDirty(line, layer_pre_dirty);

    if (Parent.NeedPartialRender)
    {
        comp_dirty = true;
        state_dirty_reason_mask |= kWholeSceneDirtyParentPartial;
        state_dirty_misc_diff_mask |= kWholeSceneMiscParentPartial;
    }

    if (state_dirty_reason_mask)
    {
        auto& stateTrace = WholeSceneCurrentUpdateDebugTrace;
        stateTrace.StateDirtyEvents++;
        stateTrace.StateDirtyReasonMask |= state_dirty_reason_mask;
        if (dispcnt_diff & kDisplayWindowMask)
        {
            // Any further transition revokes the exception, even if the
            // same bits toggle back and disappear in the final register.
            stateTrace.WindowsDisabledAtFrameStart = line == 0 &&
                !(GPU2D.DispCnt & kDisplayWindowMask) &&
                !(stateTrace.StateDirtyDispCntDiff & kDisplayWindowMask);
        }
        stateTrace.StateDirtyDispCntDiff |= dispcnt_diff;
        stateTrace.StateDirtyLayerEnableDiff |= layer_diff;
        for (int layer = 0; layer < 4; layer++)
            stateTrace.StateDirtyBGCntDiff[layer] |= bgcnt_diff[layer];
        stateTrace.StateDirtyMiscDiffMask |= state_dirty_misc_diff_mask;
    }

    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.LayerDirty, ElapsedUS(phaseStart));

    phaseStart = std::chrono::steady_clock::now();
    WholeSceneScaleState = ClassifyWholeSceneScalePath();
    // The cached registers and OAM describe rows preceding this boundary.
    if (line > 0)
        RecordWholeSceneNativeProductEligibility(WholeSceneScaleState);
    UpdateWholeSceneCaptureBackedHandoffGuard();
    const u16 previousMasterBrightness =
        GPU2D.Num ? Parent.FrameStartMasterBrightnessB
                  : Parent.FrameStartMasterBrightnessA;
    const u16 currentMasterBrightness =
        GPU2D.Num ? Parent.GPU.MasterBrightnessB : Parent.GPU.MasterBrightnessA;
    // A full-whole-scene capture can expose an intermediate bitmap generation
    // that the ordinary capture source does not. If that generation becomes
    // visible exactly as the game releases a full-white endpoint, retain that
    // physical transform for this frame. Capture data and provenance stay raw.
    if (ShouldPlanPhysicalBrightnessForCaptureBackedRelease({
            WholeSceneScaleRequested,
            line,
            previousMasterBrightness,
            currentMasterBrightness,
            crossing_full_whole_scene_capture,
        }))
    {
        WholeScenePhysicalPresentationBrightnessActive = true;
        WholeScenePhysicalPresentationBrightnessNextActive = true;
        WholeScenePhysicalPresentationBrightnessState = previousMasterBrightness;
        WholeScenePhysicalPresentationBrightnessNextState = previousMasterBrightness;
    }
    if (line > 0 && register_layer_pre_dirty && CanUseWholeSceneFullFrameFinalizerPath())
    {
        WholeSceneFullFrameFinalizerUnsafeFrame = true;
        NativeProducts.InvalidateEpoch(WholeSceneNativeProductEpochInvalidMidFrameState);
        auto& unsafeTrace = WholeSceneCurrentUpdateDebugTrace;
        unsafeTrace.FullFrameUnsafeEvents++;
        unsafeTrace.FullFrameUnsafeReasonMask |= state_dirty_reason_mask;
        if (unsafeTrace.FullFrameUnsafeFirstLine < 0 || line < unsafeTrace.FullFrameUnsafeFirstLine)
            unsafeTrace.FullFrameUnsafeFirstLine = line;
        if (line > unsafeTrace.FullFrameUnsafeLastLine)
            unsafeTrace.FullFrameUnsafeLastLine = line;
        unsafeTrace.FullFrameUnsafeLayerMask |= register_layer_pre_dirty;
        unsafeTrace.FullFrameUnsafeDispCntDiff |= dispcnt_diff;
        unsafeTrace.FullFrameUnsafeLayerEnableDiff |= layer_diff;
        for (int layer = 0; layer < 4; layer++)
            unsafeTrace.FullFrameUnsafeBGCntDiff[layer] |= bgcnt_diff[layer];
        unsafeTrace.FullFrameUnsafeMiscDiffMask |= state_dirty_misc_diff_mask;
    }
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.Classify, ElapsedUS(phaseStart));

    bool batchBitmapRow = false;
    if (BitmapRowCandidate && line > 0)
    {
        const bool realStreamChange = comp_dirty &&
            (vram_layer_pre_dirty & (1u << BitmapRowLayer));
        const bool canBatch = (BitmapRowDeferred || realStreamChange) && BitmapRowEnd == line &&
            state_dirty_reason_mask == 0 && !LayerConfigDirty && !SpriteConfigDirty && !SpriteDirty &&
            !(GPU.PaletteDirty & (palmask | (palmask << 1))) &&
            !bgExtPalDirty.CheckRange(0, 64) && !objExtPalDirty.CheckRange(0, 16) &&
            CanContinueBitmapRows(bgvram, bgvrammask);
        if (canBatch && (BitmapRowDeferred || EnsureBitmapRowTargets()))
        {
            batchBitmapRow = true;
            BitmapRowDeferred = true;
            comp_dirty = false;
        }
        else
        {
            if (BitmapRowDeferred)
            {
                PrepareBitmapRowRender(line);
                comp_dirty = true;
            }
            BitmapRowCandidate = false;
        }
    }

    // Blend coefficients and targets already live in the scanline UBO.
    // Any texture, palette, sprite or route change still closes the range.
    if (line > 0 && !WindowBatchLimit && GPU.VCount == line &&
        state_dirty_reason_mask == kWholeSceneDirtyBlend && !layer_pre_dirty &&
        !SpriteDirty && !SpriteConfigDirty && !LayerConfigDirty && CanBatchWholeSceneBlendChanges())
    {
        WholeSceneBatchedBlend = true;
        comp_dirty = false;
    }

    // Keep dirty-state history and latch each window row normally. Stop at
    // the first possible sprite intersection or any real source transition.
    if (WindowBatchLimit || (dispcnt_diff & 0x6000u))
    {
        const bool spriteChange = SpriteDirty || SpriteConfigDirty ||
            (GPU.PaletteDirty & (palmask << 1)) || objExtPalDirty.CheckRange(0, 16);
        if (WindowBatchLimit && (line >= WindowBatchLimit || spriteChange))
            comp_dirty = true;
        if (line > 0 && GPU.VCount == line && state_dirty_reason_mask == kWholeSceneDirtyDispCntCompositor &&
            !(dispcnt_diff & ~0x6000u) && !layer_pre_dirty && !LayerConfigDirty && !spriteChange)
        {
            WindowBatchLimit = RectangularWindowBatchLimit(line);
            if (WindowBatchLimit) comp_dirty = false;
        }
        if (comp_dirty) WindowBatchLimit = 0;
    }

    // if needed, render sprites

    if ((comp_dirty || SpriteDirty) && (line > 0))
    {
        phaseStart = std::chrono::steady_clock::now();
        DoRenderSprites(line);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.SpriteRender, ElapsedUS(phaseStart));
    }

    // if needed, composite the previous screen section

    if (comp_dirty && (line > 0))
    {
        phaseStart = std::chrono::steady_clock::now();
        CountWholeScenePartialComposite(LastLine, line);
        RenderScreen(LastLine, line);
        LastLine = line;
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.PartialComposite, ElapsedUS(phaseStart));
    }

    if (BitmapRowRendering)
    {
        BitmapRowRendering = false;
        UploadCompositorScanlines(0, line);
    }

    // The rows above this boundary have already consumed the current BG
    // source. Preserve that representation before palette upload and layer
    // prerender replace it, so the deferred strict compositor can reconstruct
    // the same two source epochs without reverting those rows to path 6.
    if (!batchBitmapRow) PreserveDeferredStrictAffineHistoricalSourceEpoch(
        line,
        layer_pre_dirty,
        register_layer_pre_dirty,
        vram_layer_pre_dirty,
        palette_layer_pre_dirty,
        deferred_layer_pre_dirty);

    // update registers
    phaseStart = std::chrono::steady_clock::now();

    UpdateCachedRegistersAndLayerConfig(layer_pre_dirty);

    UpdateScanlineConfig(line);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.RegisterCache, ElapsedUS(phaseStart));

    // update VRAM and palettes

    if (bgDirty)
    {
        phaseStart = std::chrono::steady_clock::now();
        UploadBGVRAM(bgDirty, line);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.BGUpload, ElapsedUS(phaseStart));
    }

    if ((GPU.PaletteDirty & palmask) || bgExtPalDirty.CheckRange(0, 64))
    {
        phaseStart = std::chrono::steady_clock::now();
        UploadBGPalette(GPU.PaletteDirty & palmask, bgExtPalDirty);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.BGPaletteUpload, ElapsedUS(phaseStart));
    }

    GPU.PaletteDirty &= ~palmask;

    if (layer_pre_dirty)
    {
        phaseStart = std::chrono::steady_clock::now();
        u8 renderDirty = layer_pre_dirty;
        if (batchBitmapRow && (renderDirty & (1u << BitmapRowLayer)))
        {
            // Retain logical source epochs even though this source is decoded
            // from its immutable row atlas at the next real composition barrier.
            ++BGLayerSourceGeneration[BitmapRowLayer];
            ++BGLayerArtworkGeneration[BitmapRowLayer];
            BitmapArtworkCache[BitmapRowLayer - 2].Reset();
            NativeBGPrerenderTexture[BitmapRowLayer] = 0;
            renderDirty &= ~(1u << BitmapRowLayer);
        }
        PrerenderDirtyLayers(renderDirty,
                             row_limited_bitmap_prerender,
                             row_limited_bitmap_first,
                             row_limited_bitmap_last,
                             line);
        ClearLayerPrerenderDeferred(layer_pre_dirty);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.LayerPrerender, ElapsedUS(phaseStart));
    }

    const u32 objPaletteMask = palmask << 1;
    if ((GPU.PaletteDirty & objPaletteMask) ||
        objExtPalDirty.CheckRange(0, 16))
    {
        SpriteDirty = true;
        SpriteSourceGeneration++;
    }

    if (SpriteDirty)
    {
        phaseStart = std::chrono::steady_clock::now();
        // OAM and VRAM have already been updated prior
        // palette needs to be updated here though

        // TODO make this only do it over the required subsection?
        UpdateOAM(OAM);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, VRAMTex_OBJ);

        memcpy(&TempPalBuffer[0], &GPU.Palette[GPU2D.Num ? 0x600 : 0x200], 256*2);
        {
            u16* pal = GPU2D.GetOBJExtPal();
            memcpy(&TempPalBuffer[256], pal, 256*16*2);
        }

        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, PalTex_OBJ);
        memcpy(UploadedOBJPalette, TempPalBuffer, sizeof(UploadedOBJPalette));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1+16, GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, TempPalBuffer);

        PrerenderSprites();

        SpriteVRAMPending = false;
        LastSpriteLine = line;
        GPU.PaletteDirty &= ~objPaletteMask;
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OBJPrerender, ElapsedUS(phaseStart));
    }

    if (line == 0) FirstSpriteGeneration = SpriteSourceGeneration;

    // Use the OAM decoded for this scanline, including mid-frame updates.
    // Only a one-pixel letterbox can use this two-column coverage proof.
    const auto& row = ScanlineConfig.uScanline[line];
    LetterboxEdgeOBJ[line] = 3;
    if (!GPU2D.Num && row.Enable3D && row.EnableOBJ && WideMelon::ExtendWindows &&
        WideMelon::Width()>256 && (row.WinRegs&17)==16 && WideLetterboxInset(row)==1)
    {
        u8 edges = 0;
        for (int i=0; i<NumSprites && edges!=3; ++i)
        {
            const auto& sprite = SpriteConfig.uOAM[i];
            edges |= WideCoverSpriteEdges(sprite.Position[0],sprite.Position[1],
                                          sprite.BoundSize[0],sprite.BoundSize[1],line);
        }
        LetterboxEdgeOBJ[line] = edges;
    }

    LayerConfigDirty = false;
    SpriteDirty = false;
    CaptureBitmapRow(line, bgvram, bgvrammask);
    ObserveCopiedCaptureRow(line, bgvram, bgvrammask);
    // Row zero establishes this frame's eligibility after its inputs are latched.
    if (line == 0)
        RecordWholeSceneNativeProductEligibility(ClassifyWholeSceneScalePath());
}


std::array<u32, 12> GLRenderer2D::CopiedBitmapPresentationState() const
{
    return {DispCnt, LayerEnable, OBJEnable, BlendCnt, EVA, EVB, EVY,
            GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA,
            BGCnt[0], BGCnt[1], BGCnt[2], BGCnt[3]};
}

void GLRenderer2D::ObserveCopiedCaptureRow(int line, const u8* vram, u32 mask)
{
    if (line == 0)
    {
        CopiedBitmapProof = {};
        CopiedBitmapLayer = -1;
        CopiedBitmapAppliedGeneration = CopiedBitmapAppliedEvent = 0;
        CopiedBitmapNativePresentationValid = false;
        CopiedBitmapAppliedBank = -1;
        CopiedBitmapPresentation = CopiedBitmapPresentationState();
        std::copy(std::begin(BGLayerArtworkGeneration), std::end(BGLayerArtworkGeneration), CopiedBitmapOtherSources);
    }
    if (line >= 192 || CopiedBitmapProof.Rejected) return;
    if (!vram || (ScaleFactor <= 1 && !WideMelon::Enabled()) ||
        !GPU.ScreensEnabled || !IsScreenOn() || ((DispCnt >> 16) & (GPU2D.Num ? 1u : 3u)) != 1 ||
        (!GPU2D.Num && ((DispCnt & (1u << 3)) || GPU.CaptureEnable)) ||
        (DispCnt & 0xE000) || (BlendCnt & 0xC0) || NumSprites != 0 ||
        CopiedBitmapPresentationState() != CopiedBitmapPresentation)
    { CopiedBitmapProof.Rejected = true; return; }

    const u32 base = GPU2D.Num ? 0x06200000u : 0x06000000u;
    std::optional<CaptureCopyTracker::Row> row;
    for (int layer = 2; layer < 4; ++layer)
    {
        if (CopiedBitmapLayer >= 0 && CopiedBitmapLayer != layer) continue;
        if (LayerConfig.uBGConfig[layer].Type != 5) continue;
        const int address = BitmapRowSource(layer, line);
        if (address < 0 || static_cast<u32>(address) + CaptureCopyTracker::RowBytes > mask + 1) continue;
        row = Parent.CopiedCaptures.Match(base + address, vram + address);
        if (row)
        {
            if (CopiedBitmapLayer < 0) CopiedBitmapLayer = layer;
            break;
        }
    }
    for (int layer = 0; layer < 4; ++layer)
    {
        if (layer == CopiedBitmapLayer || !(LayerEnable & (1u << layer))) continue;
        // Replaying the native overlay is safe only with unchanged text artwork.
        // Coordinates remain the authoritative per-scanline coordinates.
        if (LayerConfig.uBGConfig[layer].Type > 1 || NativeBGPrerenderTexture[layer] != BGLayerTex[layer] ||
            BGLayerArtworkGeneration[layer] != CopiedBitmapOtherSources[layer])
        { CopiedBitmapProof.Rejected = true; return; }
    }
    CopiedBitmapProof.Observe(line, row);
}

bool GLRenderer2D::RenderCopiedCaptureOverlay()
{
    if (!CopiedBitmapProof.Consume() || CopiedBitmapLayer < 0 || Parent.LastLine != 0 ||
        !GPU.ScreensEnabled || !IsScreenOn()) return false;
    const auto presentation = CopiedBitmapPresentationFor(PreparedPresentation.Path);
    if (presentation == CopiedBitmapPresentation::Unsupported) return false;
    const bool compositor = presentation == CopiedBitmapPresentation::Compositor;
    const bool physicalNative = presentation == CopiedBitmapPresentation::PhysicalNative;
    const int endpointScale = compositor ? ScaleFactor : 1;
    if (CopiedBitmapEndpointScale != endpointScale)
    {
        glDeleteTextures(2, CopiedBitmapEndpointTex);
        std::fill(std::begin(CopiedBitmapEndpointTex), std::end(CopiedBitmapEndpointTex), 0);
        CopiedBitmapEndpointScale = endpointScale;
    }
    const auto& record = Parent.CopiedCaptures.Get(CopiedBitmapProof.Slot);
    const auto& product = Parent.CopiedCaptureProducts[CopiedBitmapProof.Slot];
    bool screenSwap;
    if (record.Generation != CopiedBitmapProof.Generation || !product.Texture ||
        !Parent.GetFinalPassScreenSwapForRange(0, 192, screenSwap) ||
        CopiedBitmapPresentation != CopiedBitmapPresentationState()) return false;
    for (int layer = 0; layer < 4; ++layer)
        if (layer != CopiedBitmapLayer && (LayerEnable & (1u << layer)) &&
            BGLayerArtworkGeneration[layer] != CopiedBitmapOtherSources[layer]) return false;

    if (ScaleFactor == 1)
    {
        // Native pixels need no replacement, but the same row proof can select
        // their retained expanded scenery during the final presentation pass.
        CopiedBitmapAppliedGeneration = record.Generation;
        CopiedBitmapAppliedEvent = product.EventSerial;
        CopiedBitmapAppliedBank = product.Bank;
        return true;
    }

    const auto allocate = [](GLuint& texture, int scale) {
        if (texture) return true;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glDefaultTexParams(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256 * scale, 192 * scale,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        GLint width = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
        if (width == 256 * scale) return true;
        glDeleteTextures(1, &texture);
        texture = 0;
        return false;
    };
    for (auto& texture : CopiedBitmapEndpointTex)
        if (!allocate(texture, endpointScale)) return false;
    if (physicalNative && !allocate(CopiedBitmapNativePresentationTex, 1)) return false;
    // Only the private endpoint passes see a capture layer. Native pixels,
    // VRAM contents, current UI, and the real layer configuration stay intact.
    auto config = LayerConfig;
    config.uBGConfig[CopiedBitmapLayer].Type = 8;
    config.uBGConfig[CopiedBitmapLayer].TileOffset = 0;
    config.uBGConfig[CopiedBitmapLayer].MapOffset = 0;
    glBindBuffer(GL_UNIFORM_BUFFER, LayerConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(config), &config);
    const GLuint capture128[] = {NativeOverlayBlackCapture128Tex, NativeOverlayWhiteCapture128Tex};
    const GLuint capture256[] = {NativeOverlayBlackCapture256Tex, NativeOverlayWhiteCapture256Tex};
    for (int endpoint = 0; endpoint < 2; ++endpoint)
    {
        if (compositor)
        {
            glBindFramebuffer(GL_FRAMEBUFFER, NativeExactFinalFB);
            glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CopiedBitmapEndpointTex[endpoint], 0);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            RenderCompositorPass(NativeExactFinalFB, OBJLayerTex, ScreenW, ScreenH, 0, 192,
                ScaleFactor, WholeSceneHighResLayerFilterMode(), WholeSceneHighResLayerFilterNoWrap(),
                false, false, 0, 0, false, false, capture128[endpoint], capture256[endpoint]);
            glBindFramebuffer(GL_FRAMEBUFFER, NativeExactFinalFB);
            glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeExactFinalTex, 0);
        }
        else
            RenderNativeExactFinalToTexture(CopiedBitmapEndpointTex[endpoint], 0, 192, false, 0, 0, false,
                                            capture128[endpoint], capture256[endpoint]);
    }
    GLuint black = CopiedBitmapEndpointTex[0], white = CopiedBitmapEndpointTex[1];
    if (presentation == CopiedBitmapPresentation::UpscaledNative)
    {
        RenderNativeFinalUpscaleToTexture(black, UpscaledExactFinalTex);
        RenderNativeFinalUpscaleToTexture(white, UpscaledCoverageTex);
        black = UpscaledExactFinalTex;
        white = UpscaledCoverageTex;
    }
    // Physical postprocessing consumes this private native presentation once.
    // Other modes retain the captured 3D resolution beneath their normal 2D UI.
    RenderOverlayComposite(black, white, product.Texture,
                            false, 0, 0, 0, 0, false, 0,
                            physicalNative ? CopiedBitmapNativePresentationTex : OutputTex, false,
                            0, 0, 192, true, false, 0, 0, 0, OverlayOperator::BlackWhite,
                            physicalNative ? 1 : ScaleFactor, WholeSceneScaleRequested);
    CopiedBitmapNativePresentationValid = physicalNative;
    glBindBuffer(GL_UNIFORM_BUFFER, LayerConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(LayerConfig), &LayerConfig);
    CopiedBitmapAppliedGeneration = record.Generation;
    CopiedBitmapAppliedEvent = product.EventSerial;
    CopiedBitmapAppliedBank = product.Bank;
    if (presentation == CopiedBitmapPresentation::UpscaledNative &&
        WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
    {
        // The copy overlay uses the shared upscale scratch, not native authority.
        // Restore native-reference previews for later debug consumers.
        RenderNativeFinalUpscaleToTexture(NativeExactFinalTex, UpscaledExactFinalTex);
        RenderNativeFinalUpscaleToTexture(NativeOutputTex, UpscaledCoverageTex);
    }

    return true;
}


bool GLRenderer2D::EnsureBitmapRowTargets()
{
    if (BitmapRowFB) return true;
    if (!BitmapRowScanlines) BitmapRowScanlines = std::make_unique<sScanlineConfig>();
    glGenTextures(1, &BitmapRowVRAMTex);
    glBindTexture(GL_TEXTURE_2D, BitmapRowVRAMTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8UI, 1024, 128, 0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, nullptr);
    glGenTextures(1, &BitmapRowColorTex);
    glBindTexture(GL_TEXTURE_2D, BitmapRowColorTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &BitmapRowFB);
    glBindFramebuffer(GL_FRAMEBUFFER, BitmapRowFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, BitmapRowColorTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
        return true;
    glDeleteFramebuffers(1, &BitmapRowFB); BitmapRowFB = 0;
    glDeleteTextures(1, &BitmapRowVRAMTex); BitmapRowVRAMTex = 0;
    glDeleteTextures(1, &BitmapRowColorTex); BitmapRowColorTex = 0;
    return false;
}

int GLRenderer2D::BitmapRowSource(int layer, int line) const
{
    if (layer < 2 || layer > 3 || line < 0 || line >= 192 ||
        !GPU.ScreensEnabled || !IsScreenOn() ||
        !(GPU2D.LayerEnable & (1u << layer))) return -1;
    const auto& cfg = LayerConfig.uBGConfig[layer];
    if (cfg.PalOffset) return -1;
    const int rot = layer - 2;
    const BitmapRowSampling sampling{cfg.Type, cfg.Size[0], cfg.Size[1], cfg.MapOffset,
        GPU2D.BGXRefInternal[rot], GPU2D.BGYRefInternal[rot],
        GPU2D.BGRotA[rot], GPU2D.BGRotB[rot], GPU2D.BGRotC[rot], GPU2D.BGRotD[rot],
        (GPU2D.BGCnt[layer] & (1u << 6)) != 0};
    return BitmapRowSourceAddress(sampling, GPU2D.Num ? 128 * 1024 : 512 * 1024);
}

bool GLRenderer2D::CanContinueBitmapRows(const u8* vram, u32 mask) const
{
    const int sourceAddress = BitmapRowSource(BitmapRowLayer, BitmapRowEnd);
    const u32 stride = BitmapRowLayer >= 0 && LayerConfig.uBGConfig[BitmapRowLayer].Type == 5 ? 512 : 256;
    const u32* mapping = GPU2D.Num ? GPU.VRAMMap_BBG : GPU.VRAMMap_ABG;
    const size_t mappingSize = GPU2D.Num ? sizeof(GPU.VRAMMap_BBG) : sizeof(GPU.VRAMMap_ABG);
    if (!vram || sourceAddress < 0 || static_cast<u32>(sourceAddress) + stride > mask + 1 ||
        std::memcmp(BitmapRowMapping, mapping, mappingSize) ||
        // A change since the previous frame has no earlier rows to flush.
        // Preserve the barrier once this frame's stream has started.
        (BitmapRowEnd != 0 && Parent.NeedPartialRender) ||
        (GPU2D.Num == 0 && GPU.CaptureEnable)) return false;
    for (int layer = 0; layer < 4; ++layer)
    {
        if (layer == BitmapRowLayer || !(LayerEnable & (1u << layer))) continue;
        const auto& cfg = LayerConfig.uBGConfig[layer];
        // Live 3D is stable until Start/Restart3DRendering, which flushes any
        // retained rows before replacing the texture. OBJ artwork/configuration
        // changes already force the ordinary boundary through SpriteDirty.
        if (GPU2D.Num == 0 && layer == 0 && cfg.Type == 6) continue;
        const GLBGArtworkCache::Config source{cfg.Size[0], cfg.Size[1], cfg.Type,
            cfg.PalOffset, cfg.TileOffset, cfg.MapOffset, cfg.Clamp};
        if (NativeBGPrerenderTexture[layer] != BGLayerTex[layer] ||
            !BGArtworkCache[layer].MatchesCurrent(source, vram, mask + 1,
                UploadedBGPalette, std::size(UploadedBGPalette))) {
                return false;
            }
    }
    return true;
}

void GLRenderer2D::CaptureBitmapRow(int line, const u8* vram, u32 mask)
{
    if (line == 0)
    {
        if (!vram ||
            ((DispCnt >> 16) & (GPU2D.Num ? 1u : 3u)) != 1 ||
            WholeSceneHighResLayerFilterMode() != 0 ||
            (GPU2D.Num == 0 && GPU.CaptureEnable)) return;
        for (int layer = 2; layer < 4; ++layer)
        {
            if (BitmapRowSource(layer, line) < 0) continue;
            BitmapRowLayer = layer;
            const u32* mapping = GPU2D.Num ? GPU.VRAMMap_BBG : GPU.VRAMMap_ABG;
            const size_t mappingSize = GPU2D.Num ? sizeof(GPU.VRAMMap_BBG) : sizeof(GPU.VRAMMap_ABG);
            std::memcpy(BitmapRowMapping, mapping, mappingSize);
            if (!CanContinueBitmapRows(vram, mask))
            {
                BitmapRowLayer = -1;
                continue;
            }
            const auto plan = BuildWholeSceneOutputPlan(0, 1, BuildWholeScenePathDecisionInputs(0, 1));
            if (!CanStageBitmapRows(plan.SelectedPath, WholeSceneHighResLayerFilterMode()))
            { BitmapRowLayer = -1; return; }
            BitmapRowStride = LayerConfig.uBGConfig[layer].Type == 5 ? 512 : 256;
            BitmapRowBytes.resize(128 * 1024);
            BitmapRowCandidate = true;
            break;
        }
    }
    if (!BitmapRowCandidate || BitmapRowEnd != line) return;
    const int source = BitmapRowSource(BitmapRowLayer, line);
    if (source < 0 || static_cast<u32>(source) > mask + 1 - BitmapRowStride)
    {
        // Continuation validates this before suppressing any boundary.
        BitmapRowCandidate = false;
        return;
    }
    std::memcpy(BitmapRowBytes.data() + line * BitmapRowStride, vram + source, BitmapRowStride);
    std::copy(std::begin(BGLayerSourceGeneration), std::end(BGLayerSourceGeneration), BitmapRowGenerations[line]);
    BitmapRowEnd = line + 1;
}

void GLRenderer2D::PrepareBitmapRowRender(int end)
{
    if (!BitmapRowDeferred || BitmapRowEnd <= LastLine || BitmapRowEnd != end) return;
    auto config = LayerConfig;
    config.uBGConfig[BitmapRowLayer].MapOffset = 0;
    glBindBuffer(GL_UNIFORM_BUFFER, LayerConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(config), &config);
    glBindBufferBase(GL_UNIFORM_BUFFER, 20, LayerConfigUBO);
    glUseProgram(LayerPreShader);
    glUniform1i(LayerPreCurBGULoc, BitmapRowLayer);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, BitmapRowVRAMTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1024,
        (end * BitmapRowStride + 1023) / 1024, GL_RED_INTEGER, GL_UNSIGNED_BYTE, BitmapRowBytes.data());
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, PalTex_BG);
    glBindFramebuffer(GL_FRAMEBUFFER, BitmapRowFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0, 0, 256, 256);
    glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_BLEND);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, LastLine, 256, end - LastLine);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisable(GL_SCISSOR_TEST);
    glBindBuffer(GL_UNIFORM_BUFFER, LayerConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(LayerConfig), &LayerConfig);
    // Restore the ordinary current-source product for debug/source consumers.
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, VRAMTex_BG);
    PrerenderLayer(BitmapRowLayer, true, false);
    BitmapRowRendering = true;
}

void GLRenderer2D::FlushBitmapRowsBeforeGap(int nextLine)
{
    if (!BitmapRowCandidate || !BitmapRowDeferred || BitmapRowEnd == nextLine)
        return;
    // VCOUNT writes can suppress or skip draw callbacks. Finish the rows that
    // were actually retained before the ordinary path handles the remainder.
    if (BitmapRowEnd > LastLine)
    {
        PrepareBitmapRowRender(BitmapRowEnd);
        DoRenderSprites(BitmapRowEnd);
        CountWholeScenePartialComposite(LastLine, BitmapRowEnd);
        RenderScreen(LastLine, BitmapRowEnd);
        LastLine = BitmapRowEnd;
        BitmapRowRendering = false;
        UploadCompositorScanlines(0, BitmapRowEnd);
    }
    BitmapRowCandidate = false;
}

void GLRenderer2D::UploadCompositorScanlines(int first, int end)
{
    glBindBuffer(GL_UNIFORM_BUFFER, ScanlineConfigUBO);
    if (!BitmapRowRendering)
    {
        glBufferSubData(GL_UNIFORM_BUFFER, first * sizeof(sScanlineConfig::sScanline),
            (end-first) * sizeof(sScanlineConfig::sScanline), &ScanlineConfig.uScanline[first]);
        return;
    }
    auto& rows = *BitmapRowScanlines;
    for (int y = first; y < end; ++y)
    {
        rows.uScanline[y] = ScanlineConfig.uScanline[y];
        rows.uScanline[y].BGOffset[BitmapRowLayer][1] = y * 256 +
            (rows.uScanline[y].BGOffset[BitmapRowLayer][1] & 255);
    }
    glBufferSubData(GL_UNIFORM_BUFFER, first * sizeof(sScanlineConfig::sScanline),
        (end-first) * sizeof(sScanlineConfig::sScanline), &rows.uScanline[first]);
}

void GLRenderer2D::DrawScanline(u32 line)
{
    if (line == 0) WideCoverUnstableBGMask = 0;
    UpdateAndRender(line);
}

bool GLRenderer2D::HasCaptureOnlyBlend() const
{
    // A partial render may already have displayed or captured part of this engine output.
    if (GPU2D.Num != 0 || !Parent.PhysicalFinalUpscale || !WholeSceneScaleCaptureBacked ||
        !GPU.CaptureEnable || WideMelon::Enabled() ||
        LastLine != 0 || Parent.LastLine != 0 || Parent.LastCapLine != 0)
        return false;

    const u32 display = Parent.DispCntA;
    const u32 capture = Parent.CaptureCnt;
    const auto layout = DisplayCaptureLayout::Decode(capture);
    // The physical LCD reads VRAM. Only capture consumes the composed Engine A image.
    return ((display >> 16) & 3u) == 2 && layout.Height() == 192 &&
           !(capture & ((1u << 24) | (1u << 25))) && DisplayCaptureLayout::BlendsBothSources(capture) &&
           (GPU.VRAMMap_LCDC & (1u << layout.Bank)) &&
           (GPU.VRAMMap_LCDC & (1u << ((display >> 18) & 3u)));
}

void GLRenderer2D::VBlank()
{
    ComposingBlendedCapture = !LegacyFilteredCapture && HasCaptureOnlyBlend();
    FlushBitmapRowsBeforeGap(192);
    if (BitmapRowCandidate) PrepareBitmapRowRender(192);
    BitmapRowCandidate = false;
    WholeSceneScaleState = ClassifyWholeSceneScalePath();
    RecordWholeSceneNativeProductEligibility(WholeSceneScaleState);
    UpdateWholeSceneCaptureBackedHandoffGuard();

    auto phaseStart = std::chrono::steady_clock::now();
    DoRenderSprites(192);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.VBlankSpriteRender, ElapsedUS(phaseStart));

    phaseStart = std::chrono::steady_clock::now();
    const bool opaqueMovie = Parent.Movies && !LastLine && !BitmapRowRendering &&
        Parent.PrepareOpaqueMovie(*this);
    if (!opaqueMovie) RenderScreen(LastLine, 192, true);
    if (!opaqueMovie && CanUseWholeSceneScalePath() &&
        !WholeSceneOutputExecutionSuppressesDeferredFinalizer(WholeScenePlan))
    {
        RenderScreenWholeSceneFinalizeFullFrame();
    }
    if (BitmapRowRendering)
    {
        BitmapRowRendering = false;
        UploadCompositorScanlines(0, 192);
    }
    if (!opaqueMovie && RenderCopiedCaptureOverlay() && !GPU2D.Num)
        Parent.ShadedCompositeReady = false; // The overlay replaced the ordinary pass.
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.VBlankComposite, ElapsedUS(phaseStart));

    LastSpriteLine = 0;
    LastLine = 0;
    ComposingBlendedCapture = false;
}

void GLRenderer2D::VBlankEnd()
{
}


void GLRenderer2D::UpdateScanlineConfig(int line)
{
    auto& cfg = ScanlineConfig.uScanline[line];

    // update BG layer coordinates
    // Y coordinates are adjusted to account for vertical mosaic
    // horizontal mosaic will be done during compositing

    u32 bgmode = DispCnt & 0x7;
    bool xmosaic = (GPU2D.BGMosaicSize[0] > 0);

    if (DispCnt & (1<<3))
    {
        // 3D layer
        int xpos = GPU.GPU3D.GetRenderXPos() & 0x1FF;
        cfg.BGOffset[0][0] = xpos - ((xpos & 0x100) << 1);
        cfg.BGOffset[0][1] = line;
        cfg.BGMosaicEnable[0] = false;
    }
    else
    {
        // text layer
        cfg.BGOffset[0][0] = GPU2D.BGXPos[0];
        if (GPU2D.BGCnt[0] & (1<<6))
        {
            cfg.BGOffset[0][1] = GPU2D.BGYPos[0] + GPU2D.BGMosaicLine;
            cfg.BGMosaicEnable[0] = xmosaic;
        }
        else
        {
            cfg.BGOffset[0][1] = GPU2D.BGYPos[0] + line;
            cfg.BGMosaicEnable[0] = false;
        }
    }

    // always a text layer
    cfg.BGOffset[1][0] = GPU2D.BGXPos[1];
    if (GPU2D.BGCnt[1] & (1<<6))
    {
        cfg.BGOffset[1][1] = GPU2D.BGYPos[1] + GPU2D.BGMosaicLine;
        cfg.BGMosaicEnable[1] = xmosaic;
    }
    else
    {
        cfg.BGOffset[1][1] = GPU2D.BGYPos[1] + line;
        cfg.BGMosaicEnable[1] = false;
    }

    if ((bgmode == 2) || (bgmode >= 4 && bgmode <= 6))
    {
        // rotscale layer
        cfg.BGOffset[2][0] = GPU2D.BGXRefInternal[0];
        cfg.BGOffset[2][1] = GPU2D.BGYRefInternal[0];
        cfg.BGRotscale[0][0] = GPU2D.BGRotA[0];
        cfg.BGRotscale[0][1] = GPU2D.BGRotB[0];
        cfg.BGRotscale[0][2] = GPU2D.BGRotC[0];
        cfg.BGRotscale[0][3] = GPU2D.BGRotD[0];
    }
    else
    {
        // text layer
        cfg.BGOffset[2][0] = GPU2D.BGXPos[2];
        if (GPU2D.BGCnt[2] & (1<<6))
            cfg.BGOffset[2][1] = GPU2D.BGYPos[2] + GPU2D.BGMosaicLine;
        else
            cfg.BGOffset[2][1] = GPU2D.BGYPos[2] + line;
    }

    if (GPU2D.BGCnt[2] & (1<<6))
        cfg.BGMosaicEnable[2] = xmosaic;
    else
        cfg.BGMosaicEnable[2] = false;

    if (bgmode >= 1 && bgmode <= 5)
    {
        // rotscale layer
        cfg.BGOffset[3][0] = GPU2D.BGXRefInternal[1];
        cfg.BGOffset[3][1] = GPU2D.BGYRefInternal[1];
        cfg.BGRotscale[1][0] = GPU2D.BGRotA[1];
        cfg.BGRotscale[1][1] = GPU2D.BGRotB[1];
        cfg.BGRotscale[1][2] = GPU2D.BGRotC[1];
        cfg.BGRotscale[1][3] = GPU2D.BGRotD[1];
    }
    else
    {
        // text layer
        cfg.BGOffset[3][0] = GPU2D.BGXPos[3];
        if (GPU2D.BGCnt[3] & (1<<6))
            cfg.BGOffset[3][1] = GPU2D.BGYPos[3] + GPU2D.BGMosaicLine;
        else
            cfg.BGOffset[3][1] = GPU2D.BGYPos[3] + line;
    }

    if (GPU2D.BGCnt[3] & (1<<6))
        cfg.BGMosaicEnable[3] = xmosaic;
    else
        cfg.BGMosaicEnable[3] = false;

    u16* pal = (u16*)&GPU.Palette[GPU2D.Num ? 0x400 : 0];
    cfg.BackColor = pal[0];

    // mosaic

    cfg.MosaicSize[0] = GPU2D.BGMosaicSize[0];
    cfg.MosaicSize[1] = GPU2D.BGMosaicSize[1];
    cfg.MosaicSize[2] = GPU2D.OBJMosaicSize[0];
    cfg.MosaicSize[3] = GPU2D.OBJMosaicSize[1];

    // windows

    const auto windowLatch = LatchWindowScanline(cfg,GPU2D,WideOBJWindowProofBits);
    GPU2D.Win0Active=windowLatch[0];GPU2D.Win1Active=windowLatch[1];
    if (!GPU2D.Num && (DispCnt&8) && WideMelon::ExtendWindows && WideMelon::Width()>256)
    {
        // The sprite texture upload follows this latch. Use current guest OAM
        // when it changed before this line, including its geometry proof.
        const auto* oam=reinterpret_cast<const u16*>(GPU.OAM);
        auto window=cfg;
        if ((cfg.OBJWindowEnabled&1) && (GPU.OAMDirty&1))
            window.OBJWindowEnabled=1u|WideOBJWindowProof(oam);
        BannerPermissions[line]=WideBannerPermissions(window,line,[&](int x,int y){
            return WideOBJWindowAtPixel(GPU,GPU2D,oam,x,y);
        });
    }

    for (int layer = 0; layer < 4; layer++)
    {
        cfg.BGPrio[layer] = LayerEnable & (1 << layer)
            ? static_cast<u32>(BGCnt[layer] & 0x3)
            : 0xFFFFFFFFu;
    }
    cfg.EnableOBJ = !!(LayerEnable & (1 << 4));
    cfg.Enable3D = !!(DispCnt & (1 << 3));
    cfg.BlendCnt = BlendCnt;
    cfg.BlendEffect = (BlendCnt >> 6) & 0x3;
    cfg.BlendCoef[0] = EVA;
    cfg.BlendCoef[1] = EVB;
    cfg.BlendCoef[2] = EVY;
    cfg.BlendCoef[3] = 0;
    LatchAffineScanlinePresentation(line);
};

void GLRenderer2D::LatchAffineScanlinePresentation(int line)
{
    auto& current = ScanlineConfig.uScanline[line];
    for (int layer = 2; layer < 4; ++layer)
    {
        current.BGOffset[layer][2] = 0;
        current.BGOffset[layer][3] = 0;
    }

    const auto previous = PreviousAffineScanline;
    PreviousAffineScanline.Line = -2;
    const u32 displayMode = (DispCnt >> 16) & (GPU2D.Num ? 1u : 3u);
    const bool windowed = (DispCnt & 0xe000u) != 0;
    if (ScaleFactor <= 1 || !WholeSceneScaleHybridStrictAffineHighRes ||
        CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        GPU.VCount != line || !UnitEnabled || ForcedBlank || !GPU.ScreensEnabled ||
        displayMode != 1 || GPU.CaptureEnable ||
        (windowed && (DispCnt & 8u)))
        return;

    const u16 brightness = GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
    PreviousAffineScanline = {line, DispCnt, {BGCnt[2], BGCnt[3]}, GPU.ScreenSwap, brightness};
    if (line == 0 || previous.Line != line - 1 || previous.Display != DispCnt ||
        previous.ScreenSwap != GPU.ScreenSwap)
        return;

    auto& before = ScanlineConfig.uScanline[line - 1];
    if (before.BlendCnt != current.BlendCnt || before.EnableOBJ != current.EnableOBJ ||
        !std::equal(std::begin(before.BGPrio), std::end(before.BGPrio), std::begin(current.BGPrio)))
        return;
    if (windowed && (before.WinRegs != current.WinRegs || before.WinMask != current.WinMask ||
        previous.MasterBrightness != brightness ||
        !std::equal(std::begin(before.BlendCoef), std::end(before.BlendCoef), std::begin(current.BlendCoef))))
        return;
    const bool changedWindow = windowed &&
        !std::equal(std::begin(before.WinPos), std::end(before.WinPos), std::begin(current.WinPos));

    for (int layer = 2; layer < 4; ++layer)
    {
        const int affine = layer - 2;
        const int type = LayerConfig.uBGConfig[layer].Type;
        if (type < 2 || type > (windowed ? 5u : 3u) || current.BGPrio[layer] >= 4 ||
            (BGCnt[layer] & (1u << 6)) || previous.Control[affine] != BGCnt[layer])
            continue;

        const auto& a = before.BGRotscale[affine];
        const auto& b = current.BGRotscale[affine];
        auto& from = before.BGOffset[layer];
        const auto& to = current.BGOffset[layer];
        // Only the coordinates come from the following row. This row keeps
        // its own source, palette and blend factors in the compositor.
        const auto steps = ChooseAffineScanlinePresentation(
            {from[0], from[1], a[0], a[2], a[1], a[3]},
            {to[0], to[1], b[0], b[2], b[1], b[3]});
        if (steps)
        {
            // Both paths can use the coordinate step. Only the native
            // filter input requires identical window state across the pair.
            from[2] = windowed && !changedWindow ? s32(u32(steps->X) | 0x80000000u) : steps->X;
            from[3] = steps->Y;
        }
    }
}

void GLRenderer2D::BuildWideCoverPolicies(int ystart, int yend, u32 (&policies)[192][2],
                                         u32 (*verticalPolicies)[2], WidePatternRows* patterns) const
{
    u8* vram;
    u32 mask;
    GPU2D.GetBGVRAM(vram, mask);
    int captureInfo[32];
    GPU2D.GetCaptureInfo_BG(captureInfo);
    WideTextCoverSource sources[4]{};
    u32 multicolor=0;
    for (int layer = 1; layer < 4; ++layer)
    {
        const auto& cfg = LayerConfig.uBGConfig[layer];
        if (!(LayerEnable & (1u << layer)) || (WideCoverUnstableBGMask & (1u << layer)) ||
            cfg.Type > 1 || cfg.PalOffset ||
            (GPU2D.BGCnt[layer] & (1 << 6))) continue;
        // Capture-backed bytes need their own provenance, not a colour proof
        // over a possibly deferred CPU copy of VRAM.
        bool captured = false;
        const auto& ranges = BGVRAMRange[layer];
        for (int r = 0; r < 4; r += 2)
            if (ranges[r] != 0xFFFFFFFFu)
                for (u32 b = ranges[r] >> 14; b < (ranges[r] + ranges[r + 1] + 0x3FFF) >> 14; ++b)
                    captured |= captureInfo[b & (GPU2D.Num ? 7 : 31)] >= 0;
        if (captured) continue;
        const WideTextCoverSource source {vram, mask, &GPU.Palette[GPU2D.Num ? 0x400 : 0],
            cfg.Size[0], cfg.Size[1], cfg.MapOffset, cfg.TileOffset, cfg.Type == 1};
        u32 color = 0;
        if (!source.UniformColor(color)) color = WideTextCoverSource::Transparent;
        sources[layer]=source;
        if (color==WideTextCoverSource::Transparent) multicolor |= 1u<<layer;
        BuildWideTextCoverPolicies(source,ScanlineConfig.uScanline,layer,color,ystart,yend,policies,verticalPolicies,
            [&](int x,int y,bool nativePixel)
            {
                for (int i = 0; i < NumSprites; ++i)
                {
                    const auto& sprite = SpriteConfig.uOAM[i];
                    if (WideCoverSpriteOverlaps(sprite.Position[0],sprite.Position[1],
                        sprite.BoundSize[0],sprite.BoundSize[1],x,y))
                        return !nativePixel || WideCoverOBJAtPixel(GPU,GPU2D,OAM,x,y);
                }
                return false;
            });
    }
    if (patterns)
        for (int bg=1;bg<4;++bg)
            if (multicolor&(1u<<bg))
                BuildWidePatternBands(sources,ScanlineConfig.uScanline,bg,BannerPermissions,ystart,yend,*patterns);
}

void GLRenderer2D::UpdateLayerConfig()
{
    // determine which parts of VRAM were used for captures
    int capturemask = GPU2D.Num ? 0x7 : 0x1F;
    int captureinfo[32];
    GPU2D.GetCaptureInfo_BG(captureinfo);

    u32 tilebase, mapbase;
    if (!GPU2D.Num)
    {
        tilebase = ((GPU2D.DispCnt >> 24) & 0x7) << 16;
        mapbase = ((GPU2D.DispCnt >> 27) & 0x7) << 16;
    }
    else
    {
        tilebase = 0;
        mapbase = 0;
    }

    int layertype[4] = {1, 1, 0, 0};
    switch (GPU2D.DispCnt & 0x7)
    {
        case 0: layertype[2] = 1; layertype[3] = 1; break;
        case 1: layertype[2] = 1; layertype[3] = 2; break;
        case 2: layertype[2] = 2; layertype[3] = 2; break;
        case 3: layertype[2] = 1; layertype[3] = 3; break;
        case 4: layertype[2] = 2; layertype[3] = 3; break;
        case 5: layertype[2] = 3; layertype[3] = 3; break;
        case 6: layertype[0] = 0; layertype[1] = 0;
                layertype[2] = 4; layertype[3] = 0; break;
        case 7: layertype[2] = 0; layertype[3] = 0; break;
    }

    for (int layer = 0; layer < 4; layer++)
    {
        int type = layertype[layer];
        if (!type)
            continue;

        u16 bgcnt = GPU2D.BGCnt[layer];
        auto& cfg = LayerConfig.uBGConfig[layer];

        cfg.TileOffset = tilebase + (((bgcnt >> 2) & 0xF) << 14);
        cfg.MapOffset = mapbase + (((bgcnt >> 8) & 0x1F) << 11);
        cfg.PalOffset = 0;

        BGVRAMRange[layer][0] = cfg.TileOffset;
        BGVRAMRange[layer][2] = cfg.MapOffset;

        if ((layer == 0) && (GPU2D.DispCnt & (1<<3)))
        {
            // 3D layer

            cfg.Size[0] = 256; cfg.Size[1] = 192;
            cfg.Type = 6;
            cfg.Clamp = 1;

            BGVRAMRange[layer][0] = 0xFFFFFFFF;
            BGVRAMRange[layer][1] = 0xFFFFFFFF;
            BGVRAMRange[layer][2] = 0xFFFFFFFF;
            BGVRAMRange[layer][3] = 0xFFFFFFFF;
        }
        else if (type == 1)
        {
            // text layer

            u32 tilesz, mapsz;
            switch (bgcnt >> 14)
            {
                case 0: cfg.Size[0] = 256; cfg.Size[1] = 256; mapsz = 0x800; break;
                case 1: cfg.Size[0] = 512; cfg.Size[1] = 256; mapsz = 0x1000; break;
                case 2: cfg.Size[0] = 256; cfg.Size[1] = 512; mapsz = 0x1000; break;
                case 3: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x2000; break;
            }

            if (bgcnt & (1<<7))
            {
                // 256-color
                cfg.Type = 1;
                if (DispCnt & (1<<30))
                {
                    // extended palette
                    int paloff = layer;
                    if ((layer < 2) && (bgcnt & (1<<13)))
                        paloff += 2;
                    cfg.PalOffset = 1 + (16 * paloff);
                }

                tilesz = 0x10000;
            }
            else
            {
                // 16-color
                cfg.Type = 0;

                tilesz = 0x8000;
            }

            cfg.Clamp = 0;

            int n = BGBaseIndex[0][bgcnt >> 14] + layer;
            BGLayerTex[layer] = AllBGLayerTex[n];
            BGLayerMetaTex[layer] = AllBGLayerMetaTex[n];
            BGLayerFB[layer] = AllBGLayerFB[n];

            BGVRAMRange[layer][1] = tilesz;
            BGVRAMRange[layer][3] = mapsz;
        }
        else if (type == 2)
        {
            // affine layer

            u32 mapsz;
            switch (bgcnt >> 14)
            {
                case 0: cfg.Size[0] = 128; cfg.Size[1] = 128; mapsz = 0x100; break;
                case 1: cfg.Size[0] = 256; cfg.Size[1] = 256; mapsz = 0x400; break;
                case 2: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x1000; break;
                case 3: cfg.Size[0] = 1024; cfg.Size[1] = 1024; mapsz = 0x4000; break;
            }

            cfg.Type = 2;
            cfg.Clamp = !(bgcnt & (1<<13));

            int n = BGBaseIndex[1][bgcnt >> 14] + layer - 2;
            BGLayerTex[layer] = AllBGLayerTex[n];
            BGLayerMetaTex[layer] = AllBGLayerMetaTex[n];
            BGLayerFB[layer] = AllBGLayerFB[n];

            BGVRAMRange[layer][1] = 0x4000;
            BGVRAMRange[layer][3] = mapsz;
        }
        else if (type == 3)
        {
            // extended layer

            if (bgcnt & (1<<7))
            {
                // bitmap modes

                u32 mapsz;
                switch (bgcnt >> 14)
                {
                    case 0: cfg.Size[0] = 128; cfg.Size[1] = 128; mapsz = 0x4000; break;
                    case 1: cfg.Size[0] = 256; cfg.Size[1] = 256; mapsz = 0x10000; break;
                    case 2: cfg.Size[0] = 512; cfg.Size[1] = 256; mapsz = 0x20000; break;
                    case 3: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x40000; break;
                }

                u32 tileoffset = 0;
                u32 mapoffset = ((bgcnt >> 8) & 0x1F) << 14;

                BGVRAMRange[layer][0] = 0xFFFFFFFF;
                BGVRAMRange[layer][1] = 0xFFFFFFFF;
                BGVRAMRange[layer][2] = mapoffset;

                if (bgcnt & (1<<2))
                {
                    mapsz <<= 1;

                    int capblock = -1;
                    if ((cfg.Size[0] == 128) || (cfg.Size[0] == 256))
                    {
                        // if this is a direct color bitmap, and the width is 128 or 256
                        // then it might be a display capture
                        u32 startaddr = mapoffset;
                        u32 endaddr = startaddr + mapsz;

                        startaddr >>= 14;
                        endaddr = (endaddr + 0x3FFF) >> 14;

                        for (u32 b = startaddr; b < endaddr; b++)
                        {
                            int blk = captureinfo[b & capturemask];
                            if (blk == -1) continue;

                            capblock = blk;
                        }
                    }

                    if (capblock != -1)
                    {
                        if (cfg.Size[0] == 128)
                        {
                            cfg.Type = 7;
                            tileoffset = capblock;
                            mapoffset = (mapoffset >> 8) & 0x7F;
                        }
                        else
                        {
                            cfg.Type = 8;
                            tileoffset = capblock >> 2;
                            mapoffset = (mapoffset >> 9) & 0xFF;
                        }
                    }
                    else
                        cfg.Type = 5;
                }
                else
                    cfg.Type = 4;

                // Dirty tracking uses the byte length after accounting for the pixel format.
                BGVRAMRange[layer][3] = mapsz;
                cfg.TileOffset = tileoffset;
                cfg.MapOffset = mapoffset;

                int n = BGBaseIndex[2][bgcnt >> 14] + layer - 2;
                BGLayerTex[layer] = AllBGLayerTex[n];
                BGLayerMetaTex[layer] = AllBGLayerMetaTex[n];
                BGLayerFB[layer] = AllBGLayerFB[n];
            }
            else
            {
                // rotscale w/ tiles

                u32 mapsz;
                switch (bgcnt >> 14)
                {
                    case 0: cfg.Size[0] = 128; cfg.Size[1] = 128; mapsz = 0x200; break;
                    case 1: cfg.Size[0] = 256; cfg.Size[1] = 256; mapsz = 0x800; break;
                    case 2: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x2000; break;
                    case 3: cfg.Size[0] = 1024; cfg.Size[1] = 1024; mapsz = 0x8000; break;
                }

                // this layer type is always 256-color
                cfg.Type = 3;
                if (DispCnt & (1<<30))
                {
                    // extended palette
                    int paloff = layer;
                    if ((layer < 2) && (bgcnt & (1<<13)))
                        paloff += 2;
                    cfg.PalOffset = 1 + (16 * paloff);
                }

                int n = BGBaseIndex[1][bgcnt >> 14] + layer - 2;
                BGLayerTex[layer] = AllBGLayerTex[n];
                BGLayerMetaTex[layer] = AllBGLayerMetaTex[n];
                BGLayerFB[layer] = AllBGLayerFB[n];

                BGVRAMRange[layer][1] = 0x10000;
                BGVRAMRange[layer][3] = mapsz;
            }

            cfg.Clamp = !(bgcnt & (1<<13));
        }
        else //if (type == 4)
        {
            // large layer

            u32 mapsz;
            switch (bgcnt >> 14)
            {
                case 0: cfg.Size[0] = 512; cfg.Size[1] = 1024; mapsz = 0x80000; break;
                case 1: cfg.Size[0] = 1024; cfg.Size[1] = 512; mapsz = 0x80000; break;
                case 2: cfg.Size[0] = 512; cfg.Size[1] = 256; mapsz = 0x20000; break;
                case 3: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x40000; break;
            }

            cfg.Type = 4;
            cfg.TileOffset = 0;
            cfg.MapOffset = 0;
            cfg.Clamp = !(bgcnt & (1<<13));

            int n = BGBaseIndex[3][bgcnt >> 14];
            BGLayerTex[layer] = AllBGLayerTex[n];
            BGLayerMetaTex[layer] = AllBGLayerMetaTex[n];
            BGLayerFB[layer] = AllBGLayerFB[n];

            BGVRAMRange[layer][0] = 0xFFFFFFFF;
            BGVRAMRange[layer][1] = 0xFFFFFFFF;
            BGVRAMRange[layer][3] = mapsz;
        }
    }

    glBindBuffer(GL_UNIFORM_BUFFER, LayerConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(LayerConfig), &LayerConfig);
}

void GLRenderer2D::UpdateOAM(const u16* oam)
{
    NumSprites = 0;
    SpriteUseMosaic = false;
    auto& cfg = SpriteConfig;

    // determine which parts of VRAM were used for captures
    int capturemask = GPU2D.Num ? 0x7 : 0xF;
    int captureinfo[16];
    GPU2D.GetCaptureInfo_OBJ(captureinfo);

    for (int i = 0; i < 32; i++)
    {
        const auto* rotscale = &oam[(i * 16) + 3];
        auto& rotdst = cfg.uRotscale[i];

        rotdst[0] = s16(rotscale[0]);
        rotdst[1] = s16(rotscale[4]);
        rotdst[2] = s16(rotscale[8]);
        rotdst[3] = s16(rotscale[12]);
    }

    for (int sprnum = 0; sprnum < 128; sprnum++)
    {
        const u16* attrib = &oam[sprnum * 4];

        u32 sprtype = (attrib[0] >> 8) & 0x3;
        if (sprtype == 2) // sprite disabled
            continue;

        // note on sprite position:
        // X > 255 is interpreted as negative (-256..-1)
        // Y > 127 is interpreted as both positive (128..255) and negative (-128..-1)

        s32 xpos = (s32)(attrib[1] << 23) >> 23;
        s32 ypos = (s32)(attrib[0] << 24) >> 24;

        const auto geometry = OBJGeometry::Decode(attrib[0], attrib[1]);
        s32 width = geometry.Width, height = geometry.Height;
        s32 boundwidth = geometry.BoundWidth, boundheight = geometry.BoundHeight;

        if (xpos <= -boundwidth)
            continue;

        if (ypos + boundheight <= 0 && (ypos & 255) >= 192)
            continue;

        u32 sprmode = (attrib[0] >> 10) & 0x3;
        if (sprmode == 3)
        {
            if ((GPU2D.DispCnt & 0x60) == 0x60)
                continue;
            if ((attrib[2] >> 12) == 0)
                continue;
        }

        if (NumSprites >= 128)
        {
            Log(LogLevel::Error, "GPU2D_OpenGL: SPRITE BUFFER IS FULL!!!!!\n");
            break;
        }

        // add this sprite to the OAM array

        auto& sprcfg = cfg.uOAM[NumSprites];
        SpriteOAMIndex[NumSprites] = sprnum;

        sprcfg.Position[0] = (u32)xpos;
        sprcfg.Position[1] = (u32)ypos;
        sprcfg.Size[0] = width;
        sprcfg.Size[1] = height;
        sprcfg.BoundSize[0] = boundwidth;
        sprcfg.BoundSize[1] = boundheight;

        if (sprtype & 1)
        {
            sprcfg.Flip[0] = 0;
            sprcfg.Flip[1] = 0;
            sprcfg.Rotscale = (attrib[1] >> 9) & 0x1F;
        }
        else
        {
            sprcfg.Flip[0] = !!(attrib[1] & (1<<12));
            sprcfg.Flip[1] = !!(attrib[1] & (1<<13));
            sprcfg.Rotscale = (u32)-1;
        }

        sprcfg.OBJMode = sprmode;
        sprcfg.Mosaic = !!(attrib[0] & (1<<12)) && (sprmode != 2);
        sprcfg.BGPrio = (attrib[2] >> 10) & 0x3;

        u32 tilenum = attrib[2] & 0x3FF;
        const auto source = OBJSourceLayout::Decode(attrib[0], attrib[1], attrib[2], GPU2D.DispCnt);

        if (sprmode == 3)
        {
            // bitmap sprite

            sprcfg.Type = 2;

            if (GPU2D.DispCnt & (1<<6))
            {
                sprcfg.TileOffset = source.Base;
                sprcfg.TileStride = source.Stride;
            }
            else
            {
                bool is256 = !!(GPU2D.DispCnt & (1<<5));
                int capblock = -1;
                u32 tileoffset = source.Base, tilestride = source.Stride;

                // if this is a direct color bitmap, and the width is 128 or 256
                // then it might be a display capture
                u32 startaddr = tileoffset;
                u32 endaddr = startaddr + (height * tilestride);

                startaddr >>= 14;
                endaddr = (endaddr + 0x3FFF) >> 14;

                for (u32 b = startaddr; b < endaddr; b++)
                {
                    int blk = captureinfo[b & capturemask];
                    if (blk == -1) continue;

                    capblock = blk;
                }

                if (capblock != -1)
                {
                    if (!is256)
                    {
                        sprcfg.Type = 3;
                        tilestride = capblock;
                        tileoffset &= 0x7FFF;
                    }
                    else
                    {
                        sprcfg.Type = 4;
                        tilestride = capblock >> 2;
                        tileoffset &= 0x1FFFF;
                    }
                }

                sprcfg.TileOffset = tileoffset;
                sprcfg.TileStride = tilestride;
            }

            sprcfg.PalOffset = 1 + (attrib[2] >> 12); // alpha
        }
        else
        {
            sprcfg.TileOffset = source.Base;
            sprcfg.TileStride = source.Stride;

            if (attrib[0] & (1<<13))
            {
                // 256-color sprite
                sprcfg.Type = 1;
                if (GPU2D.DispCnt & (1<<31))
                    sprcfg.PalOffset = 1 + (attrib[2] >> 12);
                else
                    sprcfg.PalOffset = 0;
            }
            else
            {
                // 16-color sprite
                sprcfg.Type = 0;
                sprcfg.PalOffset = (attrib[2] >> 12) << 4;
            }
        }

        NumSprites++;

        if (sprcfg.Mosaic && (GPU2D.OBJMosaicSize[0] > 0))
            SpriteUseMosaic = true;
    }

    glBindBuffer(GL_UNIFORM_BUFFER, SpriteConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER,
                    0,
                    offsetof(sSpriteConfig, uOAM) + (NumSprites * sizeof(cfg.uOAM[0])),
                    &cfg);
}

void GLRenderer2D::UpdateCompositorConfig(int ystart, int yend)
{
    // compositor info buffer
    for (int i = 0; i < 4; i++)
        CompositorConfig.uBGPrio[i] = -1;

    for (int layer = 0; layer < 4; layer++)
    {
        if (!(LayerEnable & (1 << layer)))
            continue;

        int prio = BGCnt[layer] & 0x3;
        CompositorConfig.uBGPrio[layer] = prio;
    }

    CompositorConfig.uEnableOBJ = !!(LayerEnable & (1<<4));

    CompositorConfig.uEnable3D = !!(DispCnt & (1<<3));

    const WholeSceneOutputTransform* plannedColorEffect =
        ystart >= 0 && yend > ystart
            ? ResolveWholeSceneOutputTransformForExecution(
                  WholeScenePlan,
                  WholeSceneOutputTransformKind::CompositorColorEffect,
                  ystart,
                  yend)
            : nullptr;
    const u32 plannedBlendMode = plannedColorEffect
        ? (plannedColorEffect->State >> 6) & 0x3u
        : 0;
    const bool strictAffinePlannedBrightness =
        plannedColorEffect &&
        WholeScenePlan.SelectedRepresentation ==
            WholeSceneOutputRepresentationKind::StrictAffineHighRes &&
        (plannedBlendMode == 2 || plannedBlendMode == 3) &&
        (plannedColorEffect->State & 0x3Fu) != 0 &&
        plannedColorEffect->AuxState > 0;
    const bool executePlannedColorEffect =
        plannedColorEffect &&
        plannedColorEffect->State == BlendCnt &&
        plannedColorEffect->AuxState == EVY &&
        (strictAffinePlannedBrightness ||
         ConsumerFullScreenBrightnessColorEffect(
             static_cast<u16>(plannedColorEffect->State),
             static_cast<u8>(plannedColorEffect->AuxState)) != 0);
    const u16 compositorBlendCnt = executePlannedColorEffect
        ? static_cast<u16>(plannedColorEffect->State)
        : BlendCnt;
    const u8 compositorEVY = executePlannedColorEffect
        ? static_cast<u8>(plannedColorEffect->AuxState)
        : EVY;

    CompositorConfig.uBlendCnt = compositorBlendCnt;
    CompositorConfig.uBlendEffect = (compositorBlendCnt >> 6) & 0x3;
    CompositorConfig.uBlendCoef[0] = EVA;
    CompositorConfig.uBlendCoef[1] = EVB;
    CompositorConfig.uBlendCoef[2] = compositorEVY;

    if (executePlannedColorEffect)
    {
        MarkWholeSceneOutputTransformPlanExecuted(
            WholeScenePlan,
            WholeSceneExecutionTrace,
            WholeSceneOutputTransformKind::CompositorColorEffect,
            ystart,
            yend,
            compositorBlendCnt,
            compositorEVY);
    }

    glBindBuffer(GL_UNIFORM_BUFFER, CompositorConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(CompositorConfig), &CompositorConfig);
}


GLRenderer2D::EnhancedOBJSourceKey
GLRenderer2D::BuildEnhancedOBJSourceKey(
    int sprite,
    StrictAffineSourceEnhancementDecision sourceEnhancement) const
{
    EnhancedOBJSourceKey key = {};
    if (sprite < 0 || sprite >= NumSprites)
        return key;

    const auto& source = SpriteConfig.uOAM[sprite];
    // A connected atlas copy contains both members. Artwork revisions come
    // from one increasing serial, so the maximum changes for any changed member.
    key.SourceGeneration = SpriteArtworkGeneration[sprite];
    if (ConnectedOBJSourcePartnerPlusOne[sprite])
        key.SourceGeneration = std::max(key.SourceGeneration,
            SpriteArtworkGeneration[ConnectedOBJSourcePartnerPlusOne[sprite] - 1]);
    key.Type = source.Type;
    key.Width = static_cast<u32>(source.Size[0]);
    key.Height = static_cast<u32>(source.Size[1]);
    key.PalOffset = source.PalOffset;
    key.TileOffset = source.TileOffset;
    key.TileStride = source.TileStride;
    key.Algorithm = static_cast<u32>(WholeSceneScaleAlgorithm);
    const StrictAffineSourceEnhancementDecision effectiveSourceEnhancement =
        sourceEnhancement != StrictAffineSourceEnhancementDecision::Disabled
            ? sourceEnhancement
            : CurrentStrictAffineSourceEnhancementDecision();
    key.SourceEnhancement = static_cast<u32>(effectiveSourceEnhancement);
    key.SourceScale = static_cast<u32>(StrictAffineCachedSourceScale(
        effectiveSourceEnhancement, ScaleFactor));
    // Bump when the isolated padding, color reconstruction or presentation-
    // coverage contract changes. Placement and affine matrices remain absent.
    key.EnhancementVersion = 9 + static_cast<u32>(AffineAlpha);
    if (NNEDI3PremultipliedRGB) key.EnhancementVersion += 16;
    key.ConnectedSourceHash = ConnectedOBJSourceHashes[sprite];
    return key;
}

bool GLRenderer2D::IsEnhancedOBJSourceValid(
    int sprite, const EnhancedOBJSourceKey& key) const
{
    if (sprite < 0 || sprite >= 128)
        return false;
    const u64 bit = 1ull << (sprite & 63);
    return (EnhancedOBJSourceValidMask[sprite >> 6] & bit) != 0 &&
           EnhancedOBJSourceKeys[sprite] == key;
}

void GLRenderer2D::MarkEnhancedOBJSourceValid(
    int sprite, const EnhancedOBJSourceKey& key)
{
    if (sprite < 0 || sprite >= 128)
        return;
    EnhancedOBJSourceKeys[sprite] = key;
    EnhancedOBJSourceValidMask[sprite >> 6] |= 1ull << (sprite & 63);
}

void GLRenderer2D::InvalidateEnhancedOBJSources()
{
    std::fill(std::begin(OpaqueOBJAssemblyValid),std::end(OpaqueOBJAssemblyValid),false);
    EnhancedOBJSourceValidMask[0] = 0;
    EnhancedOBJSourceValidMask[1] = 0;
}

bool GLRenderer2D::EnsureEnhancedOBJTextures(int sourceScale)
{
    if (sourceScale != 2 && sourceScale != 4)
        return false;
    if (EnhancedSpriteSourceScale == static_cast<u32>(sourceScale))
        return true;

    const int atlasWidth = 1024 * sourceScale;
    const int atlasHeight = 512 * sourceScale;
    const int scratchSize = 64 * sourceScale;
    const GLint maxTextureSize = Parent.MaxTextureSize();
    if (atlasWidth > maxTextureSize || atlasHeight > maxTextureSize ||
        scratchSize > maxTextureSize)
    {
        return false;
    }

    glBindTexture(GL_TEXTURE_2D, EnhancedSpriteTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, atlasWidth, atlasHeight, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedSpriteFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedSpriteTex, 0);

    glBindTexture(GL_TEXTURE_2D, EnhancedSpriteScaledRGBTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, scratchSize, scratchSize, 0,
                 GL_RGBA, GL_HALF_FLOAT, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedSpriteScaledRGBFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedSpriteScaledRGBTex, 0);

    glBindTexture(GL_TEXTURE_2D, EnhancedSpriteScaledRGBATex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, scratchSize, scratchSize, 0,
                 GL_RGBA, GL_HALF_FLOAT, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedSpriteScaledRGBAFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedSpriteScaledRGBATex, 0);

    EnhancedSpriteSourceScale = sourceScale;
    InvalidateEnhancedOBJSources();
    return true;
}

bool GLRenderer2D::PrepareOpaqueOBJAssemblies(u32* spriteMask, int* slots,
                                              int ystart, int yend)
{
    // Only normal presentation color uses the assembled sources. Native
    // ownership and special OBJ operations still use the original OAM entries.
    // Check every captured row: a deferred frame need not share VBlank state.
    if ((DispCnt & 0xE000u) != 0 ||
        (CompositorConfig.uBlendEffect == 1 &&
         (CompositorConfig.uBlendCnt & (1u << 4))))
        return false;
    for (int y = ystart; y < yend; y++)
    {
        const auto& row = ScanlineConfig.uScanline[y];
        if (row.WinRegs != 0xFFFFFFFFu ||
            (row.BlendEffect == 1 && (row.BlendCnt & (1u << 4))))
            return false;
    }
    std::fill(slots, slots + 128, -1);
    std::array<ConnectedOBJSourceInput,128> sources;
    for (int i=0;i<NumSprites;i++)
    {
        const auto& s=SpriteConfig.uOAM[i]; auto& out=sources[i];
        out.OAM=SpriteOAMIndex[i]; out.MatrixIndex=int(s.Rotscale);
        out.X=s.Position[0]; out.Y=s.Position[1];
        out.Width=s.Size[0]; out.Height=s.Size[1];
        out.BoundWidth=s.BoundSize[0]; out.BoundHeight=s.BoundSize[1];
        out.Mode=s.OBJMode; out.Type=s.Type; out.Priority=s.BGPrio; out.Mosaic=s.Mosaic;
        if (s.Rotscale<32)
            for (int c=0;c<4;c++) out.Matrix[c]=SpriteConfig.uRotscale[s.Rotscale][c];
        if (!(spriteMask[i>>5] & (1u<<(i&31))) || EnhancedOBJSourceRegions[i][2])
            out.MatrixIndex=-1;
    }
    const auto groups=PlanOpaqueOBJAssemblies(sources.data(),NumSprites);
    if (groups.empty()) return false;
    const auto enhancement=CurrentStrictAffineSourceEnhancementDecision();
    int scale=StrictAffineCachedSourceScale(enhancement,ScaleFactor);
    int width=std::min<int>(16,groups.size())*64*scale;
    int height=((int(groups.size())+15)/16)*64*scale;
    const GLint maxSize = Parent.MaxTextureSize();
    if (width>maxSize || height>maxSize) return false;
    if (!OpaqueOBJAssemblyTex) glGenTextures(1,&OpaqueOBJAssemblyTex);
    if (!OpaqueOBJAssemblyFB) glGenFramebuffers(1,&OpaqueOBJAssemblyFB);
    if (width!=OpaqueOBJAssemblyWidth || height!=OpaqueOBJAssemblyHeight)
    {
        glBindTexture(GL_TEXTURE_2D,OpaqueOBJAssemblyTex);
        glDefaultTexParams(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER,OpaqueOBJAssemblyFB);
        glFramebufferTexture(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,OpaqueOBJAssemblyTex,0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE) return false;
        OpaqueOBJAssemblyWidth=width; OpaqueOBJAssemblyHeight=height;
        std::fill(std::begin(OpaqueOBJAssemblyValid),std::end(OpaqueOBJAssemblyValid),false);
    }
    bool ready=false;
    OpaqueOBJAssemblyDescription = "slot,root_oam,member_oams\n";
    const int model=enhancement==StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources
        ? WholeSceneArtCNNModelIndex() : RendererSettings::GetGLCuNNyModelIndex(WholeSceneScaleAlgorithm);
    for (size_t slot=0;slot<groups.size();slot++)
    {
        const auto& group=groups[slot];
        auto key=BuildEnhancedOBJSourceKey(group.Root,enhancement);
        u64 hash=1469598103934665603ull;
        auto add=[&](u64 v) { hash^=v; hash*=1099511628211ull; };
        add(model); add(static_cast<int>(AffineAlpha));
        add(NNEDI3PremultipliedRGB);
        for (int i:group.Members)
        {
            const auto& s=SpriteConfig.uOAM[i];
            key.SourceGeneration = std::max(key.SourceGeneration, SpriteArtworkGeneration[i]);
            add(SpriteOAMIndex[i]); add(s.Type); add(s.PalOffset); add(s.TileOffset);
            add(s.TileStride); add(s.Size[0]); add(s.Size[1]);
        }
        key.ConnectedSourceHash=hash;
        if (!OpaqueOBJAssemblyValid[slot] || !(OpaqueOBJAssemblyKeys[slot]==key))
        {
            OpaqueOBJAssemblyValid[slot]=false;
            if (!RebuildEnhancedOBJSource(group.Root,enhancement,model,nullptr,&group.Members,slot))
                continue;
            OpaqueOBJAssemblyKeys[slot]=key; OpaqueOBJAssemblyValid[slot]=true;
            WholeSceneExecutionTrace.OrderedOpaqueAssemblyRebuildCount++;
        }
        slots[group.Root]=slot;
        OpaqueOBJAssemblyDescription += std::to_string(slot) + "," +
            std::to_string(SpriteOAMIndex[group.Root]) + ",";
        for (int i:group.Members)
            OpaqueOBJAssemblyDescription += std::to_string(SpriteOAMIndex[i]) + " ";
        OpaqueOBJAssemblyDescription += "\n";
        for (int i:group.Members)
            if (i!=group.Root) spriteMask[i>>5]&=~(1u<<(i&31));
        WholeSceneExecutionTrace.OrderedOpaqueAssemblyCount++;
        ready=true;
    }
    return ready;
}

bool GLRenderer2D::RebuildEnhancedOBJSource(
    int sprite,
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex,
    const ConnectedOBJSourcePair* pair,
    const std::vector<int>* assembly, int assemblySlot)
{
    if (sprite < 0 || sprite >= NumSprites)
        return false;

    const auto& source = SpriteConfig.uOAM[sprite];
    const int width = pair ? pair->Width : source.Size[0];
    const int height = pair ? pair->Height : source.Size[1];
    const int sourceScale = StrictAffineCachedSourceScale(sourceEnhancement,
                                                          ScaleFactor);
    if (source.Type >= 3 || width <= 0 || height <= 0 ||
        width > 64 || height > 64 ||
        !EnsureEnhancedOBJTextures(sourceScale))
        return false;

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, EnhancedSpriteInputFB);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);

    const int sourceX = (sprite & 0xF) * 64;
    const int sourceY = (sprite >> 4) * 64;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, SpriteFB);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, EnhancedSpriteInputFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    if (!pair)
        glBlitFramebuffer(sourceX, sourceY, sourceX + width, sourceY + height,
                          0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (pair)
    {
        // Assemble the native rectangle before any reconstruction.
        // Each original sprite still owns its own geometry/material later.
        for (int member = 0; member < 2; member++)
        {
            int index = pair->Members[member];
            const auto& part = SpriteConfig.uOAM[index];
            int x = (index & 15) * 64, y = (index >> 4) * 64;
            glBlitFramebuffer(x, y, x + part.Size[0], y + part.Size[1],
                pair->X[member], pair->Y[member],
                pair->X[member] + part.Size[0], pair->Y[member] + part.Size[1],
                GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }

    if (assembly)
    {
        s32 members[128][4] {};
        for (size_t i=0; i<assembly->size(); i++)
        {
            int index=(*assembly)[i]; const auto& part=SpriteConfig.uOAM[index];
            members[i][0]=(index&15)*64; members[i][1]=(index>>4)*64;
            members[i][2]=part.Size[0]; members[i][3]=part.Size[1];
        }
        glUseProgram(OpaqueOBJAssemblyShader);
        glUniform1i(Parent.Uniforms.Get(OpaqueOBJAssemblyShader,"Source"),0);
        glUniform1i(Parent.Uniforms.Get(OpaqueOBJAssemblyShader,"uMemberCount"),assembly->size());
        glUniform2i(Parent.Uniforms.Get(OpaqueOBJAssemblyShader,"uRootSize"),width,height);
        glUniform4iv(Parent.Uniforms.Get(OpaqueOBJAssemblyShader,"uMembers"),assembly->size(),&members[0][0]);
        RenderFullscreenPass(OpaqueOBJAssemblyShader,EnhancedSpriteInputFB,64,64,SpriteTex,0);
    }

    glUseProgram(TransparentRGBPadShader);
    GLint sourceSizeLoc =
        Parent.Uniforms.Get(TransparentRGBPadShader, "uSourceSize");
    if (sourceSizeLoc >= 0)
        glUniform2i(sourceSizeLoc, width, height);
    // Bound hidden-RGB extension to the selected scaler's actual native input
    // footprint. This conditions otherwise meaningless transparent palette
    // RGB before reconstruction; it does not alter semantic source alpha.
    const int padRadius = StrictAffineCachedSourcePaddingRadius(sourceEnhancement);
    GLint padRadiusLoc =
        Parent.Uniforms.Get(TransparentRGBPadShader, "uPadRadius");
    if (padRadiusLoc >= 0)
        glUniform1i(padRadiusLoc, padRadius);
    GLint precomposeBackdropLoc =
        Parent.Uniforms.Get(TransparentRGBPadShader,
                             "uPrecomposeBackdrop");
    if (precomposeBackdropLoc >= 0)
        glUniform1i(precomposeBackdropLoc, false);
    RenderFullscreenPass(TransparentRGBPadShader,
                         EnhancedSpritePreparedFB,
                         64,
                         64,
                         EnhancedSpriteInputTex,
                         0);

    if (!RenderStrictAffineCachedRGB(sourceEnhancement,
                                     sourceModelIndex,
                                     EnhancedSpritePreparedTex,
                                     EnhancedSpriteScaledRGBTex,
                                     64,
                                     64,
                                     sourceScale))
        return false;

    // Reconstruct display coverage independently of the RGB scaler. Native
    // alpha remains the semantic authority for ownership and DS blending.
    {
        if (!ReconstructAffineAlpha(EnhancedSpriteInputTex, EnhancedSpriteScaledRGBTex,
                                    EnhancedSpriteScaledRGBATex, 64, 64, sourceScale, sourceEnhancement))
            return false;
    }

    if (assembly)
    {
        int x=(assemblySlot&15)*64*sourceScale, y=(assemblySlot>>4)*64*sourceScale;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, EnhancedSpriteScaledRGBAFB);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,OpaqueOBJAssemblyFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glBlitFramebuffer(0,0,64*sourceScale,64*sourceScale,
            x,y,x+64*sourceScale,y+64*sourceScale,GL_COLOR_BUFFER_BIT,GL_NEAREST);
        return true;
    }

    const int targetX = (sprite & 0xF) * 64 * sourceScale;
    const int targetY = (sprite >> 4) * 64 * sourceScale;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, EnhancedSpriteScaledRGBAFB);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, EnhancedSpriteFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    if (!pair)
        glBlitFramebuffer(0, 0, width * sourceScale, height * sourceScale,
                          targetX, targetY, targetX + width * sourceScale,
                          targetY + height * sourceScale, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (pair)
    {
        // Keep the full joined context in both existing 64x64 atlas slots.
        // Cropping it back to each member would reintroduce the filtering seam.
        for (int member = 0; member < 2; member++)
        {
            int index = pair->Members[member];
            int x = (index & 15) * 64 * sourceScale;
            int y = (index >> 4) * 64 * sourceScale;
            glBlitFramebuffer(0, 0, width * sourceScale, height * sourceScale,
                x, y, x + width * sourceScale, y + height * sourceScale,
                GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }

    return true;
}

bool GLRenderer2D::PrepareStrictAffineEnhancedOBJSources(
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex, int ordinaryMarker)
{
    const int sourceScale = StrictAffineCachedSourceScale(sourceEnhancement,
                                                          ScaleFactor);
    if (!EnsureEnhancedOBJTextures(sourceScale))
        return false;

    bool hasActiveAffineOBJ = false;
    bool allReady = true;

    std::fill(&ConnectedOBJSourceHashes[0], &ConnectedOBJSourceHashes[128], 0);
    std::fill(std::begin(ConnectedOBJSourcePartnerPlusOne), std::end(ConnectedOBJSourcePartnerPlusOne), 0);
    std::memset(EnhancedOBJSourceRegions, 0, sizeof(EnhancedOBJSourceRegions));
    std::vector<ConnectedOBJSourcePair> pairs;
    int pairIndex[128];
    std::fill(pairIndex, pairIndex + 128, -1);
    if (WholeSceneScaleHybridStrictAffineConnectedSources)
    {
        auto input = [&](int index) {
            const auto& s = SpriteConfig.uOAM[index];
            ConnectedOBJSourceInput out;
            out.OAM = SpriteOAMIndex[index]; out.MatrixIndex = int(s.Rotscale);
            out.X = s.Position[0]; out.Y = s.Position[1];
            out.Width = s.Size[0]; out.Height = s.Size[1];
            out.BoundWidth = s.BoundSize[0]; out.BoundHeight = s.BoundSize[1];
            if (s.Rotscale < 32)
                for (int c = 0; c < 4; c++) out.Matrix[c] = SpriteConfig.uRotscale[s.Rotscale][c];
            out.Mode = s.OBJMode; out.Type = s.Type; out.Palette = s.PalOffset;
            out.Tile = s.TileOffset; out.Stride = s.TileStride;
            out.Priority = s.BGPrio; out.Mosaic = s.Mosaic;
            return out;
        };
        std::array<ConnectedOBJSourceInput,128> sources;
        for (int i = 0; i < NumSprites; ++i) sources[i] = input(i);
        pairs = PlanConnectedOBJSourcePairs(sources.data(), NumSprites);
        for (size_t p = 0; p < pairs.size(); p++)
        {
            const auto& pair = pairs[p];
            u64 hash = 1469598103934665603ull;
            auto add = [&](u64 v) { hash ^= v; hash *= 1099511628211ull; };
            add(pair.Width); add(pair.Height);
            for (int m = 0; m < 2; m++)
            {
                int index = pair.Members[m];
                const auto& s = SpriteConfig.uOAM[index];
                add(SpriteOAMIndex[index]); add(s.Type); add(s.PalOffset);
                add(s.TileOffset); add(s.TileStride); add(s.Size[0]); add(s.Size[1]);
                add(pair.X[m]); add(pair.Y[m]);
            }
            for (int m = 0; m < 2; m++)
            {
                int index = pair.Members[m];
                pairIndex[index] = int(p);
                ConnectedOBJSourceHashes[index] = hash;
                ConnectedOBJSourcePartnerPlusOne[index] = pair.Members[1 - m] + 1;
                EnhancedOBJSourceRegions[index][0] = pair.X[m];
                EnhancedOBJSourceRegions[index][1] = pair.Y[m];
                EnhancedOBJSourceRegions[index][2] = pair.Width;
                EnhancedOBJSourceRegions[index][3] = pair.Height;
            }
        }
    }

    for (int sprite = 0; sprite < NumSprites; sprite++)
    {
        const auto& source = SpriteConfig.uOAM[sprite];
        if ((sprite != ordinaryMarker && source.Rotscale == static_cast<u32>(-1)) || source.Type >= 3)
            continue;

        hasActiveAffineOBJ = true;
        WholeSceneTrace.StrictAffineEnhancedOBJActiveSlots++;
        const ConnectedOBJSourcePair* pair = pairIndex[sprite] >= 0 ? &pairs[pairIndex[sprite]] : nullptr;
        if (pair && pair->Members[1] == sprite) continue;
        const EnhancedOBJSourceKey key = BuildEnhancedOBJSourceKey(
            sprite, sourceEnhancement);
        if (IsEnhancedOBJSourceValid(sprite, key) &&
            (!pair || IsEnhancedOBJSourceValid(pair->Members[1],
                BuildEnhancedOBJSourceKey(pair->Members[1], sourceEnhancement))))
        {
            WholeSceneTrace.StrictAffineEnhancedOBJCacheHits += pair ? 2 : 1;
            continue;
        }

        WholeSceneTrace.StrictAffineEnhancedOBJCacheMisses += pair ? 2 : 1;
        if (!RebuildEnhancedOBJSource(sprite,
                                      sourceEnhancement,
                                      sourceModelIndex, pair))
        {
            WholeSceneTrace.StrictAffineEnhancedOBJFallbacks += pair ? 2 : 1;
            allReady = false;
            continue;
        }

        WholeSceneTrace.StrictAffineEnhancedOBJNeuralDispatches++;
        MarkEnhancedOBJSourceValid(sprite, key);
        if (pair)
            MarkEnhancedOBJSourceValid(pair->Members[1],
                BuildEnhancedOBJSourceKey(pair->Members[1], sourceEnhancement));
    }

    return hasActiveAffineOBJ && allReady;
}

bool GLRenderer2D::CopyHistoricalBGLayer(
    int epoch, int layer, int width, int height)
{
    if (epoch < 0 ||
        epoch >= static_cast<int>(DeferredScanlineStrictAffineInputs::
                                      MaxHistoricalSourceEpochs) ||
        layer < 0 || layer >= 4 || width <= 0 || height <= 0)
        return false;
    auto& oldWidth = DeferredStrictAffineHistoricalBGLayerWidth[epoch][layer];
    auto& oldHeight = DeferredStrictAffineHistoricalBGLayerHeight[epoch][layer];
    const bool resize = oldWidth != u32(width) || oldHeight != u32(height);

    // Save both attachments before the live layer changes. Most snapshots
    // never become blit sources, so do not build a destination FBO per band.
    const bool direct = glCopyImageSubData && BGLayerTex[layer] && BGLayerMetaTex[layer];
    if (!direct)
        glBindFramebuffer(GL_READ_FRAMEBUFFER, BGLayerFB[layer]);
    for (int attachment = 0; attachment < 2; ++attachment)
    {
        const GLuint target = attachment == 0
            ? DeferredStrictAffineHistoricalBGLayerTex[epoch][layer]
            : DeferredStrictAffineHistoricalBGLayerMetaTex[epoch][layer];
        if (resize || !direct)
            glBindTexture(GL_TEXTURE_2D, target);
        if (resize)
        {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            GLint allocatedWidth = 0, allocatedHeight = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &allocatedWidth);
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &allocatedHeight);
            if (allocatedWidth != width || allocatedHeight != height)
            {
                // One texture may already have changed. Retry both next time.
                oldWidth = oldHeight = 0;
                return false;
            }
        }
        if (direct)
        {
            const GLuint source = attachment == 0 ? BGLayerTex[layer] : BGLayerMetaTex[layer];
            glCopyImageSubData(source, GL_TEXTURE_2D, 0, 0, 0, 0,
                               target, GL_TEXTURE_2D, 0, 0, 0, 0, width, height, 1);
        }
        else
        {
            glReadBuffer(GL_COLOR_ATTACHMENT0 + attachment);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, width, height);
        }
    }
    oldWidth = width;
    oldHeight = height;
    return true;
}

bool GLRenderer2D::EnsureDeferredStrictAffineHistoricalEnhancedBGLayerTexture(
    int epoch, int layer, int width, int height)
{
    if (epoch < 0 ||
        epoch >= HistoricalEnhancedSlots ||
        layer < 0 || layer >= 4 || width <= 0 || height <= 0)
        return false;
    if (DeferredStrictAffineHistoricalEnhancedBGLayerWidth[epoch][layer] ==
            static_cast<u32>(width) &&
        DeferredStrictAffineHistoricalEnhancedBGLayerHeight[epoch][layer] ==
            static_cast<u32>(height))
        return true;

    glBindTexture(
        GL_TEXTURE_2D,
        DeferredStrictAffineHistoricalEnhancedBGLayerTex[epoch][layer]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0, GL_RGBA,
                 GL_HALF_FLOAT, nullptr);
    DeferredStrictAffineHistoricalEnhancedBGLayerWidth[epoch][layer] = 0;
    DeferredStrictAffineHistoricalEnhancedBGLayerHeight[epoch][layer] = 0;
    glBindFramebuffer(
        GL_FRAMEBUFFER,
        DeferredStrictAffineHistoricalEnhancedBGLayerFB[epoch][layer]);
    glFramebufferTexture(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        DeferredStrictAffineHistoricalEnhancedBGLayerTex[epoch][layer], 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        return false;
    DeferredStrictAffineHistoricalEnhancedBGLayerWidth[epoch][layer] = width;
    DeferredStrictAffineHistoricalEnhancedBGLayerHeight[epoch][layer] = height;
    return true;
}

void GLRenderer2D::PreserveDeferredStrictAffineHistoricalSourceEpoch(
    int line,
    u8 layerPreDirty,
    u8 registerLayerPreDirty,
    u8 vramLayerPreDirty,
    u8 paletteLayerPreDirty,
    u8 deferredLayerPreDirty)
{
    if (!WholeSceneScaleHybridStrictAffineHighRes ||
        CompositionMode() !=
            RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        ScaleFactor <= 1 || line <= 0 || line >= 192 ||
        registerLayerPreDirty != 0 || deferredLayerPreDirty != 0)
        return;

    const u8 sourceDirtyMask = vramLayerPreDirty | paletteLayerPreDirty;
    if (sourceDirtyMask == 0 ||
        (layerPreDirty & ~sourceDirtyMask) != 0)
    {
        return;
    }

    if (DeferredStrictAffineHistoricalSourceEpochOverflow)
        return;
    if (DeferredStrictAffineHistoricalSourceEpochCount >=
        DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs)
    {
        DeferredStrictAffineHistoricalSourceEpochOverflow = true;
        return;
    }

    u32 historicalVisibleBGMask = 0;
    const int epochIndex =
        static_cast<int>(DeferredStrictAffineHistoricalSourceEpochCount);
    const int epochYStart = epochIndex == 0
        ? 0
        : DeferredStrictAffineHistoricalSourceEpochs[epochIndex - 1].YEnd;
    if (line <= epochYStart)
    {
        DeferredStrictAffineHistoricalSourceEpochOverflow = true;
        return;
    }
    for (int y = epochYStart; y < line; y++)
    {
        const auto& row = ScanlineConfig.uScanline[y];
        for (int layer = 0; layer < 4; layer++)
        {
            if (row.BGPrio[layer] != 0xFFFFFFFFu &&
                LayerConfig.uBGConfig[layer].Type < 6)
                historicalVisibleBGMask |= 1u << layer;
        }
    }
    const u32 dirtyMask =
        (layerPreDirty & 0xFu) & historicalVisibleBGMask;
    if (dirtyMask == 0)
        return;

    if (epochIndex >= CachedHistoricalEpochs)
    {
        if (!HasSupportedDeferredStrictAffineRecordedState())
        {
            DeferredStrictAffineHistoricalSourceEpochOverflow = true;
            return;
        }
        // Bound the extra native storage to two RGBA8 surfaces per 256x256
        // tile layer. Larger or affine backgrounds retain the short history.
        for (int layer = 0; layer < 4; ++layer)
        {
            const auto& source = LayerConfig.uBGConfig[layer];
            if ((dirtyMask & (1u << layer)) &&
                (source.Type > 1 || source.Size[0] > 256 || source.Size[1] > 256))
            {
                DeferredStrictAffineHistoricalSourceEpochOverflow = true;
                return;
            }
        }
    }

    auto& epoch = DeferredStrictAffineHistoricalSourceEpochs[epochIndex];
    epoch = {};
    epoch.Attempted = true;
    epoch.YStart = epochYStart;
    epoch.YEnd = line;
    epoch.SourceGeneration = BuildWholeSceneRepresentationSourceGeneration();
    epoch.SpriteGeneration = SpriteSourceGeneration;
    for (int layer = 0; layer < 4; layer++)
    {
        epoch.BGLayerGeneration[layer] = BGLayerSourceGeneration[layer];
        epoch.ArtworkGeneration[layer] = BGLayerArtworkGeneration[layer];
    }
    epoch.SourceEnhancement =
        CurrentStrictAffineSourceEnhancementDecision(true);
    epoch.SourceModelIndex = epoch.SourceEnhancement ==
            StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources
        ? WholeSceneArtCNNModelIndex()
        : (epoch.SourceEnhancement ==
               StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources
            ? RendererSettings::GetGLCuNNyModelIndex(
                  WholeSceneScaleAlgorithm)
            : -1);
    DeferredStrictAffineHistoricalSourceEpochCount++;

    bool nativeReady = true;
    for (int layer = 0; layer < 4; layer++)
    {
        const u32 layerBit = 1u << layer;
        if ((dirtyMask & layerBit) == 0)
            continue;
        const auto& source = LayerConfig.uBGConfig[layer];
        if (source.Type >= 6 || source.Size[0] == 0 || source.Size[1] == 0 ||
            !CopyHistoricalBGLayer(epochIndex, layer, source.Size[0], source.Size[1]))
        {
            nativeReady = false;
            continue;
        }

        epoch.NativeBGMask |= layerBit;
        if (source.Clamp) epoch.BGClampMask |= layerBit;
    }

    const bool cached =
        epoch.SourceEnhancement ==
            StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources ||
        epoch.SourceEnhancement ==
            StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources ||
        epoch.SourceEnhancement ==
            StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources ||
        epoch.SourceEnhancement ==
            StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources;
    // Native snapshots and their provenance remain intact. Copy existing
    // scaled products at the original boundary only while a consumer remains
    // possible. Cache misses are reconstructed from native snapshots on demand.
    if (epochIndex < CachedHistoricalEpochs && cached && nativeReady &&
        HasSupportedDeferredStrictAffineRecordedState())
    {
        const int sourceScale = StrictAffineCachedSourceScale(epoch.SourceEnhancement, ScaleFactor);
        // Affine BGs can own the deferred representation itself. Keep their
        // original eager preparation (including cold sources) to preserve GPU
        // overlap for latency-sensitive history consumers. Ordinary companion
        // tile BGs only copy cache hits here and reconstruct misses on demand.
        u32 affineMask = 0;
        for (int layer = 0; layer < 4; ++layer)
        {
            const auto type = LayerConfig.uBGConfig[layer].Type;
            if ((dirtyMask & (1u << layer)) && (type == 2 || type == 3))
                affineMask |= 1u << layer;
        }
        if (affineMask)
            PrepareStrictAffineEnhancedBGSources(epoch.SourceEnhancement,
                epoch.SourceModelIndex, 0, false, 0, 0, affineMask);
        for (int layer = 0; layer < 4; layer++)
        {
            const u32 layerBit = 1u << layer;
            const auto& source = LayerConfig.uBGConfig[layer];
            const bool supported = source.Type == 2 || source.Type == 3 ||
                (WholeSceneScaleHybridStrictAffineTopTextBG && source.Type <= 1);
            // Copy an already reconstructed source at its original point in
            // the frame. A cache miss only preserves native input here; no
            // neural/scaler work is submitted until a consumer requests it.
            if (!(dirtyMask & layerBit) || !supported ||
                !IsEnhancedBGLayerCurrent(layer, sourceScale,
                    static_cast<u32>(WholeSceneScaleAlgorithm), false, 0, epoch.SourceEnhancement))
                continue;
            const int width = EnhancedBGLayerWidth[layer];
            const int height = EnhancedBGLayerHeight[layer];
            if (!EnsureDeferredStrictAffineHistoricalEnhancedBGLayerTexture(
                    epochIndex, layer, width, height))
                continue;
            glBindFramebuffer(GL_READ_FRAMEBUFFER, EnhancedBGLayerFB[layer]);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glBindFramebuffer(
                GL_DRAW_FRAMEBUFFER,
                DeferredStrictAffineHistoricalEnhancedBGLayerFB[epochIndex][layer]);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            glBlitFramebuffer(0, 0, width, height,
                              0, 0, width, height,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            epoch.EnhancedBGMask |= layerBit;
        }
    }

    epoch.Valid = nativeReady && epoch.NativeBGMask == dirtyMask;
}

// Pack adjacent one-line versions into one reconstruction and one compositor
// draw. Each row keeps its own filter neighbourhood, including the native
// colour and metadata taps used for coverage. Never splice just the centres.
bool GLRenderer2D::PrepareHistoricalTextBatch(
    u32 textMask, StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex, HistoricalTextBatch& batch)
{
    constexpr int size = TextBGHistory::Size, strip = TextBGHistory::Strip;
    const int scale = StrictAffineCachedSourceScale(sourceEnhancement, ScaleFactor);
    const int margin = TextBGFilterMargin(WholeSceneScaleAlgorithm, AffineAlpha, scale);
    const auto& epochs = DeferredStrictAffineHistoricalSourceEpochs;
    // The last slot is scratch. Only use it for a run following a fully
    // cached prefix so no earlier draw can overwrite the packed product.
    u32 first = 0;
    while (first < DeferredStrictAffineHistoricalSourceEpochCount &&
           !(epochs[first].NativeBGMask & textMask & ~epochs[first].EnhancedBGMask))
        ++first;
    if (first + 1 >= DeferredStrictAffineHistoricalSourceEpochCount ||
        !TextBGHistory::Fits(margin) ||
        BitmapRowRendering || EndpointScanlinesBound || !glCopyImageSubData)
        return false;

    batch.First = first;
    const int start = epochs[first].YStart;
    for (u32 i = first; i < DeferredStrictAffineHistoricalSourceEpochCount &&
                        batch.Count < TextBGHistory::Capacity; ++i)
    {
        const auto& epoch = epochs[i];
        const int y = epoch.YStart;
        if (y < 0 || y >= 192 || y != start + batch.Count || epoch.YEnd != y + 1)
            break;

        // Other frozen layers may use the live bindings only if both the
        // decoded attachments and their enhanced product are still current.
        u32 changed = epoch.NativeBGMask;
        for (int k = 0; k < 4; ++k)
        {
            const u32 bit = 1u << k;
            if ((changed & textMask & bit) &&
                epoch.ArtworkGeneration[k] == BGLayerArtworkGeneration[k] &&
                IsEnhancedBGLayerCurrent(k, scale, static_cast<u32>(WholeSceneScaleAlgorithm),
                                         false, 0, sourceEnhancement))
                changed &= ~bit;
        }
        if (!(changed & textMask) || (changed & (changed - 1)) ||
            (changed & (epoch.EnhancedBGMask | epoch.BGClampMask)))
            break;
        int layer = 0;
        while (!(changed & (1u << layer))) ++layer;
        const auto& row = ScanlineConfig.uScanline[y];
        const auto& source = LayerConfig.uBGConfig[layer];
        const int src = row.BGOffset[layer][1] & (size - 1);
        if ((batch.Count && batch.Layer != layer) || source.Type > 1 || source.Clamp ||
            source.Size[0] != size || source.Size[1] != size ||
            DeferredStrictAffineHistoricalBGLayerWidth[i][layer] != size ||
            DeferredStrictAffineHistoricalBGLayerHeight[i][layer] != size ||
            row.BGMosaicEnable[layer] || !TextBGHistory::Contains(src))
            break;
        batch.Layer = layer;
        ++batch.Count;
    }
    if (batch.Count < 2)
        return false;

    const int layer = batch.Layer;
    if (!EnsureDeferredStrictAffineHistoricalEnhancedBGLayerTexture(
            CachedHistoricalEpochs, layer, size * scale, size * scale))
        return false;
    if (!HistoricalTextStripTex[0])
    {
        glGenTextures(2, HistoricalTextStripTex);
        for (GLuint tex : HistoricalTextStripTex)
        {
            glBindTexture(GL_TEXTURE_2D, tex);
            glDefaultTexParams(GL_TEXTURE_2D);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            GLint width = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
            if (width != size)
            {
                glDeleteTextures(2, HistoricalTextStripTex);
                HistoricalTextStripTex[0] = HistoricalTextStripTex[1] = 0;
                return false;
            }
        }
    }
    // Copy directly between like-format images. Reattaching each version to
    // a read FBO and copying through it can serialize the entire GL queue.
    for (int j = 0; j < batch.Count; ++j)
    {
        const int src = ScanlineConfig.uScanline[start + j].BGOffset[layer][1] & (size - 1);
        const GLuint textures[] = {DeferredStrictAffineHistoricalBGLayerTex[first + j][layer],
                                   DeferredStrictAffineHistoricalBGLayerMetaTex[first + j][layer]};
        for (int a = 0; a < 2; ++a)
            glCopyImageSubData(textures[a], GL_TEXTURE_2D, 0, 0, src - TextBGHistory::Half, 0,
                               HistoricalTextStripTex[a], GL_TEXTURE_2D, 0, 0, j * strip, 0,
                               size, strip, 1);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, HistoricalBGReadFB);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, HistoricalTextStripTex[0], 0);
    return ReconstructEnhancedBGSource(HistoricalBGReadFB,
        DeferredStrictAffineHistoricalEnhancedBGLayerFB[CachedHistoricalEpochs][layer],
        size, size, false, sourceEnhancement, sourceModelIndex, scale, false, 0);
}

bool GLRenderer2D::PrepareDeferredStrictAffineHistoricalEnhancedBGs(
    int epochIndex, int enhancedSlot, u32& enhancedMask, u32 requiredBGMask,
    StrictAffineSourceEnhancementDecision sourceEnhancement, int sourceModelIndex)
{
    const auto& epoch = DeferredStrictAffineHistoricalSourceEpochs[epochIndex];
    const int sourceScale = StrictAffineCachedSourceScale(sourceEnhancement, ScaleFactor);
    const u32 missing = requiredBGMask & epoch.NativeBGMask & ~enhancedMask;
    if (missing && (!IsStrictAffineCachedSource(sourceEnhancement) ||
                    sourceEnhancement == StrictAffineSourceEnhancementDecision::NativeCachedAffineSources))
        return false;
    for (int layer = 0; layer < 4; ++layer)
    {
        const u32 bit = 1u << layer;
        if (!(missing & bit)) continue;
        // Cold text versions outside a packed run still need the same
        // scaler. Keep the existing fallback for non-text Spline36 maps.
        if (sourceEnhancement == StrictAffineSourceEnhancementDecision::Spline36CachedAffineSources &&
            LayerConfig.uBGConfig[layer].Type > 1) return false;
        const int width = DeferredStrictAffineHistoricalBGLayerWidth[epochIndex][layer];
        const int height = DeferredStrictAffineHistoricalBGLayerHeight[epochIndex][layer];
        // Reconstruction only reads colour. The compositor samples the
        // ownership metadata independently from the frozen texture.
        glBindFramebuffer(GL_READ_FRAMEBUFFER, HistoricalBGReadFB);
        glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                             DeferredStrictAffineHistoricalBGLayerTex[epochIndex][layer], 0);
        if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
            !EnsureDeferredStrictAffineHistoricalEnhancedBGLayerTexture(
                enhancedSlot, layer, width * sourceScale, height * sourceScale) ||
            !ReconstructEnhancedBGSource(
                HistoricalBGReadFB,
                DeferredStrictAffineHistoricalEnhancedBGLayerFB[enhancedSlot][layer],
                width, height, (epoch.BGClampMask & bit) != 0,
                sourceEnhancement, sourceModelIndex, sourceScale, false, 0)) return false;
        enhancedMask |= bit;
    }
    return true;
}

bool GLRenderer2D::EnsureEnhancedBGLayerTexture(int layer, int width,
                                                 int height)
{
    if (layer < 0 || layer >= 4 || width <= 0 || height <= 0)
        return false;
    if (EnhancedBGLayerWidth[layer] == static_cast<u32>(width) &&
        EnhancedBGLayerHeight[layer] == static_cast<u32>(height))
        return true;

    const GLint maxTextureSize = Parent.MaxTextureSize();
    if (width > maxTextureSize || height > maxTextureSize)
        return false;

    glBindTexture(GL_TEXTURE_2D, EnhancedBGLayerTex[layer]);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0, GL_RGBA,
                 GL_HALF_FLOAT, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedBGLayerFB[layer]);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedBGLayerTex[layer], 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    // Allocating storage alone does not publish an enhanced image.
    EnhancedBGLayerAlgorithm[layer] = ~0u;
    EnhancedBGLayerWidth[layer] = width;
    EnhancedBGLayerHeight[layer] = height;
    return true;
}

bool GLRenderer2D::EnsureEnhancedBGScratchTextures(int width, int height,
                                                    int sourceScale)
{
    if (width <= 0 || height <= 0 ||
        (sourceScale != 2 && sourceScale != 4))
        return false;
    if (EnhancedBGScratchWidth == static_cast<u32>(width) &&
        EnhancedBGScratchHeight == static_cast<u32>(height) &&
        EnhancedBGScratchScale == static_cast<u32>(sourceScale))
        return true;

    const GLint maxTextureSize = Parent.MaxTextureSize();
    if (width > maxTextureSize / sourceScale ||
        height > maxTextureSize / sourceScale)
    {
        return false;
    }

    glBindTexture(GL_TEXTURE_2D, EnhancedBGInputTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedBGInputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedBGInputTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glBindTexture(GL_TEXTURE_2D, EnhancedBGPreparedTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedBGPreparedFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedBGPreparedTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glBindTexture(GL_TEXTURE_2D, EnhancedBGScaledTex);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F,
                 width * sourceScale, height * sourceScale, 0,
                  GL_RGBA, GL_HALF_FLOAT, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, EnhancedBGScaledFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         EnhancedBGScaledTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    EnhancedBGScratchWidth = width;
    EnhancedBGScratchHeight = height;
    EnhancedBGScratchScale = sourceScale;
    return true;
}

bool GLRenderer2D::RebuildEnhancedBGLayer(
    int layer,
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex,
    int sourceScaleOverride,
    u32 affineConstantBackdropPrecomposeMask,
    bool allowTextBG,
    u32 backdropOverride)
{
    if (layer < 0 || layer >= 4)
        return false;

    const auto& source = LayerConfig.uBGConfig[layer];
    const int width = source.Size[0];
    const int height = source.Size[1];
    const int sourceScale = sourceScaleOverride > 0
        ? sourceScaleOverride
        : StrictAffineCachedSourceScale(sourceEnhancement, ScaleFactor);
    const bool affineBG = IsAffineBGSource(source.Type);
    const bool textBG = allowTextBG && (source.Type == 0 || source.Type == 1);
    if ((!affineBG && !textBG) || width <= 0 || height <= 0 ||
        !EnsureEnhancedBGLayerTexture(layer,
                                      width * sourceScale,
                                      height * sourceScale))
        return false;

    const bool precomposeBackdrop = (affineConstantBackdropPrecomposeMask & (1u << layer)) != 0;
    const u32 backdropColor = backdropOverride != ~0u ? backdropOverride :
        (layer == 2 ? WholeSceneTrace.StrictAffineBG2UnderlayBackdropColor
                    : WholeSceneTrace.StrictAffineBG3UnderlayBackdropColor);
    return ReconstructEnhancedBGSource(BGLayerFB[layer], EnhancedBGLayerFB[layer],
        width, height, source.Clamp, sourceEnhancement, sourceModelIndex,
        sourceScale, precomposeBackdrop, backdropColor);
}

static constexpr int EnhancedBGPadding = 8;

bool GLRenderer2D::ReconstructEnhancedBGSource(
    GLuint sourceFB, GLuint targetFB, int width, int height, bool clamp,
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex, int sourceScale, bool precomposeBackdrop, u32 backdropColor)
{
    constexpr int padding = EnhancedBGPadding;
    const int paddedWidth = width + padding * 2, paddedHeight = height + padding * 2;
    if (!EnsureEnhancedBGScratchTextures(paddedWidth, paddedHeight, sourceScale)) return false;

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, EnhancedBGInputFB);
    glViewport(0, 0, paddedWidth, paddedHeight);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);

    auto blit = [&](int sx0, int sy0, int sx1, int sy1,
                    int dx0, int dy0, int dx1, int dy1)
    {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, sourceFB);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, EnhancedBGInputFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glBlitFramebuffer(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
    };

    blit(0, 0, width, height,
         padding, padding, padding + width, padding + height);

    if (!clamp)
    {
        blit(width - padding, 0, width, height,
             0, padding, padding, padding + height);
        blit(0, 0, padding, height,
             padding + width, padding,
             padding + width + padding, padding + height);
        blit(0, height - padding, width, height,
             padding, 0, padding + width, padding);
        blit(0, 0, width, padding,
             padding, padding + height,
             padding + width, padding + height + padding);

        blit(width - padding, height - padding, width, height,
             0, 0, padding, padding);
        blit(0, height - padding, padding, height,
             padding + width, 0,
             padding + width + padding, padding);
        blit(width - padding, 0, width, padding,
             0, padding + height,
             padding, padding + height + padding);
        blit(0, 0, padding, padding,
             padding + width, padding + height,
             padding + width + padding, padding + height + padding);
    }

    // Ordinarily cached reconstruction owns RGB only and receives the same
    // guarded hidden-RGB frontier as enhanced OBJ. When the underlay proof is
    // active, however, reconstruct the actual visible image: every absent
    // source texel (including clamp padding outside the map) is replaced by
    // the proven constant backdrop before Spline36, CuNNy, NNEDI3, or xBRZ can
    // classify/filter the edge. The compositor retains a separate logical-map
    // domain mask, so this opaque reconstruction support does not grant layer
    // ownership outside the legal affine source.
    glUseProgram(TransparentRGBPadShader);
    GLint sourceSizeLoc =
        Parent.Uniforms.Get(TransparentRGBPadShader, "uSourceSize");
    if (sourceSizeLoc >= 0)
        glUniform2i(sourceSizeLoc, paddedWidth, paddedHeight);
    GLint padRadiusLoc =
        Parent.Uniforms.Get(TransparentRGBPadShader, "uPadRadius");
    if (padRadiusLoc >= 0)
        glUniform1i(padRadiusLoc,
            StrictAffineCachedSourcePaddingRadius(sourceEnhancement, true));
    GLint precomposeBackdropLoc =
        Parent.Uniforms.Get(TransparentRGBPadShader,
                             "uPrecomposeBackdrop");
    if (precomposeBackdropLoc >= 0)
        glUniform1i(precomposeBackdropLoc, precomposeBackdrop);
    GLint backdropColorLoc =
        Parent.Uniforms.Get(TransparentRGBPadShader, "uBackdropColor");
    if (backdropColorLoc >= 0)
        glUniform1i(backdropColorLoc, static_cast<GLint>(backdropColor));
    RenderFullscreenPass(TransparentRGBPadShader,
                         EnhancedBGPreparedFB,
                         paddedWidth,
                         paddedHeight,
                         EnhancedBGInputTex,
                         0);

    if (!RenderStrictAffineCachedRGB(sourceEnhancement,
                                     sourceModelIndex,
                                     EnhancedBGPreparedTex,
                                     EnhancedBGScaledTex,
                                     paddedWidth,
                                     paddedHeight,
                                     sourceScale))
        return false;

    if (!ReconstructAffineAlpha(EnhancedBGPreparedTex, EnhancedBGScaledTex,
                                EnhancedBGScaledTex, paddedWidth, paddedHeight, sourceScale, sourceEnhancement))
        return false;

    glBindFramebuffer(GL_READ_FRAMEBUFFER, EnhancedBGScaledFB);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glBlitFramebuffer(padding * sourceScale, padding * sourceScale,
                      (padding + width) * sourceScale,
                      (padding + height) * sourceScale,
                      0, 0, width * sourceScale, height * sourceScale,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    return true;
}

bool GLRenderer2D::IsEnhancedBGLayerCurrent(int layer, int sourceScale, u32 algorithm,
                                          bool precomposeBackdrop, u32 backdropColor,
                                          StrictAffineSourceEnhancementDecision sourceEnhancement) const
{
    const auto& source = LayerConfig.uBGConfig[layer];
    if (!EnhancedBGLayerSourceGeneration[layer]) return false;
    if (source.Type == 4 || source.Type == 5)
    {
        if (layer < 2 || !BitmapArtworkCache[layer - 2].Matches(
                {source.Size[0], source.Size[1], source.Type, source.PalOffset,
                 source.TileOffset, source.MapOffset, source.Clamp},
                BGVRAMUploadCache, UploadedBGPaletteValid ? UploadedBGPalette : nullptr))
            return false;
    }
    else if (EnhancedBGLayerSourceGeneration[layer] != BGLayerArtworkGeneration[layer])
        return false;
    return EnhancedBGLayerSourceEnhancement[layer] == static_cast<u32>(sourceEnhancement) &&
        EnhancedBGLayerClamp[layer] == source.Clamp &&
        EnhancedBGLayerAlgorithm[layer] == algorithm &&
        EnhancedBGLayerBackdropPrecomposed[layer] == precomposeBackdrop &&
        EnhancedBGLayerBackdropColor[layer] == backdropColor &&
        EnhancedBGLayerWidth[layer] == static_cast<u32>(source.Size[0] * sourceScale) &&
        EnhancedBGLayerHeight[layer] == static_cast<u32>(source.Size[1] * sourceScale);
}

u32 GLRenderer2D::PrepareStrictAffineEnhancedBGSources(
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex,
    int sourceScaleOverride,
    bool recordTrace,
    u32 affineConstantBackdropPrecomposeMask,
    u32 additionalTextBGMask,
    u32 enabledBGMaskOverride,
    u32 backdropOverride)
{
    const int sourceScale = sourceScaleOverride > 0
        ? sourceScaleOverride
        : StrictAffineCachedSourceScale(sourceEnhancement, ScaleFactor);
    u32 readyMask = 0;
    const u32 enabledBGMask = enabledBGMaskOverride != 0
        ? enabledBGMaskOverride
        : LayerEnable;
    // IsScreenOn suppresses ordinary VRAM uploads during full darkening.
    // A new affine request can therefore see the old layer. Only defer a
    // miss for an unsplit, LCD-only frame. Never mark the stale input ready.
    const bool hidden = GPU2D.Num && WholeScenePlan.YStart == 0 && WholeScenePlan.YEnd == 192 &&
        Parent.LastLine == 0 && MasterBrightnessForcesBlack(Parent.MasterBrightnessB) &&
        !WholeScenePhysicalPresentationBrightnessActive && !WideMelon::Enabled() &&
        !WholeSceneDebugViewsActive.load(std::memory_order_relaxed);
    for (int layer = 0; layer < 4; layer++)
    {
        const auto& source = LayerConfig.uBGConfig[layer];
        const bool affineBG = IsAffineBGSource(source.Type);
        const bool textBG =
            (additionalTextBGMask & (1u << layer)) != 0 &&
            (source.Type == 0 || source.Type == 1);
        if (!(enabledBGMask & (1u << layer)) ||
            (!affineBG && !textBG))
            continue;

        if (recordTrace)
            WholeSceneTrace.StrictAffineEnhancedBGActiveLayers++;
        const u32 algorithm = static_cast<u32>(WholeSceneScaleAlgorithm);
        const bool precomposeBackdrop =
            (affineConstantBackdropPrecomposeMask & (1u << layer)) != 0;
        const u32 backdropColor = precomposeBackdrop
            ? (backdropOverride != ~0u ? backdropOverride :
                (layer == 2 ? WholeSceneTrace.StrictAffineBG2UnderlayBackdropColor
                            : WholeSceneTrace.StrictAffineBG3UnderlayBackdropColor))
            : 0;
        const bool valid = IsEnhancedBGLayerCurrent(layer, sourceScale, algorithm,
                                                   precomposeBackdrop, backdropColor, sourceEnhancement);
        if (valid)
        {
            if (recordTrace)
                WholeSceneTrace.StrictAffineEnhancedBGCacheHits++;
            readyMask |= 1u << layer;
            continue;
        }

        if (hidden)
        {
            // Move first-use allocation off the visible fade step. Keep
            // existing textures intact if the hidden layout is transient.
            const int w = source.Size[0], h = source.Size[1];
            if (!EnhancedBGLayerWidth[layer] && w > 0 && h > 0 &&
                EnsureEnhancedBGLayerTexture(layer, w * sourceScale, h * sourceScale) &&
                !EnhancedBGScratchWidth)
                EnsureEnhancedBGScratchTextures(w + 2 * EnhancedBGPadding, h + 2 * EnhancedBGPadding, sourceScale);
            continue;
        }
        if (recordTrace)
            WholeSceneTrace.StrictAffineEnhancedBGCacheMisses++;
        // A failed rebuild can have already resized or overwritten the target.
        EnhancedBGLayerSourceGeneration[layer] = 0;
        if (layer >= 2) BitmapArtworkCache[layer - 2].Reset();
        if (!RebuildEnhancedBGLayer(layer,
                                    sourceEnhancement,
                                    sourceModelIndex,
                                    sourceScale,
                                    affineConstantBackdropPrecomposeMask,
                                    textBG,
                                    backdropOverride))
        {
            if (recordTrace)
                WholeSceneTrace.StrictAffineEnhancedBGFallbacks++;
            continue;
        }

        if (recordTrace)
            WholeSceneTrace.StrictAffineEnhancedBGNeuralDispatches++;
        if (layer >= 2 && (source.Type == 4 || source.Type == 5))
            BitmapArtworkCache[layer - 2].Record(
                {source.Size[0], source.Size[1], source.Type, source.PalOffset,
                 source.TileOffset, source.MapOffset, source.Clamp},
                BGVRAMUploadCache, UploadedBGPaletteValid ? UploadedBGPalette : nullptr);
        EnhancedBGLayerSourceGeneration[layer] = BGLayerArtworkGeneration[layer];
        EnhancedBGLayerSourceEnhancement[layer] = static_cast<u32>(sourceEnhancement);
        EnhancedBGLayerClamp[layer] = source.Clamp;
        EnhancedBGLayerAlgorithm[layer] = algorithm;
        EnhancedBGLayerBackdropPrecomposed[layer] = precomposeBackdrop;
        EnhancedBGLayerBackdropColor[layer] = backdropColor;
        readyMask |= 1u << layer;
    }
    return readyMask;
}


bool GLRenderer2D::TracksSpriteArtwork() const
{
    return WholeSceneScaleRequested && ScaleFactor > 1 && WholeSceneScaleHybridStrictAffineHighRes &&
           CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
}

void GLRenderer2D::UpdateSpriteArtworkGenerations()
{
    // Mirror 2DSpritePreFS addressing and preserve all palette bits: bit 15
    // contributes to the shader's green channel, even for transparent pixels.
    // Compare decoded native pixels exactly, including index-zero transparency.
    // Writes to unrelated art, identical rewrites and equivalent palette-index
    // changes can then reuse reconstruction without weakening history checks.
    std::vector<u32> pixels;
    const u32 mask = (SpriteConfig.uVRAMMask << 10) | 0x3FF;
    pixels.reserve(64 * 64);
    for (int i = 0; i < NumSprites; ++i)
    {
        const auto& source = SpriteConfig.uOAM[i];
        const int width = source.Size[0], height = source.Size[1];
        if (source.Rotscale == static_cast<u32>(-1) ||
            source.Type >= 3 || width <= 0 || height <= 0 || width > 64 || height > 64 ||
            UploadedOBJVRAM.size() != static_cast<size_t>(mask) + 1 ||
            (source.Type == 0 && (source.PalOffset > 240 || (source.PalOffset & 15))) ||
            (source.Type == 1 && source.PalOffset > 16) ||
            (source.Type == 2 && ((source.TileOffset | source.TileStride) & 1)))
        {
            SpriteArtworkPixels[i].clear();
            SpriteArtworkGeneration[i] = ++SpriteArtworkSerial;
            continue;
        }
        pixels.resize(width * height);
        for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            u32 pixel;
            if (source.Type == 2)
            {
                const u32 address = (source.TileOffset + x * 2 + y * source.TileStride) & mask;
                pixel = UploadedOBJVRAM[address] | (UploadedOBJVRAM[(address + 1) & mask] << 8);
            }
            else
            {
                const bool eightBit = source.Type == 1;
                const u32 address = source.TileOffset + (x >> 3) * (eightBit ? 64 : 32) +
                    (y >> 3) * source.TileStride + (y & 7) * (eightBit ? 8 : 4) +
                    (eightBit ? (x & 7) : ((x & 7) >> 1));
                u32 index = UploadedOBJVRAM[address & mask];
                if (!eightBit) index = (index >> ((x & 1) * 4)) & 15;
                const u32 paletteIndex = eightBit ? source.PalOffset * 256 + index : source.PalOffset + index;
                pixel = UploadedOBJPalette[paletteIndex] | (index ? 1u << 16 : 0u);
            }
            pixels[y * width + x] = pixel;
        }
        if (pixels != SpriteArtworkPixels[i])
        {
            SpriteArtworkPixels[i] = pixels;
            SpriteArtworkGeneration[i] = ++SpriteArtworkSerial;
        }
    }
}

void GLRenderer2D::PrerenderSprites()
{
    if (TracksSpriteArtwork())
        UpdateSpriteArtworkGenerations();
    u16* vtxbuf = SpritePreVtxData;
    int vtxnum = 0;

    for (int i = 0; i < NumSprites; i++)
    {
        auto& sprite = SpriteConfig.uOAM[i];
        if (sprite.Type >= 3)
            continue;

        *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
        *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
        *vtxbuf++ = 1; *vtxbuf++ = 1; *vtxbuf++ = i;
        *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
        *vtxbuf++ = 0; *vtxbuf++ = 0; *vtxbuf++ = i;
        *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
        vtxnum += 6;
    }

    if (vtxnum == 0) return;

    glUseProgram(SpritePreShader);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glBindBufferBase(GL_UNIFORM_BUFFER, 21, SpriteConfigUBO);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, SpriteFB);
    glViewport(0, 0, 1024, 512);

    glBindBuffer(GL_ARRAY_BUFFER, SpritePreVtxBuffer);
    glBufferSubData(GL_ARRAY_BUFFER, 0, vtxnum * 3 * sizeof(u16), SpritePreVtxData);

    glBindVertexArray(SpritePreVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, vtxnum);
}

void GLRenderer2D::PrerenderLayer(int layer, bool partial, bool advanceGeneration)
{
    auto& cfg = LayerConfig.uBGConfig[layer];
    if (cfg.Type >= 6)
        return;

    // Preserve native history boundaries even if the exact decoded source is
    // unchanged. The existing dependency snapshot covers color AND metadata.
    if (advanceGeneration) BGLayerSourceGeneration[layer]++;
    if (partial && layer >= 2) BitmapArtworkCache[layer - 2].Reset();
    const GLBGArtworkCache::Config source{cfg.Size[0], cfg.Size[1], cfg.Type,
        cfg.PalOffset, cfg.TileOffset, cfg.MapOffset, cfg.Clamp};
    bool artworkChanged = true;
    // Native dependency identity is useful to every compositor, independently
    // of enhancement settings. It includes metadata and backing-store ownership.
    if (!UploadedBGPaletteValid)
        BGArtworkCache[layer].Reset();
    else
        artworkChanged = BGArtworkCache[layer].Update(source, BGVRAMUploadCache,
            UploadedBGPalette, std::size(UploadedBGPalette));
    if (artworkChanged && advanceGeneration)
        BGLayerArtworkGeneration[layer]++;
    const bool reuse = !partial && !artworkChanged && BGLayerTex[layer] != 0 &&
        NativeBGPrerenderTexture[layer] == BGLayerTex[layer];
    if (reuse)
        return;

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    const auto texture = std::find(std::begin(AllBGLayerTex), std::end(AllBGLayerTex), BGLayerTex[layer]);
    if (texture != std::end(AllBGLayerTex))
        BGTextureRevisions[texture - AllBGLayerTex] = ++InputSequence;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, BGLayerFB[layer]);
    glUniform1i(LayerPreCurBGULoc, layer);
    glViewport(0, 0, cfg.Size[0], cfg.Size[1]);
    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    // Some BG types/sizes share backing storage. A different layer writing
    // that texture invalidates its previous owner's native reuse proof.
    for (auto& texture : NativeBGPrerenderTexture)
        if (texture == BGLayerTex[layer]) texture = 0;
    NativeBGPrerenderTexture[layer] = !partial && cfg.Type <= 3 ? BGLayerTex[layer] : 0;
}


void GLRenderer2D::PrerenderLayerRows(int layer, int firstRow, int lastRow)
{
    if (layer < 0 || layer >= 4)
        return;

    auto& cfg = LayerConfig.uBGConfig[layer];
    if (cfg.Type >= 6 || cfg.Size[0] <= 0 || cfg.Size[1] <= 0)
        return;

    const int height = static_cast<int>(cfg.Size[1]);
    firstRow = std::clamp(firstRow, 0, height);
    lastRow = std::clamp(lastRow, firstRow, height);
    if (lastRow <= firstRow)
        return;

    glEnable(GL_SCISSOR_TEST);
    glScissor(0, firstRow, cfg.Size[0], lastRow - firstRow);
    PrerenderLayer(layer, true);
    glDisable(GL_SCISSOR_TEST);
}


void GLRenderer2D::DoRenderSprites(int line)
{
    RenderSpritesToLayer(LastSpriteLine,
                         line,
                         WholeSceneHighResSpriteFilterMode(),
                         false);

    // The output planner can still select NativeExactFloor after scaling
    // eligibility failed. Preserve the OBJ rows before OAM or VRAM changes.
    if (BitmapRowRendering || CanUseWholeSceneScalePath() ||
        CanUsePhysicalFinalPostprocessNativeInputPath() ||
        (CanUseWholeSceneNativeExactFloorPath() && ((LayerEnable & 16u) || (DispCnt & 0x8000u))))
        DoRenderSpritesNative(line);
}

void GLRenderer2D::RenderSpritesToLayer(int ystart,
                                        int yend,
                                        int spriteFilterMode,
                                        bool affineSourceEnhancementOnly,
                                        bool useEnhancedSpriteSource,
                                        GLuint targetFB,
                                        bool affineOnly,
                                        int targetScale,
                                        bool linearEnhancedSource,
                                        bool excludeOrdinaryEquivalentAffine,
                                        bool xbrzPresentationOnly,
                                        int affineOBJPresentationCoverageMode,
                                        const u32* includedSpriteMask,
                                        bool orderedPresentationBand,
                                        const int* assembledSlots,
                                        bool localizedCoverage)
{
    if (xbrzPresentationOnly &&
        useEnhancedSpriteSource)
    {
        affineOBJPresentationCoverageMode = 9;
        linearEnhancedSource = WholeSceneScaleHybridStrictAffineSourceEnhancement &&
            WholeSceneScaleAlgorithm != RendererSettings::GLScaleAlgorithm::XBRZ;
    }
    int fallbackAssemblySlots[128];
    u32 fallbackAssemblyMask[4] = {~0u, ~0u, ~0u, ~0u};
    if (includedSpriteMask)
        std::copy(includedSpriteMask, includedSpriteMask + 4, fallbackAssemblyMask);
    if (xbrzPresentationOnly &&
        useEnhancedSpriteSource &&
        orderedPresentationBand &&
        !assembledSlots &&
        WholeSceneScaleHybridStrictAffineOpaqueAssemblies &&
        PrepareOpaqueOBJAssemblies(fallbackAssemblyMask,
                                    fallbackAssemblySlots, ystart, yend))
    {
        assembledSlots = fallbackAssemblySlots;
        includedSpriteMask = fallbackAssemblyMask;
    }
    const int renderScale = targetScale > 0 ? targetScale : ScaleFactor;
    const int renderWidth = 256 * renderScale;
    const int renderHeight = 192 * renderScale;

    if (!targetFB || targetFB == OBJLayerFB)
        RecordSpriteRows(false, ystart, yend, !affineOnly && !affineSourceEnhancementOnly &&
            !useEnhancedSpriteSource && !includedSpriteMask && !orderedPresentationBand &&
            !assembledSlots && !xbrzPresentationOnly && !affineOBJPresentationCoverageMode &&
            renderScale == ScaleFactor, spriteFilterMode);
    else if (targetFB == NativeOBJLayerFB)
        std::fill(SpriteInputRows[0].begin() + ystart, SpriteInputRows[0].begin() + yend, 0);

    glUseProgram(SpriteShader);
    if (localizedCoverage)
        Parent.Uniforms.Set1i(SpriteShader, "uLocalizedCoverage", 1);
    glUniform1i(SpriteOutputScaleULoc, renderScale);
    Parent.Uniforms.Set1i(SpriteShader, "uExplicitAlphaReconstruction", static_cast<int>(AffineAlpha));
    glUniform1i(SpriteUseAssembledSourceULoc, assembledSlots != nullptr);
    if (assembledSlots)
    {
        glUniform1iv(SpriteAssembledSlotsULoc,NumSprites,assembledSlots);
        glActiveTexture(GL_TEXTURE4);
        glBindTexture(GL_TEXTURE_2D,OpaqueOBJAssemblyTex);
    }
    glUniform1i(SpriteFilterModeULoc, spriteFilterMode);
    glUniform1i(SpriteAffineSourceEnhancementOnlyULoc,
                affineSourceEnhancementOnly);
    glUniform1i(SpriteUseEnhancedSourceULoc, useEnhancedSpriteSource);
    if (useEnhancedSpriteSource)
        glUniform4iv(Parent.Uniforms.Get(SpriteShader, "uEnhancedSpriteSourceRegions"),
                     NumSprites, &EnhancedOBJSourceRegions[0][0]);
    glUniform1i(SpriteEnhancedSourceScaleULoc,
                useEnhancedSpriteSource
                    ? static_cast<GLint>(EnhancedSpriteSourceScale)
                    : 2);
    glUniform1i(SpriteLinearEnhancedSourceULoc,
                useEnhancedSpriteSource && linearEnhancedSource);
    glUniform1i(SpriteXBRZPresentationOnlyULoc, xbrzPresentationOnly);
    glUniform1i(SpriteAffineOBJPresentationCoverageModeULoc,
                affineOBJPresentationCoverageMode);
    glUniform1i(SpriteOrderedPresentationBandULoc,
                orderedPresentationBand);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);

    glBindBufferBase(GL_UNIFORM_BUFFER, 21, SpriteConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 24, SpriteScanlineConfigUBO);

    glBindBuffer(GL_UNIFORM_BUFFER, SpriteScanlineConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER,
                    ystart * sizeof(s32),
                    (yend - ystart) * sizeof(s32),
                    &SpriteScanlineConfig.uMosaicLine[ystart]);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,
                      targetFB ? targetFB : OBJLayerFB);
    glViewport(0, 0, renderWidth, renderHeight);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, SpriteTex);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput128Tex);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput256Tex);

    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, EnhancedSpriteTex);

    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * renderScale,
              renderWidth, (yend-ystart) * renderScale);

    // NOTE
    // this requires two passes for mosaic emulation, because mosaic flags get set for
    // transparent pixels too, and priority is only checked against opaque pixels

    glClearColor(0, 0, 0, 0);
    glClearDepth(1);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    const GLenum colorOnly = GL_COLOR_ATTACHMENT0;
    const GLenum normalBuffers[3] = {
        GL_COLOR_ATTACHMENT0,
        GL_COLOR_ATTACHMENT1,
        GL_COLOR_ATTACHMENT2,
    };
    if (orderedPresentationBand)
        glDrawBuffers(1, &colorOnly);
    else
        glDrawBuffers(3, normalBuffers);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (orderedPresentationBand)
    {
        // Reconstructed coverage is presentation alpha, not DS semantic
        // opacity. Retain every admitted normal affine OBJ by composing the
        // selected OAM set back-to-front at the subpixel grid. Premultiplied
        // source-over makes the result independent of transparent RGB and
        // avoids resolving each sprite separately against the same base.
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA,
                            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

        glUniform1i(SpriteRenderTransULoc, 0);
        RenderSprites(false, ystart, yend, affineOnly,
                      excludeOrdinaryEquivalentAffine,
                      includedSpriteMask, true);

        glDisable(GL_BLEND);
        glDrawBuffers(3, normalBuffers);
        glColorMaski(1, GL_TRUE, GL_TRUE, GL_FALSE, GL_TRUE);
        glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glUniform1i(SpriteOrderedPresentationBandULoc, 0);
        if (spriteFilterMode != 0)
            glUniform1i(SpriteFilterModeULoc, 0);
        if (affineSourceEnhancementOnly)
            glUniform1i(SpriteAffineSourceEnhancementOnlyULoc, 0);
        if (useEnhancedSpriteSource)
            glUniform1i(SpriteUseEnhancedSourceULoc, 0);
        if (linearEnhancedSource)
            glUniform1i(SpriteLinearEnhancedSourceULoc, 0);
        if (xbrzPresentationOnly)
            glUniform1i(SpriteXBRZPresentationOnlyULoc, 0);
        if (affineOBJPresentationCoverageMode != 0)
            glUniform1i(SpriteAffineOBJPresentationCoverageModeULoc, 0);
        glDisable(GL_SCISSOR_TEST);
        return;
    }

    glColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glColorMaski(2, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glDepthMask(GL_FALSE);

    if (SpriteUseMosaic)
    {
        glUniform1i(SpriteRenderTransULoc, 1);
        glColorMaski(1, GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);

        RenderSprites(false, ystart, yend, affineOnly,
                      excludeOrdinaryEquivalentAffine,
                      includedSpriteMask);
    }

    glUniform1i(SpriteRenderTransULoc, 0);
    glColorMaski(1, GL_FALSE, GL_FALSE, GL_TRUE, GL_FALSE);

    // Keep binary membership in flags.b. The red coverage channel is free
    // until the colour sprite pass. Combine overlapping masks here, without
    // submitting another full-size sprite framebuffer for presentation.
    const bool windowCoverage = !targetFB && !affineOnly && !affineSourceEnhancementOnly &&
        (DispCnt & 0x8000u) && renderScale > 1 && WholeSceneScaleHybridStrictAffineHighRes &&
        AffineAlpha != RendererSettings::AffineAlphaReconstruction::NativeMask;
    if (windowCoverage)
    {
        glUniform1i(SpriteAffineOBJPresentationCoverageModeULoc, kAffineOBJCoverageWindow);
        glColorMaski(2, GL_TRUE, GL_FALSE, GL_FALSE, GL_FALSE);
        glEnable(GL_BLEND);
        glBlendEquation(GL_MAX);
    }
    RenderSprites(true, ystart, yend, affineOnly,
                  excludeOrdinaryEquivalentAffine,
                  includedSpriteMask);
    if (windowCoverage)
    {
        glBlendEquation(GL_FUNC_ADD);
        glDisable(GL_BLEND);
        glUniform1i(SpriteAffineOBJPresentationCoverageModeULoc, affineOBJPresentationCoverageMode);
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_FALSE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    RenderSprites(false, ystart, yend, affineOnly,
                  excludeOrdinaryEquivalentAffine,
                  includedSpriteMask);

    if (spriteFilterMode != 0)
        glUniform1i(SpriteFilterModeULoc, 0);
    if (affineSourceEnhancementOnly)
        glUniform1i(SpriteAffineSourceEnhancementOnlyULoc, 0);
    if (useEnhancedSpriteSource)
        glUniform1i(SpriteUseEnhancedSourceULoc, 0);
    if (linearEnhancedSource)
        glUniform1i(SpriteLinearEnhancedSourceULoc, 0);
    if (xbrzPresentationOnly)
        glUniform1i(SpriteXBRZPresentationOnlyULoc, 0);
    if (affineOBJPresentationCoverageMode != 0)
        glUniform1i(SpriteAffineOBJPresentationCoverageModeULoc, 0);
    if (localizedCoverage)
        Parent.Uniforms.Set1i(SpriteShader, "uLocalizedCoverage", 0);

    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::DoRenderSpritesNative(int line)
{
    int ystart = LastSpriteLine;
    int yend = line;
    RecordSpriteRows(true, ystart, yend, true, 0);

    glUseProgram(SpriteShader);
    glUniform1i(SpriteOutputScaleULoc, 1);
    glUniform1i(SpriteUseAssembledSourceULoc,false);
    glUniform1i(SpriteFilterModeULoc, 0);
    glUniform1i(SpriteAffineSourceEnhancementOnlyULoc, 0);
    glUniform1i(SpriteUseEnhancedSourceULoc, 0);
    glUniform1i(SpriteEnhancedSourceScaleULoc, 2);
    glUniform1i(SpriteXBRZPresentationOnlyULoc, 0);
    glUniform1i(SpriteAffineOBJPresentationCoverageModeULoc, 0);
    glUniform1i(SpriteOrderedPresentationBandULoc, 0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);

    glBindBufferBase(GL_UNIFORM_BUFFER, 21, SpriteConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 24, SpriteScanlineConfigUBO);

    glBindBuffer(GL_UNIFORM_BUFFER, SpriteScanlineConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER,
                    ystart * sizeof(s32),
                    (yend - ystart) * sizeof(s32),
                    &SpriteScanlineConfig.uMosaicLine[ystart]);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, NativeOBJLayerFB);
    glViewport(0, 0, 256, 192);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, SpriteTex);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput128Tex);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput256Tex);

    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart, 256, (yend-ystart));

    glClearColor(0, 0, 0, 0);
    glClearDepth(1);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glColorMaski(2, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glDepthMask(GL_FALSE);

    if (SpriteUseMosaic)
    {
        glUniform1i(SpriteRenderTransULoc, 1);
        glColorMaski(1, GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);

        RenderSprites(false, ystart, yend);
    }

    glUniform1i(SpriteRenderTransULoc, 0);
    glColorMaski(1, GL_FALSE, GL_FALSE, GL_TRUE, GL_FALSE);

    RenderSprites(true, ystart, yend);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_FALSE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    RenderSprites(false, ystart, yend);

    glDisable(GL_SCISSOR_TEST);
}

bool GLRenderer2D::IsOrdinaryEquivalentAffineSprite(int sprite) const
{
    if (sprite < 0 || sprite >= NumSprites)
        return false;

    const auto& source = SpriteConfig.uOAM[sprite];
    if (source.Rotscale >= 32 || source.Type >= 2 ||
        source.OBJMode != 0 || source.Mosaic)
        return false;

    // Legacy xBRZ retains isolated affine roles through identity. Explicit
    // reconstruction uses the same geometric role and continuity policy for
    // every RGB provider; source color must not choose the composition route.

    const auto& matrix = SpriteConfig.uRotscale[source.Rotscale];
    return matrix[0] == 0x100 && matrix[1] == 0 &&
           matrix[2] == 0 && matrix[3] == 0x100;
}

void GLRenderer2D::GetOrdinaryEquivalentAffineSpriteMask(
    u32 (&mask)[4]) const
{
    mask[0] = mask[1] = mask[2] = mask[3] = 0;
    for (int sprite = 0; sprite < NumSprites; sprite++)
    {
        if (IsOrdinaryEquivalentAffineSprite(sprite))
            mask[sprite >> 5] |= 1u << (sprite & 31);
    }
}

void GLRenderer2D::RenderSprites(bool window, int ystart, int yend,
                                 bool affineOnly,
                                 bool excludeOrdinaryEquivalentAffine,
                                 const u32* includedSpriteMask,
                                 bool backToFront)
{
    if (window)
    {
        if (!(GPU2D.DispCnt & (1<<15)))
            return;
    }

    u16* vtxbuf = SpriteVtxData;
    int vtxnum = 0;

    // The color-only presentation pass uses source-over blending with depth
    // disabled. Match the depth pass: lower DS priority wins, then lower OAM
    // index. SpriteConfig stores the visible sprites in ascending OAM order.
    int drawOrder[128];
    if (backToFront)
    {
        int count = 0;
        for (int priority = 3; priority >= 0; --priority)
            for (int i = NumSprites - 1; i >= 0; --i)
                if (SpriteConfig.uOAM[i].BGPrio == static_cast<u32>(priority))
                    drawOrder[count++] = i;
    }

    for (int pass = 0; pass < NumSprites; pass++)
    {
        const int i = backToFront ? drawOrder[pass] : pass;
        auto& sprite = SpriteConfig.uOAM[i];

        if (includedSpriteMask &&
            (includedSpriteMask[i >> 5] & (1u << (i & 31))) == 0)
        {
            continue;
        }

        bool iswin = (sprite.OBJMode == 2);
        if (iswin != window)
            continue;
        if (affineOnly && !window && sprite.Rotscale == -1)
            continue;
        if (affineOnly && excludeOrdinaryEquivalentAffine &&
            IsOrdinaryEquivalentAffineSprite(i))
            continue;

        s32 xpos = sprite.Position[0];
        s32 ypos = sprite.Position[1];
        s32 boundwidth = sprite.BoundSize[0];
        s32 boundheight = sprite.BoundSize[1];

        bool yc0 = ((ypos + boundheight) > ystart) && (ypos < yend);
        // Positive positions already equal their wrapped position. Emitting
        // both copies was harmless with opaque/depth-tested writes, but the
        // ordered source-over path accumulates fractional coverage twice.
        bool yc1 = ((ypos & 0xFF) != ypos) &&
                   (((ypos & 0xFF) + boundheight) > ystart) &&
                   ((ypos & 0xFF) < yend);

        if (yc0)
        {
            s32 x0 = xpos, x1 = xpos + boundwidth;
            s32 y0 = ypos, y1 = ypos + boundheight;

            *vtxbuf++ = x0; *vtxbuf++ = y1; *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y0; *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y1; *vtxbuf++ = 1; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x0; *vtxbuf++ = y1; *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x0; *vtxbuf++ = y0; *vtxbuf++ = 0; *vtxbuf++ = 0; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y0; *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
            vtxnum += 6;
        }

        if (yc1)
        {
            ypos &= 0xFF;
            s32 x0 = xpos, x1 = xpos + boundwidth;
            s32 y0 = ypos, y1 = ypos + boundheight;

            *vtxbuf++ = x0; *vtxbuf++ = y1; *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y0; *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y1; *vtxbuf++ = 1; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x0; *vtxbuf++ = y1; *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x0; *vtxbuf++ = y0; *vtxbuf++ = 0; *vtxbuf++ = 0; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y0; *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
            vtxnum += 6;
        }
    }

    if (vtxnum == 0) return;

    glBindBuffer(GL_ARRAY_BUFFER, SpriteVtxBuffer);
    glBufferSubData(GL_ARRAY_BUFFER, 0, vtxnum * 5 * sizeof(u16), SpriteVtxData);

    glBindVertexArray(SpriteVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, vtxnum);
}

void GLRenderer2D::UpdateSemanticAffineOBJRoleContinuity()
{
    u64 nextMask[2] {};
    bool activeOAM[128] {};
    for (int sprite = 0; sprite < NumSprites; sprite++)
    {
        const auto& source = SpriteConfig.uOAM[sprite];
        const int oamIndex = SpriteOAMIndex[sprite];
        if (source.Rotscale == static_cast<u32>(-1) ||
            oamIndex < 0 || oamIndex >= 128)
        {
            continue;
        }

        activeOAM[oamIndex] = true;
        auto roleKey = BuildEnhancedOBJSourceKey(sprite);
        // This is a structural role key, not a cache-generation key. Palette
        // or source-pixel animation must not make a continuously rotating OAM
        // role jump reconstruction domains.
        roleKey.SourceGeneration = 0;
        roleKey.Algorithm = 0;
        roleKey.SourceEnhancement = 0;
        roleKey.SourceScale = 0;
        roleKey.EnhancementVersion = 0;
        const int word = oamIndex >> 6;
        const u64 bit = 1ull << (oamIndex & 63);
        const bool sameRole =
            (SemanticAffineOBJRoles.Mask[word] & bit) != 0 &&
            SemanticAffineOBJRoles.Keys[oamIndex] == roleKey &&
            SemanticAffineOBJRoles.Rotscale[oamIndex] == source.Rotscale;
        if (!sameRole)
            SemanticAffineOBJRoles.IdentityGrace[oamIndex] = 0;

        const bool transformed = !IsOrdinaryEquivalentAffineSprite(sprite);
        // Presentation choice: localized 2x uses the same identity membership
        // as bilinear. Stable ordinary-equivalent entries can stay in the
        // completed artwork instead of changing reconstruction just because
        // supersampling is enabled. This may change appearance when motion
        // starts/stops; the choice can be revisited independently of sampling.
        if (transformed)
        {
            // Bridge a brief exact-identity crossing without permanently
            // forcing a role which has stopped moving through the more
            // expensive isolated-affine presentation path.
            SemanticAffineOBJRoles.IdentityGrace[oamIndex] = 4;
        }
        const bool retainAsAffine =
            transformed ||
            (sameRole && SemanticAffineOBJRoles.IdentityGrace[oamIndex] > 0);
        if (retainAsAffine)
        {
            nextMask[word] |= bit;
            if (!transformed)
                SemanticAffineOBJRoles.IdentityGrace[oamIndex]--;
        }
        SemanticAffineOBJRoles.Keys[oamIndex] = roleKey;
        SemanticAffineOBJRoles.Rotscale[oamIndex] = source.Rotscale;
    }

    for (int oamIndex = 0; oamIndex < 128; oamIndex++)
    {
        if (!activeOAM[oamIndex])
            SemanticAffineOBJRoles.IdentityGrace[oamIndex] = 0;
    }
    SemanticAffineOBJRoles.Mask[0] = nextMask[0];
    SemanticAffineOBJRoles.Mask[1] = nextMask[1];
}

bool GLRenderer2D::IsSemanticAffineOBJRole(int sprite) const
{
    if (sprite < 0 || sprite >= NumSprites)
        return false;
    const int oamIndex = SpriteOAMIndex[sprite];
    if (oamIndex < 0 || oamIndex >= 128)
        return false;
    return (SemanticAffineOBJRoles.Mask[oamIndex >> 6] &
            (1ull << (oamIndex & 63))) != 0;
}

namespace
{
// Keeping the predicate on the command stream avoids stalling the emulator to
// read a GPU result. Compute-based filters need a CPU decision because OpenGL
// conditional rendering predicates raster operations only.
class ConditionalFilterDraw
{
public:
    explicit ConditionalFilterDraw(GLuint query) : Active(query != 0)
    {
        if (Active) glBeginConditionalRender(query, GL_QUERY_WAIT);
    }
    ~ConditionalFilterDraw() { if (Active) glEndConditionalRender(); }
    ConditionalFilterDraw(const ConditionalFilterDraw&) = delete;
    ConditionalFilterDraw& operator=(const ConditionalFilterDraw&) = delete;
private:
    bool Active;
};

bool AllocateFilterTexture(GLuint& texture, int width, int height)
{
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glDefaultTexParams(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    GLint allocated = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &allocated);
    if (allocated == width) return true;
    glDeleteTextures(1, &texture);
    texture = 0;
    return false;
}

bool FilterUnchanged(GLuint query)
{
    if (!query) return false;
    GLuint changed;
    glGetQueryObjectuiv(query, GL_QUERY_RESULT, &changed);
    return changed == 0;
}
}

bool GLRenderer2D::RenderOrdinaryOBJBandProducts(
    const WholeSceneOBJBandClassification& classification,
    int ystart,
    int yend,
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex,
    const WholeSceneOBJOperandPlan* operandPlan)
{
    OrdinaryOBJBandProducts = {};
    OrdinaryOBJOperandPlanHash = 0;
    OrdinaryOBJBandProductsValid = false;
    OrdinaryOBJBandScaledProductsValid = false;

    // The first product deliberately requires one coherent full-frame OAM
    // recipe. Scanline-qualified product lifetimes are a later milestone; do
    // not make a partial surface look authoritative by filling it with final-
    // frame state.
    if (ystart != 0 || yend != 192 ||
        !classification.Summary.RecipeReady ||
        classification.Summary.BandCount <= 0 ||
        classification.Summary.BandCount > WholeSceneOBJBandLimit ||
        static_cast<int>(classification.Bands.size()) !=
            classification.Summary.BandCount)
    {
        return false;
    }

    int presentationProductCount = classification.Summary.BandCount;
    if (operandPlan)
    {
        if (!operandPlan->Ready ||
            operandPlan->ClassificationHash !=
                classification.Summary.ClassificationHash)
        {
            return false;
        }
        for (const auto& operand : operandPlan->BackToFront)
        {
            if (operand.PresentationIndex >= 0)
            {
                presentationProductCount = std::max(
                    presentationProductCount,
                    operand.PresentationIndex + 1);
            }
        }
    }
    if (presentationProductCount <= 0 ||
        presentationProductCount > WholeSceneOBJPresentationProductLimit)
    {
        return false;
    }

    // Keep the bounded array out of ordinary frames. It is allocated only
    // after a debug consumer or the narrow affine-BG presentation path asks
    // the strict renderer to publish an admitted recipe.
    if (!OrdinaryOBJBandLayerTex)
    {
        glGenTextures(1, &OrdinaryOBJBandLayerTex);
        glBindTexture(GL_TEXTURE_2D_ARRAY, OrdinaryOBJBandLayerTex);
        glDefaultTexParams(GL_TEXTURE_2D_ARRAY);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, 256, 192,
                     WholeSceneOBJPresentationProductLimit * 3, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, nullptr);
    }
    if (!OrdinaryOBJBandLayerFB)
        glGenFramebuffers(1, &OrdinaryOBJBandLayerFB);

    const bool nearestSourcePresentation =
        sourceEnhancement ==
            StrictAffineSourceEnhancementDecision::Disabled;
    int sourceScale = nearestSourcePresentation
        ? ScaleFactor
        : StrictAffineCachedSourceScale(sourceEnhancement, ScaleFactor);
    if (sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::Spline36Inline)
    {
        sourceScale = CachedArtworkSourceScale(ScaleFactor);
    }
    const bool canScale = nearestSourcePresentation
        ? sourceScale > 1
        : (sourceScale == 2 || sourceScale == 4);
    bool allScaled = canScale;
    const int scaledWidth = 256 * sourceScale;
    const int scaledHeight = 192 * sourceScale;
    const bool scaledSizeChanged =
        OrdinaryOBJBandScaledWidth != static_cast<u32>(scaledWidth) ||
        OrdinaryOBJBandScaledHeight != static_cast<u32>(scaledHeight);
    const bool allocateScaledBand = canScale && !OrdinaryOBJBandScaledTex;
    if (allocateScaledBand)
        glGenTextures(1, &OrdinaryOBJBandScaledTex);
    if (canScale && (scaledSizeChanged || allocateScaledBand))
    {
        glBindTexture(GL_TEXTURE_2D_ARRAY, OrdinaryOBJBandScaledTex);
        glDefaultTexParams(GL_TEXTURE_2D_ARRAY);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8,
                     scaledWidth, scaledHeight,
                     WholeSceneOBJPresentationProductLimit,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    if (canScale && (scaledSizeChanged || allocateScaledBand))
    {
        for (auto& band : BandFilterHistory) band.Valid = false;
        OrdinaryOBJBandScaledWidth = scaledWidth;
        OrdinaryOBJBandScaledHeight = scaledHeight;
    }
    if (canScale && !OrdinaryOBJBandScaledFB)
        glGenFramebuffers(1, &OrdinaryOBJBandScaledFB);

    const int padRadius = StrictAffineCachedSourcePaddingRadius(sourceEnhancement);

    const GLenum buffers[] = {
        GL_COLOR_ATTACHMENT0,
        GL_COLOR_ATTACHMENT1,
        GL_COLOR_ATTACHMENT2,
    };
    for (int presentationIndex = 0;
         presentationIndex < presentationProductCount;
         presentationIndex++)
    {
        u32 includedSpriteMask[4] {};
        int includedCount = 0;
        if (presentationIndex < classification.Summary.BandCount)
        {
            for (const auto& member : classification.Members)
            {
                if (member.BandIndex != presentationIndex ||
                    member.RenderedIndex < 0 ||
                    member.RenderedIndex >= 128 ||
                    member.RejectionMask != OBJBandRejectNone)
                {
                    continue;
                }
                includedSpriteMask[member.RenderedIndex >> 5] |=
                    1u << (member.RenderedIndex & 31);
                includedCount++;
            }
            if (includedCount !=
                classification.Bands[presentationIndex].MemberCount)
            {
                return false;
            }
        }
        else
        {
            const auto productOperand = std::find_if(
                operandPlan->BackToFront.begin(),
                operandPlan->BackToFront.end(),
                [presentationIndex](const WholeSceneOBJOperand& operand)
                {
                    return operand.PresentationIndex == presentationIndex;
                });
            if (productOperand == operandPlan->BackToFront.end() ||
                productOperand->Kind !=
                    WholeSceneOBJOperandKind::SemiTransparentOBJ)
            {
                return false;
            }
            for (const auto& member : classification.Members)
            {
                if (member.OAMIndex < 0 || member.OAMIndex >= 128 ||
                    member.RenderedIndex < 0 ||
                    member.RenderedIndex >= 128)
                {
                    continue;
                }
                const int word = member.OAMIndex >> 6;
                const u64 bit = 1ull << (member.OAMIndex & 63);
                if ((productOperand->OAMMask[word] & bit) == 0)
                    continue;
                includedSpriteMask[member.RenderedIndex >> 5] |=
                    1u << (member.RenderedIndex & 31);
                includedCount++;
            }
            if (includedCount == 0)
                return false;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, OrdinaryOBJBandLayerFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                             NativeOBJDepthTex, 0);
        for (int component = 0; component < 3; component++)
        {
            glFramebufferTextureLayer(
                GL_FRAMEBUFFER,
                GL_COLOR_ATTACHMENT0 + component,
                OrdinaryOBJBandLayerTex,
                0,
                presentationIndex * 3 + component);
        }
        glDrawBuffers(3, buffers);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) !=
            GL_FRAMEBUFFER_COMPLETE)
        {
            return false;
        }

        // Render directly from the compact OAM member mask. This preserves
        // the ordinary sprites' native depth/OAM ordering inside the band and
        // retains pixels hidden by affine OBJ or BG in the completed native
        // winner map. No BG, affine OBJ or final-frame underlay is copied in.
        RenderSpritesToLayer(0,
                             192,
                             0,
                             false,
                             false,
                             OrdinaryOBJBandLayerFB,
                             false,
                             1,
                             false,
                             false,
                             false,
                             0,
                             includedSpriteMask);

        if (!canScale)
            continue;

        auto& history = BandFilterHistory[presentationIndex];
        const std::array<int, 5> settings = {sourceScale, int(sourceEnhancement),
            sourceModelIndex, int(AffineAlpha), NNEDI3PremultipliedRGB};
        auto& source = BandInputHistory[presentationIndex];
        const u64 previous = source.Revision;
        InputScratch.clear();
        if (!nearestSourcePresentation && AppendSpriteInputs(includedSpriteMask))
        {
            if (FinishInputSnapshot(source) == previous && history.Valid && history.Settings == settings)
            {
                ++BandReuseCount;
                continue;
            }
        }
        else
            source.Revision = 0;

        if (nearestSourcePresentation)
        {
            BandFilterHistory[presentationIndex].Valid = false;
            // Geometry-only strict affine keeps ordinary UI/text bands on
            // native nearest texels while affine groups are rerasterized on
            // the output grid. This is an integer nearest expansion of the
            // completed ordinary band, not a selected-scaler reconstruction.
            glBindFramebuffer(GL_READ_FRAMEBUFFER,
                              OrdinaryOBJBandLayerFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,
                              OrdinaryOBJBandScaledFB);
            glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,
                                      GL_COLOR_ATTACHMENT0,
                                      OrdinaryOBJBandScaledTex,
                                      0,
                                      presentationIndex);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            glBlitFramebuffer(0, 0, 256, 192,
                              0, 0, scaledWidth, scaledHeight,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            continue;
        }

        // Copy this band's completed native color into a regular 2D texture.
        // The scaler sees the assembled band as one input, never one sprite at
        // a time, while the color/flags/coverage source triplet remains intact
        // for later semantic-compositor work.
        glBindFramebuffer(GL_READ_FRAMEBUFFER, OrdinaryOBJBandLayerFB);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ArtCNNOutputFB);
        glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                             NativeOrdinaryOBJRGBATex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glBlitFramebuffer(0, 0, 256, 192,
                          0, 0, 256, 192,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);

        const GLuint bandColor = NativeOrdinaryOBJRGBATex;
        const GLuint query = CompareFilterInputs(history, settings, &bandColor, 1);
        history.Settings = settings;
        history.Valid = false;
        // The band owns its scaled array slice. Retain its native color too,
        // handing the next producer a scratch texture instead of copying pixels.
        if (history.Inputs[0] || AllocateFilterTexture(history.Inputs[0], 256, 192))
            std::swap(history.Inputs[0], NativeOrdinaryOBJRGBATex);
        const bool rasterOnly =
            (sourceEnhancement == StrictAffineSourceEnhancementDecision::Spline36Inline ||
             sourceEnhancement == StrictAffineSourceEnhancementDecision::Spline36CachedAffineSources) &&
            AffineAlpha != RendererSettings::AffineAlphaReconstruction::NNEDI3;
        if (!rasterOnly && FilterUnchanged(query))
        {
            history.Valid = history.Inputs[0] != 0;
            continue;
        }
        ConditionalFilterDraw filter(rasterOnly ? query : 0);

        // Match the isolated affine-OBJ input conditioning for the selected
        // scaler. Only meaningless RGB beneath transparent source texels is
        // extended; native source alpha and band membership stay unchanged.
        glUseProgram(TransparentRGBPadShader);
        GLint sourceSizeLoc = Parent.Uniforms.Get(TransparentRGBPadShader,
                                                   "uSourceSize");
        if (sourceSizeLoc >= 0)
            glUniform2i(sourceSizeLoc, 256, 192);
        GLint padRadiusLoc = Parent.Uniforms.Get(TransparentRGBPadShader,
                                                 "uPadRadius");
        if (padRadiusLoc >= 0)
            glUniform1i(padRadiusLoc, padRadius);
        GLint precomposeBackdropLoc = Parent.Uniforms.Get(
            TransparentRGBPadShader, "uPrecomposeBackdrop");
        if (precomposeBackdropLoc >= 0)
            glUniform1i(precomposeBackdropLoc, false);
        RenderFullscreenPassToTexture(TransparentRGBPadShader,
                                      NativeOrdinaryOBJPreparedTex,
                                      256,
                                      192,
                                      bandColor,
                                      0);

        const bool scaled = RenderStrictAffineCachedRGB(sourceEnhancement,
            sourceModelIndex, NativeOrdinaryOBJPreparedTex,
            UpscaledOrdinaryOBJRGBATex, 256, 192, sourceScale);
        if (!scaled)
        {
            allScaled = false;
            continue;
        }

        if (!ReconstructAffineAlpha(NativeOrdinaryOBJPreparedTex, UpscaledOrdinaryOBJRGBATex,
                                    UpscaledOrdinaryOBJRGBATex, 256, 192, sourceScale, sourceEnhancement))
        {
            allScaled = false;
            continue;
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OrdinaryOBJBandScaledFB);
        glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,
                                  GL_COLOR_ATTACHMENT0,
                                  OrdinaryOBJBandScaledTex,
                                  0,
                                  presentationIndex);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, ArtCNNOutputFB);
            glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                 UpscaledOrdinaryOBJRGBATex, 0);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OrdinaryOBJBandScaledFB);
            glBlitFramebuffer(0, 0, scaledWidth, scaledHeight,
                              0, 0, scaledWidth, scaledHeight,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        history.Valid = history.Inputs[0] != 0;
    }

    OrdinaryOBJBandProducts = classification;
    OrdinaryOBJOperandPlanHash = operandPlan ? operandPlan->PlanHash : 0;
    OrdinaryOBJBandProductsValid = true;
    OrdinaryOBJBandScaledProductsValid = allScaled;
    return true;
}

u64 GLRenderer2D::UpdateResolvedOrdinaryOBJArtwork(const u32* includedSprites, u64 oamHash)
{
    const bool sameLayout = ResolvedOrdinaryOBJLayoutWork == ResolvedOrdinaryOBJLayout;
    if (ResolvedOrdinaryOBJArtworkChecked && sameLayout &&
        ResolvedOrdinaryOBJCheckedGeneration == SpriteSourceGeneration &&
        ResolvedOrdinaryOBJCheckedOAMHash == oamHash)
        return ResolvedOrdinaryOBJArtworkGeneration;

    auto& pixels = ResolvedOrdinaryOBJArtworkWork;
    pixels.clear();
    const u32 mask = (SpriteConfig.uVRAMMask << 10) | 0x3FF;
    const auto untracked = [&]() {
        // Unsupported CPU inputs still use the existing GPU producer, but
        // cannot reuse an earlier presentation product.
        ResolvedOrdinaryOBJArtworkChecked = false;
        return ++ResolvedOrdinaryOBJArtworkGeneration;
    };
    if (UploadedOBJVRAM.size() != static_cast<size_t>(mask) + 1)
        return untracked();
    for (int i = 0; i < NumSprites; ++i)
    {
        if (!(includedSprites[i >> 5] & (1u << (i & 31)))) continue;
        const auto& source = SpriteConfig.uOAM[i];
        const int width = source.Size[0], height = source.Size[1];
        if (width <= 0 || height <= 0 || width > 64 || height > 64 || source.Type >= 2 ||
            (source.Type == 0 && (source.PalOffset > 240 || (source.PalOffset & 15))) ||
            (source.Type == 1 && source.PalOffset > 16))
            return untracked();
        for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            // Same native inputs as SpritePreShader, including transparent
            // RGB and the palette's high green bit. Native history remains
            // keyed by SpriteSourceGeneration, never this artwork revision.
            const bool eightBit = source.Type == 1;
            const u32 address = source.TileOffset + (x >> 3) * (eightBit ? 64 : 32) +
                (y >> 3) * source.TileStride + (y & 7) * (eightBit ? 8 : 4) +
                (eightBit ? (x & 7) : ((x & 7) >> 1));
            u32 index = UploadedOBJVRAM[address & mask];
            if (!eightBit) index = (index >> ((x & 1) * 4)) & 15;
            const u32 paletteIndex = eightBit ? source.PalOffset * 256 + index : source.PalOffset + index;
            pixels.push_back(UploadedOBJPalette[paletteIndex] | (index ? 1u << 16 : 0u));
        }
    }
    if (!ResolvedOrdinaryOBJArtworkChecked || !sameLayout || pixels != ResolvedOrdinaryOBJArtwork)
    {
        ResolvedOrdinaryOBJArtwork = pixels;
        ResolvedOrdinaryOBJLayout = ResolvedOrdinaryOBJLayoutWork;
        ++ResolvedOrdinaryOBJArtworkGeneration;
    }
    ResolvedOrdinaryOBJArtworkChecked = true;
    ResolvedOrdinaryOBJCheckedGeneration = SpriteSourceGeneration;
    ResolvedOrdinaryOBJCheckedOAMHash = oamHash;
    return ResolvedOrdinaryOBJArtworkGeneration;
}

bool GLRenderer2D::EnsureResolvedOrdinaryOBJNativeLayer()
{
    // These native attachments have the engine's lifetime. Sprite movement
    // changes their contents, and output scaling resizes a separate texture.
    if (ResolvedOrdinaryOBJNativeLayerFB)
        return true;

    GLuint texture = 0;
    glGenTextures(1, &texture);
    if (!texture) return false;
    glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
    glDefaultTexParams(GL_TEXTURE_2D_ARRAY);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, 256, 192, 3, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    GLuint framebuffer = 0;
    glGenFramebuffers(1, &framebuffer);
    if (framebuffer)
    {
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, NativeOBJDepthTex, 0);
        const GLenum buffers[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
        for (int i = 0; i < 3; ++i)
            glFramebufferTextureLayer(GL_FRAMEBUFFER, buffers[i], texture, 0, i);
        glDrawBuffers(3, buffers);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
        {
            ResolvedOrdinaryOBJNativeLayerTex = texture;
            ResolvedOrdinaryOBJNativeLayerFB = framebuffer;
            return true;
        }
        glDeleteFramebuffers(1, &framebuffer);
    }
    glDeleteTextures(1, &texture);
    return false;
}

bool GLRenderer2D::RenderResolvedOrdinaryOBJProduct(
    int ystart,
    int yend,
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex,
    bool separateWindow)
{
    if (ystart != 0 || yend != 192)
    {
        WholeSceneTrace.StrictAffineResolvedOBJRejectionMask |=
            StrictAffineResolvedOBJRejectRange;
        return false;
    }

    u32 includedSpriteMask[4] {};
    int includedCount = 0;
    u64 ordinaryOAMHash = 1469598103934665603ull;
    ResolvedOrdinaryOBJLayoutWork.clear();
    auto hashValue = [this](u64& hash, u64 value)
    {
        ResolvedOrdinaryOBJLayoutWork.push_back(static_cast<u32>(value));
        constexpr u64 kFNVPrime = 1099511628211ull;
        for (int byte = 0; byte < 8; byte++)
        {
            hash ^= (value >> (byte * 8)) & 0xFFu;
            hash *= kFNVPrime;
        }
    };
    for (int sprite = 0; sprite < NumSprites; sprite++)
    {
        const auto& source = SpriteConfig.uOAM[sprite];

        if (source.Rotscale != static_cast<u32>(-1))
            continue;

        // A proven independent mask stays in the original semantic layer.
        if (separateWindow && source.OBJMode == 2)
            continue;

        // This first resolved-surface slice preserves the compositor's normal
        // and mode-1 material equations. OBJ windows, mosaic, bitmap material
        // alpha and capture-backed sources need additional product metadata;
        // do not silently flatten them into presentation RGBA.
        if (source.OBJMode == 2 || source.OBJMode == 3 ||
            source.Mosaic || source.Type >= 2)
        {
            WholeSceneTrace.StrictAffineResolvedOBJRejectionMask |=
                StrictAffineResolvedOBJRejectUnsupportedSprite;
            return false;
        }

        includedSpriteMask[sprite >> 5] |= 1u << (sprite & 31);
        includedCount++;
        hashValue(ordinaryOAMHash, static_cast<u32>(sprite));
        hashValue(ordinaryOAMHash, static_cast<u32>(SpriteOAMIndex[sprite]));
        hashValue(ordinaryOAMHash, static_cast<u32>(source.Position[0]));
        hashValue(ordinaryOAMHash, static_cast<u32>(source.Position[1]));
        hashValue(ordinaryOAMHash, source.Flip[0]);
        hashValue(ordinaryOAMHash, source.Flip[1]);
        hashValue(ordinaryOAMHash, static_cast<u32>(source.Size[0]));
        hashValue(ordinaryOAMHash, static_cast<u32>(source.Size[1]));
        hashValue(ordinaryOAMHash, static_cast<u32>(source.BoundSize[0]));
        hashValue(ordinaryOAMHash, static_cast<u32>(source.BoundSize[1]));
        hashValue(ordinaryOAMHash, source.OBJMode);
        hashValue(ordinaryOAMHash, source.Type);
        hashValue(ordinaryOAMHash, source.PalOffset);
        hashValue(ordinaryOAMHash, source.TileOffset);
        hashValue(ordinaryOAMHash, source.TileStride);
        hashValue(ordinaryOAMHash, source.BGPrio);
        hashValue(ordinaryOAMHash, source.Mosaic);
    }
    if (includedCount == 0)
    {
        WholeSceneTrace.StrictAffineResolvedOBJRejectionMask |=
            StrictAffineResolvedOBJRejectNoOrdinaryOBJ;
        return false;
    }

    int sourceScale = StrictAffineCachedSourceScale(sourceEnhancement,
                                                     ScaleFactor);
    if (sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::Spline36Inline)
    {
        sourceScale = CachedArtworkSourceScale(ScaleFactor);
    }
    if (ScaleFactor < 2 || (sourceScale != 2 && sourceScale != 4))
    {
        WholeSceneTrace.StrictAffineResolvedOBJRejectionMask |=
            StrictAffineResolvedOBJRejectScale;
        return false;
    }

    const int scaledWidth = 256 * sourceScale;
    const int scaledHeight = 192 * sourceScale;
    ResolvedOrdinaryOBJProductKey productKey;
    productKey.SourceGeneration = UpdateResolvedOrdinaryOBJArtwork(includedSpriteMask, ordinaryOAMHash);
    productKey.OrdinaryOAMHash = ordinaryOAMHash;
    productKey.SourceEnhancement = static_cast<u32>(sourceEnhancement);
    productKey.SourceModelIndex = sourceModelIndex;
    productKey.SourceScale = static_cast<u32>(sourceScale);
    productKey.Width = static_cast<u32>(scaledWidth);
    productKey.Height = static_cast<u32>(scaledHeight);
    productKey.AlphaTreatment = 3 + static_cast<u32>(AffineAlpha);
    if (NNEDI3PremultipliedRGB) productKey.AlphaTreatment += 16;
    if (ResolvedOrdinaryOBJValid &&
        ResolvedOrdinaryOBJKey == productKey &&
        ResolvedOrdinaryOBJTex != 0)
    {
        WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReused = true;
        return true;
    }
    ResolvedOrdinaryOBJValid = false;

    if (!EnsureResolvedOrdinaryOBJNativeLayer())
    {
        WholeSceneTrace.StrictAffineResolvedOBJRejectionMask |=
            StrictAffineResolvedOBJRejectStorage;
        return false;
    }

    const bool scaledSizeChanged =
        ResolvedOrdinaryOBJWidth != static_cast<u32>(scaledWidth) ||
        ResolvedOrdinaryOBJHeight != static_cast<u32>(scaledHeight);
    const bool allocateScaled = !ResolvedOrdinaryOBJTex;
    if (allocateScaled)
        glGenTextures(1, &ResolvedOrdinaryOBJTex);
    if (scaledSizeChanged || allocateScaled)
    {
        glBindTexture(GL_TEXTURE_2D, ResolvedOrdinaryOBJTex);
        glDefaultTexParams(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                     scaledWidth, scaledHeight, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    ResolvedOrdinaryOBJWidth = scaledWidth;
    ResolvedOrdinaryOBJHeight = scaledHeight;
    if (!ResolvedOrdinaryOBJFB)
        glGenFramebuffers(1, &ResolvedOrdinaryOBJFB);

    // Resolve all ordinary sprites together. OAM priority/order happens once
    // here, while affine entries remain available in the independent semantic
    // all-OBJ raster used by the merge pass.
    RenderSpritesToLayer(0, 192, 0, false, false,
                         ResolvedOrdinaryOBJNativeLayerFB, false, 1,
                         false, false, false, 0,
                         includedSpriteMask);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, ResolvedOrdinaryOBJNativeLayerFB);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         NativeOrdinaryOBJRGBATex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glBlitFramebuffer(0, 0, 256, 192,
                      0, 0, 256, 192,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);

    const int padRadius = StrictAffineCachedSourcePaddingRadius(sourceEnhancement);

    glUseProgram(TransparentRGBPadShader);
    Parent.Uniforms.Set2i(TransparentRGBPadShader, "uSourceSize", 256, 192);
    Parent.Uniforms.Set1i(TransparentRGBPadShader, "uPadRadius", padRadius);
    Parent.Uniforms.Set1i(TransparentRGBPadShader, "uPrecomposeBackdrop", 0);
    RenderFullscreenPassToTexture(TransparentRGBPadShader,
                                  NativeOrdinaryOBJPreparedTex,
                                  256,
                                  192,
                                  NativeOrdinaryOBJRGBATex,
                                  0);

    const bool scaled = RenderStrictAffineCachedRGB(sourceEnhancement,
        sourceModelIndex, NativeOrdinaryOBJPreparedTex,
        UpscaledOrdinaryOBJRGBATex, 256, 192, sourceScale);
    if (!scaled)
    {
        WholeSceneTrace.StrictAffineResolvedOBJRejectionMask |=
            StrictAffineResolvedOBJRejectRGBScale;
        return false;
    }

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ResolvedOrdinaryOBJFB);
    glFramebufferTexture(GL_DRAW_FRAMEBUFFER,
                         GL_COLOR_ATTACHMENT0,
                         ResolvedOrdinaryOBJTex,
                         0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    if (!ReconstructAffineAlpha(NativeOrdinaryOBJPreparedTex, UpscaledOrdinaryOBJRGBATex,
                                ResolvedOrdinaryOBJTex, 256, 192, sourceScale, sourceEnhancement))
    {
        WholeSceneTrace.StrictAffineResolvedOBJRejectionMask |= StrictAffineResolvedOBJRejectAlphaScale;
        return false;
    }
    ResolvedOrdinaryOBJKey = productKey;
    ResolvedOrdinaryOBJValid = true;
    return true;
}

// The localized compositor replaces part of an already filtered screen.
// Preserve the ordinary sprite plane there, including sprites behind BGs.
// One OAM version must cover the frame for this cached product.
bool GLRenderer2D::PrepareLocalizedOrdinaryOBJ(int left, int top, int right, int bottom, int model)
{
    if (SpriteBandCount || SpriteBandsInvalid) return false;
    for (int i=0; i<NumSprites; ++i)
    {
        const auto& sprite=SpriteConfig.uOAM[i];
        if (sprite.Rotscale!=~0u) continue;
        const int x=int(sprite.Position[0]), y=int(sprite.Position[1])&255;
        const int w=int(sprite.BoundSize[0]), h=int(sprite.BoundSize[1]);
        // Include one native texel of filter support, also across Y wrap.
        if (x>right || x+w<left || ((y>bottom || y+h<top) && y+h-256<top)) continue;
        WholeSceneTrace.StrictAffineResolvedOBJRequested=true;
        const bool ready=RenderResolvedOrdinaryOBJProduct(
            0,192,CurrentStrictAffineOrdinaryScalingDecision(true),model);
        WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReady=ready;
        return ready;
    }
    return false;
}

void GLRenderer2D::RenderResolvedOBJMerge(GLuint semanticOBJLayerTex)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, StrictAffineOBJLayerFB);
    const GLenum buffers[] = {
        GL_COLOR_ATTACHMENT0,
        GL_COLOR_ATTACHMENT1,
        GL_COLOR_ATTACHMENT2,
    };
    glDrawBuffers(3, buffers);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glViewport(0, 0, ScreenW, ScreenH);

    glUseProgram(ResolvedOBJMergeShader);
    glUniform1i(ResolvedOBJMergeScaleULoc, ScaleFactor);
    Parent.Uniforms.Set1i(ResolvedOBJMergeShader, "uPointRGB", ResolvedOrdinaryOBJKey.SourceEnhancement ==
        static_cast<u32>(StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources));
    Parent.Uniforms.Set1i(ResolvedOBJMergeShader, "uPointAlpha", !UseLinearCachedArtworkAlpha(AffineAlpha));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, semanticOBJLayerTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, ResolvedOrdinaryOBJTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D_ARRAY, ResolvedOrdinaryOBJNativeLayerTex);
    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2 * 3);
    glActiveTexture(GL_TEXTURE0);
}

void GLRenderer2D::RenderOrdinaryOBJBandPresentation(GLuint baseTex,
                                                       GLuint targetFB,
                                                       int ystart,
                                                       int yend,
                                                       int bandIndex,
                                                       GLuint presentationTex,
                                                       bool useSeparateCoverage,
                                                       bool useSubpixelPresentation,
                                                       bool usePremultipliedPresentation,
                                                       int objPriority)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glViewport(0, 0, ScreenW, ScreenH);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * ScaleFactor, ScreenW,
              (yend - ystart) * ScaleFactor);

    glUseProgram(OrdinaryOBJBandPresentationShader);
    glBindBufferBase(GL_UNIFORM_BUFFER, 22, ScanlineConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 23, CompositorConfigUBO);
    GLint scaleLoc = Parent.Uniforms.Get(
        OrdinaryOBJBandPresentationShader, "uScaleFactor");
    if (scaleLoc >= 0)
        glUniform1i(scaleLoc, ScaleFactor);
    GLint objPriorityLoc = Parent.Uniforms.Get(
        OrdinaryOBJBandPresentationShader, "uOBJPriority");
    if (objPriorityLoc >= 0)
        glUniform1i(objPriorityLoc, objPriority);
    GLint bandLayerLoc = Parent.Uniforms.Get(
        OrdinaryOBJBandPresentationShader, "uBandLayer");
    if (bandLayerLoc >= 0)
        glUniform1i(bandLayerLoc, bandIndex);
    GLint separateCoverageLoc = Parent.Uniforms.Get(
        OrdinaryOBJBandPresentationShader, "uUseSeparateCoverage");
    if (separateCoverageLoc >= 0)
        glUniform1i(separateCoverageLoc, useSeparateCoverage);
    GLint subpixelPresentationLoc = Parent.Uniforms.Get(
        OrdinaryOBJBandPresentationShader, "uUseSubpixelPresentation");
    if (subpixelPresentationLoc >= 0)
        glUniform1i(subpixelPresentationLoc, useSubpixelPresentation);
    GLint premultipliedPresentationLoc = Parent.Uniforms.Get(
        OrdinaryOBJBandPresentationShader,
        "uUsePremultipliedPresentation");
    if (premultipliedPresentationLoc >= 0)
        glUniform1i(premultipliedPresentationLoc,
                    usePremultipliedPresentation);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, baseTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_ARRAY,
                  presentationTex ? presentationTex :
                                    OrdinaryOBJBandScaledTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, UpscaledMetaTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2 * 3);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_SCISSOR_TEST);
    OrdinaryOBJBandPresentationConsumed = true;
}

void GLRenderer2D::RenderOrdinaryOBJSpecialComposite(GLuint baseTex,
                                                      GLuint targetFB,
                                                      int ystart,
                                                      int yend,
                                                      int presentationIndex,
                                                      int objPriority,
                                                      bool useSubpixelPresentation)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glViewport(0, 0, ScreenW, ScreenH);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * ScaleFactor, ScreenW,
              (yend - ystart) * ScaleFactor);

    glUseProgram(OrdinaryOBJSpecialCompositeShader);
    glBindBufferBase(GL_UNIFORM_BUFFER, 22, ScanlineConfigUBO);
    GLint scaleLoc = Parent.Uniforms.Get(
        OrdinaryOBJSpecialCompositeShader, "uScaleFactor");
    if (scaleLoc >= 0)
        glUniform1i(scaleLoc, ScaleFactor);
    GLint objPriorityLoc = Parent.Uniforms.Get(
        OrdinaryOBJSpecialCompositeShader, "uOBJPriority");
    if (objPriorityLoc >= 0)
        glUniform1i(objPriorityLoc, objPriority);
    GLint subpixelLoc = Parent.Uniforms.Get(
        OrdinaryOBJSpecialCompositeShader, "uUseSubpixelPresentation");
    if (subpixelLoc >= 0)
        glUniform1i(subpixelLoc, useSubpixelPresentation);
    GLint evaLoc = Parent.Uniforms.Get(OrdinaryOBJSpecialCompositeShader,
                                        "uEVA");
    GLint evbLoc = Parent.Uniforms.Get(OrdinaryOBJSpecialCompositeShader,
                                        "uEVB");
    if (evaLoc >= 0)
        glUniform1i(evaLoc, EVA);
    if (evbLoc >= 0)
        glUniform1i(evbLoc, EVB);
    GLint usePresentationLoc = Parent.Uniforms.Get(
        OrdinaryOBJSpecialCompositeShader, "uUsePresentation");
    GLint presentationLayerLoc = Parent.Uniforms.Get(
        OrdinaryOBJSpecialCompositeShader, "uPresentationLayer");
    if (usePresentationLoc >= 0)
        glUniform1i(usePresentationLoc, presentationIndex >= 0);
    if (presentationLayerLoc >= 0)
        glUniform1i(presentationLayerLoc,
                    std::max(presentationIndex, 0));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, baseTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_ARRAY, StrictAffineOBJLayerTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D_ARRAY,
                  useSubpixelPresentation
                      ? StrictAffineSupersamplePresentationOBJLayerTex
                      : OrdinaryOBJBandScaledTex);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, UpscaledMetaTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2 * 3);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_SCISSOR_TEST);
}

GLRenderer2D::OrderedOBJPresentationPolicy
GLRenderer2D::BuildOrderedOBJPresentationPolicy(
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    bool enhancedOBJReady,
    bool reconstructedContour) const
{
    OrderedOBJPresentationPolicy policy;
    const bool spline36 = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::Spline36Inline;
    const bool nnedi3 = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources;
    const bool xbrz = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources;
    const bool cached = IsStrictAffineCachedSource(sourceEnhancement);
    const bool scalerAlpha = xbrz || nnedi3;

    // Strict affine geometry does not require reconstructed source edges.
    // The capture-backed promotion uses this policy as well as path 12, so a
    // disabled source enhancer must still expose native nearest color/alpha
    // to output-grid affine placement instead of disabling the promotion.
    if (sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::Disabled)
    {
        policy.OutputGridCoverageMode = kAffineOBJCoverageNativeAlpha;
        policy.SubpixelCoverageMode = kAffineOBJCoverageNativeAlpha;
        return policy;
    }

    policy.SpriteFilterMode = spline36 ? 1 : 0;
    policy.UseEnhancedSource = cached && enhancedOBJReady;
    policy.LinearSubpixelSource = cached && UseLinearCachedArtworkRGB(CachedArtworkPlacement::SpriteSupersample2x, xbrz);

    if (policy.UseEnhancedSource)
    {
        policy.OutputGridCoverageMode = policy.SubpixelCoverageMode = 9;
        return policy;
    }

    // Retain native/source contour fallback when no reconstructed product is
    // available. Output-grid and localized-subpixel placement share this policy.
    const int contourMode = scalerAlpha
        ? kAffineOBJCoverageScalerContour
        : kAffineOBJCoverageSpline36Contour;
    if (reconstructedContour && !xbrz)
    {
        policy.OutputGridCoverageMode = contourMode;
    }
    else
    {
        policy.OutputGridCoverageMode =
            ChooseAffineOBJOutputGridCoverageMode(xbrz);
    }

    policy.SubpixelCoverageMode = reconstructedContour && !xbrz
        ? contourMode
        : ChooseAffineOBJSubpixelCoverageMode(scalerAlpha);
    return policy;
}

GLuint GLRenderer2D::RenderOrderedOBJPresentationRecipe(
    const WholeSceneCompositorRecipe& recipe,
    std::size_t firstOperand,
    int ystart,
    int yend,
    const OrderedOBJPresentationPolicy& policy)
{
    const bool requiresSubpixel2x =
        WholeSceneCompositorRecipePresentationCount(
            recipe,
            WholeSceneCompositorPresentationKind::AffineSubpixel2x) != 0 ||
        WholeSceneCompositorRecipePresentationCount(
            recipe,
            WholeSceneCompositorPresentationKind::
                DSSpecialEffectSubpixel2x) != 0;
    if (requiresSubpixel2x &&
        !EnsureStrictAffineSupersampleTargets(ScreenW * 2, ScreenH * 2))
    {
        return 0;
    }

    GLuint orderedCurrentTex = StrictAffineCandidateTex;
    GLuint orderedNextFB = OutputFB;
    auto advanceOrderedTarget = [&]()
    {
        if (orderedCurrentTex == StrictAffineCandidateTex)
        {
            orderedCurrentTex = OutputTex;
            orderedNextFB = StrictAffineCandidateFB;
        }
        else
        {
            orderedCurrentTex = StrictAffineCandidateTex;
            orderedNextFB = OutputFB;
        }
    };
    auto buildRenderedMask =
        [&](const WholeSceneCompositorInputProduct& operand,
            u32 (&spriteMask)[4])
    {
        spriteMask[0] = spriteMask[1] = spriteMask[2] = spriteMask[3] = 0;
        for (int sprite = 0; sprite < NumSprites; sprite++)
        {
            const int oamIndex = SpriteOAMIndex[sprite];
            if (oamIndex < 0 || oamIndex >= 128)
                continue;
            const int word = oamIndex >> 6;
            const u64 bit = 1ull << (oamIndex & 63);
            if ((operand.OAMMask[word] & bit) != 0)
                spriteMask[sprite >> 5] |= 1u << (sprite & 31);
        }
    };

    for (std::size_t inputIndex = 1;
         inputIndex < recipe.Inputs.size();
         inputIndex++)
    {
        const std::size_t operandIndex = inputIndex - 1;
        if (operandIndex < firstOperand)
            continue;

        const auto& operand = recipe.Inputs[inputIndex];
        if (operand.Kind == WholeSceneCompositorInputKind::OrdinaryOBJBand)
        {
            RenderOrdinaryOBJBandPresentation(orderedCurrentTex,
                                               orderedNextFB,
                                               ystart,
                                               yend,
                                               operand.ProductIndex);
            advanceOrderedTarget();
            continue;
        }

        u32 spriteMask[4] {};
        buildRenderedMask(operand, spriteMask);
        if (operand.Kind == WholeSceneCompositorInputKind::AffineOBJGroup)
        {
            const bool useSubpixelPresentation =
                operand.PresentationKind ==
                    WholeSceneCompositorPresentationKind::AffineSubpixel2x;
            const GLuint presentationFB = useSubpixelPresentation
                ? StrictAffineSupersamplePresentationOBJLayerFB
                : AffinePresentationOBJLayerFB;
            const int targetScale = useSubpixelPresentation
                ? ScaleFactor * 2 : ScaleFactor;
            const int coverageMode = useSubpixelPresentation
                ? policy.SubpixelCoverageMode
                : policy.OutputGridCoverageMode;
            int assembledSlots[128];
            const bool assembled = policy.UseEnhancedSource && firstOperand == 0 &&
                WholeSceneScaleHybridStrictAffineOpaqueAssemblies &&
                PrepareOpaqueOBJAssemblies(spriteMask, assembledSlots, ystart, yend);
            RenderSpritesToLayer(ystart,
                                 yend,
                                 policy.SpriteFilterMode,
                                 true,
                                 policy.UseEnhancedSource,
                                 presentationFB,
                                 true,
                                 targetScale,
                                 useSubpixelPresentation &&
                                     policy.LinearSubpixelSource,
                                 false,
                                 true,
                                 coverageMode,
                                 spriteMask,
                                 useSubpixelPresentation,
                                 assembled ? assembledSlots : nullptr);
            if (!useSubpixelPresentation)
            {
                // Keep the semantic winner metadata from the first pass, but
                // replace layer zero with the complete back-to-front affine
                // union so reconstructed edges reveal lower group members.
                RenderSpritesToLayer(ystart,
                                     yend,
                                     policy.SpriteFilterMode,
                                     true,
                                     policy.UseEnhancedSource,
                                     presentationFB,
                                     true,
                                     targetScale,
                                     false,
                                     false,
                                     true,
                                     coverageMode,
                                     spriteMask,
                                     true,
                                     assembled ? assembledSlots : nullptr);
            }
            RenderOrdinaryOBJBandPresentation(
                orderedCurrentTex,
                orderedNextFB,
                ystart,
                yend,
                0,
                useSubpixelPresentation
                    ? StrictAffineSupersamplePresentationOBJLayerTex
                    : AffinePresentationOBJLayerTex,
                !useSubpixelPresentation,
                useSubpixelPresentation,
                true,
                operand.MinTotalPriority / 128);
            if (useSubpixelPresentation)
            {
                WholeSceneExecutionTrace.
                    OrderedAffineSubpixel2xOperandCount++;
            }
            else
            {
                WholeSceneExecutionTrace.
                    OrderedAffineOutputGridOperandCount++;
            }
            advanceOrderedTarget();
            continue;
        }

        if (operand.Kind ==
            WholeSceneCompositorInputKind::SemiTransparentOBJ)
        {
            const bool useSubpixelPresentation =
                operand.PresentationKind ==
                    WholeSceneCompositorPresentationKind::
                        DSSpecialEffectSubpixel2x;
            RenderSpritesToLayer(
                ystart,
                yend,
                0,
                false,
                false,
                useSubpixelPresentation
                    ? StrictAffineSupersamplePresentationOBJLayerFB
                    : StrictAffineOBJLayerFB,
                false,
                useSubpixelPresentation ? ScaleFactor * 2 : ScaleFactor,
                false,
                false,
                false,
                0,
                spriteMask);
            RenderOrdinaryOBJSpecialComposite(
                orderedCurrentTex,
                orderedNextFB,
                ystart,
                yend,
                operand.PresentationIndex,
                operand.MinTotalPriority / 128,
                useSubpixelPresentation);
            if (useSubpixelPresentation)
            {
                WholeSceneExecutionTrace.
                    OrderedAffineSubpixel2xOperandCount++;
            }
            advanceOrderedTarget();
            continue;
        }

        return 0;
    }
    return orderedCurrentTex;
}

bool GLRenderer2D::CopyOrderedOBJPresentationResult(GLuint sourceTex,
                                                     GLuint targetTex,
                                                     int ystart,
                                                     int yend)
{
    if (!sourceTex || !targetTex)
        return false;
    if (sourceTex == targetTex)
        return true;

    GLuint sourceFB = 0;
    if (sourceTex == StrictAffineCandidateTex)
        sourceFB = StrictAffineCandidateFB;
    else if (sourceTex == OutputTex)
        sourceFB = OutputFB;
    else
        return false;

    GLuint targetFB = 0;
    if (targetTex == StrictAffineCandidateTex)
        targetFB = StrictAffineCandidateFB;
    else if (targetTex == OutputTex)
        targetFB = OutputFB;
    else
    {
        targetFB = ArtCNNOutputFB;
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFB);
        glFramebufferTexture(GL_DRAW_FRAMEBUFFER,
                             GL_COLOR_ATTACHMENT0,
                             targetTex,
                             0);
    }

    const int y0 = ystart * ScaleFactor;
    const int y1 = yend * ScaleFactor;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, sourceFB);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glBlitFramebuffer(0, y0, ScreenW, y1,
                      0, y0, ScreenW, y1,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    return true;
}

bool GLRenderer2D::PrepareAffineOverlapDebug(int width, int height)
{
    if (!AffineOverlapDebugTex)
    {
        glGenTextures(1, &AffineOverlapDebugTex);
        glGenTextures(1, &AffineOverlapInputDebugTex);
        glGenFramebuffers(1, &AffineOverlapCopyFB);
    }
    if (AffineOverlapDebugWidth == width && AffineOverlapDebugHeight == height)
        return true;
    // Lazy diagnostic storage: no allocation or copies with debug views off.
    glActiveTexture(GL_TEXTURE0);
    for (int i = 0; i < 2; i++)
    {
        glBindTexture(GL_TEXTURE_2D_ARRAY,
                      i ? AffineOverlapInputDebugTex : AffineOverlapDebugTex);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8,
                     width * (i + 1), height * (i + 1), 3, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    if (glGetError() != GL_NO_ERROR)
        return false;
    AffineOverlapDebugWidth = width;
    AffineOverlapDebugHeight = height;
    return true;
}

void GLRenderer2D::RenderCompositorPass(GLuint outputFB, GLuint objLayerTex,
                                        int viewportW, int viewportH,
                                        int ystart, int yend,
                                        int compositorScale,
                                        int layerFilterMode,
                                        bool layerFilterNoWrap,
                                        bool objNativeResolution,
                                        bool debugTint,
                                        GLuint direct3DTex,
                                        GLuint direct3DCoverageTex,
                                        bool forceOBJDisabled,
                                        bool preserveCompositorConfig,
                                        GLuint capture128Tex,
                                        GLuint capture256Tex,
                                        bool affineSourceEnhancementOnly,
                                        u32 enhancedBGMask,
                                        bool useEnhancedOBJPresentationCoverage,
                                        bool linearEnhancedBGSource,
                                         bool bilinearAffineBGPresentation,
                                         u32 affineConstantBackdropProofMask,
                                         u32 enhancedBGCoverageMask,
                                         GLuint xbrzPresentationOBJLayerTex,
                                         bool debugSelector,
                                         int direct3DEndpointMode,
                                         bool useScanlineCompositorState,
                                         u32 reconstructedBGCandidateMask,
                                         const GLuint* bgLayerTexOverride,
                                         const GLuint* bgLayerMetaTexOverride,
                                         const GLuint* enhancedBGLayerTexOverride,
                                         bool presentationContourPremultiplied,
                                         bool resolvedOrdinaryUnderlay, bool cachedAffineArtwork,
                                         bool sharedUniforms)
{
    if (outputFB == StrictAffineCandidateFB && !debugSelector)
        WholeSceneDebugProducts.AffineOverlap = false;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, outputFB);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, viewportW, viewportH);

    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * compositorScale, viewportW, (yend-ystart) * compositorScale);

    if (ForcedBlank || !UnitEnabled)
    {
        if (!UnitEnabled)
        {
            if (GPU2D.Num)
                glClearColor(1, 1, 1, 1);
            else
                glClearColor(0, 0, 0, 1);
        }
        else
            glClearColor(1, 1, 1, 1);

        glClear(GL_COLOR_BUFFER_BIT);

        glDisable(GL_SCISSOR_TEST);
        return;
    }

    const bool captureOverlap = WholeSceneDebugViewsActive.load(std::memory_order_relaxed) &&
        outputFB == StrictAffineCandidateFB && !debugSelector &&
        !forceOBJDisabled && ystart == 0 && yend == 192 &&
        xbrzPresentationOBJLayerTex != 0 &&
        xbrzPresentationOBJLayerTex == StrictAffineSupersamplePresentationOBJLayerTex &&
        viewportW == ScreenW && viewportH == ScreenH &&
        PrepareAffineOverlapDebug(viewportW, viewportH);
    GLint previousDrawBuffers[6] {};
    bool captureOverlapReady = captureOverlap;
    if (captureOverlap)
    {
        for (int i = 0; i < 6; i++)
            glGetIntegerv(GL_DRAW_BUFFER0 + i, &previousDrawBuffers[i]);
        for (int i = 0; i < 3; i++)
        {
            glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT3 + i,
                                      AffineOverlapDebugTex, 0, i);
            glColorMaski(3 + i, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        }
        const GLenum buffers[] = {static_cast<GLenum>(previousDrawBuffers[0]),
            static_cast<GLenum>(previousDrawBuffers[1]), static_cast<GLenum>(previousDrawBuffers[2]),
            GL_COLOR_ATTACHMENT3, GL_COLOR_ATTACHMENT4, GL_COLOR_ATTACHMENT5};
        glDrawBuffers(6, buffers);
        captureOverlapReady = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (!captureOverlapReady)
        {
            for (int i = 0; i < 3; i++)
                glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT3 + i, 0, 0, 0);
            GLenum restore[6];
            for (int i = 0; i < 6; i++) restore[i] = previousDrawBuffers[i];
            glDrawBuffers(6, restore);
        }
    }

    glUseProgram(Compositor->Shader);
    glUniform1i(Compositor->ScaleULoc, compositorScale);
    glUniform1i(Compositor->OBJNativeResolutionULoc, objNativeResolution);
    glUniform1i(Compositor->LayerFilterModeULoc, layerFilterMode);
    glUniform1i(Compositor->LayerFilterNoWrapULoc, layerFilterNoWrap);
    glUniform1i(Compositor->AffineSourceEnhancementOnlyULoc,
                affineSourceEnhancementOnly);
    glUniform1i(Compositor->EnhancedBGMaskULoc,
                static_cast<GLint>(enhancedBGMask));
    glUniform1i(Compositor->DebugTintULoc,
                debugSelector ? 2 : (debugTint ? 1 : 0));
    glUniform1i(Compositor->Split3DSemanticsULoc,
                WholeSceneScaleFinalUpscale3DSplitSemantics && direct3DCoverageTex != 0);
    glUniform1i(Compositor->SharpenSplit3DCoverageULoc,
                WholeSceneScaleFinalUpscale3DSharpenSplitCoverage);
    glUniform1i(Compositor->UseEnhancedOBJPresentationCoverageULoc,
                useEnhancedOBJPresentationCoverage);
    glUniform1i(Compositor->UseXBRZPresentationContourULoc,
                xbrzPresentationOBJLayerTex != 0);
    glUniform1i(Compositor->PresentationContourPremultipliedULoc,
                presentationContourPremultiplied);
    Parent.Uniforms.Set1i(Compositor->Shader, "uExplicitAlphaReconstruction",
        enhancedBGMask ? static_cast<int>(AffineAlpha) : -1);
    Parent.Uniforms.Set1i(Compositor->Shader, "uExplicitLinearRGB",
        WholeSceneScaleHybridStrictAffineSourceEnhancement && UseLinearCachedArtworkRGB(
            CachedArtworkPlacement::Background, WholeSceneScaleAlgorithm == RendererSettings::GLScaleAlgorithm::XBRZ));
    glUniform1i(Compositor->BilinearAffineBGPresentationULoc,
                bilinearAffineBGPresentation || enhancedBGMask);
    glUniform1i(Compositor->EnhancedBGCoverageMaskULoc,
                static_cast<GLint>(enhancedBGCoverageMask));
    glUniform1i(Compositor->ReconstructedBGCandidateMaskULoc,
                static_cast<GLint>(reconstructedBGCandidateMask));
    glUniform1i(Compositor->AffineConstantBackdropProofMaskULoc,
                static_cast<GLint>(affineConstantBackdropProofMask));
    glUniform1i(Compositor->Direct3DEndpointModeULoc,
                direct3DEndpointMode);
    glUniform1i(Compositor->UseScanlineStateULoc,
                useScanlineCompositorState);
    const bool scanlineBlend = WholeSceneBatchedBlend && !preserveCompositorConfig;
    if (scanlineBlend)
        glUniform1i(Compositor->UseScanlineBlendStateULoc, 1);
    glUniform1i(Compositor->ForceOBJDisabledULoc, forceOBJDisabled);

    glBindBufferBase(GL_UNIFORM_BUFFER, 20, LayerConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 22, ScanlineConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 23, CompositorConfigUBO);

    if (!sharedUniforms)
    {
        if (!EndpointScanlinesBound)
            UploadCompositorScanlines(ystart, yend);
        if (!preserveCompositorConfig)
            UpdateCompositorConfig(ystart, yend);
    }
    if (preserveCompositorConfig || forceOBJDisabled)
    {
        if (forceOBJDisabled)
            CompositorConfig.uEnableOBJ = false;
        glBindBuffer(GL_UNIFORM_BUFFER, CompositorConfigUBO);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(CompositorConfig), &CompositorConfig);
    }

    for (int i = 0; i < 4; i++)
    {
        glActiveTexture(GL_TEXTURE0 + i);

        if ((i == 0) && (DispCnt & (1<<3)))
            glBindTexture(GL_TEXTURE_2D, direct3DTex ? direct3DTex : Parent.Display3DTexture());
        else
            glBindTexture(
                GL_TEXTURE_2D,
                bgLayerTexOverride && bgLayerTexOverride[i] != 0
                    ? bgLayerTexOverride[i] :
                    (BitmapRowRendering && BitmapRowLayer == i ? BitmapRowColorTex : BGLayerTex[i]));

        GLint wrapmode = LayerConfig.uBGConfig[i].Clamp ? GL_CLAMP_TO_BORDER : GL_REPEAT;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapmode);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapmode);
    }

    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D_ARRAY, objLayerTex);

    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D_ARRAY, capture128Tex ? capture128Tex : Parent.CaptureOutput128Tex);

    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D_ARRAY, capture256Tex ? capture256Tex : Parent.CaptureOutput256Tex);

    // Texture unit 7 is reserved for the affine artwork atlas when needed.

    for (int i = 0; i < 4; i++)
    {
        glActiveTexture(GL_TEXTURE8 + i);

        if ((i == 0) && (DispCnt & (1<<3)))
            glBindTexture(GL_TEXTURE_2D, BlankColorTex);
        else if (bgLayerMetaTexOverride &&
                 bgLayerMetaTexOverride[i] != 0)
            glBindTexture(GL_TEXTURE_2D, bgLayerMetaTexOverride[i]);
        else if (BGLayerMetaTex[i] != 0)
            glBindTexture(GL_TEXTURE_2D, BGLayerMetaTex[i]);
        else
            glBindTexture(GL_TEXTURE_2D, BlankColorTex);
    }

    glActiveTexture(GL_TEXTURE12);
    glBindTexture(GL_TEXTURE_2D, direct3DCoverageTex ? direct3DCoverageTex :
                                    (direct3DTex ? direct3DTex : Parent.Display3DTexture()));
    GLint direct3DWrapMode = LayerConfig.uBGConfig[0].Clamp ? GL_CLAMP_TO_BORDER : GL_REPEAT;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, direct3DWrapMode);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, direct3DWrapMode);

    for (int i = 0; i < 4; i++)
    {
        glActiveTexture(GL_TEXTURE13 + i);
        const GLuint enhancedTex =
            enhancedBGLayerTexOverride &&
                    enhancedBGLayerTexOverride[i] != 0
                ? enhancedBGLayerTexOverride[i]
                : EnhancedBGLayerTex[i];
        glBindTexture(GL_TEXTURE_2D, enhancedTex);
        // Native alpha separately owns logical-map validity. When cached RGB
        // is sampled linearly, extend its last valid color instead of pulling
        // the default transparent-black texture border into a partially
        // covered affine edge. Nearest cached sampling retains the literal
        // clamped-map border behavior.
        const GLint wrapmode = LayerConfig.uBGConfig[i].Clamp
            ? (linearEnhancedBGSource ? GL_CLAMP_TO_EDGE
                                      : GL_CLAMP_TO_BORDER)
            : GL_REPEAT;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapmode);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapmode);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        linearEnhancedBGSource ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
                        linearEnhancedBGSource ? GL_LINEAR : GL_NEAREST);
    }

    int stackCount = 0;
    if (resolvedOrdinaryUnderlay)
    {
        // Isolated members only need the resolved ordinary winner. Intersecting
        // members need their individual artwork to recover deeper OAM winners.
        GLuint isolated[4] {};
        std::array<std::array<GLint, 4>, 128> sources;
        GLint bounds[4] = {256, 192, 0, 0};
        for (int i = 0; i < NumSprites; ++i)
        {
            const auto& a = SpriteConfig.uOAM[i];
            if (a.Rotscale >= 32 || a.OBJMode == 2) continue;
            bool lone = true;
            for (int j = 0; j < NumSprites && lone; ++j)
            {
                const auto& b = SpriteConfig.uOAM[j];
                if (j == i || b.Rotscale >= 32 || b.OBJMode == 2) continue;
                const int dx = b.Position[0] - a.Position[0];
                const int dy = (b.Position[1] - a.Position[1]) & 255;
                lone = dx >= a.BoundSize[0] || -dx >= b.BoundSize[0] ||
                       (dy >= a.BoundSize[1] && 256 - dy >= b.BoundSize[1]);
            }
            if (lone)
            {
                isolated[i >> 5] |= 1u << (i & 31);
                continue;
            }
            if (!cachedAffineArtwork) continue;
            const auto& region = EnhancedOBJSourceRegions[i];
            const int width = region[2] ? region[2] : a.Size[0];
            const int height = region[2] ? region[3] : a.Size[1];
            const bool valid = (EnhancedOBJSourceValidMask[i >> 6] & (u64(1) << (i & 63))) != 0;
            const int dimensions = valid ? (width | (height << 16)) : 0;
            sources[stackCount++] = {i, region[0], region[1], dimensions};
            bounds[0] = std::min(bounds[0], a.Position[0]);
            bounds[2] = std::max(bounds[2], a.Position[0] + a.BoundSize[0]);
            for (int y : {a.Position[1], a.Position[1] & 255})
            {
                if (y >= 192 || y + a.BoundSize[1] <= 0) continue;
                bounds[1] = std::min(bounds[1], y);
                bounds[3] = std::max(bounds[3], y + a.BoundSize[1]);
            }
        }
        if (stackCount)
        {
            const auto order = [&](int index) { return SpriteConfig.uOAM[index].BGPrio * 128 + index; };
            std::sort(sources.begin(), sources.begin() + stackCount, [&](const auto& a, const auto& b) {
                return order(a[0]) < order(b[0]);
            });
            glUniform4iv(Compositor->StackSources, stackCount, sources.front().data());
            glUniform4iv(Compositor->StackBounds, 1, bounds);
            glUniform4i(Compositor->StackSettings, stackCount, EnhancedSpriteSourceScale,
                        WholeSceneScaleHybridStrictAffineSourceEnhancement &&
                        WholeSceneScaleAlgorithm != RendererSettings::GLScaleAlgorithm::XBRZ, static_cast<int>(AffineAlpha));
            glBindBufferBase(GL_UNIFORM_BUFFER, 21, SpriteConfigUBO);
            glActiveTexture(GL_TEXTURE7);
            glBindTexture(GL_TEXTURE_2D, EnhancedSpriteTex);
        }
        glUniform4uiv(Compositor->IsolatedAffineULoc, 1, isolated);
        const bool pointRGB = ResolvedOrdinaryOBJKey.SourceEnhancement ==
            static_cast<u32>(StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources);
        glUniform3i(Compositor->OrdinaryUnderlayULoc, 1, pointRGB, !UseLinearCachedArtworkAlpha(AffineAlpha));
        glActiveTexture(GL_TEXTURE18);
        glBindTexture(GL_TEXTURE_2D, ResolvedOrdinaryOBJTex);
        glActiveTexture(GL_TEXTURE19);
        glBindTexture(GL_TEXTURE_2D_ARRAY, ResolvedOrdinaryOBJNativeLayerTex);
    }
    glActiveTexture(GL_TEXTURE17);
    glBindTexture(GL_TEXTURE_2D_ARRAY,
                  xbrzPresentationOBJLayerTex != 0
                      ? xbrzPresentationOBJLayerTex : objLayerTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    // Only the complete ordinary Engine A pass has the final inputs bound
    // here. Keep partial rows and shared native resolves unshaded.
    if (Parent.Shaded3DReady && GPU.CaptureEnable && !GPU2D.Num &&
        outputFB == OutputFB && ystart == 0 && yend == 192 &&
        !Parent.LastLine && !Parent.PhysicalFinalUpscale &&
        ((DispCnt >> 16) & 3u) == 1 && (DispCnt & 8u) && (LayerEnable & 1u) &&
        (PreparedPresentation.Path == WholeSceneRenderPath::Current ||
         PreparedPresentation.Path == WholeSceneRenderPath::HighResCompositor) &&
        Parent.Display3DTexture() == Parent.OutputTex3D)
        Parent.DrawShadedComposite(direct3DWrapMode);

    if (captureOverlapReady)
    {
        // Freeze the consumed array before a later producer can reuse it.
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, AffineOverlapCopyFB);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, AffineOverlapCopyFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT1);
        bool copied = true;
        for (int i = 0; i < 3; i++)
        {
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                      xbrzPresentationOBJLayerTex, 0, i);
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                                      AffineOverlapInputDebugTex, 0, i);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            {
                copied = false;
                break;
            }
            glBlitFramebuffer(0, 0, viewportW * 2, viewportH * 2,
                              0, 0, viewportW * 2, viewportH * 2,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        WholeSceneDebugProducts.AffineOverlap = copied && glGetError() == GL_NO_ERROR;
        WholeSceneDebugProducts.AffineOverlapPremultiplied = presentationContourPremultiplied;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, outputFB);
        for (int i = 0; i < 3; i++)
            glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT3 + i, 0, 0, 0);
        GLenum restore[6];
        for (int i = 0; i < 6; i++) restore[i] = previousDrawBuffers[i];
        glDrawBuffers(6, restore);
    }

    if (compositorScale != ScaleFactor)
        glUniform1i(Compositor->ScaleULoc, ScaleFactor);
    if (objNativeResolution)
        glUniform1i(Compositor->OBJNativeResolutionULoc, 0);
    if (layerFilterMode != 0)
        glUniform1i(Compositor->LayerFilterModeULoc, 0);
    if (layerFilterNoWrap)
        glUniform1i(Compositor->LayerFilterNoWrapULoc, 0);
    if (affineSourceEnhancementOnly)
        glUniform1i(Compositor->AffineSourceEnhancementOnlyULoc, 0);
    if (enhancedBGMask != 0)
        glUniform1i(Compositor->EnhancedBGMaskULoc, 0);
    if (debugTint || debugSelector)
        glUniform1i(Compositor->DebugTintULoc, 0);
    if (WholeSceneScaleFinalUpscale3DSplitSemantics && direct3DCoverageTex != 0)
        glUniform1i(Compositor->Split3DSemanticsULoc, 0);
    if (useEnhancedOBJPresentationCoverage)
        glUniform1i(Compositor->UseEnhancedOBJPresentationCoverageULoc, 0);
    if (xbrzPresentationOBJLayerTex != 0)
        glUniform1i(Compositor->UseXBRZPresentationContourULoc, 0);
    if (stackCount)
        glUniform4i(Compositor->StackSettings, 0, 0, 0, 0);
    if (resolvedOrdinaryUnderlay)
        glUniform3i(Compositor->OrdinaryUnderlayULoc, 0, 0, 0);
    if (presentationContourPremultiplied)
        glUniform1i(Compositor->PresentationContourPremultipliedULoc, 0);
    if (bilinearAffineBGPresentation)
        glUniform1i(Compositor->BilinearAffineBGPresentationULoc, 0);
    if (enhancedBGCoverageMask != 0)
        glUniform1i(Compositor->EnhancedBGCoverageMaskULoc, 0);
    if (reconstructedBGCandidateMask != 0)
        glUniform1i(Compositor->ReconstructedBGCandidateMaskULoc, 0);
    if (affineConstantBackdropProofMask != 0)
        glUniform1i(Compositor->AffineConstantBackdropProofMaskULoc, 0);
    if (direct3DEndpointMode != 0)
        glUniform1i(Compositor->Direct3DEndpointModeULoc, 0);
    if (useScanlineCompositorState)
        glUniform1i(Compositor->UseScanlineStateULoc, 0);
    if (scanlineBlend)
        glUniform1i(Compositor->UseScanlineBlendStateULoc, 0);
    if (linearEnhancedBGSource)
    {
        for (int i = 0; i < 4; i++)
        {
            glActiveTexture(GL_TEXTURE13 + i);
            glBindTexture(
                GL_TEXTURE_2D,
                enhancedBGLayerTexOverride &&
                        enhancedBGLayerTexOverride[i] != 0
                    ? enhancedBGLayerTexOverride[i]
                    : EnhancedBGLayerTex[i]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
    }

    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::RenderNativePrepass(int ystart, int yend, bool movieMask)
{
    if (movieMask && !MovieMetaFB)
    {
        glGenTextures(1, &MovieMetaTex);
        glBindTexture(GL_TEXTURE_2D, MovieMetaTex);
        glDefaultTexParams(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 192, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &MovieMetaFB);
        glBindFramebuffer(GL_FRAMEBUFFER, MovieMetaFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, MovieMetaTex, 0);
        const GLenum outputs[] = {GL_NONE, GL_NONE, GL_NONE, GL_COLOR_ATTACHMENT0};
        glDrawBuffers(4, outputs);
    }
    if (!movieMask)
    {
        CurrentNativeInput = 0;
        PreserveFilterInputs(ystart, yend);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, movieMask ? MovieMetaFB : NativeOutputFB);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(3, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, 256, 192);

    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart, 256, (yend-ystart));

    if (ForcedBlank || !UnitEnabled)
    {
        if (!UnitEnabled)
        {
            if (GPU2D.Num)
                glClearColor(1, 1, 1, 1);
            else
                glClearColor(0, 0, 0, 1);
        }
        else
            glClearColor(1, 1, 1, 1);

        glClear(GL_COLOR_BUFFER_BIT);

        glDisable(GL_SCISSOR_TEST);
        return;
    }

    glUseProgram(NativePrepassShader);
    glUniform1i(NativePrepassScaleULoc, 1);
    glUniform1i(NativePrepassDebugLayerULoc, -1);
    if (WholeSceneBatchedBlend)
        glUniform1i(NativePrepassUseScanlineBlendStateULoc, 1);

    glBindBufferBase(GL_UNIFORM_BUFFER, 20, LayerConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 22, ScanlineConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 23, CompositorConfigUBO);

    UploadCompositorScanlines(ystart, yend);

    UpdateCompositorConfig(ystart, yend);

    if (!movieMask) CurrentNativeInput = CompositorInputRevision(false, ystart, yend);
    for (int i = 0; i < 4; i++)
    {
        glActiveTexture(GL_TEXTURE0 + i);
        if ((i == 0) && !GPU2D.Num && (DispCnt & (1<<3)))
            glBindTexture(GL_TEXTURE_2D, BlankColorTex);
        else
            glBindTexture(GL_TEXTURE_2D, BitmapRowRendering && BitmapRowLayer == i ? BitmapRowColorTex : BGLayerTex[i]);

        GLint wrapmode = LayerConfig.uBGConfig[i].Clamp ? GL_CLAMP_TO_BORDER : GL_REPEAT;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapmode);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapmode);
    }

    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D_ARRAY, NativeOBJLayerTex);

    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput128Tex);

    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput256Tex);

    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_2D, MosaicTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    if (WholeSceneBatchedBlend)
        glUniform1i(NativePrepassUseScanlineBlendStateULoc, 0);
    glDisable(GL_SCISSOR_TEST);
}

bool GLRenderer2D::HasWindowedAffineFilterInput(int ystart, int yend) const
{
    return WholeSceneScaleHybridStrictAffineHighRes && !WholeSceneScaleDebugTint && !BitmapRowRendering &&
        std::any_of(ScanlineConfig.uScanline + ystart, ScanlineConfig.uScanline + yend, [](const auto& row) {
            return (u32(row.BGOffset[2][2]) >> 30u) == 3u || (u32(row.BGOffset[3][2]) >> 30u) == 3u;
        });
}

void GLRenderer2D::RenderNativeExactFinal(int ystart, int yend, bool debugTint, GLuint direct3DTex, GLuint direct3DCoverageTex, bool windowedAffineFilterInput)
{
    RenderNativeExactFinalToTexture(NativeExactFinalTex, ystart, yend, debugTint, direct3DTex, direct3DCoverageTex,
                                   false, 0, 0, false, 0, 0, windowedAffineFilterInput);
}

void GLRenderer2D::RenderNativeExactFinalToTexture(GLuint targetTex, int ystart, int yend, bool debugTint, GLuint direct3DTex, GLuint direct3DCoverageTex, bool preserveCompositorConfig, GLuint capture128Tex, GLuint capture256Tex, bool forceOBJDisabled, GLuint objLayerTex, int direct3DEndpointMode, bool windowedAffineFilterInput)
{
    glBindFramebuffer(GL_FRAMEBUFFER, NativeExactFinalFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetTex, 0);
    const bool captureResponse = direct3DEndpointMode == 6 || direct3DEndpointMode == 7;
    const bool writeOperator = direct3DEndpointMode == 2 || captureResponse;
    if (writeOperator)
    {
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                             NativeDirect3DOperatorTex, 0);
        if (captureResponse)
            glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, NativeOutputTex, 0);
        const GLenum drawBuffers[] = {
            GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2
        };
        glDrawBuffers(captureResponse ? 3 : 2, drawBuffers);
    }
    else
    {
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
    }

    if (windowedAffineFilterInput)
    {
        glUseProgram(Compositor->Shader);
        glUniform1i(Compositor->WindowedAffineFilterInputULoc, 1);
    }
    RenderCompositorPass(NativeExactFinalFB,
                         objLayerTex ? objLayerTex : NativeOBJLayerTex,
                         256, 192, ystart, yend,
                         1, 0, false, false, debugTint, direct3DTex,
                         direct3DCoverageTex, forceOBJDisabled, preserveCompositorConfig,
                         capture128Tex, capture256Tex,
                         false, 0, false, false, false, 0, 0, 0, false,
                         direct3DEndpointMode, direct3DEndpointMode >= 4);
    if (windowedAffineFilterInput)
        glUniform1i(Compositor->WindowedAffineFilterInputULoc, 0);

    glBindFramebuffer(GL_FRAMEBUFFER, NativeExactFinalFB);
    if (writeOperator)
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, 0, 0);
    if (captureResponse)
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, 0, 0);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeExactFinalTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
}

void GLRenderer2D::RenderNativeResolvedExactFinalToTexture(GLuint targetTex, GLuint direct3DTex, GLuint coverageTex)
{
    glBindFramebuffer(GL_FRAMEBUFFER, NativeExactFinalFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, 256, 192);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(NativeResolveShader);
    glUniform1i(NativeResolveScaleULoc, 1);
    glUniform1i(NativeResolveUseExactFinalFallbackULoc, false);
    glUniform1i(NativeResolveUseForegroundOverlayULoc, false);
    glUniform1i(NativeResolveDebugTintULoc, false);
    glUniform1i(NativeResolveNativeExactOutputULoc, true);
    const bool splitCoverage = coverageTex && WholeSceneScaleFinalUpscale3DSplitSemantics;
    glUniform1i(NativeResolveSplit3DCoverageULoc, splitCoverage);
    glUniform1i(NativeResolveSharpenSplit3DCoverageULoc, WholeSceneScaleFinalUpscale3DSharpenSplitCoverage);
    glBindBufferBase(GL_UNIFORM_BUFFER, 23, CompositorConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 22, ScanlineConfigUBO);

    if (!EndpointScanlinesBound)
    {
        glBindBuffer(GL_UNIFORM_BUFFER, ScanlineConfigUBO);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ScanlineConfig.uScanline), ScanlineConfig.uScanline);
    }

    UpdateCompositorConfig(0, 192);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, NativeTopColorTex);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, NativeSecondColorTex);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, NativeMetaTex);

    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, NativeMetaTex);

    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, NativeMetaTex);

    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, direct3DTex ? direct3DTex : BlankColorTex);
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D, splitCoverage ? coverageTex : BlankColorTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    glUniform1i(NativeResolveNativeExactOutputULoc, false);
    glUniform1i(NativeResolveSplit3DCoverageULoc, false);

    glBindFramebuffer(GL_FRAMEBUFFER, NativeExactFinalFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeExactFinalTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
}

GLuint GLRenderer2D::CompareFilterInputs(const FilterHistory& history, const std::array<int, 5>& settings,
                                         const GLuint* inputs, int count)
{
    if (!history.Valid || history.Settings != settings) return 0;

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, NativeLayerDebugFB);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glViewport(0, 0, 256, 192);
    glUseProgram(FilterInputChangeShader);
    glUniform1i(FilterPlaneCountLoc, count);
    // Bind complete textures for each sampler, including the single-plane band case.
    for (int i = 0; i < 3; ++i)
    {
        const int plane = i < count ? i : 0;
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, inputs[plane]);
        glActiveTexture(GL_TEXTURE3 + i);
        glBindTexture(GL_TEXTURE_2D, history.Inputs[plane]);
    }
    glBindVertexArray(Parent.RectVtxArray);
    glBeginQuery(GL_SAMPLES_PASSED, FilterInputQuery);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glEndQuery(GL_SAMPLES_PASSED);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    return FilterInputQuery;
}

void GLRenderer2D::PreserveFilterInputs(int ystart, int yend)
{
    if (!LayerFilterHistory.Valid || !FilteredInputsCurrent) return;
    FilteredInputsCurrent = false;
    // Partial draws inherit untouched rows from the current frame buffer.
    if (ystart != 0 || yend != 192)
    {
        LayerFilterHistory.Valid = false;
        return;
    }
    auto& previous = LayerFilterHistory.Inputs;
    if (!AlternateNativeFB)
    {
        for (auto& texture : previous)
        {
            if (!texture && !AllocateFilterTexture(texture, 256, 192))
            {
                LayerFilterHistory.Valid = false;
                return;
            }
        }
        glGenFramebuffers(1, &AlternateNativeFB);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, AlternateNativeFB);
        glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NativeOutputTex, 0);
        const GLenum buffers[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
        for (int i = 0; i < 3; ++i)
            glFramebufferTexture(GL_DRAW_FRAMEBUFFER, buffers[i + 1], previous[i], 0);
        glDrawBuffers(4, buffers);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        {
            glDeleteFramebuffers(1, &AlternateNativeFB);
            AlternateNativeFB = 0;
            LayerFilterHistory.Valid = false;
            return;
        }
    }
    std::swap(NativeOutputFB, AlternateNativeFB);
    std::swap(NativeTopColorTex, previous[0]);
    std::swap(NativeSecondColorTex, previous[1]);
    std::swap(NativeMetaTex, previous[2]);
}

bool GLRenderer2D::SwapLayerCoverage()
{
    // White-endpoint filtering borrows the public coverage texture. Rotate
    // its backing store only when the layer coverage must survive that write.
    if (!AlternateCoverageTex && !AllocateFilterTexture(AlternateCoverageTex, ScreenW, ScreenH))
        return false;
    std::swap(UpscaledCoverageTex, AlternateCoverageTex);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, UpscaledStateFB);
    glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, UpscaledCoverageTex, 0);
    return true;
}

bool GLRenderer2D::DrawUnmaskedNativeLayers4x(int ystart, int yend)
{
    if (NativeSpline4xUnavailable) return false;
    if (!NativeSpline4xProgram) {
        std::string fragment = k2DNativeUpscaleFS;
        fragment.insert(fragment.find('\n', fragment.find("#version")) + 1, "#define NATIVE_SPLINE_4X\n");
        if (!OpenGL::CompileVertexFragmentProgram(NativeSpline4xProgram, k2DCompositorVS, fragment,
                "NativeSpline4x", {{"vPosition", 0}},
                {{"oTopColor", 0}, {"oSecondColor", 1}, {"oMeta", 2}, {"oCoverage", 3}})) {
            NativeSpline4xUnavailable = true;
            return false;
        }
        glUseProgram(NativeSpline4xProgram);
        glUniform1i(glGetUniformLocation(NativeSpline4xProgram, "NativeTopColorTex"), 0);
        glUniform1i(glGetUniformLocation(NativeSpline4xProgram, "NativeSecondColorTex"), 1);
        glUniform1i(glGetUniformLocation(NativeSpline4xProgram, "NativeMetaTex"), 2);
        NativeSpline4xVertical = glGetUniformLocation(NativeSpline4xProgram, "uVertical");

        glGenFramebuffers(1, &NativeSpline4xFB);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, NativeSpline4xFB);
        glGenTextures(2, NativeSpline4xRows);
        glActiveTexture(GL_TEXTURE3);
        const GLenum targets[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        for (int i = 0; i < 2; ++i) {
            glBindTexture(GL_TEXTURE_2D, NativeSpline4xRows[i]);
            glDefaultTexParams(GL_TEXTURE_2D);
            // Spline36 has negative weights. Preserve unclamped premultiplied color between passes.
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, ScreenW, 192, 0, GL_RGBA, GL_FLOAT, nullptr);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, targets[i], GL_TEXTURE_2D, NativeSpline4xRows[i], 0);
        }
        glDrawBuffers(2, targets);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, UpscaledStateFB);
            glUseProgram(NativeUpscaleShader);
            NativeSpline4xUnavailable = true;
            return false;
        }
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, NativeSpline4xFB);
    glUseProgram(NativeSpline4xProgram);
    glUniform1i(NativeSpline4xVertical, GL_FALSE);
    glViewport(0, 0, ScreenW, 192);
    // Neighboring rows feed the vertical taps, including at either end of a partial update.
    const int first = std::max(0, ystart - 3);
    const int last = std::min(192, yend + 3);
    glScissor(0, first, ScreenW, last - first);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, UpscaledStateFB);
    glViewport(0, 0, ScreenW, ScreenH);
    glScissor(0, ystart * 4, ScreenW, (yend - ystart) * 4);
    glUniform1i(NativeSpline4xVertical, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, NativeSpline4xRows[0]);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, NativeSpline4xRows[1]);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glActiveTexture(GL_TEXTURE2);
    return true;
}

void GLRenderer2D::RenderNativeUpscale(int ystart, int yend)
{
    const bool useForegroundOverlay = CanUseWholeSceneForegroundOverlayPath();
    const bool reconstructionAllowed = ScaleFactor >= 2 &&
        (CanUseWholeSceneLegacyPath() ||
         CanUseWholeSceneHybridCleanLegacyCandidatePath() ||
         CanUseWholeSceneIdentityEquivalentAffineFallbackPath() ||
         CanUseWholeSceneSplitLegacyFallbackPath());

    if (auto* shadow = LCDRouteShadow::Hybrid(); shadow && reconstructionAllowed)
    {
        shadow->logical = true;
        for (int y = ystart; y < yend; ++y)
            shadow->rows[GPU2D.Num][y].ordinary = 3; // GL native top/second colour and metadata.
    }
    const bool full = ystart == 0 && yend == 192 && ScaleFactor > 1;
    const GLuint inputs[] = {NativeTopColorTex, NativeSecondColorTex, NativeMetaTex};
    const std::array<int, 5> settings = {ScaleFactor, int(WholeSceneScaleAlgorithm),
        reconstructionAllowed, WholeSceneScaleSourceBoundaryGuard, NNEDI3PremultipliedRGB};
    const bool sameInput = full && LayerFilterHistory.Valid &&
        (FilteredInputsCurrent || (CurrentNativeInput && CurrentNativeInput == FilteredNativeInput)) &&
        settings == LayerFilterHistory.Settings;
    if (sameInput && !FilteredInputsCurrent) ++LayerReuseCount;
    FilteredNativeInput = CurrentNativeInput;
    const GLuint query = full && !sameInput ? CompareFilterInputs(LayerFilterHistory, settings, inputs, 3) : 0;
    LayerFilterHistory.Settings = settings;
    const bool model = reconstructionAllowed &&
        (RendererSettings::ScaleAlgorithmRequiresCompute(WholeSceneScaleAlgorithm) ||
         WholeSceneScaleAlgorithm == RendererSettings::GLScaleAlgorithm::XBRZ);
    if ((query || sameInput) && FilteredCoverageDisplaced)
        SwapLayerCoverage();
    FilteredCoverageDisplaced = false;
    FilteredInputsCurrent = full;
    LayerFilterHistory.Valid = false;
    if (model)
    {
        const bool reuse = sameInput || FilterUnchanged(query);
        auto filterColor = [&](GLuint source, GLuint target, bool layer, bool second = false) {
            if (RendererSettings::IsGLArtCNNAlgorithm(WholeSceneScaleAlgorithm))
            {
                const int index = WholeSceneArtCNNModelIndex();
                return layer ? RenderArtCNN2xGuarded(index, source, target, second)
                             : RenderArtCNN2x(index, source, target);
            }
            if (RendererSettings::IsGLCuNNyAlgorithm(WholeSceneScaleAlgorithm))
            {
                const int index = RendererSettings::GetGLCuNNyModelIndex(WholeSceneScaleAlgorithm);
                return layer ? RenderCuNNy2xGuarded(index, source, target, second)
                             : RenderCuNNy2x(index, source, target);
            }
            if (RendererSettings::IsGLNNEDI3Algorithm(WholeSceneScaleAlgorithm))
                return layer ? RenderNNEDI32xGuarded(source, target, second)
                             : RenderNNEDI32x(source, target);
            if (layer) RenderXBRZGuarded(source, target, second);
            else RenderXBRZ(source, target);
            return true;
        };
        if (!reuse && WholeSceneScaleSourceBoundaryGuard)
            RenderNativeMetaCoverage(0, 192);
        bool rendered = reuse || (filterColor(NativeTopColorTex, UpscaledTopColorTex, true) &&
                                  filterColor(NativeSecondColorTex, UpscaledSecondColorTex, true, true));
        if (rendered && useForegroundOverlay)
            rendered = filterColor(NativeOutputTex, UpscaledExactFinalTex, false);
        else if (rendered && WholeSceneScaleExactFinalFallback)
            rendered = filterColor(NativeExactFinalTex, UpscaledExactFinalTex, false);
        if (rendered)
        {
            if (!reuse && !WholeSceneScaleSourceBoundaryGuard)
                RenderNativeMetaCoverage(0, 192);
            LayerFilterHistory.Valid = full;
            return;
        }
    }

    if (!sameInput || model)
    {
        ConditionalFilterDraw filter(!model ? query : 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, UpscaledStateFB);

        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_BLEND);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glColorMaski(3, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_FALSE);

        glViewport(0, 0, ScreenW, ScreenH);

        glEnable(GL_SCISSOR_TEST);
        glScissor(0, ystart * ScaleFactor, ScreenW, (yend-ystart) * ScaleFactor);

        glUseProgram(NativeUpscaleShader);
        glUniform1i(NativeUpscaleScaleULoc, ScaleFactor);
        glUniform1i(NativeUpscaleLegacyFilterULoc, !WholeSceneScaleSourceBoundaryGuard);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, NativeTopColorTex);

        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, NativeSecondColorTex);

        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, NativeMetaTex);

        glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
        glBindVertexArray(Parent.RectVtxArray);
        const bool separable = ScaleFactor == 4 && !WholeSceneScaleSourceBoundaryGuard &&
                               WholeSceneScaleAlgorithm == RendererSettings::GLScaleAlgorithm::Spline36;
        if (!separable || !DrawUnmaskedNativeLayers4x(ystart, yend))
            glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    LayerFilterHistory.Valid = full && !model;

    if (useForegroundOverlay)
        RenderSpline36(NativeOutputTex, UpscaledExactFinalTex, ScreenW, ScreenH);
    else if (WholeSceneScaleExactFinalFallback)
        RenderSpline36(NativeExactFinalTex, UpscaledExactFinalTex, ScreenW, ScreenH);

    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::RenderNativeFinalUpscale(GLuint sourceTex)
{
    RenderNativeFinalUpscaleToTexture(sourceTex, OutputTex);
}

void GLRenderer2D::RenderNativeFinalUpscaleToTexture(GLuint sourceTex, GLuint targetTex)
{
    if (targetTex == UpscaledCoverageTex && LayerFilterHistory.Valid && !FilteredCoverageDisplaced)
    {
        FilteredCoverageDisplaced = SwapLayerCoverage();
        LayerFilterHistory.Valid = FilteredCoverageDisplaced;
        targetTex = UpscaledCoverageTex;
    }
    if (ScaleFactor <= 1)
    {
        RenderSpline36(sourceTex, targetTex, ScreenW, ScreenH);
        return;
    }

    if (RendererSettings::IsGLArtCNNAlgorithm(WholeSceneScaleAlgorithm))
    {
        if (RenderArtCNN2x(WholeSceneArtCNNModelIndex(), sourceTex, targetTex))
            return;
    }

    if (RendererSettings::IsGLNNEDI3Algorithm(WholeSceneScaleAlgorithm))
    {
        if (RenderNNEDI32x(sourceTex, targetTex))
            return;
    }

    if (RendererSettings::IsGLCuNNyAlgorithm(WholeSceneScaleAlgorithm))
    {
        if (RenderCuNNy2x(RendererSettings::GetGLCuNNyModelIndex(WholeSceneScaleAlgorithm), sourceTex, targetTex))
            return;
    }

    if (WholeSceneScaleAlgorithm == RendererSettings::GLScaleAlgorithm::XBRZ)
    {
        RenderXBRZ(sourceTex, targetTex);
        return;
    }

    if (RenderNativeSpline36(sourceTex, targetTex))
        return;
    RenderSpline36(sourceTex, targetTex, ScreenW, ScreenH);
}

bool GLRenderer2D::RenderNativeSpline36(GLuint source, GLuint target)
{
    auto& programs = Parent.ReconstructionPrograms;
    if (!programs.EnsureSpline36Programs())
        return false;

    if (Spline36RowWidth != ScreenW)
    {
        Spline36RowWidth = ScreenW;
        if (!Spline36RowTexture)
            glGenTextures(1, &Spline36RowTexture);
        glBindTexture(GL_TEXTURE_2D, Spline36RowTexture);
        glDefaultTexParams(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32UI, ScreenW, 192, 0,
                     GL_RGBA_INTEGER, GL_UNSIGNED_INT, nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, Spline36RowTexture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        {
            glDeleteTextures(1, &Spline36RowTexture);
            Spline36RowTexture = 0;
        }
    }
    if (!Spline36RowTexture)
        return false;

    RenderFullscreenPassToTexture(programs.Spline36Row(), Spline36RowTexture, ScreenW, 192, source, 0);
    RenderFullscreenPassToTexture(programs.Spline36Column(), target, ScreenW, ScreenH, source, Spline36RowTexture);
    return true;
}

u32 GLRenderer2D::CapturePresentationHash() const
{
    u32 hash = 2166136261u;
    auto mix = [&hash](u32 value)
    {
        hash = HashPresentationValue(hash, value);
    };

    mix(DispCnt);
    mix(LayerEnable);
    mix(OBJEnable);
    mix(BlendCnt);
    mix(EVA);
    mix(EVB);
    mix(EVY);
    mix(GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA);
    for (int i = 0; i < 4; i++)
        mix(BGCnt[i]);

    mix(SpriteUseMosaic);
    mix(SpriteConfig.uVRAMMask);
    mix(NumSprites);
    for (int i = 0; i < NumSprites; i++)
    {
        const auto& spr = SpriteConfig.uOAM[i];
        mix(static_cast<u32>(spr.Position[0]));
        mix(static_cast<u32>(spr.Position[1]));
        mix(static_cast<u32>(spr.Flip[0]));
        mix(static_cast<u32>(spr.Flip[1]));
        mix(static_cast<u32>(spr.Size[0]));
        mix(static_cast<u32>(spr.Size[1]));
        mix(static_cast<u32>(spr.BoundSize[0]));
        mix(static_cast<u32>(spr.BoundSize[1]));
        mix(spr.OBJMode);
        mix(spr.Type);
        mix(spr.PalOffset);
        mix(spr.TileOffset);
        mix(spr.TileStride);
        mix(spr.Rotscale);
        mix(spr.BGPrio);
        mix(spr.Mosaic);

        if (spr.Rotscale < 32)
        {
            for (int j = 0; j < 4; j++)
                mix(static_cast<u32>(SpriteConfig.uRotscale[spr.Rotscale][j]));
        }
    }

    return hash ? hash : 1;
}

bool GLRenderer2D::CanRenderCurrentOverlayForCaptureSource(u32 sourceLayerEnable,
                                                           u32 sourceBGMode,
                                                           u32 sourceVisibleBitmapMask,
                                                           bool sourceDirect3DVisible) const
{
    if (GPU2D.Num)
        return false;

    const u32 visibleBGLayers = LayerEnable & 0x0Fu;
    const u32 sourceVisibleBGLayers = sourceLayerEnable & 0x0Fu;
    const bool currentDirect3DVisible = (DispCnt & (1 << 3)) && (LayerEnable & (1 << 0));

    return sourceDirect3DVisible &&
           currentDirect3DVisible &&
           visibleBGLayers == (1u << 0) &&
           sourceVisibleBGLayers == (1u << 0) &&
           sourceBGMode == (DispCnt & 0x7u) &&
           sourceVisibleBitmapMask == 0 &&
           VisibleBitmapBGLayerMask() == 0;
}

bool GLRenderer2D::CanUseCaptureEpochBackgroundForLiveOverlay(int ystart, int yend, int& routeSlot) const
{
    routeSlot = -1;

    if (GPU2D.Num ||
        ystart != 0 ||
        yend != 192 ||
        CompositionMode() != RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        !CanUseWholeSceneScalePath() ||
        !CanUseWholeSceneOverlayOperatorPath())
    {
        return false;
    }

    const u32 visibleBGLayers = LayerEnable & 0x0Fu;
    if (visibleBGLayers != (1u << 0) ||
        !(DispCnt & (1 << 3)) ||
        !(LayerEnable & (1 << 4)) ||
        !OBJEnable ||
        VisibleBitmapBGLayerMask() != 0)
    {
        return false;
    }

    routeSlot = Parent.IsEngineRoutedToFinalBottom(GPU2D.Num, ystart, yend) ? 1 : 0;
    const auto& epoch = Parent.ActiveCaptureBackgroundEpoch[routeSlot];
    if (!epoch.Valid ||
        epoch.ConsumerRouteSlot != static_cast<u32>(routeSlot) ||
        epoch.CaptureBank >= 4 ||
        !Parent.ActiveCaptureBackgroundEpochTex[routeSlot] ||
        !(epoch.ProductMask & GLRenderer::HighResCaptureProductBackground3DUnderlay) ||
        epoch.SourceKind != GLRenderer::HighResCaptureSourceKind::CleanEngineA2DOutput)
    {
        return false;
    }

    if (!IsWholeSceneCaptureBackedHandoffGuardActive())
    {
        const auto& event = Parent.HighResDisplayCapture256Event[epoch.CaptureBank];
        if (!event.Valid ||
            event.Serial < epoch.Serial ||
            event.Serial - epoch.Serial > 2 ||
            event.RejectReason != GLRenderer::HighResCaptureRejectReason::None ||
            !(event.ProductMask & GLRenderer::HighResCaptureProductBackground3DUnderlay))
        {
            return false;
        }
    }

    const u32 epochVisibleBGLayers = epoch.SourceLayerEnable & 0x0Fu;
    return epoch.SourceDirect3DVisible &&
           epochVisibleBGLayers == (1u << 0) &&
           epoch.SourceBGMode == (DispCnt & 0x7u) &&
           epoch.SourceVisibleBitmapMask == 0;
}

bool GLRenderer2D::TryPromoteTwoPartAffineOBJPresentation(
    GLuint targetTex,
    GLuint highResBackgroundTex,
    GLuint nativeDirect3DCoverageTex,
    int ystart,
    int yend)
{
    const StrictAffineSourceEnhancementDecision sourceEnhancement =
        CurrentStrictAffineSourceEnhancementDecision(true);
    const StrictAffineSourceEnhancementDecision ordinaryScaling =
        CurrentStrictAffineOrdinaryScalingDecision(true);
    if (!targetTex || !highResBackgroundTex ||
        !WholeSceneScaleHybridStrictAffineHighRes ||
        ystart != 0 || yend != 192 || ScaleFactor <= 1)
    {
        return false;
    }

    const bool spline36 = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::Spline36Inline;
    const bool artCNN = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources;
    const bool cuNNy = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources;
    const bool cached = IsStrictAffineCachedSource(sourceEnhancement);
    // xBRZ's established full-scene 2x contract is not equivalent to a local
    // affine-only resolve over a completed capture-epoch background. Preserve
    // the selected endpoint representation instead of silently substituting
    // a different supersampling mode.

    const int sourceModelIndex = artCNN
        ? WholeSceneArtCNNModelIndex()
        : (cuNNy
            ? RendererSettings::GetGLCuNNyModelIndex(
                  WholeSceneScaleAlgorithm)
            : -1);
    const int ordinarySourceModelIndex =
        ordinaryScaling ==
            StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources
        ? WholeSceneArtCNNModelIndex()
        : (ordinaryScaling ==
               StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources
            ? RendererSettings::GetGLCuNNyModelIndex(
                  WholeSceneScaleAlgorithm)
            : -1);

    const u32 visibleBGLayers = LayerEnable & 0x0Fu;
    const int blendEffect = (BlendCnt >> 6) & 0x3;
    bool supported = !GPU2D.Num &&
        visibleBGLayers == (1u << 0) &&
        (DispCnt & (1 << 3)) &&
        (LayerEnable & (1 << 4)) && OBJEnable &&
        (DispCnt & 0xE000u) == 0 &&
        (blendEffect == 0 ||
        ((blendEffect == 2 || blendEffect == 3) && EVY == 0)) &&
        NumSprites > 0;
    int affineOBJCount = 0;
    u64 affineOAMMask[2] {};
    if (supported)
    {
        for (int sprite = 0; sprite < NumSprites; sprite++)
        {
            const auto& source = SpriteConfig.uOAM[sprite];
            if (source.OBJMode != 0 || source.Type >= 2 || source.Mosaic)
            {
                supported = false;
                break;
            }
            if (source.Rotscale >= 32)
                continue;

            const int oamIndex = SpriteOAMIndex[sprite];
            if (oamIndex < 0 || oamIndex >= 128)
            {
                supported = false;
                break;
            }
            const int oamWord = oamIndex >> 6;
            const u64 oamBit = 1ull << (oamIndex & 63);
            if ((affineOAMMask[oamWord] & oamBit) == 0)
            {
                affineOAMMask[oamWord] |= oamBit;
                affineOBJCount++;
            }
            if (source.Size[0] <= 0 || source.Size[1] <= 0 ||
                source.Size[0] > 64 || source.Size[1] > 64 ||
                source.BoundSize[0] != source.Size[0] * 2 ||
                source.BoundSize[1] != source.Size[1] * 2)
            {
                supported = false;
                break;
            }
        }
    }

    // This is the first bounded owner: one pulsing hand triangle and one
    // separate advance arrow. Larger affine sets keep their existing path.
    if (!supported || affineOBJCount != 2)
    {
        return false;
    }
    bool enhancedOBJReady = false;
    if (cached)
    {
        enhancedOBJReady = PrepareStrictAffineEnhancedOBJSources(
            sourceEnhancement,
            sourceModelIndex);
    }
    if (cached && !enhancedOBJReady)
    {
        return false;
    }

    // Use the established operand-excluded recipe. Reconstructing an
    // ordinary-only endpoint and then inserting an independently resolved
    // affine surface makes the selected scaler evaluate two different
    // neighborhoods at the boundary, which is the old Poke Ball halo failure.
    const u64 savedSemanticAffineMask[2] = {
        SemanticAffineOBJRoles.Mask[0], SemanticAffineOBJRoles.Mask[1]
    };
    SemanticAffineOBJRoles.Mask[0] |= affineOAMMask[0];
    SemanticAffineOBJRoles.Mask[1] |= affineOAMMask[1];
    const StrictAffineOrderedRecipeIntent orderedIntent =
        BuildStrictAffineOrderedRecipeIntent(ystart,
                                             yend,
                                             true,
                                             true);
    SemanticAffineOBJRoles.Mask[0] = savedSemanticAffineMask[0];
    SemanticAffineOBJRoles.Mask[1] = savedSemanticAffineMask[1];
    WholeSceneTrace.StrictAffineOBJOperandPlanRequested =
        orderedIntent.PlannedOrderedRequested;
    WholeSceneTrace.StrictAffineOBJOperandPlanRejectionMask =
        orderedIntent.OperandPlan.RejectionMask;
    WholeSceneTrace.StrictAffineOBJOperandPlanOperandCount =
        static_cast<u32>(orderedIntent.OperandPlan.BackToFront.size());
    WholeSceneTrace.StrictAffineOBJOperandPlanHash =
        orderedIntent.OperandPlan.PlanHash;
    for (const auto& operand : orderedIntent.OperandPlan.BackToFront)
    {
        if (operand.PresentationIndex >= 0)
        {
            WholeSceneTrace.StrictAffineOBJOperandPlanPresentationProductCount =
                std::max<u32>(
                    WholeSceneTrace.
                        StrictAffineOBJOperandPlanPresentationProductCount,
                    static_cast<u32>(operand.PresentationIndex + 1));
        }
    }
    WholeSceneTrace.StrictAffineOperandExcludedOverlayRequested =
        orderedIntent.OverlayRecipe.Requested;
    WholeSceneTrace.StrictAffineOperandExcludedOverlayRejectionMask =
        orderedIntent.OverlayRecipe.RejectionMask;
    if (!orderedIntent.PlannedOrderedRequested ||
        !orderedIntent.OperandPlan.Ready ||
        !orderedIntent.OrderedRecipe.Ready ||
        !orderedIntent.OverlayRecipe.Ready)
    {
        return false;
    }
    for (std::size_t inputIndex = 1;
         inputIndex < orderedIntent.OrderedRecipe.Inputs.size();
         inputIndex++)
    {
        const auto kind = orderedIntent.OrderedRecipe.Inputs[inputIndex].Kind;
        if (kind != WholeSceneCompositorInputKind::OrdinaryOBJBand &&
            kind != WholeSceneCompositorInputKind::AffineOBJGroup)
        {
            return false;
        }
    }
    if (!RenderOrdinaryOBJBandProducts(
            orderedIntent.Classification,
            ystart,
            yend,
            ordinaryScaling,
            ordinarySourceModelIndex,
            &orderedIntent.OperandPlan))
    {
        return false;
    }
    // Capture-epoch endpoint upscaling does not otherwise populate the
    // high-resolution semantic owner map consumed by ordered presentation.
    RenderNativeMetaCoverage(ystart, yend);

    u64 excludedOAMHash = 0;
    if (!RenderStrictAffineOperandExcludedOverlayBase(
            ystart,
            yend,
            orderedIntent.OverlayRecipe,
            highResBackgroundTex,
            excludedOAMHash))
    {
        return false;
    }
    WholeSceneTrace.StrictAffineOperandExcludedOverlayOAMHash =
        excludedOAMHash;
    WholeSceneTrace.StrictAffineOBJOperandPlanCleanBG3DBase = true;

    const OrderedOBJPresentationPolicy presentationPolicy =
        BuildOrderedOBJPresentationPolicy(sourceEnhancement,
                                          enhancedOBJReady,
                                          true);
    const GLuint orderedResult = RenderOrderedOBJPresentationRecipe(
        orderedIntent.OrderedRecipe,
        orderedIntent.OverlayRecipe.FirstExcludedOperand,
        ystart,
        yend,
        presentationPolicy);
    if (!orderedResult ||
        !CopyOrderedOBJPresentationResult(orderedResult,
                                          targetTex,
                                          ystart,
                                          yend))
    {
        return false;
    }

    // Ordered-base preparation is private, not a change to native/debug
    // authority. Restore the complete native endpoint products, and only pay
    // to restore their high-resolution companions when requested.
    RenderNativeExactFinalToTexture(NativeExactFinalTex,
                                    ystart,
                                    yend,
                                    false,
                                    NativeOverlayBlack3DTex,
                                    nativeDirect3DCoverageTex,
                                    true);
    RenderNativeExactFinalToTexture(NativeOutputTex,
                                    ystart,
                                    yend,
                                    false,
                                    NativeOverlayWhite3DTex,
                                    nativeDirect3DCoverageTex,
                                    true);
    if (WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
    {
        RenderNativeFinalUpscaleToTexture(NativeExactFinalTex,
                                          UpscaledExactFinalTex);
        RenderNativeFinalUpscaleToTexture(NativeOutputTex,
                                          UpscaledCoverageTex);
    }
    WholeSceneExecutionTrace.StrictAffineProductAssessment.
        OrderedOperandsReady = true;
    WholeSceneExecutionTrace.StrictAffineProductAssessment.
        OperandExcludedOverlayReady = true;
    WholeSceneExecutionTrace.StrictAffinePresentationExecutionKind =
        WholeSceneStrictAffinePresentationKind::OrderedOperands;
    WholeSceneExecutionTrace.
        OperandExcludedOverlayRecipeExecutionObserved = true;
    return true;
}

bool GLRenderer2D::RenderCurrentOverlayOverHighResBackgroundToTexture(GLuint targetTex,
                                                                      GLuint highResBackgroundTex,
                                                                      int ystart,
                                                                      int yend,
                                                                      bool applyMasterBrightness,
                                                                      GLuint* rawCompositeTex,
                                                                      bool* outputMasterBrightnessApplied,
                                                                      bool bitmapOverlay)
{
    if (outputMasterBrightnessApplied)
        *outputMasterBrightnessApplied = false;

    if (!targetTex || !highResBackgroundTex || ystart != 0 || yend != 192)
        return false;

    RenderNativePrepass(ystart, yend);

    GLuint nativeDirect3DTex = highResBackgroundTex;
    if (!bitmapOverlay && ScaleFactor > 1)
        nativeDirect3DTex = ResolveDirect3DToNative(highResBackgroundTex);

    UpdateCompositorConfig(ystart, yend);
    const auto savedCompositorConfig = CompositorConfig;

    // An identity bitmap reader has no live BG0. Probe the captured
    // layer in its own slot so each scanline keeps its real effect targets.
    if (bitmapOverlay)
    {
        RenderNativeExactFinalToTexture(NativeExactFinalTex, ystart, yend, false,
                                        0, 0, true, 0, 0, false, 0, 4);
        RenderNativeExactFinalToTexture(NativeOutputTex, ystart, yend, false,
                                        0, 0, true, 0, 0, false, 0, 5);
    }
    else
    {
        for (int layer = 0; layer < 4; layer++)
            CompositorConfig.uBGPrio[layer] = -1;

        CompositorConfig.uEnable3D = !GPU2D.Num && (DispCnt & (1 << 3));
        if (CompositorConfig.uEnable3D)
            CompositorConfig.uBGPrio[0] = BGCnt[0] & 0x3;
        CompositorConfig.uEnableOBJ = !!(LayerEnable & (1 << 4));

        glBindBuffer(GL_UNIFORM_BUFFER, CompositorConfigUBO);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(CompositorConfig), &CompositorConfig);

        WholeSceneOverlayEndpointsValid = false;
        WholeSceneOverlayEndpointSourceTex = 0;
        EnsureWholeSceneOverlayEndpoints(nativeDirect3DTex);

        RenderNativeExactFinalToTexture(NativeExactFinalTex, ystart, yend, false,
                                        NativeOverlayBlack3DTex, nativeDirect3DTex, true);
        RenderNativeExactFinalToTexture(NativeOutputTex, ystart, yend, false,
                                        NativeOverlayWhite3DTex, nativeDirect3DTex, true);
    }
    RenderNativeFinalUpscaleToTexture(NativeExactFinalTex, UpscaledExactFinalTex);
    RenderNativeFinalUpscaleToTexture(NativeOutputTex, UpscaledCoverageTex);

    const u16 legacyMasterBrightness =
        GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
    const WholeSceneOutputTransform* plannedMasterBrightness =
        applyMasterBrightness
            ? ResolveWholeSceneOutputTransformForExecution(
                  WholeScenePlan,
                  WholeSceneOutputTransformKind::MasterBrightness,
                  ystart,
                  yend)
            : nullptr;
    const bool executePlannedMasterBrightness =
        plannedMasterBrightness &&
        plannedMasterBrightness->State == legacyMasterBrightness;
    const u16 masterBrightness = executePlannedMasterBrightness
        ? static_cast<u16>(plannedMasterBrightness->State)
        : legacyMasterBrightness;
    const int brightMode = (masterBrightness >> 14) & 0x3;
    const int brightFactor = std::min<int>(masterBrightness & 0x1F, 16);
    const bool bakeMasterBrightness =
        applyMasterBrightness && (brightMode == 1 || brightMode == 2) && brightFactor > 0;
    const GLuint compositeTargetTex = bakeMasterBrightness ? HybridFinalSourceTex : targetTex;
    if (rawCompositeTex)
        *rawCompositeTex = compositeTargetTex;

    RenderOverlayComposite(UpscaledExactFinalTex,
                           UpscaledCoverageTex,
                           highResBackgroundTex,
                           false,
                           0,
                           0,
                           0,
                           0,
                           false,
                           0,
                           compositeTargetTex,
                           false,
                           0,
                           ystart,
                           yend,
                           true);
    if (!bitmapOverlay)
        TryPromoteTwoPartAffineOBJPresentation(compositeTargetTex,
                                               highResBackgroundTex,
                                               nativeDirect3DTex,
                                               ystart,
                                               yend);

    bool masterBrightnessAppliedToOutput = false;
    const bool masterBrightnessApplied =
        !bakeMasterBrightness ||
        (masterBrightnessAppliedToOutput =
             ApplyMasterBrightnessToTexture(targetTex,
                                            compositeTargetTex,
                                            ScreenW,
                                            ScreenH,
                                            ystart,
                                            yend,
                                            masterBrightness));
    if (outputMasterBrightnessApplied)
        *outputMasterBrightnessApplied = masterBrightnessAppliedToOutput;
    if (masterBrightnessAppliedToOutput && executePlannedMasterBrightness)
    {
        MarkWholeSceneOutputTransformPlanExecuted(
            WholeScenePlan,
            WholeSceneExecutionTrace,
            WholeSceneOutputTransformKind::MasterBrightness,
            ystart,
            yend,
            masterBrightness,
            plannedMasterBrightness->AuxState);
    }

    CompositorConfig = savedCompositorConfig;
    glBindBuffer(GL_UNIFORM_BUFFER, CompositorConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(CompositorConfig), &CompositorConfig);

    WholeSceneOverlayEndpointsValid = false;
    WholeSceneOverlayEndpointSourceTex = 0;
    return masterBrightnessApplied;
}

bool GLRenderer2D::ApplyMasterBrightnessToTexture(GLuint targetTex,
                                                  GLuint sourceTex,
                                                  int width,
                                                  int height,
                                                  int ystart,
                                                  int yend,
                                                  u16 masterBrightness)
{
    const int brightMode = (masterBrightness >> 14) & 0x3;
    const int brightFactor = std::min<int>(masterBrightness & 0x1F, 16);
    if (!targetTex || !sourceTex || targetTex == sourceTex ||
        brightFactor <= 0 || (brightMode != 1 && brightMode != 2))
    {
        return false;
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ArtCNNOutputFB);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, width, height);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, (ystart * height) / 192, width, ((yend - ystart) * height) / 192);

    glUseProgram(MasterBrightnessShader);
    glUniform1i(MasterBrightnessModeULoc, brightMode);
    glUniform1i(MasterBrightnessFactorULoc, brightFactor);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    return true;
}

bool GLRenderer2D::RenderCurrentLayersOverHighResCaptureBGToTexture(GLuint targetTex,
                                                                    int ystart,
                                                                    int yend)
{
    if (!targetTex || ystart != 0 || yend != 192 ||
        !CanUseWholeSceneMixedSourceACaptureBGPath())
    {
        return false;
    }

    const u32 captureBGMask = VisibleSourceAOnlyFullDisplayCaptureBGLayerMask();
    GLuint highResUnderlayTex = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((captureBGMask & (1u << layer)) == 0)
            continue;

        const auto& cfg = LayerConfig.uBGConfig[layer];
        u64 serial = 0;
        u32 sourceKind = 0;
        u32 productMask = 0;
        u32 rejectReason = 0;
        const GLuint layerTex = Parent.GetHighResDisplayCaptureFullTexForBG(cfg.Type,
                                                                            cfg.TileOffset,
                                                                            serial,
                                                                            sourceKind,
                                                                            productMask,
                                                                            rejectReason);
        if (!layerTex)
            return false;
        if (highResUnderlayTex && highResUnderlayTex != layerTex)
            return false;

        highResUnderlayTex = layerTex;
    }

    if (!highResUnderlayTex)
        return false;

    // For one captured BG the same pair of winners determines the black
    // result, its unsaturated response and the native window permissions.
    // Emit all three in one draw. Two aliased BGs still use both probes.
    const int responseMode = captureBGMask == 4u ? 6 : captureBGMask == 8u ? 7 : 0;
    BeginWholeScenePresentation();
    RecordWholeScenePresentation(WholeSceneRenderPath::SourceACaptureReplacement,
                                ystart, yend,
                                ScaleFactor > 1,
                                false,
                                false,
                                highResUnderlayTex);
    WholeSceneTrace.EffectiveSourceABackgroundSource =
        SourceABackgroundSource::FullCaptureProduct;
    WholeSceneTrace.CaptureProductKind = WholeSceneCaptureProductKind::FullCaptureProduct;
    WholeSceneTrace.CaptureRenderAction = WholeSceneCaptureRenderAction::CompositeCurrentOverlay;
    GLCaptureProductResolution product = {};
    product.Tex = highResUnderlayTex;
    product.Accepted = true;
    product.ProductKind = WholeSceneTrace.CaptureProductKind;
    product.BackgroundSource = SourceABackgroundSource::FullCaptureProduct;
    product.RenderAction = WholeSceneTrace.CaptureRenderAction;
    product.PresentationClass =
        WholeSceneCaptureProductPresentationClass::AlreadyPresented;
    RecordChosenCaptureProductTrace(product, {});

    auto phaseStart = std::chrono::steady_clock::now();
    RenderNativePrepass(ystart, yend);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativePrepass, ElapsedUS(phaseStart));

    WholeSceneOverlayEndpointsValid = false;
    WholeSceneOverlayEndpointSourceTex = 0;

    phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinalToTexture(NativeExactFinalTex,
                                    ystart,
                                    yend,
                                    false,
                                    0,
                                    0,
                                    false,
                                    NativeOverlayBlackCapture128Tex,
                                    NativeOverlayBlackCapture256Tex,
                                    false, 0, responseMode);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayBlackExactFinal, ElapsedUS(phaseStart));

    if (!responseMode)
    {
        phaseStart = std::chrono::steady_clock::now();
        RenderNativeExactFinalToTexture(NativeOutputTex, ystart, yend, false, 0, 0, false,
                                        NativeOverlayWhiteCapture128Tex, NativeOverlayWhiteCapture256Tex);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayWhiteExactFinal, ElapsedUS(phaseStart));
    }
    PreparedPresentation.NativeExactFinalValid = true;

    phaseStart = std::chrono::steady_clock::now();
    RenderNativeFinalUpscaleToTexture(NativeExactFinalTex, UpscaledExactFinalTex);
    RenderNativeFinalUpscaleToTexture(NativeOutputTex, UpscaledCoverageTex);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale, ElapsedUS(phaseStart));

    phaseStart = std::chrono::steady_clock::now();
    RenderOverlayComposite(UpscaledExactFinalTex,
                           UpscaledCoverageTex,
                           highResUnderlayTex,
                           false,
                           0,
                           0,
                           0,
                           0,
                           false,
                           0,
                           targetTex,
                           WholeSceneScaleDebugTint,
                           0,
                           ystart,
                           yend,
                           true, false,
                           NativeExactFinalTex, NativeOutputTex, NativeDirect3DOperatorTex,
                           responseMode ? OverlayOperator::CaptureResponse : OverlayOperator::BlackWhite);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite, ElapsedUS(phaseStart));

    return true;
}

bool GLRenderer2D::RenderCurrentBGOverlayOverHighResCaptureOBJToTexture(GLuint targetTex,
                                                                        int ystart,
                                                                        int yend)
{
    if (!targetTex || ystart != 0 || yend != 192 ||
        !CanUseWholeSceneMixedCaptureBackedOBJOverlayPath())
    {
        return false;
    }

    const VisibleOBJCaptureDebug debug = BuildVisibleOBJCaptureDebug();
    if (debug.Bank < 0 || debug.Bank >= 4)
        return false;

    const GLuint highResUnderlayTex = Parent.HighResDisplayCaptureFullTex[debug.Bank];
    if (!highResUnderlayTex)
        return false;

    BeginWholeScenePresentation();
    RecordWholeScenePresentation(WholeSceneRenderPath::SourceACaptureReplacement,
                                ystart, yend,
                                ScaleFactor > 1,
                                false,
                                false,
                                highResUnderlayTex);
    WholeSceneTrace.EffectiveSourceABackgroundSource =
        SourceABackgroundSource::FullCaptureProduct;
    WholeSceneTrace.CaptureProductKind = WholeSceneCaptureProductKind::FullCaptureProduct;
    WholeSceneTrace.CaptureRenderAction = WholeSceneCaptureRenderAction::CompositeCurrentOverlay;
    GLCaptureProductResolution product = {};
    product.Tex = highResUnderlayTex;
    product.Accepted = true;
    product.ProductKind = WholeSceneTrace.CaptureProductKind;
    product.BackgroundSource = SourceABackgroundSource::FullCaptureProduct;
    product.RenderAction = WholeSceneTrace.CaptureRenderAction;
    product.PresentationClass =
        WholeSceneCaptureProductPresentationClass::AlreadyPresented;
    RecordChosenCaptureProductTrace(product,
                                    {debug.Bank,
                                     0,
                                     0,
                                     0,
                                     debug.EventSerial,
                                     0,
                                     0});

    auto phaseStart = std::chrono::steady_clock::now();
    RenderNativePrepass(ystart, yend);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativePrepass, ElapsedUS(phaseStart));

    WholeSceneOverlayEndpointsValid = false;
    WholeSceneOverlayEndpointSourceTex = 0;

    const sScanlineConfig savedScanlineConfig = ScanlineConfig;
    auto uploadScanlineRange = [&]()
    {
        glBindBuffer(GL_UNIFORM_BUFFER, ScanlineConfigUBO);
        glBufferSubData(GL_UNIFORM_BUFFER,
                        ystart * sizeof(sScanlineConfig::sScanline),
                        (yend - ystart) * sizeof(sScanlineConfig::sScanline),
                        &ScanlineConfig.uScanline[ystart]);
    };
    auto setBackdrop = [&](u32 color)
    {
        for (int y = ystart; y < yend; y++)
            ScanlineConfig.uScanline[y].BackColor = color;
    };

    setBackdrop(0x0000);
    phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinalToTexture(NativeExactFinalTex,
                                    ystart,
                                    yend,
                                    false,
                                    0,
                                    0,
                                    false,
                                    0,
                                    0,
                                    true);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayBlackExactFinal, ElapsedUS(phaseStart));

    setBackdrop(0x7FFF);
    phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinalToTexture(NativeOutputTex,
                                    ystart,
                                    yend,
                                    false,
                                    0,
                                    0,
                                    false,
                                    0,
                                    0,
                                    true);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayWhiteExactFinal, ElapsedUS(phaseStart));
    PreparedPresentation.NativeExactFinalValid = true;

    ScanlineConfig = savedScanlineConfig;
    uploadScanlineRange();

    phaseStart = std::chrono::steady_clock::now();
    RenderNativeFinalUpscaleToTexture(NativeExactFinalTex, UpscaledExactFinalTex);
    RenderNativeFinalUpscaleToTexture(NativeOutputTex, UpscaledCoverageTex);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale, ElapsedUS(phaseStart));

    phaseStart = std::chrono::steady_clock::now();
    RenderOverlayComposite(UpscaledExactFinalTex,
                           UpscaledCoverageTex,
                           highResUnderlayTex,
                           false,
                           0,
                           0,
                           0,
                           0,
                           false,
                           0,
                           targetTex,
                           WholeSceneScaleDebugTint,
                           0,
                           ystart,
                           yend,
                           true);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite, ElapsedUS(phaseStart));

    return true;
}

void GLRenderer2D::RenderNativeMetaCoverage(int ystart, int yend)
{
    LayerFilterHistory.Valid = false;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, UpscaledStateFB);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glColorMaski(1, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(3, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, ScreenW, ScreenH);

    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * ScaleFactor, ScreenW, (yend-ystart) * ScaleFactor);

    glUseProgram(NativeUpscaleShader);
    glUniform1i(NativeUpscaleScaleULoc, ScaleFactor);
    glUniform1i(NativeUpscaleLegacyFilterULoc, !WholeSceneScaleSourceBoundaryGuard);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, NativeTopColorTex);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, NativeSecondColorTex);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, NativeMetaTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(3, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::RenderFullscreenPass(GLuint shader, GLuint outputFB, int width, int height, GLuint source0, GLuint source1)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, outputFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(shader);
    GLint outputSizeLoc = Parent.Uniforms.Get(shader, "uOutputSize");
    if (outputSizeLoc >= 0)
        glUniform2f(outputSizeLoc, (float)width, (float)height);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, source0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, source1);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);
}

void GLRenderer2D::RenderFullscreenPassToTexture(GLuint shader, GLuint targetTex, int width, int height, GLuint source0, GLuint source1)
{
    glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    RenderFullscreenPass(shader, ArtCNNOutputFB, width, height, source0, source1);
}

bool GLRenderer2D::PrepareStrictAffineOrdinaryOBJNativeStack(
    StrictAffineSourceEnhancementDecision sourceEnhancement,
    int sourceModelIndex,
    int ystart,
    int yend)
{
    const bool spline36 = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::Spline36Inline;
    const bool artcnn = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources;
    const bool cuNNy = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources;
    const bool nnedi3 = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources;
    const bool xbrz = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources;
    if (!spline36 && !artcnn && !cuNNy && !nnedi3 && !xbrz)
        return false;

    // The normal native stack already owns ordinary OBJ edge reconstruction,
    // window/effect metadata, and the selected scaler's boundary behavior.
    // Reuse that product; only its ordinary-OBJ winner will be merged later.
    RenderNativePrepass(ystart, yend);

    if (spline36)
    {
        RenderNativeUpscale(0, 192);
        return true;
    }

    if (nnedi3)
    {
        RenderNativeUpscale(0, 192);
        LayerFilterHistory.Valid = false;
        return RenderNNEDI32xGuarded(
            NativeTopColorTex, UpscaledTopColorTex, false);
    }

    if (xbrz)
    {
        RenderNativeUpscale(0, 192);
        LayerFilterHistory.Valid = false;
        RenderXBRZGuarded(NativeTopColorTex,
                          UpscaledTopColorTex,
                          false);
        return true;
    }

    if (sourceModelIndex < 0)
    {
        return false;
    }

    if (artcnn)
    {
        RenderNativeUpscale(0, 192);
        LayerFilterHistory.Valid = false;
        return RenderArtCNN2xGuarded(sourceModelIndex,
                                     NativeTopColorTex,
                                     UpscaledTopColorTex,
                                     false);
    }

    // CuNNy's post-scale boundary guard consumes the native-stack metadata.
    // Generate the complete Spline36 stack first: CuNNy replaces top color,
    // while the affine presentation underlay may need the reconstructed
    // semantic second color when native top is the affine OBJ being removed.
    RenderNativeUpscale(0, 192);
    LayerFilterHistory.Valid = false;
    return RenderCuNNy2xGuarded(sourceModelIndex,
                                NativeTopColorTex,
                                UpscaledTopColorTex,
                                false);
}

void GLRenderer2D::RenderStrictAffineOrdinaryOBJComposite(
    int ystart,
    int yend,
    u32 nativeStackBGMask,
    GLuint baseTex,
    GLuint targetFB,
    bool buildAffineUnderlay)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glViewport(0, 0, ScreenW, ScreenH);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * ScaleFactor, ScreenW,
              (yend - ystart) * ScaleFactor);

    glUseProgram(StrictAffineOrdinaryOBJCompositeShader);
    glUniform1i(StrictAffineOrdinaryOBJCompositeScaleULoc, ScaleFactor);
    glUniform1i(StrictAffineOrdinaryOBJCompositeNativeStackBGMaskULoc,
                static_cast<GLint>(nativeStackBGMask));
    glUniform1i(StrictAffineOrdinaryOBJCompositeDebugTintULoc,
                WholeSceneScaleDebugTint);
    glUniform1i(StrictAffineOrdinaryOBJCompositeBuildUnderlayULoc,
                buildAffineUnderlay);
    u32 ordinaryEquivalentMask[4];
    GetOrdinaryEquivalentAffineSpriteMask(ordinaryEquivalentMask);
    glUniform4ui(StrictAffineOrdinaryOBJCompositeOrdinaryEquivalentMaskULoc,
                 ordinaryEquivalentMask[0], ordinaryEquivalentMask[1],
                 ordinaryEquivalentMask[2], ordinaryEquivalentMask[3]);
    glBindBufferBase(GL_UNIFORM_BUFFER, 23, CompositorConfigUBO);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, baseTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, UpscaledTopColorTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, UpscaledSecondColorTex);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, UpscaledMetaTex);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, UpscaledCoverageTex);
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D_ARRAY, NativeOBJLayerTex);
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D_ARRAY, StrictAffineOBJLayerTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2 * 3);

    if (buildAffineUnderlay)
        glUniform1i(StrictAffineOrdinaryOBJCompositeBuildUnderlayULoc, 0);
    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::RenderStrictAffineMaskedOBJMask(int ystart, int yend,
                                                   u32 ownerMask)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, StrictAffineMaskedOBJMaskFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glViewport(0, 0, ScreenW, ScreenH);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * ScaleFactor, ScreenW,
              (yend - ystart) * ScaleFactor);

    glUseProgram(StrictAffineMaskedOBJMaskShader);
    glUniform1i(StrictAffineMaskedOBJMaskScaleULoc, ScaleFactor);
    const GLint shaderOwnerMask = ownerMask == static_cast<u32>(-1)
        ? -1
        : (ownerMask == static_cast<u32>(-2)
            ? -2
            : static_cast<GLint>(ownerMask));
    glUniform1i(StrictAffineMaskedOBJMaskOwnerULoc, shaderOwnerMask);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, UpscaledMetaTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_ARRAY, NativeOBJLayerTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D_ARRAY, StrictAffineOBJLayerTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2 * 3);

    if (ownerMask != 0)
        glUniform1i(StrictAffineMaskedOBJMaskOwnerULoc, 0);
    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::RenderStrictAffineMaskedOBJMLAA(int ystart,
                                                   int yend,
                                                   GLuint sourceTex,
                                                   GLuint targetFB,
                                                   bool debugCoverage)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glViewport(0, 0, ScreenW, ScreenH);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * ScaleFactor, ScreenW,
              (yend - ystart) * ScaleFactor);

    glUseProgram(StrictAffineMaskedOBJMLAAShader);
    glUniform1i(StrictAffineMaskedOBJMLAAScaleULoc, ScaleFactor);
    glUniform1i(StrictAffineMaskedOBJMLAADebugCoverageULoc,
                debugCoverage);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, StrictAffineMaskedOBJMaskTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2 * 3);

    if (debugCoverage)
        glUniform1i(StrictAffineMaskedOBJMLAADebugCoverageULoc, 0);

    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::RenderAffineOBJPresentationComposite(
    int ystart,
    int yend,
    bool subpixelPresentationCoverage,
    bool premultipliedSubpixelPresentation)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, StrictAffineCandidateFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glViewport(0, 0, ScreenW, ScreenH);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * ScaleFactor, ScreenW,
              (yend - ystart) * ScaleFactor);

    glUseProgram(AffineOBJPresentationCompositeShader);
    glBindBufferBase(GL_UNIFORM_BUFFER, 23, CompositorConfigUBO);
    glUniform1i(AffineOBJPresentationCompositeScaleULoc, ScaleFactor);
    glUniform1i(AffineOBJPresentationCompositeSubpixelCoverageULoc,
                subpixelPresentationCoverage);
    if (AffineOBJPresentationCompositePremultipliedSubpixelULoc >= 0)
    {
        glUniform1i(AffineOBJPresentationCompositePremultipliedSubpixelULoc,
                    premultipliedSubpixelPresentation);
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, OutputTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_ARRAY, AffinePresentationOBJLayerTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, UpscaledMetaTex);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D_ARRAY, NativeOBJLayerTex);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D_ARRAY, StrictAffineOBJLayerTex);
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, AffinePresentationUnderlayTex);
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D_ARRAY,
                  StrictAffineSupersamplePresentationOBJLayerTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2 * 3);

    if (subpixelPresentationCoverage)
        glUniform1i(AffineOBJPresentationCompositeSubpixelCoverageULoc, 0);
    if (premultipliedSubpixelPresentation &&
        AffineOBJPresentationCompositePremultipliedSubpixelULoc >= 0)
    {
        glUniform1i(AffineOBJPresentationCompositePremultipliedSubpixelULoc,
                    0);
    }
    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::RenderNativeResolve(int ystart, int yend)
{
    RenderNativeResolveToTexture(OutputTex,
                                 ystart,
                                 yend,
                                 WholeSceneScaleDebugTint,
                                 WholeSceneScaleExactFinalFallback,
                                 CanUseWholeSceneForegroundOverlayPath());
}

void GLRenderer2D::RenderNativeResolveToTexture(GLuint targetTex,
                                                int ystart,
                                                int yend,
                                                bool debugTint,
                                                bool useExactFinalFallback,
                                                bool useForegroundOverlay)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    if (targetTex == OutputTex)
    {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
    }
    else
    {
        glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetTex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ArtCNNOutputFB);
    }

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, ScreenW, ScreenH);

    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * ScaleFactor, ScreenW, (yend-ystart) * ScaleFactor);

    glUseProgram(NativeResolveShader);
    glUniform1i(NativeResolveScaleULoc, ScaleFactor);
    glUniform1i(NativeResolveUseExactFinalFallbackULoc, useExactFinalFallback);
    glUniform1i(NativeResolveUseForegroundOverlayULoc, useForegroundOverlay);
    glUniform1i(NativeResolveDebugTintULoc, debugTint);
    glUniform1i(NativeResolveNativeExactOutputULoc, false);
    glBindBufferBase(GL_UNIFORM_BUFFER, 23, CompositorConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 22, ScanlineConfigUBO);

    glBindBuffer(GL_UNIFORM_BUFFER, ScanlineConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER,
                    ystart * sizeof(sScanlineConfig::sScanline),
                    (yend - ystart) * sizeof(sScanlineConfig::sScanline),
                    &ScanlineConfig.uScanline[ystart]);

    UpdateCompositorConfig(ystart, yend);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, UpscaledTopColorTex);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, UpscaledSecondColorTex);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, UpscaledMetaTex);

    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, UpscaledCoverageTex);

    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, UpscaledExactFinalTex);

    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, Parent.Display3DTexture());

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    glDisable(GL_SCISSOR_TEST);
}

GLuint GLRenderer2D::ResolveDirect3DToNative(GLuint sourceTex)
{
    if (!sourceTex)
        sourceTex = Parent.Display3DTexture();

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, NativeDirect3DFB);
    const GLenum native3DResolveOutputs[] = {
        GL_COLOR_ATTACHMENT0,
        GL_COLOR_ATTACHMENT1,
        GL_COLOR_ATTACHMENT2,
    };
    glDrawBuffers(3, native3DResolveOutputs);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, 256, 192);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(Native3DResolveShader);
    int filterMode = 0;
    if (WholeSceneScaleFinalUpscale3DFilter == RendererSettings::FinalUpscale3DDownsampleFilter::Linear)
        filterMode = 1;
    else if (WholeSceneScaleFinalUpscale3DFilter == RendererSettings::FinalUpscale3DDownsampleFilter::Tent)
        filterMode = 2;
    glUniform1i(Native3DResolveFilterModeULoc, filterMode);
    glUniform1i(Native3DResolveCoverageAwareULoc, WholeSceneScaleFinalUpscale3DCoverageAware);
    glUniform1i(Native3DResolveRepresentativeSemanticsULoc, WholeSceneScaleFinalUpscale3DRepresentativeSemantics);
    glUniform1i(Native3DResolveSplitSemanticsULoc, WholeSceneScaleFinalUpscale3DSplitSemantics);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    return NativeDirect3DCompositorTex;
}

bool GLRenderer2D::UpdateCaptureBackedHandoff3DSnapshot(GLuint sourceTex)
{
    const int slot = std::min<int>(CaptureBackedHandoff.CurrentSlot, kCaptureBackedHandoffRouteSlots - 1);
    if (!sourceTex || !CaptureBackedRouteGL[slot].Handoff3DTex || !glBlitFramebuffer)
        return false;

    glBindFramebuffer(GL_READ_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, sourceTex, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, CaptureBackedRouteGL[slot].Handoff3DFB);
    glFramebufferTexture(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, CaptureBackedRouteGL[slot].Handoff3DTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glDisable(GL_SCISSOR_TEST);

    glBlitFramebuffer(0, 0, ScreenW, ScreenH,
                      0, 0, ScreenW, ScreenH,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    LatchCaptureBackedHandoffSnapshot(slot, CaptureBackedHandoff.CurrentKey);
    return true;
}

void GLRenderer2D::RenderOverlay3DEndpoint(GLuint targetTex, GLuint nativeDirect3DTex, bool whiteEndpoint)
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

    glViewport(0, 0, 256, 192);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(OverlayEndpointShader);
    glUniform1i(OverlayEndpointWhiteULoc, whiteEndpoint);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, nativeDirect3DTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);
}

void GLRenderer2D::EnsureWholeSceneOverlayEndpoints(GLuint nativeDirect3DTex)
{
    if (WholeSceneOverlayEndpointsValid &&
        WholeSceneOverlayEndpointSourceTex == nativeDirect3DTex)
    {
        return;
    }

    auto phaseStart = std::chrono::steady_clock::now();
    RenderOverlay3DEndpoint(NativeOverlayBlack3DTex, nativeDirect3DTex, false);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayEndpoint, ElapsedUS(phaseStart));

    phaseStart = std::chrono::steady_clock::now();
    RenderOverlay3DEndpoint(NativeOverlayWhite3DTex, nativeDirect3DTex, true);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayEndpoint, ElapsedUS(phaseStart));

    WholeSceneOverlayEndpointsValid = true;
    WholeSceneOverlayEndpointSourceTex = nativeDirect3DTex;
}

bool GLRenderer2D::RenderStrictAffineOperandExcludedOverlayBase(
    int ystart,
    int yend,
    const WholeSceneOperandExcludedOverlayRecipe& recipe,
    GLuint highResDirect3DTex,
    u64& excludedOAMHash)
{
    excludedOAMHash = 0;
    if (!recipe.Ready || recipe.YStart != ystart || recipe.YEnd != yend ||
        ystart != 0 || yend != 192 || !highResDirect3DTex ||
        !NativeOperandExcludedOBJLayerFB ||
        !NativeOperandExcludedOBJLayerTex)
    {
        return false;
    }

    const u64 excludedOAMMask[2] = {
        recipe.ExcludedOAMMask[0], recipe.ExcludedOAMMask[1]
    };
    if ((excludedOAMMask[0] | excludedOAMMask[1]) == 0)
        return false;

    u32 includedSpriteMask[4] {};
    u64 observedExcludedOAMMask[2] {};
    for (int sprite = 0; sprite < NumSprites; sprite++)
    {
        const int oamIndex = SpriteOAMIndex[sprite];
        if (oamIndex < 0 || oamIndex >= 128)
            continue;
        const int word = oamIndex >> 6;
        const u64 bit = 1ull << (oamIndex & 63);
        if ((excludedOAMMask[word] & bit) != 0)
        {
            observedExcludedOAMMask[word] |= bit;
            continue;
        }
        includedSpriteMask[sprite >> 5] |= 1u << (sprite & 31);
    }
    if (observedExcludedOAMMask[0] != excludedOAMMask[0] ||
        observedExcludedOAMMask[1] != excludedOAMMask[1])
    {
        return false;
    }

    // Hash the exact removed set independently from the plan hash. A trace
    // mismatch therefore exposes either an incomplete endpoint exclusion or
    // an operand-plan publication error.
    constexpr u64 fnvOffset = 1469598103934665603ull;
    constexpr u64 fnvPrime = 1099511628211ull;
    excludedOAMHash = fnvOffset;
    for (u64 value : excludedOAMMask)
    {
        for (int byte = 0; byte < 8; byte++)
        {
            excludedOAMHash ^= (value >> (byte * 8)) & 0xFFu;
            excludedOAMHash *= fnvPrime;
        }
    }
    if (!excludedOAMHash)
        excludedOAMHash = 1;

    RenderSpritesToLayer(0,
                         192,
                         0,
                         false,
                         false,
                         NativeOperandExcludedOBJLayerFB,
                         false,
                         1,
                         false,
                         false,
                         false,
                         0,
                         includedSpriteMask);

    GLuint nativeDirect3DTex = highResDirect3DTex;
    if (ScaleFactor > 1)
    {
        nativeDirect3DTex = ResolveDirect3DToNative(highResDirect3DTex);
        PreparedPresentation.Native3DResolveValid = true;
        PreparedPresentation.Native3DSemanticsValid = true;
        WholeSceneTrace.Native3DSource =
            WholeSceneNative3DSource::HighResResolved;
    }
    else
    {
        WholeSceneTrace.Native3DSource =
            WholeSceneNative3DSource::NativeRendered;
    }
    if (!nativeDirect3DTex)
        return false;

    auto phaseStart = std::chrono::steady_clock::now();
    // Keep native-resolved Direct3D alpha out of every image reconstructed by
    // a nonlinear scaler. These three stable probes encode the compositor
    // with Direct3D absent, opaque black, and opaque white. The final pass
    // applies the real high-resolution alpha after reconstruction.
    RenderNativeExactFinalToTexture(NativeExactFinalTex,
                                    ystart,
                                    yend,
                                    false,
                                    NativeOverlayBlack3DTex,
                                    nativeDirect3DTex,
                                    false,
                                    0,
                                    0,
                                    false,
                                    NativeOperandExcludedOBJLayerTex,
                                    1);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayBlackExactFinal,
                              ElapsedUS(phaseStart));
    phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinalToTexture(NativeOutputTex,
                                    ystart,
                                    yend,
                                    false,
                                    NativeOverlayWhite3DTex,
                                    nativeDirect3DTex,
                                    false,
                                    0,
                                    0,
                                    false,
                                    NativeOperandExcludedOBJLayerTex,
                                    2);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayWhiteExactFinal,
                              ElapsedUS(phaseStart));
    phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinalToTexture(NativeOverlayTrueFinalTex,
                                    ystart,
                                    yend,
                                    false,
                                    nativeDirect3DTex,
                                    nativeDirect3DTex,
                                    false,
                                    0,
                                    0,
                                    false,
                                    NativeOperandExcludedOBJLayerTex,
                                    3);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayTrueExactFinal,
                              ElapsedUS(phaseStart));

    phaseStart = std::chrono::steady_clock::now();
    RenderNativeFinalUpscaleToTexture(NativeExactFinalTex,
                                      UpscaledExactFinalTex);
    RenderNativeFinalUpscaleToTexture(NativeOutputTex,
                                      UpscaledCoverageTex);
    RenderNativeFinalUpscaleToTexture(NativeOverlayTrueFinalTex,
                                      UpscaledOverlayOpaqueWhiteTex);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale,
                              ElapsedUS(phaseStart));

    phaseStart = std::chrono::steady_clock::now();
    RenderOverlayComposite(UpscaledExactFinalTex,
                           UpscaledCoverageTex,
                           highResDirect3DTex,
                           false,
                           0,
                           0,
                           0,
                           0,
                           false,
                           0,
                           StrictAffineCandidateTex,
                           false,
                           0,
                           ystart,
                           yend,
                           true,
                           true,
                           UpscaledOverlayOpaqueWhiteTex,
                           NativeDirect3DSemanticsTex,
                           NativeDirect3DOperatorTex,
                           OverlayOperator::Direct3D);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite,
                              ElapsedUS(phaseStart));
    return true;
}

void GLRenderer2D::RenderOverlayComposite(GLuint overlayBlackTex,
                                          GLuint overlayWhiteTex,
                                          GLuint direct3DTex,
                                          bool conservativeHybrid,
                                          GLuint hybridForegroundTex,
                                          GLuint hybridNativeFallbackTex,
                                          GLuint hybrid2DBaseTex,
                                          GLuint hybridLegacyCandidateTex,
                                          bool useHybridLegacyCandidate,
                                          GLuint nativeRole3DTex,
                                          GLuint targetTex,
                                          bool forceDebugTint,
                                          int hybridDebugMode,
                                          int ystart,
                                          int yend,
                                          bool direct3DPresentationSpace,
                                          bool straightDirect3DColor,
                                          GLuint overlayOpaqueWhiteTex,
                                          GLuint native3DSemanticsTex,
                                          GLuint native3DOperatorTex,
                                          OverlayOperator operation,
                                          int presentationScale,
                                          bool useConfiguredDebugTint)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    if (targetTex)
    {
        glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetTex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ArtCNNOutputFB);
    }
    else
    {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
    }

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    if (auto* shadow = LCDRouteShadow::Hybrid())
    {
        using H = HybridDemandShadow;
        shadow->logical = true;
        const bool selector = conservativeHybrid && !ForceHybridOverlayAssist();
        const bool tint = forceDebugTint || (useConfiguredDebugTint && WholeSceneScaleDebugTint);
        for (int y = ystart; y < yend; ++y)
        {
            auto& row = shadow->rows[GPU2D.Num][y];
            const auto& scanline = ScanlineConfig.uScanline[y];
            const auto route = selector ? H::Selector(scanline.HasDirect3D(), tint)
                                        : H::Route::EndpointOperator;
            if (!targetTex)
            {
                row.route = route;
                row.baseEnabled = WholeSceneScaleHybridForeground2DBase;
                row.legacyWinsBase = useHybridLegacyCandidate;
            }
            else if (forceDebugTint || hybridDebugMode)
                row.diagnostic |= H::Presentation(route, WholeSceneScaleHybridForeground2DBase, useHybridLegacyCandidate);
        }
    }

    const int outputScale = presentationScale ? presentationScale : ScaleFactor;
    glViewport(0, 0, 256 * outputScale, 192 * outputScale);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * outputScale, 256 * outputScale, (yend - ystart) * outputScale);

    const GLuint shader = conservativeHybrid ? OverlayHybridCompositeShader : OverlayCompositeShader;
    const GLint scaleULoc = conservativeHybrid ? OverlayHybridCompositeScaleULoc : OverlayCompositeScaleULoc;
    const GLint debugTintULoc = conservativeHybrid ? OverlayHybridCompositeDebugTintULoc : OverlayCompositeDebugTintULoc;
    const GLint legacyUnderlayULoc = conservativeHybrid ? OverlayHybridCompositeLegacyUnderlayULoc : OverlayCompositeLegacyUnderlayULoc;
    const GLint direct3DPresentationSpaceULoc = conservativeHybrid ? OverlayHybridCompositeDirect3DPresentationSpaceULoc : OverlayCompositeDirect3DPresentationSpaceULoc;

    glUseProgram(shader);
    glUniform1i(scaleULoc, outputScale);
    glUniform1i(debugTintULoc, forceDebugTint || (useConfiguredDebugTint && WholeSceneScaleDebugTint));
    glUniform1i(legacyUnderlayULoc, WholeSceneScaleOverlayLegacyUnderlay);
    glUniform1i(direct3DPresentationSpaceULoc, direct3DPresentationSpace);
    if (!conservativeHybrid)
    {
        glUniform1i(OverlayCompositeStraightDirect3DColorULoc,
                    straightDirect3DColor);
        glUniform1i(OverlayCompositeOperatorULoc,
                    static_cast<GLint>(operation));
    }
    if (conservativeHybrid)
    {
        const bool forceOverlayAssist = ForceHybridOverlayAssist();
        glUniform1i(OverlayHybridCompositeConservativeHybridULoc, true);
        glUniform1i(OverlayHybridCompositeWindowEdgeAssistULoc, WholeSceneScaleHybridWindowEdgeAssist);
        glUniform1i(OverlayHybridCompositeTarget2AlphaBlendAssistULoc, WholeSceneScaleHybridTarget2AlphaBlendAssist);
        glUniform1i(OverlayHybridCompositeNativeEffectGuardULoc, WholeSceneScaleHybridNativeEffectGuard);
        glUniform1i(OverlayHybridCompositeForeground2DBaseULoc,
                    WholeSceneScaleHybridForeground2DBase &&
                    HybridSelectorUsesLayerCandidates(useHybridLegacyCandidate, forceOverlayAssist));
        glUniform1i(OverlayHybridCompositeLegacyCandidateULoc, useHybridLegacyCandidate);
        glUniform1i(OverlayHybridCompositeForceOverlayAssistULoc, forceOverlayAssist);
        glUniform1i(OverlayHybridCompositeDebugModeULoc, hybridDebugMode);
    }
    glBindBufferBase(GL_UNIFORM_BUFFER, 22, ScanlineConfigUBO);
    if (conservativeHybrid)
        glBindBufferBase(GL_UNIFORM_BUFFER, 23, CompositorConfigUBO);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, overlayBlackTex);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, overlayWhiteTex);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, direct3DTex);

    if (!conservativeHybrid)
    {
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D,
                      overlayOpaqueWhiteTex
                          ? overlayOpaqueWhiteTex : BlankColorTex);

        glActiveTexture(GL_TEXTURE4);
        glBindTexture(GL_TEXTURE_2D,
                      native3DSemanticsTex
                          ? native3DSemanticsTex : BlankColorTex);

        glActiveTexture(GL_TEXTURE5);
        glBindTexture(GL_TEXTURE_2D,
                      native3DOperatorTex
                          ? native3DOperatorTex : BlankColorTex);
    }

    if (conservativeHybrid)
    {
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, NativeMetaTex);

        glActiveTexture(GL_TEXTURE4);
        glBindTexture(GL_TEXTURE_2D, NativeTopColorTex);

        glActiveTexture(GL_TEXTURE5);
        glBindTexture(GL_TEXTURE_2D, hybridForegroundTex);

        glActiveTexture(GL_TEXTURE6);
        glBindTexture(GL_TEXTURE_2D, hybridNativeFallbackTex);

        glActiveTexture(GL_TEXTURE7);
        glBindTexture(GL_TEXTURE_2D, nativeRole3DTex);

        glActiveTexture(GL_TEXTURE8);
        glBindTexture(GL_TEXTURE_2D, hybrid2DBaseTex);

        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_2D, useHybridLegacyCandidate ? hybridLegacyCandidateTex : BlankColorTex);

    }

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::RenderOverlayDebugTexture(GLuint targetTex,
                                             int width,
                                             int height,
                                             GLuint overlayBlackTex,
                                             GLuint overlayWhiteTex,
                                             GLuint direct3DTex,
                                             GLuint nativeFinalTex,
                                             int debugMode)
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

    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(OverlayDebugShader);
    glUniform1i(OverlayDebugModeULoc, debugMode);
    glUniform1i(OverlayDebugLegacyUnderlayULoc, WholeSceneScaleOverlayLegacyUnderlay);
    glBindBufferBase(GL_UNIFORM_BUFFER, 22, ScanlineConfigUBO);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, overlayBlackTex);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, overlayWhiteTex);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, direct3DTex);

    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, nativeFinalTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);
}

void GLRenderer2D::RenderScreenCompositorOutput(int ystart, int yend,
                                                  int layerFilterMode,
                                                  bool noWrapFilterTaps,
                                                  bool debugTint)
{
    RenderCompositorPass(OutputFB, OBJLayerTex, ScreenW, ScreenH, ystart, yend,
                         ScaleFactor, layerFilterMode, noWrapFilterTaps, false, debugTint);
}

void GLRenderer2D::RenderScreenCurrent(int ystart, int yend,
                                       bool currentFragmentationFallback,
                                       WholeSceneCurrentPathReason reason)
{
    BeginWholeScenePresentation();
    RecordWholeScenePresentation(WholeSceneRenderPath::Current, ystart, yend,
                                false, false, false, Parent.Display3DTexture(),
                                false, currentFragmentationFallback);
    WholeSceneTrace.CurrentReason = reason;
    RenderScreenCompositorOutput(ystart, yend, 0, false, false);
}

void GLRenderer2D::RenderScreenWholeSceneLegacy(int ystart, int yend, bool cleanHybridCandidate)
{
    BeginWholeScenePresentation();
    RecordWholeScenePresentation(WholeSceneRenderPath::LegacyNativeUpscale, ystart, yend,
                                false, false, false, Parent.Display3DTexture());
    auto phaseStart = std::chrono::steady_clock::now();
    RenderNativePrepass(ystart, yend);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativePrepass, ElapsedUS(phaseStart));
    if (!cleanHybridCandidate && WholeSceneScaleExactFinalFallback && !CanUseWholeSceneForegroundOverlayPath())
    {
        phaseStart = std::chrono::steady_clock::now();
        RenderNativeExactFinal(ystart, yend);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativeExactFinal, ElapsedUS(phaseStart));
        PreparedPresentation.NativeExactFinalValid = true;
        RecordWholeSceneNativeProductChunk(
            ystart, yend, WholeScenePlan.SelectedRepresentationProduct);
    }
    RenderNativeUpscale(ystart, yend);
    RenderNativeResolve(ystart, yend);
}

void GLRenderer2D::RenderScreenWholeSceneHighRes(int ystart, int yend)
{
    BeginWholeScenePresentation();
    RecordWholeScenePresentation(WholeSceneRenderPath::HighResCompositor, ystart, yend,
                                ScaleFactor > 1, false, false, Parent.Display3DTexture());
    const int layerFilterMode = WholeSceneHighResLayerFilterMode();
    RenderScreenCompositorOutput(ystart, yend, layerFilterMode,
                                 layerFilterMode != 0 && WholeSceneScaleNoWrapFilterTaps,
                                 WholeSceneScaleDebugTint);
}

void GLRenderer2D::RecordStrictAffineConstantBackdropUnderlayProofs(
    int ystart,
    int yend)
{
    u32 priorities = 0;
    for (u32 bg = 0; bg < 4; ++bg) priorities |= (BGCnt[bg] & 3u) << (bg * 2);
    for (int bg = 2; bg <= 3; bg++)
    {
        if ((LayerEnable & (1u << bg)) == 0)
            continue;

        const u32 type = LayerConfig.uBGConfig[bg].Type;
        if (!IsAffineBGSource(type))
            continue;

        WholeSceneTrace.StrictAffineUnderlayCandidateBGMask |= 1u << bg;
        u32& rejectReasons = bg == 2
            ? WholeSceneTrace.StrictAffineBG2UnderlayRejectReasons
            : WholeSceneTrace.StrictAffineBG3UnderlayRejectReasons;
        u32& backdropColor = bg == 2
            ? WholeSceneTrace.StrictAffineBG2UnderlayBackdropColor
            : WholeSceneTrace.StrictAffineBG3UnderlayBackdropColor;

        if (ystart < 0 || yend > 192 || ystart >= yend)
        {
            rejectReasons |= StrictAffineUnderlayRejectInvalidRange;
            continue;
        }

        backdropColor = ScanlineConfig.uScanline[ystart].BackColor;
        for (int line = ystart + 1; line < yend; line++)
        {
            if (ScanlineConfig.uScanline[line].BackColor != backdropColor)
            {
                rejectReasons |= StrictAffineUnderlayRejectBackdropVaries;
                break;
            }
        }

        if (HasLowerBackground(LayerEnable, priorities, bg))
            rejectReasons |= StrictAffineUnderlayRejectLowerBG;

        if ((LayerEnable & (1u << 4)) && OBJEnable && NumSprites > 0)
        {
            for (int sprite = 0; sprite < NumSprites; sprite++)
            {
                const auto& source = SpriteConfig.uOAM[sprite];
                if (source.OBJMode != 2 &&
                    !OBJColorPrioritiesAboveBGs(1u << source.BGPrio, 1u << bg, priorities))
                {
                    rejectReasons |= StrictAffineUnderlayRejectLowerOBJ;
                    break;
                }
            }
        }

        // Folding a constant backdrop into reconstructed affine RGB is safe
        // across brightness effects only when the logical affine layer and
        // backdrop have identical Target-1 membership. Semi-transparent OBJ
        // can still force alpha blending, so Target-2 membership must agree
        // independently.
        if (!HasEqualBackdropTargetMembership(BlendCnt & 0x3Fu, bg))
            rejectReasons |= StrictAffineUnderlayRejectTarget1Mismatch;
        if (!HasEqualBackdropTargetMembership((BlendCnt >> 8) & 0x3Fu, bg))
            rejectReasons |= StrictAffineUnderlayRejectTarget2Mismatch;

        if (rejectReasons == StrictAffineUnderlayRejectNone)
            WholeSceneTrace.StrictAffineConstantBackdropProofBGMask |= 1u << bg;
    }
}

bool GLRenderer2D::BoundAlignedSpriteArtwork(LocalizedOBJFootprint& footprint) const
{
    footprint={};
    for (int i=0;i<NumSprites;++i)
    {
        const auto& sprite=SpriteConfig.uOAM[i];
        if (sprite.Rotscale==~0u) continue;
        if (!IsOrdinaryEquivalentAffineSprite(i)) return false;
        const int w=sprite.Size[0], h=sprite.Size[1];
        const int x=int(sprite.Position[0])+(int(sprite.BoundSize[0])-w)/2;
        const int y=int(sprite.Position[1])+(int(sprite.BoundSize[1])-h)/2;
        // The artwork cache records palette-index presence in bit 16.
        const auto& pixels=SpriteArtworkPixels[i];
        if (pixels.size()!=size_t(w*h)) return false;
        for (int sy=0;sy<h;++sy)
        {
            const int row=(y+sy)&255;
            if (row>=192) continue;
            int first=256, last=0;
            for (int sx=0;sx<w;++sx)
            {
                if (!(pixels[sy*w+sx]&0x10000u) || x+sx<0 || x+sx>=256) continue;
                first=std::min(first,x+sx);
                last=std::max(last,x+sx+1);
            }
            if (first>=last) continue;
            footprint.Coverage.Include(i,first,last,row);
            footprint.Left=std::min(footprint.Left,first);
            footprint.Right=std::max(footprint.Right,last);
            footprint.Top=std::min(footprint.Top,row);
            footprint.Bottom=std::max(footprint.Bottom,row+1);
        }
    }
    return footprint.Left<footprint.Right && footprint.Top<footprint.Bottom;
}

bool GLRenderer2D::TryRenderLocalizedAffineSprites(int ystart, int yend,
    StrictAffineSourceEnhancementDecision sourceEnhancement, bool baseReady, bool historicalBG)
{
    using Algorithm = RendererSettings::GLScaleAlgorithm;
    if (ystart!=0 || yend!=192 || (WholeSceneCurrentFramePartialComposites && !historicalBG) ||
        SpriteBandsInvalid || (SpriteBandCount && FirstSpriteGeneration!=SpriteSourceGeneration) ||
        WholeSceneBatchedBlend ||
        CompositionMode()!=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale ||
        ScaleFactor<=1 || GPU.CaptureEnable || ComposingBlendedCapture ||
        (DispCnt&0x6000u) || (!GPU2D.Num && (DispCnt&8u)) || !OBJEnable || !(LayerEnable&16u) ||
        WholeSceneScaleDebugTint || WholeSceneDebugViewsActive.load(std::memory_order_relaxed) ||
        WholeSceneScaleHybridStrictAffineOBJSubpixel2x || WholeSceneScaleHybridStrictAffineMaskedOBJMLAA)
        return false;
    if (WholeSceneScaleAlgorithm!=Algorithm::Spline36 && WholeSceneScaleAlgorithm!=Algorithm::NNEDI3 &&
        WholeSceneScaleAlgorithm!=Algorithm::CuNNy4x32) return false;

    u32 text = 0;
    for (int i=0;i<4;++i)
    {
        if (!(LayerEnable&(1u<<i))) continue;
        if (LayerConfig.uBGConfig[i].Type>1) return false;
        text|=1u<<i;
    }
    // Accept one complete graphics product with no window/mosaic partition.
    // A configured but empty sprite window is inert only if WINOUT permits
    // every layer and the effect. Mask sprites are rejected below.
    const u32 blend=BlendCnt, mode=(blend>>6)&3u;
    const u32 target1=blend&63u, target2=(blend>>8)&63u;
    const bool tileBlend=mode==1u && target1 && !(target1&~text) &&
        (target2&text) && !(target2&16u);
    if ((mode>=2u && EVY) || (mode==1u && target1 && !tileBlend &&
        ((target1&~text) || (target2&~48u) || !(target2&16u)))) return false;
    const u32 permissions=LayerEnable | (mode ? 32u : 0u);
    const auto& firstRow=ScanlineConfig.uScanline[0];
    bool constantBackdrop=true;
    for (const auto& row:ScanlineConfig.uScanline)
    {
        constantBackdrop &= row.BackColor==firstRow.BackColor;
        if (row.WinMask || (row.WinRegs&permissions)!=permissions || row.HasDirect3D() ||
            !row.EnableOBJ || row.BlendCnt!=blend ||
            row.BlendCoef[0]!=EVA || row.BlendCoef[1]!=EVB || row.BlendCoef[2]!=EVY)
            return false;
        for (int bg=0;bg<4;++bg)
            if (row.BGPrio[bg]!=firstRow.BGPrio[bg] ||
                ((text&(1u<<bg)) && row.BGMosaicEnable[bg])) return false;
    }

    LocalizedOBJFootprint footprint;
    int start=0;
    for (unsigned i=0;i<SpriteBandCount;++i)
    {
        const auto& band=SpriteBands[i];
        if (band.End<=start || band.End>=192 ||
            !footprint.Include(band.Attributes,start,band.End)) return false;
        start=band.End;
    }
    if (!footprint.Include(OAM,start,192) || !(footprint.Ordinary || text)) return false;
    if (footprint.Left>=footprint.Right || footprint.Top>=footprint.Bottom) return false;
    // Zero-strength brightness can leave target bits set. The local patch
    // then skips both ordinary OBJ and text enhancement. Keep the full
    // reconstruction for mixed artwork regardless of the sprite bounds.
    if (mode>=2u && target1 && text && footprint.Ordinary &&
        IsStrictAffineCachedSource(sourceEnhancement)) return false;
    const bool reconstructCoverage=AffineAlpha!=RendererSettings::AffineAlphaReconstruction::NativeMask;
    LocalizedOBJMarker marker;
    int markerSprite=-1;
    // A detached foreground marker needs its own stable sprite island.
    // Keep the completed result if its identity could change between bands.
    if (reconstructCoverage && !target1 && IsStrictAffineCachedSource(sourceEnhancement))
    {
        marker=FindLocalizedOBJMarker(OAM);
        if (SpriteBandCount && marker.Index>=0) return false;
        for (unsigned i=0;i<SpriteBandCount;++i)
            if (FindLocalizedOBJMarker(SpriteBands[i].Attributes).Index>=0) return false;
        for (int i=0; marker.Index>=0 && i<NumSprites; ++i)
            if (SpriteOAMIndex[i]==marker.Index && SpriteConfig.uOAM[i].Rotscale==~0u) markerSprite=i;
    }
    if (tileBlend)
    {
        // A stationary affine icon over a blended tile panel should not
        // change the filter on the panel. Use the uploaded OAM and VRAM
        // version only for a single, grid-aligned band.
        if (SpriteBandCount || !reconstructCoverage || !IsStrictAffineCachedSource(sourceEnhancement) ||
            !BoundAlignedSpriteArtwork(footprint)) return false;
    }
    const auto padding=LocalizedArtworkCoverage::GetPadding(tileBlend,/*aligned=*/true);
    const auto [guard,collar]=padding;
    const int left=std::max(0,footprint.Left-guard), top=std::max(0,footprint.Top-guard);
    const int right=std::min(256,footprint.Right+guard), bottom=std::min(192,footprint.Bottom+guard);
    const GLuint patch=Parent.ReconstructionPrograms.GetLocalizedAffinePatch();
    if (!patch) return false;

    // This is the regular pure-2D Hybrid path, with its final-screen filter.
    // Its native OBJ texture is independent of the enhanced OBJ reraster.
    if (!baseReady)
    {
        RenderNativePrepass(ystart,yend);
        RenderScreenWholeSceneFinalizeOverlayOperatorFullFrame(true,ystart,yend);
    }

    const bool spline=sourceEnhancement==StrictAffineSourceEnhancementDecision::Spline36Inline;
    const int model=RendererSettings::IsGLCuNNyAlgorithm(WholeSceneScaleAlgorithm)
        ? RendererSettings::GetGLCuNNyModelIndex(WholeSceneScaleAlgorithm) : 0;
    // Rebuild only the old sprite bands that intersect the local patch.
    // The native rows and guest OAM stay untouched. Restore the live atlas
    // and config before the ordinary final band or any subsequent draw.
    const auto loadSprites=[&](const u16* attributes) {
        UpdateOAM(attributes);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, VRAMTex_OBJ);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, PalTex_OBJ);
        PrerenderSprites();
    };
    start=0;
    bool restore=false;
    for (unsigned i=0;i<SpriteBandCount;++i)
    {
        const auto& band=SpriteBands[i];
        if (start<bottom && band.End>top)
        {
            loadSprites(band.Attributes);
            restore=true;
            const bool cached=IsStrictAffineCachedSource(sourceEnhancement) &&
                PrepareStrictAffineEnhancedOBJSources(sourceEnhancement,model);
            RenderSpritesToLayer(start,band.End,spline ? 1 : 0,true,cached,StrictAffineOBJLayerFB,
                false,0,false,false,false,0,nullptr,false,nullptr,cached && reconstructCoverage && !target1);
        }
        start=band.End;
    }
    if (restore) loadSprites(OAM);
    const bool enhanced=IsStrictAffineCachedSource(sourceEnhancement) &&
        PrepareStrictAffineEnhancedOBJSources(sourceEnhancement,model,markerSprite);
    if (!enhanced) markerSprite=-1;
    u32 historicalMask=0;
    if (historicalBG)
        for (unsigned i=0;i<DeferredStrictAffineHistoricalSourceEpochCount;++i)
            historicalMask|=DeferredStrictAffineHistoricalSourceEpochs[i].NativeBGMask;
    u32 underlay=0;
    if (enhanced && constantBackdrop && !target1 && WholeSceneScaleHybridStrictAffineTopTextBG)
    {
        u32 priorities=0;
        for (u32 bg=0;bg<4;++bg) priorities|=(firstRow.BGPrio[bg]&3u)<<(2*bg);
        const u32 bg=FindLocalizedTextUnderlay(text,priorities);
        if (bg<4)
        {
            const u32 mask=1u<<bg;
            // A changing underlay cannot use a single live, backdrop-resolved
            // texture. Let the compositor sample the native version per band.
            if (!(historicalMask & mask))
                underlay=PrepareStrictAffineEnhancedBGSources(sourceEnhancement,model,0,true,
                    mask,mask,mask,firstRow.BackColor);
        }
    }
    u32 markerMask[4] {}, lowerMask[4] {~0u,~0u,~0u,~0u};
    if (markerSprite>=0)
    {
        markerMask[markerSprite>>5]=1u<<(markerSprite&31);
        lowerMask[markerSprite>>5]&=~markerMask[markerSprite>>5];
    }
    // Resolve every OBJ in the main compositor, including a normal affine
    // OBJ selected as target 2 below text. A foreground-only insertion
    // cannot recover that operand after the BG has blended with backdrop.
    const bool ordinary=footprint.Ordinary && enhanced && reconstructCoverage &&
        !target1 && markerSprite<0 && PrepareLocalizedOrdinaryOBJ(left,top,right,bottom,model);
    RenderSpritesToLayer(start,yend,spline ? 1 : 0,true,enhanced,ordinary ? OBJLayerFB : StrictAffineOBJLayerFB,
        false,0,false,false,false,0,markerSprite>=0 ? lowerMask : nullptr,false,nullptr,
        enhanced && reconstructCoverage && (!target1 || tileBlend));
    if (ordinary)
    {
        // Keep the output-resolution winner and its priority. Only merge
        // filtered ordinary colour and coverage where the patch consumes it.
        glEnable(GL_SCISSOR_TEST);
        glScissor(left*ScaleFactor,top*ScaleFactor,(right-left)*ScaleFactor,(bottom-top)*ScaleFactor);
        RenderResolvedOBJMerge(OBJLayerTex);
        glDisable(GL_SCISSOR_TEST);
        WholeSceneTrace.StrictAffineResolvedOBJMergeExecuted=true;
    }
    const auto composite=[&](int first,int end,const GLuint* bg,const GLuint* meta) {
        if (ordinary)
        {
            first=std::max(first,top);
            end=std::min(end,bottom);
            if (first>=end) return;
        }
        RenderCompositorPass(StrictAffineCandidateFB,StrictAffineOBJLayerTex,ScreenW,ScreenH,
            first,end,ScaleFactor,0,false,false,false,0,0,false,false,0,0,true,underlay,enhanced,
            false,false,underlay,0,0,false,0,true,0,bg,meta,nullptr,false,ordinary,enhanced);
    };
    // The validated deferred plan already owns the native BG versions.
    // Only the local sprite region needs another composite, never a neural
    // upscale of every historical text layer.
    start=0;
    if (historicalBG)
    {
        for (unsigned i=0;i<DeferredStrictAffineHistoricalSourceEpochCount;++i)
        {
            const auto& epoch=DeferredStrictAffineHistoricalSourceEpochs[i];
            if (markerSprite>=0 || (start<bottom && epoch.YEnd>top))
            {
                GLuint bg[4]{},meta[4]{};
                for (int layer=0;layer<4;++layer)
                {
                    if (!(epoch.NativeBGMask & (1u<<layer))) continue;
                    bg[layer]=DeferredStrictAffineHistoricalBGLayerTex[i][layer];
                    meta[layer]=DeferredStrictAffineHistoricalBGLayerMetaTex[i][layer];
                }
                composite(start,epoch.YEnd,bg,meta);
            }
            start=epoch.YEnd;
        }
    }
    composite(start,yend,nullptr,nullptr);

    // Restore the foreground marker over the completed strict underlay, not
    // over the already-composited screen. Its fixed island also covers it
    // when the moving affine patch is elsewhere.
    int mx=0,my=0,mr=0,mb=0;
    if (markerSprite>=0)
    {
        mx=std::max(0,marker.X-guard); my=std::max(0,marker.Y-guard);
        mr=std::min(256,marker.X+marker.Width+guard); mb=std::min(192,marker.Y+marker.Height+guard);
        RenderSpritesToLayer(my,mb,0,true,true,AffinePresentationOBJLayerFB,
            false,ScaleFactor,false,false,true,ChooseAffineOBJOutputGridCoverageMode(false),
            markerMask,false,nullptr,true);
        RenderOrdinaryOBJBandPresentation(StrictAffineCandidateTex,AffinePresentationUnderlayFB,
            my,mb,0,AffinePresentationOBJLayerTex,true,false,false,-1);
    }
    glBindFramebuffer(GL_FRAMEBUFFER,OutputFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0,0,ScreenW,ScreenH);
    glEnable(GL_SCISSOR_TEST);
    const int x0=markerSprite>=0 ? std::min(mx,left) : left;
    const int y0=markerSprite>=0 ? std::min(my,top) : top;
    glScissor(x0*ScaleFactor,y0*ScaleFactor,(std::max(right,mr)-x0)*ScaleFactor,(std::max(bottom,mb)-y0)*ScaleFactor);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ZERO,GL_ONE);
    glUseProgram(patch);
    glUniform1i(Parent.Uniforms.Get(patch,"uStrictImage"),0);
    glUniform1i(Parent.Uniforms.Get(patch,"uMarkerImage"),1);
    glUniform1i(Parent.Uniforms.Get(patch,"uCoverage"),2);
    glUniform1i(Parent.Uniforms.Get(patch,"uCoverageScale"),footprint.Coverage.NeedsMap() ? ScaleFactor : 0);
    if (footprint.Coverage.NeedsMap())
    {
        glActiveTexture(GL_TEXTURE2);
        Parent.ReconstructionPrograms.BindSpriteCoverage(footprint.Coverage,padding);
    }
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D,AffinePresentationUnderlayTex);
    glUniform4i(Parent.Uniforms.Get(patch,"uRect"),left*ScaleFactor,top*ScaleFactor,right*ScaleFactor,bottom*ScaleFactor);
    glUniform4i(Parent.Uniforms.Get(patch,"uMarkerRect"),mx*ScaleFactor,my*ScaleFactor,mr*ScaleFactor,mb*ScaleFactor);
    glUniform2i(Parent.Uniforms.Get(patch,"uExtent"),ScreenW,ScreenH);
    glUniform1i(Parent.Uniforms.Get(patch,"uCollar"),collar*ScaleFactor);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D,StrictAffineCandidateTex);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES,0,6);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    WholeSceneTrace.StrictAffineCandidateValid=true;
    return true;
}

void GLRenderer2D::RenderScreenWholeSceneStrictAffineHighRes(int ystart, int yend)
{
    BeginWholeScenePresentation();
    WholeSceneTrace.StrictAffineOBJOperandPlanRequested =
        StrictAffineOrderedAssessment.PlannedOrderedRequested;
    WholeSceneTrace.StrictAffineOBJOperandPlanRejectionMask =
        StrictAffineOrderedAssessment.OperandPlan.RejectionMask;
    WholeSceneTrace.StrictAffineOBJOperandPlanOperandCount =
        static_cast<u32>(
            StrictAffineOrderedAssessment.OperandPlan.BackToFront.size());
    RecordWholeScenePresentation(WholeSceneRenderPath::StrictAffineHighRes,
                                ystart,
                                yend,
                                true,
                                false,
                                false,
                                Parent.Display3DTexture());

    const StrictAffineSourceEnhancementDecision sourceEnhancement =
        CurrentStrictAffineSourceEnhancementDecision();
    const StrictAffineSourceEnhancementDecision ordinaryScaling =
        CurrentStrictAffineOrdinaryScalingDecision();
    WholeSceneTrace.StrictAffineSourceEnhancement = sourceEnhancement;
    if (TryRenderLocalizedAffineSprites(ystart,yend,sourceEnhancement)) return;
    RecordStrictAffineConstantBackdropUnderlayProofs(ystart, yend);
    const bool applySpline36SourceEnhancement =
        sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::Spline36Inline;
    const bool applyArtCNNSourceEnhancement =
        sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources;
    const bool applyCuNNySourceEnhancement =
        sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources;
    const bool applyNNEDI3SourceEnhancement =
        sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources;
    const bool applyXBRZSourceEnhancement =
        sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources;
    const bool applyCachedSourceEnhancement =
        IsStrictAffineCachedSource(sourceEnhancement);
    const bool applySpline36OrdinaryScaling =
        ordinaryScaling ==
        StrictAffineSourceEnhancementDecision::Spline36Inline;
    const bool applyArtCNNOrdinaryScaling =
        ordinaryScaling ==
        StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources;
    const bool applyCuNNyOrdinaryScaling =
        ordinaryScaling ==
        StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources;
    const bool applyNNEDI3OrdinaryScaling =
        ordinaryScaling ==
        StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources;
    const bool applyXBRZOrdinaryScaling =
        ordinaryScaling ==
        StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources;
    const bool applyOrdinaryScaling =
        applySpline36OrdinaryScaling || applyArtCNNOrdinaryScaling ||
        applyCuNNyOrdinaryScaling || applyNNEDI3OrdinaryScaling ||
        applyXBRZOrdinaryScaling;
    const bool applyAffineOBJSubpixel2x =
        (WholeSceneScaleHybridStrictAffineOBJSubpixel2x &&
         (applySpline36SourceEnhancement || applyCachedSourceEnhancement));
    const bool linearSupersampleCachedSource =
        applyCachedSourceEnhancement && UseLinearCachedArtworkRGB(
            CachedArtworkPlacement::SpriteSupersample2x, applyXBRZSourceEnhancement);
    const u32 blendEffect = (BlendCnt >> 6) & 0x3u;
    const StrictAffineHighResEligibilityInputs strictEligibilityInputs =
        BuildStrictAffineHighResEligibilityInputs(
            ystart, yend, WholeScenePlan.RequiredChannels);
    const bool resolvedBitmapOBJMaterial =
        HasStrictAffineResolvedBitmapOBJMaterial(strictEligibilityInputs);
    const bool resolvedTextBGAlphaBlend =
        HasStrictAffineResolvedTextBGAlphaBlend(strictEligibilityInputs);
    const bool inertAlphaBlend =
        HasStrictAffineInertAlphaBlend(strictEligibilityInputs);
    u32 ordinaryTextBGMask = 0;
    u32 affineBGMask = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        const int type = LayerConfig.uBGConfig[layer].Type;
        if (type == 0 || type == 1)
            ordinaryTextBGMask |= 1u << layer;
        else if (IsAffineBGSource(type))
            affineBGMask |= 1u << layer;
    }
    // Reconstruct every enabled ordinary text BG in the already-admitted
    // strict range. Native ownership, priority, effects, windows, and the
    // final owner mask still decide whether any reconstructed pixel can
    // contribute; broadening this source mask grants no scene authority.
    // This deliberately includes a text underlay exposed by a transformed
    // affine BG, such as Pokemon Diamond's trainer-card transition.
    const u32 companionTextBGMask =
        ChooseStrictAffineCompanionTextBGMask(
            LayerEnable,
            ordinaryTextBGMask,
            WholeSceneScaleHybridStrictAffineTopTextBG,
            blendEffect,
            resolvedBitmapOBJMaterial,
            resolvedTextBGAlphaBlend,
            inertAlphaBlend);
    const bool applyBilinearAffineBGPresentation =
        (applySpline36SourceEnhancement ||
         applyArtCNNSourceEnhancement ||
         applyCuNNySourceEnhancement ||
         applyNNEDI3SourceEnhancement ||
         applyXBRZSourceEnhancement);
    const u32 target1Mask = BlendCnt & 0x3Fu;
    const u32 target2Mask = (BlendCnt >> 8) & 0x3Fu;
    const u32 affineConstantBackdropPrecomposeRequestBGMask =
        ChooseStrictAffineConstantBackdropCompositeMask(
            WholeSceneTrace.StrictAffineConstantBackdropProofBGMask,
            applyBilinearAffineBGPresentation,
            AffineAlpha != RendererSettings::AffineAlphaReconstruction::NativeMask,
            blendEffect,
            target1Mask,
            target2Mask,
            EVY,
            resolvedTextBGAlphaBlend,
            LayerEnable);
    bool enhancedOBJReady = false;
    u32 enhancedBGMask = 0;
    u32 ordinaryEnhancedBGMask = 0;

    const int sourceModelIndex = applyArtCNNSourceEnhancement
        ? WholeSceneArtCNNModelIndex()
        : (applyCuNNySourceEnhancement
            ? RendererSettings::GetGLCuNNyModelIndex(WholeSceneScaleAlgorithm)
            : -1);
    const int ordinarySourceModelIndex = applyArtCNNOrdinaryScaling
        ? WholeSceneArtCNNModelIndex()
        : (applyCuNNyOrdinaryScaling
            ? RendererSettings::GetGLCuNNyModelIndex(WholeSceneScaleAlgorithm)
            : -1);
    if (applySpline36SourceEnhancement &&
        WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
    {
        // Production Spline36 remains inline. While auxiliary debug products
        // are requested, sample the same bounded source-reconstruction kernel
        // on a regular logical-source grid for inspection before placement.
        const int debugSourceScale = CachedArtworkSourceScale(ScaleFactor);
        PrepareStrictAffineEnhancedBGSources(sourceEnhancement,
                                             -1,
                                             debugSourceScale,
                                             false,
                                             affineConstantBackdropPrecomposeRequestBGMask,
                                             0,
                                             affineBGMask);
    }
    if (applyCachedSourceEnhancement)
    {
        enhancedBGMask = PrepareStrictAffineEnhancedBGSources(
            sourceEnhancement,
            sourceModelIndex,
            0,
            true,
            affineConstantBackdropPrecomposeRequestBGMask,
            0,
            affineBGMask);
    }

    if (applyOrdinaryScaling && companionTextBGMask != 0)
    {
        ordinaryEnhancedBGMask = PrepareStrictAffineEnhancedBGSources(
            ordinaryScaling,
            ordinarySourceModelIndex,
            applySpline36OrdinaryScaling
                ? CachedArtworkSourceScale(ScaleFactor)
                : 0,
            true,
            0,
            companionTextBGMask,
            companionTextBGMask);
    }

    const u32 compositorEnhancedBGMask =
        enhancedBGMask | ordinaryEnhancedBGMask;
    const u32 enhancedTextBGMask =
        compositorEnhancedBGMask & companionTextBGMask;
    // Reconstructed RGB is a safe input to the already-proven DS EVA/EVB
    // equation. Reconstructed coverage would instead introduce a fractional
    // third operand, so alpha-blended text BGs retain native ownership.
    const u32 reconstructedCoverageEligibleTextBGMask =
        blendEffect == 1 ? 0u : enhancedTextBGMask;
    const u32 bilinearResolvedTextBGCoverageMask =
        ChooseStrictAffineResolvedTextBGBilinearCoverageMask(
            enhancedTextBGMask,
            target1Mask,
            applyOrdinaryScaling,
            resolvedTextBGAlphaBlend);
    // Admit the independently reconstructed coverage in every eligible BG
    // slot, then order fractional candidates before winner-local effects.
    const u32 establishedTextBGCoverageMask =
        (applyXBRZOrdinaryScaling
            ? (reconstructedCoverageEligibleTextBGMask & 0x3u) : 0u) |
        bilinearResolvedTextBGCoverageMask;
    const u32 reconstructedTextBGCandidateMask =
        reconstructedCoverageEligibleTextBGMask;
    const u32 reconstructedTextBGCoverageMask =
        establishedTextBGCoverageMask | reconstructedTextBGCandidateMask;
    const u32 directionalTextBGMask =
        enhancedTextBGMask & ~reconstructedTextBGCoverageMask;
    const bool applyDirectionalTextBGAA =
        WholeSceneScaleHybridStrictAffineMaskedOBJMLAA &&
        directionalTextBGMask != 0;

    const u32 affinePresentationEligibleBGMask =
        applySpline36SourceEnhancement ? 0xFu : enhancedBGMask;
    const u32 affineConstantBackdropCompositeBGMask =
        affineConstantBackdropPrecomposeRequestBGMask &
        affinePresentationEligibleBGMask;
    WholeSceneTrace.StrictAffineConstantBackdropCompositeBGMask =
        affineConstantBackdropCompositeBGMask;

    const bool fractionalWindow = strictEligibilityInputs.OrderedAffineStack &&
        (LayerEnable & 16u) && OBJEnable && NumSprites > 0 &&
        std::all_of(SpriteConfig.uOAM, SpriteConfig.uOAM + NumSprites,
            [](const auto& obj) { return (obj.OBJMode == 2 || obj.OBJMode == 0) && obj.Type < 2 && !obj.Mosaic; }) &&
        AffineAlpha != RendererSettings::AffineAlphaReconstruction::NativeMask &&
        std::all_of(ScanlineConfig.uScanline + ystart, ScanlineConfig.uScanline + yend,
            [&](const auto& row) {
                return CanFilterOBJWindow(DispCnt, LayerEnable & 15u, row.WinRegs, row.BlendCnt);
            });
    if (!fractionalWindow && applyCachedSourceEnhancement &&
        (LayerEnable & (1u << 4)) && OBJEnable && NumSprites > 0)
    {
        enhancedOBJReady = PrepareStrictAffineEnhancedOBJSources(
            sourceEnhancement,
            sourceModelIndex);
    }

    const bool objVisible =
        (LayerEnable & (1u << 4)) && OBJEnable && NumSprites > 0;

    bool affineOBJPresentationCandidateReady = false;
    if (!fractionalWindow && (enhancedOBJReady ||
        (applyAffineOBJSubpixel2x &&
         (applySpline36SourceEnhancement || enhancedOBJReady))))
    {
        // Build one complete transformed affine-OBJ presentation surface.
        // It is inserted later over a resolved no-affine underlay rather than
        // being split into native body and reconstructed fringe.
        RenderSpritesToLayer(ystart,
                             yend,
                             applySpline36SourceEnhancement ? 1 : 0,
                             true,
                             enhancedOBJReady,
                             AffinePresentationOBJLayerFB,
                             true,
                             ScaleFactor,
                             false,
                             false,
                             true,
                             ChooseAffineOBJOutputGridCoverageMode(
                                 applyXBRZSourceEnhancement));
        affineOBJPresentationCandidateReady = true;
    }
    bool hasOrdinaryOBJ = false;
    bool hasUnsupportedOrdinaryOBJ = false;
    bool hasUnmergeableOrdinaryOBJ = false;
    bool hasOrdinaryEquivalentAffineOBJ = false;
    bool hasTransformedAffineOBJ = false;
    bool hasSemiTransparentAffineOBJ = false;
    bool bitmapNeedsUnderlay = false;
    u32 lowestAffinePriority = 0;
    if (objVisible)
    {
        for (int sprite = 0; sprite < NumSprites; sprite++)
        {
            const auto& source = SpriteConfig.uOAM[sprite];
            if (source.OBJMode == 1 &&
                source.Rotscale != static_cast<u32>(-1))
            {
                hasSemiTransparentAffineOBJ = true;
            }
            if (source.OBJMode != 2 &&
                source.Rotscale == static_cast<u32>(-1))
            {
                hasOrdinaryOBJ = true;
                hasUnsupportedOrdinaryOBJ |= source.OBJMode != 0;
                hasUnmergeableOrdinaryOBJ |=
                    source.Type >= 2 || source.Mosaic;
            }
            if (source.Rotscale != static_cast<u32>(-1) && source.OBJMode != 2)
            {
                lowestAffinePriority = std::max(lowestAffinePriority, source.BGPrio);
                bitmapNeedsUnderlay |= source.OBJMode == 3 && source.PalOffset < 16 &&
                    (target2Mask & (LayerEnable | 32u));
            }
            hasOrdinaryEquivalentAffineOBJ |=
                IsOrdinaryEquivalentAffineSprite(sprite);
            hasTransformedAffineOBJ |=
                source.OBJMode != 2 &&
                source.Rotscale != static_cast<u32>(-1) &&
                !IsOrdinaryEquivalentAffineSprite(sprite);
        }
    }
    // A currently transformed sprite is intrinsically an affine semantic
    // operand.  The continuity mask extends that role across a brief exact-
    // identity crossing; it must not be the sole way the role is admitted.
    const bool hasSemanticAffineOBJ =
        hasTransformedAffineOBJ ||
        SemanticAffineOBJRoles.Mask[0] != 0 ||
        SemanticAffineOBJRoles.Mask[1] != 0;
    if (WholeSceneDebugViewsActive.load(std::memory_order_relaxed) &&
        objVisible && (DispCnt & 0xE000u) == 0)
    {
        WholeScene2DAffineOBJDebugEvidence bandEvidence;
        CaptureAffineOBJDebugEvidence(bandEvidence);
        RenderOrdinaryOBJBandProducts(
            bandEvidence.OrdinaryBands,
            ystart,
            yend,
            ordinaryScaling,
            ordinarySourceModelIndex);
    }

    // A mixed Direct3D/text/affine-OBJ scene has no affine BG to enhance, but
    // its text BG winners must retain the selected whole-scene reconstruction
    // while affine OBJ stays in the output-resolution compositor. The bounded
    // policy admits this mask only for the effect-free full-frame topology.
    bool hasDirect3D = false;
    bool hasAffineBG = false;
    u32 nativeStackBGMask = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((LayerEnable & (1u << layer)) == 0)
            continue;

        const u32 type = LayerConfig.uBGConfig[layer].Type;
        hasDirect3D |= type == 6;
        hasAffineBG |= IsAffineBGSource(type);
        if (type <= 1)
            nativeStackBGMask |= 1u << layer;
    }
    if (!hasDirect3D || hasAffineBG)
        nativeStackBGMask = 0;

    const bool activeOBJWindow = HasActiveOBJWindowParticipant();
    const bool resolvedOBJSurfaceRequested = ShouldResolveOrdinaryOBJSurface(
        objVisible, hasOrdinaryOBJ, applyOrdinaryScaling,
        activeOBJWindow && !fractionalWindow, ystart, yend);
    WholeSceneTrace.StrictAffineResolvedOBJRequested =
        resolvedOBJSurfaceRequested;
    const bool resolvedOBJSurfaceReady =
        resolvedOBJSurfaceRequested &&
        RenderResolvedOrdinaryOBJProduct(ystart,
                                         yend,
                                         ordinaryScaling,
                                         ordinarySourceModelIndex,
                                         fractionalWindow);
    WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReady =
        resolvedOBJSurfaceReady;

    const u64 rowEpochIdentity = StrictAffinePlanRowEpochIdentity(ystart, yend);
    auto buildSemanticCompositorRecipe =
        [&](bool includeOBJ, bool resolvedOBJ)
    {
        WholeSceneSemanticCompositorRecipeInputs inputs;
        inputs.YStart = ystart;
        inputs.YEnd = yend;
        inputs.OutputScale = ScaleFactor;
        inputs.RowEpochIdentity = rowEpochIdentity;
        inputs.EnabledBGMask = LayerEnable & 0xFu;
        inputs.EnhancedBGMask = compositorEnhancedBGMask;
        inputs.ReconstructedBGCoverageMask =
            reconstructedTextBGCoverageMask;
        for (int layer = 0; layer < 4; layer++)
        {
            const u32 layerBit = 1u << layer;
            if ((inputs.EnabledBGMask & layerBit) == 0)
                continue;
            if (LayerConfig.uBGConfig[layer].Type == 6)
                inputs.Direct3DBGMask |= layerBit;
            else
                inputs.BGProductsAvailableMask |= layerBit;
            inputs.BGSourceGeneration[layer] =
                BGLayerSourceGeneration[layer];
        }
        inputs.Direct3DProductAvailable =
            inputs.Direct3DBGMask == 0 || Parent.OutputTex3D != 0;
        inputs.OBJEnabled = includeOBJ && objVisible;
        inputs.OBJProductAvailable = inputs.OBJEnabled;
        inputs.ResolvedOBJProduct = inputs.OBJEnabled && resolvedOBJ;
        inputs.OBJSourceGeneration = SpriteSourceGeneration;
        inputs.EffectState = WholeScenePlan.CompositorEffectState;
        return BuildWholeSceneSemanticCompositorRecipe(inputs);
    };
    const WholeSceneCompositorRecipe orderedSemanticBaseRecipe =
        buildSemanticCompositorRecipe(false, false);

    bool ordinaryOBJOverAffineBGReady = false;
    bool ordinaryOBJPreservedBehindReady = false;
    bool ordinaryOBJOperandPlanReady = false;
    WholeSceneOBJOperandPlan ordinaryOBJOperandPlan;
    WholeSceneCompositorRecipe ordinaryOBJCompositorRecipe;
    u32 ordinaryOBJPreservedBehindMask[4] {};
    const bool ordinaryOBJOverAffineBGRequested =
        !resolvedOBJSurfaceReady &&
        StrictAffineOrderedAssessment.OrdinaryBandEligible;
    const bool ordinaryOBJNoAffineOperandPlanRequested =
        !resolvedOBJSurfaceReady &&
        StrictAffineOrderedAssessment.NoAffineExtensionEligible;
    // Both flattened and ordered overlay passes draw sprites on top
    // of their base. A nearer polygon needs the priority compositor.
    bool behind3D = false;
    if (hasDirect3D && lowestAffinePriority)
        for (int y = ystart; y < yend; ++y)
            behind3D |= ScanlineConfig.uScanline[y].BGPrio[0] < lowestAffinePriority;
    const bool ordinaryOBJOperandPlanRequested =
        !behind3D && StrictAffineOrderedAssessment.Assessed &&
        (hasSemanticAffineOBJ || ordinaryOBJNoAffineOperandPlanRequested) &&
        StrictAffineOrderedAssessment.OrderedRecipe.Ready;
    // A resolved ordinary-OBJ product is not a substitute for the ordered
    // plan in mixed Direct3D/text scenes. The plan may prove that an OBJ-free
    // endpoint-overlay base can reconstruct the text-BG boundary against 3D,
    // then reinsert the excluded OBJ suffix. Keep that proof available even
    // when the generic resolved-OBJ surface was prepared successfully.
    WholeSceneTrace.StrictAffineOBJOperandPlanRequested |=
        ordinaryOBJOperandPlanRequested;
    WholeSceneTrace.StrictAffineOBJOperandPlanNoAffineExtension =
        ordinaryOBJNoAffineOperandPlanRequested;
    if (ordinaryOBJOverAffineBGRequested ||
        ordinaryOBJOperandPlanRequested)
    {
        const auto& classification =
            StrictAffineOrderedAssessment.Classification;
        const bool atomicRecipe =
            StrictAffineOrderedAssessment.AtomicRecipe;
        const bool preservedBehindRecipe =
            StrictAffineOrderedAssessment.PreservedBehindRecipe;
        ordinaryOBJOperandPlan = StrictAffineOrderedAssessment.OperandPlan;
        WholeSceneTrace.StrictAffineOBJOperandPlanSpecialIsolationReady =
            ordinaryOBJNoAffineOperandPlanRequested &&
            (ordinaryOBJOperandPlan.RejectionMask &
             OBJOperandPlanRejectUnisolatedSpecial) == 0;
        WholeSceneTrace.StrictAffineOBJOperandPlanRejectionMask =
            ordinaryOBJOperandPlan.RejectionMask;
        WholeSceneTrace.StrictAffineOBJOperandPlanOperandCount =
            static_cast<u32>(ordinaryOBJOperandPlan.BackToFront.size());
        WholeSceneTrace.StrictAffineOBJOperandPlanHash =
            ordinaryOBJOperandPlan.PlanHash;
        for (const auto& operand : ordinaryOBJOperandPlan.BackToFront)
        {
            if (operand.PresentationIndex >= 0)
            {
                WholeSceneTrace.StrictAffineOBJOperandPlanPresentationProductCount =
                    std::max<u32>(
                        WholeSceneTrace.StrictAffineOBJOperandPlanPresentationProductCount,
                        static_cast<u32>(operand.PresentationIndex + 1));
            }
        }
        WholeSceneCompositorRecipeInputs recipeInputs;
        recipeInputs.YStart = ystart;
        recipeInputs.YEnd = yend;
        recipeInputs.OutputScale = ScaleFactor;
        recipeInputs.RowEpochIdentity =
            orderedSemanticBaseRecipe.RowEpochIdentity;
        recipeInputs.Capabilities.CompletedBase = true;
        recipeInputs.Capabilities.OrdinaryOBJBand = true;
        recipeInputs.Capabilities.AffineOBJGroup = true;
        recipeInputs.AffineOBJSubpixel2x = applyAffineOBJSubpixel2x;
        // The current special-OBJ operator is exact only when every possible
        // layer-below source is admitted as target 2. Keep that compatibility
        // rule in the recipe resolver rather than in the GL execution loop.
        recipeInputs.Capabilities.SemiTransparentOBJ =
            (target2Mask & 0x3Fu) == 0x3Fu;
        recipeInputs.CompletedBaseIdentity =
            ordinaryOBJOperandPlan.PlanHash ^
            (static_cast<u64>(LayerEnable) << 32) ^ DispCnt;
        recipeInputs.CompletedBaseRecipeHash =
            orderedSemanticBaseRecipe.RecipeHash;
        for (int layer = 0; layer < 4; layer++)
        {
            recipeInputs.CompletedBaseIdentity *= 1099511628211ull;
            recipeInputs.CompletedBaseIdentity ^=
                BGLayerSourceGeneration[layer];
        }
        recipeInputs.SourceGeneration = SpriteSourceGeneration;
        recipeInputs.EffectState = WholeScenePlan.CompositorEffectState;
        ordinaryOBJCompositorRecipe = BuildWholeSceneOBJCompositorRecipe(
            ordinaryOBJOperandPlan, recipeInputs);
        const bool operandPlanRecipe =
            ordinaryOBJOperandPlanRequested &&
            ordinaryOBJCompositorRecipe.Ready;
        const bool boundedRecipe = atomicRecipe || preservedBehindRecipe ||
                                   operandPlanRecipe;
        if (boundedRecipe)
        {
            const WholeSceneOBJOperandPlan* productPlan =
                operandPlanRecipe ? &ordinaryOBJOperandPlan : nullptr;
            bool needsScaledBandProducts = productPlan == nullptr;
            if (productPlan)
            {
                for (const auto& operand : productPlan->BackToFront)
                {
                    if (operand.PresentationIndex >= 0)
                    {
                        needsScaledBandProducts = true;
                        break;
                    }
                }
            }
            const bool productMatches =
                !needsScaledBandProducts ||
                (OrdinaryOBJBandProductsValid &&
                OrdinaryOBJBandScaledProductsValid &&
                OrdinaryOBJBandProducts.Summary.ClassificationHash ==
                    classification.Summary.ClassificationHash &&
                OrdinaryOBJOperandPlanHash ==
                    (productPlan ? productPlan->PlanHash : 0));
            const bool productReady = productMatches ||
                RenderOrdinaryOBJBandProducts(classification,
                                              ystart,
                                              yend,
                                              ordinaryScaling,
                                              ordinarySourceModelIndex,
                                              productPlan);
            const bool scaledProductsReady =
                productReady &&
                (!needsScaledBandProducts ||
                 (OrdinaryOBJBandScaledProductsValid &&
                  OrdinaryOBJBandScaledWidth == static_cast<u32>(ScreenW) &&
                  OrdinaryOBJBandScaledHeight == static_cast<u32>(ScreenH)));
            ordinaryOBJOverAffineBGReady =
                scaledProductsReady &&
                (atomicRecipe || preservedBehindRecipe);
            ordinaryOBJPreservedBehindReady =
                ordinaryOBJOverAffineBGReady && preservedBehindRecipe;
            ordinaryOBJOperandPlanReady =
                scaledProductsReady && operandPlanRecipe;
            if (ordinaryOBJPreservedBehindReady)
            {
                for (const auto& member : classification.Members)
                {
                    if (member.RejectionMask != OBJBandRejectNonNormalMode ||
                        (member.OBJMode != 1 && member.OBJMode != 3) ||
                        member.RenderedIndex < 0 || member.RenderedIndex >= 128)
                    {
                        continue;
                    }
                    ordinaryOBJPreservedBehindMask[member.RenderedIndex >> 5] |=
                        1u << (member.RenderedIndex & 31);
                }
            }
        }
    }

    WholeSceneOrderedPresentationExecutionOutcome
        orderedPresentationExecutionOutcome =
            ResolveWholeSceneOrderedPresentationExecution(
                WholeScenePlan,
                WholeSceneRecipePreparation.OrderedPresentation,
                orderedSemanticBaseRecipe,
                ordinaryOBJCompositorRecipe,
                ordinaryOBJOperandPlanReady);
    ordinaryOBJOperandPlanReady =
        orderedPresentationExecutionOutcome.Disposition ==
            WholeSceneCompositorExecutionDisposition::PlannedRecipe ||
        orderedPresentationExecutionOutcome.Disposition ==
            WholeSceneCompositorExecutionDisposition::PreparedRecipeFallback;
    ordinaryOBJCompositorRecipe =
        orderedPresentationExecutionOutcome.EffectiveRecipe;

    const bool affineOBJAtomicPresentationRequested =
        affineOBJPresentationCandidateReady && !behind3D && !bitmapNeedsUnderlay &&
        !hasSemiTransparentAffineOBJ &&
        blendEffect == 0 &&
        (DispCnt & 0xE000u) == 0;
    const bool directionalOBJAARequested =
        WholeSceneScaleHybridStrictAffineMaskedOBJMLAA;
    const bool affinePresentationOwnsContour =
        affineOBJPresentationCandidateReady ||
        (applyXBRZSourceEnhancement && enhancedOBJReady);
    // A mode-1 affine winner may need an ordinary OBJ as target 2. The atomic
    // presentation insertion is deliberately disabled for that case until
    // its subpixel blend equation is represented by an ordered operand plan.
    const bool ordinaryOBJStackBlendSafe =
        !hasSemiTransparentAffineOBJ;
    // Extend the existing NNEDI3 RGBA experiment to a single transparent
    // post-OAM ordinary-OBJ surface. Keep special-alpha OBJ and active DS
    // color effects on the established semantic stack until their edge
    // equations can be represented without guessing outside native coverage.
    const bool transformedOBJMLAARequested =
        directionalOBJAARequested && hasTransformedAffineOBJ &&
        !affinePresentationOwnsContour && !hasSemiTransparentAffineOBJ;
    // A mode-1 affine winner must see the real lower OBJ/BG participant when
    // exact EVA/EVB is evaluated. Keep all OBJ classes in the output-resolution
    // compositor for that frame; splitting ordinary OBJ into the later native-
    // stack merge could replace an overlapping target-2 OBJ with the BG.
    // A ready generic operand plan already causes the strict compositor to
    // publish an OBJ-free, output-resolution BG/3D base below. Keep that base
    // for mixed Direct3D/text scenes instead of replacing it with Native
    // Stack: Native Stack has ordinary OBJ burned in and its nearest owner
    // metadata clips reconstructed text-BG contours.
    bool operandPlanCleanBG3DBaseReady =
        ordinaryOBJOperandPlanReady && nativeStackBGMask != 0 &&
        ordinaryOBJStackBlendSafe;
    WholeSceneTrace.StrictAffineOperandExcludedOverlayRequested =
        ordinaryOBJOperandPlanRequested && hasDirect3D && !hasAffineBG;
    WholeSceneOperandExcludedOverlayInputs overlayRecipeInputs;
    overlayRecipeInputs.Requested =
        WholeSceneTrace.StrictAffineOperandExcludedOverlayRequested;
    overlayRecipeInputs.OrderedProductsAvailable =
        ordinaryOBJOperandPlanReady;
    overlayRecipeInputs.Direct3D = hasDirect3D;
    overlayRecipeInputs.AffineBG = hasAffineBG;
    overlayRecipeInputs.WindowActive = (DispCnt & 0xE000u) != 0;
    overlayRecipeInputs.EffectActive =
        blendEffect != 0 || hasSemiTransparentAffineOBJ;
    overlayRecipeInputs.YStart = ystart;
    overlayRecipeInputs.YEnd = yend;
    overlayRecipeInputs.OutputScale = ScaleFactor;
    WholeSceneOperandExcludedOverlayRecipe operandExcludedOverlayRecipe =
        BuildWholeSceneOperandExcludedOverlayRecipe(
            ordinaryOBJCompositorRecipe, overlayRecipeInputs);
    WholeSceneTrace.StrictAffineOperandExcludedOverlayRejectionMask =
        operandExcludedOverlayRecipe.RejectionMask;
    WholeSceneOperandExcludedOverlayExecutionOutcome
        operandExcludedOverlayExecutionOutcome =
            ResolveWholeSceneOperandExcludedOverlayExecution(
                WholeScenePlan,
                WholeSceneRecipePreparation.OperandExcludedOverlay,
                operandExcludedOverlayRecipe);
    operandExcludedOverlayRecipe =
        operandExcludedOverlayExecutionOutcome.EffectiveRecipe;
    bool operandExcludedOverlayEligible =
        operandExcludedOverlayExecutionOutcome.Disposition ==
            WholeSceneCompositorExecutionDisposition::PlannedRecipe ||
        operandExcludedOverlayExecutionOutcome.Disposition ==
            WholeSceneCompositorExecutionDisposition::PreparedRecipeFallback;
    const std::size_t operandExcludedOverlayStart =
        operandExcludedOverlayRecipe.FirstExcludedOperand;
    bool operandExcludedOverlayBaseReady = false;
    const bool ordinaryOBJNativeStackRequested =
        !resolvedOBJSurfaceReady &&
        !ordinaryOBJOverAffineBGReady && !ordinaryOBJOperandPlanReady &&
         ordinaryOBJStackBlendSafe &&
         (hasOrdinaryOBJ || hasOrdinaryEquivalentAffineOBJ ||
          nativeStackBGMask != 0 ||
          affineOBJAtomicPresentationRequested);
    bool semanticMaskStackReady = false;
    if (ordinaryOBJNativeStackRequested)
    {
        semanticMaskStackReady = PrepareStrictAffineOrdinaryOBJNativeStack(
            ordinaryScaling,
            ordinarySourceModelIndex,
            ystart,
            yend);
    }
    else if (applyDirectionalTextBGAA || transformedOBJMLAARequested ||
             (resolvedOBJSurfaceReady && directionalOBJAARequested &&
              hasOrdinaryOBJ && ordinaryOBJStackBlendSafe))
    {
        // Directional text-BG and ordinary-OBJ AA need only the nearest
        // semantic owner map.  A unified resolved OBJ surface still needs
        // this product: reconstructed ordinary alpha is authoritative inside
        // the native winner, but it cannot assign OAM priority to predictor
        // fringe outside binary native coverage.  Masked MLAA owns only that
        // final semantic silhouette instead of inferring a fringe owner.
        // Build the existing metadata product without running a second
        // neural whole-stack reconstruction merely to obtain the mask.
        RenderNativePrepass(ystart, yend);
        RenderNativeUpscale(0, 192);
        semanticMaskStackReady = true;
    }
    const bool ordinaryOBJNativeStackReady =
        ordinaryOBJNativeStackRequested && semanticMaskStackReady;
    WholeSceneTrace.StrictAffineOBJOperandPlanCleanBG3DBase =
        operandPlanCleanBG3DBaseReady;
    const bool affineOBJAtomicPresentationReady =
        affineOBJAtomicPresentationRequested &&
        ordinaryOBJNativeStackReady;
    const bool affineOBJInsertionReady = affineOBJAtomicPresentationReady;
    bool affineOBJSubpixelPresentationReady = false;
    bool affineOBJSubpixelPresentationPremultiplied = false;
    if (affineOBJPresentationCandidateReady &&
        applyAffineOBJSubpixel2x &&
        EnsureStrictAffineSupersampleTargets(ScreenW * 2, ScreenH * 2))
    {
        const bool useScalerAlpha =
            applyXBRZSourceEnhancement ||
        applyNNEDI3SourceEnhancement;
        RenderSpritesToLayer(
            ystart,
            yend,
            applySpline36SourceEnhancement ? 1 : 0,
            true,
            enhancedOBJReady,
            StrictAffineSupersamplePresentationOBJLayerFB,
            true,
            ScaleFactor * 2,
            linearSupersampleCachedSource,
            false,
            true,
            ChooseAffineOBJSubpixelCoverageMode(useScalerAlpha));
        // The normal-only premultiplied union drops both forced and bitmap
        // alpha. Keep the material and coverage of the ordered samples.
        if (!ordinaryOBJOperandPlanReady && !hasSemiTransparentAffineOBJ &&
            !strictEligibilityInputs.HasBitmapAffineOBJ)
        {
            u32 assemblyMask[4] = {~0u, ~0u, ~0u, ~0u};
            int assembledSlots[128];
            const bool assembled = WholeSceneScaleHybridStrictAffineOpaqueAssemblies &&
            enhancedOBJReady &&
                PrepareOpaqueOBJAssemblies(assemblyMask, assembledSlots, ystart, yend);
            // Retain the depth-selected semantic metadata, then replace only
            // the presentation color with the normal-affine premultiplied
            // union. Ordered plans build the same union per admitted
            // priority partition below, so avoid a redundant full pass.
            RenderSpritesToLayer(
                ystart,
                yend,
                applySpline36SourceEnhancement ? 1 : 0,
                true,
                enhancedOBJReady,
                StrictAffineSupersamplePresentationOBJLayerFB,
                true,
                ScaleFactor * 2,
                linearSupersampleCachedSource,
                false,
                true,
                ChooseAffineOBJSubpixelCoverageMode(useScalerAlpha),
                assembled ? assemblyMask : nullptr,
                true,
                assembled ? assembledSlots : nullptr);
            affineOBJSubpixelPresentationPremultiplied = true;
        }
        affineOBJSubpixelPresentationReady = true;
    }
    const bool orderedAffineSubpixelRequired =
        WholeSceneCompositorRecipePresentationCount(
            ordinaryOBJCompositorRecipe,
            WholeSceneCompositorPresentationKind::AffineSubpixel2x) != 0 ||
        WholeSceneCompositorRecipePresentationCount(
            ordinaryOBJCompositorRecipe,
            WholeSceneCompositorPresentationKind::
                DSSpecialEffectSubpixel2x) != 0;
    if (ordinaryOBJOperandPlanReady && orderedAffineSubpixelRequired &&
        !affineOBJSubpixelPresentationReady)
    {
        orderedPresentationExecutionOutcome =
            ResolveWholeSceneOrderedPresentationExecution(
                WholeScenePlan,
                WholeSceneRecipePreparation.OrderedPresentation,
                orderedSemanticBaseRecipe,
                ordinaryOBJCompositorRecipe,
                false);
        ordinaryOBJOperandPlanReady = false;
        operandPlanCleanBG3DBaseReady = false;
        operandExcludedOverlayEligible = false;
        operandExcludedOverlayExecutionOutcome.Disposition =
            WholeSceneCompositorExecutionDisposition::Unavailable;
        operandExcludedOverlayExecutionOutcome.Reason =
            WholeSceneCompositorExecutionReason::DependencyMismatch;
        WholeSceneTrace.StrictAffineOBJOperandPlanCleanBG3DBase = false;
    }
    const bool ordinaryOBJMLAARequested =
        directionalOBJAARequested && hasOrdinaryOBJ &&
        ordinaryOBJStackBlendSafe;
    const bool directionalTextBGAAReady =
        applyDirectionalTextBGAA && semanticMaskStackReady;
    WholeSceneTrace.StrictAffineOrdinaryOBJNativeStack =
        ordinaryOBJNativeStackReady;

    // OBJ source reconstruction belongs before OAM affine placement. Rebuild
    // the path-12 OBJ input only after OutputPlan has selected path 12.
    GLuint strictAffineOBJTex = OBJLayerTex;
    if (resolvedOBJSurfaceReady)
    {
        // Rebuild the authoritative all-OBJ winner surface with the selected
        // affine source treatment, then substitute the one reconstructed
        // ordinary-only OAM resolve without changing flags, priority, mode or
        // semantic presence.
        if (!fractionalWindow)
        {
            if (applySpline36SourceEnhancement)
                RenderSpritesToLayer(ystart, yend, 1, true);
            else if (enhancedOBJReady)
                RenderSpritesToLayer(ystart, yend, 0, true, true);
            else
                RenderSpritesToLayer(ystart, yend, 0, true, false);
        }
        RenderResolvedOBJMerge(OBJLayerTex);
        WholeSceneTrace.StrictAffineResolvedOBJMergeExecuted = true;
        strictAffineOBJTex = StrictAffineOBJLayerTex;
    }
    else if (semanticMaskStackReady || ordinaryOBJOverAffineBGReady ||
         ordinaryOBJOperandPlanReady)
    {
        if (ordinaryOBJPreservedBehindReady)
        {
            // Keep the proven-behind special roles in the normal semantic
            // compositor. Their mode-1/mode-3 effect is resolved against the
            // real BG underlay before the reconstructed normal band—proven in
            // front of their complete total-priority range—is inserted.
            RenderSpritesToLayer(ystart,
                                 yend,
                                 0,
                                 false,
                                 false,
                                 StrictAffineOBJLayerFB,
                                 false,
                                 0,
                                 false,
                                 false,
                                 false,
                                 0,
                                 ordinaryOBJPreservedBehindMask);
        }
        else
        {
            RenderSpritesToLayer(ystart,
                                 yend,
                                 applySpline36SourceEnhancement ? 1 : 0,
                                 applySpline36SourceEnhancement,
                                 enhancedOBJReady,
                                 StrictAffineOBJLayerFB,
                                 true,
                                 0,
                                 false,
                                 true);
        }
        strictAffineOBJTex = StrictAffineOBJLayerTex;
    }
    else if (!fractionalWindow && applySpline36SourceEnhancement && objVisible)
    {
        RenderSpritesToLayer(ystart, yend, 1, true);
    }
    else if (enhancedOBJReady)
    {
        RenderSpritesToLayer(ystart, yend, 0, true, true);
    }

    const WholeSceneCompositorRecipe builtSemanticCompositorRecipe =
        buildSemanticCompositorRecipe(
            !ordinaryOBJOperandPlanReady,
            resolvedOBJSurfaceReady);
    const WholeSceneCompositorExecutionOutcome semanticExecutionOutcome =
        ResolveWholeSceneCompositorExecution(
            WholeScenePlan,
            WholeSceneRecipePreparation.Compositor,
            builtSemanticCompositorRecipe);
    const WholeSceneCompositorRecipe& semanticCompositorRecipe =
        semanticExecutionOutcome.EffectiveRecipe;
    const bool useStrictCandidateBindings =
        semanticExecutionOutcome.Disposition ==
        WholeSceneCompositorExecutionDisposition::
            StrictCandidateBindingsFallback;
    const u32 semanticEnhancedBGMask = useStrictCandidateBindings
        ? compositorEnhancedBGMask
        : WholeSceneCompositorRecipeEnhancedBGMask(semanticCompositorRecipe);
    const u32 semanticCoverageBGMask = useStrictCandidateBindings
        ? reconstructedTextBGCoverageMask
        : WholeSceneCompositorRecipeReconstructedBGCoverageMask(
              semanticCompositorRecipe);
    const u32 semanticCandidateBGMask =
        reconstructedTextBGCandidateMask & semanticCoverageBGMask;
    const bool semanticResolvedOBJ = useStrictCandidateBindings
        ? resolvedOBJSurfaceReady
        : WholeSceneCompositorRecipeHasInput(
              semanticCompositorRecipe,
              WholeSceneCompositorInputKind::ResolvedOBJSurface);
    const GLuint semanticCompositorOBJTex =
        !useStrictCandidateBindings && semanticResolvedOBJ
            ? StrictAffineOBJLayerTex : strictAffineOBJTex;

    if (operandExcludedOverlayEligible)
    {
        u64 excludedOAMHash = 0;
        operandExcludedOverlayBaseReady =
            RenderStrictAffineOperandExcludedOverlayBase(
                ystart,
                yend,
                operandExcludedOverlayRecipe,
                Parent.Display3DTexture(),
                excludedOAMHash);
        WholeSceneTrace.StrictAffineOperandExcludedOverlayOAMHash =
            excludedOAMHash;
        if (!operandExcludedOverlayBaseReady)
        {
            WholeSceneTrace.StrictAffineOperandExcludedOverlayRejectionMask |=
                StrictAffineOperandExcludedOverlayRejectRender;
            RecordWholeSceneOperandExcludedOverlayRenderFailure(
                operandExcludedOverlayExecutionOutcome);
        }
    }
    ObserveWholeSceneOutputPlanOperandExcludedOverlayRecipeExecution(
        WholeSceneRecipePreparation.OperandExcludedOverlay,
        WholeSceneExecutionTrace,
        operandExcludedOverlayExecutionOutcome,
        operandExcludedOverlayBaseReady);

    if (affineOBJInsertionReady)
    {
        // Build the scene with affine/ordinary OBJ suppressed. The native
        // stack merge below restores the bounded atomic affine presentation
        // over one private underlay before OutputTex is reused for the
        // semantic final. Reconstructed coverage therefore sees one coherent
        // layer-below operand. Generic ordered plans do not use this branch.
        RenderCompositorPass(OutputFB,
                             semanticCompositorOBJTex,
                             ScreenW,
                             ScreenH,
                             ystart,
                             yend,
                             ScaleFactor,
                             applySpline36SourceEnhancement ? 1 : 0,
                             applySpline36SourceEnhancement &&
                                 WholeSceneScaleNoWrapFilterTaps,
                             false,
                             WholeSceneScaleDebugTint,
                             0,
                             0,
                             true,
                             false,
                             0,
                             0,
                             applySpline36SourceEnhancement,
                             semanticEnhancedBGMask,
                             false,
                             false,
                             applyBilinearAffineBGPresentation,
                             affineConstantBackdropCompositeBGMask,
                             semanticCoverageBGMask,
                             0,
                             false,
                             0,
                             false,
                             semanticCandidateBGMask);
    }

    // Produce the semantic affine base independently of OutputTex. When an
    // operand plan is available, keep reconstructed OBJ presentation out of
    // this pass: each admitted operand is inserted exactly once in semantic
    // order. If stack preparation failed, retain the established immediate-
    // compositor presentation fallback.
    if (!operandExcludedOverlayBaseReady)
    {
        if (fractionalWindow)
        {
            glUseProgram(Compositor->Shader);
            Parent.Uniforms.Set1i(Compositor->Shader, "uWindowBackground", LayerEnable & 15u);
        }
        RenderCompositorPass(StrictAffineCandidateFB,
                             semanticCompositorOBJTex,
                             ScreenW,
                             ScreenH,
                             ystart,
                             yend,
                             ScaleFactor,
                             applySpline36SourceEnhancement ? 1 : 0,
                             applySpline36SourceEnhancement &&
                                 WholeSceneScaleNoWrapFilterTaps,
                             false,
                             WholeSceneScaleDebugTint,
                             0,
                             0,
                             ordinaryOBJOperandPlanReady,
                             false,
                             0,
                             0,
                             applySpline36SourceEnhancement,
                             semanticEnhancedBGMask,
                             semanticResolvedOBJ ||
                                 (!ordinaryOBJOperandPlanReady &&
                                  !affineOBJAtomicPresentationReady &&
                                  applyXBRZSourceEnhancement && enhancedOBJReady),
                             false,
                             applyBilinearAffineBGPresentation,
                             affineConstantBackdropCompositeBGMask,
                             semanticCoverageBGMask,
                             !ordinaryOBJOperandPlanReady &&
                                     !affineOBJAtomicPresentationReady &&
                                     affineOBJPresentationCandidateReady
                                  ? (affineOBJSubpixelPresentationReady
                                      ? StrictAffineSupersamplePresentationOBJLayerTex
                                      : AffinePresentationOBJLayerTex)
                                  : 0,
                             false,
                             0,
                             false,
                             semanticCandidateBGMask,
                             nullptr,
                             nullptr,
                             nullptr,
                             affineOBJSubpixelPresentationPremultiplied,
                             semanticResolvedOBJ && !ordinaryOBJOperandPlanReady, enhancedOBJReady);
        if (fractionalWindow)
            Parent.Uniforms.Set1i(Compositor->Shader, "uWindowBackground", 0);
        ObserveWholeSceneOutputPlanCompositorRecipeExecution(
            WholeSceneRecipePreparation.Compositor,
            WholeSceneExecutionTrace,
            semanticExecutionOutcome);
    }
    const int y0 = ystart * ScaleFactor;
    const int y1 = yend * ScaleFactor;

    WholeSceneStrictAffineProductAssessment productAssessment;
    productAssessment.SemanticRecipeReady = semanticCompositorRecipe.Ready;
    productAssessment.ResolvedOBJSurfaceReady = resolvedOBJSurfaceReady;
    productAssessment.OrderedOperandsReady = ordinaryOBJOperandPlanReady;
    productAssessment.OperandExcludedOverlayReady =
        operandExcludedOverlayBaseReady;
    productAssessment.AtomicOrdinaryBandReady = ordinaryOBJOverAffineBGReady;
    productAssessment.NativeStackReady = ordinaryOBJNativeStackReady;
    productAssessment.AffineOBJInsertionReady = affineOBJInsertionReady;
    productAssessment.AffineOBJSubpixel2xReady =
        affineOBJSubpixelPresentationReady;
    const WholeSceneStrictAffinePresentationOutcome presentationOutcome =
        ResolveWholeSceneStrictAffinePresentationExecution(productAssessment);
    ObserveWholeSceneStrictAffinePresentationExecution(
        WholeSceneExecutionTrace, productAssessment, presentationOutcome);

    if (presentationOutcome.Kind ==
        WholeSceneStrictAffinePresentationKind::OrderedOperands)
    {
        // Ordered OBJ passes use native layer ownership to resolve Target-2
        // blending and front-BG occlusion. This path can bypass native-stack
        // upscaling entirely, leaving UpscaledMetaTex from an earlier frame
        // or a different presentation path. Refresh the semantic map before
        // inserting sprites, without scaling the native color stack.
        RenderNativePrepass(ystart, yend);
        RenderNativeMetaCoverage(ystart, yend);

        // Execute the policy-owned operand list over the OBJ-free strict
        // BG/3D candidate, from back to front. Strict, deferred and capture-
        // epoch execution now share the same scaler-aware operand renderer.
        const OrderedOBJPresentationPolicy orderedPolicy =
            BuildOrderedOBJPresentationPolicy(
                sourceEnhancement,
                enhancedOBJReady,
                false);
        const GLuint orderedResult = RenderOrderedOBJPresentationRecipe(
            ordinaryOBJCompositorRecipe,
            operandExcludedOverlayBaseReady
                ? operandExcludedOverlayStart : 0,
            ystart,
            yend,
            orderedPolicy);
        if (orderedResult)
        {
            CopyOrderedOBJPresentationResult(orderedResult,
                                             StrictAffineCandidateTex,
                                             ystart,
                                             yend);
            CopyOrderedOBJPresentationResult(orderedResult,
                                             OutputTex,
                                             ystart,
                                             yend);
        }
        else
        {
            CopyOrderedOBJPresentationResult(StrictAffineCandidateTex,
                                             OutputTex,
                                             ystart,
                                             yend);
        }
        ObserveWholeSceneOutputPlanOrderedPresentationRecipeExecution(
            WholeSceneRecipePreparation.OrderedPresentation,
            WholeSceneExecutionTrace,
            orderedPresentationExecutionOutcome);
    }
    else if (presentationOutcome.Kind ==
             WholeSceneStrictAffinePresentationKind::AtomicOrdinaryBand)
    {
        // The bounded recipe proves this single assembled ordinary band is
        // above every enabled BG. It either has no special ordinary competitor
        // or every retained mode-1/mode-3 role is wholly behind the band and
        // has already been resolved by the semantic compositor. Insert the
        // selected-scaler RGBA band atomically. Spline36
        // reconstructs RGBA directly, CuNNy carries ArtCNN's two-stage
        // Spline36 alpha contract, and ArtCNN/NNEDI3/xBRZ retain their existing
        // scaler alpha.
        RenderOrdinaryOBJBandPresentation(StrictAffineCandidateTex,
                                           OutputFB,
                                           ystart,
                                           yend);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, OutputFB);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, StrictAffineCandidateFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(0, y0, ScreenW, y1,
                          0, y0, ScreenW, y1,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    else if (presentationOutcome.Kind ==
             WholeSceneStrictAffinePresentationKind::NativeStackComposite)
    {
        if (presentationOutcome.AffineOBJInsertion)
        {
            RenderStrictAffineOrdinaryOBJComposite(
                ystart,
                yend,
                nativeStackBGMask,
                OutputTex,
                AffinePresentationUnderlayFB,
                true);
        }

        RenderStrictAffineOrdinaryOBJComposite(ystart,
                                               yend,
                                               nativeStackBGMask,
                                               StrictAffineCandidateTex,
                                               OutputFB,
                                               false);

        if (presentationOutcome.AffineOBJInsertion)
        {
            // Insert the complete affine presentation after its lower stack
            // and all upper-priority admission information have resolved.
            // The presentation surface consumes scaler RGB plus
            // subpixel/bilinear presentation coverage.
            RenderAffineOBJPresentationComposite(
                ystart,
                yend,
                affineOBJSubpixelPresentationReady,
                affineOBJSubpixelPresentationPremultiplied);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, StrictAffineCandidateFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(0, y0, ScreenW, y1,
                              0, y0, ScreenW, y1,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        else
        {
            // Keep the debug/export candidate identical to the selected output.
            glBindFramebuffer(GL_READ_FRAMEBUFFER, OutputFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, StrictAffineCandidateFB);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(0, y0, ScreenW, y1,
                              0, y0, ScreenW, y1,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }
    else
    {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, StrictAffineCandidateFB);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_FALSE);
        glBlitFramebuffer(0, y0, ScreenW, y1,
                          0, y0, ScreenW, y1,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    const bool directionalOBJAAReady =
        semanticMaskStackReady &&
        (ordinaryOBJMLAARequested || transformedOBJMLAARequested);
    if (!operandExcludedOverlayBaseReady && directionalOBJAAReady)
    {
        // Presentation-only ping-pong: use the fully resolved strict output
        // as both sides of the edge reconstruction, then publish the
        // directional candidate. Scaler-derived affine coverage and semantic
        // MLAA are mutually exclusive only for the same contour. Ordinary/UI
        // OBJ remain in the mask when reconstructed affine OBJ owns its edge.
        const bool ordinaryContourRequested =
            ordinaryOBJMLAARequested;
        const u32 objOwnerMode = ordinaryContourRequested
            ? (transformedOBJMLAARequested
                ? static_cast<u32>(-2)
                : static_cast<u32>(-1))
            : 0u;
        RenderStrictAffineMaskedOBJMask(ystart, yend, objOwnerMode);
        RenderStrictAffineMaskedOBJMLAA(ystart,
                                        yend,
                                        OutputTex,
                                        StrictAffineCandidateFB);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, StrictAffineCandidateFB);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_FALSE);
        glBlitFramebuffer(0, y0, ScreenW, y1,
                          0, y0, ScreenW, y1,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    if (!operandExcludedOverlayBaseReady && directionalTextBGAAReady)
    {
        // Keep the selected scaler's RGB only under binary text-BG ownership,
        // then perform the same thin directional contour correction used by
        // semantic OBJ MLAA. Unlike the retired full-boundary experiment,
        // this never stretches one native alpha transition across ScaleFactor
        // output pixels.
        RenderStrictAffineMaskedOBJMask(ystart, yend, directionalTextBGMask);
        RenderStrictAffineMaskedOBJMLAA(ystart,
                                        yend,
                                        OutputTex,
                                        StrictAffineCandidateFB);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, StrictAffineCandidateFB);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_FALSE);
        glBlitFramebuffer(0, y0, ScreenW, y1,
                          0, y0, ScreenW, y1,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);

        if (WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
        {
            glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
            glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                 HybridForegroundAlphaTex, 0);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            RenderStrictAffineMaskedOBJMLAA(ystart,
                                            yend,
                                            OutputTex,
                                            ArtCNNOutputFB,
                                            true);
            WholeSceneDebugProducts.HybridForegroundAlpha = ystart == 0 && yend == 192;
        }
    }

    if (WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
    {
        // The conservative-hybrid selector is otherwise unavailable while
        // path 12 owns the frame. Re-evaluate the exact strict compositor
        // inputs into its private debug texture, encoding the selected
        // semantic owner and visualCoverage1 instead of RGB. This deliberately
        // represents the base selector before ordered operand insertion and
        // masked output AA, so a hard source-alpha corner cannot be mistaken
        // for a later hybrid fallback.
        glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                             HybridSelectorTex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        RenderCompositorPass(ArtCNNOutputFB,
                             semanticCompositorOBJTex,
                             ScreenW,
                             ScreenH,
                             ystart,
                             yend,
                             ScaleFactor,
                             applySpline36SourceEnhancement ? 1 : 0,
                             applySpline36SourceEnhancement &&
                                 WholeSceneScaleNoWrapFilterTaps,
                             false,
                             false,
                             0,
                             0,
                             ordinaryOBJOperandPlanReady,
                             false,
                             0,
                             0,
                             applySpline36SourceEnhancement,
                             semanticEnhancedBGMask,
                             semanticResolvedOBJ ||
                                 (!ordinaryOBJOperandPlanReady &&
                                  !affineOBJAtomicPresentationReady &&
                                  applyXBRZSourceEnhancement && enhancedOBJReady),
                             false,
                             applyBilinearAffineBGPresentation,
                             affineConstantBackdropCompositeBGMask,
                             semanticCoverageBGMask,
                             !ordinaryOBJOperandPlanReady &&
                                     !affineOBJAtomicPresentationReady &&
                                     affineOBJPresentationCandidateReady
                                  ? (affineOBJSubpixelPresentationReady
                                      ? StrictAffineSupersamplePresentationOBJLayerTex
                                      : AffinePresentationOBJLayerTex)
                                  : 0,
                             true,
                             0,
                             false,
                             semanticCandidateBGMask,
                             nullptr,
                             nullptr,
                             nullptr,
                             affineOBJSubpixelPresentationPremultiplied);
        WholeSceneDebugProducts.HybridSelector = ystart == 0 && yend == 192;
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
    }

    WholeSceneTrace.StrictAffineCandidateValid = true;
}

void GLRenderer2D::RenderStrictAffineDebugProducts(int ystart, int yend)
{
    if (!WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
        return;

    const u64 requiredChannels =
        BuildWholeSceneRequiredChannelMask(ystart, yend);
    const StrictAffineHighResEligibilityInputs inputs =
        BuildStrictAffineHighResEligibilityInputs(
            ystart,
            yend,
            requiredChannels);
    const StrictAffineDebugProductClass debugClass =
        ChooseStrictAffineDebugProductClass(inputs);
    WholeSceneTrace.StrictAffineDebugClass = debugClass;
    if (debugClass == StrictAffineDebugProductClass::None)
        return;

    if (!WholeSceneTrace.StrictAffineCandidateValid)
    {
        RenderCompositorPass(StrictAffineCandidateFB,
                             OBJLayerTex,
                             ScreenW,
                             ScreenH,
                             ystart,
                             yend,
                             ScaleFactor,
                             0,
                             false,
                             false,
                             WholeSceneScaleDebugTint,
                             0,
                             0,
                             false,
                             true);
        WholeSceneTrace.StrictAffineCandidateValid = true;
    }

    RenderNativePrepass(ystart, yend);
    WholeSceneTrace.StrictAffineNativeReferenceValid = true;

    // Both diagnostic passes target private FBOs. Restore the normal output
    // target so enabling the debug dialog cannot alter later presentation.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0, 0, ScreenW, ScreenH);
    glDisable(GL_SCISSOR_TEST);
}

void GLRenderer2D::ApplyRouteProductLookupToSourceAChoice(SourceACaptureReplacementChoice& choice,
                                                          const CaptureBackedRouteProductLookup& lookup) const
{
    choice.RouteProductTex = lookup.Tex;
    if (!lookup.Valid)
        return;

    choice.RouteProductBackgroundEpochSerial = lookup.Identity.BackgroundEpochSerial;
    choice.RouteProductSource3DSerial = lookup.Identity.Source3DSerial;
    choice.RouteProductSource3DSceneHash = lookup.Identity.Source3DSceneHash;
    choice.RouteProductCapturedEventSerial = lookup.CapturedEventSerial;
    choice.RouteProductCaptureBank = lookup.Identity.CaptureBank;
    choice.RouteProductCapturePresentationHash = lookup.Identity.CapturePresentationHash;
    choice.RouteProductCurrentPresentationHash = lookup.Identity.CurrentOverlayPresentationHash;
    choice.RouteProductStableFrames = lookup.StableFrames;
    choice.RouteProductPresentationClass = lookup.PresentationClass;
    choice.RouteProductKind = CaptureProductKindForRouteLookup(lookup.Source);
    choice.RouteProductProof = CaptureProofKindForRouteLookup(lookup.Source);
}

// A movie texture can replace the engine output only while an opaque, identity-mapped
// bitmap supplies every displayed pixel. Leave windows, overlays and blending to Hybrid.
// Resolve a completed physical image against the geometry of this draw band.
int GLRenderer2D::MoviePlane(unsigned bank, u32 base, int height, int first, int end, int &top, int &firstSprite) const
{
    if (!UnitEnabled || ForcedBlank || first < 0 || first >= end || end > 192 ||
        ((DispCnt >> 16) & 3) != 1 || (!GPU2D.Num && (DispCnt & 0x108) == 0x108 && GPU.GPU3D.RenderNumPolygons)) return 0;
    auto mapped = [&](const u32 *pages, u32 mask, u32 address)
    {
        for (u32 i = address >> 14; i <= (address + height * 512 - 1) >> 14; ++i)
            if (pages[i & mask] != (1u << bank)) return false;
        return true;
    };
    for (int layer = 2; layer <= 3; ++layer)
    {
        const auto &bg = LayerConfig.uBGConfig[layer];
        if (!(LayerEnable & (1 << layer)) || (bg.Type != 5 && bg.Type != 8) || bg.Size[0] != 256) continue;
        const u32 map = ((GPU2D.BGCnt[layer] >> 8) & 31) << 14;
        const int sourceY = int((base - map) & 0x1ffff) / 512;
        if (sourceY + height > bg.Size[1]) continue;
        if (!mapped(GPU2D.Num ? GPU.VRAMMap_BBG : GPU.VRAMMap_ABG, GPU2D.Num ? 7 : 31, map + sourceY * 512)) continue;
        const auto &firstRow = ScanlineConfig.uScanline[first];
        const int scroll = firstRow.BGOffset[layer][1] - first * 256;
        if (scroll % 256) continue;
        top = sourceY - scroll / 256;
        if (top >= end || top + height <= first) continue;
        bool identity = true;
        for (int y = first; y < end; ++y)
        {
            const auto &row = ScanlineConfig.uScanline[y];
            const auto &m = row.BGRotscale[layer - 2];
            if (s16(m[0]) != 256 || s16(m[1]) || s16(m[2]) || s16(m[3]) != 256 ||
                row.BGMosaicEnable[layer] || row.BGOffset[layer][0] || int(row.BGOffset[layer][1]) != y * 256 + scroll)
                identity = false;
        }
        if (identity) return 1 << layer;
    }
    if ((DispCnt & 0x1060) != 0x1020) return 0;
    const int numCells = 4 * ((height + 63) / 64);
    const auto *pages = GPU2D.Num ? GPU.VRAMMap_BOBJ : GPU.VRAMMap_AOBJ;
    unsigned cells = 0;
    firstSprite = -1;
    int origin = 0;
    for (int i = 0; i < NumSprites; ++i)
    {
        const auto &sprite = SpriteConfig.uOAM[i];
        if (sprite.Type < 2 || sprite.Size[0] != 64 || sprite.Size[1] != 64 ||
            sprite.Rotscale < 32 || sprite.Mosaic) continue;
        const int x = sprite.Position[0], y = sprite.Position[1] & 255;
        // Validate DS tile addresses against screen positions; a grid alone is insufficient.
        const u16 *obj = OAM + SpriteOAMIndex[i] * 4;
        if ((obj[0] & 0xff00) != 0x0c00 || (obj[1] & 0xfe00) != 0xc000 || obj[2] >> 12 != 15) continue;
        const u32 tile = obj[2] & 1023;
        const u32 addr = 16 * (tile & 31) + 4096 * (tile >> 5);
        const int relative = int(addr) - int(base);
        if (relative < 0 || x < 0 || x > 192 || x % 64 || (relative % 512) != 2 * x) return 0;
        const int sy = relative / 512;
        if (sy >= height || sy % 64) return 0;
        const int cell = sy / 64 * 4 + x / 64;
        if (firstSprite < 0) { firstSprite = i - cell; origin = y - sy; }
        if (firstSprite < 0 || i != firstSprite + cell || y - sy != origin) return 0;
        cells |= 1u << cell;
    }
    if (cells != (1u << numCells) - 1 || !mapped(pages, GPU2D.Num ? 7 : 15, base)) return 0;
    top = origin;
    return top < end && top + height > first ? 16 : 0;
}

int GLRenderer2D::MovieBitmapBank(int ystart, int yend) const
{
    constexpr int layer = 3;
    if (ystart < 0 || yend > 192 || yend <= ystart || (LayerEnable & 15) != (1 << layer) ||
        ((DispCnt & 0x1000) && NumSprites) || (DispCnt & 0xe080)) return -1;
    const auto &bg = LayerConfig.uBGConfig[layer];
    if ((bg.Type != 5 && bg.Type != 8) || bg.Size[0] != 256 || bg.Size[1] < 192 || bg.MapOffset ||
        !IsStrictAffineBGIdentityEquivalentForRange(layer, ystart, yend)) return -1;
    const auto *pages = GPU2D.Num ? GPU.VRAMMap_BBG : GPU.VRAMMap_ABG;
    const u32 mask = pages[0];
    if (!mask || mask >= 16 || (mask & (mask - 1))) return -1;
    for (int page = 1; page < 6; ++page)
        if (pages[page] != mask) return -1;
    for (int y = ystart; y < yend; ++y)
    {
        const auto &row = ScanlineConfig.uScanline[y];
        if (row.BGOffset[layer][0] || row.BGOffset[layer][1] != y * 256 || row.WinMask ||
            (row.OBJWindowEnabled & 1u) || ((row.BlendCnt & 0xc0) && (row.BlendCnt & 8))) return -1;
        for (int i = 0; i < 4; ++i)
            if ((row.BGPrio[i] < 4) != (i == layer)) return -1;
    }
    return mask == 1 ? 0 : mask == 2 ? 1 : mask == 4 ? 2 : 3;
}

// Both direct presentation and overlay reconstruction bypass the bitmap
// sampler. Prove the same bank, texel coordinates and coverage on each row.
bool GLRenderer2D::CanUseCaptureBitmap(int bank, bool overlay, int ystart, int yend) const
{
    if (ystart < 0 || ystart >= yend || yend > 192)
        return false;

    const u32 layers = LayerEnable & 15u;
    if (bank < 0 || bank >= 4 ||
        (layers != (1u << 2) && layers != (1u << 3)) || (overlay && (DispCnt & 0xE000u)))
        return false;

    const int layer = layers == (1u << 2) ? 2 : 3;
    const auto& bg = LayerConfig.uBGConfig[layer];
    if (bg.Type != 8 || bg.TileOffset != static_cast<u32>(bank) || bg.MapOffset != 0 ||
        bg.Size[0] != 256 || bg.Size[1] < 192)
        return false;

    int pages[32];
    GPU2D.GetCaptureInfo_BG(pages);
    const auto* mapping = GPU2D.Num ? GPU.VRAMMap_BBG : GPU.VRAMMap_ABG;
    const int first = (BGCnt[layer] >> 8) & (GPU2D.Num ? 7 : 31);
    if (first & 7) return false; // Full display captures start on a bank boundary.
    for (int page = first; page < first + 6; ++page) // 192 RGB555 rows, 16 KiB per page
        if (pages[page] != bank * 4 || mapping[page] != (1u << bank))
            return false;

    // Partial screen draws only replace this band. Later rows may not
    // have been latched yet and earlier rows may use a different BG.
    for (int y = ystart; y < yend; ++y)
    {
        const auto& row = ScanlineConfig.uScanline[y];
        for (int bgLayer = 0; bgLayer < 4; ++bgLayer)
            if ((row.BGPrio[bgLayer] < 4) != (bgLayer == layer))
                return false;
        const auto& m = row.BGRotscale[layer - 2];
        // A window can stay enabled even when every region passes this
        // bitmap unchanged. An overlay still needs the window compositor.
        const bool windowed = (DispCnt & 0xE000u) || row.WinMask || (row.OBJWindowEnabled & 1u);
        if ((windowed && (overlay || !WindowPreservesLayers(row.WinRegs, layers))) ||
            !CapturePresentation::IdentityBitmapRow(y, row.BGOffset[layer][0], row.BGOffset[layer][1],
                s16(m[0]), s16(m[1]), s16(m[2]), s16(m[3]), row.BGMosaicEnable[layer]))
            return false;

        // Direct presentation skips the compositor. Overlay reconstruction
        // uses real scanline effects on ordinary OBJ above one bitmap BG.
        using namespace CapturePresentation;
        const auto effect = [&](u32 tag, u32 behind) {
            return ClassifyEffect(tag, behind, row.BlendCnt,
                row.BlendCoef[0], row.BlendCoef[1], row.BlendCoef[2]);
        };
        const auto foreground = overlay ? effect(16u, layers | 32u) : Effect::None;
        if (Select(overlay, effect(layers, 32u), foreground, false, false) == Product::Native)
            return false;
    }
    return true;
}

GLRenderer2D::SourceACaptureReplacementExecutionInput
GLRenderer2D::PrepareSourceACaptureReplacementExecutionInput(int ystart,
                                                             int yend)
{
    SourceACaptureReplacementExecutionInput input = {};
    if (CanUseWholeSceneMixedCaptureBackedOBJOverlayPath())
    {
        input.Kind = SourceACaptureReplacementExecutionKind::
            MixedCaptureBackedOBJOverlay;
        return input;
    }
    if (!GPU2D.Num && CanUseWholeSceneMixedSourceACaptureBGPath())
    {
        input.Kind =
            SourceACaptureReplacementExecutionKind::MixedSourceACaptureBG;
        return input;
    }

    input.Kind = SourceACaptureReplacementExecutionKind::SelectedProduct;
    SourceACaptureReplacementChoice& choice = input.Choice;
    const auto finishPreparation = [&]()
    {
        input.Primary = AssessSourceACaptureProduct(choice,
                                                    input.Selection,
                                                    input.Selection.Primary,
                                                    ystart,
                                                    yend);
        input.AfterOverlayFailure = AssessSourceACaptureProduct(
            choice,
            input.Selection,
            input.Selection.AfterOverlayFailure,
            ystart,
            yend);
        WholeSceneExecutionTrace.SourceASelectionObserved = true;
        WholeSceneExecutionTrace.SourceASelection = input.Selection;
        return input;
    };
    choice.FullProductTex = VisibleHighResCaptureFullTex();
    choice.CaptureBank = VisibleSingleHighResCaptureBank();
    choice.FullProductCaptureBank = choice.CaptureBank;
    choice.FullProductTexID = static_cast<int>(choice.FullProductTex);
    choice.RouteSlot = Parent.IsEngineRoutedToFinalBottom(GPU2D.Num, ystart, yend) ? 1 : 0;

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    choice.DirectFinalDisplayConsumer = dispmode == 1;
    choice.DirectFinalBottomConsumer =
        choice.DirectFinalDisplayConsumer &&
        Parent.IsEngineRoutedToFinalBottom(GPU2D.Num, ystart, yend);

    const u32 activeCapCnt = GPU.CaptureCnt;
    choice.ActiveDisplayCaptureDstBank = GPU.CaptureEnable ? static_cast<int>((activeCapCnt >> 16) & 0x3u) : -1;
    choice.ActiveDisplayCaptureDstOffset = GPU.CaptureEnable ? static_cast<int>((activeCapCnt >> 18) & 0x3u) : -1;
    choice.ActiveDisplayCaptureSourceA2D =
        !GPU2D.Num &&
        GPU.CaptureEnable &&
        (((activeCapCnt >> 24) & 0x1u) == 0);
    choice.ActiveFullDisplayCaptureSourceA =
        choice.ActiveDisplayCaptureSourceA2D &&
        DisplayCaptureLayout::IsFullSourceAOnly(activeCapCnt);

    if (choice.CaptureBank >= 0 && choice.CaptureBank < 4)
    {
        const auto& selectedEvent = Parent.HighResDisplayCapture256Event[choice.CaptureBank];
        choice.FullProductEventValid =
            Parent.IsFullDisplayHighResCaptureEventRecord(selectedEvent,
                                                          static_cast<u32>(choice.CaptureBank));
        choice.FullProductEventSerial = selectedEvent.Serial;
        choice.FullProductEventSource3DSerial = selectedEvent.Source3DSerial;
        choice.FullProductEventSource3DSceneHash = selectedEvent.Source3DSceneHash;
        choice.FullProductEventSourcePresentationHash = selectedEvent.SourcePresentationHash;
        choice.FullProductEventSourceKind = static_cast<u32>(selectedEvent.SourceKind);
        choice.FullProductEventProductMask = selectedEvent.ProductMask;
        choice.FullProductEventRejectReason = static_cast<u32>(selectedEvent.RejectReason);
        choice.FullProductEventDstBlock = static_cast<int>(selectedEvent.DstBlock);
        choice.FullProductEventDstOffset = static_cast<int>(selectedEvent.DstOffset);
        choice.FullProductEventSourceOBJ = selectedEvent.SourceOBJVisible;
        choice.FullProductEventScreenSwap = selectedEvent.ScreenSwap;
        choice.FullProductEventMainFinalBottom = selectedEvent.MainEngineFinalBottom;
    }

    const u32 visibleBGMask = LayerEnable & 0x0Fu;
    const u32 sourceAOnlyCaptureBGMask = VisibleSourceAOnlyFullDisplayCaptureBGLayerMask();
    const bool objVisible = (LayerEnable & (1 << 4)) && OBJEnable && NumSprites > 0;
    // A retained full-screen product bypasses the bitmap sampler. Even
    // without sprites the consumer can pan, rotate or mask the capture.
    const bool mainEngineCapturedBGOnly =
        !GPU2D.Num &&
        choice.DirectFinalDisplayConsumer &&
        choice.CaptureBank >= 0 &&
        choice.CaptureBank < 4 &&
        visibleBGMask != 0 &&
        (visibleBGMask & ~sourceAOnlyCaptureBGMask) == 0 &&
        !objVisible && CanUseCaptureBitmap(choice.CaptureBank, false, ystart, yend);
    const bool subEngineFullFrameCaptureConsumer =
        GPU2D.Num &&
        ystart == 0 &&
        yend == 192 &&
        choice.CaptureBank >= 0;
    const bool subEngineCapturedBGOnly =
        subEngineFullFrameCaptureConsumer &&
        ((LayerEnable & (1 << 4)) == 0 ||
         (choice.DirectFinalDisplayConsumer && choice.FullProductEventValid && choice.FullProductTex &&
          choice.FullProductEventMainFinalBottom == choice.DirectFinalBottomConsumer &&
          NumSprites == 0)) &&
        CanUseCaptureBitmap(choice.CaptureBank, false);
    const bool subEngineCapturedOBJOnly =
        subEngineFullFrameCaptureConsumer &&
        (LayerEnable & 0x1fu) == 16u && OBJEnable &&
        HasWholeSceneHighResCaptureBackedOBJReplacement(ystart, yend);
    choice.SubEngineCapturedSourceAOnly =
        subEngineCapturedBGOnly || subEngineCapturedOBJOnly;

    if (!choice.SubEngineCapturedSourceAOnly &&
        !mainEngineCapturedBGOnly)
        return finishPreparation();

    const auto& event = Parent.HighResDisplayCapture256Event[choice.CaptureBank];
    choice.BackgroundTex =
        (event.ProductMask & GLRenderer::HighResCaptureProductBackground3DUnderlay)
            ? Parent.HighResDisplayCaptureBackgroundTex[choice.CaptureBank]
            : 0;
    if (choice.BackgroundTex &&
        Parent.UpdateCaptureBackgroundEpochForRoute(choice.RouteSlot, event))
    {
        choice.BackgroundEpochSerial = Parent.ActiveCaptureBackgroundEpoch[choice.RouteSlot].Serial;
        choice.BackgroundSource3DSerial = Parent.ActiveCaptureBackgroundEpoch[choice.RouteSlot].Source3DSerial;
        choice.BackgroundSource3DSceneHash =
            Parent.ActiveCaptureBackgroundEpoch[choice.RouteSlot].Source3DSceneHash;
    }

    choice.MainRenderer = dynamic_cast<GLRenderer2D*>(Parent.Rend2D_A.get());
    choice.CapturePresentationHash = event.SourcePresentationHash;
    if (choice.MainRenderer)
    {
        choice.CurrentPresentationHash = choice.MainRenderer->CapturePresentationHash();
        choice.FullProductKeyMatch = CanUseCaptureProductAsPresented(
            WholeSceneCaptureProductPresentationClass::AlreadyPresented,
            choice.CapturePresentationHash,
            choice.CurrentPresentationHash);
    }
    else
    {
        choice.FullProductKeyMatch = false;
    }
    ResolveSourceARouteProductChoice(choice,
                                     event.Serial,
                                     event.Source3DSerial,
                                     event.Source3DSceneHash,
                                     ystart,
                                     yend);

    SourceAExactRouteProductPreferenceInputs routePreferenceInputs = {};
    routePreferenceInputs.DirectFinalBottomConsumer =
        choice.DirectFinalBottomConsumer;
    routePreferenceInputs.SubEngineCaptureBackedBGOnly =
        subEngineCapturedBGOnly;
    routePreferenceInputs.HasRouteProduct = choice.RouteProductTex != 0;
    routePreferenceInputs.RouteProductKind = choice.RouteProductKind;
    routePreferenceInputs.RouteProductProof = choice.RouteProductProof;
    routePreferenceInputs.RouteProductEventSerial =
        choice.RouteProductCapturedEventSerial;
    routePreferenceInputs.RouteProductCaptureBank =
        choice.RouteProductCaptureBank;
    routePreferenceInputs.RouteProductCapturePresentationHash =
        choice.RouteProductCapturePresentationHash;
    routePreferenceInputs.RouteProductSource3DSerial =
        choice.RouteProductSource3DSerial;
    routePreferenceInputs.RouteProductSource3DSceneHash =
        choice.RouteProductSource3DSceneHash;
    routePreferenceInputs.HasFullProduct = choice.FullProductTex != 0;
    routePreferenceInputs.FullProductEventValid =
        choice.FullProductEventValid;
    routePreferenceInputs.FullProductEventSerial =
        choice.FullProductEventSerial;
    routePreferenceInputs.FullProductCaptureBank =
        static_cast<u32>(choice.FullProductCaptureBank);
    routePreferenceInputs.FullProductCapturePresentationHash =
        choice.FullProductEventSourcePresentationHash;
    routePreferenceInputs.FullProductSource3DSerial =
        choice.FullProductEventSource3DSerial;
    routePreferenceInputs.FullProductSource3DSceneHash =
        choice.FullProductEventSource3DSceneHash;
    routePreferenceInputs.FullProductEventFullEquivalent =
        (choice.FullProductEventProductMask &
         GLRenderer::HighResCaptureProductFullEquivalent) != 0;
    routePreferenceInputs.FullProductEventCleanEngineA2DOutput =
        choice.FullProductEventSourceKind ==
            static_cast<u32>(GLRenderer::HighResCaptureSourceKind::CleanEngineA2DOutput);
    routePreferenceInputs.FullProductEventAccepted =
        choice.FullProductEventRejectReason ==
            static_cast<u32>(GLRenderer::HighResCaptureRejectReason::None);
    routePreferenceInputs.FullProductEventSourceOBJVisible =
        choice.FullProductEventSourceOBJ;
    SourceAExactFullProductPreferenceInputs preferenceInputs = {};
    bool currentScreenSwap = GPU.ScreenSwap;
    Parent.GetFinalPassScreenSwapForRange(ystart, yend, currentScreenSwap);
    const bool currentMainEngineFinalBottom =
        Parent.IsEngineRoutedToFinalBottom(0, ystart, yend);
    DirectFinalRouteMatchInputs directFinalRouteInputs = {};
    directFinalRouteInputs.EventScreenSwap = choice.FullProductEventScreenSwap;
    directFinalRouteInputs.CurrentScreenSwap = currentScreenSwap;
    directFinalRouteInputs.EventMainFinalBottom = choice.FullProductEventMainFinalBottom;
    directFinalRouteInputs.CurrentMainFinalBottom = currentMainEngineFinalBottom;
    preferenceInputs.DirectFinalBottomConsumer = choice.DirectFinalBottomConsumer;
    preferenceInputs.SubEngineCapturedSourceAOnly = choice.SubEngineCapturedSourceAOnly;
    preferenceInputs.HasFullProduct = choice.FullProductTex != 0;
    preferenceInputs.FullProductEventValid = choice.FullProductEventValid;
    preferenceInputs.FullProductKeyMatch = choice.FullProductKeyMatch;
    preferenceInputs.FullProductEventRouteMatches =
        DoesDirectFinalRouteMatch(directFinalRouteInputs);
    preferenceInputs.FullProductEventFullEquivalent =
        (choice.FullProductEventProductMask & GLRenderer::HighResCaptureProductFullEquivalent) != 0;
    preferenceInputs.FullProductEventCleanEngineA2DOutput =
        choice.FullProductEventSourceKind ==
            static_cast<u32>(GLRenderer::HighResCaptureSourceKind::CleanEngineA2DOutput);
    preferenceInputs.FullProductEventAccepted =
        choice.FullProductEventRejectReason ==
            static_cast<u32>(GLRenderer::HighResCaptureRejectReason::None);
    preferenceInputs.FullProductEventSourceOBJVisible =
        choice.FullProductEventSourceOBJ;
    const SourceACaptureSelectionPreference exactProductPreference =
        ChooseSourceAExactProductPreference(preferenceInputs,
                                            routePreferenceInputs);
    SourceACurrentOverlayEligibilityInputs overlayInputs = {};
    overlayInputs.HasBackgroundTexture = choice.BackgroundTex != 0;
    overlayInputs.PreferExactFullProductForDirectBottom =
        exactProductPreference ==
        SourceACaptureSelectionPreference::ExactFullProduct;
    overlayInputs.SourceIsCleanEngineA2DOutput =
        event.SourceKind == GLRenderer::HighResCaptureSourceKind::CleanEngineA2DOutput;
    overlayInputs.RendererCanCompositeCurrentOverlay =
        overlayInputs.HasBackgroundTexture &&
        !overlayInputs.PreferExactFullProductForDirectBottom &&
        overlayInputs.SourceIsCleanEngineA2DOutput &&
        choice.MainRenderer &&
        choice.MainRenderer->CanRenderCurrentOverlayForCaptureSource(event.SourceLayerEnable,
                                                                     event.SourceBGMode,
                                                                     event.SourceVisibleBitmapMask,
                                                                     event.SourceDirect3DVisible);
    overlayInputs.SubEngineDirectFinalTopConsumer =
        GPU2D.Num != 0 &&
        choice.DirectFinalDisplayConsumer &&
        !choice.DirectFinalBottomConsumer;
    const bool canUseCurrentOverlay =
        CanUseSourceACurrentOverlay(overlayInputs);

    SourceACaptureResolutionInputs resolutionInputs = {};
    resolutionInputs.HasRouteProduct = choice.RouteProductTex != 0;
    resolutionInputs.RouteProductCompositionMismatch =
        choice.RouteProductTex != 0 &&
        choice.RouteProductPresentationClass ==
            WholeSceneCaptureProductPresentationClass::RawContent &&
        choice.RouteProductCurrentPresentationHash != 0 &&
        choice.CurrentPresentationHash != 0 &&
        !DoesCaptureProductPresentationMatchRequest(
            choice.RouteProductCurrentPresentationHash,
            choice.CurrentPresentationHash);
    resolutionInputs.CanUseCurrentOverlay = canUseCurrentOverlay;
    resolutionInputs.HasFullProduct = choice.FullProductTex != 0;
    SourceAFullProductPresentationProofInputs fullProductProofInputs = {};
    fullProductProofInputs.DirectFinalBottomConsumer =
        choice.DirectFinalBottomConsumer;
    fullProductProofInputs.DirectFinalDisplayConsumer =
        choice.DirectFinalDisplayConsumer;
    fullProductProofInputs.SubEngineCapturedOBJOnly =
        subEngineCapturedOBJOnly;
    fullProductProofInputs.MainEngineCapturedBGOnly =
        mainEngineCapturedBGOnly;
    fullProductProofInputs.FullProductEventRouteMatches =
        preferenceInputs.FullProductEventRouteMatches;
    fullProductProofInputs.SubEngineCapturedSourceAOnly =
        choice.SubEngineCapturedSourceAOnly;
    fullProductProofInputs.HasFullProduct = choice.FullProductTex != 0;
    fullProductProofInputs.FullProductEventValid = choice.FullProductEventValid;
    fullProductProofInputs.FullProductEventFullEquivalent =
        preferenceInputs.FullProductEventFullEquivalent;
    fullProductProofInputs.FullProductEventCleanEngineA2DOutput =
        preferenceInputs.FullProductEventCleanEngineA2DOutput;
    fullProductProofInputs.FullProductEventAccepted =
        preferenceInputs.FullProductEventAccepted;
    resolutionInputs.FullProductPresentationProof =
        ProveSourceAFullProductPresentation(fullProductProofInputs);
    resolutionInputs.Preference = exactProductPreference;
    input.Selection =
        ChooseSourceACaptureSelectionDecision(resolutionInputs);
    return finishPreparation();
}

void GLRenderer2D::BlitWholeSceneCaptureProduct(GLuint sourceTex,
                                                int ystart,
                                                int yend,
                                                u16 presentationMasterBrightness,
                                                bool applyPresentationMasterBrightness,
                                                WholeSceneCaptureEffectOwner presentationEffectOwner)
{
    // A direct-final replacement stands in for content that natively passes
    // through the consuming engine's blend stage, so a frame-global BLDY
    // brightness effect must be reproduced here. It preempts the Source-A
    // master-brightness approximation below: natively the consuming engine's
    // color effect is the only compositor-stage transform on this content,
    // and the engine's own master brightness still runs in the final pass.
    const WholeSceneOutputTransform* plannedColorEffect =
        ResolveWholeSceneOutputTransformForExecution(
            WholeScenePlan,
            WholeSceneOutputTransformKind::CompositorColorEffect,
            ystart,
            yend);
    const bool executePlannedColorEffect =
        plannedColorEffect &&
        plannedColorEffect->State == BlendCnt &&
        plannedColorEffect->AuxState == EVY &&
        ConsumerFullScreenBrightnessColorEffect(
            static_cast<u16>(plannedColorEffect->State),
            static_cast<u8>(plannedColorEffect->AuxState)) != 0;
    const u16 consumerColorEffect = executePlannedColorEffect
        ? ConsumerFullScreenBrightnessColorEffect(
              static_cast<u16>(plannedColorEffect->State),
              static_cast<u8>(plannedColorEffect->AuxState))
        : 0;
    if (consumerColorEffect != 0 &&
        sourceTex != OutputTex &&
        ApplyMasterBrightnessToTexture(OutputTex,
                                       sourceTex,
                                       ScreenW,
                                       ScreenH,
                                       ystart,
                                       yend,
                                       consumerColorEffect))
    {
        if (executePlannedColorEffect)
        {
            MarkWholeSceneOutputTransformPlanExecuted(
                WholeScenePlan,
                WholeSceneExecutionTrace,
                WholeSceneOutputTransformKind::CompositorColorEffect,
                ystart,
                yend,
                plannedColorEffect->State,
                plannedColorEffect->AuxState);
        }
        RecordOutputPresentationMasterBrightness(
            WholeSceneCaptureEffectOwner::CurrentEngineColorEffect,
            consumerColorEffect);
        return;
    }

    const WholeSceneOutputTransform* plannedMasterBrightness =
        applyPresentationMasterBrightness
            ? ResolveWholeSceneOutputTransformForExecution(
                  WholeScenePlan,
                  WholeSceneOutputTransformKind::MasterBrightness,
                  ystart,
                  yend)
            : nullptr;
    const bool executePlannedMasterBrightness =
        plannedMasterBrightness &&
        plannedMasterBrightness->State == presentationMasterBrightness;
    const u16 executedMasterBrightness = executePlannedMasterBrightness
        ? static_cast<u16>(plannedMasterBrightness->State)
        : presentationMasterBrightness;
    const int brightMode = (executedMasterBrightness >> 14) & 0x3;
    const int brightFactor = std::min<int>(executedMasterBrightness & 0x1F, 16);
    if (applyPresentationMasterBrightness &&
        sourceTex != OutputTex &&
        (brightMode == 1 || brightMode == 2) &&
        brightFactor > 0 &&
        ApplyMasterBrightnessToTexture(OutputTex,
                                       sourceTex,
                                       ScreenW,
                                       ScreenH,
                                       ystart,
                                       yend,
                                       executedMasterBrightness))
    {
        if (executePlannedMasterBrightness)
        {
            MarkWholeSceneOutputTransformPlanExecuted(
                WholeScenePlan,
                WholeSceneExecutionTrace,
                WholeSceneOutputTransformKind::MasterBrightness,
                ystart,
                yend,
                executedMasterBrightness,
                plannedMasterBrightness->AuxState);
        }
        RecordOutputPresentationMasterBrightness(presentationEffectOwner,
                                                 executedMasterBrightness);
        return;
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, WholeSceneSourceABlitFB);
    glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, sourceTex, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    const int y0 = ystart * ScaleFactor;
    const int y1 = yend * ScaleFactor;
    glBlitFramebuffer(0, y0, ScreenW, y1,
                      0, y0, ScreenW, y1,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
}

void GLRenderer2D::BlitWholeSceneHandoffProduct(const GLCaptureProductResolution& product,
                                                int ystart,
                                                int yend)
{
    const bool applyPresentationEffect =
        ShouldApplyHandoffPresentationEffect(product.PresentationClass,
                                            WholeSceneTrace.CaptureRequestKind);
    const u16 currentMasterBrightness =
        GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
    BlitWholeSceneCaptureProduct(product.Tex,
                                 ystart,
                                 yend,
                                 currentMasterBrightness,
                                 applyPresentationEffect,
                                 WholeSceneCaptureEffectOwner::CurrentEngine);
}

void GLRenderer2D::BlitWholeSceneSourceAProduct(const GLCaptureProductResolution& product,
                                                int ystart,
                                                int yend)
{
    // A Source-A capture product is raw content. The consuming engine's
    // planned final-presentation transform owns master brightness; baking
    // Engine A's register into this blit gives the effect two owners.
    BlitWholeSceneCaptureProduct(product.Tex,
                                 ystart,
                                 yend,
                                 0,
                                 false,
                                 WholeSceneCaptureEffectOwner::None);
}

GLRenderer2D::PreparedCaptureBackedExecution
GLRenderer2D::PrepareSourceAExecution(
    const SourceACaptureReplacementExecutionInput& input) const
{
    if (input.Kind == SourceACaptureReplacementExecutionKind::
                          MixedCaptureBackedOBJOverlay)
    {
        return SourceAMixedCaptureBackedOBJOverlayExecution{};
    }

    if (input.Kind ==
        SourceACaptureReplacementExecutionKind::MixedSourceACaptureBG)
    {
        return SourceAMixedCaptureBackedBGExecution{};
    }

    if (input.Kind != SourceACaptureReplacementExecutionKind::SelectedProduct)
        return SourceAUnavailableExecution{&input};

    if (input.Selection.Primary ==
        SourceACaptureResolutionKind::BackgroundOverlay)
    {
        return input.Primary.Product.Accepted
            ? PreparedCaptureBackedExecution{
                  SourceABackgroundOverlayExecution{&input}}
            : PreparedCaptureBackedExecution{
                  SourceAUnavailableExecution{&input}};
    }

    const bool directProduct =
        input.Selection.Primary == SourceACaptureResolutionKind::RouteProduct ||
        input.Selection.Primary == SourceACaptureResolutionKind::FullProduct;
    if (directProduct && input.Primary.Product.Accepted)
        return SourceADirectProductExecution{&input, &input.Primary};

    return SourceAUnavailableExecution{&input};
}

GLRenderer2D::PreparedCaptureBackedExecution
GLRenderer2D::PrepareCaptureEpochExecution(
    const CaptureEpochOverlayExecutionInput& input) const
{
    if (input.EvidenceValid && input.EpochIdentityMatches &&
        input.Product.Accepted)
    {
        return CaptureEpochCurrentOverlayExecution{&input};
    }

    return CaptureBackedOverlayFallbackExecution{};
}

GLRenderer2D::PreparedCaptureBackedExecution
GLRenderer2D::PrepareCaptureBackedExecution(
    const WholeSceneCaptureBackedPlan& plan,
    const SourceACaptureReplacementExecutionInput& sourceAInput,
    const CaptureEpochOverlayExecutionInput& captureEpochInput,
    int ystart,
    int yend)
{
    switch (plan.Kind)
    {
    case WholeSceneCaptureBackedPlanKind::SourceACaptureReplacement:
        return PrepareSourceAExecution(sourceAInput);
    case WholeSceneCaptureBackedPlanKind::CaptureEpochOverlay:
        return PrepareCaptureEpochExecution(captureEpochInput);
    case WholeSceneCaptureBackedPlanKind::CaptureBackedHandoff:
        return PrepareCaptureBackedHandoffExecution(ystart, yend);
    case WholeSceneCaptureBackedPlanKind::None:
        return std::monostate{};
    }

    return std::monostate{};
}

GLRenderer2D::CaptureEpochOverlayExecutionInput
GLRenderer2D::PrepareCaptureEpochOverlayExecutionInput(
    const WholeSceneCaptureBackedPlan& capturePlan,
    int ystart,
    int yend)
{
    CaptureEpochOverlayExecutionInput input = {};
    const auto& evidence = capturePlan.Evidence;
    input.RouteSlot = evidence.ProductRef.RouteSlot;
    input.EvidenceValid = evidence.Available && evidence.ContentProven &&
                          evidence.PresentationProven &&
                          input.RouteSlot >= 0 && input.RouteSlot < 2;
    if (!input.EvidenceValid)
        return input;

    const auto& epoch = Parent.ActiveCaptureBackgroundEpoch[input.RouteSlot];
    input.EpochIdentityMatches =
        epoch.Valid &&
        epoch.Serial == evidence.AuthorizationEpochSerial &&
        epoch.CaptureBank == evidence.AuthorizationCaptureBank &&
        epoch.ConsumerRouteSlot == static_cast<u32>(input.RouteSlot);
    if (!input.EpochIdentityMatches)
        return input;

    input.CurrentPresentationHash =
        evidence.ProductRef.CurrentPresentationHash;
    input.CaptureRequest = evidence.CaptureCnt;
    input.Plan.BackgroundSource = evidence.ProductRef.BackgroundSource;
    input.Plan.BackgroundEpochSerial =
        evidence.ProductRef.BackgroundEpochSerial;
    input.Plan.Source3DSerial = evidence.Source3DSerial;
    input.Plan.Source3DSceneHash = evidence.Source3DSceneHash;
    input.Plan.PresentationHash =
        evidence.ProductRef.CapturePresentationHash;
    input.Plan.CanPublishRouteProduct = evidence.CanPublishRouteProduct;
    input.Plan.CaptureBank = evidence.ProductRef.CaptureBank;
    input.EpochSerial = epoch.Serial;
    input.EpochCaptureBank = epoch.CaptureBank;
    input.EpochSourcePresentationHash = epoch.SourcePresentationHash;
    input.EpochSourceKind = static_cast<u32>(epoch.SourceKind);
    input.EpochProductMask = epoch.ProductMask;

    const u32 productCaptureBank = input.Plan.CanPublishRouteProduct
        ? input.Plan.CaptureBank
        : epoch.CaptureBank;
    input.Request = ::melonDS::MakeLiveOverlayProducerCaptureRequest(
        ystart,
        yend,
        input.RouteSlot,
        productCaptureBank,
        input.Plan.BackgroundEpochSerial,
        input.Plan.PresentationHash,
        input.CurrentPresentationHash);
    input.Result = ::melonDS::MakeBackgroundCapturePolicyResult(
        input.Plan.BackgroundSource,
        WholeSceneCaptureRenderAction::CompositeCurrentOverlay,
        WholeSceneCaptureAuthority::CaptureEpochBackgroundCurrentOverlay);
    input.Product = AssessCaptureProduct(
        input.Result,
        input.Request,
        BackgroundCaptureProductSources(Parent.OutputTex3D));
    input.TraceIdentity =
        {static_cast<int>(productCaptureBank),
         input.Plan.BackgroundEpochSerial,
         0,
         0,
         0,
         input.Plan.PresentationHash,
         input.CurrentPresentationHash};
    return input;
}

void GLRenderer2D::ExecuteCaptureEpochCurrentOverlay(
    const CaptureEpochOverlayExecutionInput& input,
    int ystart,
    int yend)
{
    const int routeSlot = input.RouteSlot;
    const CaptureEpochOverlayCurrentPlan& plan = input.Plan;
    const u32 currentPresentationHash = input.CurrentPresentationHash;
    const u32 captureRequest = input.CaptureRequest;

    const SourceABackgroundSource backgroundSource = plan.BackgroundSource;
    const u64 routeProductBackgroundSerial = plan.BackgroundEpochSerial;
    const u64 routeProductSource3DSerial = plan.Source3DSerial;
    const u32 routeProductSource3DSceneHash = plan.Source3DSceneHash;
    const u32 routeProductPresentationHash = plan.PresentationHash;
    if (plan.CanPublishRouteProduct)
    {
        UpdateCaptureBackedRoutePresentation(routeSlot,
                                             CaptureBackedRoutePresentationMode::BackgroundCurrentOverlay,
                                             routeProductBackgroundSerial,
                                             plan.CaptureBank,
                                             routeProductSource3DSceneHash,
                                             routeProductPresentationHash,
                                             currentPresentationHash);
    }

    RecordCaptureEpochOverlayTrace(input, ystart, yend);

    GLuint rawRouteProductTex = OutputTex;

    bool outputMasterBrightnessApplied = false;
    if (RenderCurrentOverlayOverHighResBackgroundToTexture(OutputTex,
                                                           input.Product.Tex,
                                                           ystart,
                                                           yend,
                                                           false,
                                                           &rawRouteProductTex,
                                                           &outputMasterBrightnessApplied))
    {
        WholeSceneCaptureRepresentationEvidence observedEvidence = {};
        observedEvidence.Available = true;
        observedEvidence.ContentProven =
            routeProductSource3DSerial != 0 &&
            routeProductSource3DSceneHash != 0;
        // This observation verifies the content and phase selected before
        // execution; it cannot create either proof after the fact.
        observedEvidence.PresentationProven = currentPresentationHash != 0;
        observedEvidence.ProductRef.Kind = input.Product.ProductKind;
        observedEvidence.ProductRef.BackgroundSource =
            input.Product.BackgroundSource;
        observedEvidence.ProductRef.RouteSlot = routeSlot;
        observedEvidence.ProductRef.CaptureBank = plan.CanPublishRouteProduct
            ? plan.CaptureBank
            : input.EpochCaptureBank;
        observedEvidence.ProductRef.CaptureEventSerial = 0;
        observedEvidence.ProductRef.BackgroundEpochSerial =
            routeProductBackgroundSerial;
        observedEvidence.ProductRef.CapturePresentationHash =
            routeProductPresentationHash;
        observedEvidence.ProductRef.CurrentPresentationHash =
            currentPresentationHash;
        observedEvidence.ProofKind = CaptureProofKindForBackgroundSource(
            backgroundSource);
        observedEvidence.AuthorizationProofKind =
            WholeSceneCaptureProofKind::ActiveBackgroundEpoch;
        observedEvidence.AuthorizationEpochSerial = input.EpochSerial;
        observedEvidence.AuthorizationCaptureBank = input.EpochCaptureBank;
        observedEvidence.AuthorizationPresentationHash =
            input.EpochSourcePresentationHash;
        observedEvidence.Source3DSerial = routeProductSource3DSerial;
        observedEvidence.Source3DSceneHash = routeProductSource3DSceneHash;
        observedEvidence.SourceKind = input.EpochSourceKind;
        observedEvidence.ProductMask = input.EpochProductMask;
        observedEvidence.OutputEffectOwner =
            WholeSceneCaptureEffectOwner::CurrentEngineColorEffect;
        observedEvidence.OutputEffectState =
            static_cast<u32>(BlendCnt) |
            (static_cast<u32>(EVA) << 16) |
            (static_cast<u32>(EVB) << 21) |
            (static_cast<u32>(EVY) << 26);
        observedEvidence.OutputPreMaster = !outputMasterBrightnessApplied;
        observedEvidence.CaptureUsesSourceB = DisplayCaptureLayout::DecodeSources(captureRequest).UsesB();
        observedEvidence.CaptureCnt = captureRequest;
        observedEvidence.CaptureConsumesSelectedPresentation =
            GPU.CaptureEnable &&
            (captureRequest & (1u << 31)) &&
            ((captureRequest >> 24) & 0x1u) == 0;
        observedEvidence.CaptureInputProven =
            observedEvidence.CaptureConsumesSelectedPresentation &&
            !observedEvidence.CaptureUsesSourceB;
        observedEvidence.CanPublishRouteProduct = plan.CanPublishRouteProduct;
        ObserveWholeSceneCaptureRepresentationEvidence(
            WholeScenePlan,
            WholeSceneExecutionTrace,
            observedEvidence);

        if (outputMasterBrightnessApplied)
        {
            const u16 masterBrightness = GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
            RecordOutputPresentationMasterBrightness(WholeSceneCaptureEffectOwner::CurrentEngine,
                                                     masterBrightness);
        }
        if (plan.CanPublishRouteProduct)
        {
            StoreCurrentOverlayCaptureBackedRouteProduct(routeSlot,
                                                         rawRouteProductTex,
                                                         routeProductBackgroundSerial,
                                                         routeProductSource3DSerial,
                                                         routeProductSource3DSceneHash,
                                                         plan.CaptureBank,
                                                         routeProductPresentationHash,
                                                         currentPresentationHash,
                                                         ystart,
                                                         yend);
        }
        return;
    }

    ExecutePreparedCaptureBackedExecution(
        CaptureBackedOverlayFallbackExecution{}, ystart, yend);
}

void GLRenderer2D::ExecutePreparedCaptureBackedExecution(
    const PreparedCaptureBackedExecution& execution,
    int ystart,
    int yend)
{
    std::visit(
        [&](const auto& operation)
        {
            using Operation = std::decay_t<decltype(operation)>;
            if constexpr (std::is_same_v<Operation, std::monostate>)
            {
                return;
            }
            else if constexpr (std::is_same_v<
                                   Operation,
                                   SourceAMixedCaptureBackedOBJOverlayExecution>)
            {
                if (!RenderCurrentBGOverlayOverHighResCaptureOBJToTexture(
                        OutputTex, ystart, yend))
                {
                    ExecutePreparedCaptureBackedExecution(
                        CaptureBackedOverlayFallbackExecution{true},
                        ystart,
                        yend);
                }
            }
            else if constexpr (std::is_same_v<
                                   Operation,
                                   SourceAMixedCaptureBackedBGExecution>)
            {
                if (!RenderCurrentLayersOverHighResCaptureBGToTexture(
                        OutputTex, ystart, yend))
                {
                    ExecutePreparedCaptureBackedExecution(
                        CaptureBackedOverlayFallbackExecution{true},
                        ystart,
                        yend);
                }
            }
            else if constexpr (std::is_same_v<Operation,
                                              SourceADirectProductExecution>)
            {
                const auto& input = *operation.Input;
                const auto& assessment = *operation.Assessment;
                RecordSourceACaptureProductAssessmentTrace(input.Choice,
                                                           assessment,
                                                           ystart,
                                                           yend);
                BlitWholeSceneSourceAProduct(assessment.Product,
                                             ystart,
                                             yend);
            }
            else if constexpr (std::is_same_v<
                                   Operation,
                                   SourceABackgroundOverlayExecution>)
            {
                const auto& input = *operation.Input;
                RecordSourceACaptureProductAssessmentTrace(input.Choice,
                                                           input.Primary,
                                                           ystart,
                                                           yend);
                if (input.Choice.MainRenderer &&
                    input.Choice.MainRenderer->
                        RenderCurrentOverlayOverHighResBackgroundToTexture(
                            OutputTex,
                            input.Primary.Product.Tex,
                            ystart,
                            yend,
                            false,
                            nullptr,
                            nullptr))
                {
                    return;
                }

                const bool directFallback =
                    input.Selection.AfterOverlayFailure ==
                        SourceACaptureResolutionKind::RouteProduct ||
                    input.Selection.AfterOverlayFailure ==
                        SourceACaptureResolutionKind::FullProduct;
                const PreparedCaptureBackedExecution fallback =
                    directFallback &&
                            input.AfterOverlayFailure.Product.Accepted
                        ? PreparedCaptureBackedExecution{
                              SourceADirectProductExecution{
                                  &input, &input.AfterOverlayFailure}}
                        : PreparedCaptureBackedExecution{
                              SourceAUnavailableExecution{&input}};
                ExecutePreparedCaptureBackedExecution(fallback,
                                                      ystart,
                                                      yend);
            }
            else if constexpr (std::is_same_v<Operation,
                                              SourceAUnavailableExecution>)
            {
                ExecutePreparedCaptureBackedExecution(
                    CaptureBackedOverlayFallbackExecution{true},
                    ystart,
                    yend);
                RecordSourceARejectedChoiceTrace(operation.Input->Choice,
                                                 ystart,
                                                 yend);
            }
            else if constexpr (std::is_same_v<
                                   Operation,
                                   CaptureEpochCurrentOverlayExecution>)
            {
                ExecuteCaptureEpochCurrentOverlay(*operation.Input,
                                                  ystart,
                                                  yend);
            }
            else if constexpr (std::is_same_v<
                                   Operation,
                                   CaptureBackedOverlayFallbackExecution>)
            {
                RenderScreenWholeSceneOverlayOperator(ystart, yend);
                if (operation.FinalizeFullFrame)
                {
                    RenderScreenWholeSceneFinalizeOverlayOperatorFullFrame(
                        true, ystart, yend);
                }
            }
            else if constexpr (std::is_same_v<
                                   Operation,
                                   CaptureBackedCurrentExecution>)
            {
                RenderScreenCurrent(ystart,
                                    yend,
                                    true,
                                    operation.Reason);
            }
            else if constexpr (std::is_same_v<
                                   Operation,
                                   HandoffDirectProductExecution>)
            {
                RecordHandoffCaptureProductAssessmentTrace(
                    operation.Assessment, ystart, yend);
                CaptureBackedHandoff.ReuseDecision = operation.ReuseReason;
                UpdateCaptureBackedRoutePresentation(
                    operation.RouteSlot,
                    operation.PresentationMode,
                    operation.BackgroundEpochSerial,
                    operation.CaptureBank,
                    operation.Source3DSceneHash,
                    operation.CapturePresentationHash,
                    operation.CurrentPresentationHash);
                BlitWholeSceneHandoffProduct(
                    operation.Assessment.Product, ystart, yend);
            }
            else if constexpr (std::is_same_v<
                                   Operation,
                                   HandoffBackgroundOverlayExecution>)
            {
                if (!ExecuteHandoffBackgroundOverlay(operation,
                                                     ystart,
                                                     yend))
                {
                    ExecutePreparedCaptureBackedExecution(
                        HandoffHybridCompositeExecution{
                            operation.Request, operation.Background},
                        ystart,
                        yend);
                }
            }
            else if constexpr (std::is_same_v<
                                   Operation,
                                   HandoffHybridCompositeExecution>)
            {
                RenderHandoffHybridComposite(operation.Request,
                                             operation.Background,
                                             ystart,
                                             yend);
            }
        },
        execution);
}

bool GLRenderer2D::ExecuteHandoffBackgroundOverlay(
    const HandoffBackgroundOverlayExecution& execution,
    int ystart,
    int yend)
{
    const HandoffBackgroundChoice& background = execution.Background;
    const HandoffCaptureProductAssessment& assessment =
        execution.Assessment;
    const int handoffSlot = execution.RouteSlot;
    const u32 currentPresentationHash =
        assessment.Resolution.Request.CurrentPresentationHash;
    RecordHandoffCaptureProductAssessmentTrace(assessment, ystart, yend);

    GLuint rawRouteProductTex = OutputTex;

    bool outputMasterBrightnessApplied = false;
    if (RenderCurrentOverlayOverHighResBackgroundToTexture(OutputTex,
                                                           assessment.Product.Tex,
                                                           ystart,
                                                           yend,
                                                           false,
                                                           &rawRouteProductTex,
                                                           &outputMasterBrightnessApplied,
                                                           background.BitmapOverlay))
    {
        if (outputMasterBrightnessApplied)
        {
            const u16 masterBrightness = GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
            RecordOutputPresentationMasterBrightness(WholeSceneCaptureEffectOwner::CurrentEngine,
                                                     masterBrightness);
        }
        const u32 captureBank =
            handoffSlot >= 0 &&
            handoffSlot < kCaptureBackedHandoffRouteSlots &&
            Parent.ActiveCaptureBackgroundEpoch[handoffSlot].Valid
                ? Parent.ActiveCaptureBackgroundEpoch[handoffSlot].CaptureBank
                : 0xFFFFFFFFu;
        StoreCurrentOverlayCaptureBackedRouteProduct(handoffSlot,
                                                     rawRouteProductTex,
                                                     background.BackgroundEpochSerial,
                                                     background.Source3DSerial,
                                                     background.Source3DSceneHash,
                                                     captureBank,
                                                     background.PresentationHash,
                                                     currentPresentationHash,
                                                     ystart,
                                                     yend);

        return true;
    }

    return false;
}

GLRenderer2D::PreparedCaptureBackedExecution
GLRenderer2D::PrepareStableHandoffLiveExecution(
    const WholeSceneCaptureRequest& request,
    int handoffSlot,
    int ystart,
    int yend)
{
    auto phaseStart = std::chrono::steady_clock::now();
    const u32 visibleBGLayers = CaptureBackedHandoff.CurrentKey.LayerEnable & 0x0Fu;
    const bool direct3DOnlyLiveBackground =
        visibleBGLayers == (1u << 0) &&
        (DispCnt & (1 << 3));

    bool updatedSnapshot = false;
    if (direct3DOnlyLiveBackground)
    {
        updatedSnapshot = UpdateCaptureBackedHandoff3DSnapshot(Parent.OutputTex3D);
    }
    else
    {
        RenderCompositorPass(CaptureBackedRouteGL[handoffSlot].Handoff3DFB,
                             OBJLayerTex,
                             ScreenW,
                             ScreenH,
                             ystart,
                             yend,
                             ScaleFactor,
                             0,
                             false,
                             false,
                             false,
                             0,
                             0,
                             true);
        LatchCaptureBackedHandoffSnapshot(handoffSlot, CaptureBackedHandoff.CurrentKey);
        updatedSnapshot = true;
    }
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.HybridForegroundCandidate, ElapsedUS(phaseStart));

    if (!updatedSnapshot)
    {
        CaptureBackedHandoff.ReuseDecision = CaptureBackedHandoffReuseReason::RejectedNoSnapshot;
        return CaptureBackedOverlayFallbackExecution{true};
    }

    CaptureBackedHandoff.BackgroundUpdated = true;
    CaptureBackedHandoff.ReuseDecision = CaptureBackedHandoffReuseReason::UpdatedLive3D;

    // Before a route has shown a captured-BG phase, keep live frames on
    // the current/native path. After that, use the same handoff compositor
    // for the route's stable live and captured phases to avoid path
    // alternation.
    if (!CaptureBackedRoute[handoffSlot].HasCapturedPhase)
    {
        return CaptureBackedCurrentExecution{
            WholeSceneCurrentPathReason::
                CaptureBackedLiveBeforeCapturedPhase};
    }

    const HandoffBackgroundChoice background =
        MakeHandoffSnapshotBackgroundChoice(CaptureBackedRouteGL[handoffSlot].Handoff3DTex);
    return PrepareHandoffBackgroundExecution(request,
                                             handoffSlot,
                                             background);
}

void GLRenderer2D::RenderHandoffHybridComposite(const WholeSceneCaptureRequest& request,
                                                const HandoffBackgroundChoice& background,
                                                int ystart,
                                                int yend)
{
    const GLuint highResDirect3DTex =
        background.Tex ? background.Tex : Parent.OutputTex3D;

    GLuint nativeDirect3DTex = highResDirect3DTex;
    const bool highRes3D = ScaleFactor > 1;
    if (highRes3D)
    {
        nativeDirect3DTex = ResolveDirect3DToNative(highResDirect3DTex);
        PreparedPresentation.Native3DResolveValid = true;
        PreparedPresentation.Native3DSemanticsValid = true;
        WholeSceneTrace.Native3DSource = WholeSceneNative3DSource::HighResResolved;
    }
    else
        WholeSceneTrace.Native3DSource = WholeSceneNative3DSource::NativeRendered;

    const SourceABackgroundSource resolvedBackgroundSource =
        background.Tex ? background.Source : SourceABackgroundSource::ParentOutputTex3D;
    RecordHandoffHybridTrace(request,
                             resolvedBackgroundSource,
                             background.Authority,
                             highResDirect3DTex,
                             highRes3D,
                             background.BackgroundEpochSerial,
                             background.PresentationHash,
                             background.Tex != 0,
                             ystart,
                             yend);

    UpdateCompositorConfig(ystart, yend);
    const auto savedCompositorConfig = CompositorConfig;

    // This path handles games that alternate between live BG0/3D and a
    // capture-backed bitmap copy of that same 3D scene.  Build a scaled UI
    // overlay from OBJ only, then composite it over the live high-res 3D.
    for (int layer = 0; layer < 4; layer++)
        CompositorConfig.uBGPrio[layer] = -1;

    // Replace capture-backed BGs with a synthetic BG0/3D underlay in the
    // native black/white endpoints. The actual background color comes from
    // highResDirect3DTex; the endpoints only need to reveal where current
    // OBJ/UI leaves that background visible.
    CompositorConfig.uEnable3D = !GPU2D.Num && (DispCnt & (1 << 3));
    if (CompositorConfig.uEnable3D)
        CompositorConfig.uBGPrio[0] = BGCnt[0] & 0x3;
    CompositorConfig.uEnableOBJ = !!(LayerEnable & (1 << 4));

    glBindBuffer(GL_UNIFORM_BUFFER, CompositorConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(CompositorConfig), &CompositorConfig);

    EnsureWholeSceneOverlayEndpoints(nativeDirect3DTex);

    auto phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinalToTexture(NativeExactFinalTex, ystart, yend, false,
                                    NativeOverlayBlack3DTex, nativeDirect3DTex, true);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayBlackExactFinal, ElapsedUS(phaseStart));
    phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinalToTexture(NativeOutputTex, ystart, yend, false,
                                    NativeOverlayWhite3DTex, nativeDirect3DTex, true);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayWhiteExactFinal, ElapsedUS(phaseStart));
    PreparedPresentation.NativeExactFinalValid = true;

    phaseStart = std::chrono::steady_clock::now();
    RenderNativeFinalUpscaleToTexture(NativeExactFinalTex, UpscaledExactFinalTex);
    RenderNativeFinalUpscaleToTexture(NativeOutputTex, UpscaledCoverageTex);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale, ElapsedUS(phaseStart));

    phaseStart = std::chrono::steady_clock::now();
    RenderOverlayComposite(UpscaledExactFinalTex,
                           UpscaledCoverageTex,
                           highResDirect3DTex,
                           false,
                           0,
                           0,
                           0,
                           0,
                           false,
                           0,
                           0,
                           WholeSceneScaleDebugTint,
                           0,
                           ystart,
                           yend,
                           true);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite, ElapsedUS(phaseStart));

    CompositorConfig = savedCompositorConfig;
    glBindBuffer(GL_UNIFORM_BUFFER, CompositorConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(CompositorConfig), &CompositorConfig);
}

void GLRenderer2D::PrepareFinalUpscaleNative3DInput(GLuint& direct3DTex,
                                                    GLuint& direct3DCoverageTex,
                                                    bool& highRes3D)
{
    direct3DTex = Parent.Display3DTexture();
    direct3DCoverageTex = 0;
    highRes3D = !WholeSceneScaleFinalUpscaleRender3DNative && ScaleFactor > 1;

    if (highRes3D && WholeSceneDebugPoison.Source3D)
        PoisonWholeSceneDebugTexture(Parent.OutputTex3D, ScreenW, ScreenH, false);

    if (highRes3D)
    {
        direct3DTex = ResolveDirect3DToNative();
        direct3DCoverageTex = NativeDirect3DTex;
        if (WholeSceneDebugPoison.Native3DResolve)
        {
            PoisonWholeSceneDebugTexture(NativeDirect3DTex, 256, 192, WholeSceneDebugPoison.Native3DResolveAlpha);
            PoisonWholeSceneDebugTexture(NativeDirect3DSemanticsTex, 256, 192, WholeSceneDebugPoison.Native3DResolveAlpha);
            PoisonWholeSceneDebugTexture(NativeDirect3DCompositorTex, 256, 192, WholeSceneDebugPoison.Native3DResolveAlpha);
        }
        PreparedPresentation.Native3DResolveValid = true;
        PreparedPresentation.Native3DSemanticsValid = true;
        WholeSceneTrace.Native3DSource = WholeSceneNative3DSource::HighResResolved;
    }
    else
        WholeSceneTrace.Native3DSource = WholeSceneNative3DSource::NativeRendered;
}

void GLRenderer2D::RenderScreenPhysicalFinalPostprocessNativeInput(int ystart, int yend)
{
    BeginWholeScenePresentation();

    GLuint direct3DTex = 0;
    GLuint direct3DCoverageTex = 0;
    bool highRes3D = false;
    PrepareFinalUpscaleNative3DInput(direct3DTex, direct3DCoverageTex, highRes3D);

    RecordWholeScenePresentation(WholeSceneRenderPath::PhysicalFinalPostprocessInput, ystart, yend,
                                highRes3D, false, highRes3D, direct3DTex);

    auto phaseStart = std::chrono::steady_clock::now();
    RenderCompositorPass(OutputFB, OBJLayerTex, ScreenW, ScreenH, ystart, yend, ScaleFactor,
                         WholeSceneHighResLayerFilterMode(),
                         WholeSceneHighResLayerFilterNoWrap(),
                         false,
                         false);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativePrepass, ElapsedUS(phaseStart));

    phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinalToTexture(NativeOutputTex, ystart, yend, WholeSceneScaleDebugTint,
                                    direct3DTex, direct3DCoverageTex);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativeExactFinal, ElapsedUS(phaseStart));
    PreparedPresentation.PhysicalFinalNativeInputValid = true;
}

void GLRenderer2D::RenderScreenWholeSceneFinalUpscale(int ystart, int yend, bool hybridFragmentationFallback)
{
    BeginWholeScenePresentation();

    auto phaseStart = std::chrono::steady_clock::now();
    RenderNativePrepass(ystart, yend);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativePrepass, ElapsedUS(phaseStart));

    GLuint direct3DTex = 0;
    GLuint direct3DCoverageTex = 0;
    bool highRes3D = false;
    PrepareFinalUpscaleNative3DInput(direct3DTex, direct3DCoverageTex, highRes3D);

    RecordWholeScenePresentation(WholeSceneRenderPath::FinalNativeUpscale, ystart, yend,
                                highRes3D, false, highRes3D, direct3DTex,
                                hybridFragmentationFallback);

    phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinal(ystart, yend, WholeSceneScaleDebugTint, direct3DTex, direct3DCoverageTex,
                           hybridFragmentationFallback && HasWindowedAffineFilterInput(ystart, yend));
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativeExactFinal, ElapsedUS(phaseStart));
    PreparedPresentation.NativeExactFinalValid = true;
    RecordWholeSceneNativeProductChunk(
        ystart, yend, WholeScenePlan.SelectedRepresentationProduct);
}

void GLRenderer2D::RenderScreenWholeSceneNativeExactFloor(int ystart, int yend)
{
    BeginWholeScenePresentation();

    auto phaseStart = std::chrono::steady_clock::now();
    RenderNativePrepass(ystart, yend);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativePrepass,
                              ElapsedUS(phaseStart));

    GLuint direct3DTex = 0;
    GLuint direct3DCoverageTex = 0;
    bool highRes3D = false;
    PrepareFinalUpscaleNative3DInput(direct3DTex,
                                     direct3DCoverageTex,
                                     highRes3D);
    RecordWholeScenePresentation(WholeSceneRenderPath::NativeExactFloor,
                                ystart,
                                yend,
                                highRes3D,
                                false,
                                highRes3D,
                                direct3DTex);

    phaseStart = std::chrono::steady_clock::now();
    RenderNativeExactFinal(ystart,
                           yend,
                           WholeSceneScaleDebugTint,
                           direct3DTex,
                           direct3DCoverageTex);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativeExactFinal,
                              ElapsedUS(phaseStart));
    PreparedPresentation.NativeExactFinalValid = true;

    glBindFramebuffer(GL_READ_FRAMEBUFFER, NativeExactFinalFB);
    glFramebufferTexture(GL_READ_FRAMEBUFFER,
                         GL_COLOR_ATTACHMENT0,
                         NativeExactFinalTex,
                         0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glBlitFramebuffer(0,
                      ystart,
                      256,
                      yend,
                      0,
                      ystart * ScaleFactor,
                      ScreenW,
                      yend * ScaleFactor,
                      GL_COLOR_BUFFER_BIT,
                      GL_NEAREST);
}

void GLRenderer2D::RenderScreenWholeSceneOverlayOperator(int ystart, int yend)
{
    BeginWholeScenePresentation();
    const WholeSceneOutputSelectorPlan& selector = WholeScenePlan.Selector;

    auto phaseStart = std::chrono::steady_clock::now();
    RenderNativePrepass(ystart, yend);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativePrepass, ElapsedUS(phaseStart));

    GLuint nativeDirect3DTex = Parent.Display3DTexture();
    GLuint highResDirect3DTex = Parent.Display3DTexture();
    const bool highRes3D = !WholeSceneScaleFinalUpscaleRender3DNative && ScaleFactor > 1;
    if (highRes3D && WholeSceneDebugPoison.Source3D)
        PoisonWholeSceneDebugTexture(Parent.OutputTex3D, ScreenW, ScreenH, false);

    if (highRes3D)
    {
        nativeDirect3DTex = ResolveDirect3DToNative();
        if (WholeSceneDebugPoison.Native3DResolve)
        {
            PoisonWholeSceneDebugTexture(NativeDirect3DTex, 256, 192, WholeSceneDebugPoison.Native3DResolveAlpha);
            PoisonWholeSceneDebugTexture(NativeDirect3DSemanticsTex, 256, 192, WholeSceneDebugPoison.Native3DResolveAlpha);
            PoisonWholeSceneDebugTexture(NativeDirect3DCompositorTex, 256, 192, WholeSceneDebugPoison.Native3DResolveAlpha);
        }
        PreparedPresentation.Native3DResolveValid = true;
        PreparedPresentation.Native3DSemanticsValid = true;
        WholeSceneTrace.Native3DSource = WholeSceneNative3DSource::HighResResolved;
    }
    else
        WholeSceneTrace.Native3DSource = WholeSceneNative3DSource::NativeRendered;

    if (selector.EffectiveConservativeHybrid &&
        WholeSceneScaleCaptureBacked &&
        selector.ActiveDirect3D)
    {
        CaptureBackedHandoffRouteKey handoffKey = BuildCaptureBackedHandoffRouteKey(ystart, yend);
        const int handoffSlot = CaptureBackedHandoffRouteSlot(handoffKey);
        const u32 visibleBGLayers = handoffKey.LayerEnable & 0x0Fu;
        const bool direct3DOnlyLiveBackground =
            visibleBGLayers == (1u << 0) &&
            (DispCnt & (1 << 3));

        if (handoffSlot >= 0 &&
            handoffSlot < kCaptureBackedHandoffRouteSlots &&
            direct3DOnlyLiveBackground &&
            IsStableCaptureBackedHandoffLiveUpdate(handoffKey))
        {
            CaptureBackedHandoff.CurrentKey = handoffKey;
            CaptureBackedHandoff.CurrentSlot = static_cast<u8>(handoffSlot);
            CaptureBackedHandoff.BackgroundUpdated = UpdateCaptureBackedHandoff3DSnapshot(highResDirect3DTex);
            if (CaptureBackedHandoff.BackgroundUpdated)
                CaptureBackedHandoff.ReuseDecision = CaptureBackedHandoffReuseReason::UpdatedLive3D;
        }
    }

    RecordWholeScenePresentation(WholeScenePlan.SelectedPath, ystart, yend,
                                highRes3D, false, highRes3D, nativeDirect3DTex);

    if (auto* shadow = LCDRouteShadow::Hybrid())
    {
        using H = HybridDemandShadow;
        for (int y = ystart; y < yend; ++y)
        {
            auto& row = shadow->rows[GPU2D.Num][y];
            row.checked |= H::Base | H::Foreground;
            if (selector.RenderForegroundCandidate) row.offered |= H::Foreground;
            if (selector.RenderForeground2DBase) row.offered |= H::Base;
        }
    }
    if (selector.RenderNativeFallback)
    {
        const bool windowedFilter = selector.EffectiveConservativeHybrid && HasWindowedAffineFilterInput(ystart, yend);
        phaseStart = std::chrono::steady_clock::now();
        RenderNativeExactFinal(ystart, yend, false, 0, 0, windowedFilter);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativeExactFinal, ElapsedUS(phaseStart));
        PreparedPresentation.NativeExactFinalValid = true;

        // Pure 2D backgrounds need no enhanced capture operand. Keep the
        // complete pre-scaler image available even when blend writes split it
        // into several compositor ranges.
        if (!GPU2D.Num && GPU.CaptureEnable && selector.EffectiveConservativeHybrid &&
            !windowedFilter && ystart == NativeBGCaptureEnd && ((DispCnt >> 16) & 3u) == 1 &&
            !(DispCnt & 8u) && !(LayerEnable & 16u) && !VisibleBitmapBGLayerMask() &&
            !WholeSceneScaleDebugTint && !WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
            NativeBGCaptureEnd = yend;
    }

    RecordWholeSceneNativeProductChunk(
        ystart, yend, WholeScenePlan.SelectedRepresentationProduct);

    if (selector.EffectiveConservativeHybrid)
    {
        if (selector.RenderForeground2DBase)
        {
            auto phaseStart = std::chrono::steady_clock::now();
            glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
            glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, Hybrid2DBaseTex, 0);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            RenderCompositorPass(ArtCNNOutputFB, OBJLayerTex, ScreenW, ScreenH, ystart, yend, ScaleFactor,
                                 WholeSceneHighResLayerFilterMode(),
                                 WholeSceneHighResLayerFilterNoWrap(),
                                 false,
                                 false,
                                 BlankColorTex,
                                 BlankColorTex);
            AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.Hybrid2DBaseCandidate, ElapsedUS(phaseStart));
        }

        if (selector.RenderForegroundCandidate)
        {
            UpdateCompositorConfig(ystart, yend);
            const u64 revision = CompositorInputRevision(true, ystart, yend);
            if (revision && revision == RetainedForegroundInput)
            {
                ++ForegroundReuseCount;
                return;
            }
            RetainedForegroundInput = revision;
            auto phaseStart = std::chrono::steady_clock::now();
            glBindFramebuffer(GL_FRAMEBUFFER, ArtCNNOutputFB);
            glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, HybridForegroundTex, 0);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            RenderCompositorPass(ArtCNNOutputFB, OBJLayerTex, ScreenW, ScreenH, ystart, yend, ScaleFactor,
                                 WholeSceneHighResLayerFilterMode(),
                                 WholeSceneHighResLayerFilterNoWrap(),
                                 false,
                                 WholeSceneScaleDebugTint,
                                 highResDirect3DTex,
                                 0, false, true);
            AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.HybridForegroundCandidate, ElapsedUS(phaseStart));
        }
    }

}

GLRenderer2D::PreparedCaptureBackedExecution
GLRenderer2D::PrepareCaptureBackedHandoffExecution(int ystart, int yend)
{
    BeginWholeScenePresentation();

    auto phaseStart = std::chrono::steady_clock::now();
    RenderNativePrepass(ystart, yend);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.NativePrepass, ElapsedUS(phaseStart));

    const int handoffSlot = BeginCaptureBackedHandoffRoute(ystart, yend);
    const WholeSceneCaptureRequest handoffRequestBase =
        ::melonDS::MakeHandoffConsumerCaptureRequest(ystart, yend, handoffSlot);

    if (IsStableCaptureBackedHandoffLiveUpdate(CaptureBackedHandoff.CurrentKey))
    {
        return PrepareStableHandoffLiveExecution(handoffRequestBase,
                                                handoffSlot,
                                                ystart,
                                                yend);
    }
    if (CaptureBackedHandoff.CurrentKey.Phase ==
        CaptureBackedHandoffPhase::Live3D)
    {
        // A live 3D phase with a bitmap upload is useful for the current frame,
        // but not safe as a reusable replacement for a captured BG phase.
        CaptureBackedHandoff.ReuseDecision = CaptureBackedHandoffReuseReason::RejectedUnstableLivePhase;
        return CaptureBackedOverlayFallbackExecution{true};
    }

    return PrepareCapturedHandoffExecution(handoffRequestBase,
                                           handoffSlot,
                                           ystart,
                                           yend);
}

void GLRenderer2D::RenderScreenWholeSceneFinalizeFinalUpscaleFullFrame()
{
    const auto phaseStart = std::chrono::steady_clock::now();
    RenderNativeFinalUpscale(NativeExactFinalTex);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale, ElapsedUS(phaseStart));
    PreparedPresentation.YStart = 0;
    PreparedPresentation.YEnd = 192;
}

// The prepass excludes 3D. When both the bitmap and the backdrop are
// second targets everywhere, the same 3D blend applies over either one.
// A single scaled background then suffices, even at transparent edges.
bool GLRenderer2D::CanCompositeDirect3DOverBitmap() const
{
    if (GPU2D.Num || !WholeScenePlan.Selector.OverlaySuppressedDirect3D ||
        ScaleFactor <= 1 || WholeSceneScaleFinalUpscaleRender3DNative ||
        WholeSceneScaleDebugTint || WholeSceneScaleOverlayLegacyUnderlay ||
        ForcedBlank || !UnitEnabled || WholeSceneCurrentFramePartialComposites ||
        NativeProducts.State().ChunkPasses != 1 || (DispCnt & 0xe000u))
        return false;

    const u32 bitmap = VisibleBitmapBGLayerMask();
    if ((bitmap != (1u << 2) && bitmap != (1u << 3)) || LayerEnable != (1u | bitmap))
        return false;

    const int bg = bitmap == (1u << 2) ? 2 : 3;
    const int otherBG = bg == 2 ? 3 : 2;
    const u32 secondTargets = bitmap | (1u << 5); // bitmap and backdrop
    for (const auto& row : ScanlineConfig.uScanline)
    {
        if (!row.HasDirect3D() || row.EnableOBJ || row.WinMask || row.BGMosaicEnable[0] ||
            (row.WinRegs & (secondTargets | 1u)) != (secondTargets | 1u) ||
            row.BGPrio[bg] >= 4 || row.BGPrio[0] >= row.BGPrio[bg] ||
            row.BGPrio[1] < 4 || row.BGPrio[otherBG] < 4)
            return false;

        // Only BG0 as the first target, alpha mode, zero EVA/EVB. In
        // particular, 0/16 is a different operation that hides opaque 3D.
        if ((row.BlendCnt & 0xffu) != 0x41u || ((row.BlendCnt >> 8) & secondTargets) != secondTargets ||
            row.BlendCoef[0] || row.BlendCoef[1])
            return false;
    }
    return true;
}

void GLRenderer2D::RenderScreenWholeSceneFinalizeOverlayOperatorFullFrame(bool conservativeHybrid,
                                                                          int ystart,
                                                                          int yend)
{
    const bool fullFrame = ystart == 0 && yend == 192;
    const GLuint highResDirect3DTex = Parent.Display3DTexture();
    GLuint nativeDirect3DTex = PreparedPresentation.NativeStage3D;
    if (nativeDirect3DTex == 0)
        nativeDirect3DTex = Parent.Display3DTexture();

    const bool debugViews = WholeSceneDebugViewsActive.load(std::memory_order_relaxed);
    if (fullFrame && !conservativeHybrid && highResDirect3DTex && !debugViews &&
        CanCompositeDirect3DOverBitmap())
    {
        auto start = std::chrono::steady_clock::now();
        RenderNativeFinalUpscaleToTexture(NativeTopColorTex, UpscaledExactFinalTex);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale, ElapsedUS(start));
        start = std::chrono::steady_clock::now();
        RenderOverlayComposite(UpscaledExactFinalTex, UpscaledExactFinalTex, highResDirect3DTex,
            false, 0, 0, 0, 0, false, 0, 0, false, 0, ystart, yend, false, false, 0, 0, 0,
            OverlayOperator::Direct3DOverBitmap);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite, ElapsedUS(start));
        PreparedPresentation.YStart = ystart;
        PreparedPresentation.YEnd = yend;
        return;
    }
    const bool liveHybrid = conservativeHybrid && !ForceHybridOverlayAssist();
    // Keep both operands for partial finalizers. A later consumer can filter
    // across the chunk boundary. Raw diagnostic surfaces also consume them.
    const bool inspectRows = fullFrame && liveHybrid && !debugViews && !WholeSceneScaleDebugTint;
    const bool mayUseDirect3D = !inspectRows || std::any_of(std::begin(ScanlineConfig.uScanline),
        std::end(ScanlineConfig.uScanline), [](const auto& row) { return row.HasDirect3D(); });
    const auto selectorPath = ChooseHybridSelectorPath(liveHybrid, mayUseDirect3D, WholeSceneScaleDebugTint);
    const bool endpoints = selectorPath != HybridSelectorPath::NativeFallback;
    const bool nativeFallback = conservativeHybrid && (debugViews || selectorPath != HybridSelectorPath::OverlayOperator);
    const bool useAccumulatedNativeHybridFallback =
        nativeFallback &&
        !(DispCnt & (1 << 3)) &&
        PreparedPresentation.NativeExactFinalValid &&
        (NativeProducts.State().ChunkPasses > 1 || WholeSceneBatchedBlend);
    if (useAccumulatedNativeHybridFallback)
    {
        auto phaseStart = std::chrono::steady_clock::now();
        RenderNativeFinalUpscaleToTexture(NativeExactFinalTex, HybridNativeFallbackTex);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale, ElapsedUS(phaseStart));
    }

    const auto endpointMode = ChooseWholeSceneOverlayEndpointFinalMode(
        NativeProducts.State().ChunkPasses, WholeSceneCurrentFramePartialComposites, BlendCnt);
    const bool useCompositorExactEndpoints =
        endpointMode == WholeSceneOverlayEndpointFinalMode::ExactCompositor;
    const GLuint nativeDirect3DCoverageTex = PreparedPresentation.Native3DResolveValid ? NativeDirect3DTex : 0;
    WholeSceneTrace.OverlayEndpointFinalMode = endpoints ? endpointMode : WholeSceneOverlayEndpointFinalMode::None;

    auto phaseStart = std::chrono::steady_clock::now();
    if (endpoints)
    {
        EnsureWholeSceneOverlayEndpoints(nativeDirect3DTex);
        phaseStart = std::chrono::steady_clock::now();
        if (useCompositorExactEndpoints)
            RenderNativeExactFinalToTexture(NativeExactFinalTex, ystart, yend, false, NativeOverlayBlack3DTex, nativeDirect3DCoverageTex);
        else
            RenderNativeResolvedExactFinalToTexture(NativeExactFinalTex, NativeOverlayBlack3DTex);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayBlackExactFinal, ElapsedUS(phaseStart));
        // Only the substituted 3D colour changes across these draws. The UBO and
        // its physical row range (including bitmap-row offsets) remain bound.
        EndpointScanlinesBound = true;
        phaseStart = std::chrono::steady_clock::now();
        if (useCompositorExactEndpoints)
            RenderNativeExactFinalToTexture(NativeOutputTex, ystart, yend, false, NativeOverlayWhite3DTex, nativeDirect3DCoverageTex);
        else
            RenderNativeResolvedExactFinalToTexture(NativeOutputTex, NativeOverlayWhite3DTex);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayWhiteExactFinal, ElapsedUS(phaseStart));
    }
    const bool needsTrueFallback = nativeFallback && !useAccumulatedNativeHybridFallback;
    const bool drawTrueFinal = needsTrueFallback || debugViews;
    const GLuint trueFinal = endpoints ? NativeOverlayTrueFinalTex : NativeExactFinalTex;
    if (drawTrueFinal)
    {
        phaseStart = std::chrono::steady_clock::now();
        const bool windowedAffineInput = needsTrueFallback && liveHybrid && !mayUseDirect3D &&
            HasWindowedAffineFilterInput(ystart, yend);
        if (useCompositorExactEndpoints || windowedAffineInput)
            RenderNativeExactFinalToTexture(trueFinal, ystart, yend, false, nativeDirect3DTex, nativeDirect3DCoverageTex,
                                           false, 0, 0, false, 0, 0, windowedAffineInput);
        else
            RenderNativeResolvedExactFinalToTexture(trueFinal, nativeDirect3DTex, nativeDirect3DCoverageTex);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.OverlayTrueExactFinal, ElapsedUS(phaseStart));
    }
    EndpointScanlinesBound = false;
    PreparedPresentation.NativeExactFinalValid = true;
    WholeSceneTrace.OverlayTrueFinalValid = drawTrueFinal && endpoints;

    if (fullFrame && debugViews)
    {
        RenderOverlayDebugTexture(NativeOverlayReconstructedTex, 256, 192,
                                  NativeExactFinalTex, NativeOutputTex,
                                  nativeDirect3DTex, NativeOverlayTrueFinalTex, 1);
        RenderOverlayDebugTexture(NativeOverlayErrorTex, 256, 192,
                                  NativeExactFinalTex, NativeOutputTex,
                                  nativeDirect3DTex, NativeOverlayTrueFinalTex, 2);
        RenderOverlayDebugTexture(NativeOverlayConfidenceTex, 256, 192,
                                  NativeExactFinalTex, NativeOutputTex,
                                  nativeDirect3DTex, NativeOverlayTrueFinalTex, 3);
        WholeSceneDebugProducts.OverlayNative = true;
    }

    if (auto* shadow = LCDRouteShadow::Hybrid())
    {
        using H = HybridDemandShadow;
        for (int y = ystart; y < yend; ++y)
        {
            auto& row = shadow->rows[GPU2D.Num][y];
            row.checked |= H::Black | H::White | H::Fallback;
            if (endpoints) row.offered |= H::Black | H::White;
            if (needsTrueFallback || useAccumulatedNativeHybridFallback) row.offered |= H::Fallback;
        }
    }

    const bool useHybridLegacyCandidate =
        endpoints && conservativeHybrid && CanUseWholeSceneHybridCleanLegacyCandidatePath();
    if (useHybridLegacyCandidate)
    {
        phaseStart = std::chrono::steady_clock::now();
        RenderNativeUpscale(ystart, yend);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.HybridLegacyCandidate, ElapsedUS(phaseStart));

        phaseStart = std::chrono::steady_clock::now();
        RenderNativeResolveToTexture(HybridLegacyCandidateTex,
                                     0,
                                     192,
                                     false,
                                     false,
                                     false);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.HybridLegacyCandidate, ElapsedUS(phaseStart));
    }

    if (endpoints)
    {
        phaseStart = std::chrono::steady_clock::now();
        RenderNativeFinalUpscaleToTexture(NativeExactFinalTex, UpscaledExactFinalTex);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale, ElapsedUS(phaseStart));
        phaseStart = std::chrono::steady_clock::now();
        RenderNativeFinalUpscaleToTexture(NativeOutputTex, UpscaledCoverageTex);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale, ElapsedUS(phaseStart));
    }
    if (needsTrueFallback)
    {
        phaseStart = std::chrono::steady_clock::now();
        RenderNativeFinalUpscaleToTexture(trueFinal, HybridNativeFallbackTex);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerUpscale, ElapsedUS(phaseStart));
    }

    if (fullFrame && debugViews)
    {
        RenderOverlayDebugTexture(UpscaledOverlayUnderlayWeightTex, ScreenW, ScreenH,
                                  UpscaledExactFinalTex, UpscaledCoverageTex,
                                  highResDirect3DTex, NativeOverlayTrueFinalTex, 0);
        RenderOverlayDebugTexture(UpscaledOverlayOwnershipTex, ScreenW, ScreenH,
                                  UpscaledExactFinalTex, UpscaledCoverageTex,
                                  highResDirect3DTex, NativeOverlayTrueFinalTex, 4);
        WholeSceneDebugProducts.OverlayScaled = true;
    }

    GLuint nativeRole3DTex = nativeDirect3DTex;
    if (PreparedPresentation.Native3DSemanticsValid)
        nativeRole3DTex = NativeDirect3DSemanticsTex;
    phaseStart = std::chrono::steady_clock::now();
    RenderOverlayComposite(endpoints ? UpscaledExactFinalTex : HybridNativeFallbackTex,
                           endpoints ? UpscaledCoverageTex : HybridNativeFallbackTex,
                           highResDirect3DTex,
                           conservativeHybrid,
                           conservativeHybrid ? HybridForegroundTex : 0,
                           conservativeHybrid ? HybridNativeFallbackTex : 0,
                           conservativeHybrid ? Hybrid2DBaseTex : 0,
                           useHybridLegacyCandidate ? HybridLegacyCandidateTex : 0,
                           useHybridLegacyCandidate,
                           conservativeHybrid ? nativeRole3DTex : 0,
                           0,
                           false,
                           0,
                           ystart,
                           yend);
    AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite, ElapsedUS(phaseStart));
    if (fullFrame && conservativeHybrid && debugViews)
    {
        phaseStart = std::chrono::steady_clock::now();
        RenderOverlayComposite(UpscaledExactFinalTex,
                               UpscaledCoverageTex,
                               highResDirect3DTex,
                               true,
                               HybridForegroundTex,
                               HybridNativeFallbackTex,
                               Hybrid2DBaseTex,
                               useHybridLegacyCandidate ? HybridLegacyCandidateTex : 0,
                               useHybridLegacyCandidate,
                               nativeRole3DTex,
                               HybridSelectorTex,
                               true,
                               0,
                               0,
                               192);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite, ElapsedUS(phaseStart));
        phaseStart = std::chrono::steady_clock::now();
        RenderOverlayComposite(UpscaledExactFinalTex,
                               UpscaledCoverageTex,
                               highResDirect3DTex,
                               true,
                               HybridForegroundTex,
                               HybridNativeFallbackTex,
                               Hybrid2DBaseTex,
                               useHybridLegacyCandidate ? HybridLegacyCandidateTex : 0,
                               useHybridLegacyCandidate,
                               nativeRole3DTex,
                               HybridCoverageMissTex,
                               true,
                               1,
                               0,
                               192);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite, ElapsedUS(phaseStart));
        phaseStart = std::chrono::steady_clock::now();
        RenderOverlayComposite(UpscaledExactFinalTex,
                               UpscaledCoverageTex,
                               highResDirect3DTex,
                               true,
                               HybridForegroundTex,
                               HybridNativeFallbackTex,
                               Hybrid2DBaseTex,
                               useHybridLegacyCandidate ? HybridLegacyCandidateTex : 0,
                               useHybridLegacyCandidate,
                               nativeRole3DTex,
                               HybridForegroundAlphaTex,
                               true,
                               2,
                               0,
                               192);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite, ElapsedUS(phaseStart));
        phaseStart = std::chrono::steady_clock::now();
        RenderOverlayComposite(UpscaledExactFinalTex,
                               UpscaledCoverageTex,
                               highResDirect3DTex,
                               true,
                               HybridForegroundTex,
                               HybridNativeFallbackTex,
                               Hybrid2DBaseTex,
                               useHybridLegacyCandidate ? HybridLegacyCandidateTex : 0,
                               useHybridLegacyCandidate,
                               nativeRole3DTex,
                               HybridFinalSourceTex,
                               true,
                               3,
                               0,
                               192);
        AddWholeSceneUpdateTiming(WholeSceneUpdateTiming.FinalizerComposite, ElapsedUS(phaseStart));
        WholeSceneDebugProducts.HybridSelector = true;
        WholeSceneDebugProducts.HybridCoverageMiss = true;
        WholeSceneDebugProducts.HybridForegroundAlpha = true;
        WholeSceneDebugProducts.HybridFinalSource = true;
    }

    PreparedPresentation.YStart = ystart;
    PreparedPresentation.YEnd = yend;
}

void GLRenderer2D::RenderScreenWholeSceneFinalizeFullFrame()
{
    const auto start = std::chrono::steady_clock::now();

    NativeProducts.RecordFinalizerPass();
    UpdateWholeSceneTraceFrameSplitState();

    const auto& products = NativeProducts.State();
    using Action = WholeSceneFrameFinalizationAction;
    const auto finalization = ChooseWholeSceneFrameFinalization({
        PreparedPresentation.Path,
        products.FinalizerPathSeen,
        NativeProducts.CanFinalize(),
        products.PixelsComplete(),
        products.IdentityComplete(),
        CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale,
        IsWholeSceneCaptureBackedHandoffGuardActive(),
        WholeSceneFullFrameFinalizerUnsafeFrame,
        WholeScenePlan.Selector.EffectiveConservativeHybrid,
    });
    if (finalization.Action == Action::None)
        return;

    if (finalization.Action == Action::IncompleteNativeProduct)
    {
        const auto capturePlan = ChooseWholeSceneCaptureBackedPlan(LastLine, 192);
        const auto fallback = ChooseWholeSceneIncompleteFinalization({
            LastLine,
            WholeSceneFullFrameFinalizerUnsafeFrame ||
                IsWholeSceneCurrentFragmentationGuardActive(),
        }, capturePlan);
        if (fallback.Path != WholeSceneRenderPath::Current)
        {
            const SourceACaptureReplacementExecutionInput sourceAInput =
                capturePlan.Kind ==
                        WholeSceneCaptureBackedPlanKind::SourceACaptureReplacement
                    ? PrepareSourceACaptureReplacementExecutionInput(fallback.YStart,
                                                                     192)
                    : SourceACaptureReplacementExecutionInput{};
            const CaptureEpochOverlayExecutionInput captureEpochInput =
                capturePlan.Kind ==
                        WholeSceneCaptureBackedPlanKind::CaptureEpochOverlay
                    ? PrepareCaptureEpochOverlayExecutionInput(capturePlan,
                                                               fallback.YStart,
                                                               192)
                    : CaptureEpochOverlayExecutionInput{};
            const PreparedCaptureBackedExecution execution =
                PrepareCaptureBackedExecution(capturePlan,
                                              sourceAInput,
                                              captureEpochInput,
                                              fallback.YStart,
                                              192);
            ExecutePreparedCaptureBackedExecution(execution,
                                                  fallback.YStart,
                                                  192);
        }
        else
        {
            RenderScreenCurrent(fallback.YStart, 192, true,
                                WholeSceneCurrentPathReason::NativeProductFinalizerIncomplete);
        }

        const auto end = std::chrono::steady_clock::now();
        WholeSceneTrace.RenderTimeUS +=
            static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(end - start).count());
        UpdateWholeSceneTraceFrameSplitState();
        return;
    }

    if (finalization.Action == Action::FinalNativeUpscale)
        RenderScreenWholeSceneFinalizeFinalUpscaleFullFrame();
    else if (finalization.Action == Action::OverlayOperatorUpscale)
        RenderScreenWholeSceneFinalizeOverlayOperatorFullFrame(finalization.UseHybridOperands);

    const DeferredScanlineStrictAffinePlan deferredStrictPlan =
        BuildDeferredScanlineStrictAffinePlan();
    WholeSceneTrace.DeferredScanlineStrictAffineEvaluated = true;
    WholeSceneTrace.DeferredScanlineStrictAffineEligible =
        deferredStrictPlan.Assessment.Eligible;
    WholeSceneTrace.DeferredScanlineStrictAffineReason =
        deferredStrictPlan.Assessment.BlockReason;
    bool historicalSourcesValid =
        DeferredStrictAffineHistoricalSourceEpochCount != 0 &&
        !DeferredStrictAffineHistoricalSourceEpochOverflow;
    u32 historicalNativeBGMask = 0;
    u32 historicalEnhancedBGMask = 0;
    for (u32 epoch = 0;
         epoch < DeferredStrictAffineHistoricalSourceEpochCount;
         epoch++)
    {
        historicalSourcesValid &=
            DeferredStrictAffineHistoricalSourceEpochs[epoch].Valid;
        historicalNativeBGMask |=
            DeferredStrictAffineHistoricalSourceEpochs[epoch].NativeBGMask;
        historicalEnhancedBGMask |=
            DeferredStrictAffineHistoricalSourceEpochs[epoch].EnhancedBGMask;
    }
    WholeSceneTrace.DeferredStrictAffineHistoricalSourceAttempted =
        DeferredStrictAffineHistoricalSourceEpochCount != 0 ||
        DeferredStrictAffineHistoricalSourceEpochOverflow;
    WholeSceneTrace.DeferredStrictAffineHistoricalSourceValid =
        historicalSourcesValid;
    WholeSceneTrace.DeferredStrictAffineHistoricalSourceUsed =
        deferredStrictPlan.Assessment.HistoricalSourceUsed;
    WholeSceneTrace.DeferredStrictAffineHistoricalSourceYEnd =
        DeferredStrictAffineHistoricalSourceEpochCount != 0
            ? DeferredStrictAffineHistoricalSourceEpochs[
                  DeferredStrictAffineHistoricalSourceEpochCount - 1].YEnd
            : 0;
    WholeSceneTrace.DeferredStrictAffineHistoricalNativeBGMask =
        historicalNativeBGMask;
    WholeSceneTrace.DeferredStrictAffineHistoricalEnhancedBGMask =
        historicalEnhancedBGMask;
    WholeSceneTrace.DeferredStrictAffineRowSourceEpochCount =
        deferredStrictPlan.SourceEpochCount;
    WholeSceneTrace.DeferredStrictAffineFirstSourceTransitionY =
        deferredStrictPlan.FirstSourceTransitionY;
    WholeSceneTrace.DeferredStrictAffineFirstRowSourceGeneration =
        deferredStrictPlan.FirstRowSourceGeneration;
    WholeSceneTrace.DeferredStrictAffineLiveSourceGeneration =
        deferredStrictPlan.LiveSourceGeneration;
    if (deferredStrictPlan.Assessment.Eligible)
    {
        auto outputPlan = BuildDeferredScanlineStrictAffineOutputPlan(deferredStrictPlan);
        if (outputPlan.Valid &&
            outputPlan.SelectedPath == WholeSceneRenderPath::StrictAffineHighRes &&
            outputPlan.ExecutionKind == WholeSceneOutputExecutionKind::SelectedRepresentation)
        {
            PromoteDeferredScanlineStrictAffine(std::move(outputPlan), deferredStrictPlan);
        }
    }

    const auto end = std::chrono::steady_clock::now();
    WholeSceneTrace.RenderTimeUS +=
        static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(end - start).count());
    UpdateWholeSceneTraceFrameSplitState();
}

WholeSceneOutputPlan GLRenderer2D::BuildDeferredScanlineStrictAffineOutputPlan(
    const DeferredScanlineStrictAffinePlan& deferredPlan) const
{
    auto frame = GatherWholeScenePlanRangeFacts(0, 192, deferredPlan.OBJVisible);
    frame.RequiredChannels = deferredPlan.RequiredChannels;
    frame.SourceGeneration = deferredPlan.Assessment.SourceGeneration;
    frame.RowEpochIdentity = BuildWholeSceneRowEpochIdentity(0, 192);
    return CoordinateDeferredStrictAffineOutput(frame);
}

void GLRenderer2D::PromoteDeferredScanlineStrictAffine(
    WholeSceneOutputPlan outputPlan,
    const DeferredScanlineStrictAffinePlan& deferredPlan)
{
    // Candidate draws use scratch textures. Only the final blit publishes
    // pixels, so a rejected attempt can keep the previous presentation.
    auto previousPlan = std::exchange(WholeScenePlan, std::move(outputPlan));
    auto previousRecipes = std::move(WholeSceneRecipePreparation);
    auto previousExecution = std::move(WholeSceneExecutionTrace);
    auto previousOrderedAssessment = std::move(StrictAffineOrderedAssessment);
    const auto previousPresentation = PreparedPresentation;
    const auto previousTrace = WholeSceneTrace;
    const auto previousDebugProducts = WholeSceneDebugProducts;
    auto previousOBJProducts = std::move(OrdinaryOBJBandProducts);
    const auto previousOBJPlanHash = OrdinaryOBJOperandPlanHash;
    const bool previousOBJValid = OrdinaryOBJBandProductsValid;
    const bool previousOBJScaledValid = OrdinaryOBJBandScaledProductsValid;
    const bool previousOBJConsumed = OrdinaryOBJBandPresentationConsumed;
    const auto previousRoles = SemanticAffineOBJRoles;
    const auto previousVisibleBGs = StrictAffineVisibleBGMask;
    const auto previousTransformedBGs = StrictAffineTransformedBGMask;
    const auto previousIdentityBGs = StrictAffineIdentityEquivalentBGMask;
    const bool previousAffineOBJ = StrictAffineHasAffineOBJ;
    const bool previousGeometryDemand = StrictAffineHighResolutionGeometryRequired;

    const auto failure = RenderDeferredScanlineStrictAffine(deferredPlan);
    if (failure == DeferredStrictAffinePromotionFailure::None)
    {
        ObserveWholeSceneOutputPlanExecution(
            WholeScenePlan, WholeSceneExecutionTrace, PreparedPresentation.Path,
            WholeSceneTrace.CurrentReason, WholeSceneOutputExecutionKind::SelectedRepresentation);
        return;
    }

    WholeScenePlan = std::move(previousPlan);
    WholeSceneRecipePreparation = std::move(previousRecipes);
    WholeSceneExecutionTrace = std::move(previousExecution);
    StrictAffineOrderedAssessment = std::move(previousOrderedAssessment);
    PreparedPresentation = previousPresentation;
    WholeSceneTrace = previousTrace;
    WholeSceneDebugProducts = previousDebugProducts;
    OrdinaryOBJBandProducts = std::move(previousOBJProducts);
    OrdinaryOBJOperandPlanHash = previousOBJPlanHash;
    OrdinaryOBJBandProductsValid = previousOBJValid;
    OrdinaryOBJBandScaledProductsValid = previousOBJScaledValid;
    OrdinaryOBJBandPresentationConsumed = previousOBJConsumed;
    SemanticAffineOBJRoles = previousRoles;
    StrictAffineVisibleBGMask = previousVisibleBGs;
    StrictAffineTransformedBGMask = previousTransformedBGs;
    StrictAffineIdentityEquivalentBGMask = previousIdentityBGs;
    StrictAffineHasAffineOBJ = previousAffineOBJ;
    StrictAffineHighResolutionGeometryRequired = previousGeometryDemand;

    WholeSceneTrace.DeferredPromotionFailure = failure;
    if (failure == DeferredStrictAffinePromotionFailure::OrderedPresentation)
        WholeSceneTrace.StrictAffineCandidateValid = false; // Candidate scratch was overwritten.
}

DeferredStrictAffinePromotionFailure GLRenderer2D::RenderDeferredScanlineStrictAffine(
    const DeferredScanlineStrictAffinePlan& deferredPlan)
{
    using Failure = DeferredStrictAffinePromotionFailure;
    const StrictAffineSourceEnhancementDecision sourceEnhancement =
        CurrentStrictAffineSourceEnhancementDecision(true);
    // The deferred finalizer has already published the completed-screen
    // base. Never reconstruct its historical BG epochs from live textures.
    if (PreparedPresentation.Path==WholeSceneRenderPath::ConservativeHybridUpscale &&
        TryRenderLocalizedAffineSprites(0,192,sourceEnhancement,true,deferredPlan.Assessment.HistoricalSourceUsed))
    {
        WholeSceneRecipePreparation={};
        WholeSceneExecutionTrace={};
        WholeSceneTrace.StrictAffineSourceEnhancement=sourceEnhancement;
        RecordWholeScenePresentation(WholeSceneRenderPath::StrictAffineHighRes,
            0,192,true,false,false,Parent.Display3DTexture());
        return Failure::None;
    }
    // The full-screen promotion below uses a single live sprite set.
    // Keep the completed rows if that would move a late OAM write earlier.
    if (deferredPlan.OBJVisible && (SpriteBandCount || SpriteBandsInvalid))
        return Failure::HistoricalSources;
    const StrictAffineSourceEnhancementDecision ordinaryScaling =
        CurrentStrictAffineOrdinaryScalingDecision(true);
    const int sourceModelIndex = sourceEnhancement ==
            StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources
        ? WholeSceneArtCNNModelIndex()
        : (sourceEnhancement ==
               StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources
            ? RendererSettings::GetGLCuNNyModelIndex(
                  WholeSceneScaleAlgorithm)
            : -1);
    const int ordinarySourceModelIndex = ordinaryScaling ==
            StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources
        ? WholeSceneArtCNNModelIndex()
        : (ordinaryScaling ==
               StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources
            ? RendererSettings::GetGLCuNNyModelIndex(
                  WholeSceneScaleAlgorithm)
            : -1);
    bool resolvedOrdinaryOBJReady = false;
    bool resolvedOrdinaryOBJReused = false;
    u32 resolvedOrdinaryOBJRejectionMask = 0;
    if (deferredPlan.RequiresResolvedOrdinaryOBJ)
    {
        WholeSceneTrace.StrictAffineResolvedOBJRequested = true;
        resolvedOrdinaryOBJReady = RenderResolvedOrdinaryOBJProduct(
            0, 192, ordinaryScaling, ordinarySourceModelIndex);
        WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReady =
            resolvedOrdinaryOBJReady;
        resolvedOrdinaryOBJReused =
            WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReused;
        resolvedOrdinaryOBJRejectionMask =
            WholeSceneTrace.StrictAffineResolvedOBJRejectionMask;
        if (!resolvedOrdinaryOBJReady)
            return Failure::ResolvedOrdinaryOBJ;
    }

    WholeSceneRecipePreparation = {};
    WholeSceneExecutionTrace = {};
    const bool nativeExactFinalValid = PreparedPresentation.NativeExactFinalValid;
    StrictAffineVisibleBGMask = deferredPlan.AffineBGMask;
    StrictAffineTransformedBGMask = deferredPlan.AffineBGMask;
    StrictAffineIdentityEquivalentBGMask = 0;
    StrictAffineHasAffineOBJ = deferredPlan.HasAffineOBJ;
    StrictAffineHighResolutionGeometryRequired = true;

    BeginWholeScenePresentation();
    PreparedPresentation.NativeExactFinalValid = nativeExactFinalValid;
    WholeSceneTrace.StrictAffineDebugClass =
        StrictAffineDebugProductClass::ProductionEligible;
    WholeSceneTrace.DeferredScanlineStrictAffineEvaluated = true;
    WholeSceneTrace.DeferredScanlineStrictAffineEligible = true;
    WholeSceneTrace.DeferredScanlineStrictAffineReason =
        DeferredScanlineStrictAffineBlockReason::None;
    bool historicalSourcesValid =
        DeferredStrictAffineHistoricalSourceEpochCount != 0 &&
        !DeferredStrictAffineHistoricalSourceEpochOverflow;
    u32 historicalNativeBGMask = 0;
    u32 historicalEnhancedBGMask = 0;
    for (u32 epoch = 0;
         epoch < DeferredStrictAffineHistoricalSourceEpochCount;
         epoch++)
    {
        historicalSourcesValid &=
            DeferredStrictAffineHistoricalSourceEpochs[epoch].Valid;
        historicalNativeBGMask |=
            DeferredStrictAffineHistoricalSourceEpochs[epoch].NativeBGMask;
        historicalEnhancedBGMask |=
            DeferredStrictAffineHistoricalSourceEpochs[epoch].EnhancedBGMask;
    }
    WholeSceneTrace.DeferredStrictAffineHistoricalSourceAttempted =
        DeferredStrictAffineHistoricalSourceEpochCount != 0 ||
        DeferredStrictAffineHistoricalSourceEpochOverflow;
    WholeSceneTrace.DeferredStrictAffineHistoricalSourceValid =
        historicalSourcesValid;
    WholeSceneTrace.DeferredStrictAffineHistoricalSourceUsed =
        deferredPlan.Assessment.HistoricalSourceUsed;
    WholeSceneTrace.DeferredStrictAffineHistoricalSourceYEnd =
        DeferredStrictAffineHistoricalSourceEpochCount != 0
            ? DeferredStrictAffineHistoricalSourceEpochs[
                  DeferredStrictAffineHistoricalSourceEpochCount - 1].YEnd
            : 0;
    WholeSceneTrace.DeferredStrictAffineHistoricalNativeBGMask =
        historicalNativeBGMask;
    WholeSceneTrace.DeferredStrictAffineHistoricalEnhancedBGMask =
        historicalEnhancedBGMask;
    WholeSceneTrace.DeferredStrictAffineRowSourceEpochCount =
        deferredPlan.SourceEpochCount;
    WholeSceneTrace.DeferredStrictAffineFirstSourceTransitionY =
        deferredPlan.FirstSourceTransitionY;
    WholeSceneTrace.DeferredStrictAffineFirstRowSourceGeneration =
        deferredPlan.FirstRowSourceGeneration;
    WholeSceneTrace.DeferredStrictAffineLiveSourceGeneration =
        deferredPlan.LiveSourceGeneration;
    WholeSceneTrace.StrictAffineResolvedOBJRequested =
        deferredPlan.RequiresResolvedOrdinaryOBJ;
    WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReady =
        resolvedOrdinaryOBJReady;
    WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReused =
        resolvedOrdinaryOBJReused;
    WholeSceneTrace.StrictAffineResolvedOBJRejectionMask =
        resolvedOrdinaryOBJRejectionMask;
    WholeSceneTrace.StrictAffineDeferredOrdinaryOBJCandidateRequested =
        deferredPlan.RequiresResolvedOrdinaryOBJ;
    WholeSceneTrace.StrictAffineDeferredOrdinaryOBJCandidateProductReady =
        resolvedOrdinaryOBJReady;
    WholeSceneTrace.StrictAffineSourceEnhancement = sourceEnhancement;
    const bool spline36 = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::Spline36Inline;
    const bool nnedi3 = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources;
    const bool xbrz = sourceEnhancement ==
        StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources;
    const bool cached = IsStrictAffineCachedSource(sourceEnhancement);
    const bool affineOBJSubpixel2x =
        WholeSceneScaleHybridStrictAffineOBJSubpixel2x &&
        (spline36 || cached);
    const bool linearSupersampleCachedSource = cached && UseLinearCachedArtworkRGB(CachedArtworkPlacement::SpriteSupersample2x, xbrz);
    const u32 companionTextBGMask =
        WholeSceneScaleHybridStrictAffineTopTextBG
            ? deferredPlan.TextBGMask
            : 0u;
    u32 enhancedBGMask = 0;
    if (cached)
    {
        enhancedBGMask = PrepareStrictAffineEnhancedBGSources(
            sourceEnhancement,
            sourceModelIndex,
            0,
            true,
            0,
            companionTextBGMask,
            deferredPlan.VisibleBGMask);
    }
    const u32 compositorEnhancedBGMask = enhancedBGMask |
        (spline36 ? companionTextBGMask : 0u);
    const u32 enhancedTextBGMask =
        compositorEnhancedBGMask & companionTextBGMask;

    const bool historicalSourceUsed =
        deferredPlan.Assessment.HistoricalSourceUsed;
    if (historicalSourceUsed)
    {
        WholeSceneTrace.DeferredStrictAffineHistoricalEnhancedBGMask = 0;
        if (DeferredStrictAffineHistoricalSourceEpochOverflow ||
            deferredPlan.Assessment.HistoricalSourceEpochCount !=
                DeferredStrictAffineHistoricalSourceEpochCount)
        {
            return Failure::HistoricalSources;
        }
        for (u32 epochIndex = 0;
             epochIndex < DeferredStrictAffineHistoricalSourceEpochCount;
             epochIndex++)
        {
            const auto& historicalEpoch =
                DeferredStrictAffineHistoricalSourceEpochs[epochIndex];
            if (!historicalEpoch.Valid ||
                historicalEpoch.SpriteGeneration != SpriteSourceGeneration ||
                historicalEpoch.SourceEnhancement != sourceEnhancement ||
                historicalEpoch.SourceModelIndex != sourceModelIndex)
            {
                return Failure::HistoricalSources;
            }
        }
    }

    HistoricalTextBatch batch;
    const bool packed = historicalSourceUsed && cached &&
        sourceEnhancement != StrictAffineSourceEnhancementDecision::NativeCachedAffineSources &&
        enhancedTextBGMask && enhancedTextBGMask == compositorEnhancedBGMask &&
        PrepareHistoricalTextBatch(enhancedTextBGMask, sourceEnhancement, sourceModelIndex, batch);

    bool enhancedOBJReady = false;
    if (cached && deferredPlan.OBJVisible)
    {
        enhancedOBJReady = PrepareStrictAffineEnhancedOBJSources(
            sourceEnhancement,
            sourceModelIndex);
    }

    // With stable OAM, build the same semantic OBJ order as the ordinary strict
    // executor and apply it after the historical/live BG rows have formed one
    // completed OBJ-free base.
    UpdateSemanticAffineOBJRoleContinuity();
    StrictAffineOrderedAssessment =
        BuildStrictAffineOrderedRecipeIntent(0, 192);
    bool deferredOrderedAffineOBJReady =
        StrictAffineOrderedAssessment.PlannedOrderedRequested &&
        StrictAffineOrderedAssessment.OperandPlan.Ready &&
        StrictAffineOrderedAssessment.OrderedRecipe.Ready;
    if (deferredOrderedAffineOBJReady)
    {
        for (std::size_t inputIndex = 1;
             inputIndex <
                 StrictAffineOrderedAssessment.OrderedRecipe.Inputs.size();
             inputIndex++)
        {
            const auto kind = StrictAffineOrderedAssessment.
                OrderedRecipe.Inputs[inputIndex].Kind;
            if (kind != WholeSceneCompositorInputKind::AffineOBJGroup &&
                kind != WholeSceneCompositorInputKind::SemiTransparentOBJ)
            {
                deferredOrderedAffineOBJReady = false;
                break;
            }
        }
    }
    const bool deferredOrderedSubpixel2xRequired =
        deferredOrderedAffineOBJReady &&
        (WholeSceneCompositorRecipePresentationCount(
             StrictAffineOrderedAssessment.OrderedRecipe,
             WholeSceneCompositorPresentationKind::AffineSubpixel2x) != 0 ||
         WholeSceneCompositorRecipePresentationCount(
             StrictAffineOrderedAssessment.OrderedRecipe,
             WholeSceneCompositorPresentationKind::
                 DSSpecialEffectSubpixel2x) != 0);
    if (deferredOrderedSubpixel2xRequired &&
        !EnsureStrictAffineSupersampleTargets(ScreenW * 2, ScreenH * 2))
    {
        deferredOrderedAffineOBJReady = false;
    }
    WholeSceneTrace.StrictAffineOBJOperandPlanRequested =
        StrictAffineOrderedAssessment.PlannedOrderedRequested;
    WholeSceneTrace.StrictAffineOBJOperandPlanRejectionMask =
        StrictAffineOrderedAssessment.OperandPlan.RejectionMask;
    WholeSceneTrace.StrictAffineOBJOperandPlanOperandCount =
        static_cast<u32>(
            StrictAffineOrderedAssessment.OperandPlan.BackToFront.size());
    if (deferredOrderedAffineOBJReady)
    {
        // The deferred native rows already contain the real per-scanline top
        // and underlay owners. Material-alpha and front-BG admission consume
        // their upscaled metadata; do not read whichever prior frame happened
        // to last populate UpscaledMetaTex.
        RenderNativeMetaCoverage(0, 192);
    }
    GLuint compositorOBJTex = OBJLayerTex;
    if (deferredPlan.OBJVisible)
    {
        if (spline36)
            RenderSpritesToLayer(0, 192, 1, true);
        else if (enhancedOBJReady)
            RenderSpritesToLayer(0, 192, 0, true, true);
        else
            RenderSpritesToLayer(0, 192, 0, true, false);

        if (resolvedOrdinaryOBJReady)
        {
            RenderResolvedOBJMerge(OBJLayerTex);
            WholeSceneTrace.StrictAffineResolvedOBJMergeExecuted = true;
            WholeSceneTrace.StrictAffineDeferredOrdinaryOBJCandidateEvaluated =
                true;
            compositorOBJTex = StrictAffineOBJLayerTex;
        }
    }

    // Preserve the selected affine-OBJ presentation used by the ordinary strict
    // executor instead of silently dropping it while the deferred compositor
    // reconstructs per-row BG/effect state. The output-grid bilinear product
    // is the cheaper peer of the localized 2x product and uses the same
    // semantic compositor insertion below.
    bool affineOBJOutputGridPresentationReady = false;
    if (!deferredOrderedAffineOBJReady &&
        deferredPlan.HasAffineOBJ &&
        (spline36 || enhancedOBJReady))
    {
        RenderSpritesToLayer(
            0,
            192,
            spline36 ? 1 : 0,
            true,
            enhancedOBJReady,
            AffinePresentationOBJLayerFB,
            true,
            ScaleFactor,
            false,
            false,
            true,
            3);
        // Preserve the top-winner flags/identity written above, but replace
        // layer 0 with one back-to-front premultiplied normal-affine band.
        // Fractional edges then resolve over lower affine members of the same
        // assembly instead of exposing the scene beneath the entire group.
        RenderSpritesToLayer(
            0,
            192,
            spline36 ? 1 : 0,
            true,
            enhancedOBJReady,
            AffinePresentationOBJLayerFB,
            true,
            ScaleFactor,
            false,
            false,
            true,
            3,
            nullptr,
            true);
        affineOBJOutputGridPresentationReady = true;
    }
    bool affineOBJSubpixelPresentationReady = false;
    bool affineOBJSubpixelPresentationPremultiplied = false;
    if (!deferredOrderedAffineOBJReady &&
        deferredPlan.HasAffineOBJ &&
        affineOBJSubpixel2x &&
        EnsureStrictAffineSupersampleTargets(ScreenW * 2, ScreenH * 2))
    {
        const bool useScalerAlpha = xbrz || nnedi3;
        RenderSpritesToLayer(
            0,
            192,
            spline36 ? 1 : 0,
            true,
            enhancedOBJReady,
            StrictAffineSupersamplePresentationOBJLayerFB,
            true,
            ScaleFactor * 2,
            linearSupersampleCachedSource,
            false,
            true,
            ChooseAffineOBJSubpixelCoverageMode(useScalerAlpha));
        u32 assemblyMask[4] = {~0u, ~0u, ~0u, ~0u};
        int assembledSlots[128];
        const bool assembled = WholeSceneScaleHybridStrictAffineOpaqueAssemblies &&
            enhancedOBJReady &&
            PrepareOpaqueOBJAssemblies(assemblyMask, assembledSlots, 0, 192);
        // Keep the depth-selected flags, OAM identity and priority in layers
        // 1/2, but replace layer 0 with one back-to-front premultiplied union
        // of supported normal affine OBJ. Shared OAM boundaries then remain
        // covered while the four subpixels still resolve the real semantic
        // underlay and effects independently.
        RenderSpritesToLayer(
            0,
            192,
            spline36 ? 1 : 0,
            true,
            enhancedOBJReady,
            StrictAffineSupersamplePresentationOBJLayerFB,
            true,
            ScaleFactor * 2,
            linearSupersampleCachedSource,
            false,
            true,
            ChooseAffineOBJSubpixelCoverageMode(useScalerAlpha),
            assembled ? assemblyMask : nullptr,
            true,
            assembled ? assembledSlots : nullptr);
        affineOBJSubpixelPresentationReady = true;
        affineOBJSubpixelPresentationPremultiplied = true;
    }
    WholeSceneExecutionTrace.StrictAffineProductAssessment.
        AffineOBJSubpixel2xReady = affineOBJSubpixelPresentationReady;

    const bool bilinearAffineBGPresentation =
        (spline36 || cached);
    // All versions use one shader and the same frame state. Window, layer,
    // and blend changes still come from the original per-scanline records.
    const bool sharedUniforms = historicalSourceUsed && !deferredOrderedAffineOBJReady &&
        !BitmapRowRendering && !EndpointScanlinesBound;
    if (sharedUniforms)
    {
        if (packed)
        {
            auto rows = ScanlineConfig;
            const int start = DeferredStrictAffineHistoricalSourceEpochs[batch.First].YStart;
            for (int j = 0; j < batch.Count; ++j)
                rows.uScanline[start + j].BGOffset[batch.Layer][1] =
                    TextBGHistory::Centre(j);
            glBindBuffer(GL_UNIFORM_BUFFER, ScanlineConfigUBO);
            glBufferData(GL_UNIFORM_BUFFER, sizeof(rows), &rows, GL_STREAM_DRAW);
        }
        else
            UploadCompositorScanlines(0, 192);
        UpdateCompositorConfig(0, 192);
    }

    auto renderBand = [&](int ystart,
                          int yend,
                          const GLuint* bgOverride,
                          const GLuint* bgMetaOverride,
                          const GLuint* enhancedBGOverride)
    {
        const GLuint deferredPresentationTex =
            deferredOrderedAffineOBJReady
                ? 0
                : (affineOBJSubpixelPresentationReady
                       ? StrictAffineSupersamplePresentationOBJLayerTex
                       : (affineOBJOutputGridPresentationReady
                              ? AffinePresentationOBJLayerTex : 0));
        RenderCompositorPass(StrictAffineCandidateFB,
                             compositorOBJTex,
                             ScreenW,
                             ScreenH,
                             ystart,
                             yend,
                             ScaleFactor,
                             spline36 ? 1 : 0,
                             spline36 && WholeSceneScaleNoWrapFilterTaps,
                             false,
                             WholeSceneScaleDebugTint,
                             0,
                             0,
                             deferredOrderedAffineOBJReady,
                             false,
                             0,
                             0,
                             spline36,
                             compositorEnhancedBGMask,
                             resolvedOrdinaryOBJReady ||
                                 (xbrz && enhancedOBJReady),
                             false,
                             bilinearAffineBGPresentation,
                             0,
                             enhancedTextBGMask,
                             deferredPresentationTex,
                             false,
                             0,
                             true,
                             enhancedTextBGMask,
                             bgOverride,
                             bgMetaOverride,
                             enhancedBGOverride,
                             affineOBJOutputGridPresentationReady ||
                                 affineOBJSubpixelPresentationPremultiplied,
                             resolvedOrdinaryOBJReady && !deferredOrderedAffineOBJReady, enhancedOBJReady, sharedUniforms);
    };

    if (historicalSourceUsed)
    {
        int liveYStart = 0;
        for (u32 epochIndex = 0;
             epochIndex < DeferredStrictAffineHistoricalSourceEpochCount;
             epochIndex++)
        {
            const auto& historicalEpoch =
                DeferredStrictAffineHistoricalSourceEpochs[epochIndex];
            if (packed && sharedUniforms && epochIndex == batch.First)
            {
                GLuint color[4] {}, meta[4] {}, enhanced[4] {};
                color[batch.Layer] = HistoricalTextStripTex[0];
                meta[batch.Layer] = HistoricalTextStripTex[1];
                enhanced[batch.Layer] =
                    DeferredStrictAffineHistoricalEnhancedBGLayerTex[CachedHistoricalEpochs][batch.Layer];
                liveYStart = historicalEpoch.YStart + batch.Count;
                renderBand(historicalEpoch.YStart, liveYStart, color, meta, enhanced);
                for (int j = 0; j < batch.Count; ++j)
                    WholeSceneTrace.DeferredStrictAffineHistoricalEnhancedBGMask |=
                        DeferredStrictAffineHistoricalSourceEpochs[epochIndex + j].NativeBGMask;
                epochIndex += batch.Count - 1;
                continue;
            }
            const int enhancedSlot = std::min(static_cast<int>(epochIndex), CachedHistoricalEpochs);
            u32 scratchMask = 0;
            u32& enhancedMask = epochIndex < CachedHistoricalEpochs
                ? DeferredStrictAffineHistoricalSourceEpochs[epochIndex].EnhancedBGMask
                : scratchMask;
            if (cached && !PrepareDeferredStrictAffineHistoricalEnhancedBGs(
                    epochIndex, enhancedSlot, enhancedMask, compositorEnhancedBGMask,
                    sourceEnhancement, sourceModelIndex))
                return Failure::HistoricalSources;
            WholeSceneTrace.DeferredStrictAffineHistoricalEnhancedBGMask |= enhancedMask;
            GLuint historicalBGOverride[4] = {};
            GLuint historicalBGMetaOverride[4] = {};
            GLuint historicalEnhancedBGOverride[4] = {};
            for (int layer = 0; layer < 4; layer++)
            {
                const u32 layerBit = 1u << layer;
                if ((historicalEpoch.NativeBGMask & layerBit) != 0)
                {
                    historicalBGOverride[layer] =
                        DeferredStrictAffineHistoricalBGLayerTex
                            [epochIndex][layer];
                    historicalBGMetaOverride[layer] =
                        DeferredStrictAffineHistoricalBGLayerMetaTex
                            [epochIndex][layer];
                }
                if ((enhancedMask & layerBit) != 0)
                {
                    historicalEnhancedBGOverride[layer] =
                        DeferredStrictAffineHistoricalEnhancedBGLayerTex
                            [enhancedSlot][layer];
                }
            }
            renderBand(historicalEpoch.YStart,
                       historicalEpoch.YEnd,
                       historicalBGOverride,
                       historicalBGMetaOverride,
                       historicalEnhancedBGOverride);
            liveYStart = historicalEpoch.YEnd;
        }
        renderBand(liveYStart, 192, nullptr, nullptr, nullptr);
    }
    else
    {
        renderBand(0, 192, nullptr, nullptr, nullptr);
    }

    if (deferredOrderedAffineOBJReady)
    {
        const OrderedOBJPresentationPolicy orderedPolicy =
            BuildOrderedOBJPresentationPolicy(sourceEnhancement,
                                              enhancedOBJReady,
                                              false);
        const GLuint orderedResult = RenderOrderedOBJPresentationRecipe(
            StrictAffineOrderedAssessment.OrderedRecipe,
            0,
            0,
            192,
            orderedPolicy);
        if (!orderedResult ||
            !CopyOrderedOBJPresentationResult(orderedResult,
                                              StrictAffineCandidateTex,
                                              0,
                                              192))
        {
            return Failure::OrderedPresentation;
        }
        WholeSceneExecutionTrace.StrictAffineProductAssessment.
            OrderedOperandsReady = true;
        WholeSceneExecutionTrace.StrictAffineProductAssessment.
            AffineOBJSubpixel2xReady = deferredOrderedSubpixel2xRequired;
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, StrictAffineCandidateFB);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, OutputFB);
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

    RecordWholeScenePresentation(WholeSceneRenderPath::StrictAffineHighRes,
                                0,
                                192,
                                true,
                                false,
                                false,
                                Parent.Display3DTexture());
    WholeSceneTrace.StrictAffineCandidateValid = true;
    return Failure::None;
}

void GLRenderer2D::RenderScreenWholeScene(int ystart, int yend)
{
    // Step 4 makes the admitted OutputPlan path authoritative. The legacy
    // scale decision is still recorded as the initial candidate and reason,
    // but it is not recomputed after capability admission.
    switch (WholeScenePlan.SelectedPath)
    {
    case WholeSceneRenderPath::HighResCompositor:
        RenderScreenWholeSceneHighRes(ystart, yend);
        break;
    case WholeSceneRenderPath::StrictAffineHighRes:
        RenderScreenWholeSceneStrictAffineHighRes(ystart, yend);
        break;
    case WholeSceneRenderPath::SourceACaptureReplacement:
        // Capture-backed representations are dispatched through the typed
        // execution decision before reaching this ordinary renderer switch.
        break;
    case WholeSceneRenderPath::CaptureBackedHandoff:
    case WholeSceneRenderPath::CaptureEpochOverlay:
        // Capture-backed representations use the dedicated pre-dispatch
        // execution kind and cannot reach this selected-representation path.
        break;
    case WholeSceneRenderPath::OverlayOperatorUpscale:
    case WholeSceneRenderPath::ConservativeHybridUpscale:
        RenderScreenWholeSceneOverlayOperator(ystart, yend);
        break;
    case WholeSceneRenderPath::FinalNativeUpscale:
        RenderScreenWholeSceneFinalUpscale(
            ystart,
            yend,
            WholeScenePlan.ScaleReason ==
                WholeSceneScaleDecisionReason::HybridFragmentationFinalUpscale);
        break;
    case WholeSceneRenderPath::LegacyNativeUpscale:
        RenderScreenWholeSceneLegacy(ystart, yend);
        break;
    case WholeSceneRenderPath::NativeExactFloor:
        RenderScreenWholeSceneNativeExactFloor(ystart, yend);
        break;
    case WholeSceneRenderPath::Current:
    case WholeSceneRenderPath::PhysicalFinalPostprocessInput:
    case WholeSceneRenderPath::None:
        break;
    }
}

void GLRenderer2D::ResetStrictAffineGeometryDemand()
{
    GeometryHistory = {};
    StrictAffineVisibleBGMask = 0;
    StrictAffineIdentityEquivalentBGMask = 0;
    StrictAffineTransformedBGMask = 0;
    StrictAffineHasAffineOBJ = false;
    StrictAffineHighResolutionGeometryRequired = true;
}

bool GLRenderer2D::IsStrictAffineBGIdentityEquivalentForRange(
    int layer,
    int ystart,
    int yend) const
{
    if (layer < 2 || layer > 3 || ystart < 0 || yend > 192 ||
        ystart >= yend)
    {
        return false;
    }

    const int rotIndex = layer - 2;
    for (int y = ystart; y < yend; y++)
    {
        const auto& scanline = ScanlineConfig.uScanline[y];
        const auto& matrix = scanline.BGRotscale[rotIndex];
        if (!IsIdentityAffineScanline(static_cast<s16>(matrix[0]), static_cast<s16>(matrix[1]),
                                      static_cast<s16>(matrix[2]), static_cast<s16>(matrix[3]),
                                      scanline.BGOffset[layer][0], scanline.BGOffset[layer][1],
                                      scanline.BGMosaicEnable[layer] != 0))
        {
            return false;
        }
    }

    return true;
}

void GLRenderer2D::UpdateStrictAffineGeometryDemand(int ystart, int yend)
{
    if (ystart != 0 || yend != 192)
        return;

    StrictAffineFrameGeometry frame;
    for (int layer = 2; layer < 4; ++layer)
    {
        const u32 bit = 1u << layer;
        const auto& cfg = LayerConfig.uBGConfig[layer];
        if (!(LayerEnable & bit) || !IsAffineBGSource(cfg.Type))
            continue;
        const bool identity = IsStrictAffineBGIdentityEquivalentForRange(layer, ystart, yend);
        // Keep the ordinary native scaling and movie routes for untransformed bitmaps.
        if (cfg.Type >= 4 && identity)
            continue;
        frame.VisibleBGs |= bit;
        frame.Roles[layer - 2] = {cfg.Size[0], cfg.Size[1], cfg.Type, cfg.PalOffset,
                                  cfg.TileOffset, cfg.MapOffset, cfg.Clamp};
        if (!identity)
            frame.TransformedBGs |= bit;
    }

    if ((LayerEnable & (1u << 4)) != 0 && OBJEnable && NumSprites > 0)
    {
        for (int sprite = 0; sprite < NumSprites; sprite++)
        {
            if (SpriteConfig.uOAM[sprite].Rotscale != static_cast<u32>(-1))
            {
                frame.HasAffineOBJ = true;
                break;
            }
        }
    }

    const auto result = GeometryHistory.Update(frame, StrictAffineTransformedBGMask);
    StrictAffineVisibleBGMask = frame.VisibleBGs;
    StrictAffineIdentityEquivalentBGMask = frame.VisibleBGs & ~frame.TransformedBGs;
    StrictAffineTransformedBGMask = result.TransformedAffineBGMask;
    StrictAffineHasAffineOBJ = frame.HasAffineOBJ;
    StrictAffineHighResolutionGeometryRequired = result.HighResolutionGeometryRequired;
}

StrictAffineHighResEligibilityInputs
GLRenderer2D::BuildStrictAffineHighResEligibilityInputs(
    int ystart,
    int yend,
    u64 requiredChannels) const
{
    StrictAffineHighResEligibilityInputs inputs = {};
    inputs.FeatureEnabled = WholeSceneScaleHybridStrictAffineHighRes;
    inputs.ConservativeHybridMode =
        CompositionMode() ==
        RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    inputs.ScalePathAvailable = CanUseWholeSceneScalePath();
    inputs.OutputScale = ScaleFactor;
    inputs.YStart = ystart;
    inputs.YEnd = yend;
    const u32 displayMode =
        (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    inputs.DisplayModeComposited = displayMode == 1;
    inputs.SnapshotCoherent =
        !WholeSceneFullFrameFinalizerUnsafeFrame &&
        !IsWholeSceneCurrentFragmentationGuardActive() &&
        !IsWholeSceneHybridFragmentationGuardActive();
    inputs.CandidateTargetAvailable =
        StrictAffineCandidateTex != 0 && StrictAffineCandidateFB != 0;
    inputs.HighResolutionGeometryRequired =
        StrictAffineHighResolutionGeometryRequired;

    for (int layer = 0; layer < 4; layer++)
    {
        if ((LayerEnable & (1u << layer)) == 0)
            continue;
        inputs.VisibleLayerMask |= 1u << layer;
        const u32 type = LayerConfig.uBGConfig[layer].Type;
        if (type == 2)
            inputs.TiledAffineBGMask |= 1u << layer;
        else if (type == 3)
            inputs.ExtendedTiledAffineBGMask |= 1u << layer;
        else if ((type == 4 || type == 5) && (StrictAffineVisibleBGMask & (1u << layer)) &&
                 ystart == 0 && yend == 192 && !JoinedTextBGRows && !BitmapRowEnd)
            inputs.BitmapAffineBGMask |= 1u << layer;
        else if (type <= 1)
            inputs.TextTiledBGMask |= 1u << layer;
        else if (type == 6)
            inputs.Direct3DLayerMask |= 1u << layer;
    }
    if ((LayerEnable & (1u << 4)) && OBJEnable && NumSprites > 0)
        inputs.VisibleLayerMask |= 1u << 4;

    inputs.AlphaBlendTarget1Mask = BlendCnt & 0x3Fu;
    inputs.AlphaBlendTarget2Mask = (BlendCnt >> 8) & 0x3Fu;
    inputs.ColorEffectMode = (BlendCnt >> 6) & 0x3u;
    inputs.ColorEffectFactor = std::min<u32>(EVY, 16u);
    inputs.AlphaBlendOrdinaryOBJPrioritySafe = true;
    bool ordinarySpritesOnly = true;
    u32 blendBGRowPriorities=0;
    for(u32 bg=0;bg<4;++bg)blendBGRowPriorities|=(BGCnt[bg]&3u)<<(bg*2u);
    if ((inputs.VisibleLayerMask & (1u << 4)) != 0)
    {
        const u32 visibleTarget1BGs =
            inputs.AlphaBlendTarget1Mask & LayerEnable & 0xFu;
        for (int sprite = 0; sprite < NumSprites; sprite++)
        {
            const auto& source = SpriteConfig.uOAM[sprite];
            const bool ordinary =
                source.Rotscale == static_cast<u32>(-1);
            ordinarySpritesOnly &= ordinary && source.OBJMode == 0 && source.Type < 2 && !source.Mosaic;
            if (source.OBJMode == 1)
            {
                if (ordinary)
                    inputs.HasSemiTransparentOrdinaryOBJ = true;
                else
                    inputs.HasSemiTransparentAffineOBJ = true;
            }
            else if (source.OBJMode == 3)
            {
                // Direct-color bitmap OBJ carries authored material alpha in
                // PalOffset. Keep it distinct from both geometric coverage
                // and mode-1 EVA/EVB so the OBJ-only strict route can resolve
                // the material against its actual semantic underlay.
                if (source.Type == 2)
                {
                    if (ordinary)
                        inputs.HasBitmapOrdinaryOBJ = true;
                    else
                        inputs.HasBitmapAffineOBJ = true;
                }
                else
                {
                    inputs.HasUnsupportedSemiTransparentOBJ = true;
                }
            }

            if (source.OBJMode == 2 ||
                !ordinary)
            {
                continue;
            }

            inputs.HasOrdinaryOBJ = true;
            if(!OBJColorPrioritiesAboveBGs(1u<<source.BGPrio,visibleTarget1BGs,blendBGRowPriorities))
                inputs.AlphaBlendOrdinaryOBJPrioritySafe=false;
        }
    }

    // A single background and the backdrop are sufficient to resolve
    // forced OBJ alpha without flattening another participant into them.
    const u32 backgrounds = inputs.VisibleLayerMask & 0xFu;
    inputs.OrderedAffineOBJMaterialAvailable =
        backgrounds && !(backgrounds & (backgrounds - 1)) &&
        (backgrounds & inputs.AlphaBlendTarget2Mask) &&
        (inputs.TextTiledBGMask == backgrounds ||
         (inputs.Direct3DLayerMask == backgrounds && Parent.OutputTex3D != 0)) &&
        inputs.ColorEffectMode == 0 && !GPU.CaptureEnable;
    inputs.RequiredChannels = requiredChannels;
    const bool live = inputs.Direct3DLayerMask == 1 && !GPU2D.Num && Parent.OutputTex3D;
    const u32 tiled = inputs.TiledAffineBGMask | inputs.ExtendedTiledAffineBGMask;
    if (live)
    {
        inputs.OrderedAffineStack = !GPU.CaptureEnable && !(DispCnt & 0x8000u) && ordinarySpritesOnly &&
            SupportsLiveAffineStack(backgrounds, tiled, inputs.TextTiledBGMask, inputs.HasOrdinaryOBJ, BlendCnt) &&
            (!(DispCnt & 0x6000u) ||
             std::all_of(ScanlineConfig.uScanline + ystart, ScanlineConfig.uScanline + yend,
                 [&](const auto& row) { return WindowPreservesLayers(row.WinRegs, LayerEnable); }));
        return inputs;
    }
    if ((GPU2D.Num || !GPU.CaptureEnable) && (DispCnt & 0xe000u) &&
        !inputs.HasBitmapAffineOBJ && !inputs.HasSemiTransparentAffineOBJ &&
        !inputs.HasUnsupportedSemiTransparentOBJ)
    {
        const bool window = (requiredChannels & static_cast<u64>(WholeSceneOutputChannel::OBJWindow)) != 0;
        bool color = (inputs.VisibleLayerMask & 16u) && (!window ||
            std::any_of(SpriteConfig.uOAM, SpriteConfig.uOAM + NumSprites,
                [](const auto& obj) { return obj.OBJMode != 2; }));
        if (inputs.HasOrdinaryOBJ)
        {
            if (!window || (DispCnt & 0x6000u) ||
                AffineAlpha == RendererSettings::AffineAlphaReconstruction::NativeMask ||
                !std::all_of(ScanlineConfig.uScanline + ystart, ScanlineConfig.uScanline + yend,
                    [&](const auto& row) {
                        return CanFilterOBJWindow(DispCnt, backgrounds, row.WinRegs, row.BlendCnt);
                    }))
                return inputs;
            for (int n = 0; n < NumSprites; ++n)
            {
                const auto& obj = SpriteConfig.uOAM[n];
                if (obj.Mosaic || obj.Type >= 2) return inputs;
                if (obj.OBJMode == 2) continue;
                if (obj.OBJMode != 0 || obj.Rotscale != static_cast<u32>(-1)) return inputs;
                for (int j = 0; j < NumSprites; ++j)
                {
                    const auto& mask = SpriteConfig.uOAM[j];
                    if (mask.OBJMode != 2) continue;
                    auto separate = [&](int k) {
                        return SeparateWindowSpans(obj.Position[k], obj.Position[k] + obj.BoundSize[k],
                            mask.Position[k], mask.Position[k] + mask.BoundSize[k]);
                    };
                    if (!separate(0) && !separate(1)) return inputs;
                }
            }
            color = false;
        }
        const u32 affine = tiled | inputs.BitmapAffineBGMask;
        inputs.OrderedAffineStack = SupportsWindowedAffineStack(backgrounds, affine, inputs.TextTiledBGMask,
            DispCnt & 0x6000u, window, color);
        if (inputs.OrderedAffineStack && affine)
        {
            const int bg = (affine & 4u) ? 2 : 3;
            for (int line = ystart + 1; line < yend; ++line)
            {
                const auto& before = ScanlineConfig.uScanline[line-1];
                const auto& from = before.BGOffset[bg];
                const auto& to = ScanlineConfig.uScanline[line].BGOffset[bg];
                const auto& m = before.BGRotscale[bg-2];
                if (DiscontinuousWindowStep(from[0], from[1], to[0], to[1], m[1], m[3]))
                {
                    inputs.OrderedAffineStack = false;
                    break;
                }
            }
        }
    }
    return inputs;
}

WholeSceneScaleCandidateInputs GLRenderer2D::BuildWholeSceneScaleCandidateInputs(
    int ystart,
    int yend,
    const WholeSceneCaptureBackedPlan& capturePlan,
    u64 requiredChannels) const
{
    WholeSceneScaleCandidateInputs inputs = {};
    inputs.ConservativeHybridMode =
        CompositionMode() ==
        RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    inputs.HighResCompositorAvailable = CanUseWholeSceneHighResPath();
    const StrictAffineHighResEligibilityInputs strictAffineInputs =
        BuildStrictAffineHighResEligibilityInputs(
            ystart,
            yend,
            requiredChannels);
    inputs.StrictAffineBlockReason =
        ChooseStrictAffineHighResBlockReason(strictAffineInputs);
    // Batching must not turn a split frame into a draw using only the
    // last sprite table. The deferred finalizer can replay OAM bands for
    // local patches and otherwise keeps the completed sprite rows.
    const bool joinedSpriteBands = JoinedTextBGRows && OBJEnable && (LayerEnable & 16u) &&
        (SpriteBandCount || SpriteBandsInvalid);
    if ((WholeSceneBatchedBlend || joinedSpriteBands) &&
        (inputs.StrictAffineBlockReason == StrictAffineHighResBlockReason::None ||
         inputs.StrictAffineBlockReason == StrictAffineHighResBlockReason::HighResolutionGeometryNotRequired))
        inputs.StrictAffineBlockReason = StrictAffineHighResBlockReason::IncompleteRange;
    inputs.StrictAffineHighResAvailable =
        inputs.StrictAffineBlockReason == StrictAffineHighResBlockReason::None;
    // Identity geometry says nothing about the resolution of the source.
    // A retained full-resolution capture must not enter the native scaler.
    const bool mixedCapture = inputs.ConservativeHybridMode &&
        CanUseWholeSceneMixedSourceACaptureBGPath();
    const bool mixedMainCapture = mixedCapture && !GPU2D.Num && ystart == 0 && yend == 192;
    if (mixedMainCapture)
    {
        const auto mask = VisibleSourceAOnlyFullDisplayCaptureBGLayerMask();
        inputs.SourceACaptureWindowMask = mask == 4u || mask == 8u;
    }
    inputs.IdentityEquivalentAffineWholeSceneAvailable =
        !mixedMainCapture &&
        inputs.StrictAffineBlockReason ==
            StrictAffineHighResBlockReason::
                HighResolutionGeometryNotRequired &&
        StrictAffineVisibleBGMask != 0 &&
        StrictAffineVisibleBGMask == StrictAffineIdentityEquivalentBGMask;
    inputs.SourceACaptureReplacementAvailable =
        (mixedCapture ||
         CanUseWholeSceneMixedCaptureBackedOBJOverlayPath() ||
         CanUseWholeSceneCaptureOnlyHighResPath(ystart, yend));
    inputs.OverlayOperatorAvailable = CanUseWholeSceneOverlayOperatorPath();
    inputs.FinalNativeAvailable = CanUseWholeSceneFinalUpscalePath();
    inputs.HybridFragmentationGuardActive =
        inputs.ConservativeHybridMode &&
        IsWholeSceneHybridFragmentationGuardActive();
    inputs.CapturePlan = capturePlan;
    return inputs;
}

GLRenderer2D::WholeSceneCaptureBackedPlan GLRenderer2D::ChooseWholeSceneCaptureBackedPlan(int ystart, int yend) const
{
    int captureEpochOverlayRouteSlot = -1;
    const bool captureEpochOverlayAvailable =
        CanUseCaptureEpochBackgroundForLiveOverlay(ystart, yend, captureEpochOverlayRouteSlot);

    if (!captureEpochOverlayAvailable &&
        CanUseWholeSceneScalePath() &&
        CanUseWholeSceneOverlayOperatorPath() &&
        ShouldUseWholeSceneCaptureBackedHandoffForRange(ystart, yend))
    {
        return MakeWholeSceneCaptureBackedHandoffPlan();
    }

    if (WholeSceneScaleRequested &&
        (WholeSceneScaleState == WholeSceneScaleEligibility::CaptureBackedBG ||
         WholeSceneScaleState == WholeSceneScaleEligibility::CaptureBackedOBJ) &&
        CanUseWholeSceneCaptureOnlyHighResPath(ystart, yend))
    {
        WholeSceneCaptureBackedPlan plan = MakeWholeSceneSourceACaptureReplacementPlan();
        if (CanUseSourceABackgroundCurrentOverlayPath() ||
            CanUseSourceAExactFullProductBridgePath(ystart, yend))
        {
            plan.Stage = WholeSceneCaptureBackedPlanStage::BeforeGeneralFallbacks;
        }
        return plan;
    }

    if (captureEpochOverlayAvailable)
    {
        WholeSceneCaptureBackedPlan plan =
            MakeWholeSceneCaptureEpochOverlayPlan(captureEpochOverlayRouteSlot);
        const auto& epoch =
            Parent.ActiveCaptureBackgroundEpoch[captureEpochOverlayRouteSlot];
        const u32 currentPresentationHash = CapturePresentationHash();
        const u32 captureRequest = Parent.CaptureCnt;
        CaptureEpochOverlayCurrentInputs currentInputs = {};
        currentInputs.CurrentSource3DSerial = Parent.Output3DSerial;
        currentInputs.CurrentSource3DSceneHash = Parent.Output3DSceneHash;
        currentInputs.CurrentPresentationHash = currentPresentationHash;
        currentInputs.EpochCaptureBank = epoch.CaptureBank;
        currentInputs.EpochSource3DSerial = epoch.Source3DSerial;
        currentInputs.EpochSource3DSceneHash = epoch.Source3DSceneHash;
        currentInputs.CaptureRequestConsumesCurrentComposite =
            !GPU2D.Num &&
            (captureRequest & (1u << 31)) &&
            DisplayCaptureLayout::IsFullCompositeAOnly(captureRequest);
        currentInputs.CaptureRequestBank = (captureRequest >> 16) & 0x3u;
        const CaptureEpochOverlayCurrentPlan currentPlan =
            MakeCaptureEpochOverlayCurrentPlan(currentInputs);

        const bool captureUsesSourceB = DisplayCaptureLayout::DecodeSources(captureRequest).UsesB();
        const bool captureConsumesSelectedPresentation =
            GPU.CaptureEnable &&
            (captureRequest & (1u << 31)) &&
            ((captureRequest >> 24) & 0x1u) == 0;

        auto& evidence = plan.Evidence;
        evidence.Available = true;
        evidence.ContentProven =
            currentPlan.Source3DSerial != 0 &&
            currentPlan.Source3DSceneHash != 0;
        // This producer owns the current engine color-effect phase and emits
        // Output2D before master brightness. Pixel-operation capability stays
        // in the independent channel partition; this proves only phase.
        evidence.PresentationProven = currentPlan.PresentationHash != 0;
        evidence.ProductRef.Kind = CaptureProductKindForBackgroundSource(
            SourceABackgroundSource::ParentOutputTex3D);
        evidence.ProductRef.BackgroundSource =
            SourceABackgroundSource::ParentOutputTex3D;
        evidence.ProductRef.RouteSlot = captureEpochOverlayRouteSlot;
        evidence.ProductRef.CaptureBank = currentPlan.CanPublishRouteProduct
            ? currentPlan.CaptureBank
            : epoch.CaptureBank;
        // The epoch authorizes this live producer, but the selected pixels are
        // current Output3D rather than an exact historical event product.
        evidence.ProductRef.CaptureEventSerial = 0;
        evidence.ProductRef.BackgroundEpochSerial =
            currentPlan.BackgroundEpochSerial;
        evidence.ProductRef.CapturePresentationHash =
            currentPlan.PresentationHash;
        evidence.ProductRef.CurrentPresentationHash =
            currentPresentationHash;
        evidence.ProofKind = CaptureProofKindForBackgroundSource(
            SourceABackgroundSource::ParentOutputTex3D);
        evidence.AuthorizationProofKind =
            WholeSceneCaptureProofKind::ActiveBackgroundEpoch;
        evidence.AuthorizationEpochSerial = epoch.Serial;
        evidence.AuthorizationCaptureBank = epoch.CaptureBank;
        evidence.AuthorizationPresentationHash = epoch.SourcePresentationHash;
        evidence.Source3DSerial = currentPlan.Source3DSerial;
        evidence.Source3DSceneHash = currentPlan.Source3DSceneHash;
        evidence.SourceKind = static_cast<u32>(epoch.SourceKind);
        evidence.ProductMask = epoch.ProductMask;
        evidence.OutputEffectOwner =
            WholeSceneCaptureEffectOwner::CurrentEngineColorEffect;
        evidence.OutputEffectState =
            static_cast<u32>(BlendCnt) |
            (static_cast<u32>(EVA) << 16) |
            (static_cast<u32>(EVB) << 21) |
            (static_cast<u32>(EVY) << 26);
        evidence.OutputPreMaster = true;
        evidence.CaptureCnt = captureRequest;
        evidence.CaptureConsumesSelectedPresentation =
            captureConsumesSelectedPresentation;
        evidence.CaptureUsesSourceB = captureUsesSourceB;
        evidence.CaptureInputProven =
            captureConsumesSelectedPresentation && !captureUsesSourceB;
        evidence.CanPublishRouteProduct = currentPlan.CanPublishRouteProduct;
        return plan;
    }

    return {};
}

WholeScenePathDecisionInputs GLRenderer2D::BuildWholeScenePathDecisionInputs(
    int ystart,
    int yend) const
{
    WholeScenePathDecisionInputs inputs = {};
    inputs.CapturePlan = ChooseWholeSceneCaptureBackedPlan(ystart, yend);
    inputs.CanUseScalePath = CanUseWholeSceneScalePath();
    // Reject an already incompatible native-product epoch before deferring
    // more sections. A partial display pass can consume them before VBlank.
    // Use the current compositor fallback here; keep split-legacy eligibility
    // unchanged so this does not add repeated per-section upscaling.
    const bool rowOwnedDeferredFinalizer =
        CanUseWholeSceneRowOwnedDeferredFinalizerPath() &&
        CanDeferWholeSceneNativeProductEpoch(
            NativeProducts.State().EpochValid,
            NativeProducts.State().EpochInvalidReason);
    inputs.CurrentFallbackAvailable =
        inputs.CanUseScalePath &&
        ((WholeSceneFullFrameFinalizerUnsafeFrame &&
          !rowOwnedDeferredFinalizer) ||
         IsWholeSceneCurrentFragmentationGuardActive());
    inputs.PhysicalFinalPostprocessNativeInputAvailable =
        CanUsePhysicalFinalPostprocessNativeInputPath();
    inputs.HybridPresentationGuardActive =
        IsWholeSceneHybridPresentationGuardActive(ystart, yend);
    inputs.SplitLegacyFallbackAvailable = CanUseWholeSceneSplitLegacyFallbackPath();
    return inputs;
}

bool GLRenderer2D::HasActiveOBJWindowParticipant() const
{
    bool participant = false;
    for (int sprite = 0; sprite < NumSprites; sprite++)
    {
        if (SpriteConfig.uOAM[sprite].OBJMode == 2)
        {
            participant = true;
            break;
        }
    }
    return HasStrictAffineActiveOBJWindow(
        (DispCnt & (1u << 15)) != 0,
        (LayerEnable & (1u << 4)) != 0 && OBJEnable,
        participant);
}

u64 GLRenderer2D::BuildWholeSceneRequiredChannelMask(int ystart, int yend) const
{
    WholeSceneRequiredChannelFacts facts;
    facts.YStart = ystart;
    facts.YEnd = yend;
    facts.MainEngine = GPU2D.Num == 0;
    facts.CaptureEnabled = GPU.CaptureEnable;
    facts.CaptureCnt = Parent.CaptureCnt;
    facts.DisplayMode = (DispCnt >> 16) & (facts.MainEngine ? 0x3u : 0x1u);
    facts.WindowsEnabled = (DispCnt & ((1u << 13) | (1u << 14))) != 0;
    facts.ActiveOBJWindow = HasActiveOBJWindowParticipant();
    facts.BlendCnt = BlendCnt;
    facts.EVY = EVY;
    facts.MasterBrightness = facts.MainEngine
        ? Parent.MasterBrightnessA : Parent.MasterBrightnessB;

    using BG = WholeSceneBackgroundGeometry;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((LayerEnable & (1u << layer)) == 0)
            continue;

        const u32 type = LayerConfig.uBGConfig[layer].Type;
        auto& background = facts.Backgrounds[layer];
        background.Geometry = type == 6 ? BG::Direct3D
            : (type <= 1 ? BG::Text : BG::Affine);
        background.Paletted = type <= 4;
        background.Mosaic = (BGCnt[layer] & (1u << 6)) != 0 &&
            GPU2D.BGMosaicSize[0] > 0;
    }

    facts.OBJVisible = (LayerEnable & (1u << 4)) && OBJEnable && NumSprites > 0;
    if (facts.OBJVisible)
    {
        facts.OBJMosaic = SpriteUseMosaic;
        for (int i = 0; i < NumSprites; i++)
        {
            const auto& sprite = SpriteConfig.uOAM[i];
            facts.AffineOBJ |= sprite.Rotscale != static_cast<u32>(-1);
            facts.SemiTransparentOBJ |= sprite.OBJMode == 1 || sprite.OBJMode == 3;
            facts.PalettedOBJ |= sprite.Type <= 1;
        }
    }
    return RequiredWholeSceneOutputChannels(facts);
}

u64 GLRenderer2D::BuildWholeSceneRepresentationSourceGeneration() const
{
    constexpr u64 offset = 1469598103934665603ull;
    constexpr u64 prime = 1099511628211ull;
    u64 hash = offset;
    auto mix = [&](u64 value)
    {
        for (int byte = 0; byte < 8; byte++)
        {
            hash ^= value & 0xFFu;
            hash *= prime;
            value >>= 8;
        }
    };
    for (u64 generation : BGLayerSourceGeneration)
        mix(generation);
    mix(SpriteSourceGeneration);
    return hash == 0 ? 1 : hash;
}

u64 GLRenderer2D::BuildWholeSceneRowSourceGeneration(
    int y,
    const u64* bgSourceGenerations,
    u64 objSourceGeneration) const
{
    if (y < 0 || y >= 192)
        return 0;

    constexpr u64 offset = 1469598103934665603ull;
    constexpr u64 prime = 1099511628211ull;
    u64 hash = offset;
    auto mix = [&](u64 value)
    {
        for (int byte = 0; byte < 8; byte++)
        {
            hash ^= value & 0xFFu;
            hash *= prime;
            value >>= 8;
        }
    };

    const auto& row = ScanlineConfig.uScanline[y];
    const u64* generations = bgSourceGenerations ? bgSourceGenerations :
        (BitmapRowRendering && y < BitmapRowEnd ? BitmapRowGenerations[y] : BGLayerSourceGeneration);
    for (int layer = 0; layer < 4; layer++)
    {
        // Direct3D and capture-backed layers do not consume BGLayerTex. The
        // deferred strict path independently rejects capture-backed row state.
        if (row.BGPrio[layer] == 0xFFFFFFFFu ||
            LayerConfig.uBGConfig[layer].Type >= 6)
            continue;
        mix(static_cast<u64>(layer + 1));
        mix(generations[layer]);
    }

    bool rowHasDrawableOBJ = false;
    if (row.EnableOBJ)
    {
        for (int sprite = 0; sprite < NumSprites; sprite++)
        {
            const auto& source = SpriteConfig.uOAM[sprite];
            if (source.OBJMode == 2)
                continue;
            const int ypos = static_cast<s32>(source.Position[1]);
            const int height = static_cast<int>(source.BoundSize[1]);
            const bool directCoverage =
                ypos < y + 1 && ypos + height > y;
            const int wrappedY = ypos & 0xFF;
            const bool wrappedCoverage =
                wrappedY < y + 1 && wrappedY + height > y;
            if (directCoverage || wrappedCoverage)
            {
                rowHasDrawableOBJ = true;
                break;
            }
        }
    }
    if (rowHasDrawableOBJ)
    {
        mix(5);
        mix(objSourceGeneration != 0
                ? objSourceGeneration : SpriteSourceGeneration);
    }
    return hash == 0 ? 1 : hash;
}

u64 GLRenderer2D::BuildWholeSceneRowEpochIdentity(
    int ystart,
    int yend) const
{
    if (ystart < 0 || yend <= ystart || yend > 192)
        return 0;

    constexpr u64 offset = 1469598103934665603ull;
    constexpr u64 prime = 1099511628211ull;
    u64 hash = offset;
    auto mix = [&](u64 value)
    {
        for (int byte = 0; byte < 8; byte++)
        {
            hash ^= value & 0xFFu;
            hash *= prime;
            value >>= 8;
        }
    };

    mix(static_cast<u64>(ystart));
    mix(static_cast<u64>(yend));
    mix(DispCnt);
    mix(LayerEnable);
    mix(OBJEnable);
    mix(BlendCnt);
    mix(EVA);
    mix(EVB);
    mix(EVY);
    mix(GPU2D.Num ? Parent.MasterBrightnessB : Parent.MasterBrightnessA);
    for (int layer = 0; layer < 4; layer++)
        mix(BGCnt[layer]);

    // Hash the semantic state consumed by the scanline compositor, not just
    // the register snapshot at the end of the range. Natural coordinate
    // progression is intentionally included: the identity describes this
    // exact ordered row epoch and therefore cannot be reused for another
    // range whose window, mosaic, affine or backdrop history differs.
    for (int y = ystart; y < yend; y++)
    {
        const auto& row = ScanlineConfig.uScanline[y];
        for (int layer = 0; layer < 4; layer++)
        {
            for (int component = 0; component < 4; component++)
                mix(static_cast<u32>(row.BGOffset[layer][component]));
        }
        for (int affine = 0; affine < 2; affine++)
        {
            for (int component = 0; component < 4; component++)
                mix(static_cast<u32>(row.BGRotscale[affine][component]));
        }
        mix(row.BackColor);
        mix(row.WinRegs);
        mix(row.WinMask);
        for (int component = 0; component < 4; component++)
            mix(static_cast<u32>(row.WinPos[component]));
        for (int layer = 0; layer < 4; layer++)
            mix(row.BGMosaicEnable[layer]);
        for (int component = 0; component < 4; component++)
            mix(static_cast<u32>(row.MosaicSize[component]));
        for (int layer = 0; layer < 4; layer++)
            mix(row.BGPrio[layer]);
        mix(row.EnableOBJ);
        mix(row.Enable3D);
        mix(row.BlendCnt);
        mix(row.BlendEffect);
        for (int component = 0; component < 4; component++)
            mix(row.BlendCoef[component]);
        mix(static_cast<u32>(SpriteScanlineConfig.uMosaicLine[y]));
    }

    return hash == 0 ? 1 : hash;
}

u64 GLRenderer2D::StrictAffinePlanRowEpochIdentity(int ystart, int yend) const
{
    // The strict recipes consume the same immutable rows as the active plan.
    // Execution can expand a partial plan to the full screen. Only the original
    // product bounds describe the rows hashed when the plan was built.
    const auto& product = WholeScenePlan.SelectedRepresentationProduct;
    if (WholeScenePlan.Valid && WholeScenePlan.SelectedPath == WholeSceneRenderPath::StrictAffineHighRes &&
        product.Valid && product.RowEpochIdentity != 0 &&
        product.ValidYStart == ystart && product.ValidYEnd == yend)
        return product.RowEpochIdentity;

    return BuildWholeSceneRowEpochIdentity(ystart, yend);
}

WholeSceneCompositorRecipe
GLRenderer2D::BuildStrictAffineSemanticRecipeIntent(
    int ystart,
    int yend,
    bool includeOBJ,
    bool strictPathSelectedOverride) const
{
    WholeSceneStrictAffineRecipeFacts facts;
    facts.YStart = ystart;
    facts.YEnd = yend;
    facts.OutputScale = ScaleFactor;
    facts.RowEpochIdentity = strictPathSelectedOverride
        ? BuildWholeSceneRowEpochIdentity(ystart, yend)
        : StrictAffinePlanRowEpochIdentity(ystart, yend);
    facts.LayerEnable = LayerEnable;
    facts.BlendCnt = BlendCnt;
    facts.TopTextBGEnabled = WholeSceneScaleHybridStrictAffineTopTextBG;
    facts.SourceEnhancement = CurrentStrictAffineSourceEnhancementDecision(strictPathSelectedOverride);
    facts.OrdinaryScaling = CurrentStrictAffineOrdinaryScalingDecision(strictPathSelectedOverride);
    facts.Eligibility = BuildStrictAffineHighResEligibilityInputs(
        ystart, yend, WholeScenePlan.RequiredChannels);
    facts.EffectState = WholeScenePlan.CompositorEffectState;

    for (int layer = 0; layer < 4; layer++)
    {
        const u32 layerBit = 1u << layer;
        if ((LayerEnable & layerBit) == 0)
            continue;

        const int type = LayerConfig.uBGConfig[layer].Type;
        if (type == 6)
            facts.Direct3DBGMask |= layerBit;
        if (IsAffineBGSource(type))
            facts.AffineBGMask |= layerBit;
        if (type == 0 || type == 1)
            facts.TextBGMask |= layerBit;
        facts.BGSourceGeneration[layer] = BGLayerSourceGeneration[layer];
    }

    facts.OBJEnabled = includeOBJ &&
        (LayerEnable & (1u << 4)) && OBJEnable && NumSprites > 0;
    if (facts.OBJEnabled)
    {
        for (int sprite = 0; sprite < NumSprites; sprite++)
        {
            const auto& source = SpriteConfig.uOAM[sprite];
            facts.HasOrdinaryOBJ |=
                source.OBJMode != 2 && source.Rotscale == static_cast<u32>(-1);
        }
    }
    facts.ActiveOBJWindow = HasActiveOBJWindowParticipant();
    facts.OBJSourceGeneration = SpriteSourceGeneration;
    return CoordinateStrictAffineSemanticRecipe(facts);
}

StrictAffineOrderedRecipeIntent
GLRenderer2D::BuildStrictAffineOrderedRecipeIntent(
    int ystart,
    int yend,
    bool strictPathSelectedOverride,
    bool allowNoopBrightness) const
{
    auto semanticBase = BuildStrictAffineSemanticRecipeIntent(
        ystart, yend, false, strictPathSelectedOverride);

    WholeSceneOrderedOBJRecipeFacts facts;
    facts.YStart = ystart;
    facts.YEnd = yend;
    facts.OutputScale = ScaleFactor;
    facts.LayerEnable = LayerEnable;
    facts.DispCnt = DispCnt;
    facts.BlendCnt = BlendCnt;
    facts.EVY = EVY;
    facts.OBJSourceGeneration = SpriteSourceGeneration;
    facts.EffectState = WholeScenePlan.CompositorEffectState;
    facts.SourceEnhancement = CurrentStrictAffineSourceEnhancementDecision(strictPathSelectedOverride);
    facts.OrdinaryScaling = CurrentStrictAffineOrdinaryScalingDecision(strictPathSelectedOverride);
    facts.StrictPathSelectedOverride = strictPathSelectedOverride;
    facts.AllowNoopBrightness = allowNoopBrightness;
    facts.OBJSubpixel2xEnabled = WholeSceneScaleHybridStrictAffineOBJSubpixel2x;
    facts.OBJVisible = (LayerEnable & (1u << 4)) && OBJEnable && NumSprites > 0;
    if (facts.OBJVisible)
    {
        for (int sprite = 0; sprite < NumSprites; sprite++)
        {
            const auto& source = SpriteConfig.uOAM[sprite];
            const bool affine = source.Rotscale != static_cast<u32>(-1);
            if (source.OBJMode != 2 && !affine)
            {
                facts.HasOrdinaryOBJ = true;
                facts.HasSpecialOrdinaryOBJ |= source.OBJMode != 0;
                facts.HasUnmergeableOrdinaryOBJ |= source.Type >= 2 || source.Mosaic;
            }
            const bool ordinaryEquivalent = IsOrdinaryEquivalentAffineSprite(sprite);
            facts.HasOrdinaryEquivalentAffineOBJ |= ordinaryEquivalent;
            facts.HasTransformedAffineOBJ |= source.OBJMode != 2 && affine && !ordinaryEquivalent;
            facts.HasSemiTransparentAffineOBJ |= source.OBJMode == 1 && affine;
        }
    }
    facts.HasSemanticAffineOBJ = facts.HasTransformedAffineOBJ ||
        SemanticAffineOBJRoles.Mask[0] != 0 || SemanticAffineOBJRoles.Mask[1] != 0;
    facts.ActiveOBJWindow = HasActiveOBJWindowParticipant();

    for (int layer = 0; layer < 4; layer++)
    {
        facts.BGSourceGeneration[layer] = BGLayerSourceGeneration[layer];
        if ((LayerEnable & (1u << layer)) == 0)
            continue;

        facts.BGPriority[layer] = BGCnt[layer] & 0x3u;
        const u32 type = LayerConfig.uBGConfig[layer].Type;
        facts.HasDirect3D |= type == 6;
        facts.HasAffineBG |= IsAffineBGSource(type);
    }

    const auto gate = AssessWholeSceneOrderedOBJRecipe(facts);
    WholeSceneOBJBandClassification classification;
    if (gate.NeedsBandClassification)
    {
        WholeScene2DAffineOBJDebugEvidence evidence;
        CaptureAffineOBJDebugEvidence(evidence);
        classification = std::move(evidence.OrdinaryBands);
    }
    return CoordinateStrictAffineOrderedRecipe(
        facts, gate, std::move(semanticBase), std::move(classification));
}

WholeScenePlanRangeFacts GLRenderer2D::GatherWholeScenePlanRangeFacts(
    int ystart, int yend, bool objVisible) const
{
    WholeScenePlanRangeFacts inputs = {};
    inputs.YStart = ystart;
    inputs.YEnd = yend;
    inputs.OutputScale = ScaleFactor;
    inputs.BlendCnt = BlendCnt;
    inputs.EVA = EVA;
    inputs.EVB = EVB;
    inputs.EVY = EVY;
    if (objVisible)
    {
        for (int i = 0; i < NumSprites; i++)
        {
            const u32 mode = SpriteConfig.uOAM[i].OBJMode;
            if (mode == 1)
                inputs.SemiTransparentOBJModeMask |= 1u << 0;
            else if (mode == 3)
                inputs.SemiTransparentOBJModeMask |= 1u << 1;
        }
    }
    inputs.MasterBrightness = GPU2D.Num
        ? Parent.MasterBrightnessB
        : Parent.MasterBrightnessA;
    inputs.FrameStartMasterBrightness = GPU2D.Num
        ? Parent.FrameStartMasterBrightnessB
        : Parent.FrameStartMasterBrightnessA;
    inputs.CaptureCnt = Parent.CaptureCnt;
    inputs.DisplayMode =
        (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    inputs.MainEngine = GPU2D.Num == 0;
    inputs.ScreenSwap = GPU.ScreenSwap;
    inputs.RouteUniform = Parent.GetFinalPassScreenSwapForRange(ystart, yend, inputs.ScreenSwap);
    return inputs;
}

WholeSceneOutputPlan GLRenderer2D::BuildWholeSceneOutputPlan(
    int ystart,
    int yend,
    const WholeScenePathDecisionInputs& pathInputs,
    bool finalizingFrame) const
{
    auto range = GatherWholeScenePlanRangeFacts(
        ystart, yend, (LayerEnable & (1u << 4)) && OBJEnable);
    range.RequiredChannels = BuildWholeSceneRequiredChannelMask(ystart, yend);
    range.SourceGeneration = BuildWholeSceneRepresentationSourceGeneration();
    range.RowEpochIdentity = BuildWholeSceneRowEpochIdentity(ystart, yend);

    WholeSceneOrdinaryPlanFacts facts = {};
    facts.Path = pathInputs;
    // RenderSpritesToLayer draws the current source epoch before this
    // compositor consumes it. Limit admission to normal paletted OBJ,
    // where the existing depth/coverage pass supplies the winning texel.
    if (CanUseWholeSceneHighResPath() && !GPU2D.Num && GPU.CaptureEnable &&
        ((GPU.CaptureCnt >> 24) & 0x61u) == 0 &&
        (range.RequiredChannels & static_cast<u64>(WholeSceneOutputChannel::AffineOBJGeometry)) &&
        !(range.RequiredChannels & static_cast<u64>(WholeSceneOutputChannel::Mosaic)))
    {
        facts.HighResCaptureAffineOBJReady = std::all_of(
            SpriteConfig.uOAM, SpriteConfig.uOAM + NumSprites, [](const auto& sprite) {
                return sprite.OBJMode == 0 && sprite.Type < 2 && !sprite.Mosaic;
            });
    }
    if (pathInputs.CanUseScalePath)
    {
        facts.ScaleCandidates = BuildWholeSceneScaleCandidateInputs(
            ystart, yend, pathInputs.CapturePlan, range.RequiredChannels);
    }
    facts.NativeExactFloorAvailable = CanUseWholeSceneNativeExactFloorPath();
    facts.Hybrid = GatherWholeSceneHybridSourceFacts();
    facts.WindowEdgeAssist = WholeSceneScaleHybridWindowEdgeAssist;
    facts.Target2AlphaBlendAssist = WholeSceneScaleHybridTarget2AlphaBlendAssist;
    facts.NativeEffectGuard = WholeSceneScaleHybridNativeEffectGuard;
    facts.CleanLegacy = BuildHybridCleanLegacyEligibilityInputs();
    facts.FinalizingHybridDisplay = finalizingFrame && !WholeSceneDebugViewsActive.load(std::memory_order_relaxed);
    facts.ForceHybridOverlayAssist = ForceHybridOverlayAssist();
    facts.HasPhysicalPresentationBrightness = WholeScenePhysicalPresentationBrightnessActive;
    facts.PhysicalPresentationBrightness = WholeScenePhysicalPresentationBrightnessState;
    return CoordinateWholeSceneOutput(range, facts);
}

void GLRenderer2D::RenderScreen(int ystart, int yend, bool finalizingFrame)
{
    const auto start = std::chrono::steady_clock::now();

    UpdateStrictAffineGeometryDemand(ystart, yend);

    const WholeScenePathDecisionInputs pathInputs =
        BuildWholeScenePathDecisionInputs(ystart, yend);
    WholeSceneRecipePreparation = {};
    WholeSceneExecutionTrace = {};
    StrictAffineOrderedAssessment = {};
    WholeScenePlan = BuildWholeSceneOutputPlan(ystart, yend, pathInputs, finalizingFrame);
    if (WholeScenePlan.SelectedPath ==
        WholeSceneRenderPath::StrictAffineHighRes)
    {
        // Affine-role continuity is a frame fact, not a side effect of the
        // strict executor. Observe it once before dispatch so the plan and
        // renderer build their recipes from the same role identity.
        UpdateSemanticAffineOBJRoleContinuity();
        const WholeSceneCompositorRecipe recipeIntent =
            BuildStrictAffineSemanticRecipeIntent(
                WholeScenePlan.ExecutionYStart,
                WholeScenePlan.ExecutionYEnd);
        StrictAffineOrderedAssessment =
            BuildStrictAffineOrderedRecipeIntent(
                WholeScenePlan.ExecutionYStart,
                WholeScenePlan.ExecutionYEnd);
        // Preserve rejected ordered-assessment evidence as well as successful
        // execution evidence. Otherwise a dormant recipe reports all zeros
        // and hides the actual semantic gate which prevented selection.
        WholeSceneTrace.StrictAffineOBJOperandPlanRequested =
            StrictAffineOrderedAssessment.PlannedOrderedRequested;
        WholeSceneTrace.StrictAffineOBJOperandPlanRejectionMask =
            StrictAffineOrderedAssessment.OperandPlan.RejectionMask;
        WholeSceneTrace.StrictAffineOBJOperandPlanOperandCount =
            static_cast<u32>(
                StrictAffineOrderedAssessment.OperandPlan.BackToFront.size());
        u32 assessedPresentationProductCount = 0;
        for (const auto& operand :
             StrictAffineOrderedAssessment.OperandPlan.BackToFront)
        {
            if (operand.PresentationIndex >= 0)
            {
                assessedPresentationProductCount = std::max(
                    assessedPresentationProductCount,
                    static_cast<u32>(operand.PresentationIndex + 1));
            }
        }
        WholeSceneTrace.StrictAffineOBJOperandPlanPresentationProductCount =
            assessedPresentationProductCount;
        WholeSceneRecipePreparation = CoordinateWholeSceneRecipeBindings(
            WholeScenePlan, recipeIntent, StrictAffineOrderedAssessment);
    }
    const auto captureRequirements = DescribeWholeSceneCapturePreparation(WholeScenePlan);
    const SourceACaptureReplacementExecutionInput sourceAExecutionInput =
        captureRequirements.SourceA
            ? PrepareSourceACaptureReplacementExecutionInput(
                  WholeScenePlan.ExecutionYStart,
                  WholeScenePlan.ExecutionYEnd)
            : SourceACaptureReplacementExecutionInput{};
    const CaptureEpochOverlayExecutionInput captureEpochExecutionInput =
        captureRequirements.EpochOverlay
            ? PrepareCaptureEpochOverlayExecutionInput(
                  WholeScenePlan.CapturePlan,
                  WholeScenePlan.ExecutionYStart,
                  WholeScenePlan.ExecutionYEnd)
            : CaptureEpochOverlayExecutionInput{};
    const PreparedCaptureBackedExecution captureBackedExecution =
        captureRequirements.DirectSourceAExecution
            ? PrepareSourceAExecution(sourceAExecutionInput)
            : PrepareCaptureBackedExecution(WholeScenePlan.CapturePlan,
                                            sourceAExecutionInput,
                                            captureEpochExecutionInput,
                                            WholeScenePlan.ExecutionYStart,
                                            WholeScenePlan.ExecutionYEnd);

    WholeSceneOutputExecutionKind executedExecutionKind =
        WholeSceneOutputExecutionKind::None;
    switch (WholeScenePlan.ExecutionKind)
    {
    case WholeSceneOutputExecutionKind::Current:
        executedExecutionKind = WholeSceneOutputExecutionKind::Current;
        RenderScreenCurrent(
            WholeScenePlan.ExecutionYStart,
            WholeScenePlan.ExecutionYEnd,
            WholeScenePlan.ExecutionCurrentFragmentationFallback,
            WholeScenePlan.CurrentReason);
        break;
    case WholeSceneOutputExecutionKind::SelectedRepresentation:
        executedExecutionKind =
            WholeSceneOutputExecutionKind::SelectedRepresentation;
        if (captureRequirements.DirectSourceAExecution)
        {
            ExecutePreparedCaptureBackedExecution(
                captureBackedExecution,
                WholeScenePlan.ExecutionYStart,
                WholeScenePlan.ExecutionYEnd);
        }
        else
        {
            RenderScreenWholeScene(WholeScenePlan.ExecutionYStart,
                                   WholeScenePlan.ExecutionYEnd);
        }
        break;
    case WholeSceneOutputExecutionKind::CaptureBackedPlan:
        executedExecutionKind = WholeSceneOutputExecutionKind::CaptureBackedPlan;
        ExecutePreparedCaptureBackedExecution(
            captureBackedExecution,
            WholeScenePlan.ExecutionYStart,
            WholeScenePlan.ExecutionYEnd);
        break;
    case WholeSceneOutputExecutionKind::PhysicalFinalPostprocessNativeInput:
        executedExecutionKind = WholeSceneOutputExecutionKind::
            PhysicalFinalPostprocessNativeInput;
        RenderScreenPhysicalFinalPostprocessNativeInput(
            WholeScenePlan.ExecutionYStart,
            WholeScenePlan.ExecutionYEnd);
        break;
    case WholeSceneOutputExecutionKind::None:
        break;
    }

    RenderStrictAffineDebugProducts(WholeScenePlan.ExecutionYStart,
                                    WholeScenePlan.ExecutionYEnd);

    const auto end = std::chrono::steady_clock::now();
    WholeSceneTrace.RenderTimeUS =
        static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(end - start).count());

    ObserveWholeSceneRangeExecution(WholeScenePlan, WholeSceneExecutionTrace, {
        PreparedPresentation.Path,
        WholeSceneTrace.CurrentReason,
        executedExecutionKind,
        PreparedPresentation.YStart,
        PreparedPresentation.YEnd,
        BlendCnt,
        EVY,
        PreparedPresentation.Path != WholeSceneRenderPath::None,
    });
}

void GLRenderer2D::DrawSprites(u32 line)
{
    u32 oammask = 1 << GPU2D.Num;
    bool dirty = false;
    bool sourceArtDirty = false;
    bool screenon = IsScreenOn();

    SpriteScanlineConfig.uMosaicLine[line] = GPU2D.OBJMosaicLine;

    if (!line)
    {
        SpriteBandCount=0;
        SpriteBandsInvalid=false;
    }
    u32 dispcnt_diff = GPU2D.DispCnt ^ SpriteDispCnt;
    SpriteDispCnt = GPU2D.DispCnt; // TODO CHECKME might not be right to do it here
    if (dispcnt_diff & 0x80F000F0)
    {
        dirty = true;
        if (line) SpriteBandsInvalid=true;
    }

    static_assert(VRAMDirtyGranularity == 512);
    NonStupidBitField<512> objDirty;

    if (screenon)
    {
        if (GPU2D.Num == 0)
        {
            objDirty = GPU.VRAMDirty_AOBJ.DeriveState(GPU.VRAMMap_AOBJ, GPU);
            GPU.MakeVRAMFlat_AOBJCoherent(objDirty);
        }
        else
        {
            auto _objDirty = GPU.VRAMDirty_BOBJ.DeriveState(GPU.VRAMMap_BOBJ, GPU);
            GPU.MakeVRAMFlat_BOBJCoherent(_objDirty);
            memcpy(objDirty.Data, _objDirty.Data, 256>>3);
        }
    }

    u8* vram; u32 vrammask;
    GPU2D.GetOBJVRAM(vram, vrammask);

    glBindTexture(GL_TEXTURE_2D, VRAMTex_OBJ);

    int texlen = (GPU2D.Num ? 256 : 512) >> 6;
    for (int i = 0; i < texlen; )
    {
        if (!objDirty.Data[i])
        {
            i++;
            continue;
        }

        int start = i * 32;
        for (;;)
        {
            i++;
            if (i >= texlen) break;
            if (!objDirty.Data[i]) break;
        }
        int end = i * 32;

        glTexSubImage2D(GL_TEXTURE_2D, 0,
                        0, start,
                        1024, end - start,
                        GL_RED_INTEGER, GL_UNSIGNED_BYTE,
                        &vram[start * 1024]);
        memcpy(UploadedOBJVRAM.data() + start * 1024, vram + start * 1024,
               (end - start) * 1024);
        sourceArtDirty = true;
    }

    if ((GPU.OAMDirty & oammask) || SpriteConfigDirty)
    {
        const auto* next=&GPU.OAM[GPU2D.Num ? 0x400 : 0];
        if (line && WholeSceneScaleHybridStrictAffineHighRes && !SpriteBandsInvalid &&
            CompositionMode()==RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale &&
            memcmp(OAM,next,sizeof(OAM)))
        {
            if (SpriteBandCount==SpriteBands.size())
                SpriteBandsInvalid=true;
            else
            {
                auto& band=SpriteBands[SpriteBandCount++];
                memcpy(band.Attributes,OAM,sizeof(OAM));
                band.End=int(line);
            }
        }
        memcpy(OAM,next,sizeof(OAM));
        WideOBJWindowProofBits = WideOBJWindowProof(OAM);
        GPU.OAMDirty &= ~oammask;
        SpriteConfigDirty = false;
        dirty = true;
    }

    // DrawScanline() for the next scanline will be called after this
    // so it will be able to do the actual sprite rendering
    if (dirty)
        SpriteDirty = true;
    if (sourceArtDirty)
    {
        SpriteVRAMPending = true;
        SpriteSourceGeneration++;
    }
}

}
