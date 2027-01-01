#ifndef GPU3D_TEXCACHE
#define GPU3D_TEXCACHE

#include "GPU.h"
#include "GPU3D_TexcacheDecode.h"
#include "GPU3D_TexcacheDebug.h"
#include "GPU3D_TexcacheMip.h"
#include "GPU3D_TexcacheScale.h"
#include "GPU3D_TextureTypes.h"
#include "GPU3D_TextureBoundsPolicy.h"
#include "GPU3D_TextureMipPolicy.h"
#include "GPU3D_TextureMarginChurnPolicy.h"
#include "TextureChangePolicy.h"
#include "TextureSourceHash.h"
#include "GPU3D_TextureCacheLifetime.h"
#include "GPU3D_TextureReconstruction.h"
#include "GPU3D_TextureReconstructionSource.h"
#include "TextureSourceLayout.h"
#include "TexturePromotionPolicy.h"

#include <algorithm>
#include <assert.h>
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define XXH_STATIC_LINKING_ONLY
#include "xxhash/xxhash.h"

namespace melonDS
{

template <typename TexLoaderT, typename TexHandleT>
class Texcache
{
private:
    struct TexArrayEntry
    {
        TexHandleT TextureID;
        u32 Layer;
        u8 StorageBucket;
        bool Dedicated;
    };

    struct TexCacheEntry
    {
        u32 LastVariant {}; // very cheap way to make variant lookup faster

        u64 BaseKey;
        u32 RawTexParam;
        u32 PalBase;
        u32 TextureRAMStart[2] {}, TextureRAMSize[2] {};
        u32 TexPalStart {}, TexPalSize {};
        u32 SourceWidth = 0;
        u32 SourceHeight = 0;
        u32 ResultWidth = 0;
        u32 ResultHeight = 0;
        u32 ScaleFactor = 1;
        int OutputFormat = outputFmt_RGB6A5;
        u8 WidthLog2 {}, HeightLog2 {};
        u8 StorageBucket;
        TexArrayEntry Texture {};
        bool BinaryAlphaTexture = false;
        bool UsedFrequentChangeFallback = false;
        bool DeferredScalePending = false;
        bool DeferredScaleQueued = false;
        bool SamplingBoundsEdgeExtendMargins = false;
        // Outside the bounds-keyed sampling region, a partial neural result
        // is not a full-sheet preview. Debug exports must rebuild it in full.
        bool RestrictedScale = false;
        u32 DeferredUseCount = 0;
        u64 DeferredFirstSeenFrame = 0;
        u64 CreatedFrame = 0;
        u64 LastUsedFrame = 0;

        u64 TextureHash[2] {};
        u64 TexPalHash {};
    };

    using FrequentChangeEntry = TextureChangeHistory;

    using EdgeExtendChurnEntry = TextureMarginChurnEntry;

    struct SecondaryCacheEntry
    {
        TexCacheEntry Entry;
        u64 LastUsedFrame = 0;
        u64 TexelCost = 0;
    };

public:
    struct ReconstructedTexture : TextureReconstructionSourceIdentity
    {
        TexHandleT Handle {};
        u32 LastVariant = 0;
        u64 LastUsedFrame = 0;
    };

    // One immutable VRAM snapshot is used while preparing a reconstruction
    // plan. Reuse the last decoded atlas across its groups, never across plans.
    void BeginTextureReconstruction() { ReconstructionWorkspace.BeginFrame(); }

    const TextureReconstructionPlan& GetTextureReconstructionPlan(const std::vector<Polygon*>& polygons,
        bool shareEdgeContext, bool includeFractional)
    {
        const u32 maxPreparedTexels = TexLoader.UseSourceMipScaling() ? 0 :
            u32(TextureReconstructionRetentionLimits::Texels / (u64(TextureScaleFactor)*TextureScaleFactor));
        return ReconstructionPlan.Get(polygons, shareEdgeContext, includeFractional, maxPreparedTexels);
    }

    // Groups must come from GetTextureReconstructionPlan so their geometry-only
    // domain and copy spans have been prepared within the existing area budget.
    ReconstructedTexture* GetReconstructedTexture(const TextureReconstructionGroup& group)
    {
        if (TextureScaleFactor <= 1 || !ReconstructCompatible3D || TexLoader.UseSourceMipScaling()) return nullptr;
        const u64 texels = u64(group.Width) * group.Height * TextureScaleFactor * TextureScaleFactor;
        using Limits = TextureReconstructionRetentionLimits;
        if (texels > Limits::Texels) return nullptr;
        ScopedTextureCacheTiming timing(*this, TextureFrameTiming.BoundsProcess);
        const u32 format = (group.TexParam >> 26) & 7;
        if (format < 1 || format > 6 || format == 5) return nullptr;
        const bool fractionalGroup = group.HasFractionalAlpha();
        // Reconstruct from the coherent native source, never a scaled cache
        // readback. Exact assembled bytes also keep unrelated atlas writes
        // from invalidating a reusable reconstruction.
        auto& source = ReconstructionSource;
        ReconstructionWorkspace.Assemble(group,VRAMView(),source);
        const auto& domain = group.Domain;
        ReconstructedTexture* match = nullptr;
        size_t frameEntries = 0;
        u64 frameTexels = 0;
        u64 retained = 0;
        for (auto& entry : ReconstructedTextures)
        {
            const u64 cost = u64(entry.Width) * entry.Height * TextureScaleFactor * TextureScaleFactor;
            retained += cost;
            if (entry.LastUsedFrame == FrameIndex)
            {
                ++frameEntries;
                frameTexels += cost;
            }
            if (!match && entry.Matches(group, source))
                match = &entry;
        }
        if (!Limits::CanUseThisFrame(match && match->LastUsedFrame == FrameIndex, frameEntries, frameTexels, texels))
            return nullptr;
        if (match)
        {
            match->LastUsedFrame = FrameIndex;
            ++ReconstructionHits;
            return match;
        }

        while (Limits::NeedsEviction(ReconstructedTextures.size(), retained, texels))
        {
            auto oldest = std::min_element(ReconstructedTextures.begin(), ReconstructedTextures.end(),
                [](const auto& a, const auto& b) { return a.LastUsedFrame < b.LastUsedFrame; });
            if (oldest == ReconstructedTextures.end() || oldest->LastUsedFrame == FrameIndex) return nullptr;
            retained -= u64(oldest->Width)*oldest->Height*TextureScaleFactor*TextureScaleFactor;
            TexLoader.DeleteTexture(oldest->Handle);
            ReconstructedTextures.erase(oldest);
        }
        ReconstructedTexture entry;
        entry.Width = group.Width; entry.Height = group.Height; entry.LastUsedFrame = FrameIndex;
        entry.FractionalAlpha = fractionalGroup;
        entry.Source = source;
        entry.Domain = domain;
        ExtendTextureReconstructionDomain(group.Width, group.Height, source, domain);
        if (!fractionalGroup && !TexLoader.UseLegacyAlphaHandling())
        {
            if (TexLoader.UseQualityAlphaHandling()) PadTransparentTextureRGB(group.Width, group.Height, source.data());
            else PadTransparentTextureRGBFast(group.Width, group.Height, source.data());
        }
        entry.Handle = TexLoader.GenerateTexture(group.Width*TextureScaleFactor, group.Height*TextureScaleFactor, 1, TextureScaleFactor);
        bool ok;
        {
            ScopedTextureCacheTiming scaleTiming(*this, TextureFrameTiming.GPUScale);
            ok = TexLoader.ProcessTextureGPUScaleToCacheLayer(group.Width, group.Height, TextureScaleFactor,
                source.data(), TexLoader.PreferredOutputFormat(), RGB6RepackPolicy::NativeRGB5Expansion,
                !fractionalGroup, entry.Handle, 0, nullptr,
                TexLoader.FilterableSamplingEnabled() && TexLoader.UseFilterableMipAlphaHandling(),
                false, !TexLoader.UseLegacyAlphaHandling());
        }
        if (!ok) { TexLoader.DeleteTexture(entry.Handle); return nullptr; }
        ReconstructedTextures.push_back(std::move(entry));
        ReconstructionBuilds++;
        ReconstructionBuiltTexels += texels;
        return &ReconstructedTextures.back();
    }
    u32 GetReconstructionHits() const { return ReconstructionHits; }
    u32 GetReconstructionBuilds() const { return ReconstructionBuilds; }
    u64 GetReconstructionBuiltTexels() const { return ReconstructionBuiltTexels; }

    struct TextureCacheTimingPhase
    {
        u64 TotalUS = 0;
        u64 MaxUS = 0;
        u32 Count = 0;
    };

    struct TextureCacheFrameTiming
    {
        TextureCacheTimingPhase PaletteHash;
        TextureCacheTimingPhase MissTotal;
        TextureCacheTimingPhase Decode;
        TextureCacheTimingPhase BoundsProcess;
        TextureCacheTimingPhase TextureHash;
        TextureCacheTimingPhase SecondaryRestore;
        TextureCacheTimingPhase StorageAlloc;
        TextureCacheTimingPhase ScaleSourceDecode;
        TextureCacheTimingPhase ScaleAlphaPrep;
        TextureCacheTimingPhase GPUScale;
        TextureCacheTimingPhase CPUScale;
        TextureCacheTimingPhase MipPrep;
        TextureCacheTimingPhase BinaryAlphaScan;
        TextureCacheTimingPhase PreviewCapture;
        TextureCacheTimingPhase Upload;
        TextureCacheTimingPhase CacheInsert;
    };

    Texcache(melonDS::GPU& gpu, const TexLoaderT& texloader, u64 retentionTexels = TextureRetentionTexels)
        : GPU(gpu), TexLoader(texloader), ArrayBudget(retentionTexels)
    {}

    bool CheckInvalid(u32 start, u32 size, u64 oldHash, u64* dirty, u8* vram, u32 vramSize)
    {
        u32 startBit = start / VRAMDirtyGranularity;
        u32 bitsCount = ((start + size + VRAMDirtyGranularity - 1) / VRAMDirtyGranularity) - startBit;
    
        u32 startEntry = startBit >> 6;
        u64 entriesCount = ((startBit + bitsCount + 0x3F) >> 6) - startEntry;
        for (u32 j = startEntry; j < startEntry + entriesCount; j++)
        {
            if (GetRangedBitMask(j, startBit, bitsCount) & dirty[j & ((vramSize / VRAMDirtyGranularity)-1)])
            {
                if (HashTextureSourceRange(vram, vramSize, start, size) != oldHash)
                    return true;
            }
        }

        return false;
    }

    // Reused frames do not perform texture lookups. Keep their last prepared
    // working set protected until a different frame has actually been drawn.
    void BeginRenderFrame() { LastRenderedFrame = FrameIndex; }

    bool Update(u8& clrBitmapDirty)
    {
        FrameIndex++;
        TexLoader.AdvanceWorkspaceFrame();
        Debug.RotateFrame(FrameIndex);
        EdgeExtendNewVariantsThisFrame = 0;
        EdgeExtendThrottledVariantsThisFrame = 0;
        EdgeExtendSuppressedVariantsThisFrame = 0;
        EdgeExtendSecondaryRestoreHitThisFrame = 0;
        EdgeExtendSecondaryRestoreMissNoEntryThisFrame = 0;
        EdgeExtendSecondaryRestoreMissMismatchThisFrame = 0;
        EdgeExtendSecondaryRestoreSkippedThisFrame = 0;
        EdgeExtendSecondaryStoreThisFrame = 0;
        EdgeExtendSecondaryEvictionThisFrame = 0;
        FrequentChangeFallbackPromotionsThisFrame = 0;
        FrequentChangeFallbackPromotionTexelsThisFrame = 0;
        TextureFrameTiming = {};
        PruneEdgeExtendChurnState();
        bool cacheStateChanged = TrimInactivePaletteVariants();
        if (ArrayTexels > ArrayBudget && FrameIndex % TextureIdleFrames == 0)
            cacheStateChanged |= TrimColdArrays();
        std::unordered_map<u64, bool> frequentChangeInvalidatedBases;

        auto textureDirty = GPU.VRAMDirty_Texture.DeriveState(GPU.VRAMMap_Texture, GPU);
        auto texPalDirty = GPU.VRAMDirty_TexPal.DeriveState(GPU.VRAMMap_TexPal, GPU);

        bool textureChanged = GPU.MakeVRAMFlat_TextureCoherent(textureDirty);
        bool texPalChanged = GPU.MakeVRAMFlat_TexPalCoherent(texPalDirty);

        clrBitmapDirty = 0;

        if (textureChanged || texPalChanged)
        {
            // check if slots 2 and 3 are dirty (for the clear bitmap)
            for (u32 j = (0x40000/(VRAMDirtyGranularity*64)); j < (0x60000/(VRAMDirtyGranularity*64)); j++)
            {
                if (textureDirty.Data[j])
                {
                    clrBitmapDirty |= (1<<0);
                    break;
                }
            }
            for (u32 j = (0x60000/(VRAMDirtyGranularity*64)); j < (0x80000/(VRAMDirtyGranularity*64)); j++)
            {
                if (textureDirty.Data[j])
                {
                    clrBitmapDirty |= (1<<1);
                    break;
                }
            }

            //printf("check invalidation %d\n", TexCache.size());
            for (auto it = Cache.begin(); it != Cache.end();)
            {
                TexCacheEntry& entry = it->second;
                u8 invalidateReason = 0;
                if (textureChanged)
                {
                    for (u32 i = 0; i < 2; i++)
                    {
                        if (CheckInvalid(entry.TextureRAMStart[i], entry.TextureRAMSize[i],
                                entry.TextureHash[i],
                                textureDirty.Data,
                                GPU.VRAMFlat_Texture, sizeof(GPU.VRAMFlat_Texture)))
                        {
                            invalidateReason |= TextureScalingDebugTracker::InvalidationReason_Texture;
                            break;
                        }
                    }
                }

                if (texPalChanged && entry.TexPalSize > 0)
                {
                    if (CheckInvalid(entry.TexPalStart, entry.TexPalSize,
                            entry.TexPalHash,
                            texPalDirty.Data,
                            GPU.VRAMFlat_TexPal, sizeof(GPU.VRAMFlat_TexPal)))
                        invalidateReason |= TextureScalingDebugTracker::InvalidationReason_Palette;
                }

                if (invalidateReason == 0)
                {
                    it++;
                    continue;
                }

                Debug.MarkInvalidated(entry.BaseKey, invalidateReason);
                if (frequentChangeInvalidatedBases.emplace(entry.BaseKey, true).second)
                    TrackFrequentChangeInvalidation(entry.BaseKey);
                Debug.CountEvent(&TextureScalingDebugFrameStats::Invalidations);
                if ((invalidateReason & TextureScalingDebugTracker::InvalidationReason_Texture) == 0)
                {
                    it++;
                    continue;
                }

                if (!ArchiveSecondaryCacheEntry(it->first, entry))
                    ReleaseStoragePlace(entry);
                RemoveVariantKey(entry.BaseKey, it->first);
                it = Cache.erase(it);
            }
        }
        if (ProcessDeferredScaleQueue())
            cacheStateChanged = true;
        if (PromoteStableFrequentChangeEntries())
            cacheStateChanged = true;

        return textureChanged || texPalChanged || cacheStateChanged || Debug.IsFrameTextureCaptureActive();
    }

