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

#pragma once

#include <atomic>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include "OpenGLSupport.h"
#include "WidePattern.h"
#include "GLReconstructionScratch.h"
#include "GPU2D.h"
#include "CaptureCopyTracker.h"
#include "GLBGVRAMUploadCache.h"
#include "GLBGArtworkCache.h"
#include "RendererDebug.h"
#include "RendererSettings.h"
#include "WholeSceneOutputPlan.h"
#include "WholeSceneCoordinator.h"
#include "WholeSceneNativeProductLedger.h"
#include "WholeSceneScalePolicy.h"
#include "WholeSceneConnectedOBJPolicy.h"

namespace melonDS
{
class GLRenderer;
struct LocalizedOBJFootprint;

class GLRenderer2D : public Renderer2D
{
public:
    GLRenderer2D(melonDS::GPU2D& gpu2D, GLRenderer& parent);
    ~GLRenderer2D() override;
    bool Init() override;
    void Reset() override;

    bool InitShaders(bool enhanced);
    bool SelectCompositor(bool enhanced, GLRenderer2D& other);
    bool InitShaders(GLRenderer2D& other);
    void DeleteShaders();

    void SetScaleFactor(int scale);
    void SetRenderSettings(int scale, const RendererSettings::WholeScene2DScaleSettings& settings);
    void SetWholeSceneScaleRequested(bool enable);
    void SetWholeSceneScaleSourceBoundaryGuard(bool enable);
    void SetWholeSceneScaleMode(RendererSettings::WholeScene2DScaleMode mode);
    void SetWholeSceneScaleAlgorithm(RendererSettings::GLScaleAlgorithm algorithm);
    void SetWholeSceneScaleFragmentationFallback(RendererSettings::WholeScene2DFragmentationFallback fallback);
    void SetWholeSceneScaleExactFinalFallback(bool enable);
    void SetWholeSceneScaleForegroundOverlay(bool enable);
    void SetWholeSceneScaleCaptureBacked(bool enable);
    void SetWholeSceneScaleDebugTint(bool enable);
    void SetWholeSceneScaleNoWrapFilterTaps(bool enable);
    void SetWholeSceneScaleFinalUpscaleRender3DNative(bool enable);
    void SetWholeSceneScaleFinalUpscale3DFilter(RendererSettings::FinalUpscale3DDownsampleFilter filter);
    void SetWholeSceneScaleFinalUpscale3DCoverageAware(bool enable);
    void SetWholeSceneScaleFinalUpscale3DRepresentativeSemantics(bool enable);
    void SetWholeSceneScaleFinalUpscale3DSplitSemantics(bool enable);
    void SetWholeSceneScaleFinalUpscale3DSharpenSplitCoverage(bool enable);
    void SetWholeSceneScaleOverlayLegacyUnderlay(bool enable);
    void SetWholeSceneScaleHybridWindowEdgeAssist(bool enable);
    void SetWholeSceneScaleHybridTarget2AlphaBlendAssist(bool enable);
    void SetWholeSceneScaleHybridNativeEffectGuard(bool enable);
    void SetWholeSceneScaleHybridForeground2DBase(bool enable);
    void SetWholeSceneScaleHybridCleanLegacyCandidate(bool enable);
    void SetWholeSceneScaleHybridStrictAffineHighRes(bool enable);
    void SetWholeSceneScaleHybridStrictAffineSourceEnhancement(bool enable);
    void SetWholeSceneScaleHybridStrictAffineOBJSubpixel2x(bool enable);
    void SetWholeSceneScaleHybridStrictAffineConnectedSources(bool enable);
    void SetWholeSceneScaleHybridStrictAffineTopTextBG(bool enable);
    void SetWholeSceneScaleHybridStrictAffineMaskedOBJMLAA(bool enable);
    void SetWholeSceneDebugPoison(bool source3D, bool native3DResolve, bool native3DResolveAlpha);
    void SetWholeSceneDebugViewsActive(bool active);
    bool ReadWholeSceneDebugView(WholeScene2DDebugView view,
                                 int& width,
                                 int& height,
                                 std::vector<u32>& rgba,
                                 std::string* status = nullptr,
                                 WholeScene2DDebugReadContext* context = nullptr) const;
    void AppendWholeSceneTimingCSVHeader(std::string& header, const char* prefix) const;
    void AppendWholeSceneTimingCSVRow(std::string& row) const;
    void CaptureAffineOBJDebugEvidence(WholeScene2DAffineOBJDebugEvidence& evidence) const;
    void ResetWholeSceneUpdateTiming();

    void DrawScanline(u32 line) override;
    void DrawSprites(u32 line) override;
    void VBlank() override;
    void VBlankEnd() override;

private:
    friend class GLRenderer;
    friend struct GLRendererLifetimeTestAccess;
    GLRenderer& Parent;

    int ScaleFactor {};
    int ScreenW {}, ScreenH {};

    GLuint LayerPreShader {};
    GLint LayerPreCurBGULoc {};

    GLuint ScanlineConfigUBO {};
    GLuint SpriteScanlineConfigUBO {};

    GLuint SpritePreShader {};
    GLuint SpritePreVtxBuffer {};
    GLuint SpritePreVtxArray {};
    u16 SpritePreVtxData[(3 * 6) * 128];

    GLuint SpriteShader {};
    GLint SpriteRenderTransULoc {};
    GLint SpriteFilterModeULoc;
    GLint SpriteOutputScaleULoc;
    GLint SpriteAffineSourceEnhancementOnlyULoc;
    GLint SpriteUseEnhancedSourceULoc;
    GLint SpriteEnhancedSourceScaleULoc;
    GLint SpriteLinearEnhancedSourceULoc;
    GLint SpriteUseAssembledSourceULoc, SpriteAssembledSlotsULoc;
    GLint SpriteXBRZPresentationOnlyULoc;
    GLint SpriteAffineOBJPresentationCoverageModeULoc;
    GLint SpriteOrderedPresentationBandULoc;
    GLuint SpriteVtxBuffer {};
    GLuint SpriteVtxArray {};
    u16 SpriteVtxData[(5 * 6) * 256];

    GLuint CompositorConfigUBO {};
    struct CompositorProgram
    {
        GLuint Shader {};
        GLint ScaleULoc {};
        GLint OBJNativeResolutionULoc;
        GLint LayerFilterModeULoc;
        GLint LayerFilterNoWrapULoc;
        GLint AffineSourceEnhancementOnlyULoc;
        GLint EnhancedBGMaskULoc;
        GLint DebugTintULoc;
        GLint Split3DSemanticsULoc;
        GLint SharpenSplit3DCoverageULoc;
        GLint UseEnhancedOBJPresentationCoverageULoc;
        GLint UseXBRZPresentationContourULoc;
        GLint IsolatedAffineULoc;
        GLint StackSettings, StackBounds, StackSources;
        GLint OrdinaryUnderlayULoc;
        GLint PresentationContourPremultipliedULoc;
        GLint BilinearAffineBGPresentationULoc;
        GLint WindowedAffineFilterInputULoc;
        GLint EnhancedBGCoverageMaskULoc;
        GLint ReconstructedBGCandidateMaskULoc;
        GLint AffineConstantBackdropProofMaskULoc;
        GLint Direct3DEndpointModeULoc;
        GLint UseScanlineStateULoc;
        GLint UseScanlineBlendStateULoc;
        GLint ForceOBJDisabledULoc;

        void BindInputs();
    };
    // Engine A owns both links. Engine B uses the same selected program and locations.
    CompositorProgram StandardCompositor {};
    CompositorProgram EnhancedCompositor {};
    CompositorProgram* Compositor = nullptr;

    // Native RGBA8 images are GPU products. Compare their exact texels before
    // reusing an output, including ownership/coverage changes invisible in RGB.
    struct FilterHistory
    {
        std::array<GLuint, 3> Inputs {};
        std::array<int, 5> Settings {};
        bool Valid = false;
    };
    FilterHistory LayerFilterHistory {};
    // Exact CPU-side descriptions of the inputs actually drawn into each texture.
    // Zero is reserved for producers whose texture contents cannot be identified.
    struct InputHistory
    {
        std::vector<u8> Bytes;
        u64 Revision = 0;
    };
    std::vector<u8> InputScratch;
    u64 InputSequence = 0;
    u64 FinishInputSnapshot(InputHistory& history);
    bool AppendSpriteInputs(const u32* members);
    void RecordSpriteRows(bool native, int first, int end, bool ordinary, int filter);
    u64 CompositorInputRevision(bool foreground, int first, int end);
    std::array<InputHistory, 2> SpriteInputHistory, CompositorInputHistory;
    std::array<std::array<u64, 192>, 2> SpriteInputRows {};
    std::array<u64, 22> BGTextureRevisions {};
    std::array<InputHistory, WholeSceneOBJPresentationProductLimit> BandInputHistory;
    u64 CurrentNativeInput = 0, FilteredNativeInput = 0, RetainedForegroundInput = 0;
    u64 LayerReuseCount = 0, BandReuseCount = 0, ForegroundReuseCount = 0;
    std::array<FilterHistory, WholeSceneOBJPresentationProductLimit> BandFilterHistory {};
    GLuint FilterInputChangeShader = 0, FilterInputQuery = 0;
    GLint FilterPlaneCountLoc = -1;
    GLuint AlternateNativeFB = 0, AlternateCoverageTex = 0;
    bool FilteredInputsCurrent = false;
    bool FilteredCoverageDisplaced = false;

    GLuint CompareFilterInputs(const FilterHistory& history, const std::array<int, 5>& settings,
                               const GLuint* inputs, int count);
    void PreserveFilterInputs(int ystart, int yend);
    bool SwapLayerCoverage();

    GLuint NativePrepassShader {};
    GLint NativePrepassScaleULoc;
    GLint NativePrepassDebugLayerULoc;
    GLint NativePrepassUseScanlineBlendStateULoc;
    bool DrawUnmaskedNativeLayers4x(int ystart, int yend);
    GLuint NativeSpline4xProgram {}, NativeSpline4xFB {}, NativeSpline4xRows[2] {};
    GLint NativeSpline4xVertical = -1;
    bool NativeSpline4xUnavailable = false;
    GLuint NativeUpscaleShader {};
    GLint NativeUpscaleScaleULoc;
    GLint NativeUpscaleLegacyFilterULoc;
    GLuint NativeBoundaryGuardShader {};
    GLuint NativeResolveShader {};
    GLuint OrdinaryOBJBandPresentationShader {};
    GLuint OrdinaryOBJSpecialCompositeShader {};
    GLuint ResolvedOBJMergeShader {};
    GLint ResolvedOBJMergeScaleULoc;
    GLuint StrictAffineOrdinaryOBJCompositeShader {};
    GLint StrictAffineOrdinaryOBJCompositeScaleULoc;
    GLint StrictAffineOrdinaryOBJCompositeNativeStackBGMaskULoc;
    GLint StrictAffineOrdinaryOBJCompositeDebugTintULoc;
    GLint StrictAffineOrdinaryOBJCompositeBuildUnderlayULoc;
    GLint StrictAffineOrdinaryOBJCompositeOrdinaryEquivalentMaskULoc;
    GLuint StrictAffineMaskedOBJMaskShader {};
    GLint StrictAffineMaskedOBJMaskScaleULoc;
    GLint StrictAffineMaskedOBJMaskOwnerULoc;
    GLuint StrictAffineMaskedOBJMLAAShader {};
    GLint StrictAffineMaskedOBJMLAAScaleULoc;
    GLint StrictAffineMaskedOBJMLAADebugCoverageULoc;
    GLuint AffineOBJPresentationCompositeShader {};
    GLint AffineOBJPresentationCompositeScaleULoc;
    GLint AffineOBJPresentationCompositeSubpixelCoverageULoc;
    GLint AffineOBJPresentationCompositePremultipliedSubpixelULoc;
    GLuint Native3DResolveShader {};
    GLint Native3DResolveFilterModeULoc;
    GLint Native3DResolveCoverageAwareULoc;
    GLint Native3DResolveRepresentativeSemanticsULoc;
    GLint Native3DResolveSplitSemanticsULoc;
    GLuint OverlayEndpointShader {};
    GLint OverlayEndpointWhiteULoc;
    GLuint OverlayCompositeShader {};
    GLint OverlayCompositeScaleULoc;
    GLint OverlayCompositeDebugTintULoc;
    GLint OverlayCompositeLegacyUnderlayULoc;
    GLint OverlayCompositeDirect3DPresentationSpaceULoc;
    GLint OverlayCompositeStraightDirect3DColorULoc;
    GLint OverlayCompositeOperatorULoc;
    GLuint OverlayHybridCompositeShader {};
    GLint OverlayHybridCompositeScaleULoc;
    GLint OverlayHybridCompositeDebugTintULoc;
    GLint OverlayHybridCompositeLegacyUnderlayULoc;
    GLint OverlayHybridCompositeDirect3DPresentationSpaceULoc;
    GLint OverlayHybridCompositeConservativeHybridULoc;
    GLint OverlayHybridCompositeWindowEdgeAssistULoc;
    GLint OverlayHybridCompositeTarget2AlphaBlendAssistULoc;
    GLint OverlayHybridCompositeNativeEffectGuardULoc;
    GLint OverlayHybridCompositeForeground2DBaseULoc;
    GLint OverlayHybridCompositeLegacyCandidateULoc;
    GLint OverlayHybridCompositeForceOverlayAssistULoc;
    GLint OverlayHybridCompositeDebugModeULoc;
    GLuint OverlayDebugShader {};
    GLint OverlayDebugModeULoc;
    GLint OverlayDebugLegacyUnderlayULoc;
    GLuint MasterBrightnessShader {};
    GLint MasterBrightnessModeULoc;
    GLint MasterBrightnessFactorULoc;
    GLint NativeResolveScaleULoc;
    GLint NativeResolveUseExactFinalFallbackULoc;
    GLint NativeResolveUseForegroundOverlayULoc;
    GLint NativeResolveDebugTintULoc;
    GLint NativeResolveNativeExactOutputULoc;
    GLint NativeResolveSplit3DCoverageULoc;
    GLint NativeResolveSharpenSplit3DCoverageULoc;
    GLuint RGBAToYUVAShader {};
    GLuint Spline36Shader {};
    GLuint Spline36RowTexture {};
    int Spline36RowWidth {};
    bool RenderNativeSpline36(GLuint source, GLuint target);
    GLuint ArtCNNYUVAToRGBA2xShader {};
    GLuint AlphaReplaceShader {};
    GLuint ReconstructionAlphaShader = 0;
    GLuint MidpointAlphaShader {};
    GLuint TransparentRGBPadShader {};
    GLuint OpaqueOBJAssemblyShader = 0;
    GLuint OpaqueOBJAssemblyTex = 0, OpaqueOBJAssemblyFB = 0;
    int OpaqueOBJAssemblyWidth = 0, OpaqueOBJAssemblyHeight = 0;
    GLuint XBRZPreprocessShader {};
    GLuint XBRZFreescaleShader {};

