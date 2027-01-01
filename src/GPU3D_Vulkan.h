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

#ifndef GPU3D_VULKAN_H
#define GPU3D_VULKAN_H

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "GPU3D.h"
#include "GPU3D_TextureCacheLifetime.h"
#include "GPU3D_RasterLimits.h"
#include "RendererSettings.h"
#include "GPU3D_ComputeGeometry.h"
#include "VulkanSupport.h"
#include "VulkanCaptureTexture.h"
#include "TextureSourceSnapshot.h"
#include "VulkanTextureCacheKey.h"
#include "VulkanTextureImagePool.h"
#include "GPU3D_TextureTypes.h"
#include "GPU3D_TextureReconstructionSource.h"

namespace melonDS
{
struct VulkanTextureMemory;
struct TexcacheMipChain;
struct WideTransitionMaskScene;
class VulkanTextureScaler;
class VulkanTextureMipWorkspace;

class VulkanRenderer3D : public Renderer3D
{
public:
    int MovieScaler = 0;
    int WarmupCutsceneMode = 0;
    int WarmupFinalArtCNN = -1;
    bool WarmupCuNNyScreen = false;
    bool WarmupCuNNyLayers = false;
    int WarmupArtworkArtCNN = -1;
    u32 WarmupArtworkScale = 0;
    std::vector<Vulkan::ArtworkPipelineKey> WarmupArtwork;
    struct TextureCacheLimits
    {
        u64 Texels = TextureRetentionTexels;
        u32 Entries = 4096;
    };
    struct TextureCacheStats
    {
        u64 MipUploads = 0;
        u64 AlphaMipUploads = 0;
        u64 SubrectUploads = 0;
        u64 SourceMipUploads = 0;
        u64 LegacyAlphaUploads = 0;
        u64 MarginUploads = 0, MarginThrottled = 0, MarginSuppressed = 0;
        u64 ReconstructionUploads = 0, ReconstructionHits = 0, ReconstructionRetainedTexels = 0;
        u64 Hits = 0, Uploads = 0, QueuedUploads = 0, Invalidations = 0, Evictions = 0;
        u64 UploadSubmissions = 0, UploadWaits = 0, ScaledAppends = 0;
        VulkanTextureImagePool::Stats ImageMemory;
        u64 RecycledTexels = 0, RecoveryRetries = 0;
        u64 SharedScaledDecodes = 0;
        u64 RetainedTexels = 0;
        u32 Entries = 0;
        u32 PendingPromotions = 0;
        u64 DeferredMisses = 0, Promotions = 0, FailedPromotions = 0;
        u64 FrequentFallbackUploads = 0, FrequentFallbackPromotions = 0;
        u32 ChangeHistories = 0, FrequentFallbackEntries = 0;
        u64 Native2DDraws = 0;
    };
    VulkanRenderer3D(melonDS::GPU3D& gpu3D, Vulkan::Context& context) noexcept;
    VulkanRenderer3D(melonDS::GPU3D& gpu3D, Vulkan::Context& context, TextureCacheLimits limits) noexcept;
    ~VulkanRenderer3D() override;

