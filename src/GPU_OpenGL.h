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

#ifndef GPU_OPENGL_H
#define GPU_OPENGL_H

#include <array>
#include <atomic>
#include <vector>

#include "OpenGLSupport.h"
#include "GLFinalFrameCapture.h"
#include "MovieDetector.h"
#include "GLReconstructionPrograms.h"
#include "GPU.h"
#include "CaptureCopyTracker.h"
#include "CaptureCrossfade.h"
#include "PresentationRouteGuard.h"
#include "GPU2D_OpenGL.h"
#include "GPU3D_OpenGL.h"
#include "GPU3D_Compute.h"

namespace melonDS
{

class GLMoviePresentation;
class GLRenderer : public Renderer
{
public:
    GLRenderer(melonDS::NDS& nds, bool compute, bool enhancedCompositor = true, bool cnnHalf = false, bool cuNNyVectors = false);
    ~GLRenderer() override;
    bool Init() override;
    void Reset() override;
    void Stop() override;

    void PostSavestate(SavestateBoundary boundary) override;
    bool RetainCheckpointCapture() override;
    void RestoreCheckpointCapture() override;

    void SetRenderSettings(RendererSettings& settings) override;

    void DrawScanline(u32 line) override;
    void DrawSprites(u32 line) override;
    void Start3DRendering() override;
    void Finish3DRendering() override;
    void Restart3DRendering() override;

    void VBlank() override;
    void VBlankEnd() override;

    void AllocCapture(u32 bank, u32 start, u32 len) override;
    void NotifyDMA9Copy(u32 source, u32 destination, u32 bytes) override;
    void NotifyVRAMWrite(u32 bank, u32 offset, u32 bytes, bool changed) override;
    void SyncVRAMCapture(u32 bank, u32 start, u32 len, bool complete, bool invalidate,
                                 CaptureSync reason = CaptureSync::Read) override;

    bool GetFramebuffers(void** top, void** bottom) override;
    bool ReadWholeScene2DDebugView(int screen,
                                   WholeScene2DDebugView view,
                                   int& width,
                                   int& height,
                                   std::vector<u32>& rgba,
                                   std::string* status = nullptr,
                                   WholeScene2DDebugReadContext* context = nullptr) override;
    bool SetWholeScene2DDebugPoison(bool source3D,
                                    bool native3DResolve,
                                    bool native3DResolveAlpha,
                                    std::string* status = nullptr) override;
    bool SetWholeScene2DDebugViewsActive(bool active,
                                         std::string* status = nullptr) override;
    bool ReadWholeScene2DTimingCSV(std::string& header,
                                   std::string& row) override;
    bool SetCaptureLumaProbeEnabled(bool enabled) override
    { CaptureLumaProbeEnabled = enabled; return true; }
    bool IsCaptureLumaProbeEnabled() const override { return CaptureLumaProbeEnabled; }
    u64 GetCaptureLumaProbeReadbackCount() const override { return CaptureLumaProbeReadbacks; }
    void SetWholeScene2DTimingFrame(u64 frame, bool valid) override;
    bool SetWholeScene2DRollingDebugCapture(bool enabled,
                                            int frameCount,
                                            std::string* status = nullptr) override;
    bool ReadWholeScene2DCurrentFinalDebugFrame(WholeScene2DFinalDebugFrame& frame,
                                                std::string* status = nullptr) override;
    bool ReadWholeScene2DRollingDebugFrames(std::vector<WholeScene2DFinalDebugFrame>& frames,
                                            std::string* status = nullptr) override;
    bool ReadTextureScalingDebugStats(TextureScalingDebugStats& stats,
                                      std::string* status = nullptr) override;
    bool ResetTextureScalingDebugStats(std::string* status = nullptr) override;
    bool ReadTextureScalingDebugLastMiss(TextureScalingDebugLastMiss& miss,
                                         std::string* status = nullptr) override;
    bool SetTextureScalingDebugCaptureEnabled(bool enabled,
                                              std::string* status = nullptr) override;
    bool ReadTextureScalingDebugFrameTextures(TextureScalingDebugFrameTextures& frame,
                                              std::string* status = nullptr) override;
    bool SetTextureScalingDebugFrameCaptureEnabled(bool enabled,
                                                   std::string* status = nullptr) override;

    void SwapBuffers() override;