    // base index for a BG layer within the BG texture arrays
    // based on BG type and size
    const u8 BGBaseIndex[4][4] = {
        {2, 10, 6, 14},     // text mode
        {0, 4, 16, 20},     // rotscale
        {0, 4, 12, 16},     // bitmap
        {18, 19, 12, 16},   // large bitmap
    };

    GLuint LayerConfigUBO {};
    GLuint SpriteConfigUBO {};

    GLuint VRAMTex_BG {};
    GLuint VRAMTex_OBJ {};
    GLuint PalTex_BG {};
    GLuint PalTex_OBJ {};
    GLuint BlankColorTex {};

    GLuint MosaicTex {};

    GLuint AllBGLayerFB[22] {};
    GLuint AllBGLayerTex[22] {};
    GLuint AllBGLayerMetaTex[22] {};

    // Borrowed selections from AllBGLayer*, not separate allocations.
    GLuint BGLayerFB[4] {};
    GLuint BGLayerTex[4] {};
    GLuint BGLayerMetaTex[4] {};
    GLuint EnhancedBGLayerTex[4] {};
    GLuint EnhancedBGLayerFB[4] {};
    u32 EnhancedBGLayerWidth[4] {};
    u32 EnhancedBGLayerHeight[4] {};
    u64 BGLayerSourceGeneration[4] {1, 1, 1, 1};
    u64 BGLayerArtworkGeneration[4] {1, 1, 1, 1};
    GLBGArtworkCache BGArtworkCache[4];
    GLBitmapArtworkCache BitmapArtworkCache[2];
    GLuint NativeBGPrerenderTexture[4] {};
    u16 UploadedBGPalette[256 * 65] {};
    bool UploadedBGPaletteValid = false;
    u64 EnhancedBGLayerSourceGeneration[4] {};
    u32 EnhancedBGLayerSourceEnhancement[4] {};
    u32 EnhancedBGLayerClamp[4] {};
    u32 EnhancedBGLayerAlgorithm[4] {};
    bool EnhancedBGLayerBackdropPrecomposed[4] {};
    u32 EnhancedBGLayerBackdropColor[4] {};
    // Keep scaled cache hits for short histories. Longer histories keep native
    // inputs and reconstruct one scanline band at a time in the last slot.
    static constexpr int CachedHistoricalEpochs = 3;
    static constexpr int HistoricalEnhancedSlots = CachedHistoricalEpochs + 1;
    GLuint DeferredStrictAffineHistoricalBGLayerTex
        [DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs][4] {};
    GLuint DeferredStrictAffineHistoricalBGLayerMetaTex
        [DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs][4] {};
    // Native history is sampled directly. Only a deferred upscale needs a read FBO.
    GLuint HistoricalBGReadFB = 0;
    GLuint HistoricalTextStripTex[2] {}; // colour and ownership, allocated on first use
    u32 DeferredStrictAffineHistoricalBGLayerWidth
        [DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs][4] {};
    u32 DeferredStrictAffineHistoricalBGLayerHeight
        [DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs][4] {};
    GLuint DeferredStrictAffineHistoricalEnhancedBGLayerTex
        [HistoricalEnhancedSlots][4] {};
    GLuint DeferredStrictAffineHistoricalEnhancedBGLayerFB
        [HistoricalEnhancedSlots][4] {};
    u32 DeferredStrictAffineHistoricalEnhancedBGLayerWidth
        [HistoricalEnhancedSlots][4] {};
    u32 DeferredStrictAffineHistoricalEnhancedBGLayerHeight
        [HistoricalEnhancedSlots][4] {};
    GLuint EnhancedBGInputTex = 0;
    GLuint EnhancedBGInputFB = 0;
    GLuint EnhancedBGPreparedTex = 0;
    GLuint EnhancedBGPreparedFB = 0;
    GLuint EnhancedBGScaledTex = 0;
    GLuint EnhancedBGScaledFB = 0;
    u32 EnhancedBGScratchWidth = 0;
    u32 EnhancedBGScratchHeight = 0;
    u32 EnhancedBGScratchScale = 0;

    GLuint SpriteFB {};
    GLuint SpriteTex {};
    GLuint EnhancedSpriteFB {};
    GLuint EnhancedSpriteTex {};
    GLuint EnhancedSpriteInputFB {};
    GLuint EnhancedSpriteInputTex {};
    GLuint EnhancedSpritePreparedFB {};
    GLuint EnhancedSpritePreparedTex {};
    GLuint EnhancedSpriteScaledRGBFB {};
    GLuint EnhancedSpriteScaledRGBTex {};
    GLuint EnhancedSpriteScaledRGBAFB {};
    GLuint EnhancedSpriteScaledRGBATex {};
    u32 EnhancedSpriteSourceScale = 2;

    GLuint OBJLayerFB {};
    GLuint OBJLayerTex {};
    GLuint OBJDepthTex {};

    GLuint OutputFB {};
    GLuint OutputTex {};
    GLuint StrictAffineCandidateFB {};
    GLuint StrictAffineCandidateTex {};
    GLuint StrictAffineMaskedOBJMaskFB {};
    GLuint StrictAffineMaskedOBJMaskTex {};
    GLuint StrictAffineSupersamplePresentationOBJLayerFB {};
    GLuint StrictAffineSupersamplePresentationOBJLayerTex {};
    GLuint StrictAffineSupersamplePresentationOBJDepthTex {};
    u32 StrictAffineSupersampleWidth {};
    u32 StrictAffineSupersampleHeight {};
    GLuint StrictAffineOBJLayerFB {};
    GLuint StrictAffineOBJLayerTex {};
    GLuint StrictAffineOBJDepthTex {};
    GLuint AffinePresentationOBJLayerFB {};
    GLuint AffinePresentationOBJLayerTex {};
    GLuint AffinePresentationOBJDepthTex {};
    GLuint AffinePresentationUnderlayFB {};
    GLuint AffinePresentationUnderlayTex {};

    GLuint NativeOBJLayerFB {};
    GLuint NativeOBJLayerTex {};
    GLuint NativeOBJDepthTex {};
    GLuint NativeOperandExcludedOBJLayerFB {};
    GLuint NativeOperandExcludedOBJLayerTex {};
    GLuint NativeOperandExcludedOBJDepthTex {};

    // Lazily allocated native-resolution assembled ordinary-OBJ band storage.
    // Three layers per band mirror the regular OBJ color/flags/coverage
    // contract. Debug views expose every admitted band; the first bounded
    // single-foreground-band recipe may also consume its scaled product.
    GLuint OrdinaryOBJBandLayerFB {};
    GLuint OrdinaryOBJBandLayerTex {};
    GLuint OrdinaryOBJBandScaledFB {};
    GLuint OrdinaryOBJBandScaledTex {};
    u32 OrdinaryOBJBandScaledWidth = 0;
    u32 OrdinaryOBJBandScaledHeight = 0;
    u64 OrdinaryOBJOperandPlanHash = 0;
    WholeSceneOBJBandClassification OrdinaryOBJBandProducts;
    bool OrdinaryOBJBandProductsValid = false;
    bool OrdinaryOBJBandScaledProductsValid = false;
    bool OrdinaryOBJBandPresentationConsumed = false;

    // Dedicated storage lets the unified ordinary-OBJ product survive
    // affine-only motion without being overwritten by the older band path.
    GLuint ResolvedOrdinaryOBJFB {};
    GLuint ResolvedOrdinaryOBJNativeLayerTex {};
    GLuint ResolvedOrdinaryOBJNativeLayerFB {};
    GLuint ResolvedOrdinaryOBJTex {};
    u32 ResolvedOrdinaryOBJWidth = 0;
    u32 ResolvedOrdinaryOBJHeight = 0;
    struct ResolvedOrdinaryOBJProductKey
    {
        u64 SourceGeneration = 0;
        u64 OrdinaryOAMHash = 0;
        u32 SourceEnhancement = 0;
        s32 SourceModelIndex = -1;
        u32 SourceScale = 0;
        u32 Width = 0;
        u32 Height = 0;
        u32 AlphaTreatment = 0;

        bool operator==(const ResolvedOrdinaryOBJProductKey& other) const
        {
            return SourceGeneration == other.SourceGeneration &&
                   OrdinaryOAMHash == other.OrdinaryOAMHash &&
                   SourceEnhancement == other.SourceEnhancement &&
                   SourceModelIndex == other.SourceModelIndex &&
                   SourceScale == other.SourceScale &&
                   Width == other.Width && Height == other.Height &&
                   AlphaTreatment == other.AlphaTreatment;
        }
    };
    ResolvedOrdinaryOBJProductKey ResolvedOrdinaryOBJKey {};
    bool ResolvedOrdinaryOBJValid = false;
    // Exact decoded inputs for this presentation surface, not native history.
    std::vector<u32> ResolvedOrdinaryOBJArtwork, ResolvedOrdinaryOBJArtworkWork;
    std::vector<u32> ResolvedOrdinaryOBJLayout, ResolvedOrdinaryOBJLayoutWork;
    u64 ResolvedOrdinaryOBJArtworkGeneration = 0;
    u64 ResolvedOrdinaryOBJCheckedGeneration = 0, ResolvedOrdinaryOBJCheckedOAMHash = 0;
    bool ResolvedOrdinaryOBJArtworkChecked = false;

    GLuint NativeOutputFB {};
    GLuint NativeOutputTex {};
    // Presentation-only replacement; canonical native products remain intact.
    GLuint CopiedBitmapNativePresentationTex {};
    bool CopiedBitmapNativePresentationValid = false;
    GLuint NativeTopColorTex {};
    GLuint NativeSecondColorTex {};
    GLuint NativeMetaTex {};
    GLuint MovieMetaTex {}, MovieMetaFB {};
    GLuint NativeOrdinaryOBJRGBATex {};
    GLuint NativeOrdinaryOBJPreparedTex {};
    GLuint NativeLayerDebugFB {};
    GLuint NativeLayerDebugTex {};
    GLuint NativeExactFinalFB {};
    GLuint NativeExactFinalTex {};
    GLuint NativeDirect3DFB {};
    GLuint NativeDirect3DTex {};
    GLuint NativeDirect3DSemanticsTex {};
    GLuint NativeDirect3DOperatorTex {};
    GLuint NativeDirect3DCompositorTex {};
    GLuint NativeOverlayBlack3DTex {};
    GLuint NativeOverlayWhite3DTex {};
    GLuint NativeOverlayBlackCapture128Tex {};
    GLuint NativeOverlayWhiteCapture128Tex {};
    GLuint NativeOverlayBlackCapture256Tex {};
    GLuint NativeOverlayWhiteCapture256Tex {};
    GLuint NativeOverlayTrueFinalTex {};
    GLuint NativeOverlayReconstructedTex {};
    GLuint NativeOverlayErrorTex {};
    GLuint NativeOverlayConfidenceTex {};

    GLuint UpscaledStateFB {};
    GLuint UpscaledTopColorTex {};
    GLuint UpscaledSecondColorTex {};
    GLuint UpscaledMetaTex {};
    GLuint UpscaledCoverageTex {};
    GLuint UpscaledOrdinaryOBJRGBATex {};
    GLuint UpscaledExactFinalTex {};
    GLuint UpscaledOverlayOpaqueWhiteTex {};
    GLuint UpscaledGuardColorTex {};
    GLuint UpscaledOverlayUnderlayWeightTex {};
    GLuint UpscaledOverlayOwnershipTex {};
    GLuint HybridForegroundTex {};
    GLuint HybridNativeFallbackTex {};
    GLuint Hybrid2DBaseTex {};
    GLuint HybridLegacyCandidateTex {};
    GLuint HybridSelectorTex {};
    GLuint HybridCoverageMissTex {};
    GLuint HybridForegroundAlphaTex {};
    GLuint HybridFinalSourceTex {};
    static constexpr int kCaptureBackedHandoffRouteSlots = 2;
    GLuint WholeSceneSourceABlitFB {};

    struct CaptureBackedRouteGLResources
    {
        GLuint Handoff3DFB = 0;
        GLuint Handoff3DTex = 0;
        GLuint ProductFB = 0;
        GLuint ProductTex = 0;
        GLuint EventProductFB = 0;
        GLuint EventProductTex = 0;
    };

    CaptureBackedRouteGLResources CaptureBackedRouteGL[kCaptureBackedHandoffRouteSlots];