    bool Init() override;
    void Reset() override;
    static int MaxRasterScale(const VkPhysicalDeviceLimits& limits, int width, int height);
    static bool CaptureTexturesSupported(const Vulkan::Context& context);
    void SetRenderSettings(int scale, bool captureTextures = false, bool scaleTextures = false,RendererSettings::GLScaleAlgorithm textureAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36,
                           RendererSettings::TextureAlpha textureAlpha=RendererSettings::TextureAlpha::Bilinear,
                            bool smart2DFiltering=false,bool spriteUVInset=false,
                            const RendererSettings::TextureFilterSettings& filter={},
                            const RendererSettings::TextureScalingSettings& sourcePolicy={},
                            bool hiresCoordinates=true, bool highPrecisionTexcoords=true, float ssaoStrength=0.0f,
                            bool native3DForLCD=false);
    void SetCaptureTextureSource(const VulkanCaptureTextureSource& source) { CaptureTextures = source; }
    void SetNativePresentationEnabled(bool enabled) { NativePresentationEnabled = enabled; }
    // A sampled native image can still require the exact CPU/guest copy.
    void DisableEagerReadback() { EagerReadbackAllowed = false; }
    void SetNativeRasterSampled(bool enabled) { NativeRasterSampled = enabled; }
    void SetForceDSAntiAliasing(bool enabled)
    {
        if(ForceDSAntiAliasing==enabled)return;
        ForceDSAntiAliasing=enabled;
        NativeReuseValid=false;
        if(NativeLighting)NativeLighting->SetForceDSAntiAliasing(enabled);
        if(ScaledRaster)ScaledRaster->SetForceDSAntiAliasing(enabled);
    }
    void SetDeferredTextureScaling(bool enabled) { DeferredTextureScaling = enabled; }

    struct RasterImage
    {
        VkImage Image;
        VkImageView View;
        VkExtent2D Extent;
        // Zero means the producer supplies no content identity; do not cache
        // derived products by image handle in that case.
        u64 Revision = 0;
    };

    // Packed RGB6/A5 in R32_UINT, queued into SHADER_READ_ONLY_OPTIMAL on the
    // emulation queue. GPU consumers may follow on that queue without a CPU wait.
    // The view is valid until the next scale change or renderer destruction.
    std::optional<RasterImage> GetScaledRasterImage(bool forCapture = false) const;
    std::optional<RasterImage> GetNativePresentationRaster(bool forCapture = true) const;
    bool HasTransparentRaster() const
    {
        const auto& native = NativeRaster();
        return native.FrameValid && native.TransparentRaster &&
            (!ScaledRaster || (ScaledRaster->FrameValid && ScaledRaster->TransparentRaster));
    }
    struct ExpandedRasterImage
    {
        RasterImage Storage;
        VkExtent2D View;
        VkRect2D NativeCenter;
    };
    std::optional<ExpandedRasterImage> GetExpandedRasterImage(bool native = false, bool forCapture = true) const;
    const u32* ReadNativeRaster();
    bool ReadRasterRGBA(int& width, int& height, std::vector<u32>& rgba);
    bool ReadExpandedRasterRGBA(int& width,int& height,std::vector<u32>& rgba);
    TextureCacheStats GetTextureCacheStats() const;
    struct RasterFrameStats { u64 Rendered = 0, Reused = 0, Deferred = 0, ReadbackCopies = 0; };
    RasterFrameStats GetRasterFrameStats() const
    {
        if (!NativeLighting) return RasterStats;
        const auto& lit = NativeLighting->RasterStats;
        return {RasterStats.Rendered + lit.Rendered, RasterStats.Reused + lit.Reused,
                RasterStats.Deferred + lit.Deferred, RasterStats.ReadbackCopies + lit.ReadbackCopies};
    }
    RasterFrameStats GetPresentationRasterFrameStats() const { return ScaledRaster?ScaledRaster->RasterStats:RasterFrameStats{}; }
    // External owners must finish raster readers before retiring capture inputs.
    bool WaitForRendering();

    void RenderFrame() override;
    u32* GetLine(int line) override;

private:
    static constexpr u32 NativeWidth = 256;
    static constexpr u32 NativeHeight = 192;
    static constexpr u32 InitialSpanCapacity = 64 * 2048;
    static constexpr u32 MaxYSpanSetups = 6144 * 2;
    static constexpr u32 BinStride = 2048 / 32;
    static constexpr u32 CoarseBinStride = BinStride / 32;
    static constexpr u32 MaxVariants = RasterMaterialVariantLimit;

    using Buffer = Vulkan::Buffer;