    bool NeedsShaderCompile() override;
    void ShaderCompileStep(int& current, int& count) override;

private:
    friend struct GLRendererLifetimeTestAccess;
    struct MovieTextureView { GLuint texture=0; u32 width=0, height=0; };
    MovieTextureAtlas MovieAtlas() const;
    MovieTextureView MoviePolygonTexture(const Polygon& polygon);
    std::unique_ptr<GLMoviePresentation> Movies;
    bool MovieTexturesEnabled = false;
    struct OpaqueMovie
    {
        GLuint Texture = 0;
        bool FullColor = false;
    } OpaqueMovies[2] {};
    bool PrepareOpaqueMovie(GLRenderer2D& renderer);
    void NotifyCaptureBankMapping(u32 bank, u8 cnt) override;
    friend class GLRenderer2D;
    friend class GLReconstructionScratch;
    friend class GLRenderer3D;
    friend class ComputeRenderer3D;

    bool IsCompute {};
    bool InitialEnhancedCompositor;

    int ScaleFactor {};
    int ScreenW {}, ScreenH {};
    bool PhysicalFinalUpscale;

    GLuint RectVtxBuffer {};
    GLuint RectVtxArray {};

    // Capture and feedback always consume the original raster. Both GL
    // producers can additionally supply an independently shaded LCD image.
    GLuint OutputTex3D {};
    float SSAOStrength = 0.0f;
    GLuint ShadedTex3D {};
    GLuint ShadedWideTex3D {};
    bool Shaded3DReady = false;
    GLuint ShadedCompositeTex {};
    bool ShadedCompositeReady = false;
    GLuint Display3DTexture() const;
    GLuint DisplayWide3DTexture() const;
    void DrawShadedComposite(GLint wrapMode);
    void ConfigureShaded3D(bool enabled, int scale);
    GLuint WideOutputTex3D = 0;
    GLuint WideShader = 0;
    GLuint WideVerticalShader = 0;
    GLuint WideRectangularShader = 0;
    GLuint WideCaptureShader = 0;
    GLuint WideScratchTex = 0, WideScratchFB = 0;
    u64 WideFeedbackSerial[4] = {};
    GLuint WideWindowUBO = 0, WidePatternUBO = 0;
    void BindWidePatterns(GLuint shader, const WidePatternRows& patterns, int ystart, int yend);
    struct WideWindowRow
    {
        u32 Current[4]; // engine A left/right, engine B left/right
        u32 Captured[4];
    };
    GLuint WideOutputTex[2] = {};
    GLuint WideOutputFB[2] = {};
    GLuint WideCaptureTex[4] = {};
    GLuint WideCaptureFB[4] = {};
    GLuint WideCaptureReadFB = 0;
    int WideSourceScale = 1;
    std::array<u8,2> WideHorizontalRepair[192][2] = {}; // Native columns to retain on each side.
    u8 WideNarrowBorderColumns[256][2] = {}; // Top/bottom side bits for rotated output.
    struct WideCaptureState
    {
        u64 Serial = 0;
        bool FullWidth = false;
        std::array<std::array<u32, 2>, 192> EdgePolicy = {};
        // Source-A-only copies defer 2D composition until presentation or the
        // first feedback read. Feedback products already contain those effects.
        std::array<std::array<u32, 2>, 192> BackdropPolicy = {};
        bool NeedsComposition = false;
        std::array<u8, 256> VerticalBorders = {};
        std::array<u8, 192> HorizontalBorders = {};
    } WideCapture[4];
    void RenderWideWings(int ystart, int yend);
    void RenderVerticalWings(int ystart, int yend);
    void RenderRectangularWings(int ystart, int yend);
    void BuildRectangularWindows(const GLRenderer2D& renderer, int layer, int engine,
                                 bool raw, int ystart, int yend, WideWindowRow (&windows)[448],
                                 WidePatternRows* patterns = nullptr);
    int FindWideCapture(const GLRenderer2D& renderer, int ystart, int yend, int& layer) const;
    int FindWideVRAMDisplay(u32 dispCnt) const;
    const WideCaptureState* ResolveWideCapture(const GLRenderer2D& renderer,
        int ystart, int yend, int& layer, GLuint& texture) const;
    void CopyWideCenter();
    GLuint OutputTex2D[2] {}; // Borrowed from the two 2D renderers.

    struct sFinalPassConfig
    {
        u32 uScreenSwap[192];
        u32 uScaleFactor;
        u32 uAuxLayer;
        u32 uDispModeA;
        u32 uDispModeB;
        u32 uBrightModeA;
        u32 uBrightModeB;
        u32 uBrightFactorA;
        u32 uBrightFactorB;
        float uAuxColorFactor;
        s32 uCaptureRowOffset;
        u32 __pad0[2];
    } FinalPassConfig {};