    // Screen scaling alternates with padded artwork. Redefining textures
    // still in use by the previous pass can drain the command queue.
    struct ArtCNNWorkspace
    {
        GLuint YUVTex {}, YUVFB {};
        GLuint Conv0Tex {}, ConvWorkTex[2] {}, PackedTex {};
        GLuint Luma2xTex {}, YUVA2xTex {}, RGBA2xTex {};
        int Width = 0, Height = 0;
        bool Ensure(int width, int height, GLint maxSize);
        void Release();
    } ScreenWork, ArtworkWork;
    GLuint NNEDI3Vertical4xTex {};
    GLuint NNEDI3Luma4xTex {};
    GLuint ArtCNNOutputFB {};
    GLuint NNEDI3VerticalTex {};
    GLuint XBRZInfoTex {};
    GLuint XBRZInfoFB {};
    u32 XBRZInfoWidth = 0;
    u32 XBRZInfoHeight = 0;
    GLReconstructionScratch Scratch{Parent};

    using WholeSceneScaleEligibility = ::melonDS::WholeSceneScaleEligibility;
    using WholeSceneNative3DSource = ::melonDS::WholeSceneNative3DSource;
    using WholeSceneRenderPath = ::melonDS::WholeSceneRenderPath;
    using WholeSceneCurrentPathReason = ::melonDS::WholeSceneCurrentPathReason;
    using WholeSceneOverlayEndpointFinalMode = ::melonDS::WholeSceneOverlayEndpointFinalMode;
    using VisibleOBJCaptureDebug = ::melonDS::VisibleOBJCaptureDebug;
    using WholeSceneRenderTrace = ::melonDS::WholeSceneRenderTrace;
    using WholeSceneDebugPoisonState = ::melonDS::WholeSceneDebugPoisonState;
    using WholeSceneUpdatePhaseTiming = ::melonDS::WholeSceneUpdatePhaseTiming;
    using WholeSceneUpdateTimingState = ::melonDS::WholeSceneUpdateTimingState;
    using WholeSceneUpdateDebugTrace = ::melonDS::WholeSceneUpdateDebugTrace;

    bool WholeSceneScaleRequested;
    bool WholeSceneScaleSourceBoundaryGuard;
    RendererSettings::WholeScene2DScaleMode WholeSceneScaleMode;
    bool ComposingBlendedCapture = false;
    bool HasCaptureOnlyBlend() const;
    RendererSettings::WholeScene2DScaleMode CompositionMode() const
    {
        return ComposingBlendedCapture ? RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale
                                      : WholeSceneScaleMode;
    }
    RendererSettings::GLScaleAlgorithm WholeSceneScaleAlgorithm;
    RendererSettings::WholeScene2DFragmentationFallback WholeSceneScaleFragmentationFallback;
    bool WholeSceneScaleExactFinalFallback;
    bool WholeSceneScaleForegroundOverlay;
    bool WholeSceneScaleCaptureBacked;
    bool WholeSceneScaleDebugTint;
    bool WholeSceneScaleNoWrapFilterTaps;
    bool WholeSceneScaleFinalUpscaleRender3DNative;
    RendererSettings::FinalUpscale3DDownsampleFilter WholeSceneScaleFinalUpscale3DFilter;
    bool WholeSceneScaleFinalUpscale3DCoverageAware;
    bool WholeSceneScaleFinalUpscale3DRepresentativeSemantics;
    bool WholeSceneScaleFinalUpscale3DSplitSemantics;
    bool LegacyFilteredCapture = false;
    bool WholeSceneScaleFinalUpscale3DSharpenSplitCoverage;
    bool WholeSceneScaleOverlayLegacyUnderlay;
    bool WholeSceneScaleHybridWindowEdgeAssist;
    bool WholeSceneScaleHybridTarget2AlphaBlendAssist;
    bool WholeSceneScaleHybridNativeEffectGuard;
    bool WholeSceneScaleHybridForeground2DBase;
    bool WholeSceneScaleHybridCleanLegacyCandidate;
    bool WholeSceneScaleHybridStrictAffineHighRes;
    bool WholeSceneScaleHybridStrictAffineSourceEnhancement;
    bool WholeSceneScaleHybridStrictAffineOBJSubpixel2x;
    RendererSettings::AffineAlphaReconstruction AffineAlpha = RendererSettings::AffineAlphaReconstruction::Bilinear;
    RendererSettings::AffineSampling AffineSampleGrid = RendererSettings::AffineSampling::OutputGrid;
    bool NNEDI3PremultipliedRGB = false;
    bool ReconstructAffineAlpha(GLuint source, GLuint rgb, GLuint target,
                                int width, int height, int scale,
                                StrictAffineSourceEnhancementDecision rgbEnhancement);
    bool WholeSceneScaleHybridStrictAffineConnectedSources = false;
    bool WholeSceneScaleHybridStrictAffineOpaqueAssemblies = false;
    bool WholeSceneScaleHybridStrictAffineTopTextBG;
    bool WholeSceneScaleHybridStrictAffineMaskedOBJMLAA;

    StrictAffineGeometryHistory GeometryHistory {};
    u32 StrictAffineVisibleBGMask = 0;
    u32 StrictAffineIdentityEquivalentBGMask = 0;
    u32 StrictAffineTransformedBGMask = 0;
    bool StrictAffineHasAffineOBJ = false;
    bool StrictAffineHighResolutionGeometryRequired = true;
    GLuint AffineOverlapDebugTex = 0;
    GLuint AffineOverlapInputDebugTex = 0;
    GLuint AffineOverlapCopyFB = 0;
    int AffineOverlapDebugWidth = 0, AffineOverlapDebugHeight = 0;
    bool PrepareAffineOverlapDebug(int width, int height);
    std::atomic_bool WholeSceneDebugViewsActive;
    // Cleared at frame start, renderer/state/settings reset and debug toggles.
    // Set only after a complete diagnostic pass, never from mode eligibility.
    struct
    {
        bool AffineOverlap = false;
        bool AffineOverlapPremultiplied = false;
        bool OverlayNative = false;
        bool OverlayScaled = false;
        bool HybridSelector = false;
        bool HybridCoverageMiss = false;
        bool HybridForegroundAlpha = false;
        bool HybridFinalSource = false;
    } WholeSceneDebugProducts;

    WholeSceneScaleEligibility WholeSceneScaleState;

    using WholeSceneCaptureAuthority = ::melonDS::WholeSceneCaptureAuthority;
    using WholeSceneCaptureBackedPlanRole = ::melonDS::WholeSceneCaptureBackedPlanRole;
    using WholeSceneCaptureRequestKind = ::melonDS::WholeSceneCaptureRequestKind;
    using WholeSceneCaptureProductKind = ::melonDS::WholeSceneCaptureProductKind;
    using WholeSceneCaptureEffectOwner = ::melonDS::WholeSceneCaptureEffectOwner;
    using WholeSceneCaptureProofKind = ::melonDS::WholeSceneCaptureProofKind;
    using WholeSceneCaptureRenderAction = ::melonDS::WholeSceneCaptureRenderAction;
    using WholeSceneCaptureBackedPlanKind = ::melonDS::WholeSceneCaptureBackedPlanKind;
    using WholeSceneCaptureBackedPlanStage = ::melonDS::WholeSceneCaptureBackedPlanStage;
    using SourceABackgroundSource = ::melonDS::SourceABackgroundSource;
    using CaptureBackedRouteProductLookupSource = ::melonDS::CaptureBackedRouteProductLookupSource;
    using CaptureBackedHandoffPhase = ::melonDS::CaptureBackedHandoffPhase;
    using CaptureBackedHandoffReuseReason = ::melonDS::CaptureBackedHandoffReuseReason;
    using CaptureBackedRoutePresentationMode = ::melonDS::CaptureBackedRoutePresentationMode;
    using CaptureBackedHandoffRouteKey = ::melonDS::CaptureBackedHandoffRouteKey;
    using CaptureBackedRoutePresentationState = ::melonDS::CaptureBackedRoutePresentationState;
    using CaptureBackedRouteProductIdentity = ::melonDS::CaptureBackedRouteProductIdentity;
    using CaptureBackedRouteProductState = ::melonDS::CaptureBackedRouteProductState;
    using CaptureBackedRouteEventProductState = ::melonDS::CaptureBackedRouteEventProductState;
    using CaptureBackedRoutePendingEventState = ::melonDS::CaptureBackedRoutePendingEventState;
    using CaptureBackedRouteProductEventQuery = ::melonDS::CaptureBackedRouteProductEventQuery;
    using CaptureBackedRouteProductStateQuery = ::melonDS::CaptureBackedRouteProductStateQuery;
    using SourceACaptureResolutionKind = ::melonDS::SourceACaptureResolutionKind;
    using SourceACaptureResolutionInputs = ::melonDS::SourceACaptureResolutionInputs;
    using SourceACaptureSelectionDecision = ::melonDS::SourceACaptureSelectionDecision;
    using SourceACaptureSelectionPreference =
        ::melonDS::SourceACaptureSelectionPreference;
    using SourceACaptureSelectionReason = ::melonDS::SourceACaptureSelectionReason;
    using SourceAFullProductPresentationProof =
        ::melonDS::SourceAFullProductPresentationProof;
    using WholeSceneCaptureRequest = ::melonDS::WholeSceneCaptureRequest;
    using WholeSceneCaptureProductRef = ::melonDS::WholeSceneCaptureProductRef;
    using WholeSceneCaptureBackedPlan = ::melonDS::WholeSceneCaptureBackedPlan;
    using WholeSceneCapturePolicyResult = ::melonDS::WholeSceneCapturePolicyResult;
    using SourceACaptureResolution = ::melonDS::SourceACaptureResolution;
    using HandoffCaptureResolution = ::melonDS::HandoffCaptureResolution;

    struct SourceACaptureReplacementChoice
    {
        // Keep product/overlay selection separate from the GL blit/composite path.
        GLuint FullProductTex = 0;
        GLuint BackgroundTex = 0;
        int CaptureBank = -1;
        bool SubEngineCapturedSourceAOnly = false;
        GLRenderer2D* MainRenderer = nullptr;
        GLuint RouteProductTex = 0;
        int RouteSlot = -1;
        u64 BackgroundEpochSerial = 0;
        u64 BackgroundSource3DSerial = 0;
        u32 BackgroundSource3DSceneHash = 0;
        u64 RouteProductBackgroundEpochSerial = 0;
        u64 RouteProductSource3DSerial = 0;
        u32 RouteProductSource3DSceneHash = 0;
        u64 RouteProductCapturedEventSerial = 0;
        u32 RouteProductCaptureBank = 0xFFFFFFFFu;
        u32 RouteProductCapturePresentationHash = 0;
        u32 RouteProductCurrentPresentationHash = 0;
        u32 RouteProductStableFrames = 0;
        WholeSceneCaptureProductPresentationClass RouteProductPresentationClass =
            WholeSceneCaptureProductPresentationClass::None;
        bool RouteProductLookupAttempted = false;
        bool RouteProductLookupSuccess = false;
        u32 RouteProductLookupResultSource = 0;
        int RouteProductLookupSlot = -1;
        u64 RouteProductLookupEventSerial = 0;
        u32 RouteProductLookupCaptureBank = 0xFFFFFFFFu;
        u32 RouteProductLookupCapturePresentationHash = 0;
        u64 RouteProductLookupSource3DSerial = 0;
        u32 RouteProductLookupSource3DSceneHash = 0;
        bool RouteProductLookupEventProductValid = false;
        u64 RouteProductLookupEventProductCapturedSerial = 0;
        u32 RouteProductLookupEventProductCaptureBank = 0xFFFFFFFFu;
        u32 RouteProductLookupEventProductCurrentPresentationHash = 0;
        u64 RouteProductLookupEventProductSource3DSerial = 0;
        u32 RouteProductLookupEventProductSource3DSceneHash = 0;
        bool RouteProductLookupProductValid = false;
        u64 RouteProductLookupProductCapturedSerial = 0;
        u32 RouteProductLookupProductCaptureBank = 0xFFFFFFFFu;
        u32 RouteProductLookupProductCurrentPresentationHash = 0;
        u64 RouteProductLookupProductSource3DSerial = 0;
        u32 RouteProductLookupProductSource3DSceneHash = 0;
        u32 CapturePresentationHash = 0;
        u32 CurrentPresentationHash = 0;
        bool FullProductKeyMatch = true;
        WholeSceneCaptureProductKind RouteProductKind = WholeSceneCaptureProductKind::None;
        WholeSceneCaptureProofKind RouteProductProof = WholeSceneCaptureProofKind::None;
        int FullProductCaptureBank = -1;
        int FullProductTexID = 0;
        bool FullProductEventValid = false;
        u64 FullProductEventSerial = 0;
        u64 FullProductEventSource3DSerial = 0;
        u32 FullProductEventSource3DSceneHash = 0;
        u32 FullProductEventSourcePresentationHash = 0;
        u32 FullProductEventSourceKind = 0;
        u32 FullProductEventProductMask = 0;
        u32 FullProductEventRejectReason = 0;
        int FullProductEventDstBlock = -1;
        int FullProductEventDstOffset = -1;
        bool FullProductEventSourceOBJ = false;
        bool FullProductEventScreenSwap = false;
        bool FullProductEventMainFinalBottom = false;
        bool DirectFinalDisplayConsumer = false;
        bool DirectFinalBottomConsumer = false;
        bool ActiveDisplayCaptureSourceA2D = false;
        bool ActiveFullDisplayCaptureSourceA = false;
        int ActiveDisplayCaptureDstBank = -1;
        int ActiveDisplayCaptureDstOffset = -1;
    };