    struct SpanSetupY
    {
        s32 Z0, Z1, W0, W1;
        s32 ColorR0, ColorG0, ColorB0;
        s32 ColorR1, ColorG1, ColorB1;
        s32 TexcoordU0, TexcoordV0;
        s32 TexcoordU1, TexcoordV1;
        s32 I0, I1;
        s32 Linear;
        s32 IRecip;
        s32 W0n, W0d, W1d;
        s32 Increment;
        s32 X0, X1, Y0, Y1;
        s32 XMin, XMax;
        s32 DxInitial;
        s32 XCovIncr;
        u32 IsDummy;
    };

    struct SpanSetupX
    {
        s32 X0, X1;
        s32 EdgeLenL, EdgeLenR, EdgeCovL, EdgeCovR;
        s32 XRecip;
        u32 Flags;
        s32 Z0, Z1, W0, W1;
        s32 ColorR0, ColorG0, ColorB0;
        s32 ColorR1, ColorG1, ColorB1;
        s32 TexcoordU0, TexcoordV0;
        s32 TexcoordU1, TexcoordV1;
        s32 CovLInitial, CovRInitial;
    };

    struct SetupIndices
    {
        u16 PolyIdx, SpanIdxL, SpanIdxR, Y;
    };

    struct RenderPolygon
    {
        u32 FirstXSpan;
        s32 YTop, YBot;
        s32 XMin, XMax;
        s32 XMinY, XMaxY;
        u32 Variant;
        u32 Attr;
        float TextureLayer;
        u32 TransitionMaskMode;
        float TransitionMaskBounds[4];
        float TransitionMaskUVScale[2];
        float TextureInset[4];
    };

    struct TexturePromotionState
    {
        u32 RawParam = 0, Palette = 0, Scale = 1, Uses = 0;
        u64 FirstSeenFrame = 0, RetryFrame = 0;
        u32 Failures = 0;
        bool Queued = false, ExceedsLimits = false;
    };

    struct TextureImage
    {
        VulkanTextureImagePool::Slice Slice;
        u64 RetiredFrame = 0;
        VkImage Image = VK_NULL_HANDLE;
        VkDeviceMemory Memory = VK_NULL_HANDLE;
        VkImageView View = VK_NULL_HANDLE;
        u32 Width = 0, Height = 0;
        u32 MipLevels = 1, Texels = 0;
        bool Filtered = false;
    };

    struct TextureResource : TextureImage
    {
        u64 ContentRevision = 0;
        TextureSourceSnapshot Source;
        bool InactiveSource = false;
        std::array<u64,3> ContentHashes {};
        u64 LastUsedFrame = 0;
        bool BinaryAlpha = false;
        bool FrequentChangeFallback = false;
        // A pending enhanced key owns no image; draws use the ordinary native
        // entry until a stable-source promotion succeeds at a frame boundary.
        std::unique_ptr<TexturePromotionState> Promotion;
    };

    struct MovieTexture {
        TextureResource Texture;
        std::vector<u16> Pixels;
        std::vector<u32> Color;
        u32 LastFrame=0;
        int Mode=0;
    };
    std::array<MovieTexture, 4> MovieTextures;
    TextureResource* GetMovieTexture(const struct MoviePicture&, u32 scale, bool filtered);
    struct Variant
    {
        u32 TexParam;
        u32 TexPalette;
        u32 ArtworkSheet = 0;
        u16 Width;
        u16 Height;
        u8 BlendMode;
        u8 ClampWrapMask = 0;
        bool UsesTexture;
        bool Native2D = false;
        bool CaptureTexture = false;
        bool ForceNearest = false;
        bool Reconstructed = false;
        TextureSamplingBounds SamplingBounds;
        TextureResource* Texture = nullptr;
        VkSampler Sampler = VK_NULL_HANDLE;

        bool operator==(const Variant& other) const noexcept;
    };

    struct RasterTextureBinding
    {
        u64 Revision = 0;
        VkSampler Sampler = VK_NULL_HANDLE;