    GLuint FPShader {};
    GLuint FPConfigUBO {};
    struct MoviePlaneBinding
    {
        GLuint texture = 0, meta = 0, obj = 0;
        int mask = 0, top = 0, height = 0, firstSprite = 0;
        bool fullColor = false, bitmapColor = false;
    } MoviePlanes[2];
    GLint FPMoviePlaneLoc[2]{}, FPMoviePlaneColorLoc = -1;
    GLint FPDecodeNativeAuxRGB555ULoc = -1;
    GLint FPFullColorInputULoc = -1;

    GLuint FPVertexBufferID {};
    GLuint FPVertexArrayID {};

    GLuint AuxInputTex {};                 // aux input (VRAM and mainmem FIFO)

    // texture/fb for display capture VRAM input
    GLuint CaptureVRAMTex {};
    GLuint CaptureVRAMFB {};

    GLuint FPOutputTex[2] {};               // final output
    GLuint FPOutputFB[2] {};
    GLuint NativeFPOutputTex[2] {};         // native physical final output before postprocess upscale
    GLuint NativeFPOutputFB[2] {};
    GLuint NativeFPOutputLayerReadFB[2] {};
    GLuint PhysicalFinalNativeTex[2] {};    // temporary 2D top/bottom sources for postprocess upscale
    GLuint PhysicalFinalNativeFB[2] {};
    GLuint PhysicalFinalScaledTex[2] {};    // temporary 2D top/bottom scaled results
    GLuint PhysicalFinalScaledFB[2] {};
    GLuint PhysicalFinalOutputLayerFB[2] {};

    bool WholeSceneTimingFrameValid;
    u64 WholeSceneTimingFrame;
    WholeScenePhysicalPresentationLedger PhysicalPresentationLedger;
    u64 PhysicalPresentationSequence;
    bool RestoreRasterAfterCompile = false;
    u64 PhysicalPresentationFrame;
    GLFinalFrameCapture RollingFinalCapture;
    // Both 2D engines and their scratch textures use this renderer's context.
    GLint MaxTextureSize();
    GLint CachedMaxTextureSize = 0;
    OpenGL::UniformLocations Uniforms;
    GLReconstructionPrograms ReconstructionPrograms;

    struct sCaptureConfig
    {
        float uInvCaptureSize[2];
        u32 uSrcALayer;
        u32 uSrcBLayer;
        u32 uSrcBOffset;
        u32 uDstMode;
        u32 uBlendFactors[2];
        float uSrcAOffset[192];
        float uSrcBColorFactor;
        u32 __pad0[3];
    } CaptureConfig {};

    struct sLastDisplayCaptureDebug
    {
        bool Valid;
        u32 CaptureCnt;
        int YStart;
        int YEnd;
        int DstWidth;
        int DstHeight;
        u32 SrcA;
        u32 SrcB;
        u32 SrcBBlock;
        u32 SrcBOffset;
        u32 DstBlock;
        u32 DstOffset;
        u32 CapSize;
        u32 DstMode;
        u32 EVA;
        u32 EVB;
        bool UsesSrcB;
        bool SrcBUsesTrackedCapture;
        bool SrcBSameDstBank;
        int SrcBTrackedLayer;
        bool FinalNativeSourceA;
        u32 FinalNativeSourceAKind;
    } LastDisplayCaptureDebug;
    sLastDisplayCaptureDebug LastDisplayCapture256Debug[4];
    sLastDisplayCaptureDebug LastDisplayCapture128Debug[16];

    // Mean luma of the display-capture content stored this frame. Register and
    // presentation-hash traces cannot see a fade that lives inside the captured
    // content itself; this is the only field that can.
    struct sCaptureNativeLumaDebug
    {
        bool Valid;
        u32 CaptureCnt;
        u32 DstBlock;
        u32 DstOffset;
        int LumaX1000;
    } LastCaptureNativeLumaDebug = {};

    enum class HighResCaptureSourceKind : u8
    {
        None = 0,
        CleanOutput3D = 1,
        CleanEngineA2DOutput = 2,
        RecursiveHandoffOutput = 3,
        RecursiveSourceReplacementOutput = 4,
        NativeOnlyOutput2D = 5,
        Unknown = 6,
        DerivedMainVRAMDisplayEpoch = 7,
    };

    enum class HighResCaptureRejectReason : u8
    {
        None = 0,
        NotFullDisplay = 1,
        UnsupportedSize = 2,
        UsesSourceB = 3,
        BlendedOrFeedback = 4,
        SameBankReadWrite = 5,
        DirtyOrPartialSource = 6,
        RecursiveSource = 7,
        MissingSourceTexture = 8,
        RouteMismatch = 9,
        BankInvalidated = 10,
        EpochMismatch = 11,
        FinalNativePostprocessSource = 12,
    };

