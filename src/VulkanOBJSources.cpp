// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanOBJSources.h"
#include "NativeArtworkColor.h"
#include "VulkanArtworkUploads.h"
#include "ArtworkSourceRange.h"
#include "OBJReconstructionExtent.h"
#include "Platform.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <type_traits>

namespace melonDS
{
VulkanOBJSources::~VulkanOBJSources()
{
    Neural.reset();
    Vulkan::DestroyBuffer(Context.GetDevice(), Staging);
    Vulkan::DestroyBuffer(Context.GetDevice(), Device);
}

bool VulkanOBJSources::Init()
{
    if (Device.Handle) return true;
    const VkDeviceSize size = VkDeviceSize(Capacity) * SlotPixels * sizeof(u32);
    if (!Vulkan::CreateHostBuffer(Context, Staging, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ||
        !Vulkan::CreateDeviceBuffer(Context, Device, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
    {
        Vulkan::DestroyBuffer(Context.GetDevice(), Staging);
        Vulkan::DestroyBuffer(Context.GetDevice(), Device);
        return false;
    }
    return true;
}

void VulkanOBJSources::Reset()
{
    for (auto& memory : Memories) memory = Memory{};
    for (auto& entry : Entries) entry = {};
    Current.Reset();
    Pins.Reset();
    Dirty.reset();
    ReconstructionPending.reset();Reconstructed.reset();ReconstructionCount=0;
    CapacityReported = HasLargeSources = false;
}

void VulkanOBJSources::ObserveMemory(u32 engine, const u8* bytes, u32 byteSize, NonStupidBitField<1024> dirty,
                                    const u16* palette, const u16* extended)
{
    auto& memory = Memories[engine];
    memory.Bytes.Observe(bytes, byteSize, dirty);
    ObservePalettes(engine, palette, extended);
}

void VulkanOBJSources::ObservePalettes(u32 engine, const u16* palette, const u16* extended)
{
    auto& memory = Memories[engine];
    if (std::memcmp(memory.Palette.data(), palette, sizeof(memory.Palette)))
    {
        std::memcpy(memory.Palette.data(), palette, sizeof(memory.Palette));
        ++memory.PaletteEpoch;
    }
    if (extended && std::memcmp(memory.Extended.data(), extended, sizeof(memory.Extended)))
    {
        std::memcpy(memory.Extended.data(), extended, sizeof(memory.Extended));
        ++memory.ExtendedEpoch;
    }
}

u32 VulkanOBJSources::Find(u32 engine, const OBJSourceLayout& layout)
{ return FindArtwork(engine,layout); }

u32 VulkanOBJSources::FindAssembly(u32 engine, const OBJAssemblyLayout& layout)
{ return FindArtwork(engine,layout); }

template<typename Layout>
u32 VulkanOBJSources::FindArtwork(u32 engine, const Layout& layout)
{
    constexpr bool assembled=std::is_same_v<Layout,OBJAssemblyLayout>;
    using Artwork=std::conditional_t<assembled,OBJAssemblyArtworkSnapshot,OBJArtworkSnapshot>;
    const u32 blocks=OBJReconstructionBlocks(layout.Width,layout.Height);
    if(!blocks)return NoSource;
    // Reserve the complete fixed-square product even for narrow sources.
    // Every borrowed block shares the original source's lifetime and pins.
    // Hash only selects a candidate. Exact layout/dependency comparisons
    // authorize reuse, so collisions cannot select different artwork.
    u64 key = 1469598103934665603ull;
    const auto add=[&](u32 v){key=(key^v)*1099511628211ull;};
    add(engine);add(assembled);
    const auto sourceKey=[&](const OBJSourceLayout& s) {
        for(u32 v:{s.Format,s.Width,s.Height,s.Base,s.Stride,s.PaletteBase,u32(s.ExtendedPalette),u32(s.Valid)})add(v);
    };
    if constexpr(assembled)
    {
        add(layout.Width);add(layout.Height);add(u32(layout.Parts.size()));
        for(const auto& part:layout.Parts){sourceKey(part.Source);add(part.X);add(part.Y);}
    }
    else sourceKey(layout);
    auto& memory = Memories[engine];
    const auto matches=[&](const Entry& entry) {
        auto* art=std::get_if<Artwork>(&entry.Artwork);
        if(!entry.Valid||entry.Engine!=engine||entry.Key!=key||!art)return false;
        if constexpr(assembled)return art->Matches(layout,memory.Bytes,memory.Palette.data(),memory.PaletteEpoch,memory.Extended.data(),memory.ExtendedEpoch);
        else return art->Matches(layout,memory.Bytes,layout.ExtendedPalette?memory.Extended.data():memory.Palette.data(),layout.ExtendedPalette?memory.ExtendedEpoch:memory.PaletteEpoch);
    };
    const auto retain=[&](u32 slot){
        auto& entry = Entries[slot];
        entry.Used = ++Sequence;
        for(u32 b=0;b<entry.Blocks;++b)Pins.PinPending(engine,slot+b);
        return slot * SlotPixels;
    };
    const u32 recent=Current.FindCurrent(key);
    if(recent!=NoSource&&matches(Entries[recent]))return retain(recent);
    if(const auto* revisions=Current.FindOlder(key))for(u32 slot:*revisions)if(matches(Entries[slot])){
        Current.Touch(key,slot);return retain(slot);
    }
    u32 slot = NoSource;
    u64 oldest = std::numeric_limits<u64>::max();
    if(HasLargeSources||blocks>1)slot=SelectArtworkSourceRange(Entries,blocks,[&](u32 i){return Pins.IsPinned(i);});
    else for (u32 i = 0; i < Capacity; ++i)
    {
        if (Pins.IsPinned(i)) continue;
        if (!Entries[i].Valid) { slot = i; break; }
        if (Entries[i].Used < oldest) { oldest = Entries[i].Used; slot = i; }
    }
    if (slot == NoSource)
    {
        if (!CapacityReported) Platform::Log(Platform::LogLevel::Warn,
            "Vulkan: native OBJ artwork cache is full; retaining native geometry for additional sources\n");
        CapacityReported = true;
        return NoSource;
    }
    if (!BeforeWrite() || !Init()) return NoSource;
    // Retire whole overlapping revisions; queued rows pin every source block.
    const auto retire=[&](u32 i){
        if(!Entries[i].Valid||i>=slot+blocks||slot>=i+Entries[i].Blocks)return;
        ReconstructionPending.reset(i);Reconstructed.reset(i);
        for(u32 b=0;b<Entries[i].Blocks;++b)Dirty.reset(i+b);
        Current.Remove(Entries[i].Key,i);
        if(i==slot&&Entries[i].Blocks<=blocks)Entries[i].Valid=false;
        else Entries[i]={};
    };
    if(HasLargeSources||blocks>1)for(u32 i=0;i<Capacity;++i)retire(i);
    else retire(slot);
    auto& entry = Entries[slot];
    ReconstructionPending.reset(slot);Reconstructed.reset(slot);
    entry.Valid = false;
    if(!std::holds_alternative<Artwork>(entry.Artwork))entry.Artwork.template emplace<Artwork>();
    auto& art=std::get<Artwork>(entry.Artwork);
    bool decoded;
    if constexpr(assembled)decoded=art.Decode(layout,memory.Bytes,memory.Palette.data(),memory.PaletteEpoch,memory.Extended.data(),memory.ExtendedEpoch);
    else decoded=art.Decode(layout,memory.Bytes,layout.ExtendedPalette?memory.Extended.data():memory.Palette.data(),layout.ExtendedPalette?memory.ExtendedEpoch:memory.PaletteEpoch,192);
    if(!decoded){entry={};return NoSource;}
    ++NativeContentRevision;
    const auto& pixels = art.GetPixels();
    std::transform(pixels.begin(), pixels.end(), static_cast<u32*>(Staging.Mapped) + slot * SlotPixels,
                   EncodeNativeArtworkColor);
    for(u32 b=0;b<blocks;++b){
        if(b*SlotPixels<pixels.size()){
            DirtyBytes[slot+b]=std::min(SlotPixels,u32(pixels.size())-b*SlotPixels)*sizeof(u32);
            Dirty.set(slot+b);
        }
        Pins.PinPending(engine,slot+b);
    }
    entry.Blocks=blocks;HasLargeSources|=blocks>1;
    entry.Key = key;entry.Engine=engine;
    entry.Width=layout.Width;entry.Height=layout.Height;
    if constexpr(assembled)entry.CanReconstruct=true;
    else entry.CanReconstruct=layout.Format<2 || (BitmapArtwork && layout.Format==2);
    entry.Used = ++Sequence;
    entry.Valid = true;
    Current.Touch(key,slot);
    Pins.PinPending(engine,slot);
    return slot * SlotPixels;
}

void VulkanOBJSources::PinRowSource(u32 index,u32 source)
{
    const u32 slot=source/SlotPixels;
    for (u32 b=0;b<Entries[slot].Blocks;++b) Pins.PinRow(index,slot+b);
}

void VulkanOBJSources::ClearRows(u32 first, u32 count)
{
    Pins.ClearRows(first,count);
    CapacityReported = false;
}

void VulkanOBJSources::RecordUploads(VkCommandBuffer command)
{
    RecordArtworkUploads(command, Staging, Device, SlotPixels, Dirty, DirtyBytes);
    if (!Neural || !ReconstructionPending.any()) return;
    for (u32 slot=0;slot<Capacity;++slot) if (ReconstructionPending[slot])
    {
        Neural->Record(command,slot,Entries[slot].Width,Entries[slot].Height);
        Reconstructed.set(slot);++ReconstructionCount;
    }
    ReconstructionPending.reset();
}

bool VulkanOBJSources::RequestReconstruction(u32 source)
{
    const u32 slot=source/SlotPixels;
    if (!NeuralScale || source==NoSource || source%SlotPixels || slot>=Capacity ||
        !Entries[slot].Valid || !Entries[slot].CanReconstruct) return false;
    if (!Neural && !NeuralAttempted)
    {
        if (!BeforeWrite()) return false;
        NeuralAttempted=true;
        Neural=std::make_unique<VulkanOBJReconstruction>(Context,NeuralScale,Algorithm,NeuralMask,MaskAlgorithm,NativeRGB,PremultipliedRGB);
        if (!Neural->Init(GetInfo(),Capacity))
        {
            Neural.reset();
            Platform::Log(Platform::LogLevel::Warn,"Vulkan: neural OBJ sources unavailable; retaining Spline36\n");
        }
    }
    if (!Neural) return false;
    if(Neural->NeedsExtent(Entries[slot].Width,Entries[slot].Height)&&!BeforeWrite())return false;
    if(!Neural->EnsureExtent(Entries[slot].Width,Entries[slot].Height))return false;
    if (!Reconstructed[slot]) ReconstructionPending.set(slot);
    return true;
}
}
