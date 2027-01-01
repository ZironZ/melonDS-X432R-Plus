// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "GPU.h"
#include "CaptureCopyTracker.h"
#include "CaptureCrossfade.h"
#include "RetainedLCDEdits.h"
#include "VulkanHybridCompositor.h"
#include "VulkanLayerFragmentation.h"
#include "VulkanNative3DResolve.h"
#include "VulkanScanoutOBJ.h"
#include "VulkanWindowSource.h"
#include <bitset>
#include <map>
#include <optional>

namespace melonDS
{
class VulkanScanoutPipelines;
class VulkanScanoutPass;
class VulkanBitmapSources;
class ConnectedOBJSourcePlan;
class VulkanFinalUpscale;
class VulkanMaskedEdgeSmoothing;
class VulkanMoviePresentation;
class VulkanNativeLayerResolve;
class VulkanNativeLayerUpscale;
class VulkanOBJSources;
class VulkanResolvedOBJ;
class VulkanRenderer3D;
class VulkanScanoutArtworkPatch;
class VulkanScanoutCaptureOverlay;
class VulkanScanoutFilteredCapture;
class VulkanScanoutOrdinaryLayers;
class VulkanWideScene;
enum class VulkanScanoutProgram;

// Native capture and optional enhanced presentation have independent device buffers.
class VulkanScanoutRenderer final : public Renderer, public VulkanWindowSource
{
public:
    struct PresentationLimits
    {
        VkDeviceSize StorageRange = VK_WHOLE_SIZE;
        u32 LayerStorageBindings = ~0u;
    };
    explicit VulkanScanoutRenderer(NDS& nds);
    VulkanScanoutRenderer(NDS& nds, PresentationLimits limits);
    ~VulkanScanoutRenderer() override;
    bool Init() override;
    void Reset() override;
    void Stop() override;
    void SetRenderSettings(RendererSettings& settings) override;
    void DrawScanline(u32 line) override;
    void DrawSprites(u32 line) override;
    void Start3DRendering() override;
    void VBlank() override;
    void SwapBuffers() override;
    void VBlankEnd() override {}
    void AllocCapture(u32 bank, u32 start, u32 size) override;
    void SyncVRAMCapture(u32 bank, u32 start, u32 size, bool complete, bool invalidate,
                                 CaptureSync reason = CaptureSync::Read) override;
    void NotifyVRAMWrite(u32 bank, u32 offset, u32 bytes, bool changed) override;
    void NotifyCaptureBankMapping(u32 bank, u8 cnt) override;
    void NotifyDMA9Copy(u32 source, u32 destination, u32 bytes) override;
    void PreSavestate() override;
    bool RetainCheckpointCapture() override;
    void RestoreCheckpointCapture() override;
    void PostSavestate(SavestateBoundary boundary) override;
    bool GetFramebuffers(void** top, void** bottom) override;
    bool GetPresentationFramebuffers(void** top, void** bottom, int& width, int& height) override;
    bool ReadWholeScene2DDebugView(int screen, WholeScene2DDebugView view, int& width, int& height,
                                   std::vector<u32>& rgba, std::string* status = nullptr,
                                   WholeScene2DDebugReadContext* context = nullptr) override;
    bool SetWholeScene2DDebugViewsActive(bool, std::string*) override { return true; }
    Vulkan::Context& GetContext() override { return Context; }
    Vulkan::WindowPresenter* FindWindowPresenter(u64 window) override;
    bool AddWindowPresenter(u64 window, VkSurfaceKHR surface) override;
    void ReleaseWindowPresenter(u64 window) override;
    bool HasPresentableFrame() const override { return Ready[BackBuffer^1]; }
    bool GetWindowPixels(std::vector<Vulkan::WindowPixels>& sources) override;
    u64 RasterReadbackCopies() const;
    u64 GetCleanLegacyCount() const { return CleanLegacyFrames; }
    u32 GetHybridFallbackScreens() const { return HybridFallbackScreens; }
    u32 GetHybridEndpointScreens() const { return HybridEndpointScreens; }
    u32 GetFinalFilterScreens() const { return FinalFilterScreens; }
    u32 GetLiveCaptureOverlayScreens() const { return LiveCaptureOverlayScreens; }
    u32 GetPreviousCaptureOverlayScreens() const { return PreviousCaptureOverlayScreens; }
    u64 GetNativeStackForegroundCount() const { return NativeStackForegroundFrames; }
    u64 GetCaptureEndpointCount() const { return CaptureEndpointFrames; }
    u64 GetCaptureOverlayCount() const { return CaptureOverlayFrames; }
    u64 GetArtworkReconstructionCount() const;
    u64 GetBackgroundReconstructionCount() const;
    u32 GetOrdinarySpritePlanes() const { return OrdinarySpritePlanes; }
    u64 GetOrdinarySpriteReconstructionCount() const { return SpritePlaneBuilds; }
    u64 GetMaskedEdgeSmoothingCount() const { return MaskedEdgeFrames; }
    u64 GetFilteredCaptureCount() const { return FilteredCaptureFrames; }
    u64 GetOrdinaryLayerReconstructionCount() const { return OrdinaryLayerFrames; }
    u64 CaptureDownloads = 0, LCDDownloads = 0;
    u64 GetCaptureStageCount() const { return CaptureStages; }
    u64 GetCaptureStageHits() const { return CaptureStageHits; }
private:
    void ResetScanout(bool resume);
    friend struct VulkanScanoutProbe;
    struct Inputs;
    using LCDRows = std::array<std::bitset<192>,2>;
    struct LCDRect
    {
        int Left=256, Top=192, Right=0, Bottom=0;
        bool Empty() const { return Left>=Right || Top>=Bottom; }
        void Include(int first,int end,int y);
        LCDRect Expand(int radius) const;
    };
    struct ArtworkRegion : LCDRect
    {
        LocalizedArtworkCoverage Coverage;
        void Include(unsigned slot,int first,int end,int y)
        {
            LCDRect::Include(first,end,y);
            Coverage.Include(slot,first,end,y);
        }
    };
    struct ArtworkFootprint
    {
        ArtworkRegion Transformed;
        LCDRect Ordinary;
        std::bitset<192> ProvenRows;
        u32 Backdrop=0;
        bool NeedsCompletedBase=false;
    };
    struct PresentationDemand
    {
        LCDRows Base;
        std::array<LCDRect,2> ArtworkPatch;
        std::array<LocalizedArtworkCoverage::Padding,2> PatchPadding {};
        std::array<const LocalizedArtworkCoverage*,2> PatchCoverage {};
        std::array<LCDRect,2> MarkerPatch;
        u32 SuppressedArtwork = 0;
        u32 OverlayScreens = 0, OverlayEngines = 0, EndpointScreens = 0;