    enum HighResCaptureProductMask : u32
    {
        HighResCaptureProductFullEquivalent = 1u << 0,
        HighResCaptureProductBackground3DUnderlay = 1u << 1,
    };

    // Unlike the native capture records above, this is live renderer state.
    // It owns high-resolution products that later capture-backed paths may consume.
    struct sHighResDisplayCaptureEvent
    {
        bool Valid;
        u64 Serial;
        u64 Source3DSerial;
        u32 Source3DSceneHash;
        u32 CaptureCnt;
        int YStart;
        int YEnd;
        int DstWidth;
        int DstHeight;
        u32 SrcA;
        u32 SrcB;
        u32 DstBlock;
        u32 DstOffset;
        u32 CapSize;
        u32 DstMode;
        bool ScreenSwap;
        bool MainEngineFinalBottom;
        u32 MainDisplayMode;
        u32 SourceLayerEnable;
        u32 SourceBGMode;
        u32 SourceVisibleBitmapMask;
        bool SourceDirect3DVisible;
        bool SourceOBJVisible;
        u32 SourceWholeScenePath;
        int SourceWholeSceneYStart;
        int SourceWholeSceneYEnd;
        u32 SourceVisibleBGLayers;
        u32 SourceBGLayerTypes;
        bool SourceRenderedFullWholeScene;
        bool SourceDirect3DOnlyBackground;
        bool SourceTextBGShapeFullEquivalent;
        bool SourceTextBGFullEquivalent;
        bool SourceOBJOnlyDirtyOrPartial;
        u32 SourcePresentationHash;
        HighResCaptureSourceKind SourceKind;
        u32 ProductMask;
        HighResCaptureRejectReason RejectReason;
    } LastHighResDisplayCaptureEvent;
    sHighResDisplayCaptureEvent HighResDisplayCapture256Event[4];
    sHighResDisplayCaptureEvent MainVRAMDisplayExactProductEvent[4];
    u64 HighResDisplayCaptureEventSerial;
    u64 Output3DSerial;
    u32 Output3DSceneHash;
    GLuint HighResDisplayCaptureBackgroundTex[4] {};
    GLuint HighResDisplayCaptureBackgroundFB[4] {};
    GLuint HighResDisplayCaptureBackgroundReadFB {};
    GLuint HighResDisplayCaptureFullTex[4] {};
    GLuint HighResDisplayCaptureFullFB[4] {};
    GLuint HighResDisplayCaptureFullReadFB {};
    CaptureCrossfade Crossfade;
    GLuint CrossfadeShader {}, CrossfadeTex[2] {};
    bool PresentCrossfade(int layer, const CaptureCrossfade::Blend& blend);
    CaptureCopyTracker CopiedCaptures;
    struct CopiedCaptureProduct
    {
        GLuint Texture = 0, Framebuffer = 0;
        GLuint WideTexture = 0, WideFramebuffer = 0;
        int WideWidth = 0, WideHeight = 0;
        WideCaptureState WideState {};
        u64 EventSerial = 0;
        u32 Bank = 0;
    };
    std::array<CopiedCaptureProduct, CaptureCopyTracker::Capacity> CopiedCaptureProducts;
    void ClearCopiedCaptures();
    bool RetainCopiedCaptureProduct(size_t slot, u32 bank, bool enhanced = true);
    void RetainCopiedWideCaptureProduct(size_t slot, u32 bank);

    struct sCaptureBackgroundEpoch
    {
        bool Valid;
        u64 Serial;
        u64 Source3DSerial;
        u32 Source3DSceneHash;
        u32 CaptureBank;
        u32 DstBlock;
        u32 DstOffset;
        bool ScreenSwap;
        bool MainEngineFinalBottom;
        u32 ConsumerRouteSlot;
        HighResCaptureSourceKind SourceKind;
        u32 ProductMask;
        u32 SourceLayerEnable;
        u32 SourceBGMode;
        u32 SourceVisibleBitmapMask;
        bool SourceDirect3DVisible;
        bool SourceOBJVisible;
        u32 SourcePresentationHash;
    };
    sCaptureBackgroundEpoch ActiveCaptureBackgroundEpoch[2];
    GLuint ActiveCaptureBackgroundEpochTex[2] {};
    GLuint ActiveCaptureBackgroundEpochFB[2] {};