    TexArrayEntry AcquireStoragePlace(u32 widthLog2, u32 heightLog2, u32 scaledWidth, u32 scaledHeight, u8 storageBucket,
                                      bool dedicated, u32 scaleFactor)
    {
        if (dedicated)
            return TexArrayEntry{TexLoader.GenerateTexture(scaledWidth, scaledHeight, 1, scaleFactor), 0, storageBucket, true};

        auto& texArrays = TexArrays[widthLog2][heightLog2][storageBucket];
        auto& freeTextures = FreeTextures[widthLog2][heightLog2][storageBucket];

        if (freeTextures.empty())
        {
            const u32 layers = TexLoader.NeedsSingleLayerMips() ? 1 : TextureArrayLayerCount(scaledWidth, scaledHeight);
            const auto array = TexLoader.GenerateTexture(scaledWidth, scaledHeight, layers, scaleFactor);
            const u64 texels = u64(scaledWidth) * scaledHeight * layers;
            texArrays.push_back({array, texels});
            ArrayTexels += texels;

            for (u32 i = 0; i < layers; i++)
                freeTextures.push_back(TexArrayEntry{array, i, storageBucket, false});
        }

        TexArrayEntry storagePlace = freeTextures.back();
        freeTextures.pop_back();
        return storagePlace;
    }

    void GetTexture(u32 texParam, u32 palBase, TexHandleT& textureHandle, u32& layer, u32*& helper,
                    bool* binaryAlphaTexture = nullptr, const TextureSamplingBounds* samplingBounds = nullptr,
                    bool* cacheHit = nullptr, u32* actualScaleFactor = nullptr, bool forceNative = false)
    {
        u32 rawTexParam = texParam;
        const auto sourceLayout = TextureSourceLayout::Decode(texParam, palBase);
        // remove sampling and texcoord gen params
        texParam = sourceLayout.NormalizedParam;

        u32 fmt = sourceLayout.Format;
        u32 widthLog2 = (texParam >> 20) & 0x7;
        u32 heightLog2 = (texParam >> 23) & 0x7;
        u32 width = sourceLayout.Width;
        u32 height = sourceLayout.Height;
        bool color0Transparent = texParam & (1 << 29);
        u32 addr = sourceLayout.Texture[0].Address;
        TextureSamplingBounds activeSamplingBounds;
        bool hasSamplingBounds = !forceNative && NormalizeSamplingBounds(width, height, samplingBounds, activeSamplingBounds);
        bool useSubrectHandling =
            hasSamplingBounds && !activeSamplingBounds.EdgeExtendMargins &&
            TexLoader.UseFilterableMipSubrectHandling();
        bool useMarginExtension =
            TextureScalingEdgeExtendUnusedMargins && TextureScaleFactor > 1 &&
            hasSamplingBounds && activeSamplingBounds.EdgeExtendMargins;
        bool useSamplingBoundsKey = useSubrectHandling || useMarginExtension;

        u32 texPalStart = sourceLayout.Palette.Address;
        u32 texPalSize = sourceLayout.Palette.Bytes;
        if (fmt == 5)
        {
            texPalStart = palBase * 16;
            texPalSize = 0x10000;
        }
        // Native protected draws coexist with scaled draws of the same atlas.
        // Raw texture parameters occupy only the low 32 bits of this base key.
        u64 baseKey = MakeBaseKey(texParam, fmt) | (forceNative ? (u64(1) << 32) : 0);
        u64 subrectKey = useSamplingBoundsKey ? MakeSubrectKey(activeSamplingBounds) : 0;
        u64 texPalHash = 0;
        if (texPalSize > 0)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.PaletteHash);
            texPalHash = HashTextureSourceRange(GPU.VRAMFlat_TexPal, sizeof(GPU.VRAMFlat_TexPal), texPalStart, texPalSize);
        }
        u64 key = MakeVariantKey(baseKey, texPalHash, texPalSize > 0, subrectKey);
        if (useMarginExtension && Cache.find(key) == Cache.end())
        {
            const bool edgeExtendVariantAtCapacity = EdgeExtendVariantAtCapacity(baseKey);
            if (edgeExtendVariantAtCapacity && ShouldSuppressEdgeExtendVariant(baseKey))
            {
                EdgeExtendSuppressedVariantsThisFrame++;
                activeSamplingBounds = {};
                useMarginExtension = false;
                useSamplingBoundsKey = false;
                subrectKey = 0;
                key = MakeVariantKey(baseKey, texPalHash, texPalSize > 0, subrectKey);
            }
            else if (EdgeExtendNewVariantsThisFrame >= MaxEdgeExtendNewVariantsPerFrame)
            {
                EdgeExtendThrottledVariantsThisFrame++;
                activeSamplingBounds = {};
                useMarginExtension = false;
                useSamplingBoundsKey = false;
                subrectKey = 0;
                key = MakeVariantKey(baseKey, texPalHash, texPalSize > 0, subrectKey);
            }
            else
            {
                EdgeExtendNewVariantsThisFrame++;
                if (edgeExtendVariantAtCapacity)
                    RecordEdgeExtendVariantMiss(baseKey);
            }
        }
        bool deferScaleOnMiss = !forceNative && DeferredScalingEnabled && !InDeferredPromotion && !useSamplingBoundsKey &&
            TextureScaleFactor > 1 && fmt != 0;
        u32 effectiveScaleFactor = (forceNative || deferScaleOnMiss) ? 1 : TextureScaleFactor;
        u32 scaledWidth = width * effectiveScaleFactor;
        u32 scaledHeight = height * effectiveScaleFactor;
        u8 storageBucket = (forceNative || deferScaleOnMiss) ? StorageBucketNative : StorageBucketScaled;
        //printf("%" PRIx64 " %" PRIx32 " %" PRIx32 "\n", key, texParam, palBase);

        assert(fmt != 0 && "no texture is not a texture format!");

        auto it = Cache.find(key);

        const bool expandRestrictedScale = it != Cache.end() && it->second.RestrictedScale &&
            !InDeferredPromotion && Debug.IsFrameTextureCaptureActive();
        if (expandRestrictedScale)
        {
            ReleaseStoragePlace(it->second);
            RemoveVariantKey(it->second.BaseKey, key);
            Cache.erase(it);
            it = Cache.end();
        }

        if (it != Cache.end())
        {
            if (ShouldPromoteFrequentChangeFallbackEntry(it->second))
            {
                const u64 promotionTexels =
                    static_cast<u64>(it->second.SourceWidth) * static_cast<u64>(it->second.SourceHeight);
                FrequentChangeFallbackPromotionsThisFrame++;
                FrequentChangeFallbackPromotionTexelsThisFrame += promotionTexels;

                const TexCacheEntry oldEntry = it->second;
                ReleaseStoragePlace(oldEntry);
                RemoveVariantKey(oldEntry.BaseKey, key);
                Cache.erase(it);

                InFrequentChangeFallbackPromotion = true;
                GetTexture(rawTexParam, palBase, textureHandle, layer, helper, binaryAlphaTexture, samplingBounds,
                           cacheHit, actualScaleFactor, forceNative);
                InFrequentChangeFallbackPromotion = false;
                return;
            }

            if (cacheHit)
                *cacheHit = true;

            TouchVariantKey(key, it->second);
            if (it->second.DeferredScalePending)
            {
                it->second.DeferredUseCount++;
                if (IsDeferredScaleReady(it->second))
                    QueueDeferredScale(key, it->second);
            }
            Debug.CountEvent(&TextureScalingDebugFrameStats::CacheHits);
            textureHandle = it->second.Texture.TextureID;
            layer = it->second.Texture.Layer;
            helper = &it->second.LastVariant;
            if (binaryAlphaTexture)
                *binaryAlphaTexture = it->second.BinaryAlphaTexture;
            if (actualScaleFactor)
                *actualScaleFactor = it->second.ScaleFactor;
            if (!InDeferredPromotion && Debug.IsFrameTextureCaptureActive())
            {
                TextureScalingDebugFrameTexture frameTexture = MakeDebugFrameTextureRecord(
                    key, baseKey, rawTexParam, palBase, fmt, it->second.SourceWidth, it->second.SourceHeight,
                    it->second.ResultWidth, it->second.ResultHeight, it->second.ScaleFactor,
                    activeSamplingBounds, addr, it->second.TextureRAMStart[1],
                    texPalStart, color0Transparent);
                frameTexture.CacheHit = true;
                frameTexture.BinaryAlphaTexture = it->second.BinaryAlphaTexture;
                frameTexture.UsedFrequentChangeFallback = it->second.UsedFrequentChangeFallback;
                frameTexture.DeferredScalePending = it->second.DeferredScalePending;
                frameTexture.FrequentChangeHot = IsFrequentChangeHot(baseKey);
                TexLoader.ReadTextureLayerPreviewRGBA8(it->second.Texture.TextureID,
                                                       it->second.Texture.Layer,
                                                       it->second.ResultWidth,
                                                       it->second.ResultHeight,
                                                       it->second.OutputFormat,
                                                       frameTexture.ResultRGBA);
                Debug.RecordFrameTexture(std::move(frameTexture));
            }
            return;
        }

        if (cacheHit)
            *cacheHit = false;

        if (!InDeferredPromotion)
            Debug.CountEvent(&TextureScalingDebugFrameStats::CacheMisses);

        ScopedTextureCacheTiming missTiming(*this, TextureFrameTiming.MissTotal);

        TextureScalingDebugLastMiss lastMiss = {};
        lastMiss.Valid = true;
        lastMiss.UsedScaling = effectiveScaleFactor > 1;
        lastMiss.AlgorithmIndex = RendererSettings::GetGLScaleAlgorithmIndex(TexLoader.ScalingAlgorithm());
        lastMiss.ScaleFactor = effectiveScaleFactor;
        lastMiss.TexParam = rawTexParam;
        lastMiss.PalBase = palBase;

        lastMiss.SourceWidth = width;
        lastMiss.SourceHeight = height;
        lastMiss.ResultWidth = scaledWidth;
        lastMiss.ResultHeight = scaledHeight;

        if (!InDeferredPromotion)
            Debug.PopulateInvalidation(baseKey, lastMiss);
        // Expanding an already scaled entry for inspection must retain its scaler.
        // A later hot-texture classification applies to real misses, not this refresh.
        bool useFrequentChangeFallback = !expandRestrictedScale && !forceNative && !deferScaleOnMiss && !InFrequentChangeFallbackPromotion &&
            ShouldUseFrequentChangeFallback(baseKey);