        bool operator==(const RasterTextureBinding& other) const noexcept
        {
            return Revision == other.Revision && Sampler == other.Sampler;
        }
    };

    VulkanRenderer3D(melonDS::GPU3D& gpu3D, Vulkan::Context& context, int scale, bool captureTextures,
                     TextureCacheLimits limits,bool presentationRaster=false) noexcept;

    Vulkan::Context& Context;
    const int RasterScale;
    const bool PresentationRaster;
    const VkExtent2D ViewExtent;
    bool Expanded()const{return ViewExtent.width!=NativeWidth||ViewExtent.height!=NativeHeight;}
    // Each set has a full raster and, in Expanded view, its DS center.
    // The optional LCD set follows the unmodified capture set.
    bool SSAO = false;
    float SSAOStrength = 0.0f;
    u32 OutputsPerSet() const { return Expanded() ? 2 : 1; }
    u32 OutputCount() const { return OutputsPerSet() * (SSAO ? 2 : 1); }
    u32 OutputIndex(bool center, bool forCapture) const
    {
        return (SSAO && !forCapture ? OutputsPerSet() : 0) + (center && Expanded() ? 1 : 0);
    }
    const ComputeRasterLayout Layout;
    // Separate presentation producer, including 1x filtering or lighting.
    std::unique_ptr<VulkanRenderer3D> ScaledRaster;
    // Alternative native pipelines and outputs. Only one native raster runs,
    // with the same texture cache regardless of which pipelines are active.
    std::unique_ptr<VulkanRenderer3D> NativeLighting;
    VulkanRenderer3D& NativeRaster() { return NativeLighting && NativeLighting->FrameValid ? *NativeLighting : *this; }
    const VulkanRenderer3D& NativeRaster() const { return NativeLighting && NativeLighting->FrameValid ? *NativeLighting : *this; }
    int RequestedScale = 1;
    bool RequestedCaptureTextures = false;
    bool RequestedTextureScaling = false;
    bool RequestedSmart2DFiltering = false;
    bool RequestedSpriteUVInset = false;
    RendererSettings::TextureFilterSettings TextureFilter;
    bool NativeMipFloor = false;
    bool QualityAlphaHandling = false;
    bool LegacyAlphaHandling = false;
    bool SourceMipScaling = false;
    bool EdgeExtendUnusedMargins = false;
    bool ReconstructCompatible3D = false, ReconstructionEdgeContext = false, ReconstructionFractionalAlpha = false;
    bool FilteredTextures()const{return PresentationRaster&&TextureFilter.Filtered();}
    u64 Native2DDraws = 0;
    bool DeferredTextureScaling = false;
    bool FrequentChangePolicy = false, ResetChangePolicy = false;
    RendererSettings::GLScaleAlgorithm RequestedTextureAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    RendererSettings::TextureAlpha RequestedTextureAlpha=RendererSettings::TextureAlpha::Bilinear;
    std::unique_ptr<VulkanTextureScaler> TextureScaler;
    struct SourceMipIntermediate
    {
        std::unique_ptr<VulkanTextureScaler> Scaler;
        std::unique_ptr<VulkanTextureMipWorkspace> Padding;
    };
    std::vector<SourceMipIntermediate> SourceIntermediates;
    std::unique_ptr<VulkanTextureMipWorkspace> TextureMipWorkspace;
    std::unique_ptr<VulkanTextureMipWorkspace> SourceMipPadding;
    const bool CaptureTextureSampling;
    bool CaptureTextureUsed = false;
    VulkanCaptureTextureSource CaptureTextures;
    u32 MaxSpanCapacity = InitialSpanCapacity;