    struct sMainVRAMDisplayEpoch
    {
        bool Valid;
        u64 Serial;
        u64 Source3DSerial;
        u32 Source3DSceneHash;
        u32 CaptureCnt;
        u32 CaptureBank;
        u32 DstOffset;
        bool ScreenSwap;
        bool MainEngineFinalBottom;
        HighResCaptureSourceKind SourceKind;
        u32 ProductMask;
        u32 SourceLayerEnable;
        u32 SourceBGMode;
        u32 SourceVisibleBitmapMask;
        bool SourceDirect3DVisible;
        bool SourceOBJVisible;
        u32 SourcePresentationHash;
        bool HasDirtyRows;
        u32 DirtyYStart;
        u32 DirtyYEnd;
    };
    sMainVRAMDisplayEpoch MainVRAMDisplayEpoch[4];
    GLuint MainVRAMDisplayEpochTex[4] {};
    GLuint MainVRAMDisplayEpochFB[4] {};
    struct sMainVRAMDisplayEpochInvalidationDebug
    {
        u32 Reason;
        u32 Bank;
        u32 Start;
        u32 Len;
        bool Complete;
    } MainVRAMDisplayEpochInvalidationDebug;
    // Nonzero only while the completed capture range still matches native VRAM.
    std::array<u8, 4> CompletedCaptureReadback {};

    struct sVRAMDisplayWriteDebug
    {
        u32 WriteCount;
        u32 ChangedWriteCount;
        u64 WriteBytes;
        u64 ChangedWriteBytes;
        u32 BankMask;
        u32 DisplayBank;
        u32 DisplayWriteCount;
        u32 DisplayChangedWriteCount;
        u64 DisplayWriteBytes;
        u64 DisplayChangedWriteBytes;
        u32 DisplayFirstOffset;
        u32 DisplayLastEnd;
        u32 DisplayDirtyYStart;
        u32 DisplayDirtyYEnd;
    } VRAMDisplayWriteDebug;
    std::atomic_bool WholeSceneDebugViewsActive;

    GLuint CaptureShader {};
    GLint CaptureQuantizeRGB555ULoc {};
    GLuint CaptureConfigUBO {};

    GLuint CaptureVtxBuffer {};
    GLuint CaptureVtxArray {};

    GLuint CaptureOutput256FB[4] {};
    GLuint CaptureOutput256Tex {};
    GLuint CheckpointCapture[4] {};
    std::array<sHighResDisplayCaptureEvent, 4> CheckpointDisplay {};
    void ClearCheckpointCapture();
    u32 CapturePagesReady = 0;
    bool CaptureOutput256Valid[4];
    void Clear3DOutput();
    std::array<bool, 4> CaptureBankSeedPending {};
    void SeedCaptureBankFromVRAM(u32 bank, u32 start, u32 size);
    struct CaptureGuestEdits
    {
        unsigned FirstRow = 256, EndRow = 0;
        std::array<std::array<u32, 8>, 256> Mask {};
    };
    std::array<CaptureGuestEdits, 4> CaptureEdits {};
    void ApplyCaptureGuestEdits(u32 bank);
    GLuint CaptureEditShader {}, CaptureEditMaskTex {};
    GLuint CaptureOutput128FB[16] {};
    GLuint CaptureOutput128Tex {};

    GLuint CapDownShader {};
    GLint CapDownInputLayerULoc {};

    GLuint CaptureSyncFB {};
    GLuint CaptureSyncTex {};

    // Native-size scratch target for the capture-content luma probe. Only
    // touched while the whole-scene timing CSV is being read.
    GLuint CaptureLumaProbeFB {};
    GLuint CaptureLumaProbeTex {};
    bool CaptureLumaProbeEnabled = false;
    u64 CaptureLumaProbeReadbacks = 0;

    u16* AuxInputBuffer[2] {};
    u8 AuxUsageMask {};

    struct sPhaseTiming
    {
        u64 TotalUS = 0;
        u64 MaxUS = 0;
        u32 Count = 0;
    };

    struct sWholeSceneFrameTiming
    {
        sPhaseTiming DrawScanline;
        sPhaseTiming DrawSprites;
        sPhaseTiming RenderScreen;
        sPhaseTiming DoCapture;
        sPhaseTiming Start3D;
        sPhaseTiming Finish3D;
        sPhaseTiming Restart3D;
        sPhaseTiming VBlank;
        sPhaseTiming VBlankEnd;
    } WholeSceneFrameTiming;

    u32 DispCntA {}, DispCntB {};
    u16 MasterBrightnessA {}, MasterBrightnessB {};
    u16 FrameStartMasterBrightnessA, FrameStartMasterBrightnessB;
    u32 CaptureCnt {};