        TexCacheEntry entry = {0};
        entry.BaseKey = baseKey;
        entry.RawTexParam = rawTexParam;
        entry.PalBase = palBase;
        entry.StorageBucket = storageBucket;
        entry.BinaryAlphaTexture = false;
        entry.UsedFrequentChangeFallback = false;
        entry.DeferredScalePending = deferScaleOnMiss;
        entry.DeferredUseCount = deferScaleOnMiss ? 1 : 0;
        entry.DeferredFirstSeenFrame = FrameIndex;
        entry.CreatedFrame = FrameIndex;
        entry.SamplingBoundsEdgeExtendMargins = useMarginExtension;

        entry.TextureRAMStart[0] = addr;
        entry.WidthLog2 = widthLog2;
        entry.HeightLog2 = heightLog2;
        entry.TexPalStart = texPalStart;
        entry.TexPalSize = texPalSize;

        int outputFmt = TexLoader.PreferredOutputFormat();
        const TextureVRAMView vram = VRAMView();

        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.Decode);
            // apparently a new texture
            if (fmt == 7)
            {
                entry.TextureRAMSize[0] = sourceLayout.Texture[0].Bytes;

                switch (outputFmt)
                {
                case outputFmt_RGB6A5:
                    ConvertBitmapTexture<outputFmt_RGB6A5>(width, height, DecodeBuffer(width * height), addr, vram);
                    break;
                case outputFmt_RGBA8:
                    ConvertBitmapTexture<outputFmt_RGBA8>(width, height, DecodeBuffer(width * height), addr, vram);
                    break;
                case outputFmt_BGRA8:
                    ConvertBitmapTexture<outputFmt_BGRA8>(width, height, DecodeBuffer(width * height), addr, vram);
                    break;
                }
            }
            else if (fmt == 5)
            {
                u32 slot1addr = sourceLayout.Texture[1].Address;

                entry.TextureRAMSize[0] = sourceLayout.Texture[0].Bytes;
                entry.TextureRAMStart[1] = slot1addr;
                entry.TextureRAMSize[1] = sourceLayout.Texture[1].Bytes;

                switch (outputFmt)
                {
                case outputFmt_RGB6A5:
                    ConvertCompressedTexture<outputFmt_RGB6A5>(width, height, DecodeBuffer(width * height), addr, slot1addr, entry.TexPalStart, vram);
                    break;
                case outputFmt_RGBA8:
                    ConvertCompressedTexture<outputFmt_RGBA8>(width, height, DecodeBuffer(width * height), addr, slot1addr, entry.TexPalStart, vram);
                    break;
                case outputFmt_BGRA8:
                    ConvertCompressedTexture<outputFmt_BGRA8>(width, height, DecodeBuffer(width * height), addr, slot1addr, entry.TexPalStart, vram);
                    break;
                }
            }
            else
            {
                u32 texSize = sourceLayout.Texture[0].Bytes, palAddr = texPalStart;
                u32 numPalEntries = sourceLayout.Palette.Bytes / 2;

                /*printf("creating texture | fmt: %d | %dx%d | %08x | %08x\n", fmt, width, height, addr, palAddr);
                svcSleepThread(1000*1000);*/

                entry.TextureRAMSize[0] = texSize;
                entry.TexPalSize = numPalEntries*2;

                //assert(entry.TexPalStart+entry.TexPalSize <= 128*1024*1024);

                switch (fmt)
                {
                case 1:
                    switch (outputFmt)
                    {
                    case outputFmt_RGB6A5: ConvertAXIYTexture<outputFmt_RGB6A5, 3, 5>(width, height, DecodeBuffer(width * height), addr, palAddr, vram); break;
                    case outputFmt_RGBA8: ConvertAXIYTexture<outputFmt_RGBA8, 3, 5>(width, height, DecodeBuffer(width * height), addr, palAddr, vram); break;
                    case outputFmt_BGRA8: ConvertAXIYTexture<outputFmt_BGRA8, 3, 5>(width, height, DecodeBuffer(width * height), addr, palAddr, vram); break;
                    }
                    break;
                case 6:
                    switch (outputFmt)
                    {
                    case outputFmt_RGB6A5: ConvertAXIYTexture<outputFmt_RGB6A5, 5, 3>(width, height, DecodeBuffer(width * height), addr, palAddr, vram); break;
                    case outputFmt_RGBA8: ConvertAXIYTexture<outputFmt_RGBA8, 5, 3>(width, height, DecodeBuffer(width * height), addr, palAddr, vram); break;
                    case outputFmt_BGRA8: ConvertAXIYTexture<outputFmt_BGRA8, 5, 3>(width, height, DecodeBuffer(width * height), addr, palAddr, vram); break;
                    }
                    break;
                case 2:
                    switch (outputFmt)
                    {
                    case outputFmt_RGB6A5: ConvertNColorsTexture<outputFmt_RGB6A5, 2>(width, height, DecodeBuffer(width * height), addr, palAddr, color0Transparent, vram); break;
                    case outputFmt_RGBA8: ConvertNColorsTexture<outputFmt_RGBA8, 2>(width, height, DecodeBuffer(width * height), addr, palAddr, color0Transparent, vram); break;
                    case outputFmt_BGRA8: ConvertNColorsTexture<outputFmt_BGRA8, 2>(width, height, DecodeBuffer(width * height), addr, palAddr, color0Transparent, vram); break;
                    }
                    break;
                case 3:
                    switch (outputFmt)
                    {
                    case outputFmt_RGB6A5: ConvertNColorsTexture<outputFmt_RGB6A5, 4>(width, height, DecodeBuffer(width * height), addr, palAddr, color0Transparent, vram); break;
                    case outputFmt_RGBA8: ConvertNColorsTexture<outputFmt_RGBA8, 4>(width, height, DecodeBuffer(width * height), addr, palAddr, color0Transparent, vram); break;
                    case outputFmt_BGRA8: ConvertNColorsTexture<outputFmt_BGRA8, 4>(width, height, DecodeBuffer(width * height), addr, palAddr, color0Transparent, vram); break;
                    }
                    break;
                case 4:
                    switch (outputFmt)
                    {
                    case outputFmt_RGB6A5: ConvertNColorsTexture<outputFmt_RGB6A5, 8>(width, height, DecodeBuffer(width * height), addr, palAddr, color0Transparent, vram); break;
                    case outputFmt_RGBA8: ConvertNColorsTexture<outputFmt_RGBA8, 8>(width, height, DecodeBuffer(width * height), addr, palAddr, color0Transparent, vram); break;
                    case outputFmt_BGRA8: ConvertNColorsTexture<outputFmt_BGRA8, 8>(width, height, DecodeBuffer(width * height), addr, palAddr, color0Transparent, vram); break;
                    }
                    break;
                }
            }
        }

        if (useSubrectHandling)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.BoundsProcess);
            const u32 cropWidth = activeSamplingBounds.X1 - activeSamplingBounds.X0;
            const u32 cropHeight = activeSamplingBounds.Y1 - activeSamplingBounds.Y0;
            CropTexture(width, height, DecodeBufferStorage.data(), activeSamplingBounds, CroppedBufferStorage);
            DecodeBufferStorage.swap(CroppedBufferStorage);
            width = cropWidth;
            height = cropHeight;
            scaledWidth = width * effectiveScaleFactor;
            scaledHeight = height * effectiveScaleFactor;
        }
        else if (useMarginExtension)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.BoundsProcess);
            EdgeExtendTextureMargins(width, height, DecodeBufferStorage.data(), activeSamplingBounds);
        }

        entry.SourceWidth = width;
        entry.SourceHeight = height;
        entry.ResultWidth = scaledWidth;
        entry.ResultHeight = scaledHeight;
        entry.ScaleFactor = effectiveScaleFactor;
        entry.OutputFormat = outputFmt;
        if (actualScaleFactor)
            *actualScaleFactor = effectiveScaleFactor;

        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.TextureHash);
            for (int i = 0; i < 2; i++)
            {
                if (entry.TextureRAMSize[i])
                    entry.TextureHash[i] = HashTextureSourceRange(GPU.VRAMFlat_Texture, sizeof(GPU.VRAMFlat_Texture),
                        entry.TextureRAMStart[i], entry.TextureRAMSize[i]);
            }
            if (entry.TexPalSize)
                entry.TexPalHash = texPalHash;
        }

        bool restoredSecondary = false;
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.SecondaryRestore);
            restoredSecondary = TryRestoreSecondaryCacheEntry(key, entry, textureHandle, layer, helper,
                binaryAlphaTexture, activeSamplingBounds, addr, fmt, color0Transparent);
        }
        if (restoredSecondary)
            return;

        TexArrayEntry storagePlace;
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.StorageAlloc);
            storagePlace =
                AcquireStoragePlace(widthLog2, heightLog2, scaledWidth, scaledHeight, storageBucket, useSubrectHandling,
                                    effectiveScaleFactor);
        }
        entry.Texture = storagePlace;
        lastMiss.SourceWidth = width;
        lastMiss.SourceHeight = height;
        lastMiss.ResultWidth = scaledWidth;
        lastMiss.ResultHeight = scaledHeight;

        const bool captureFrameTexture = !InDeferredPromotion && Debug.IsFrameTextureCaptureActive();
        const bool captureMissImages = !InDeferredPromotion && Debug.ConsumeLastMissImageCaptureRequest();
        const bool capturePreviewImages = captureMissImages || captureFrameTexture;
        const u32* uploadData = DecodeBufferStorage.data();
        const u32* sourcePreviewData = nullptr;
        const u32* resultPreviewData = nullptr;
        bool uploadedDirectly = false;
        bool uploadedCustomMipChain = false;
        bool binaryAlphaTextureValue = false;
        bool binaryAlphaTextureKnown = false;
        bool sourceBinaryAlphaTextureValue = false;
        bool sourceBinaryAlphaTextureKnown = false;
        bool conservativeAtlasFallback = false;
        bool conservativeAtlasFallbackKnown = false;
        const u32* filterableMipSourceRGBA8 = nullptr;
        bool packScaledBinaryAlpha = false;
        RGB6RepackPolicy filterableMipSourceRepackPolicy = RGB6RepackPolicy::NativeRGB5Expansion;
        const u32* sourceMipNativeRGBA8 = nullptr;
        RGB6RepackPolicy sourceMipNativeRepackPolicy = RGB6RepackPolicy::NativeRGB5Expansion;
        std::vector<u32> sourceMipNativeRGBA8Storage;
        TexcacheMipChain filterableMipChain;
        if (effectiveScaleFactor > 1)
        {
            bool usedCustomScaler = false;
            auto scalingAlgorithm = TexLoader.ScalingAlgorithm();
            const bool useGPUScaleAlgorithm = TextureScaleUsesGPUAlgorithm(scalingAlgorithm);
            if (!useSubrectHandling && !useFrequentChangeFallback && useGPUScaleAlgorithm)
            {
                bool binaryAlpha = false;
                u32* rgbaBuffer = DecodeRGBA8Buffer(width * height);
                {
                    ScopedTextureCacheTiming timing(*this, TextureFrameTiming.ScaleSourceDecode);
                    TextureScaleDecodeSourceRGBA8(fmt, width, height, rgbaBuffer, addr, entry.TextureRAMStart[1],
                                                  entry.TexPalStart, color0Transparent, vram);
                    if (useMarginExtension)
                        EdgeExtendTextureMargins(width, height, rgbaBuffer, activeSamplingBounds);
                }
                if (capturePreviewImages)
                    sourcePreviewData = rgbaBuffer;
                bool hasTransparentAlpha = false;
                {
                    ScopedTextureCacheTiming timing(*this, TextureFrameTiming.ScaleAlphaPrep);
                    binaryAlpha = TextureHasBinaryAlpha(width, height, rgbaBuffer, 255, &hasTransparentAlpha);
                    packScaledBinaryAlpha = binaryAlpha;
                    binaryAlphaTextureValue = binaryAlpha && hasTransparentAlpha;
                    binaryAlphaTextureKnown = true;
                    sourceBinaryAlphaTextureValue = binaryAlphaTextureValue;
                    sourceBinaryAlphaTextureKnown = true;
                    if (binaryAlpha && hasTransparentAlpha && TexLoader.UseFilterableMipTopologyHandling())
                    {
                        conservativeAtlasFallback = TextureMipShouldUseConservativeAtlasFallback(width, height, rgbaBuffer);
                        conservativeAtlasFallbackKnown = true;
                    }
                }
                bool useImprovedFilterableMipPath =
                    TexLoader.FilterableSamplingEnabled() &&
                    TexLoader.UseFilterableMipAlphaHandling() &&
                    (!TexLoader.UseFilterableMipTopologyHandling() || !conservativeAtlasFallback ||
                     useSubrectHandling) &&
                    binaryAlpha && hasTransparentAlpha;
                bool sourceTransparentRGBPadded = false;
                if (binaryAlpha && hasTransparentAlpha && !TexLoader.UseLegacyAlphaHandling() &&
                    (!useImprovedFilterableMipPath || effectiveScaleFactor > 1))
                {
                    ScopedTextureCacheTiming timing(*this, TextureFrameTiming.ScaleAlphaPrep);
                    if (TexLoader.UseQualityAlphaHandling())
                        PadTransparentTextureRGB(width, height, rgbaBuffer);
                    else
                        PadTransparentTextureRGBFast(width, height, rgbaBuffer);
                    sourceTransparentRGBPadded = true;
                }
                sourceMipNativeRGBA8 = rgbaBuffer;
                sourceMipNativeRepackPolicy = RGB6RepackPolicy::NativeRGB5Expansion;
                bool processedGPUDirect = false;
                const bool useDefaultFilterableBinaryAlphaMips =
                    TexLoader.FilterableSamplingEnabled() &&
                    TexLoader.UseFilterableMipAlphaHandling() &&
                    binaryAlpha &&
                    !useImprovedFilterableMipPath;
                const bool useSourceScaledCPUPath =
                    TextureSourceMipScalingEnabled(TexLoader.UseSourceMipScaling(),
                        TexLoader.FilterableSamplingEnabled(),effectiveScaleFactor);
                if (!useSourceScaledCPUPath)
                {
                    ScopedTextureCacheTiming timing(*this, TextureFrameTiming.GPUScale);
                    processedGPUDirect = TexLoader.ProcessTextureGPUScaleToCacheLayer(width, height, effectiveScaleFactor, rgbaBuffer,
                        outputFmt, RGB6RepackPolicy::NativeRGB5Expansion, binaryAlpha,
                        storagePlace.TextureID, storagePlace.Layer,
                        capturePreviewImages ? &ScaledRGBA8Storage : nullptr,
                        useImprovedFilterableMipPath,
                        useDefaultFilterableBinaryAlphaMips,
                        useImprovedFilterableMipPath && sourceTransparentRGBPadded,
                        useMarginExtension ? &activeSamplingBounds : nullptr,
                        &entry.RestrictedScale);
                }
                if (processedGPUDirect)
                {
                    if (capturePreviewImages && !ScaledRGBA8Storage.empty())
                        resultPreviewData = ScaledRGBA8Storage.data();
                    uploadData = nullptr;
                    uploadedDirectly = true;
                    usedCustomScaler = true;
                    lastMiss.UsedGPUScaler = true;
                    lastMiss.UsedGPUDirectRepack = true;
                    lastMiss.UsedXBRZ = scalingAlgorithm == RendererSettings::GLScaleAlgorithm::XBRZ;
                    lastMiss.UsedSpline36 = scalingAlgorithm == RendererSettings::GLScaleAlgorithm::Spline36;
                    Debug.CountEvent(&TextureScalingDebugFrameStats::ScaledUploads);
                    Debug.CountEvent(&TextureScalingDebugFrameStats::GPUScaledUploads);
                    Debug.CountEvent(&TextureScalingDebugFrameStats::GPUDirectRepackUploads);
                    if (lastMiss.UsedXBRZ)
                        Debug.CountEvent(&TextureScalingDebugFrameStats::XBRZScaledUploads);
                    if (lastMiss.UsedSpline36)
                        Debug.CountEvent(&TextureScalingDebugFrameStats::Spline36ScaledUploads);
                }
                else
                {
                    bool processedGPUReadback = false;
                    {
                        ScopedTextureCacheTiming timing(*this, TextureFrameTiming.GPUScale);
                        processedGPUReadback = TexLoader.ProcessTextureGPUScale(width, height, effectiveScaleFactor,
                            rgbaBuffer, ScaledRGBA8Storage);
                    }
                    if (processedGPUReadback)
                    {
                        uploadData = nullptr; // Pack only if a custom mip chain does not supply level zero.
                        resultPreviewData = ScaledRGBA8Storage.data();
                        filterableMipSourceRGBA8 = ScaledRGBA8Storage.data();
                        filterableMipSourceRepackPolicy = RGB6RepackPolicy::NativeRGB5Expansion;
                        usedCustomScaler = true;
                        lastMiss.UsedGPUScaler = true;
                        lastMiss.UsedXBRZ = scalingAlgorithm == RendererSettings::GLScaleAlgorithm::XBRZ;
                        lastMiss.UsedSpline36 = scalingAlgorithm == RendererSettings::GLScaleAlgorithm::Spline36;
                        Debug.CountEvent(&TextureScalingDebugFrameStats::ScaledUploads);
                        Debug.CountEvent(&TextureScalingDebugFrameStats::GPUScaledUploads);
                        Debug.CountEvent(&TextureScalingDebugFrameStats::GPULegacyReadbackUploads);
                        if (lastMiss.UsedXBRZ)
                            Debug.CountEvent(&TextureScalingDebugFrameStats::XBRZScaledUploads);
                        if (lastMiss.UsedSpline36)
                            Debug.CountEvent(&TextureScalingDebugFrameStats::Spline36ScaledUploads);
                    }
                    else
                    {
                        bool processedXBRZ = false;
                        if (scalingAlgorithm == RendererSettings::GLScaleAlgorithm::XBRZ)
                        {
                            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.CPUScale);
                            processedXBRZ = TextureScaleRunXBRZ(width, height, effectiveScaleFactor,
                                rgbaBuffer, ScaledRGBA8Storage);
                        }
                        if (processedXBRZ)
                        {
                            uploadData = nullptr;
                            resultPreviewData = ScaledRGBA8Storage.data();
                            filterableMipSourceRGBA8 = ScaledRGBA8Storage.data();
                            filterableMipSourceRepackPolicy = RGB6RepackPolicy::NativeRGB5Expansion;
                            usedCustomScaler = true;
                            lastMiss.UsedXBRZ = true;
                            Debug.CountEvent(&TextureScalingDebugFrameStats::ScaledUploads);
                            Debug.CountEvent(&TextureScalingDebugFrameStats::XBRZScaledUploads);
                        }
                    }
                }
            }

            if (!usedCustomScaler)
            {
                ScopedTextureCacheTiming timing(*this, TextureFrameTiming.CPUScale);
                u32* scaledBuffer = ScaledBuffer(scaledWidth * scaledHeight);
                TextureScaleRunCPUFallback(outputFmt, width, height, DecodeBufferStorage.data(), effectiveScaleFactor,
                                           scaledBuffer, useFrequentChangeFallback);
                uploadData = scaledBuffer;
                if (useFrequentChangeFallback)
                {
                    entry.UsedFrequentChangeFallback = true;
                    lastMiss.UsedFrequentChangeFallback = true;
                    Debug.CountEvent(&TextureScalingDebugFrameStats::ScaledUploads);
                    Debug.CountEvent(&TextureScalingDebugFrameStats::FrequentChangeFallbackUploads);
                }
                if (!useFrequentChangeFallback)
                {
                    lastMiss.UsedSpline36 = true;
                    Debug.CountEvent(&TextureScalingDebugFrameStats::ScaledUploads);
                    Debug.CountEvent(&TextureScalingDebugFrameStats::Spline36ScaledUploads);
                }
            }
        }
        else if (deferScaleOnMiss)
        {
            lastMiss.UsedDeferredUnscaledUpload = true;
            Debug.CountEvent(&TextureScalingDebugFrameStats::DeferredUnscaledUploads);
        }

        const bool sourceScaledMipLevels = TextureSourceMipScalingEnabled(
            TexLoader.UseSourceMipScaling(),TexLoader.FilterableSamplingEnabled(),effectiveScaleFactor);

        if (!uploadedDirectly && (filterableMipSourceRGBA8 || uploadData) &&
            TexLoader.FilterableSamplingEnabled() &&
            (TexLoader.UseFilterableMipAlphaHandling() || sourceScaledMipLevels))
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.MipPrep);
            if (sourceScaledMipLevels && sourceMipNativeRGBA8 == nullptr)
            {
                sourceMipNativeRGBA8Storage.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
                switch (outputFmt)
                {
                case outputFmt_RGB6A5:
                    ConvertOutputBufferToPreviewRGBA8<outputFmt_RGB6A5>(width, height, DecodeBufferStorage.data(),
                                                                        sourceMipNativeRGBA8Storage.data());
                    break;
                case outputFmt_RGBA8:
                    ConvertOutputBufferToPreviewRGBA8<outputFmt_RGBA8>(width, height, DecodeBufferStorage.data(),
                                                                       sourceMipNativeRGBA8Storage.data());
                    break;
                case outputFmt_BGRA8:
                    ConvertOutputBufferToPreviewRGBA8<outputFmt_BGRA8>(width, height, DecodeBufferStorage.data(),
                                                                       sourceMipNativeRGBA8Storage.data());
                    break;
                }
                sourceMipNativeRGBA8 = sourceMipNativeRGBA8Storage.data();
                sourceMipNativeRepackPolicy = RGB6RepackPolicy::PreserveExpandedRGB6;
            }

            u32* mipRGBA8 = PreviewBuffer(static_cast<size_t>(scaledWidth) * static_cast<size_t>(scaledHeight));
            RGB6RepackPolicy mipRepackPolicy = RGB6RepackPolicy::PreserveExpandedRGB6;
            if (filterableMipSourceRGBA8)
            {
                mipRepackPolicy = filterableMipSourceRepackPolicy;
                const size_t pixelCount = static_cast<size_t>(scaledWidth) * static_cast<size_t>(scaledHeight);
                std::copy(filterableMipSourceRGBA8, filterableMipSourceRGBA8 + pixelCount, mipRGBA8);
                if (sourceBinaryAlphaTextureKnown && sourceBinaryAlphaTextureValue)
                {
                    TextureMipApplyBinaryAlphaCutout(mipRGBA8,pixelCount);
                }
            }
            else
            {
                switch (outputFmt)
                {
                case outputFmt_RGB6A5:
                    ConvertOutputBufferToPreviewRGBA8<outputFmt_RGB6A5>(scaledWidth, scaledHeight, uploadData, mipRGBA8);
                    break;
                case outputFmt_RGBA8:
                    ConvertOutputBufferToPreviewRGBA8<outputFmt_RGBA8>(scaledWidth, scaledHeight, uploadData, mipRGBA8);
                    break;
                case outputFmt_BGRA8:
                    ConvertOutputBufferToPreviewRGBA8<outputFmt_BGRA8>(scaledWidth, scaledHeight, uploadData, mipRGBA8);
                    break;
                }
            }

            bool hasTransparentAlpha = false;
            bool binaryAlpha = TextureHasBinaryAlpha(scaledWidth, scaledHeight, mipRGBA8, 255, &hasTransparentAlpha);
            const bool filterableBinaryAlpha = binaryAlpha && hasTransparentAlpha;
            if (sourceBinaryAlphaTextureKnown)
            {
                binaryAlphaTextureValue = sourceBinaryAlphaTextureValue;
                binaryAlphaTextureKnown = true;
            }
            else
            {
                binaryAlphaTextureValue = filterableBinaryAlpha;
                binaryAlphaTextureKnown = true;
            }

            if (TextureMipBuildSourceScaledChain(
                    filterableMipChain,
                    TexLoader,
                    width,
                    height,
                    scaledWidth,
                    scaledHeight,
                    effectiveScaleFactor,
                    mipRGBA8,
                    mipRepackPolicy,
                    sourceMipNativeRGBA8,
                    sourceMipNativeRepackPolicy,
                    sourceScaledMipLevels,
                    sourceBinaryAlphaTextureKnown,
                    sourceBinaryAlphaTextureValue,
                    outputFmt))
            {
                uploadData = filterableMipChain.Levels[0].UploadPixels().data();
                uploadedCustomMipChain = true;

                if (capturePreviewImages)
                    resultPreviewData = filterableMipChain.Levels[0].PreviewRGBA8.data();
            }

            if (!uploadedCustomMipChain && binaryAlphaTextureValue)
            {
                const bool useTopologyAwareMipHandling = TexLoader.UseFilterableMipTopologyHandling();
                if (useTopologyAwareMipHandling && !conservativeAtlasFallbackKnown)
                {
                    conservativeAtlasFallback = TextureMipShouldUseConservativeAtlasFallback(scaledWidth, scaledHeight, mipRGBA8);
                    conservativeAtlasFallbackKnown = true;
                }
                const bool useAlphaAwareMipChain =
                    !useTopologyAwareMipHandling || !conservativeAtlasFallback || useSubrectHandling;
                const bool useImprovedMipColors = false;

                if (useAlphaAwareMipChain)
                {
                    if (TexLoader.UseQualityAlphaHandling())
                        PadTransparentTextureRGB(scaledWidth, scaledHeight, mipRGBA8);
                    else
                        PadTransparentTextureRGBFast(scaledWidth, scaledHeight, mipRGBA8);
                }

                if (useAlphaAwareMipChain)
                {
                    TextureMipBuildAlphaAwareChain(
                        filterableMipChain,
                        TexLoader,
                        scaledWidth,
                        scaledHeight,
                        effectiveScaleFactor,
                        mipRGBA8,
                        mipRepackPolicy,
                        outputFmt,
                        useImprovedMipColors);
                    uploadData = filterableMipChain.Levels[0].UploadPixels().data();
                    uploadedCustomMipChain = true;

                    if (capturePreviewImages)
                        resultPreviewData = filterableMipChain.Levels[0].PreviewRGBA8.data();
                }
            }
        }

        if (!uploadedDirectly && !uploadedCustomMipChain && filterableMipSourceRGBA8)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.CPUScale);
            u32* scaled = ScaledBuffer(scaledWidth * scaledHeight);
            TextureScalePackRGBA8ToOutput(outputFmt, scaledWidth, scaledHeight,
                                          filterableMipSourceRGBA8, scaled, packScaledBinaryAlpha);
            uploadData = scaled;
        }

        if (!binaryAlphaTextureKnown && !uploadedDirectly && uploadData)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.BinaryAlphaScan);
            u32* preview = PreviewBuffer(static_cast<size_t>(scaledWidth) * static_cast<size_t>(scaledHeight));
            switch (outputFmt)
            {
            case outputFmt_RGB6A5:
                ConvertOutputBufferToPreviewRGBA8<outputFmt_RGB6A5>(scaledWidth, scaledHeight, uploadData, preview);
                break;
            case outputFmt_RGBA8:
                ConvertOutputBufferToPreviewRGBA8<outputFmt_RGBA8>(scaledWidth, scaledHeight, uploadData, preview);
                break;
            case outputFmt_BGRA8:
                ConvertOutputBufferToPreviewRGBA8<outputFmt_BGRA8>(scaledWidth, scaledHeight, uploadData, preview);
                break;
            }

            bool hasTransparentAlpha = false;
            bool binaryAlpha = TextureHasBinaryAlpha(scaledWidth, scaledHeight, preview, 255, &hasTransparentAlpha);
            binaryAlphaTextureValue = binaryAlpha && hasTransparentAlpha;
            binaryAlphaTextureKnown = true;
        }

        if (capturePreviewImages && !sourcePreviewData)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.PreviewCapture);
            u32* preview = PreviewBuffer(width * height);
            switch (outputFmt)
            {
            case outputFmt_RGB6A5:
                ConvertOutputBufferToPreviewRGBA8<outputFmt_RGB6A5>(width, height, DecodeBufferStorage.data(), preview);
                break;
            case outputFmt_RGBA8:
                ConvertOutputBufferToPreviewRGBA8<outputFmt_RGBA8>(width, height, DecodeBufferStorage.data(), preview);
                break;
            case outputFmt_BGRA8:
                ConvertOutputBufferToPreviewRGBA8<outputFmt_BGRA8>(width, height, DecodeBufferStorage.data(), preview);
                break;
            }
            lastMiss.SourceRGBA.assign(preview, preview + (static_cast<size_t>(width) * static_cast<size_t>(height)));
        }
        else if (capturePreviewImages && sourcePreviewData)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.PreviewCapture);
            lastMiss.SourceRGBA.assign(sourcePreviewData, sourcePreviewData + (static_cast<size_t>(width) * static_cast<size_t>(height)));
        }

        if (capturePreviewImages && !resultPreviewData && uploadData)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.PreviewCapture);
            u32* preview = PreviewBuffer(scaledWidth * scaledHeight);
            switch (outputFmt)
            {
            case outputFmt_RGB6A5:
                ConvertOutputBufferToPreviewRGBA8<outputFmt_RGB6A5>(scaledWidth, scaledHeight, uploadData, preview);
                break;
            case outputFmt_RGBA8:
                ConvertOutputBufferToPreviewRGBA8<outputFmt_RGBA8>(scaledWidth, scaledHeight, uploadData, preview);
                break;
            case outputFmt_BGRA8:
                ConvertOutputBufferToPreviewRGBA8<outputFmt_BGRA8>(scaledWidth, scaledHeight, uploadData, preview);
                break;
            }
            lastMiss.ResultRGBA.assign(preview, preview + (static_cast<size_t>(scaledWidth) * static_cast<size_t>(scaledHeight)));
        }
        else if (capturePreviewImages && resultPreviewData)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.PreviewCapture);
            lastMiss.ResultRGBA.assign(resultPreviewData, resultPreviewData + (static_cast<size_t>(scaledWidth) * static_cast<size_t>(scaledHeight)));
        }

        if (!uploadedDirectly && uploadData)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.Upload);
            if (uploadedCustomMipChain)
            {
                for (size_t level = 0; level < filterableMipChain.Levels.size(); level++)
                {
                    auto& mipLevel = filterableMipChain.Levels[level];
                    TexLoader.UploadTextureLevel(storagePlace.TextureID,
                                                 mipLevel.Width,
                                                 mipLevel.Height,
                                                 storagePlace.Layer,
                                                 static_cast<u32>(level),
                                                 mipLevel.UploadPixels().data());
                }
            }
            else
            {
                TexLoader.UploadTexture(storagePlace.TextureID, scaledWidth, scaledHeight, storagePlace.Layer, uploadData);
            }
        }
        Debug.CountEvent(&TextureScalingDebugFrameStats::Uploads);
        Debug.CountPixels(&TextureScalingDebugFrameStats::SourcePixels, static_cast<u64>(width) * static_cast<u64>(height));
        Debug.CountPixels(&TextureScalingDebugFrameStats::UploadPixels, static_cast<u64>(scaledWidth) * static_cast<u64>(scaledHeight));
        //printf("using storage place %d %d | %d %d (%d)\n", width, height, storagePlace.TexArrayIdx, storagePlace.LayerIdx, array.ImageDescriptor);

        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.CacheInsert);
            textureHandle = storagePlace.TextureID;
            layer = storagePlace.Layer;
            entry.BinaryAlphaTexture = binaryAlphaTextureValue;
            auto inserted = Cache.emplace(std::make_pair(key, entry));
            helper = &inserted.first->second.LastVariant;
            if (binaryAlphaTexture)
                *binaryAlphaTexture = binaryAlphaTextureValue;
            TouchVariantKey(key, inserted.first->second);
            TrimPaletteVariantsAfterInsert(baseKey);
        }
        if (captureFrameTexture)
        {
            ScopedTextureCacheTiming timing(*this, TextureFrameTiming.PreviewCapture);
            TextureScalingDebugFrameTexture frameTexture = MakeDebugFrameTextureRecord(
                key, baseKey, rawTexParam, palBase, fmt, width, height, scaledWidth, scaledHeight,
                effectiveScaleFactor, activeSamplingBounds, addr, entry.TextureRAMStart[1],
                entry.TexPalStart, color0Transparent);
            frameTexture.CacheMiss = true;
            frameTexture.BinaryAlphaTexture = binaryAlphaTextureValue;
            frameTexture.DeferredScalePending = entry.DeferredScalePending;
            frameTexture.FrequentChangeHot = IsFrequentChangeHot(baseKey);
            frameTexture.UsedGPUScaler = lastMiss.UsedGPUScaler;
            frameTexture.UsedGPUDirectRepack = lastMiss.UsedGPUDirectRepack;
            frameTexture.UsedFrequentChangeFallback = lastMiss.UsedFrequentChangeFallback;
            frameTexture.UsedDeferredUnscaledUpload = lastMiss.UsedDeferredUnscaledUpload;
            frameTexture.UsedXBRZ = lastMiss.UsedXBRZ;
            frameTexture.UsedSpline36 = lastMiss.UsedSpline36;
            frameTexture.SourceRGBA = lastMiss.SourceRGBA;
            frameTexture.ResultRGBA = lastMiss.ResultRGBA;
            if (frameTexture.ResultRGBA.empty())
            {
                TexLoader.ReadTextureLayerPreviewRGBA8(storagePlace.TextureID,
                                                       storagePlace.Layer,
                                                       scaledWidth,
                                                       scaledHeight,
                                                       outputFmt,
                                                       frameTexture.ResultRGBA);
            }
            if (!frameTexture.SourceRGBA.empty())
            {
                bool hasTransparentAlpha = false;
                frameTexture.SourceBinaryAlpha = TextureHasBinaryAlpha(frameTexture.SourceWidth,
                                                                       frameTexture.SourceHeight,
                                                                       frameTexture.SourceRGBA.data(),
                                                                       255,
                                                                       &hasTransparentAlpha);
                frameTexture.SourceHasTransparentAlpha = hasTransparentAlpha;
            }
            Debug.RecordFrameTexture(std::move(frameTexture));
        }
        if (!InDeferredPromotion)
            Debug.RecordLastMiss(std::move(lastMiss));
    }

    void Reset()
    {
        TexLoader.ReleaseWorkspaces();
        for (auto& entry : ReconstructedTextures) TexLoader.DeleteTexture(entry.Handle);
        ReconstructedTextures.clear();
        ReconstructionWorkspace.Reset();
        std::vector<u32>().swap(ReconstructionSource);
        ReconstructionPlan.Reset();
        ReconstructionHits = ReconstructionBuilds = 0;
        ReconstructionBuiltTexels = 0;
        for (const auto& cacheEntry : Cache)
        {
            if (cacheEntry.second.Texture.Dedicated)
                TexLoader.DeleteTexture(cacheEntry.second.Texture.TextureID);
        }

        for (u32 i = 0; i < 8; i++)
        {
            for (u32 j = 0; j < 8; j++)
            {
                for (u32 bucket = 0; bucket < 2; bucket++)
                {
                    for (u32 k = 0; k < TexArrays[i][j][bucket].size(); k++)
                        TexLoader.DeleteTexture(TexArrays[i][j][bucket][k].Handle);
                    TexArrays[i][j][bucket].clear();
                    FreeTextures[i][j][bucket].clear();
                }
            }
        }
        ArrayTexels = 0;
        Cache.clear();
        SecondaryCache.clear();
        SecondaryCacheTexels = 0;
        FrequentChangeByBase.clear();
        EdgeExtendChurnByBase.clear();
        VariantKeysByBase.clear();
        OverBudgetPaletteBases.clear();
        DeferredScaleQueue.clear();
        Debug.ResetCacheState();
        EdgeExtendNewVariantsThisFrame = 0;
        EdgeExtendThrottledVariantsThisFrame = 0;
        EdgeExtendSuppressedVariantsThisFrame = 0;
        EdgeExtendSecondaryRestoreHitThisFrame = 0;
        EdgeExtendSecondaryRestoreMissNoEntryThisFrame = 0;
        EdgeExtendSecondaryRestoreMissMismatchThisFrame = 0;
        EdgeExtendSecondaryRestoreSkippedThisFrame = 0;
        EdgeExtendSecondaryStoreThisFrame = 0;
        EdgeExtendSecondaryEvictionThisFrame = 0;
        FrequentChangeFallbackPromotionsThisFrame = 0;
        FrequentChangeFallbackPromotionTexelsThisFrame = 0;
        TextureFrameTiming = {};
        InFrequentChangeFallbackPromotion = false;
        FrameIndex = 0;
        LastRenderedFrame = 0;
    }

    void GetDebugStats(TextureScalingDebugStats& stats, bool usesComputeBackend, bool readableTextureCache) const
    {
        Debug.GetStats(
            stats,
            usesComputeBackend,
            readableTextureCache,
            TextureScaleFactor > 1,
            FrequentChangePolicyEnabled,
            DeferredScalingEnabled,
            TexLoader.UseLegacyAlphaHandling(),
            TexLoader.UseQualityAlphaHandling(),
            static_cast<int>(TexLoader.AlphaAlgorithm()),
            RendererSettings::GetGLScaleAlgorithmIndex(TexLoader.ScalingAlgorithm()),
            TextureScaleFactor,
            static_cast<u32>(Cache.size()),
            static_cast<u32>(SecondaryCache.size()),
            static_cast<u32>(SecondaryCacheMaxEntries),
            SecondaryCacheTexels,
            SecondaryCacheMaxTexels,
            CountFreeLayers(),
            CountTextureArrays());
        stats.ReconstructionEntries = static_cast<u32>(ReconstructedTextures.size());
        stats.ReconstructionHits = ReconstructionHits;
        stats.ReconstructionBuilds = ReconstructionBuilds;
        stats.ReconstructionBuiltTexels = ReconstructionBuiltTexels;
    }

    void ResetDebugStats()
    {
        Debug.ResetCounters();
        ReconstructionHits = ReconstructionBuilds = 0;
        ReconstructionBuiltTexels = 0;
    }

    void GetDebugLastMiss(TextureScalingDebugLastMiss& miss)
    {
        Debug.GetLastMiss(miss);
    }

    void SetDebugLastMissImageCaptureEnabled(bool enabled)
    {
        Debug.SetLastMissImageCaptureEnabled(enabled);
    }

    void GetDebugFrameTextures(TextureScalingDebugFrameTextures& frame)
    {
        Debug.GetFrameTextures(frame);
    }

    void SetDebugFrameTextureCaptureEnabled(bool enabled)
    {
        Debug.SetFrameTextureCaptureEnabled(enabled);
    }

    void FinishDebugFrameTextureCapture()
    {
        Debug.FinishFrameTextureCapture();
    }

    void FlushPendingMipmaps()
    {
        TexLoader.FlushPendingMipmaps();
    }

    u32 GetEdgeExtendNewVariantsThisFrame() const
    {
        return EdgeExtendNewVariantsThisFrame;
    }

    u32 GetEdgeExtendThrottledVariantsThisFrame() const
    {
        return EdgeExtendThrottledVariantsThisFrame;
    }

    u32 GetEdgeExtendSuppressedVariantsThisFrame() const
    {
        return EdgeExtendSuppressedVariantsThisFrame;
    }

    u32 GetEdgeExtendSecondaryRestoreHitThisFrame() const
    {
        return EdgeExtendSecondaryRestoreHitThisFrame;
    }

    u32 GetEdgeExtendSecondaryRestoreMissNoEntryThisFrame() const
    {
        return EdgeExtendSecondaryRestoreMissNoEntryThisFrame;
    }

    u32 GetEdgeExtendSecondaryRestoreMissMismatchThisFrame() const
    {
        return EdgeExtendSecondaryRestoreMissMismatchThisFrame;
    }

    u32 GetEdgeExtendSecondaryRestoreSkippedThisFrame() const
    {
        return EdgeExtendSecondaryRestoreSkippedThisFrame;
    }

    u32 GetEdgeExtendSecondaryStoreThisFrame() const
    {
        return EdgeExtendSecondaryStoreThisFrame;
    }

    u32 GetEdgeExtendSecondaryEvictionThisFrame() const
    {
        return EdgeExtendSecondaryEvictionThisFrame;
    }

    const TextureCacheFrameTiming& GetTextureCacheFrameTiming() const
    {
        return TextureFrameTiming;
    }

    bool ApplyTextureSettings(u32 renderScaleFactor,
                              const RendererSettings::TextureFilterSettings& filter,
                              const RendererSettings::TextureScalingSettings& scaling)
    {
        const u32 textureScaleFactor = scaling.Enabled ? renderScaleFactor : 1;
        bool changed = false;
        if (ReconstructCompatible3D != scaling.ReconstructCompatible3D)
        {
            ReconstructCompatible3D = scaling.ReconstructCompatible3D;
            changed = true;
        }
        if (ReconstructCompatible3DFractionalAlpha != scaling.ReconstructCompatible3DFractionalAlpha)
        {
            ReconstructCompatible3DFractionalAlpha = scaling.ReconstructCompatible3DFractionalAlpha;
            changed = true;
        }
        if (ReconstructCompatible3DEdgeContext != scaling.ReconstructCompatible3DEdgeContext)
        {
            ReconstructCompatible3DEdgeContext = scaling.ReconstructCompatible3DEdgeContext;
            changed = true;
        }

        changed |= SetScaleFactor(textureScaleFactor);
        changed |= SetScalingAlgorithm(scaling.Algorithm);
        changed |= SetFrequentChangePolicyEnabled(scaling.FrequentChangePolicy);
        changed |= SetDeferredScalingEnabled(scaling.Deferred);
        changed |= SetNativeMipFloor(scaling.NativeMipFloor);
        changed |= SetSourceMipScaling(TextureSourceMipScalingEnabled(
            scaling.SourceMips, filter.Filtered(), textureScaleFactor));
        changed |= SetTextureScalingEdgeExtendUnusedMargins(scaling.EdgeExtendUnusedMargins);
        changed |= SetLegacyAlphaHandling(scaling.LegacyAlphaHandling);
        changed |= SetQualityAlphaHandling(scaling.QualityAlphaHandling);
        changed |= TexLoader.SetAlpha(scaling.Alpha);
        changed |= SetFilterableMipTopologyHandling(filter.TopologyAwareMipHandling);
        changed |= SetFilterableMipSubrectHandling(filter.MipmapSubrectHandling);
        changed |= SetFilterableMipAlphaHandling(filter.MipmapAlphaHandling);
        changed |= SetFilterableMipDepth(filter.MipDepth);
        changed |= SetFilterableSampling(filter.Filtered());

        if (changed)
            Reset();

        return changed;
    }

    bool SetPreferredOutputFormat(int outputFmt)
    {
        return TexLoader.SetPreferredOutputFormat(outputFmt);
    }
    bool SetFilterableSampling(bool enabled)
    {
        return TexLoader.SetFilterableSampling(enabled);
    }
    bool SetFilterableMipAlphaHandling(bool enabled)
    {
        return TexLoader.SetFilterableMipAlphaHandling(enabled);
    }
    bool SetFilterableMipTopologyHandling(bool enabled)
    {
        return TexLoader.SetFilterableMipTopologyHandling(enabled);
    }
    bool SetFilterableMipSubrectHandling(bool enabled)
    {
        return TexLoader.SetFilterableMipSubrectHandling(enabled);
    }
    bool SetFilterableMipDepth(RendererSettings::TextureFilterMipDepth mipDepth)
    {
        return TexLoader.SetFilterableMipDepth(mipDepth);
    }
    bool SetNativeMipFloor(bool enabled)
    {
        return TexLoader.SetNativeMipFloor(enabled);
    }
    bool SetSourceMipScaling(bool enabled)
    {
        return TexLoader.SetSourceMipScaling(enabled);
    }
    bool SetTextureScalingEdgeExtendUnusedMargins(bool enabled)
    {
        if (TextureScalingEdgeExtendUnusedMargins == enabled)
            return false;
        TextureScalingEdgeExtendUnusedMargins = enabled;
        return true;
    }
    bool SetScalingAlgorithm(RendererSettings::GLScaleAlgorithm algorithm)
    {
        return TexLoader.SetScalingAlgorithm(algorithm);
    }
    bool SetFrequentChangePolicyEnabled(bool enabled)
    {
        if (FrequentChangePolicyEnabled == enabled)
            return false;
        FrequentChangePolicyEnabled = enabled;
        return true;
    }
    bool SetDeferredScalingEnabled(bool enabled)
    {
        if (DeferredScalingEnabled == enabled)
            return false;
        DeferredScalingEnabled = enabled;
        return true;
    }
    bool SetQualityAlphaHandling(bool qualityAlphaHandling)
    {
        return TexLoader.SetQualityAlphaHandling(qualityAlphaHandling);
    }

    bool SetLegacyAlphaHandling(bool legacyAlphaHandling)
    {
        return TexLoader.SetLegacyAlphaHandling(legacyAlphaHandling);
    }

    template <typename SharedT>
    void SetSharedScalePrograms(const SharedT& shared)
    {
        TexLoader.SetSharedScalePrograms(shared);
    }

    bool SetScaleFactor(u32 scaleFactor)
    {
        if (TextureScaleFactor == scaleFactor)
            return false;
        TextureScaleFactor = std::max<u32>(1, scaleFactor);
        return true;
    }

    u32 ScaleDimension(u32 dimension) const
    {
        return dimension * TextureScaleFactor;
    }