    VkCommandBuffer CommandBuffer = VK_NULL_HANDLE;
    VkFence Fence = VK_NULL_HANDLE;
    VkCommandBuffer TextureUploadCommand = VK_NULL_HANDLE;
    VkFence TextureUploadFence = VK_NULL_HANDLE;
    // Shared by native and presentation rasters, owned by their texture source.
    std::vector<VkImage> TextureUploadImages;
    VkDeviceSize TextureUploadBytes = 0;
    bool CollectTextureUploads = false;
    bool BatchHasScaler = false, BatchHasMips = false;
    bool TextureUploadFailed = false;
    bool TextureUploadPending = false;
    struct RasterOutput
    {
        VkImage Image{};
        VkDeviceMemory Memory{};
        VkImageView View{};
    };
    std::array<RasterOutput, 4> Outputs{};
    Buffer Readback;
    bool SubmissionPending = false;
    bool NativePresentationEnabled = false;
    bool NativeRasterSampled = false;
    bool EagerReadbackAllowed = true;
    bool ReadbackReady = false;
    bool FrameValid = false;
    bool TransparentRaster = false;
    u64 RasterRevision = 0;
    RasterFrameStats RasterStats;
    bool NativeReuseValid = false;
    // The cache can retire or recycle old images during preparation. Retain
    // only the content identities, never pointers to the previous resources.
    std::vector<RasterTextureBinding> LastRasterTextures;
    bool LastRasterTexturesValid = false;
    bool ForceDSAntiAliasing = false;
    bool HiresCoordinates = true;
    bool HighPrecisionTexcoords = true;
    u32 RasterWidePolicy = 0;
    bool TransitionMaskUsed = false;
    bool ScratchNeedsClear;
    bool XSpansNeedClear = false;

    VkImageLayout ColorLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    std::array<u32, NativeWidth> ScrolledLine {};
    std::array<VkPipeline, 2> InterpSpanPipelines {}, DepthBlendPipelines {}, ShadowPipelines {};
    std::array<VkPipeline, 6> UntexturedPipelines {}; // ordinary, toon, highlight; Z/W pairs
    std::array<VkPipeline, 8> TexturedPipelines {}, FinalPassPipelines {};
    VkPipeline BinPipeline = VK_NULL_HANDLE;
    VkPipeline ClearCoarseBinPipeline = VK_NULL_HANDLE;
    VkPipeline ClearIndirectWorkPipeline = VK_NULL_HANDLE;
    VkPipeline WorkOffsetPipeline = VK_NULL_HANDLE;
    VkPipeline SortWorkPipeline = VK_NULL_HANDLE;

    VkDescriptorSetLayout BufferSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout UniformSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout SpanImageSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout TextureSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout ClearTextureSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout OutputImageSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout BasePipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout SpanPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout RasterPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout ClearPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout OutputPipelineLayout = VK_NULL_HANDLE;
    VkDescriptorPool DescriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet SpanBufferSet = VK_NULL_HANDLE;
    VkDescriptorSet RasterBufferSet = VK_NULL_HANDLE;
    VkDescriptorSet UniformSet = VK_NULL_HANDLE;
    VkDescriptorSet SpanImageSet = VK_NULL_HANDLE;
    VkDescriptorSet ClearTextureSet = VK_NULL_HANDLE;
    VkDescriptorSet OutputImageSet = VK_NULL_HANDLE;