    bool NeedPartialRender {};
    int LastLine {};
    int LastCapLine {};
    struct DisplayCaptureBinding
    {
        s16 rowOffset = 0; // VCOUNT minus the physical scanout row
        s8 allocation = -1;
        bool pending = false; // CPU mirror still needs the captured words
        bool packed = false;
        bool acceptsScreenImage = false;
        s8 displayBank = -1;
        bool SameTextureRows(const DisplayCaptureBinding& other) const
        {
            return allocation == other.allocation && displayBank == other.displayBank &&
                   packed == other.packed && rowOffset == other.rowOffset;
        }
    };
    std::array<DisplayCaptureBinding, 192> DisplayCaptureRows {};
    int Aux0VRAMCap {};
    bool FinalPassInvalidCaptureReseed;
    bool PhysicalFinalNativeRowValid[192];
    u32 PhysicalFinalNativeValidRows;
    bool PhysicalFinalPostprocessApplied;
    u32 PhysicalFinalPostprocessRejectReason;
    bool PhysicalFinalNativeInputValid[2];
    int PhysicalFinalNativeInputPath[2];

    struct sFinalVRAMDisplayRenderTrace
    {
        int DisplayBank = -1;
        int ReplacementEligible = 0;
        int RejectReason = 0;
        int UsedEpoch = 0;
        int ChosenBank = -1;
        u64 ChosenSerial = 0;
        u64 ChosenSource3DSerial = 0;
        u32 ChosenSource3DSceneHash = 0;
        u32 ChosenSourcePresentationHash = 0;
        u32 ChosenSourceKind = 0;
        u32 ChosenProductMask = 0;
        int ChosenTex = 0;
        int EventValid = 0;
        u64 EventSerial = 0;
        int EventDstBlock = -1;
        int EventDstOffset = -1;
        int EventScreenSwap = 0;
        int EventMainFinalBottom = 0;
        int EventSourceOBJ = 0;
        int EventSourceRenderedFullWholeScene = 0;
        u32 EventSourceKind = 0;
        u32 EventProductMask = 0;
        u32 EventRejectReason = 0;
        int EventFullTex = 0;
        int EventMatchesNativeCapture = 0;
        int ExactEventRouteMatches = 0;
        int ExactEventProductAvailable = 0;
        int ExactEventProductUsable = 0;
    } FinalVRAMDisplayRenderTrace;

    PresentationRouteGuard RouteGuard;
    bool MainVRAMDisplayReplacementActiveThisFrame = false;
    u32 MainVRAMDisplayResumeGuardBypassFrames = 0;

    enum class FinalCaptureSourceKind : u32
    {
        NormalOutputTex2D = 0,
        NormalOutputTex3D = 1,
        FinalNativeEngineOutput = 2,
        FinalNativeResolved3D = 3,
    };

    struct sFinalCaptureSourceDebug
    {
        FinalCaptureSourceKind SourceAKind;
        bool SourceANativeSized;
        bool SourceARangeValid;
        bool SourceAUsed;
    } FinalCaptureSourceDebug;