    enum class SourceACaptureReplacementExecutionKind : u8
    {
        None = 0,
        MixedCaptureBackedOBJOverlay,
        MixedSourceACaptureBG,
        SelectedProduct,
    };

    struct GLCaptureProductResolution
    {
        GLuint Tex = 0;
        bool Accepted = false;
        WholeSceneCaptureProductKind ProductKind = WholeSceneCaptureProductKind::None;
        SourceABackgroundSource BackgroundSource = SourceABackgroundSource::None;
        WholeSceneCaptureRenderAction RenderAction = WholeSceneCaptureRenderAction::None;
        WholeSceneCaptureProductPresentationClass PresentationClass =
            WholeSceneCaptureProductPresentationClass::None;
        bool RowScopeCompatible = false;
        int ValidYStart = 0;
        int ValidYEnd = 192;
    };

    struct GLCaptureProductSources
    {
        GLuint RouteProductTex = 0;
        WholeSceneCaptureProductPresentationClass RouteProductPresentationClass =
            WholeSceneCaptureProductPresentationClass::None;
        GLuint FullProductTex = 0;
        GLuint BackgroundTex = 0;
        GLuint Direct3DTex = 0;
        int ValidYStart = 0;
        int ValidYEnd = 192;
    };

    struct GLCaptureProductTraceIdentity
    {
        int CaptureBank = -1;
        u64 BackgroundEpochSerial = 0;
        u64 Source3DSerial = 0;
        u32 Source3DSceneHash = 0;
        u64 CaptureEventSerial = 0;
        u32 CapturePresentationHash = 0;
        u32 CurrentPresentationHash = 0;
    };

    struct SourceACaptureProductAssessment
    {
        SourceACaptureResolution Resolution;
        GLCaptureProductResolution Product;
        GLCaptureProductTraceIdentity TraceIdentity;
    };

    struct SourceACaptureReplacementExecutionInput
    {
        SourceACaptureReplacementExecutionKind Kind =
            SourceACaptureReplacementExecutionKind::None;
        SourceACaptureReplacementChoice Choice;
        SourceACaptureSelectionDecision Selection;
        SourceACaptureProductAssessment Primary;
        SourceACaptureProductAssessment AfterOverlayFailure;
    };

    struct CaptureEpochOverlayExecutionInput
    {
        bool EvidenceValid = false;
        bool EpochIdentityMatches = false;
        int RouteSlot = -1;
        u32 CurrentPresentationHash = 0;
        u32 CaptureRequest = 0;
        CaptureEpochOverlayCurrentPlan Plan;
        u64 EpochSerial = 0;
        u32 EpochCaptureBank = 0xFFFFFFFFu;
        u32 EpochSourcePresentationHash = 0;
        u32 EpochSourceKind = 0;
        u32 EpochProductMask = 0;
        WholeSceneCaptureRequest Request;
        WholeSceneCapturePolicyResult Result;
        GLCaptureProductResolution Product;
        GLCaptureProductTraceIdentity TraceIdentity;
    };

    struct HandoffBackgroundChoice
    {
        GLuint Tex = 0;
        bool BitmapOverlay = false;
        u64 BackgroundEpochSerial = 0;
        u64 Source3DSerial = 0;
        u32 Source3DSceneHash = 0;
        u32 PresentationHash = 0;
        SourceABackgroundSource Source = SourceABackgroundSource::None;
        WholeSceneCaptureAuthority Authority = WholeSceneCaptureAuthority::None;
    };

    // Bindings and readiness for the last executed range. The frame ledger
    // separately proves whether accumulated rows can be finalized together.
    struct PreparedWholeScenePresentation
    {
        WholeSceneRenderPath Path = WholeSceneRenderPath::None;
        int YStart = 0;
        int YEnd = 0;
        GLuint NativeStage3D = 0;
        bool NativeExactFinalValid = false;
        bool Native3DResolveValid = false;
        bool Native3DSemanticsValid = false;
        bool PhysicalFinalNativeInputValid = false;
    };
    PreparedWholeScenePresentation PreparedPresentation;
    WholeSceneRenderTrace WholeSceneTrace;
    WholeSceneOutputPlan WholeScenePlan;
    WholeSceneOutputRecipePreparation WholeSceneRecipePreparation;
    WholeSceneOutputExecutionTrace WholeSceneExecutionTrace;
    StrictAffineOrderedRecipeIntent StrictAffineOrderedAssessment;
    bool WholeScenePhysicalPresentationBrightnessActive;
    bool WholeScenePhysicalPresentationBrightnessNextActive;
    u16 WholeScenePhysicalPresentationBrightnessState;
    u16 WholeScenePhysicalPresentationBrightnessNextState;
    WholeSceneDebugPoisonState WholeSceneDebugPoison;
    u32 WholeSceneCurrentFramePartialComposites;
    bool WholeSceneBatchedBlend = false;
    int WindowBatchLimit = 0; // First possible OBJ row during WIN0/1, zero if unbatched.
    u32 WholeScenePreviousFramePartialComposites;
    u32 WholeSceneHybridFragmentationGuardFrames;
    u32 WholeSceneCurrentFragmentationGuardFrames;
    u32 WholeSceneCaptureBackedHandoffGuardFrames;
    bool WholeSceneHybridFragmentationGuardTripped;
    bool WholeSceneCurrentFragmentationGuardTripped;
    bool WholeSceneFullFrameFinalizerUnsafeFrame;
    WholeSceneNativeProductLedger NativeProducts;
    int NativeBGCaptureEnd = 0;

    struct DeferredScanlineStrictAffinePlan
    {
        DeferredScanlineStrictAffineAssessment Assessment;
        u32 VisibleBGMask = 0;
        u32 AffineBGMask = 0;
        u32 TextBGMask = 0;
        bool OBJVisible = false;
        bool HasAffineOBJ = false;
        bool HasOrdinaryOBJ = false;
        bool RequiresResolvedOrdinaryOBJ = false;
        u64 RequiredChannels = 0;
        u32 SourceEpochCount = 0;
        int FirstSourceTransitionY = -1;
        u64 FirstRowSourceGeneration = 0;
        u64 LiveSourceGeneration = 0;
    };
    struct DeferredStrictAffineHistoricalSourceEpoch
    {
        bool Valid = false;
        bool Attempted = false;
        int YStart = 0;
        int YEnd = 0;
        u32 NativeBGMask = 0;
        u32 EnhancedBGMask = 0;
        u32 BGClampMask = 0;
        u64 SourceGeneration = 0;
        u64 SpriteGeneration = 0;
        u64 BGLayerGeneration[4] {};
        u64 ArtworkGeneration[4] {};
        StrictAffineSourceEnhancementDecision SourceEnhancement =
            StrictAffineSourceEnhancementDecision::Disabled;
        int SourceModelIndex = -1;
    } DeferredStrictAffineHistoricalSourceEpochs
        [DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs];
    u32 DeferredStrictAffineHistoricalSourceEpochCount = 0;
    bool DeferredStrictAffineHistoricalSourceEpochOverflow = false;
    bool WholeSceneOverlayEndpointsValid;
    GLuint WholeSceneOverlayEndpointSourceTex {};

    struct CaptureBackedRouteProductWrite
    {
        int RouteSlot = -1;
        GLuint SourceTex = 0;
        CaptureBackedRouteProductIdentity Identity;
        int YStart = 0;
        int YEnd = 192;
        WholeSceneCaptureProductPresentationClass PresentationClass =
            WholeSceneCaptureProductPresentationClass::None;
    };

    struct CaptureBackedRouteProductLookup
    {
        GLuint Tex = 0;
        bool Valid = false;
        CaptureBackedRouteProductLookupSource Source = CaptureBackedRouteProductLookupSource::None;
        CaptureBackedRouteProductIdentity Identity;
        u64 CapturedEventSerial = 0;
        u32 StableFrames = 0;
        WholeSceneCaptureProductPresentationClass PresentationClass =
            WholeSceneCaptureProductPresentationClass::None;
    };

    struct HandoffCaptureProductAssessment
    {
        HandoffCaptureResolution Resolution;
        GLCaptureProductResolution Product;
        GLCaptureProductTraceIdentity TraceIdentity;
        CaptureBackedRouteProductLookup RouteProduct;
    };

    struct SourceAMixedCaptureBackedOBJOverlayExecution
    {
    };

    struct SourceAMixedCaptureBackedBGExecution
    {
    };

    struct SourceADirectProductExecution
    {
        const SourceACaptureReplacementExecutionInput* Input = nullptr;
        const SourceACaptureProductAssessment* Assessment = nullptr;
    };

    struct SourceABackgroundOverlayExecution
    {
        const SourceACaptureReplacementExecutionInput* Input = nullptr;
    };

    struct SourceAUnavailableExecution
    {
        const SourceACaptureReplacementExecutionInput* Input = nullptr;
    };

    struct CaptureEpochCurrentOverlayExecution
    {
        const CaptureEpochOverlayExecutionInput* Input = nullptr;
    };

    struct CaptureBackedOverlayFallbackExecution
    {
        bool FinalizeFullFrame = false;
    };

    struct CaptureBackedCurrentExecution
    {
        WholeSceneCurrentPathReason Reason =
            WholeSceneCurrentPathReason::DirectCurrent;
    };

    struct HandoffDirectProductExecution
    {
        HandoffCaptureProductAssessment Assessment;
        int RouteSlot = -1;
        CaptureBackedRoutePresentationMode PresentationMode =
            CaptureBackedRoutePresentationMode::None;
        CaptureBackedHandoffReuseReason ReuseReason =
            CaptureBackedHandoffReuseReason::None;
        u64 BackgroundEpochSerial = 0;
        u32 CaptureBank = 0xFFFFFFFFu;
        u32 Source3DSceneHash = 0;
        u32 CapturePresentationHash = 0;
        u32 CurrentPresentationHash = 0;
    };

    struct HandoffBackgroundOverlayExecution
    {
        WholeSceneCaptureRequest Request;
        HandoffBackgroundChoice Background;
        HandoffCaptureProductAssessment Assessment;
        int RouteSlot = -1;
    };

    struct HandoffHybridCompositeExecution
    {
        WholeSceneCaptureRequest Request;
        HandoffBackgroundChoice Background;
    };

    using PreparedCaptureBackedExecution = std::variant<
        std::monostate,
        SourceAMixedCaptureBackedOBJOverlayExecution,
        SourceAMixedCaptureBackedBGExecution,
        SourceADirectProductExecution,
        SourceABackgroundOverlayExecution,
        SourceAUnavailableExecution,
        CaptureEpochCurrentOverlayExecution,
        CaptureBackedOverlayFallbackExecution,
        CaptureBackedCurrentExecution,
        HandoffDirectProductExecution,
        HandoffBackgroundOverlayExecution,
        HandoffHybridCompositeExecution>;

    struct CaptureBackedRouteState
    {
        bool Handoff3DValid = false;
        bool HasCapturedPhase = false;
        CaptureBackedHandoffRouteKey HandoffLatchedKey;
        CaptureBackedRoutePresentationState Presentation;
        CaptureBackedRouteProductState Product;
        CaptureBackedRouteEventProductState EventProduct;
        CaptureBackedRoutePendingEventState PendingEvent;
    };

    struct CaptureBackedHandoffFrameState
    {
        CaptureBackedHandoffRouteKey CurrentKey;
        CaptureBackedHandoffReuseReason ReuseDecision = CaptureBackedHandoffReuseReason::None;
        u32 FrameSerial = 0;
        bool BackgroundUpdated = false;
        u8 CurrentSlot = 0;
    };

    CaptureBackedHandoffFrameState CaptureBackedHandoff;
    CaptureBackedRouteState CaptureBackedRoute[kCaptureBackedHandoffRouteSlots];

    WholeSceneUpdateTimingState WholeSceneUpdateTiming;

    WholeSceneUpdateDebugTrace WholeSceneCurrentUpdateDebugTrace;
    WholeSceneUpdateDebugTrace WholeScenePreviousUpdateDebugTrace;

    // std140 compliant config struct for the layer shader
    struct sLayerConfig
    {
        u32 uVRAMMask;
        u32 __pad0[3];
        struct sBGConfig
        {
            u32 Size[2];
            u32 Type;
            u32 PalOffset;
            u32 TileOffset;
            u32 MapOffset;
            u32 Clamp;
            u32 __pad0[1];
        } uBGConfig[4];
    } LayerConfig {};

    struct sSpriteConfig
    {
        u32 uVRAMMask;
        u32 __pad0[3];
        s32 uRotscale[32][4];
        struct sOAM
        {
            s32 Position[2];
            s32 Flip[2];
            s32 Size[2];
            s32 BoundSize[2];
            u32 OBJMode;
            u32 Type;
            u32 PalOffset;
            u32 TileOffset;
            u32 TileStride;
            u32 Rotscale;
            u32 BGPrio;
            u32 Mosaic;
        } uOAM[128];
    } SpriteConfig {};

    struct EnhancedOBJSourceKey
    {
        u64 SourceGeneration = 0;
        u32 Type = 0;
        u32 Width = 0;
        u32 Height = 0;
        u32 PalOffset = 0;
        u32 TileOffset = 0;
        u32 TileStride = 0;
        u32 Algorithm = 0;
        u32 SourceEnhancement = 0;
        u32 SourceScale = 0;
        u32 EnhancementVersion = 0;
        u64 ConnectedSourceHash = 0;