private:
    static constexpr size_t MaxPaletteVariantsPerBaseKey = 16;
    static constexpr u8 StorageBucketScaled = 0;
    static constexpr u8 StorageBucketNative = 1;
    static constexpr u64 FrequentChangeCooldownFrames = TextureChangeHistory::CooldownFrames;
    static constexpr u32 FrequentChangeFallbackPromotionBudgetPerFrame = TextureChangeHistory::PromotionBudget;
    static constexpr u64 FrequentChangeFallbackPromotionSourceTexelBudget = TextureChangeHistory::PromotionTexels;
    static constexpr size_t SecondaryCacheMaxEntries = 32;
    static constexpr size_t SecondaryCacheMaxEntriesPerBase = 4;
    static constexpr u64 SecondaryCacheMaxTexels = 16 * 1024 * 1024;

    static u64 ElapsedTextureCacheUS(std::chrono::steady_clock::time_point start)
    {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count();
    }

    void AddTextureCacheTiming(TextureCacheTimingPhase& phase, u64 elapsedUS)
    {
        phase.TotalUS += elapsedUS;
        if (elapsedUS > phase.MaxUS)
            phase.MaxUS = elapsedUS;
        phase.Count++;
    }

    struct ScopedTextureCacheTiming
    {
        ScopedTextureCacheTiming(Texcache& owner, TextureCacheTimingPhase& phase)
            : Owner(owner), Phase(phase), Start(std::chrono::steady_clock::now())
        {}

        ~ScopedTextureCacheTiming()
        {
            Owner.AddTextureCacheTiming(Phase, Texcache::ElapsedTextureCacheUS(Start));
        }

        Texcache& Owner;
        TextureCacheTimingPhase& Phase;
        std::chrono::steady_clock::time_point Start;
    };

    TextureVRAMView VRAMView() const
    {
        return { GPU.VRAMFlat_Texture, GPU.VRAMFlat_TexPal };
    }

    TextureScalingDebugFrameTexture MakeDebugFrameTextureRecord(u64 key,
                                                                u64 baseKey,
                                                                u32 rawTexParam,
                                                                u32 palBase,
                                                                u32 fmt,
                                                                u32 width,
                                                                u32 height,
                                                                u32 scaledWidth,
                                                                u32 scaledHeight,
                                                                u32 effectiveScaleFactor,
                                                                const TextureSamplingBounds& samplingBounds,
                                                                u32 addr,
                                                                u32 slot1Addr,
                                                                u32 texPalStart,
                                                                bool color0Transparent)
    {
        TextureScalingDebugFrameTexture texture = {};
        texture.Valid = true;
        texture.Key = key;
        texture.BaseKey = baseKey;
        texture.TexParam = rawTexParam;
        texture.PalBase = palBase;
        texture.SourceWidth = width;
        texture.SourceHeight = height;
        texture.ResultWidth = scaledWidth;
        texture.ResultHeight = scaledHeight;
        texture.ScaleFactor = effectiveScaleFactor;
        texture.UsedScaling = effectiveScaleFactor > 1;
        texture.AlgorithmIndex = RendererSettings::GetGLScaleAlgorithmIndex(TexLoader.ScalingAlgorithm());
        texture.Format = fmt;
        texture.RepeatMode = (rawTexParam >> 16) & 0xF;
        texture.ReferenceCount = 1;
        texture.SamplingBoundsValid = samplingBounds.Valid;
        texture.SamplingBoundsEdgeExtendMargins = samplingBounds.Valid && samplingBounds.EdgeExtendMargins;
        if (samplingBounds.Valid)
        {
            texture.SamplingX0 = samplingBounds.X0;
            texture.SamplingY0 = samplingBounds.Y0;
            texture.SamplingX1 = samplingBounds.X1;
            texture.SamplingY1 = samplingBounds.Y1;
        }

        if (!Debug.HasFrameTexture(key) && (!samplingBounds.Valid || samplingBounds.EdgeExtendMargins) &&
            width > 0 && height > 0)
        {
            texture.SourceRGBA.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
            TextureScaleDecodeSourceRGBA8(fmt, width, height, texture.SourceRGBA.data(), addr, slot1Addr,
                                          texPalStart, color0Transparent, VRAMView());
            if (samplingBounds.Valid && samplingBounds.EdgeExtendMargins)
                EdgeExtendTextureMargins(width, height, texture.SourceRGBA.data(), samplingBounds);
            bool hasTransparentAlpha = false;
            texture.SourceBinaryAlpha = TextureHasBinaryAlpha(width, height, texture.SourceRGBA.data(),
                                                              255, &hasTransparentAlpha);
            texture.SourceHasTransparentAlpha = hasTransparentAlpha;
        }

        return texture;
    }

    // Called at the frame boundary only. A single protected layer keeps the
    // entire array, including layers restored from the secondary cache.
    bool TrimColdArrays()
    {
        std::unordered_set<TexHandleT> cold;
        for (auto& widths : TexArrays)
            for (auto& heights : widths)
                for (auto& bucket : heights)
                    for (const auto& array : bucket)
                        cold.insert(array.Handle);
        for (const auto& [key, entry] : Cache)
        {
            if (entry.DeferredScalePending || !TextureIsCold(entry.LastUsedFrame, FrameIndex, LastRenderedFrame))
                cold.erase(entry.Texture.TextureID);
        }
        for (const auto& [key, saved] : SecondaryCache)
            if (!TextureIsCold(saved.LastUsedFrame, FrameIndex, LastRenderedFrame))
                cold.erase(saved.Entry.Texture.TextureID);
        if (cold.empty()) return false;

        for (auto it = Cache.begin(); it != Cache.end();)
        {
            if (!cold.count(it->second.Texture.TextureID)) { ++it; continue; }
            RemoveVariantKey(it->second.BaseKey, it->first);
            it = Cache.erase(it);
        }
        for (auto it = SecondaryCache.begin(); it != SecondaryCache.end();)
        {
            if (!cold.count(it->second.Entry.Texture.TextureID)) { ++it; continue; }
            SecondaryCacheTexels -= it->second.TexelCost;
            it = SecondaryCache.erase(it);
        }
        for (u32 i = 0; i < 8; ++i)
        for (u32 j = 0; j < 8; ++j)
        for (u32 bucket = 0; bucket < 2; ++bucket)
        {
            auto& free = FreeTextures[i][j][bucket];
            free.erase(std::remove_if(free.begin(), free.end(),
                [&](const auto& t) { return cold.count(t.TextureID); }), free.end());
            auto& arrays = TexArrays[i][j][bucket];
            arrays.erase(std::remove_if(arrays.begin(), arrays.end(), [&](const TextureArray& array) {
                if (!cold.count(array.Handle)) return false;
                TexLoader.DeleteTexture(array.Handle);
                ArrayTexels -= array.Texels;
                return true;
            }), arrays.end());
        }
        return true;
    }

    void ReleaseStoragePlace(const TexCacheEntry& entry)
    {
        if (entry.Texture.Dedicated)
            TexLoader.DeleteTexture(entry.Texture.TextureID);
        else
            FreeTextures[entry.WidthLog2][entry.HeightLog2][entry.StorageBucket].push_back(entry.Texture);
    }

    static bool NormalizeSamplingBounds(u32 width, u32 height, const TextureSamplingBounds* src, TextureSamplingBounds& dst)
    {
        return NormalizeTextureSamplingBounds(width,height,src,dst);
    }

    static void CropTexture(u32 width, u32 height, const u32* src, const TextureSamplingBounds& bounds, std::vector<u32>& dst)
    {
        CropTextureToBounds(width,src,bounds,dst);
    }

    static void EdgeExtendTextureMargins(u32 width, u32 height, u32* data, const TextureSamplingBounds& bounds)
    {
        melonDS::EdgeExtendTextureMargins(width,height,data,bounds);
    }

    static u64 MakeSubrectKey(const TextureSamplingBounds& bounds)
    {
        return TextureSamplingBoundsIdentity(bounds);
    }

    bool IsDeferredScaleReady(const TexCacheEntry& entry) const
    {
        if (!DeferredScalingEnabled || TextureScaleFactor <= 1 || !entry.DeferredScalePending)
            return false;
        if (!TexturePromotion::Ready(entry.DeferredUseCount, entry.DeferredFirstSeenFrame, FrameIndex))
            return false;
        if (FrequentChangePolicyEnabled && IsFrequentChangeHot(entry.BaseKey))
            return false;
        return true;
    }

    void QueueDeferredScale(u64 key, TexCacheEntry& entry)
    {
        if (entry.DeferredScaleQueued)
            return;
        entry.DeferredScaleQueued = true;
        DeferredScaleQueue.push_back(key);
    }

    bool ShouldPromoteFrequentChangeFallbackEntry(const TexCacheEntry& entry) const
    {
        if (!entry.UsedFrequentChangeFallback || InFrequentChangeFallbackPromotion)
            return false;
        if (entry.DeferredScalePending || TextureScaleFactor <= 1)
            return false;
        if (entry.CreatedFrame >= FrameIndex)
            return false;
        // A later lookup in the same draw list must not replace a fallback
        // texture that earlier polygons already reference.
        if (entry.LastUsedFrame == FrameIndex)
            return false;
        if (FrequentChangeFallbackPromotionsThisFrame >= FrequentChangeFallbackPromotionBudgetPerFrame)
            return false;

        const u64 sourceTexels = static_cast<u64>(entry.SourceWidth) * static_cast<u64>(entry.SourceHeight);
        if (FrequentChangeFallbackPromotionsThisFrame > 0 &&
            FrequentChangeFallbackPromotionTexelsThisFrame + sourceTexels >
                FrequentChangeFallbackPromotionSourceTexelBudget)
            return false;

        return true;
    }

    void TrackFrequentChangeInvalidation(u64 baseKey)
    {
        if (!FrequentChangePolicyEnabled)
            return;

        FrequentChangeByBase[baseKey].RecordInvalidation(FrameIndex);
    }

    bool ProcessDeferredScaleQueue()
    {
        if (!DeferredScalingEnabled || DeferredScaleQueue.empty() || TextureScaleFactor <= 1)
            return false;

        bool changed = false;
        u32 promotions = 0;
        std::vector<u64> remaining;
        remaining.reserve(DeferredScaleQueue.size());

        for (u64 key : DeferredScaleQueue)
        {
            auto it = Cache.find(key);
            if (it == Cache.end())
                continue;

            TexCacheEntry& entry = it->second;
            if (!entry.DeferredScalePending)
                continue;

            if (promotions >= TexturePromotion::Budget || !IsDeferredScaleReady(entry))
            {
                entry.DeferredScaleQueued = true;
                remaining.push_back(key);
                continue;
            }

            const TexCacheEntry oldEntry = entry;
            ReleaseStoragePlace(oldEntry);
            RemoveVariantKey(oldEntry.BaseKey, key);
            Cache.erase(it);
            FrequentChangeByBase.erase(oldEntry.BaseKey);

            TexHandleT textureHandle = {};
            u32 layer = 0;
            u32* helper = nullptr;
            InDeferredPromotion = true;
            GetTexture(oldEntry.RawTexParam, oldEntry.PalBase, textureHandle, layer, helper);
            InDeferredPromotion = false;

            Debug.CountEvent(&TextureScalingDebugFrameStats::DeferredPromotionUploads);
            promotions++;
            changed = true;
        }

        DeferredScaleQueue.swap(remaining);
        return changed;
    }

    bool PromoteStableFrequentChangeEntries()
    {
        if (!FrequentChangePolicyEnabled)
            return false;

        bool changed = false;
        for (auto it = FrequentChangeByBase.begin(); it != FrequentChangeByBase.end();)
        {
            if (!it->second.Hot || it->second.LastInvalidationFrame == 0 ||
                FrameIndex - it->second.LastInvalidationFrame <= FrequentChangeCooldownFrames)
            {
                ++it;
                continue;
            }

            auto variantsIt = VariantKeysByBase.find(it->first);
            if (variantsIt != VariantKeysByBase.end())
            {
                for (u64 key : variantsIt->second)
                {
                    auto cacheIt = Cache.find(key);
                    if (cacheIt == Cache.end())
                        continue;

                    const TexCacheEntry& entry = cacheIt->second;
                    ReleaseStoragePlace(entry);
                    Cache.erase(cacheIt);
                    changed = true;
                }
                VariantKeysByBase.erase(variantsIt);
            }

            it = FrequentChangeByBase.erase(it);
        }

        return changed;
    }

    bool ShouldUseFrequentChangeFallback(u64 baseKey)
    {
        if (!FrequentChangePolicyEnabled || TextureScaleFactor <= 1)
            return false;

        auto it = FrequentChangeByBase.find(baseKey);
        if (it == FrequentChangeByBase.end())
            return false;

        if (it->second.LastInvalidationFrame != 0 &&
            FrameIndex - it->second.LastInvalidationFrame > FrequentChangeCooldownFrames)
        {
            FrequentChangeByBase.erase(it);
            return false;
        }

        return it->second.Hot && !it->second.SecondaryCacheReuseSeen;
    }

    bool ShouldSuppressEdgeExtendVariant(u64 baseKey)
    {
        auto it=EdgeExtendChurnByBase.find(baseKey);
        return it!=EdgeExtendChurnByBase.end() && it->second.ShouldSuppress(FrameIndex,EdgeExtendChurnLimit());
    }

    void RecordEdgeExtendVariantMiss(u64 baseKey)
    {
        EdgeExtendChurnByBase[baseKey].RecordMiss(FrameIndex,EdgeExtendChurnLimit());
    }

    u32 EdgeExtendChurnLimit() const
    {
        return TexLoader.FilterableSamplingEnabled() ?
            EdgeExtendFilterableChurnVariantLimit : EdgeExtendChurnVariantLimit;
    }

    void PruneEdgeExtendChurnState()
    {
        for(auto it=EdgeExtendChurnByBase.begin();it!=EdgeExtendChurnByBase.end();)
        {
            if(it->second.Expired(FrameIndex))it=EdgeExtendChurnByBase.erase(it);
            else ++it;
        }
    }

    bool IsFrequentChangeHot(u64 baseKey) const
    {
        if (!FrequentChangePolicyEnabled || TextureScaleFactor <= 1)
            return false;

        auto it = FrequentChangeByBase.find(baseKey);
        if (it == FrequentChangeByBase.end())
            return false;

        if (it->second.LastInvalidationFrame != 0 &&
            FrameIndex - it->second.LastInvalidationFrame > FrequentChangeCooldownFrames)
            return false;

        return it->second.Hot;
    }

    u64 MakeBaseKey(u32 texParam, u32 fmt) const
    {
        u64 key = texParam;
        if (fmt == 5)
            key &= ~((u64)1 << 29);
        return key;
    }

    u64 MakeVariantKey(u64 baseKey, u64 texPalHash, bool hasPalette, u64 subrectKey) const
    {
        if (!hasPalette && subrectKey == 0)
            return baseKey;

        const u64 payload[3] = {baseKey, hasPalette ? texPalHash : 0, subrectKey};
        return XXH64(payload, sizeof(payload), 0);
    }

    void RemoveVariantKey(u64 baseKey, u64 key)
    {
        auto variantsIt = VariantKeysByBase.find(baseKey);
        if (variantsIt == VariantKeysByBase.end())
            return;

        auto& variants = variantsIt->second;
        variants.erase(std::remove(variants.begin(), variants.end(), key), variants.end());
        if (variants.empty())
            VariantKeysByBase.erase(variantsIt);
    }

    void TouchVariantKey(u64 key, TexCacheEntry& entry)
    {
        entry.LastUsedFrame = FrameIndex;
        auto& variants = VariantKeysByBase[entry.BaseKey];
        variants.erase(std::remove(variants.begin(), variants.end(), key), variants.end());
        variants.push_back(key);
    }

    bool EdgeExtendVariantAtCapacity(u64 baseKey) const
    {
        auto variantsIt = VariantKeysByBase.find(baseKey);
        return variantsIt != VariantKeysByBase.end() &&
            variantsIt->second.size() >= MaxPaletteVariantsPerBaseKey;
    }

    void TrimPaletteVariantsAfterInsert(u64 baseKey)
    {
        auto variantsIt = VariantKeysByBase.find(baseKey);
        if (variantsIt == VariantKeysByBase.end())
            return;

        auto& variants = variantsIt->second;
        TrimTexturePaletteVariants(variants, Cache, MaxPaletteVariantsPerBaseKey, FrameIndex,
            [this](const TexCacheEntry& entry) { ReleaseStoragePlace(entry); });
        if (variants.size() > MaxPaletteVariantsPerBaseKey)
            OverBudgetPaletteBases.insert(baseKey);
        else
            OverBudgetPaletteBases.erase(baseKey);
    }

    bool TrimInactivePaletteVariants()
    {
        bool changed = false;
        for (auto it = OverBudgetPaletteBases.begin(); it != OverBudgetPaletteBases.end();)
        {
            auto variantsIt = VariantKeysByBase.find(*it);
            if (variantsIt == VariantKeysByBase.end())
            {
                it = OverBudgetPaletteBases.erase(it);
                continue;
            }

            auto& variants = variantsIt->second;
            // Update starts a new frame. Preserve the previous frame's working
            // set here: it may be reused without any texture misses. Only trim
            // excess variants after a frame has actually stopped using them.
            changed |= TrimTexturePaletteVariants(variants, Cache,
                MaxPaletteVariantsPerBaseKey, LastRenderedFrame,
                [this](const TexCacheEntry& entry) { ReleaseStoragePlace(entry); });
            if (variants.size() <= MaxPaletteVariantsPerBaseKey)
                it = OverBudgetPaletteBases.erase(it);
            else
                ++it;
        }
        return changed;
    }

    u64 MakeSecondaryCacheKey(u64 key, const TexCacheEntry& entry) const
    {
        const u64 dimensions =
            (static_cast<u64>(entry.SourceWidth) << 48) |
            (static_cast<u64>(entry.SourceHeight) << 32) |
            (static_cast<u64>(entry.ResultWidth) << 16) |
            static_cast<u64>(entry.ResultHeight);
        const u64 settings =
            (static_cast<u64>(entry.ScaleFactor) << 32) |
            static_cast<u32>(entry.OutputFormat);
        const u64 payload[6] =
        {
            key,
            entry.TextureHash[0],
            entry.TextureHash[1],
            entry.TexPalHash,
            dimensions,
            settings
        };
        return XXH64(payload, sizeof(payload), 0);
    }

    u64 EstimateSecondaryCacheTexels(const TexCacheEntry& entry) const
    {
        return static_cast<u64>(entry.ResultWidth) * static_cast<u64>(entry.ResultHeight);
    }

    bool CanUseSecondaryCache(const TexCacheEntry& entry) const
    {
        return FrequentChangePolicyEnabled &&
            TextureScaleFactor > 1 &&
            entry.ScaleFactor > 1 &&
            entry.StorageBucket == StorageBucketScaled &&
            !entry.DeferredScalePending &&
            !entry.Texture.Dedicated &&
            entry.ResultWidth > 0 &&
            entry.ResultHeight > 0;
    }

    size_t CountSecondaryCacheEntriesForBase(u64 baseKey) const
    {
        size_t count = 0;
        for (const auto& cacheEntry : SecondaryCache)
        {
            if (cacheEntry.second.Entry.BaseKey == baseKey)
                count++;
        }
        return count;
    }

    bool EvictOldestSecondaryCacheEntry(u64 baseKey, bool filterBase)
    {
        auto victim = SecondaryCache.end();
        for (auto it = SecondaryCache.begin(); it != SecondaryCache.end(); ++it)
        {
            if (filterBase && it->second.Entry.BaseKey != baseKey)
                continue;
            if (victim == SecondaryCache.end() || it->second.LastUsedFrame < victim->second.LastUsedFrame)
                victim = it;
        }

        if (victim == SecondaryCache.end())
            return false;

        if (victim->second.Entry.SamplingBoundsEdgeExtendMargins)
            EdgeExtendSecondaryEvictionThisFrame++;

        SecondaryCacheTexels -= std::min(SecondaryCacheTexels, victim->second.TexelCost);
        ReleaseStoragePlace(victim->second.Entry);
        SecondaryCache.erase(victim);
        Debug.CountEvent(&TextureScalingDebugFrameStats::SecondaryCacheEvictions);
        return true;
    }

    void TrimSecondaryCache(u64 baseKey)
    {
        while (CountSecondaryCacheEntriesForBase(baseKey) > SecondaryCacheMaxEntriesPerBase)
        {
            if (!EvictOldestSecondaryCacheEntry(baseKey, true))
                break;
        }

        while (SecondaryCache.size() > SecondaryCacheMaxEntries ||
               SecondaryCacheTexels > SecondaryCacheMaxTexels)
        {
            if (!EvictOldestSecondaryCacheEntry(0, false))
                break;
        }
    }

    bool ArchiveSecondaryCacheEntry(u64 key, const TexCacheEntry& entry)
    {
        if (!CanUseSecondaryCache(entry) ||
            entry.UsedFrequentChangeFallback ||
            !IsFrequentChangeHot(entry.BaseKey))
            return false;

        const u64 secondaryKey = MakeSecondaryCacheKey(key, entry);
        auto existing = SecondaryCache.find(secondaryKey);
        if (existing != SecondaryCache.end())
        {
            if (existing->second.Entry.SamplingBoundsEdgeExtendMargins)
                EdgeExtendSecondaryEvictionThisFrame++;

            SecondaryCacheTexels -= std::min(SecondaryCacheTexels, existing->second.TexelCost);
            ReleaseStoragePlace(existing->second.Entry);
            SecondaryCache.erase(existing);
            Debug.CountEvent(&TextureScalingDebugFrameStats::SecondaryCacheEvictions);
        }

        SecondaryCacheEntry secondaryEntry = {};
        secondaryEntry.Entry = entry;
        secondaryEntry.LastUsedFrame = FrameIndex;
        secondaryEntry.TexelCost = EstimateSecondaryCacheTexels(entry);
        SecondaryCacheTexels += secondaryEntry.TexelCost;
        SecondaryCache.emplace(secondaryKey, secondaryEntry);
        Debug.CountEvent(&TextureScalingDebugFrameStats::SecondaryCacheStores);
        if (entry.SamplingBoundsEdgeExtendMargins)
            EdgeExtendSecondaryStoreThisFrame++;
        TrimSecondaryCache(entry.BaseKey);
        return true;
    }

    bool SecondaryCacheEntryMatches(const TexCacheEntry& cached, const TexCacheEntry& probe) const
    {
        return cached.BaseKey == probe.BaseKey &&
            cached.SourceWidth == probe.SourceWidth &&
            cached.SourceHeight == probe.SourceHeight &&
            cached.ResultWidth == probe.ResultWidth &&
            cached.ResultHeight == probe.ResultHeight &&
            cached.ScaleFactor == probe.ScaleFactor &&
            cached.OutputFormat == probe.OutputFormat &&
            cached.WidthLog2 == probe.WidthLog2 &&
            cached.HeightLog2 == probe.HeightLog2 &&
            cached.StorageBucket == probe.StorageBucket;
    }

    bool TryRestoreSecondaryCacheEntry(u64 key,
                                       const TexCacheEntry& probe,
                                       TexHandleT& textureHandle,
                                       u32& layer,
                                       u32*& helper,
                                       bool* binaryAlphaTexture,
                                       const TextureSamplingBounds& activeSamplingBounds,
                                       u32 addr,
                                       u32 fmt,
                                       bool color0Transparent)
    {
        const bool edgeExtendRestore =
            activeSamplingBounds.Valid && activeSamplingBounds.EdgeExtendMargins;

        if (!CanUseSecondaryCache(probe))
        {
            if (edgeExtendRestore)
                EdgeExtendSecondaryRestoreSkippedThisFrame++;
            return false;
        }

        const u64 secondaryKey = MakeSecondaryCacheKey(key, probe);
        auto secondaryIt = SecondaryCache.find(secondaryKey);
        if (secondaryIt != SecondaryCache.end() && secondaryIt->second.Entry.RestrictedScale &&
            !InDeferredPromotion && Debug.IsFrameTextureCaptureActive())
        {
            if (edgeExtendRestore)
                EdgeExtendSecondaryRestoreSkippedThisFrame++;
            return false;
        }
        if (secondaryIt == SecondaryCache.end())
        {
            if (edgeExtendRestore)
                EdgeExtendSecondaryRestoreMissNoEntryThisFrame++;
            return false;
        }

        if (!SecondaryCacheEntryMatches(secondaryIt->second.Entry, probe))
        {
            if (edgeExtendRestore)
                EdgeExtendSecondaryRestoreMissMismatchThisFrame++;
            return false;
        }

        TexCacheEntry restored = secondaryIt->second.Entry;
        if (edgeExtendRestore)
            EdgeExtendSecondaryRestoreHitThisFrame++;
        SecondaryCacheTexels -= std::min(SecondaryCacheTexels, secondaryIt->second.TexelCost);
        SecondaryCache.erase(secondaryIt);

        const TexArrayEntry restoredTexture = restored.Texture;
        const bool restoredBinaryAlphaTexture = restored.BinaryAlphaTexture;
        const bool restoredRestrictedScale = restored.RestrictedScale;
        const u32 restoredLastVariant = restored.LastVariant;
        restored = probe;
        restored.Texture = restoredTexture;
        restored.BinaryAlphaTexture = restoredBinaryAlphaTexture;
        restored.RestrictedScale = restoredRestrictedScale;
        restored.LastVariant = restoredLastVariant;
        restored.UsedFrequentChangeFallback = false;
        restored.DeferredScalePending = false;
        restored.DeferredScaleQueued = false;

        auto inserted = Cache.emplace(std::make_pair(key, restored));
        TexCacheEntry& entry = inserted.first->second;
        TouchVariantKey(key, entry);
        TrimPaletteVariantsAfterInsert(entry.BaseKey);

        textureHandle = entry.Texture.TextureID;
        layer = entry.Texture.Layer;
        helper = &entry.LastVariant;
        if (binaryAlphaTexture)
            *binaryAlphaTexture = entry.BinaryAlphaTexture;

        Debug.CountEvent(&TextureScalingDebugFrameStats::SecondaryCacheHits);
        FrequentChangeByBase[entry.BaseKey].SecondaryCacheReuseSeen = true;

        if (!InDeferredPromotion && Debug.IsFrameTextureCaptureActive())
        {
            TextureScalingDebugFrameTexture frameTexture = MakeDebugFrameTextureRecord(
                key, entry.BaseKey, entry.RawTexParam, entry.PalBase, fmt, entry.SourceWidth, entry.SourceHeight,
                entry.ResultWidth, entry.ResultHeight, entry.ScaleFactor, activeSamplingBounds, addr,
                entry.TextureRAMStart[1], entry.TexPalStart, color0Transparent);
            frameTexture.CacheHit = true;
            frameTexture.SecondaryCacheHit = true;
            frameTexture.BinaryAlphaTexture = entry.BinaryAlphaTexture;
            frameTexture.FrequentChangeHot = IsFrequentChangeHot(entry.BaseKey);
            TexLoader.ReadTextureLayerPreviewRGBA8(entry.Texture.TextureID,
                                                   entry.Texture.Layer,
                                                   entry.ResultWidth,
                                                   entry.ResultHeight,
                                                   entry.OutputFormat,
                                                   frameTexture.ResultRGBA);
            Debug.RecordFrameTexture(std::move(frameTexture));
        }

        return true;
    }

    u32 CountFreeLayers() const
    {
        u32 count = 0;
        for (u32 i = 0; i < 8; i++)
        {
            for (u32 j = 0; j < 8; j++)
            {
                count += static_cast<u32>(FreeTextures[i][j][StorageBucketScaled].size());
                count += static_cast<u32>(FreeTextures[i][j][StorageBucketNative].size());
            }
        }
        return count;
    }

    u32 CountTextureArrays() const
    {
        u32 count = 0;
        for (u32 i = 0; i < 8; i++)
        {
            for (u32 j = 0; j < 8; j++)
            {
                count += static_cast<u32>(TexArrays[i][j][StorageBucketScaled].size());
                count += static_cast<u32>(TexArrays[i][j][StorageBucketNative].size());
            }
        }
        return count;
    }

    u32* DecodeBuffer(size_t pixels)
    {
        DecodeBufferStorage.resize(pixels);
        return DecodeBufferStorage.data();
    }

    u32* DecodeRGBA8Buffer(size_t pixels)
    {
        DecodeRGBA8Storage.resize(pixels);
        return DecodeRGBA8Storage.data();
    }

    u32* ScaledBuffer(size_t pixels)
    {
        ScaledBufferStorage.resize(pixels);
        return ScaledBufferStorage.data();
    }

    u32* PreviewBuffer(size_t pixels)
    {
        PreviewRGBA8Storage.resize(pixels);
        return PreviewRGBA8Storage.data();
    }

    melonDS::GPU& GPU;

    std::unordered_map<u64, TexCacheEntry> Cache;
    std::unordered_map<u64, SecondaryCacheEntry> SecondaryCache;
    std::unordered_map<u64, FrequentChangeEntry> FrequentChangeByBase;
    std::unordered_map<u64, EdgeExtendChurnEntry> EdgeExtendChurnByBase;
    std::unordered_map<u64, std::vector<u64>> VariantKeysByBase;
    std::unordered_set<u64> OverBudgetPaletteBases;

    TexLoaderT TexLoader;
    bool ReconstructCompatible3D = false;
    bool ReconstructCompatible3DFractionalAlpha = false;
    bool ReconstructCompatible3DEdgeContext = false;
    std::vector<ReconstructedTexture> ReconstructedTextures;
    TextureReconstructionSourceWorkspace ReconstructionWorkspace;
    std::vector<u32> ReconstructionSource;
    TextureReconstructionPlanCache ReconstructionPlan;
    u32 ReconstructionHits = 0, ReconstructionBuilds = 0;
    u64 ReconstructionBuiltTexels = 0;

    std::vector<TexArrayEntry> FreeTextures[8][8][2];
    struct TextureArray { TexHandleT Handle; u64 Texels; };
    std::vector<TextureArray> TexArrays[8][8][2];
    u64 ArrayTexels = 0;
    const u64 ArrayBudget;
    std::vector<u64> DeferredScaleQueue;
    std::vector<u32> DecodeBufferStorage;
    std::vector<u32> DecodeRGBA8Storage;
    std::vector<u32> CroppedBufferStorage;
    std::vector<u32> ScaledBufferStorage;
    std::vector<u32> ScaledRGBA8Storage;
    std::vector<u32> PreviewRGBA8Storage;
    u64 SecondaryCacheTexels = 0;
    u32 TextureScaleFactor = 1;
    bool FrequentChangePolicyEnabled = false;
    bool DeferredScalingEnabled = false;
    bool InDeferredPromotion = false;
    bool InFrequentChangeFallbackPromotion = false;
    u32 FrequentChangeFallbackPromotionsThisFrame = 0;
    u64 FrequentChangeFallbackPromotionTexelsThisFrame = 0;
    bool TextureScalingEdgeExtendUnusedMargins = false;
    static constexpr u32 MaxEdgeExtendNewVariantsPerFrame = TextureMarginChurnEntry::NewVariantsPerFrame;
    static constexpr u32 EdgeExtendChurnWindowFrames = TextureMarginChurnEntry::WindowFrames;
    static constexpr u32 EdgeExtendChurnCooldownFrames = TextureMarginChurnEntry::CooldownFrames;
    static constexpr u32 EdgeExtendChurnVariantLimit = TextureMarginChurnEntry::UnfilteredLimit;
    static constexpr u32 EdgeExtendFilterableChurnVariantLimit = TextureMarginChurnEntry::FilteredLimit;
    u32 EdgeExtendNewVariantsThisFrame = 0;
    u32 EdgeExtendThrottledVariantsThisFrame = 0;
    u32 EdgeExtendSuppressedVariantsThisFrame = 0;
    u32 EdgeExtendSecondaryRestoreHitThisFrame = 0;
    u32 EdgeExtendSecondaryRestoreMissNoEntryThisFrame = 0;
    u32 EdgeExtendSecondaryRestoreMissMismatchThisFrame = 0;
    u32 EdgeExtendSecondaryRestoreSkippedThisFrame = 0;
    u32 EdgeExtendSecondaryStoreThisFrame = 0;
    u32 EdgeExtendSecondaryEvictionThisFrame = 0;
    u64 FrameIndex = 0;
    u64 LastRenderedFrame = 0;
    TextureCacheFrameTiming TextureFrameTiming;
    TextureScalingDebugTracker Debug;
};

}

#endif