    bool GetFinalPassScreenSwapForRange(int ystart, int yend, bool& screenSwap) const;
    bool IsFinalPresentationTransitionGuardActiveForRange(int ystart, int yend) const;
    bool IsEngineRoutedToFinalBottom(u32 engine) const;
    bool IsEngineRoutedToFinalBottom(u32 engine, int ystart, int yend) const;
    bool IsMainVRAMDisplayFinalRouteForRange(int ystart, int yend) const;
    bool HasMainVRAMDisplayCaptureFinalRoute() const;
    bool HasRecentMainVRAMDisplayCaptureReplacementBypass() const { return MainVRAMDisplayResumeGuardBypassFrames > 0; }
    static bool IsAcceptedMainVRAMDisplayFullProductSource(HighResCaptureSourceKind sourceKind);
    static void ResetFinalVRAMDisplayTrace(sFinalVRAMDisplayRenderTrace& trace, int displayBank);
    static void RecordFinalVRAMDisplayTraceEvent(sFinalVRAMDisplayRenderTrace& trace,
                                                 const sHighResDisplayCaptureEvent& event,
                                                 GLuint fullTex,
                                                 bool eventMatches,
                                                 bool exactRouteMatches,
                                                 bool exactProductAvailable,
                                                 bool exactProductUsable);
    static void RecordFinalVRAMDisplayTraceChosenEvent(sFinalVRAMDisplayRenderTrace& trace,
                                                       u32 displayBank,
                                                       GLuint texture,
                                                       const sHighResDisplayCaptureEvent& event);
    static void RecordFinalVRAMDisplayTraceChosenEpoch(sFinalVRAMDisplayRenderTrace& trace,
                                                       u32 displayBank,
                                                       GLuint texture,
                                                       const sMainVRAMDisplayEpoch& epoch);
    void RecordFinalVRAMDisplayTraceAccepted(u32 displayBank,
                                             GLuint texture,
                                             bool usedEpoch);
    void RecordFinalVRAMDisplayTraceRejected(int rejectReason);
    bool CanUseMainVRAMDisplayHighResCaptureReplacement(u32 displayBank,
                                                        GLuint* replacementTex = nullptr,
                                                        int* rejectReason = nullptr,
                                                        bool* usedEpoch = nullptr,
                                                        sFinalVRAMDisplayRenderTrace* trace = nullptr) const;
    bool CanRenderPhysicalFinalUpscaleForRange(int ystart, int yend) const;
    bool CanUpscaleMainVRAMDisplayNativeFallbackForRange(int ystart, int yend) const;
    void RenderFinalPassToFramebuffer(int ystart,
                                      int yend,
                                      GLuint targetFB,
                                      int viewportW,
                                      int viewportH,
                                      int framebufferScale,
                                      GLuint mainInputTex,
                                      GLuint subInputTex,
                                      WholeSceneFinalPassPurpose purpose,
                                      bool mainInputReplacesVRAMDisplay = false, bool fullColorMovie = false);
    void DrawFinalPassRange(int ystart, int yend, u32 modeA, GLuint mainInputTex,
                                    WholeSceneFinalPassPurpose purpose, bool mainInputReplacesVRAMDisplay,
                                    bool mainInputBrightnessAlreadyApplied, bool subInputBrightnessAlreadyApplied,
                                    DisplayCaptureBinding binding, bool fullColorMovie);
    void RenderMainVRAMDisplayNativeFallbackUpscale(int backbuf, int ystart, int yend);
    int FinalDebugCaptureWidth() const;
    int FinalDebugCaptureHeight() const;
    void CaptureRollingFinalDebugFrame(int backbuf);
    WholeScene2DFinalDebugFrame CaptureRollingFinalDebugMetadata(u64 serial) const;
    bool ReadFinalDebugFrameFromFramebuffer(int framebuffer,
                                            u64 serial,
                                            WholeScene2DFinalDebugFrame& frame,
                                            std::string* status = nullptr);
    bool RenderPhysicalFinalUpscale();
    void RecordPhysicalPresentation(
        const GLRenderer2D* renderer,
        WholeScenePhysicalSourceEngine sourceEngine,
        const WholeScenePresentationTrace& presentation,
        bool completionValid);
    void RecordMixedPhysicalPresentation(
        WholeSceneFinalPassPurpose purpose,
        int ystart,
        int yend,
        bool completionValid);
    void RecordPhysicalPostprocessPresentation(bool completionValid);
    void RecordDisplayCaptureDebug(const sLastDisplayCaptureDebug& capture);
    void RecordHighResDisplayCaptureEvent(const sLastDisplayCaptureDebug& capture);
    sHighResDisplayCaptureEvent BuildHighResDisplayCaptureEventMetadata(const sLastDisplayCaptureDebug& capture,
                                                                        GLRenderer2D*& sourceRenderer);
    void ClassifyHighResDisplayCaptureEvent(const sLastDisplayCaptureDebug& capture,
                                            GLRenderer2D* sourceRenderer,
                                            bool fullDisplay,
                                            bool sourceAOnly,
                                            sHighResDisplayCaptureEvent& event);
    void StoreHighResDisplayCaptureEventProducts(const sLastDisplayCaptureDebug& capture,
                                                 sHighResDisplayCaptureEvent& event);
    bool TryPromoteCaptureEventFromMainVRAMDisplayEpoch(const sLastDisplayCaptureDebug& capture,
                                                        bool fullDisplay,
                                                        bool sourceAOnly,
                                                        sHighResDisplayCaptureEvent& event);
    void PublishHighResDisplayCaptureEvent(const sLastDisplayCaptureDebug& capture,
                                           const sHighResDisplayCaptureEvent& event,
                                           bool fullDisplay);
    void StoreVerticalCapture(const sLastDisplayCaptureDebug& capture, const sHighResDisplayCaptureEvent& event);
    void StoreRectangularCapture(const sLastDisplayCaptureDebug& capture, const sHighResDisplayCaptureEvent& event);
    void StoreWideFeedbackCapture(const sLastDisplayCaptureDebug& capture, const sHighResDisplayCaptureEvent& event);
    void StoreWideCapture(const sLastDisplayCaptureDebug& capture,
                          const sHighResDisplayCaptureEvent& event);
    bool StoreHighResDisplayCaptureBackgroundProduct(u32 captureBank, GLuint sourceTex);
    bool StoreHighResDisplayCaptureFullProduct(u32 captureBank, GLuint sourceTex);
    bool StoreHighResDisplayCaptureBackgroundProductFromCaptureOutput(u32 captureBank);
    bool StoreHighResDisplayCaptureFullProductFromCaptureOutput(u32 captureBank);
    bool StoreHighResDisplayCaptureProduct(GLuint dstFB, GLuint dstTex, GLuint readFB, GLuint sourceTex);
    bool StoreHighResDisplayCaptureProductFromFramebuffer(GLuint dstFB, GLuint dstTex, GLuint sourceFB);
    bool UpdateMainVRAMDisplayEpochFromEvent(const sHighResDisplayCaptureEvent& event);
    void RecordVRAMDisplayWriteDebug(u32 bank, u32 offset, u32 bytes, bool changed);
    void InvalidateMainVRAMDisplayEpochForBank(u32 captureBank,
                                               u32 reason = 0,
                                               u32 start = 0,
                                               u32 len = 0,
                                               bool complete = false);
    bool UpdateCaptureBackgroundEpochForRoute(int routeSlot,
                                              const sHighResDisplayCaptureEvent& event);
    void InvalidateCaptureBackgroundEpochForBank(u32 captureBank);
    void InvalidateCaptureBackgroundEpoch(int routeSlot = -1);
    bool IsFullDisplaySourceACaptureRecord(const sLastDisplayCaptureDebug& capture,
                                           u32 expectedBlock) const;
    bool IsFullDisplayHighResCaptureEventRecord(const sHighResDisplayCaptureEvent& event,
                                                u32 expectedBlock) const;
    bool IsFullDisplayHighResCaptureExactReplacementRecord(const sHighResDisplayCaptureEvent& event,
                                                           u32 expectedBlock) const;
    u32 DisplayCapture256ValidMask() const;
    u32 DisplayCapture256FullSourceAMask() const;
    u32 HighResDisplayCapture256ValidMask() const;
    u32 HighResDisplayCapture256SourceKindMask(HighResCaptureSourceKind sourceKind) const;
    u32 HighResDisplayCapture256ProductMask(u32 productMask) const;
    bool GetHighResDisplayCaptureEventForBG(u32 type,
                                            u32 tileOffset,
                                            u64& serial,
                                            u32& sourceKind,
                                            u32& productMask,
                                            u32& rejectReason) const;
    GLuint GetHighResDisplayCaptureBackgroundTexForBG(u32 type,
                                                      u32 tileOffset,
                                                      u64& serial,
                                                      u32& sourceKind,
                                                      u32& productMask,
                                                      u32& rejectReason) const;
    GLuint GetHighResDisplayCaptureFullTexForBG(u32 type,
                                                u32 tileOffset,
                                                u64& serial,
                                                u32& sourceKind,
                                                u32& productMask,
                                                u32& rejectReason) const;
    bool IsCurrentSourceAOnlyFullDisplayCaptureBlock(u32 captureBank) const;
    bool IsCurrentSourceAOnlyFullDisplayCaptureBG(u32 type, u32 tileOffset) const;
    bool IsCurrentSourceAOnlyFullDisplayCaptureOBJ(u32 type, u32 tileStride) const;
    bool IsCurrentFullDisplayCaptureFromSourceABlock(u32 captureBank) const;
    bool IsCurrentFullDisplayCaptureFromSourceABG(u32 type, u32 tileOffset) const;
    std::string DescribeFinalScreenSource(int layer) const;
    std::string DescribeMainDisplayRoute() const;
    std::string DescribeLastDisplayCapture() const;
    void ResetWholeSceneFrameTiming();
    void MeasureCaptureNativeLumaDebug(u32 capcnt, u32 dstblock, u32 dstoffset,
                                       int dstwidth, int dstheight, u32 capsize,
                                       GLuint captureFB);
    void AddWholeScenePhaseTiming(sPhaseTiming& phase, u64 elapsedUS);
    static void AppendWholeSceneFrameTimingCSVHeader(std::string& header);
    void AppendWholeSceneFrameTimingCSVRow(std::string& row) const;

    void SetScaleFactor(int scale);

    void RenderScreen(int ystart, int yend);
    void DoCapture(int ystart, int yend);
    void DownscaleCapture(int width, int height, int layer);
};

}

#endif // GPU_OPENGL_H