        bool operator==(const EnhancedOBJSourceKey& other) const
        {
            return SourceGeneration == other.SourceGeneration &&
                   Type == other.Type && Width == other.Width &&
                   Height == other.Height && PalOffset == other.PalOffset &&
                   TileOffset == other.TileOffset &&
                   TileStride == other.TileStride &&
                   Algorithm == other.Algorithm &&
                   SourceEnhancement == other.SourceEnhancement &&
                   SourceScale == other.SourceScale &&
                    EnhancementVersion == other.EnhancementVersion &&
                    ConnectedSourceHash == other.ConnectedSourceHash;
        }
    };

    EnhancedOBJSourceKey EnhancedOBJSourceKeys[128] {};
    EnhancedOBJSourceKey OpaqueOBJAssemblyKeys[128] {};
    bool OpaqueOBJAssemblyValid[128] {};
    std::string OpaqueOBJAssemblyDescription;
    u64 ConnectedOBJSourceHashes[128] {};
    u8 ConnectedOBJSourcePartnerPlusOne[128] {};
    s32 EnhancedOBJSourceRegions[128][4] {};
    u64 EnhancedOBJSourceValidMask[2] {};
    struct
    {
        EnhancedOBJSourceKey Keys[128] {};
        u32 Rotscale[128] {};
        u8 IdentityGrace[128] {};
        u64 Mask[2] {};
    } SemanticAffineOBJRoles;
    u64 SpriteSourceGeneration = 1;
    // Exact input to SpritePreShader, tracked separately from the global
    // generation used by scanline/history ownership. No GPU readback or hash
    // collision can authorize reuse of changed artwork.
    std::vector<u8> UploadedOBJVRAM;
    u16 UploadedOBJPalette[256 * 17] {};
    std::vector<u32> SpriteArtworkPixels[128];
    u64 SpriteArtworkGeneration[128] {};
    u64 SpriteArtworkSerial = 0;
    int SpriteOAMIndex[128] {};
    int NumSprites {};
    bool SpriteUseMosaic {};

    struct sScanlineConfig
    {
        struct sScanline
        {
            s32 BGOffset[4][4];     // xy: native offsets, zw: optional affine presentation deltas.
            s32 BGRotscale[2][4];
            u32 BackColor;          // 96
            u32 WinRegs;            // 100
            u32 WinMask;            // 104
            u32 OBJWindowEnabled; // bit 0: enabled; bit 1: no masks; bits 2/3/4/5: clear left/right/top/bottom
            s32 WinPos[4];
            u32 BGMosaicEnable[4];
            s32 MosaicSize[4];
            // Compositor state is captured per row so deferred full-frame
            // reconstruction uses the state that produced that row rather
            // than the register values left at VBlank.
            u32 BGPrio[4];
            u32 EnableOBJ;
            u32 Enable3D;
            u32 BlendCnt;
            u32 BlendEffect;
            u32 BlendCoef[4];

            bool HasDirect3D() const { return Enable3D && BGPrio[0] < 4; }
        } uScanline[192];
    } ScanlineConfig {};

    struct
    {
        int Line = -2;
        u32 Display {};
        u16 Control[2] {};
        bool ScreenSwap {};
        u16 MasterBrightness {};
    } PreviousAffineScanline;

    struct sSpriteScanlineConfig
    {
        s32 uMosaicLine[192] {};
    } SpriteScanlineConfig {};

    struct sCompositorConfig
    {
        u32 uBGPrio[4] {};
        u32 uEnableOBJ {};
        u32 uEnable3D {};
        u32 uBlendCnt {};
        u32 uBlendEffect {};
        u32 uBlendCoef[4] {};
    } CompositorConfig {};

    // Immutable consumed bitmap rows. Only the sub-engine composed fallback
    // can defer here; emulated DMA and VRAM uploads retain their original timing.
    std::vector<u8> BitmapRowBytes;
    std::unique_ptr<sScanlineConfig> BitmapRowScanlines;
    u64 BitmapRowGenerations[192][4] {};
    u32 BitmapRowMapping[32] {};
    int BitmapRowLayer = -1, BitmapRowEnd = 0, BitmapRowStride = 0;
    bool BitmapRowCandidate = false, BitmapRowDeferred = false, BitmapRowRendering = false;
    GLuint BitmapRowVRAMTex = 0, BitmapRowColorTex = 0, BitmapRowFB = 0;
    bool EnsureBitmapRowTargets();
    int BitmapRowSource(int layer, int line) const;
    void CaptureBitmapRow(int line, const u8* vram, u32 mask);
    bool CanContinueBitmapRows(const u8* vram, u32 mask) const;
    void PrepareBitmapRowRender(int end);
    void FlushBitmapRowsBeforeGap(int nextLine);
    // Valid only between consecutive draws of the same overlay endpoint group.
    bool EndpointScanlinesBound = false;
    void UploadCompositorScanlines(int first, int end);
    void ObserveCopiedCaptureRow(int line, const u8* vram, u32 mask);
    bool RenderCopiedCaptureOverlay();
    CopiedCaptureFrameProof CopiedBitmapProof;
    int CopiedBitmapLayer = -1;
    u64 CopiedBitmapOtherSources[4] {};
    std::array<u32, 12> CopiedBitmapPresentation {};
    std::array<u32, 12> CopiedBitmapPresentationState() const;
    GLuint CopiedBitmapEndpointTex[2] {};
    int CopiedBitmapEndpointScale = 0;
    u64 CopiedBitmapAppliedGeneration = 0, CopiedBitmapAppliedEvent = 0;
    int CopiedBitmapAppliedBank = -1;

    int LastLine {};

    bool UnitEnabled {};

    u32 DispCnt {};
    u8 LayerEnable {};
    u8 OBJEnable {};
    u8 ForcedBlank {};
    u16 BGCnt[4] {};
    u16 BlendCnt {};
    u8 EVA {}, EVB {}, EVY {};

    u32 BGVRAMRange[4][4] {};
    GLBGVRAMUploadCache BGVRAMUploadCache;
    NonStupidBitField<1024> PendingTextBGWrites;
    bool JoinedTextBGRows = false;
    bool CanDeferTextBGWrites(int line, const u8* vram, u32 bytes) const;
    u8 WideCoverUnstableBGMask = 0;
    WidePatternPermissions BannerPermissions{};
    std::array<u8,192> LetterboxEdgeOBJ{};

    bool LayerConfigDirty {};
    u8 DeferredLayerPrerenderDirty;
    int DeferredLayerPrerenderFirstRow[4];
    int DeferredLayerPrerenderLastRow[4];

    int LastSpriteLine {};
    u16 OAM[512] {};
    struct SpriteBand
    {
        u16 Attributes[512];
        int End;
    };
    // Short OAM histories share the live artwork. Never replay against
    // another palette, VRAM layout or tile revision.
    std::array<SpriteBand, 4> SpriteBands {};
    unsigned SpriteBandCount = 0;
    bool SpriteBandsInvalid = false;
    u64 FirstSpriteGeneration = 0;
    u32 WideOBJWindowProofBits = 0;

    u32 SpriteDispCnt {};
    bool SpriteConfigDirty {};
    bool SpriteDirty {};
    bool SpriteVRAMPending {};

    u16 TempPalBuffer[256 * (1 + (4*16))] {};

