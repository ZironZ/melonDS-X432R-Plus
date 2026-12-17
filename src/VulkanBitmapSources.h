// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <functional>
#include <initializer_list>
#include <variant>
#include "ArtworkSourceRevisionIndex.h"
#include "ArtworkSourcePins.h"
#include "BitmapArtworkSnapshot.h"
#include "TiledBGArtworkSnapshot.h"
#include "VulkanSupport.h"
#include "VulkanBGReconstruction.h"
#include "ArtworkReconstructionPool.h"
#include "ArtworkReconstructionVariants.h"

namespace melonDS
{
// Lazy, bounded native bitmap artwork. Queued LCD/capture scenes pin exact
// revisions; no cache miss may overwrite their source bytes.
class VulkanBitmapSources
{
public:
    static constexpr u32 Capacity = 32, SlotPixels = 512 * 512, NoSource = ~0u;
    using ProductVariants=ArtworkReconstructionVariants<Capacity,64>;
    VulkanBitmapSources(const Vulkan::Context& context, std::function<bool()> beforeWrite,u32 neuralScale=0,bool contour=false,RendererSettings::GLScaleAlgorithm algorithm=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,bool nativeRGB=false,bool premultipliedRGB=false)
        : Context(context), BeforeWrite(std::move(beforeWrite)),NeuralScale(neuralScale),Contour(contour),Algorithm(algorithm),NeuralMask(neuralMask&&contour),MaskAlgorithm(maskAlgorithm),NativeRGB(nativeRGB),PremultipliedRGB(premultipliedRGB),
          Products(neuralScale?VulkanBGReconstruction::BudgetBytes/(128*128*neuralScale*neuralScale*sizeof(u32)):0) {}
    ~VulkanBitmapSources();
    void Reset();
    u64 ContentRevision() const { return ArtworkRevision; }
    void BeginLine(u32 engine) { Pins.BeginBatch(engine);ProductPins.BeginBatch(engine); }
    bool HasMemory(u32 engine) const { return !Memories[engine].Bytes.UploadedBytes().empty(); }
    void ObserveMemory(u32 engine, const u8* bytes, u32 byteSize, NonStupidBitField<1024> dirty)
    { Memories[engine].Bytes.Observe(bytes, byteSize, dirty); }
    void ObservePalette(u32 engine, const u16* palette);
    void ObserveExtendedPalette(u32 engine, u32 slot, const u16* palette);
    bool HasExtendedPalette(u32 engine, u32 slot) const { return Memories[engine].ExtendedPalettes[slot]; }
    bool HasExtendedPalettes(u32 engine) const { return Memories[engine].ExtendedPalettes.any(); }
    u32 Find(u32 engine, const ExtendedBitmapLayout& layout, bool direct = true);
    u32 FindTiled(u32 engine, const TiledBGSourceLayout& layout);
    const AffineTileBounds* SparseAffineBounds(u32 source) const
    {
        if (source == NoSource) return nullptr;
        const auto* tiled = std::get_if<TiledBGArtworkSnapshot>(&Entries[source / SlotPixels].Artwork);
        return tiled ? tiled->SparseAffineBounds() : nullptr;
    }
    const AffineTileBounds* OccupiedTiledBounds(u32 source) const
    {
        if (source == NoSource) return nullptr;
        const auto* tiled = std::get_if<TiledBGArtworkSnapshot>(&Entries[source / SlotPixels].Artwork);
        return tiled ? &tiled->OccupiedBounds() : nullptr;
    }
    void RecordRow(u32 row, std::initializer_list<u32> sources);
    void ClearRows(u32 first, u32 count) { Pins.ClearRows(first, count);ProductPins.ClearRows(first,count);CapacityReported = NeuralCapacityReported = false; }
    // Offsets are in pixels. Only the staged LCD rows may refer to this
    // transient reconstruction, never the persistent artwork cache.
    struct TextRow { u32* Offset; u32 Y; };
    struct TextBatch { u32 Source = NoSource, Output = NoSource; };
    TextBatch PackTextRows(const TextRow* rows, u32 count);
    void RecordUploads(VkCommandBuffer command, const TextBatch* batch = nullptr);
    VkDescriptorBufferInfo GetInfo() const { return {Device.Handle, 0, Device.Size}; }
    u32 RequestReconstruction(u32 source,bool clamp,u32 backdrop=NoSource,bool modelRGB=false);
    void RetainReconstruction(u32 row,u32 source,bool clamp,u32 backdrop=NoSource,bool modelRGB=false)
    {
        const auto id=Variants.Find(source/SlotPixels,clamp,ReconstructionPolicy(backdrop,modelRGB));
        if(id!=ProductVariants::NoProduct)ProductPins.PinRow(row,id);
    }
    VkDescriptorBufferInfo GetReconstructedInfo()const{return Neural?Neural->GetInfo():GetInfo();}
    u64 GetReconstructionCount()const{return ReconstructionCount;}
    u64 GetPatchCount()const{return Neural?Neural->GetPatchCount():0;}
private:
    // RGB role shares the existing revision/product budget and pinning. Keep
    // the complete backdrop policy in the low word, including its sentinel.
    static constexpr u64 ModelRGBPolicy=1ull<<32;
    u64 ReconstructionPolicy(u32 backdrop,bool modelRGB)const
    {return u64(backdrop)|((NativeRGB&&modelRGB)?ModelRGBPolicy:0ull);}
    using SourceKey = std::array<u32,8>;
    struct SourceKeyHash
    {
        size_t operator()(const SourceKey& key) const
        {
            size_t hash=2166136261u;
            for (u32 value : key) hash=(hash^value)*16777619u;
            return hash;
        }
    };
    struct Entry { std::variant<BitmapArtworkSnapshot,TiledBGArtworkSnapshot> Artwork; SourceKey Key {}; u64 Used = 0; u32 Engine = 0, Blocks = 0, Width = 0,Height = 0; bool Valid = false; };
    struct Memory { VRAMUploadSnapshot Bytes; std::array<u16, 65*256> Palette {}; u64 PaletteEpoch = 1; std::bitset<4> ExtendedPalettes; };
    template<typename Layout> u32 FindArtwork(u32 engine, const Layout& layout, bool direct);
    bool Init();
    const Vulkan::Context& Context;
    u64 ArtworkRevision = 0;
    std::function<bool()> BeforeWrite;
    const u32 NeuralScale;
    const bool Contour;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    const bool NeuralMask;
    const RendererSettings::AffineAlphaReconstruction MaskAlgorithm;
    const bool NativeRGB,PremultipliedRGB;
    std::unique_ptr<VulkanBGReconstruction> Neural;
    ArtworkReconstructionPool<ProductVariants::Capacity,256> Products;
    ArtworkSourcePins<ProductVariants::Capacity,576> ProductPins;
    ProductVariants Variants;
    std::bitset<ProductVariants::Capacity> PendingProducts,ReadyProducts;
    bool NeuralAttempted=false,NeuralCapacityReported=false;
    u64 ReconstructionCount=0;
    std::array<Memory, 2> Memories;
    std::array<Entry, Capacity> Entries;
    ArtworkSourceRevisionIndex<SourceKey,SourceKeyHash> Current;
    ArtworkSourcePins<Capacity, 576> Pins;
    std::array<u32, Capacity> DirtyBytes {};
    std::bitset<Capacity> Dirty;
    u64 Sequence = 0;
    bool CapacityReported = false;
    Vulkan::Buffer Staging, Device;
};
}