    Buffer PolygonBuffer;
    Buffer XSpanBuffer;
    Buffer YSpanBuffer;
    Buffer SetupIndicesBuffer;
    Buffer ColorTileBuffer;
    Buffer DepthTileBuffer;
    Buffer AttrTileBuffer;
    Buffer ResultBuffer;
    Buffer BinResultBuffer;
    Buffer WorkBuffer;
    Buffer MetaBuffer;
    Buffer ClearUploadBuffer;
    Buffer TextureUploadBuffer;
    Buffer CaptureTexturePages;
    std::array<VkPipeline, 8> CaptureTexturePipelines {};
    VkBufferView SetupIndicesView = VK_NULL_HANDLE;
    VkImage ClearImages[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDeviceMemory ClearImageMemory[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkImageView ClearImageViews[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkImageLayout ClearImageLayouts[2] = {VK_IMAGE_LAYOUT_UNDEFINED,
                                         VK_IMAGE_LAYOUT_UNDEFINED};
    VkSampler ClearSampler = VK_NULL_HANDLE;
    VkSampler TextureSamplers[9] = {};
    VkSampler NearestTextureSamplers[9] = {};
    VkImage DummyIntegerImage = VK_NULL_HANDLE;
    VkDeviceMemory DummyIntegerMemory = VK_NULL_HANDLE;
    VkImageView DummyIntegerView = VK_NULL_HANDLE;
    VkImageLayout DummyImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    std::array<VkDescriptorSet, MaxVariants> RasterTextureSets {};
    // Array pools in TextureMemory outlive the cache layers that return their slots.
    std::unique_ptr<VulkanTextureMemory> TextureMemory;
    std::unordered_map<VulkanTextureCacheKey, std::unique_ptr<TextureResource>,VulkanTextureCacheKeyHash> TextureCache;
    std::vector<TextureImage> RecycledImages;
    u64 RecycledTexels = 0;
    std::vector<SetupIndices> YSpanIndices;
    std::array<SpanSetupY, MaxYSpanSetups> YSpanSetups {};
    std::array<RenderPolygon, 2048> RenderPolygons {};
    std::vector<Variant> FrameVariants;
    u32 FrameYSpanCount = 0;
    u32 FramePolygonCount = 0;
    u32 FrameSetupIndexCount = 0;
    bool FrameWBuffer = false;
    TextureCacheLimits CacheLimits;
    u32 MaxTextureDimension=0;
    u32 MaxTextureBufferBytes=0;
    struct ReconstructionResource : TextureReconstructionSourceIdentity
    {
        TextureResource Texture;
        u64 Policy=0,Cost=0;
    };
    TextureReconstructionPlanCache ReconstructionPlan;
    TextureReconstructionSourceWorkspace ReconstructionWorkspace;
    std::vector<u32> ReconstructionSource;
    std::vector<std::unique_ptr<ReconstructionResource>> ReconstructionTextures;
    u64 ReconstructionUploads=0,ReconstructionHits=0;

    bool CreateColorImage();
    bool CreateReadbackBuffer();
    bool AllocateSpanBuffers(u32 capacity, Buffer& xSpans, Buffer& indices, VkBufferView& view);
    void RecordScratchInitialization();
    bool EnsureSpanBuffers(u32 count);
    bool CreatePipelineLayouts();
    bool CreatePipelines();
    bool CreateComputeResources();
    bool CreateBuffer(Buffer& buffer, VkDeviceSize size, VkBufferUsageFlags usage);
    bool CreateImage(u32 width, u32 height, VkFormat format, VkImageUsageFlags usage,
                     VkImage& image, VkDeviceMemory& memory, VkImageView& view,
                     VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D,
                     u32 layers = 1,u32 mipLevels = 1,
                     VulkanTextureImagePool::Slice* slice = nullptr);
    void DestroyBuffer(Buffer& buffer);
    bool CreateDescriptorSetLayout(const std::vector<VkDescriptorSetLayoutBinding>& bindings,
                                   VkDescriptorSetLayout& layout);
    bool CreatePipelineLayout(const std::vector<VkDescriptorSetLayout>& setLayouts,
                              bool pushConstants, VkPipelineLayout& layout);
    bool BeginCommands();
    bool SubmitCommands(bool deferWait = false);
    bool WaitForSubmission();
    bool EnsureTextureUploadCommands();
    bool FlushTextureUploads();
    bool WaitForTextureUpload();
    bool EnsureReadback();
    void RecordColorBarrier(VkImageLayout oldLayout, VkPipelineStageFlags sourceStage, VkAccessFlags sourceAccess,
                            VkImageLayout newLayout, VkPipelineStageFlags destStage, VkAccessFlags destAccess);
    void RecordColorReadback();
    bool SubmitFrame(bool bitmapClear, const VulkanRenderer3D& owner);
    bool PrepareRasterFrame(VulkanRenderer3D& textureSource,const WideTransitionMaskScene& scene);
    void RenderRasterFrame(const VulkanRenderer3D& owner);
    static std::optional<RasterTextureBinding> ReusableTextureBinding(const Variant& variant);
    bool RasterTexturesUnchanged() const;
    void RecordRasterTextureBindings();
    void PrepareBitmapClear();
    bool UsesCaptureTexture(const Variant& variant,const VulkanRenderer3D& textureSource)const;
    bool PreparePolygons(const WideTransitionMaskScene& scene,VulkanRenderer3D& textureSource,u32& numYSpans, u32& numSetupIndices,
                         std::vector<Variant>& variants, bool& wBuffer);
    bool PrepareTextures(std::vector<Variant>& variants, VulkanRenderer3D& textureSource);
    TextureResource* GetTexture(u32 texParam, u32 texPalette, u32 scale = 1, bool promote = false,bool filtered = false,
        const TextureSamplingBounds* bounds=nullptr, u32 artworkSheet=0);
    void ProcessTexturePromotions();
    bool UseLegacyTextureAlpha(u32 scale,bool cropped=false)const;
    u64 TextureResourcePolicy(u32 scale,bool filtered,RendererSettings::GLScaleAlgorithm algorithm,RendererSettings::TextureAlpha alpha,bool cropped=false)const;
    struct TextureUploadSettings
    {
        u32 Scale=1;
        bool BinaryAlpha=false,AlphaMips=false,SourceMips=false,PreserveTransparentRGB=true;
        // Cropped and frequently changing top levels use the packed-source CPU scaler. Lower
        // source levels reconstruct this expanded native RGB6/A5 independently.
        const u32* NativeMipPixels=nullptr;
        u32 SourceScale=1;
        RendererSettings::GLScaleAlgorithm Algorithm=RendererSettings::GLScaleAlgorithm::Spline36;
        RendererSettings::TextureAlpha Alpha=RendererSettings::TextureAlpha::Bilinear;
        const TexcacheMipChain* CPUChain=nullptr;
    };
    bool UploadTexture(TextureResource& texture, u32 width, u32 height,
                       const u32* pixels,const TextureUploadSettings& settings);
    void ResetTextureCache();
    void DestroyTextureResource(TextureImage& texture);
    void InvalidateTextureSources();
    void TrimTextureCache(u64 incomingTexels, bool inserting);
    bool ReleaseUnusedTextures(bool pressure);
    u32 CountTextureMarginVariants(u64 base)const;
    bool TrimTextureMarginVariants(u64 base,u64 keepFrame);
    u64 CurrentTextureFrame()const;
    TextureResource* GetReconstructedTexture(const TextureReconstructionGroup& group,u32 scale,bool filtered);
    void ResetTextureReconstruction();
    void SetupAttrs(SpanSetupY* span, Polygon* polygon, int from, int to,const TextureSamplingBounds& bounds,
                    const std::array<s32, 2>& uvOffset);
    void SetupYSpan(RenderPolygon* renderPolygon, SpanSetupY* span, Polygon* polygon,
                      int from, int to, int side, s32 positions[10][2],const TextureSamplingBounds& bounds,
                      const std::array<s32, 2>& uvOffset);
    void SetupYSpanDummy(RenderPolygon* renderPolygon, SpanSetupY* span, Polygon* polygon,
                           int vertex, int side, s32 positions[10][2],const TextureSamplingBounds& bounds,
                           const std::array<s32, 2>& uvOffset);
    void DestroyResources();
};

}

#endif // GPU3D_VULKAN_H