    bool IsScreenOn() const;
    std::string DescribeWholeSceneScaleState(WholeScene2DDebugReadContext* context = nullptr) const;
    std::string BuildWholeSceneScaleStateDescription() const;
    void AppendWholeSceneModeStatus(std::string& status) const;
    void AppendWholeSceneRenderTrace(std::string& status) const;
    void AppendWholeSceneDisplayStateTrace(std::string& status) const;
    void AppendWholeSceneBitmapFMVTrace(std::string& status) const;
    void AppendWholeSceneTextureStatsTrace(std::string& status) const;
    void AddWholeSceneUpdateTiming(WholeSceneUpdatePhaseTiming& phase, u64 elapsedUS);
    void AppendWholeSceneUpdateTimingCSVHeader(std::string& header, const char* prefix) const;
    void AppendWholeSceneUpdateTimingCSVRow(std::string& row) const;
    bool IsWholeSceneHybridFragmentationGuardActive() const;
    bool IsWholeSceneCurrentFragmentationGuardActive() const;
    bool IsWholeSceneHybridPresentationGuardActive(int ystart, int yend) const;
    bool CanBypassWholeSceneHybridPresentationGuardForDirect2D(int ystart, int yend) const;
    bool ShouldUseWholeSceneHybridOverlayForSuppressedDirect3DAlphaBlend() const;
    bool IsWholeSceneCaptureBackedHandoffGuardActive() const;
    bool IsWholeSceneCaptureBackedHandoffCandidate() const;
    bool ShouldUseWholeSceneCaptureBackedHandoffForRange(int ystart, int yend) const;
    void UpdateWholeSceneCaptureBackedHandoffGuard();
    CaptureBackedHandoffPhase CurrentCaptureBackedHandoffPhase() const;
    CaptureBackedHandoffRouteKey BuildCaptureBackedHandoffRouteKey(int ystart, int yend) const;
    int BeginCaptureBackedHandoffRoute(int ystart, int yend);
    int CaptureBackedHandoffRouteSlot(const CaptureBackedHandoffRouteKey& key) const;
    bool CurrentCaptureEventMatchesHandoffRoute(int slot) const;
    bool CurrentCaptureEventIsFreshForHandoffRoute(int slot) const;
    bool IsStableCaptureBackedHandoffLiveUpdate(const CaptureBackedHandoffRouteKey& key) const;
    bool CanReuseCaptureBackedHandoffSnapshot(const CaptureBackedHandoffRouteKey& key,
                                              int slot,
                                              CaptureBackedHandoffReuseReason& reason) const;
    void ClearCaptureBackedRouteProductState(int slot);
    void ClearCaptureBackedRouteState(int slot);
    void LatchCaptureBackedHandoffSnapshot(int slot, const CaptureBackedHandoffRouteKey& key);
    void MarkCaptureBackedRouteCapturedPhase(int slot);
    void InvalidateCaptureBackedHandoffSnapshot(int slot = -1);
    void UpdateCaptureBackedRoutePresentation(int slot,
                                              CaptureBackedRoutePresentationMode mode,
                                              u64 serial,
                                              u32 captureBank,
                                              u32 source3DSceneHash,
                                              u32 sourcePresentationHash,
                                              u32 currentOverlayPresentationHash = 0);
    bool StoreCaptureBackedRouteProduct(const CaptureBackedRouteProductWrite& write);
    bool StoreRawCaptureBackedRouteProduct(int routeSlot,
                                           GLuint sourceTex,
                                           u64 backgroundEpochSerial,
                                           u64 source3DSerial,
                                           u32 source3DSceneHash,
                                           u32 captureBank,
                                           u32 capturePresentationHash,
                                           u32 currentOverlayPresentationHash,
                                           int ystart,
                                           int yend);
    bool StoreCurrentOverlayCaptureBackedRouteProduct(int routeSlot,
                                                      GLuint sourceTex,
                                                      u64 backgroundEpochSerial,
                                                      u64 source3DSerial,
                                                      u32 source3DSceneHash,
                                                      u32 captureBank,
                                                      u32 capturePresentationHash,
                                                      u32 currentOverlayPresentationHash,
                                                      int ystart,
                                                      int yend);
    void NoteCaptureBackedRouteProductCaptured(int slot,
                                               u64 captureEventSerial,
                                               u32 captureBank,
                                               u32 capturePresentationHash,
                                               u64 source3DSerial,
                                               u32 source3DSceneHash);
    CaptureBackedRouteProductLookup FindCaptureBackedRouteProductForEvent(
        const CaptureBackedRouteProductEventQuery& query) const;
    CaptureBackedRouteProductLookup FindCaptureBackedRouteProductForSource3DScene(
        const CaptureBackedRouteProductEventQuery& query) const;
    CaptureBackedRouteProductLookup FindCaptureBackedRouteProductForState(
        const CaptureBackedRouteProductStateQuery& query) const;
    bool TryStoreCaptureBackedRouteEventProduct(int slot);
    VisibleOBJCaptureDebug BuildVisibleOBJCaptureDebug() const;
    int VisibleSingleDisplayCaptureBank() const;
    int VisibleSingleDisplayCaptureOBJBank() const;
    int VisibleSingleHighResCaptureBank() const;
    GLuint VisibleHighResCaptureBackgroundTex() const;
    GLuint VisibleHighResCaptureFullTex() const;
    u32 VisibleFullDisplayCaptureBGLayerMask(bool accept3DSourceA) const;
    u32 VisibleSourceAOnlyFullDisplayCaptureBGLayerMask() const;
    u32 VisibleFullDisplayCaptureFromSourceABGLayerMask() const;
    bool HasOnlyFullDisplayCaptureFromSourceABGLayers() const;
    bool HasWholeSceneHighResCaptureBackedOBJReplacement(int ystart, int yend) const;
    bool CanUseWholeSceneCaptureOnlyHighResPath(int ystart, int yend) const;
    bool IsWholeSceneStreamingBitmapFragmentationCandidate() const;
    bool IsBitmapLikeBGLayer(int layer) const;
    bool IsFullScreenBitmapBGLayer(int layer) const;
    bool DirectColorBitmapLayerCoversRange(int layer, int ystart, int yend, const u8* bgvram, u32 bgvrammask) const;
    u8 CoveredByOpaqueBitmapBGLayerMask(int ystart, int yend, const u8* bgvram, u32 bgvrammask) const;
    u32 VisibleBitmapBGLayerMask() const;
    void RecordWholeSceneLayerDirty(int line, u8 layerPreDirty);
    void RecordWholeSceneBGUploadCall();
    void RecordWholeSceneBGUploadRange(int line, int startRow, int endRow);
    void RecordWholeSceneLayerPrerender(int line, u8 layerPreDirty);
    bool DirtyBitmapSourceRowsForLayer(int layer,
                                       const NonStupidBitField<1024>& bgDirty,
                                       int& firstRow,
                                       int& lastRow) const;
    bool VisibleBitmapDirtyRowsCoveredByOpaqueUpperLayer(int layer,
                                                         int firstRow,
                                                         int lastRow,
                                                         const u8* bgvram,
                                                         u32 bgvrammask) const;
    void MarkLayerPrerenderDeferred(int layer, int firstRow = -1, int lastRow = -1);
    void ClearLayerPrerenderDeferred(u8 layerMask);
    void SyncPendingDisplayCapturesForFlatVRAMBGs();
    bool FlatVRAMLayerHasFullWholeSceneCaptureProvenance(int layer) const;
    void RecordWholeSceneVisibleBitmapDirtyRows(int layer, int line, int firstRow, int lastRow);
    void UpdateCachedRegistersAndLayerConfig(u8 layerPreDirty);
    void UploadBGVRAM(NonStupidBitField<1024>& bgDirty, int line);
    void BuildWideCoverPolicies(int ystart, int yend, u32 (&policies)[192][2],
                                u32 (*verticalPolicies)[2] = nullptr, WidePatternRows* patterns = nullptr) const;
    void UploadBGPalette(u32 paletteDirty, NonStupidBitField<64>& bgExtPalDirty);
    void PrerenderDirtyLayers(u8 layerPreDirty,
                              u8 rowLimitedBitmapMask,
                              const int rowLimitedFirstRow[4],
                              const int rowLimitedLastRow[4],
                              int line);
    bool ShouldArmWholeSceneFinalNativeFragmentationGuard(u32 partialComposites) const;
    bool ShouldArmWholeSceneCurrentFragmentationGuard(u32 partialComposites) const;
    void CountWholeScenePartialComposite(int ystart, int yend);
    void ResetWholeSceneNativeProductTracking();
    void UpdateWholeSceneTraceFrameSplitState();
    bool IsBenignMainVRAMDisplayNativeProductEligibilityTransition(
        WholeSceneScaleEligibility eligibility) const;
    void RecordWholeSceneNativeProductEligibility(WholeSceneScaleEligibility eligibility);
    void RecordWholeSceneNativeProductRenderPath(WholeSceneRenderPath path, int ystart, int yend);
    void RecordWholeSceneNativeProductChunk(
        int ystart,
        int yend,
        const WholeSceneOutputRepresentationProduct& product);
    DeferredScanlineStrictAffinePlan
        BuildDeferredScanlineStrictAffinePlan() const;
    bool HasSupportedDeferredStrictAffineRecordedState() const;
    WholeSceneOutputPlan BuildDeferredScanlineStrictAffineOutputPlan(
        const DeferredScanlineStrictAffinePlan& deferredPlan) const;
    void PromoteDeferredScanlineStrictAffine(
        WholeSceneOutputPlan outputPlan,
        const DeferredScanlineStrictAffinePlan& deferredPlan);
    DeferredStrictAffinePromotionFailure RenderDeferredScanlineStrictAffine(
        const DeferredScanlineStrictAffinePlan& deferredPlan);
    void BeginWholeScenePresentation();
    void ResetWholeSceneRenderTrace();
    HybridCleanLegacyEligibilityInputs BuildHybridCleanLegacyEligibilityInputs() const;
    u64 BuildWholeSceneRequiredChannelMask(int ystart, int yend) const;
    bool HasActiveOBJWindowParticipant() const;
    u64 BuildWholeSceneRepresentationSourceGeneration() const;
    u64 BuildWholeSceneRowSourceGeneration(
        int y,
        const u64* bgSourceGenerations = nullptr,
        u64 objSourceGeneration = 0) const;
    u64 BuildWholeSceneRowEpochIdentity(int ystart, int yend) const;
    u64 StrictAffinePlanRowEpochIdentity(int ystart, int yend) const;
    WholeScenePlanRangeFacts GatherWholeScenePlanRangeFacts(
        int ystart, int yend, bool objVisible) const;
    WholeSceneOutputPlan BuildWholeSceneOutputPlan(
        int ystart,
        int yend,
        const WholeScenePathDecisionInputs& pathInputs,
        bool finalizingFrame = false) const;
    WholeSceneCompositorRecipe BuildStrictAffineSemanticRecipeIntent(
        int ystart,
        int yend,
        bool includeOBJ = true,
        bool strictPathSelectedOverride = false) const;
    StrictAffineOrderedRecipeIntent BuildStrictAffineOrderedRecipeIntent(
        int ystart,
        int yend,
        bool strictPathSelectedOverride = false,
        bool allowNoopBrightness = false) const;
    void RecordWholeScenePresentation(WholeSceneRenderPath path,
                                     int ystart,
                                     int yend,
                                     bool highRes3D = false,
                                     bool linear3D = false,
                                     bool resolve3D = false,
                                     GLuint nativeStage3DTex = 0,
                                     bool hybridFragmentationFallback = false,
                                     bool currentFragmentationFallback = false);
    void RecordOutputPresentationMasterBrightness(WholeSceneCaptureEffectOwner owner,
                                                  u16 masterBrightness);
    HybridSourceDecisionInputs GatherWholeSceneHybridSourceFacts() const;
    void RecordWholeSceneCaptureSemantics(WholeSceneCaptureBackedPlanRole role,
                                          WholeSceneCaptureRequestKind request,
                                          WholeSceneCaptureProductKind product,
                                          WholeSceneCaptureProofKind proof,
                                          WholeSceneCaptureRenderAction action);
    static WholeSceneCaptureRequest MakeSourceAConsumerCaptureRequest(
        const SourceACaptureReplacementChoice& choice,
        WholeSceneCaptureRequestKind kind,
        int ystart,
        int yend,
        u64 captureEventSerial = 0);
    static SourceACaptureResolution MakeSourceARouteProductResolution(
        const SourceACaptureReplacementChoice& choice,
        int ystart,
        int yend);
    static SourceACaptureResolution MakeSourceABackgroundOverlayResolution(
        const SourceACaptureReplacementChoice& choice,
        int ystart,
        int yend);
    static SourceACaptureResolution MakeSourceARejectedResolution(
        const SourceACaptureReplacementChoice& choice,
        int ystart,
        int yend);
    static SourceACaptureResolution MakeSourceAFullProductResolution(
        const SourceACaptureReplacementChoice& choice,
        SourceAFullProductPresentationProof presentationProof,
        int ystart,
        int yend);
    static HandoffCaptureResolution MakeHandoffRouteProductResolution(
        const WholeSceneCaptureRequest& baseRequest,
        const CaptureBackedRouteProductLookup& routeProduct,
        u32 captureBank,
        u64 captureEventSerial,
        u64 backgroundEpochSerial,
        u32 capturePresentationHash,
        u32 currentPresentationHash);
    static HandoffCaptureResolution MakeHandoffFullProductResolution(
        const WholeSceneCaptureRequest& baseRequest,
        u32 captureBank,
        u64 captureEventSerial,
        u64 backgroundEpochSerial,
        u32 capturePresentationHash,
        u32 currentPresentationHash);
    static HandoffCaptureResolution MakeHandoffBackgroundOverlayResolution(
        const WholeSceneCaptureRequest& baseRequest,
        SourceABackgroundSource backgroundSource,
        WholeSceneCaptureAuthority authority,
        u64 backgroundEpochSerial,
        u32 capturePresentationHash,
        u32 currentPresentationHash);
    static HandoffCaptureResolution MakeHandoffHybridResolution(
        const WholeSceneCaptureRequest& baseRequest,
        SourceABackgroundSource backgroundSource,
        WholeSceneCaptureAuthority authority,
        u64 backgroundEpochSerial,
        u32 capturePresentationHash,
        bool hasHighResBackground);
    void RecordWholeSceneCaptureResolution(const WholeSceneCaptureRequest& request,
                                           WholeSceneCapturePolicyResult result);
    void RecordSourceACaptureResolution(const SourceACaptureResolution& resolution);
    void RecordHandoffCaptureResolution(const HandoffCaptureResolution& resolution);
    void RecordSourceACaptureChoiceDebug(const SourceACaptureReplacementChoice& choice);
    void RecordSourceABackgroundTrace(u64 requestBackgroundEpochSerial,
                                      SourceABackgroundSource effectiveBackgroundSource,
                                      u64 effectiveBackgroundEpochSerial,
                                      u32 capturePresentationHash);
    void RecordSourceACaptureProductTrace(u64 requestBackgroundEpochSerial,
                                          SourceABackgroundSource effectiveBackgroundSource,
                                          u64 effectiveBackgroundEpochSerial,
                                          u32 capturePresentationHash,
                                          u32 currentPresentationHash);
    void RecordSourceARouteProductTrace(const CaptureBackedRouteProductIdentity& identity,
                                        u64 capturedEventSerial,
                                        u32 stableFrames,
                                        WholeSceneCaptureProductPresentationClass presentationClass =
                                            WholeSceneCaptureProductPresentationClass::RawContent);
    void RecordSourceARouteProductTrace(const CaptureBackedRouteProductState& product);
    void RecordSourceARouteProductTrace(const SourceACaptureReplacementChoice& choice);
    static GLCaptureProductSources SourceACaptureProductSources(
        const SourceACaptureReplacementChoice& choice);
    static GLCaptureProductSources RouteCaptureProductSources(
        GLuint routeProductTex,
        WholeSceneCaptureProductPresentationClass presentationClass);
    static GLCaptureProductSources FullCaptureProductSources(GLuint fullProductTex);
    static GLCaptureProductSources BackgroundCaptureProductSources(GLuint backgroundTex);
    GLCaptureProductResolution AssessCaptureProduct(
        const WholeSceneCapturePolicyResult& result,
        const WholeSceneCaptureRequest& request,
        const GLCaptureProductSources& sources);
    void RecordChosenCaptureProductTrace(const GLCaptureProductResolution& product,
                                         const GLCaptureProductTraceIdentity& identity);
    static HandoffBackgroundChoice MakeHandoffSnapshotBackgroundChoice(GLuint texture);
    static HandoffBackgroundChoice MakeCaptureEventBackgroundChoice(
        GLuint texture,
        SourceABackgroundSource source,
        u64 backgroundEpochSerial = 0,
        u64 source3DSerial = 0,
        u32 source3DSceneHash = 0,
        u32 presentationHash = 0);
    HandoffBackgroundChoice UseActiveEpochHandoffBackground(
        int handoffSlot,
        u64 backgroundEpochSerial,
        u32 captureBank,
        u64 source3DSerial,
        u32 source3DSceneHash,
        u32 presentationHash);
    SourceACaptureProductAssessment AssessSourceACaptureProduct(
        const SourceACaptureReplacementChoice& choice,
        const SourceACaptureSelectionDecision& selection,
        SourceACaptureResolutionKind kind,
        int ystart,
        int yend);
    void RecordSourceACaptureProductAssessmentTrace(
        const SourceACaptureReplacementChoice& choice,
        const SourceACaptureProductAssessment& assessment,
        int ystart,
        int yend);
    void RecordSourceARejectedChoiceTrace(const SourceACaptureReplacementChoice& choice,
                                          int ystart,
                                          int yend);
    HandoffCaptureProductAssessment AssessHandoffRouteProduct(
        const WholeSceneCaptureRequest& baseRequest,
        const CaptureBackedRouteProductLookup& routeProduct,
        GLuint routeProductTex,
        u32 captureBank,
        u64 captureEventSerial,
        u64 backgroundEpochSerial,
        u32 capturePresentationHash,
        u32 currentPresentationHash);
    HandoffCaptureProductAssessment AssessHandoffFullProduct(
        const WholeSceneCaptureRequest& baseRequest,
        GLuint fullProductTex,
        u32 captureBank,
        u64 captureEventSerial,
        u64 backgroundEpochSerial,
        u32 capturePresentationHash,
        u32 currentPresentationHash);
    HandoffCaptureProductAssessment AssessHandoffBackgroundOverlayProduct(
        const WholeSceneCaptureRequest& baseRequest,
        SourceABackgroundSource backgroundSource,
        WholeSceneCaptureAuthority authority,
        GLuint backgroundTex,
        u64 backgroundEpochSerial,
        u32 capturePresentationHash,
        u32 currentPresentationHash);
    void RecordHandoffCaptureProductAssessmentTrace(
        const HandoffCaptureProductAssessment& assessment,
        int ystart,
        int yend);
    void RecordHandoffHybridTrace(const WholeSceneCaptureRequest& baseRequest,
                                  SourceABackgroundSource backgroundSource,
                                  WholeSceneCaptureAuthority authority,
                                  GLuint direct3DTex,
                                  bool highRes3D,
                                  u64 backgroundEpochSerial,
                                  u32 capturePresentationHash,
                                  bool hasHighResBackground,
                                  int ystart,
                                  int yend);
    void RecordCaptureEpochOverlayTrace(
        const CaptureEpochOverlayExecutionInput& input,
        int ystart,
        int yend);
    void RenderScreenWholeSceneFinalizeFinalUpscaleFullFrame();
    void RenderScreenWholeSceneFinalizeOverlayOperatorFullFrame(bool conservativeHybrid,
                                                               int ystart = 0,
                                                               int yend = 192);
    WholeSceneScaleEligibility ClassifyWholeSceneScalePath() const;
    bool CanScaleMainEngineVRAMDisplayCaptureSourceA(u32 dispmode) const;
    int MoviePlane(unsigned bank, u32 base, int height, int first, int end, int &top, int &firstSprite) const;
    int MovieBitmapBank(int ystart, int yend) const;
    bool CanUseCaptureBitmap(int bank, bool overlay, int ystart=0, int yend=192) const;
    bool CanOverlayLiveCaptureSprites(int bank) const;
    bool CanUseWholeSceneMixedSourceACaptureBGPath() const;
    bool CanUseWholeSceneMixedCaptureBackedOBJOverlayPath() const;
    bool CanUseSourceABackgroundCurrentOverlayPath() const;
    bool CanUseSourceAExactFullProductBridgePath(int ystart, int yend) const;
    bool HasOnlyCaptureBackedOBJPresentation() const;
    bool HasFullScreenSourceACaptureBackedOBJ() const;
    bool CanUseWholeSceneScalePath() const;
    bool CanUseWholeSceneLegacyPath() const;
    bool CanUseWholeSceneHighResPath() const;
    bool CanUseWholeSceneOverlayOperatorPath() const;
    bool CanBatchWholeSceneBlendChanges() const;
    int RectangularWindowBatchLimit(int line) const;
    bool CanUseWholeSceneFinalUpscalePath() const;
    bool CanUseWholeSceneNativeExactFloorPath() const;
    bool CanUsePhysicalFinalPostprocessNativeInputPath() const;
    bool CanUseWholeSceneHybridCleanLegacyCandidatePath() const;
    bool ForceHybridOverlayAssist() const;
    bool CanUseWholeSceneIdentityEquivalentAffineFallbackPath() const;
    bool CanUseWholeSceneSplitLegacyFallbackPath() const;
    bool CanUseWholeSceneFullFrameFinalizerPath() const;
    bool CanUseWholeSceneRowOwnedDeferredFinalizerPath() const;
    bool CanUseWholeSceneForegroundOverlayPath() const;
    int WholeSceneHighResLayerFilterMode() const;
    bool WholeSceneHighResLayerFilterNoWrap() const;
    int WholeSceneHighResSpriteFilterMode() const;
    StrictAffineSourceEnhancementDecision CurrentStrictAffineSourceEnhancementDecision(
        bool strictPathSelectedOverride = false) const;
    StrictAffineSourceEnhancementDecision CurrentStrictAffineOrdinaryScalingDecision(
        bool strictPathSelectedOverride = false) const;
    void RecordStrictAffineConstantBackdropUnderlayProofs(int ystart, int yend);
    int WholeSceneArtCNNModelIndex() const;

