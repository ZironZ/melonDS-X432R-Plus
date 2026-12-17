// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <bitset>
#include <functional>
#include "ArtworkSourceRevisionIndex.h"
#include <variant>
#include "OBJAssemblyArtworkSnapshot.h"
#include "OBJArtworkSnapshot.h"
#include "VulkanSupport.h"
#include "VulkanOBJReconstruction.h"
#include "ArtworkSourcePins.h"

namespace melonDS
{
// Native artwork revisions, independent of screen transforms. Sources stay
// pinned by queued scene rows and the two latched sprite batches. The caller
// completes any previous submission before a cache miss changes mapped bytes.
class VulkanOBJSources
{
public:
    static constexpr u32 Capacity=512, SlotPixels=64*64, NoSource=~0u;
    VulkanOBJSources(const Vulkan::Context& context,std::function<bool()> beforeWrite,u32 neuralScale=0,RendererSettings::GLScaleAlgorithm algorithm=RendererSettings::GLScaleAlgorithm::CuNNy4x32,bool neuralMask=false,RendererSettings::AffineAlphaReconstruction maskAlgorithm=RendererSettings::AffineAlphaReconstruction::NNEDI3,bool nativeRGB=false,bool premultipliedRGB=false,bool bitmapArtwork=false)
        :Context(context),BeforeWrite(std::move(beforeWrite)),NeuralScale(neuralScale),Algorithm(algorithm),NeuralMask(neuralMask),MaskAlgorithm(maskAlgorithm),NativeRGB(nativeRGB),PremultipliedRGB(premultipliedRGB),BitmapArtwork(bitmapArtwork){}
    ~VulkanOBJSources();
    void Reset();
    void BeginBatch(u32 engine) { Pins.BeginBatch(engine); }
    void ObserveMemory(u32 engine,const u8* bytes,u32 byteSize,NonStupidBitField<1024> dirty,
        const u16* palette,const u16* extended);
    void ObservePalettes(u32 engine,const u16* palette,const u16* extended);
    bool HasMemory(u32 engine) const { return !Memories[engine].Bytes.UploadedBytes().empty(); }
    u64 PaletteVersion(u32 engine,bool extended) const
    { return extended?Memories[engine].ExtendedEpoch:Memories[engine].PaletteEpoch; }
    u32 Find(u32 engine,const OBJSourceLayout& layout);
    u32 FindAssembly(u32 engine,const OBJAssemblyLayout& layout);
    bool RequestReconstruction(u32 source);
    const AffineTileBounds* OccupiedBounds(u32 source) const
    {
        if (source>=Capacity*SlotPixels) return nullptr;
        const auto& entry=Entries[source/SlotPixels];
        const auto* sprite=std::get_if<OBJArtworkSnapshot>(&entry.Artwork);
        return entry.Valid && sprite ? &sprite->OccupiedBounds() : nullptr;
    }
    VkDescriptorBufferInfo GetReconstructedInfo() const { return Neural ? Neural->GetInfo() : GetInfo(); }
    u64 GetReconstructionCount() const { return ReconstructionCount; }
    // Advances only when decoded pixels are written, including reuse of an atlas slot.
    u64 ContentRevision() const { return NativeContentRevision; }
    void PinRowSource(u32 index,u32 source);
    void ClearRows(u32 first,u32 count);
    void RecordUploads(VkCommandBuffer command);
    VkDescriptorBufferInfo GetInfo() const { return {Device.Handle,0,Device.Size}; }
private:
    struct Entry
    {
        std::variant<OBJArtworkSnapshot,OBJAssemblyArtworkSnapshot> Artwork;
        u64 Key=0,Used=0;
        bool Valid=false;
        u32 Width=0,Height=0,Blocks=0,Engine=0;
        bool CanReconstruct=false;
    };
    struct Memory
    {
        VRAMUploadSnapshot Bytes;
        std::array<u16,256> Palette {};
        std::array<u16,4096> Extended {};
        u64 PaletteEpoch=1,ExtendedEpoch=1;
    };
    bool Init();
    template<typename Layout> u32 FindArtwork(u32 engine,const Layout& layout);
    const Vulkan::Context& Context;
    std::function<bool()> BeforeWrite;
    const u32 NeuralScale;
    const RendererSettings::GLScaleAlgorithm Algorithm;
    const bool NeuralMask;
    const RendererSettings::AffineAlphaReconstruction MaskAlgorithm;
    const bool NativeRGB,PremultipliedRGB,BitmapArtwork;
    std::unique_ptr<VulkanOBJReconstruction> Neural;
    bool NeuralAttempted=false;
    std::array<Memory,2> Memories;
    std::array<Entry,Capacity> Entries;
    ArtworkSourceRevisionIndex<u64> Current;
    ArtworkSourcePins<Capacity,576> Pins;
    std::array<u32,Capacity> DirtyBytes {};
    std::bitset<Capacity> Dirty;
    std::bitset<Capacity> ReconstructionPending,Reconstructed;
    u64 ReconstructionCount=0;
    u64 Sequence=0;
    u64 NativeContentRevision = 0;
    bool CapacityReported=false,HasLargeSources=false;
    Vulkan::Buffer Staging,Device;
};
}