        void SetPatch(u32 screen,LCDRect bounds,const LocalizedArtworkCoverage& coverage,
                      LocalizedArtworkCoverage::Padding padding)
        {
            ArtworkPatch[screen]=bounds;
            PatchPadding[screen]=padding;
            PatchCoverage[screen]=coverage.NeedsMap() ? &coverage : nullptr;
        }
    };
    struct SpriteFootprint
    {
        ArtworkRegion Bounds, Aligned;
        bool Unaligned = false;
        std::bitset<192> ProvenRows;
        LocalizedOBJMarker Marker;
        std::bitset<192> MarkerRows;
        bool InertWindow = false, OrdinaryArtwork = false, NeedsCompletedBase = false;
        bool TileBlend = false;
    };
    struct LiveCapture
    {
        u32 Screen, Bank;
        bool Master=false, Companion=false;
    };
    struct ForegroundPane
    {
        LCDRect Sprites;
        std::array<LCDRect,128> Bounds;
        std::bitset<128> Rejected;
        bool ExcludesNativeOBJ=false;
        std::bitset<192> ProvenRows;
        bool Capture=false, IncompleteArtwork=false;
        LCDRect GetPatch() const;
    };
    struct BackgroundArtwork
    {
        u32 EligibleLayers = 0;
        bool BlendedBackdrop = false;
    };
    BackgroundArtwork LatchBackgroundArtwork(u32 engine, u32 line, bool ordinaryObjects);
    void RecordArtworkFootprint(u32 engine,u32 line,const std::array<u32,4>& sources);
    void RecordSpriteFootprint(u32 engine,u32 line);
    void RecordForegroundPane(u32 line);
    bool EnsureArtworkPatch();
    void LatchSpriteArtwork(u32 engine, u32 line, int marker=-1, bool includeOrdinary=false, bool affineMaterials=false);
    u32 PrepareOrdinarySprites(u32& dirty);
    void Flush();
    VkBufferCopy PlanCaptureReadback() const;
    void PreparePresentation();
    void PrepareScaledPresentation();
    u32 PlanFlatCaptureBrightnessRelease();
    std::optional<u32> IsolatedCaptureReaderBank(u32 screen) const;
    void PresentWhiteEndpoint(u32 screens);
    void PrepareWidePresentation();
    PresentationDemand GetPresentationDemand();
    std::optional<LiveCapture> FindHybridCapture(const PresentationDemand& demand, const VulkanRenderer3D::RasterImage& raster) const;
    bool CanReuseHybridLCD(const LiveCapture& source) const;
    bool CanRestoreCaptureLCD(u32 screen,u32 bank,bool preMaster=false) const;
    u32 PreviousCaptureOverlay(const LiveCapture& live, const PresentationDemand& demand) const;
    bool PresentHybrid(VkDescriptorBufferInfo input, const PresentationDemand& demand);
    bool PresentNativeStack(VkDescriptorBufferInfo input, const PresentationDemand& demand);
    bool EnsureNativeStack(VkDescriptorBufferInfo output, bool pane=false);
    bool ReadNativeStackView(u32 screen, u32 field, bool upscaled, int& width, int& height, std::vector<u32>& rgba);
    bool BeginLayerPresentation(bool needsImage = true);
    bool SubmitLayerPresentation(VkDescriptorBufferInfo output, const PresentationDemand& demand, u32 retainedAlreadyCopied = 0);
    bool SubmitLayerCommands();
    void CopyFragmentedLCDRows(VkDescriptorBufferInfo output);
    bool EnsureFinalUpscale();
    bool EnsureCaptureOverlay(bool endpoints=false);
    void FinishFilteredCapture();
    void ResetOrdinaryFrame();
    void FinishOrdinaryLayers();
    u32 ArtworkScreens() const;
    u32 MaskedEdgeScreens() const;
    void RecordMaskedEdges(VkDescriptorBufferInfo output);
    void CopyEnhancedLCDRows(VkDescriptorBufferInfo output,const PresentationDemand& demand,u32 retainedAlreadyCopied) const;
    bool WaitForLayerPresentation();
    void ReleaseLayerPresentation();
    void PublishCaptureBank(u32 bank, u32 offset = 0, u32 writeBytes = 0) override;
    bool ReadLCD(VulkanScanoutPass& pass, u32 area, void** top, void** bottom);
    u32 SnapshotBackgrounds(bool main, bool sub);
    void SnapshotRegion(unsigned id, void* destination, const void* source, size_t bytes, u64 revision);
    void SnapshotOBJPalette(unsigned engine);
    void SnapshotBGPalette(unsigned engine);
    VkDescriptorBufferInfo RetainedLCD(u32 screen) const;
    VkDescriptorBufferInfo DisplayOutput(u32 slot, u32& scale) const;
    VulkanRenderer3D& Raster();
    std::optional<VulkanRenderer3D::RasterImage> LCDRaster();
    Vulkan::Context Context;
    const PresentationLimits Limits;
    std::map<u64,std::unique_ptr<Vulkan::WindowPresenter>> Windows;
    std::unique_ptr<VulkanScanoutPipelines> ScanoutPipelines;
    std::unique_ptr<VulkanScanoutPass> Pass;
    std::unique_ptr<VulkanScanoutPass> Presentation;
    std::unique_ptr<VulkanFinalUpscale> FinalUpscale;
    std::unique_ptr<VulkanNative3DResolve> FinalResolve;
    std::unique_ptr<VulkanMoviePresentation> Movies;
    std::unique_ptr<VulkanWideScene> Wide;
    bool WidePrepared = false;
    VulkanNative3DResolve::Settings ResolveSettings;
    VulkanHybridCompositor::Settings HybridSettings;
    std::unique_ptr<VulkanHybridCompositor> Hybrid;
    std::unique_ptr<VulkanNativeLayerUpscale> NativeStack;
    std::unique_ptr<VulkanNativeLayerResolve> NativeStackResolve;
    std::unique_ptr<VulkanNativeLayerUpscale> PaneStack;
    std::unique_ptr<VulkanNativeLayerResolve> PaneResolve;
    std::unique_ptr<VulkanScanoutCaptureOverlay> CaptureOverlay, EndpointOverlay;
    std::unique_ptr<VulkanScanoutFilteredCapture> FilteredCapture;
    std::unique_ptr<VulkanScanoutOrdinaryLayers> OrdinaryLayers;
    std::unique_ptr<VulkanMaskedEdgeSmoothing> MaskedEdges;
    // Presentation-only history for a VRAM LCD reading the bank it
    // concurrently recaptures. Never expose this to a feedback reader.
    // Presentation only. The hardware capture and the raster used for
    // texture reads, RAM copies and guest feedback stay independent.
    struct DisplayCaptureImage : RetainedLCDEdits
    {
        Vulkan::Buffer Pixels;
        std::vector<VkBufferCopy> Reads;
    };
    std::array<DisplayCaptureImage,4> DisplayImages {};
    std::array<std::optional<u32>,2> CaptureDisplayBanks {};
    std::bitset<192> CaptureDisplayRows;
    void PrepareCaptureDisplay();
    Vulkan::Buffer CleanLegacyImage;
    std::array<Vulkan::Buffer,2> LayerImages {};
    VkCommandBuffer LayerCommand = VK_NULL_HANDLE;
    VkFence LayerFence = VK_NULL_HANDLE;
    bool LayerPending = false;
    std::unique_ptr<Inputs> Batch;
    u32 Scale = 1;
    u32 FinalScale = 1;
    u32 DisplayEditGuard = 0;
    RendererSettings::GLScaleAlgorithm FinalAlgorithm = RendererSettings::GLScaleAlgorithm::Spline36;
    bool FinalRequested = false, FinalFailed = false;
    bool ResolveRequested = false, SharpenCoverage = false;
    bool Native3DForLCD = false;
    u32 SourceDiagnostic = 0;
    bool HybridRequested = false, LayerPresentationFailed = false, PresentationPrepared = false;
    bool NativeStackRequested = false, NativeStackGuard = false, NativeStackExact = false;
    bool NativeStackForegroundRequested = false, NativeStackForegroundRows = false;
    bool NativeStackForegroundUnavailable = false;
    u64 NativeStackForegroundFrames = 0;
    int NativeStackProductsSlot = -1;
    bool ForegroundProducts = false;
    LCDRows HybridLiveRows {};
    std::bitset<192> LiveCaptureOverlayRows;
    bool LiveArtworkBlocked = false;
    u64 HybridLiveRasterRevision = 0;
    bool HybridLiveRasterChanged = false;
    std::array<std::optional<u32>,2> CapturePresentationBanks {};
    // Clean rasters share the pre-master companions' bank lifetime.
    std::array<Vulkan::Buffer,2> CaptureUnderlays {};
    std::array<bool,2> UnderlayReady {}, UnderlayUnavailable {};
    VkDescriptorBufferInfo CaptureSpriteUnderlay(const PresentationDemand& demand) const;
    // LayerImages holds the final LCD. Only a full Hybrid dispatch can also
    // supply an unadjusted companion in the compositor's overlay storage.
    std::array<std::optional<LiveCapture>,2> HybridLCDCaptures {};
    std::bitset<192> IdentityOBJRows;
    std::array<std::bitset<192>,4> WholeSceneCaptureRows {};
    std::bitset<4> NativeWhiteCaptureBanks;
    std::array<std::optional<u32>,2> WhiteReleaseCarry {};
    u32 LiveCaptureOverlayScreens = 0, PreviousCaptureOverlayScreens = 0;
    u64 LiveCaptureOverlayFrames = 0;
    u32 HybridFallbackScreens = 0, HybridEndpointScreens = 0, FinalFilterScreens = 0;
    u64 CleanLegacyFrames = 0;
    bool CleanLegacyUnavailable = false;
    std::array<std::bitset<192>,2> CleanLegacyRows {};
    std::array<bool,2> LayerReady {};
    std::array<bool, 2> FinalReady {};
    bool RetainEnhancedCapture = false;
    bool NativeCapturePrecision = false;
    bool ResolvePostprocessCapture = false;
    bool FilteredCaptureRequested = false, FilteredCaptureUnavailable = false;
    u32 FilteredCaptureRows = 0, FilteredCaptureControl = 0, FilteredCaptureBankMask = 0;
    u64 FilteredCaptureFrames = 0;
    bool OrdinaryLayersRequested = false, OrdinaryLayersUnavailable = false;
    bool BitmapStackRequested = false;
    std::array<std::bitset<192>,2> BitmapStackRows {};
    bool OrdinaryWindows = false, OrdinaryCaptureSafe = true, OrdinaryFramePrepared = false;
    u32 OrdinaryCaptureBanks = 0;
    u64 OrdinaryLayerFrames = 0;
    int OrdinaryProductsSlot = -1;
    u32 OrdinaryProductsMask = 0;
    std::bitset<192> OrdinaryRows;
    RendererSettings::GLScaleAlgorithm OrdinaryAlgorithm = RendererSettings::GLScaleAlgorithm::Spline36;
    std::array<std::bitset<192>,4> PrecisionCaptureRows {};
    std::array<std::bitset<192>,4> ResolvedCaptureRows {};
    bool RetainBitmapLCD = false;
    bool ReconstructAffineArtwork = false, ReconstructAffineCoverage = false;
    bool ReconstructTextArtwork = false;
    u32 RotationTraceFrame = 0;
    bool TraceRotation() const { return Context.GPUProfiling && ReconstructAffineArtwork && RotationTraceFrame%30==0; }
    bool PatchFilterEligible() const;
    bool ReconstructConnectedArtwork = false;
    bool ReconstructOpaqueArtwork = false;
    VulkanScanoutProgram PresentationProgram {};
    bool PresentationSeparateLCD = false;
    bool PresentationSupersample = false;
    bool MaskedEdgesRequested = false, MaskedEdgesUnavailable = false;
    u32 MaskedEdgeOffset = 0, MaskedEdgeCandidates = 0;
    u32 MaskedBackgroundCandidates = 0;
    std::array<std::bitset<192>,2> MaskedEdgeRows {};
    struct FragmentedLCD
    {
        std::bitset<192> EngineB, Graphics, Current, Final;
    };
    VulkanLayerFragmentation Fragmentation;
    std::array<FragmentedLCD,2> FragmentedRows {};
    u64 MaskedEdgeFrames = 0;
    struct ArtworkSettings
    {
        u32 Scale=0;
        RendererSettings::GLScaleAlgorithm Algorithm=RendererSettings::GLScaleAlgorithm::Spline36;
        RendererSettings::AffineAlphaReconstruction Alpha=RendererSettings::AffineAlphaReconstruction::NativeMask;
        bool Mask=false,NativeRGB=false,Premultiplied=false;
        bool operator==(const ArtworkSettings& other) const
        {
            return Scale==other.Scale && Algorithm==other.Algorithm && Alpha==other.Alpha &&
                Mask==other.Mask && NativeRGB==other.NativeRGB && Premultiplied==other.Premultiplied;
        }
    } ArtworkConfig;
    std::unique_ptr<VulkanOBJSources> ArtworkCache;
    std::unique_ptr<VulkanResolvedOBJ> SpritePlanes;
    std::array<std::vector<u32>,2> SpritePlaneKeys;
    std::vector<u32> SpritePlaneWork;
    bool SpritePlanesUnavailable=false;
    u32 OrdinarySpritePlanes=0;
    u64 SpritePlaneBuilds=0;
    std::array<std::unique_ptr<ConnectedOBJSourcePlan>,2> ConnectedArtwork;
    std::unique_ptr<VulkanBitmapSources> BackgroundCache;
    bool DarkSubPrefix = false;
    u64 InitialSubBGRevision = 0, InitialSubPaletteRevision = 0;
    std::array<u64,2> BackgroundMemoryRevision {~0ull,~0ull};
    std::array<std::array<u64,4>,2> BackgroundPaletteRevision {};
    std::array<std::bitset<192>,2> ArtworkRows {};
    std::array<ArtworkFootprint,2> ArtworkFootprints {};
    std::array<SpriteFootprint,2> SpriteFootprints {};
    std::array<ForegroundPane,2> ForegroundPanes {};
    std::unique_ptr<VulkanScanoutArtworkPatch> ArtworkPatchPass;
    bool ArtworkPatchUnavailable=false;
    u32 ReconstructedArtworkScreens = 0;
    u32 ArtworkNeedsGeometryScreens = 0, RequiredArtworkScreens = 0;
    bool CaptureOverlayUnavailable = false, EndpointOverlayUnavailable = false;
    u64 CaptureEndpointFrames = 0;
    u64 CaptureOverlayFrames = 0;
    std::array<u32,2> CaptureOverlayModes {};
    // Copy records point to a resident capture until its bank is reused.
    CaptureCrossfade Crossfade;
    std::unique_ptr<class VulkanCaptureCrossfade> CrossfadePass;
    void PrepareCrossfade();
    bool CrossfadeRowsValid = true;
    CaptureCopyTracker CopiedCaptures;
    std::array<u32, CaptureCopyTracker::Capacity> CopiedBanks {};
    std::optional<u32> ActiveCaptureBank;
    bool FilterOBJ = false;
    u32 BGFilter = 0;
    std::array<std::bitset<512>,4> EnhancedChunks {}, CheckpointChunks {};
    // A RAM copy can outlive its producer bank. Allocate only on reuse.
    struct SavedCapture
    {
        Vulkan::Buffer Buffer;
        u32 SourceBank = 0;
        VkBufferCopy Pending {};
        std::vector<VkBufferCopy> Rows;
    };
    std::array<SavedCapture, CaptureCopyTracker::Capacity> SavedCopies {};
    Vulkan::Buffer CheckpointCapture;
    Vulkan::Buffer HostLCD, HostCapture;
    std::array<std::bitset<512>,4> DirtyChunks {};
    std::array<std::bitset<512>,4> BatchWrites {};
    // Only rows latched after the last LCDC write can restore image metadata.
    std::array<int,4> FirstValidCaptureLine {};
    std::vector<VkBufferCopy> BankInputs, VisualFeedback;
    // A sync, remap or load can leave future rows without a core capture flag.
    std::array<bool,4> TrackCaptureWrites {};
    std::array<bool,2> Ready {};
    bool FrameRowsSubmitted = false;
    struct RetainedLCDCoverage
    {
        std::array<std::bitset<192>,2> Halves;
        // A partial row needs the final scaler as well as the retained LCD.
        std::bitset<192> Partial;
        void Set(u32 y,u32 mask) { Halves[0].set(y,mask&1u); Halves[1].set(y,mask&2u); }
        u32 Row(u32 y) const { return u32(Halves[0][y])|(u32(Halves[1][y])<<1u); }
        bool Any() const { return Halves[0].any() || Halves[1].any() || Partial.any(); }
        bool Full() const { return Halves[0].all() && Halves[1].all(); }
    };
    std::array<RetainedLCDCoverage,2> RetainedLCDRows {}, CaptureEndpointRows {};
    // Each engine can cross between physical LCDs, independently of its UI filter context.
    std::array<std::array<RetainedLCDCoverage,2>,2> CaptureOverlayRows {};
    struct Region { size_t Offset=0, Bytes=0; u64 Revision=0; bool Upload=false; u64 DeferredRevision=~0ull; };
    std::array<Region,8> Regions {};
    // A joined upload must not change interpolation or sprite eligibility.
    std::bitset<192> JoinedBGEnds {};
    u32 HistoryBGBytes = 0;
    std::array<ScanoutOBJPrefetch,2> Prefetch {};
    std::array<u32,16> PrefetchedMainOBJMap {};
    std::array<std::array<u32,16>,2> CaptureOBJMaps {};
    std::array<std::array<u32,16>,2> MovieOBJMaps {};
    LCDRows OpaqueMovieRows {};
    u32 ObjectCount = 0;
    int First = -1, Last = -1, LastRasterY = -1;

    // Keep optional readback state separate from the scanline data above.
    // Per bank, bit zero records a readback on remap for the current allocation.
    std::array<u8,4> RemapReadbacks {};
    VkBufferCopy StagedCapture {};
    u64 CaptureStages = 0, CaptureStageHits = 0;
};
}