    void UpdateAndRender(int line);

    void UpdateScanlineConfig(int line);
    void LatchAffineScanlinePresentation(int line);
    void UpdateLayerConfig();
    void UpdateOAM(const u16* oam);
    void UpdateCompositorConfig(int ystart = -1, int yend = -1);

    void PrerenderSprites();
    bool TracksSpriteArtwork() const;
    void UpdateSpriteArtworkGenerations();
    u64 UpdateResolvedOrdinaryOBJArtwork(const u32* includedSprites, u64 oamHash);
    void PrerenderLayer(int layer, bool partial = false, bool advanceGeneration = true);
    void PrerenderLayerRows(int layer, int firstRow, int lastRow);

    void DoRenderSprites(int line);
    void DoRenderSpritesNative(int line);
    void RenderSpritesToLayer(int ystart, int yend,
                              int spriteFilterMode,
                              bool affineSourceEnhancementOnly,
                              bool useEnhancedSpriteSource = false,
                              GLuint targetFB = 0,
                              bool affineOnly = false,
                              int targetScale = 0,
                              bool linearEnhancedSource = false,
                              bool excludeOrdinaryEquivalentAffine = false,
                              bool xbrzPresentationOnly = false,
                              int affineOBJPresentationCoverageMode = 0,
                              const u32* includedSpriteMask = nullptr,
                              bool orderedPresentationBand = false,
                              const int* assembledSlots = nullptr,
                              bool localizedCoverage = false);
    void RenderSprites(bool window, int ystart, int yend,
                       bool affineOnly = false,
                       bool excludeOrdinaryEquivalentAffine = false,
                       const u32* includedSpriteMask = nullptr,
                       bool backToFront = false);
    bool IsOrdinaryEquivalentAffineSprite(int sprite) const;
    void UpdateSemanticAffineOBJRoleContinuity();
    bool IsSemanticAffineOBJRole(int sprite) const;
    void GetOrdinaryEquivalentAffineSpriteMask(u32 (&mask)[4]) const;
    bool RenderOrdinaryOBJBandProducts(
        const WholeSceneOBJBandClassification& classification,
        int ystart,
        int yend,
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex,
        const WholeSceneOBJOperandPlan* operandPlan = nullptr);
    bool EnsureResolvedOrdinaryOBJNativeLayer();
    bool RenderResolvedOrdinaryOBJProduct(
        int ystart,
        int yend,
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex,
        bool separateWindow = false);
    bool PrepareLocalizedOrdinaryOBJ(int left, int top, int right, int bottom, int model);
    void RenderResolvedOBJMerge(GLuint semanticOBJLayerTex);
    void RenderOrdinaryOBJBandPresentation(GLuint baseTex,
                                            GLuint targetFB,
                                            int ystart,
                                            int yend,
                                            int bandIndex = 0,
                                            GLuint presentationTex = 0,
                                            bool useSeparateCoverage = false,
                                            bool useSubpixelPresentation = false,
                                            bool usePremultipliedPresentation = false,
                                            int objPriority = -1);
    void RenderOrdinaryOBJSpecialComposite(GLuint baseTex,
                                            GLuint targetFB,
                                            int ystart,
                                            int yend,
                                            int presentationIndex = -1,
                                            int objPriority = -1,
                                            bool useSubpixelPresentation = false);

    struct OrderedOBJPresentationPolicy
    {
        int SpriteFilterMode = 0;
        bool UseEnhancedSource = false;
        bool LinearSubpixelSource = false;
        int OutputGridCoverageMode = 0;
        int SubpixelCoverageMode = 0;
    };
    OrderedOBJPresentationPolicy BuildOrderedOBJPresentationPolicy(
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        bool enhancedOBJReady,
        bool reconstructedContour) const;
    GLuint RenderOrderedOBJPresentationRecipe(
        const WholeSceneCompositorRecipe& recipe,
        std::size_t firstOperand,
        int ystart,
        int yend,
        const OrderedOBJPresentationPolicy& policy);
    bool CopyOrderedOBJPresentationResult(GLuint sourceTex,
                                          GLuint targetTex,
                                          int ystart,
                                          int yend);

    EnhancedOBJSourceKey BuildEnhancedOBJSourceKey(
        int sprite,
        StrictAffineSourceEnhancementDecision sourceEnhancement =
            StrictAffineSourceEnhancementDecision::Disabled) const;
    bool IsEnhancedOBJSourceValid(int sprite,
                                  const EnhancedOBJSourceKey& key) const;
    void MarkEnhancedOBJSourceValid(int sprite,
                                    const EnhancedOBJSourceKey& key);
    void InvalidateEnhancedOBJSources();
    bool EnsureEnhancedOBJTextures(int sourceScale);
    bool RenderCuNNyRGB2x(int modelIndex, GLuint sourceTex, GLuint targetTex,
                          int sourceWidth, int sourceHeight);
    bool RenderCuNNyRGBAtScale(int modelIndex, GLuint sourceTex,
                               GLuint targetTex, int sourceWidth,
                               int sourceHeight, int sourceScale);
    bool RenderNNEDI3RGBAtScale(GLuint sourceTex, GLuint targetTex,
                                int sourceWidth, int sourceHeight,
                                int sourceScale,
                                bool alphaOnly = false,
                                bool premultipliedRGB = false);
    bool RenderStrictAffineCachedRGB(
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex,
        GLuint sourceTex,
        GLuint targetTex,
        int sourceWidth,
        int sourceHeight,
        int sourceScale);
    bool EnsureStrictAffineSupersampleTargets(int width, int height);
    bool RebuildEnhancedOBJSource(
        int sprite,
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex,
        const ConnectedOBJSourcePair* pair = nullptr,
        const std::vector<int>* assembly = nullptr, int assemblySlot = -1);
    bool PrepareOpaqueOBJAssemblies(u32* spriteMask, int* slots,
                                   int ystart, int yend);
    bool PrepareStrictAffineEnhancedOBJSources(
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex, int ordinaryMarker = -1);
    bool EnsureEnhancedBGLayerTexture(int layer, int width, int height);
    bool CopyHistoricalBGLayer(
        int epoch, int layer, int width, int height);
    bool EnsureDeferredStrictAffineHistoricalEnhancedBGLayerTexture(
        int epoch, int layer, int width, int height);
    void PreserveDeferredStrictAffineHistoricalSourceEpoch(
        int line,
        u8 layerPreDirty,
        u8 registerLayerPreDirty,
        u8 vramLayerPreDirty,
        u8 paletteLayerPreDirty,
        u8 deferredLayerPreDirty);
    struct HistoricalTextBatch
    {
        int Layer = -1;
        int Count = 0;
        u32 First = 0;
    };
    bool PrepareHistoricalTextBatch(u32 textMask, StrictAffineSourceEnhancementDecision sourceEnhancement,
                                    int sourceModelIndex, HistoricalTextBatch& batch);
    bool PrepareDeferredStrictAffineHistoricalEnhancedBGs(
        int epochIndex, int enhancedSlot, u32& enhancedMask, u32 requiredBGMask, StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex);
    bool IsEnhancedBGLayerCurrent(int layer, int sourceScale, u32 algorithm,
                                  bool precomposeBackdrop, u32 backdropColor,
                                  StrictAffineSourceEnhancementDecision sourceEnhancement) const;
    bool EnsureEnhancedBGScratchTextures(int width, int height,
                                         int sourceScale);
    bool RebuildEnhancedBGLayer(
        int layer,
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex,
        int sourceScaleOverride = 0,
        u32 affineConstantBackdropPrecomposeMask = 0,
        bool allowTextBG = false,
        u32 backdropOverride = ~0u);
    bool ReconstructEnhancedBGSource(
        GLuint sourceFB, GLuint targetFB, int width, int height, bool clamp,
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex, int sourceScale, bool precomposeBackdrop,
        u32 backdropColor);
    u32 PrepareStrictAffineEnhancedBGSources(
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex,
        int sourceScaleOverride = 0,
        bool recordTrace = true,
        u32 affineConstantBackdropPrecomposeMask = 0,
        u32 additionalTextBGMask = 0,
        u32 enabledBGMaskOverride = 0,
        u32 backdropOverride = ~0u);

