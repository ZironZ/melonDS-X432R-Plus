// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanBitmapSources.h"
#include "VulkanArtworkUploads.h"
#include "ArtworkSourceRange.h"
#include "Platform.h"
#include "NativeArtworkColor.h"
#include "TextBGScanline.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <type_traits>

namespace melonDS
{
VulkanBitmapSources::~VulkanBitmapSources()
{
    Neural.reset();
    Vulkan::DestroyBuffer(Context.GetDevice(), Staging);
    Vulkan::DestroyBuffer(Context.GetDevice(), Device);
}

bool VulkanBitmapSources::Init()
{
    if (Device.Handle) return true;
    const VkDeviceSize size = VkDeviceSize(Capacity) * SlotPixels * sizeof(u32);
    if (!Vulkan::CreateHostBuffer(Context, Staging, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ||
        !Vulkan::CreateDeviceBuffer(Context, Device, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
    {
        Vulkan::DestroyBuffer(Context.GetDevice(), Staging);
        Vulkan::DestroyBuffer(Context.GetDevice(), Device);
        return false;
    }
    return true;
}

void VulkanBitmapSources::Reset()
{
    for (auto& memory : Memories) { memory.Bytes.Reset(); memory.ExtendedPalettes.reset(); ++memory.PaletteEpoch; }
    for (auto& entry : Entries) entry = {};
    Current.Reset();
    Pins.Reset();
    Dirty.reset();
    Products.Reset();ProductPins.Reset();Variants.Reset();PendingProducts.reset();ReadyProducts.reset();ReconstructionCount=0;NeuralCapacityReported=false;
    CapacityReported = false;
}

void VulkanBitmapSources::ObservePalette(u32 engine, const u16* palette)
{
    auto& memory = Memories[engine];
    constexpr u32 bytes = 256*sizeof(u16);
    if (std::memcmp(memory.Palette.data(), palette, bytes))
    {
        std::memcpy(memory.Palette.data(), palette, bytes);
        ++memory.PaletteEpoch;
    }
}

void VulkanBitmapSources::ObserveExtendedPalette(u32 engine, u32 slot, const u16* palette)
{
    auto& memory = Memories[engine];
    auto* target = memory.Palette.data() + (1+16*slot)*256;
    constexpr u32 bytes = 4096*sizeof(u16);
    if (!memory.ExtendedPalettes[slot] || std::memcmp(target,palette,bytes))
    {
        std::memcpy(target,palette,bytes); ++memory.PaletteEpoch;
    }
    memory.ExtendedPalettes.set(slot);
}

u32 VulkanBitmapSources::Find(u32 engine, const ExtendedBitmapLayout& layout, bool direct)
{
    if (!BitmapArtworkSnapshot::Supports(layout, direct)) return NoSource;
    return FindArtwork(engine,layout,direct);
}

u32 VulkanBitmapSources::FindTiled(u32 engine, const TiledBGSourceLayout& layout)
{
    if (!layout.Supported()) return NoSource;
    return FindArtwork(engine,layout,false);
}

template<typename Layout>
u32 VulkanBitmapSources::FindArtwork(u32 engine, const Layout& layout, bool direct)
{
    constexpr bool tiled = std::is_same_v<Layout,TiledBGSourceLayout>;
    using Artwork = std::conditional_t<tiled,TiledBGArtworkSnapshot,BitmapArtworkSnapshot>;
    const u32 blocks = (layout.Width * layout.Height + SlotPixels - 1) / SlotPixels;
    auto& memory = Memories[engine];
    SourceKey key {engine,direct?0u:1u,layout.Width,layout.Height,layout.MapOffset,0,0,0};
    if constexpr (tiled) { key[1]=2+layout.Type; key[5]=layout.TileOffset; key[6]=layout.PalOffset; key[7]=layout.Clamp; }
    const auto matches = [&](u32 i)
    {
        auto& entry = Entries[i];
        auto* artwork = std::get_if<Artwork>(&entry.Artwork);
        if (!entry.Valid || entry.Key!=key || !artwork) return false;
        if constexpr (tiled) return artwork->Matches(layout,memory.Bytes,memory.Palette.data(),u32(memory.Palette.size()),memory.PaletteEpoch);
        else return artwork->Matches(layout,memory.Bytes,direct,memory.Palette.data(),memory.PaletteEpoch);
    };
    const auto retain = [&](u32 i)
    {
        auto& entry=Entries[i]; entry.Used=++Sequence;
        for (u32 b=0;b<entry.Blocks;++b) Pins.PinPending(engine,i+b);
        return i*SlotPixels;
    };
    // The key only locates a candidate. Exact memory/palette dependencies
    // still authorize reuse, including after returning to an older revision.
    const u32 recent=Current.FindCurrent(key);
    if(recent!=NoSource&&matches(recent))return retain(recent);
    if(const auto* revisions=Current.FindOlder(key))
        for(u32 i:*revisions)if(matches(i)){
            Current.Touch(key,i);
            return retain(i);
        }
    const u32 slot=SelectArtworkSourceRange(Entries,blocks,[&](u32 i){return Pins.IsPinned(i);});
    if (slot == NoSource)
    {
        if (!CapacityReported) Platform::Log(Platform::LogLevel::Warn,
            "Vulkan: BG artwork cache is full; retaining native geometry for additional revisions\n");
        CapacityReported = true;
        return NoSource;
    }
    if (!BeforeWrite() || !Init()) return NoSource;
    // Large bitmap/tiled sources span multiple allocation blocks. Retire entire
    // overlapping revisions; every block of a queued revision is pinned.
    for (u32 i = 0; i < Capacity; ++i)
        if (Entries[i].Valid && i < slot + blocks && slot < i + Entries[i].Blocks)
        {
            Variants.InvalidateSource(i,[&](u32 id){Products.Invalidate(id);PendingProducts.reset(id);ReadyProducts.reset(id);});
            for (u32 b = 0; b < Entries[i].Blocks; ++b) Dirty.reset(i + b);
            Current.Remove(Entries[i].Key,i);
            // Reuse decoded/dependency storage when it fits the new block
            // budget. Shrinking a large allocation releases its extra memory.
            if (i == slot && Entries[i].Blocks <= blocks) Entries[i].Valid = false;
            else Entries[i] = {};
        }
    auto& entry = Entries[slot];
    entry.Valid = false;
    if (!std::holds_alternative<Artwork>(entry.Artwork)) entry.Artwork.template emplace<Artwork>();
    auto& artwork = std::get<Artwork>(entry.Artwork);
    auto* output = static_cast<u32*>(Staging.Mapped) + slot*SlotPixels;
    bool decoded;
    if constexpr (tiled) decoded = artwork.Decode(layout,memory.Bytes,memory.Palette.data(),u32(memory.Palette.size()),memory.PaletteEpoch,output);
    else decoded = artwork.Decode(layout,memory.Bytes,direct,memory.Palette.data(),memory.PaletteEpoch);
    if (!decoded)
    { entry = {}; return NoSource; }
    if constexpr (!tiled)
    {
        const auto& pixels = artwork.GetPixels();
        std::transform(pixels.begin(),pixels.end(),output,EncodeNativeArtworkColor);
    }
    for (u32 b = 0; b < blocks; ++b)
    {
        DirtyBytes[slot + b] = std::min(SlotPixels, layout.Width * layout.Height - b * SlotPixels) * sizeof(u32);
        Dirty.set(slot + b);
        Pins.PinPending(engine, slot + b);
    }
    entry.Engine = engine;
    entry.Key = key;
    entry.Blocks = blocks;
    entry.Width=layout.Width;entry.Height=layout.Height;
    entry.Used = ++Sequence;
    entry.Valid = true;
    Current.Touch(key,slot);
    return slot * SlotPixels;
}

void VulkanBitmapSources::RecordRow(u32 row, std::initializer_list<u32> sources)
{
    Pins.ClearRows(row, 1);
    ProductPins.ClearRows(row,1);
    for (u32 source : sources) if (source != NoSource)
    {
        const u32 slot = source / SlotPixels;
        for (u32 b = 0; b < Entries[slot].Blocks; ++b) Pins.PinRow(row, slot + b);
    }
}

VulkanBitmapSources::TextBatch VulkanBitmapSources::PackTextRows(const TextRow* rows, u32 count)
{
    constexpr u32 size = TextBGHistory::Size, strip = TextBGHistory::Strip;
    static_assert(size * size * 2 <= SlotPixels);
    const int margin = TextBGFilterMargin(Algorithm, MaskAlgorithm, NeuralScale);
    if (!Neural || NativeRGB || !TextBGHistory::Fits(margin) ||
        count < 2 || count > TextBGHistory::Capacity)
        return {};

    // Only freshly decoded raw products used by one display line qualify.
    // Pinning already guarantees that each slot survives this submission.
    const u32 rowPixels = size * NeuralScale * NeuralScale;
    u32 slots[TextBGHistory::Capacity] {};
    u32 output = 0;
    for (u32 i = 0; i < count; ++i)
    {
        if (!TextBGHistory::Contains(rows[i].Y)) return {};
        const u32 base = *rows[i].Offset;
        u32 slot = 0;
        for (; slot < Capacity; ++slot)
        {
            const u32 id = Variants.Find(slot, false, NoSource);
            const auto& product = Products.Get(id);
            if (PendingProducts[id] && product.Count &&
                product.First * 128 * 128 * NeuralScale * NeuralScale == base)
                break;
        }
        if (slot == Capacity || !Dirty[slot] || Entries[slot].Width != size ||
            Entries[slot].Height != size || !Entries[slot].Valid) return {};
        slots[i] = slot;
        output = std::max(output, base);
    }

    // Use spare space after the first 256x256 native map in its 512x512
    // staging slot. No cache entry's native texels are ever overwritten.
    // The highest of the reserved output offsets leaves room for negative
    // relative row shifts without crossing the high-bit artwork flags.
    if (output < size * rowPixels) return {};
    const u32 input = slots[0] * SlotPixels + size * size;
    auto* pixels = static_cast<u32*>(Staging.Mapped);
    for (u32 i = 0; i < count; ++i)
    {
        const u32 slot = slots[i], y = rows[i].Y;
        std::copy_n(pixels + slot * SlotPixels + (y - TextBGHistory::Half) * size,
                    strip * size, pixels + input + i * strip * size);
        *rows[i].Offset = output + TextBGHistory::Centre(i) * rowPixels - y * rowPixels;
        // Keep the full product cold. A later consumer may need other rows.
        PendingProducts.reset(Variants.Find(slot, false, NoSource));
    }
    DirtyBytes[slots[0]] = 2 * size * size * sizeof(u32);
    return {input, output};
}

void VulkanBitmapSources::RecordUploads(VkCommandBuffer command, const TextBatch* batch)
{
    if (Dirty.any() || PendingProducts.any()) ++ArtworkRevision;
    RecordArtworkUploads(command, Staging, Device, SlotPixels, Dirty, DirtyBytes);
    if (batch && batch->Source != NoSource)
    {
        Neural->Record(command, batch->Source, batch->Output, TextBGHistory::Size, TextBGHistory::Size, false, NoSource, true);
        ++ReconstructionCount;
    }
    if(!Neural||!PendingProducts.any())return;
    for(u32 id=0;id<ProductVariants::Capacity;++id)if(PendingProducts[id]&&Products.Get(id).Count)
    {
        const auto key=Variants.Get(id);const auto& entry=Entries[key.Source];
        Neural->Record(command,key.Source*SlotPixels,Products.Get(id).First*128*128*NeuralScale*NeuralScale,
            entry.Width,entry.Height,key.Clamp,u32(key.Policy),(key.Policy&ModelRGBPolicy)!=0);
        ReadyProducts.set(id);++ReconstructionCount;
    }
    PendingProducts.reset();
}

u32 VulkanBitmapSources::RequestReconstruction(u32 source,bool clamp,u32 backdrop,bool modelRGB)
{
    if(!NeuralScale||source==NoSource||source%SlotPixels||source/SlotPixels>=Capacity)return NoSource;
    const u32 slot=source/SlotPixels;auto& entry=Entries[slot];
    if(!entry.Valid)return NoSource;
    const auto selected=Variants.Resolve(slot,clamp,ReconstructionPolicy(backdrop,modelRGB),entry.Used,[&](u32 id){return ProductPins.IsPinned(id);});
    if(selected.Id==ProductVariants::NoProduct)return NoSource;
    const u32 id=selected.Id;
    if(selected.Replaced){Products.Invalidate(id);PendingProducts.reset(id);ReadyProducts.reset(id);}
    if(!Neural&&!NeuralAttempted)
    {
        if(!BeforeWrite())return NoSource;
        NeuralAttempted=true;Neural=std::make_unique<VulkanBGReconstruction>(Context,NeuralScale,Contour,Algorithm,NeuralMask,MaskAlgorithm,NativeRGB,PremultipliedRGB);
        if(!Neural->Init(GetInfo()))
        {Neural.reset();Platform::Log(Platform::LogLevel::Warn,"Vulkan: neural BG sources unavailable; retaining Spline36\n");}
    }
    if(!Neural)return NoSource;
    // Growing scratch invalidates descriptors and requires the same completion
    // boundary as native-cache writes, before any commands are recorded.
    if(!ReadyProducts[id]&&Neural->NeedsExtent(entry.Width,entry.Height,modelRGB)&&
        (!BeforeWrite()||!Neural->EnsureExtent(entry.Width,entry.Height,modelRGB)))return NoSource;
    if(!Products.Get(id).Count)
    {
        const u32 blocks=(entry.Width*entry.Height+128*128-1)/(128*128);
        const auto pinned=[&](u32 other){return ProductPins.IsPinned(other);};
        if(!BeforeWrite()||!Products.Allocate(id,blocks,entry.Used,pinned))
        {
            if(!NeuralCapacityReported)Platform::Log(Platform::LogLevel::Warn,"Vulkan: neural BG product budget is pinned; retaining Spline36 for additional revisions\n");
            NeuralCapacityReported=true;return NoSource;
        }
        ReadyProducts.reset(id);
    }
    Products.Touch(id,entry.Used);
    ProductPins.PinPending(entry.Engine,id);
    if(!ReadyProducts[id])PendingProducts.set(id);
    return Products.Get(id).First*128*128*NeuralScale*NeuralScale;
}
}