    void RenderCompositorPass(GLuint outputFB, GLuint objLayerTex,
                              int viewportW, int viewportH,
                              int ystart, int yend,
                              int compositorScale,
                              int layerFilterMode,
                              bool layerFilterNoWrap,
                              bool objNativeResolution,
                              bool debugTint,
                              GLuint direct3DTex = 0,
                              GLuint direct3DCoverageTex = 0,
                              bool forceOBJDisabled = false,
                              bool preserveCompositorConfig = false,
                              GLuint capture128Tex = 0,
                              GLuint capture256Tex = 0,
                              bool affineSourceEnhancementOnly = false,
                              u32 enhancedBGMask = 0,
                              bool useEnhancedOBJPresentationCoverage = false,
                              bool linearEnhancedBGSource = false,
                               bool bilinearAffineBGPresentation = false,
                               u32 affineConstantBackdropProofMask = 0,
                               u32 enhancedBGCoverageMask = 0,
                               GLuint xbrzPresentationOBJLayerTex = 0,
                               bool debugSelector = false,
                               int direct3DEndpointMode = 0,
                               bool useScanlineCompositorState = false,
                               u32 reconstructedBGCandidateMask = 0,
                               const GLuint* bgLayerTexOverride = nullptr,
                               const GLuint* bgLayerMetaTexOverride = nullptr,
                               const GLuint* enhancedBGLayerTexOverride = nullptr,
                               bool presentationContourPremultiplied = false,
                               bool resolvedOrdinaryUnderlay = false, bool cachedAffineArtwork = false,
                               bool sharedUniforms = false);
    void RenderNativePrepass(int ystart, int yend, bool movieMask = false);
    bool BoundAlignedSpriteArtwork(LocalizedOBJFootprint& footprint) const;
    bool TryRenderLocalizedAffineSprites(int ystart, int yend, StrictAffineSourceEnhancementDecision sourceEnhancement,
                                         bool baseReady = false, bool historicalBG = false);
    void RenderScreenPhysicalFinalPostprocessNativeInput(int ystart, int yend);
    void PrepareFinalUpscaleNative3DInput(GLuint& direct3DTex,
                                          GLuint& direct3DCoverageTex,
                                          bool& highRes3D);
    void RenderNativeLayerDebugView(int debugLayer) const;
    bool HasWindowedAffineFilterInput(int ystart, int yend) const;
    void RenderNativeExactFinal(int ystart, int yend, bool debugTint = false, GLuint direct3DTex = 0, GLuint direct3DCoverageTex = 0, bool windowedAffineFilterInput = false);
    void RenderNativeExactFinalToTexture(GLuint targetTex, int ystart, int yend, bool debugTint = false, GLuint direct3DTex = 0, GLuint direct3DCoverageTex = 0, bool preserveCompositorConfig = false, GLuint capture128Tex = 0, GLuint capture256Tex = 0, bool forceOBJDisabled = false, GLuint objLayerTex = 0, int direct3DEndpointMode = 0, bool windowedAffineFilterInput = false);
    void RenderNativeResolvedExactFinalToTexture(GLuint targetTex, GLuint direct3DTex, GLuint coverageTex = 0);
    void RenderNativeUpscale(int ystart, int yend);
    void RenderNativeFinalUpscale(GLuint sourceTex);
    void RenderNativeFinalUpscaleToTexture(GLuint sourceTex, GLuint targetTex);
    bool CanRenderCurrentOverlayForCaptureSource(u32 sourceLayerEnable,
                                                 u32 sourceBGMode,
                                                 u32 sourceVisibleBitmapMask,
                                                 bool sourceDirect3DVisible) const;
    u32 CapturePresentationHash() const;
    bool CanUseCaptureEpochBackgroundForLiveOverlay(int ystart, int yend, int& routeSlot) const;
    bool RenderCurrentOverlayOverHighResBackgroundToTexture(GLuint targetTex,
                                                            GLuint highResBackgroundTex,
                                                            int ystart,
                                                            int yend,
                                                            bool applyMasterBrightness = false,
                                                            GLuint* rawCompositeTex = nullptr,
                                                            bool* outputMasterBrightnessApplied = nullptr,
                                                            bool bitmapOverlay = false);
    bool TryPromoteTwoPartAffineOBJPresentation(GLuint targetTex,
                                                GLuint highResBackgroundTex,
                                                GLuint nativeDirect3DCoverageTex,
                                                int ystart,
                                                int yend);
    bool ApplyMasterBrightnessToTexture(GLuint targetTex,
                                        GLuint sourceTex,
                                        int width,
                                        int height,
                                        int ystart,
                                        int yend,
                                        u16 masterBrightness);
    bool RenderCurrentLayersOverHighResCaptureBGToTexture(GLuint targetTex,
                                                          int ystart,
                                                          int yend);
    bool RenderCurrentBGOverlayOverHighResCaptureOBJToTexture(GLuint targetTex,
                                                              int ystart,
                                                              int yend);
    void RenderNativeResolveToTexture(GLuint targetTex,
                                      int ystart,
                                      int yend,
                                      bool debugTint,
                                      bool useExactFinalFallback,
                                      bool useForegroundOverlay);
    GLuint ResolveDirect3DToNative(GLuint sourceTex = 0);
    bool UpdateCaptureBackedHandoff3DSnapshot(GLuint sourceTex);
    void PoisonWholeSceneDebugTexture(GLuint texture, int width, int height, bool forceAlphaOpaque);
    void EnsureWholeSceneOverlayEndpoints(GLuint nativeDirect3DTex);
    void RenderOverlay3DEndpoint(GLuint targetTex, GLuint nativeDirect3DTex, bool whiteEndpoint);
    bool RenderStrictAffineOperandExcludedOverlayBase(
        int ystart,
        int yend,
        const WholeSceneOperandExcludedOverlayRecipe& recipe,
        GLuint highResDirect3DTex,
        u64& excludedOAMHash);
    bool CanCompositeDirect3DOverBitmap() const;
    enum class OverlayOperator { BlackWhite, Direct3D, CaptureResponse, Direct3DOverBitmap };
    void RenderOverlayComposite(GLuint overlayBlackTex,
                                GLuint overlayWhiteTex,
                                GLuint direct3DTex,
                                bool conservativeHybrid = false,
                                GLuint hybridForegroundTex = 0,
                                GLuint hybridNativeFallbackTex = 0,
                                GLuint hybrid2DBaseTex = 0,
                                GLuint hybridLegacyCandidateTex = 0,
                                bool useHybridLegacyCandidate = false,
                                GLuint nativeRole3DTex = 0,
                                GLuint targetTex = 0,
                                bool forceDebugTint = false,
                                int hybridDebugMode = 0,
                                int ystart = 0,
                                int yend = 192,
                                bool direct3DPresentationSpace = false,
                                bool straightDirect3DColor = false,
                                GLuint overlayOpaqueWhiteTex = 0,
                                GLuint native3DSemanticsTex = 0,
                                GLuint native3DOperatorTex = 0,
                                OverlayOperator operation = OverlayOperator::BlackWhite,
                                int presentationScale = 0,
                                bool useConfiguredDebugTint = true);
    void RenderOverlayDebugTexture(GLuint targetTex,
                                   int width,
                                   int height,
                                   GLuint overlayBlackTex,
                                   GLuint overlayWhiteTex,
                                   GLuint direct3DTex,
                                   GLuint nativeFinalTex,
                                   int debugMode);
    void RenderNativeMetaCoverage(int ystart, int yend);
    void RenderFullscreenPassToTexture(GLuint shader, GLuint targetTex, int width, int height, GLuint source0, GLuint source1);
    void RenderFullscreenPass(GLuint shader, GLuint outputFB, int width, int height, GLuint source0, GLuint source1);
    void RenderArtCNNComputePass(const ArtCNNWorkspace& work, GLuint shader, GLuint targetTex, int pass);
    bool RenderArtCNN2x(int modelIndex, GLuint sourceTex, GLuint targetTex);
    bool RenderArtCNNRGBAtScale(int modelIndex, GLuint sourceTex,
                                GLuint targetTex, int sourceWidth,
                                int sourceHeight, int sourceScale);
    bool RenderArtCNN2xGuarded(int modelIndex, GLuint sourceTex, GLuint targetTex, bool secondLayer);
    void RenderSpline36(GLuint sourceTex, GLuint targetTex, int width, int height,
                        float sourceShiftX = 0.0f,
                        float sourceShiftY = 0.0f,
                        bool transparentSourceAware = false,
                        bool boundedCoverageAlpha = false,
                        bool resolvePremultipliedRGB = false,
                        GLuint coverageSource = 0);
    bool RenderNNEDI32x(GLuint sourceTex, GLuint targetTex,
                        bool predictAlpha = false);
    bool RenderNNEDI32xGuarded(GLuint sourceTex, GLuint targetTex, bool secondLayer);
    void RenderXBRZ(GLuint sourceTex, GLuint targetTex);
    void RenderXBRZGuarded(GLuint sourceTex, GLuint targetTex, bool secondLayer);
    bool EnsureXBRZInfoTexture(int width, int height);
    bool RenderXBRZAtScale(GLuint sourceTex, GLuint targetTex,
                           int sourceWidth, int sourceHeight,
                           int sourceScale);
    void RenderNNEDI3ComputePass(GLuint shader, GLuint sourceTex, GLuint targetTex,
                                 int sourceWidth, int sourceHeight,
                                 bool predictAlpha = false,
                                 bool alphaOnly = false,
                                 bool boundedCoverageAlpha = false,
                                 bool premultiplyInput = false);
    void RenderCuNNyComputePass(GLuint shader, GLuint sourceTex, GLuint baseTex, GLuint targetTex,
                                int sourceWidth, int sourceHeight,
                                int nativeWidth, int nativeHeight);
    bool RenderCuNNy2x(int modelIndex, GLuint sourceTex, GLuint targetTex);
    bool RenderCuNNy2xGuarded(int modelIndex, GLuint sourceTex, GLuint targetTex, bool secondLayer);
    bool PrepareStrictAffineOrdinaryOBJNativeStack(
        StrictAffineSourceEnhancementDecision sourceEnhancement,
        int sourceModelIndex,
        int ystart,
        int yend);
    void RenderStrictAffineOrdinaryOBJComposite(int ystart, int yend,
                                                u32 nativeStackBGMask,
                                                GLuint baseTex,
                                                GLuint targetFB,
                                                bool buildAffineUnderlay);
    void RenderStrictAffineMaskedOBJMask(int ystart, int yend,
                                         u32 ownerMask = 0);
    void RenderStrictAffineMaskedOBJMLAA(int ystart, int yend,
                                         GLuint sourceTex, GLuint targetFB,
                                         bool debugCoverage = false);
    void RenderAffineOBJPresentationComposite(
        int ystart, int yend,
        bool subpixelPresentationCoverage = false,
        bool premultipliedSubpixelPresentation = false);
    void RenderNativeBoundaryGuard(GLuint scaledTex, GLuint nativeTex, GLuint targetTex, bool secondLayer);
    void RenderNativeResolve(int ystart, int yend);
    void RenderScreenCompositorOutput(int ystart, int yend, int layerFilterMode,
                                      bool noWrapFilterTaps, bool debugTint);
    void RenderScreenCurrent(int ystart, int yend,
                             bool currentFragmentationFallback = false,
                             WholeSceneCurrentPathReason reason = WholeSceneCurrentPathReason::DirectCurrent);
    void RenderScreenWholeSceneLegacy(int ystart, int yend, bool cleanHybridCandidate = false);
    void RenderScreenWholeSceneHighRes(int ystart, int yend);
    void RenderScreenWholeSceneStrictAffineHighRes(int ystart, int yend);
    void RenderStrictAffineDebugProducts(int ystart, int yend);
    bool IsStrictAffineBGIdentityEquivalentForRange(int layer,
                                                    int ystart,
                                                    int yend) const;
    void UpdateStrictAffineGeometryDemand(int ystart, int yend);
    void ResetStrictAffineGeometryDemand();
    StrictAffineHighResEligibilityInputs BuildStrictAffineHighResEligibilityInputs(
        int ystart,
        int yend,
        u64 requiredChannels) const;
    WholeSceneScaleCandidateInputs BuildWholeSceneScaleCandidateInputs(
        int ystart,
        int yend,
        const WholeSceneCaptureBackedPlan& capturePlan,
        u64 requiredChannels) const;
    WholeScenePathDecisionInputs BuildWholeScenePathDecisionInputs(
        int ystart,
        int yend) const;
    WholeSceneCaptureBackedPlan ChooseWholeSceneCaptureBackedPlan(int ystart, int yend) const;
    PreparedCaptureBackedExecution PrepareSourceAExecution(
        const SourceACaptureReplacementExecutionInput& input) const;
    PreparedCaptureBackedExecution PrepareCaptureEpochExecution(
        const CaptureEpochOverlayExecutionInput& input) const;
    PreparedCaptureBackedExecution PrepareCaptureBackedExecution(
        const WholeSceneCaptureBackedPlan& plan,
        const SourceACaptureReplacementExecutionInput& sourceAInput,
        const CaptureEpochOverlayExecutionInput& captureEpochInput,
        int ystart,
        int yend);
    void ExecutePreparedCaptureBackedExecution(
        const PreparedCaptureBackedExecution& execution,
        int ystart,
        int yend);
    CaptureEpochOverlayExecutionInput PrepareCaptureEpochOverlayExecutionInput(
        const WholeSceneCaptureBackedPlan& plan,
        int ystart,
        int yend);
    PreparedCaptureBackedExecution PrepareCaptureBackedHandoffExecution(
        int ystart,
        int yend);
    PreparedCaptureBackedExecution PrepareStableHandoffLiveExecution(
        const WholeSceneCaptureRequest& request,
        int handoffSlot,
        int ystart,
        int yend);
    PreparedCaptureBackedExecution PrepareCapturedHandoffExecution(
        const WholeSceneCaptureRequest& request,
        int handoffSlot,
        int ystart,
        int yend);
    PreparedCaptureBackedExecution PrepareHandoffBackgroundExecution(
        const WholeSceneCaptureRequest& request,
        int handoffSlot,
        const HandoffBackgroundChoice& background);
    bool ExecuteHandoffBackgroundOverlay(
        const HandoffBackgroundOverlayExecution& execution,
        int ystart,
        int yend);
    void RenderHandoffHybridComposite(const WholeSceneCaptureRequest& request,
                                      const HandoffBackgroundChoice& background,
                                      int ystart,
                                      int yend);
    SourceACaptureReplacementExecutionInput
        PrepareSourceACaptureReplacementExecutionInput(int ystart, int yend);
    void ResolveSourceARouteProductChoice(SourceACaptureReplacementChoice& choice,
                                          u64 captureEventSerial,
                                          u64 source3DSerial,
                                          u32 source3DSceneHash,
                                          int ystart,
                                          int yend) const;
    void ApplyRouteProductLookupToSourceAChoice(SourceACaptureReplacementChoice& choice,
                                                const CaptureBackedRouteProductLookup& lookup) const;
    CaptureBackedRouteProductLookup ResolveHandoffExactRouteProduct(int routeSlot,
                                                                    u64 captureEventSerial,
                                                                    u64 eventSource3DSerial,
                                                                    u32 eventSource3DSceneHash,
                                                                    u32 captureBank,
                                                                    u64 backgroundEpochSerial,
                                                                    u64 backgroundSource3DSerial,
                                                                    u32 backgroundSource3DSceneHash,
                                                                    u32 capturePresentationHash,
                                                                    u32 currentPresentationHash,
                                                                    int ystart,
                                                                    int yend) const;
    void BlitWholeSceneCaptureProduct(GLuint sourceTex,
                                      int ystart,
                                      int yend,
                                      u16 presentationMasterBrightness,
                                      bool applyPresentationMasterBrightness = false,
                                      WholeSceneCaptureEffectOwner presentationEffectOwner =
                                          WholeSceneCaptureEffectOwner::None);
    void BlitWholeSceneHandoffProduct(const GLCaptureProductResolution& product,
                                      int ystart,
                                      int yend);
    void BlitWholeSceneSourceAProduct(const GLCaptureProductResolution& product,
                                      int ystart,
                                      int yend);
    void ExecuteCaptureEpochCurrentOverlay(
        const CaptureEpochOverlayExecutionInput& input,
        int ystart,
        int yend);
    void RenderScreenWholeSceneFinalUpscale(int ystart, int yend, bool hybridFragmentationFallback = false);
    void RenderScreenWholeSceneNativeExactFloor(int ystart, int yend);
    void RenderScreenWholeSceneOverlayOperator(int ystart, int yend);
    void RenderScreenWholeSceneFinalizeFullFrame();
    void RenderScreenWholeScene(int ystart, int yend);
    void RenderScreen(int ystart, int yend, bool finalizingFrame = false);
};

}
