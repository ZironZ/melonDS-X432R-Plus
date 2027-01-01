// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <vector>

#include "VulkanWindowSource.h"
#include "VulkanWidePresentation.h"
#include "WideCoverOBJ.h"
#include "WideCaptureHistory.h"

namespace melonDS
{
class GPU;

// Collects guest register and VRAM provenance for the Vulkan perimeter pass.
// The renderer supplies the completed GPU LCD and expanded 3D products.
class VulkanWideScene
{
public:
    VulkanWideScene(melonDS::GPU& gpu,const Vulkan::Context& context) : GPU(gpu), Context(context) {}
    enum class ResetMode { Clear, Reconfigure, Resume };
    void Reset(ResetMode mode);
    void MarkScanoutPrefix();
    void Wait();
    void BeginLine(u32 line);
    void BeginCapture(u32 bank,u32 start,u32 size);
    void ObserveCaptureLine(u32 control,u32 line,u32 sourceBAddress);
    void FinishCapture(const std::optional<VulkanRenderer3D::ExpandedRasterImage>& raster);
    void InvalidateCapture(u32 bank,u32 blockMask);
    void VRAMWrite(u32 bank,u32 offset,u32 bytes);
    void BankMapping(u32 bank,u8 control);
    void ObserveCopyDMA(u32 source,u32 destination,u32 bytes);
    void ObserveCopiedText(u32 engine,u32 line,const std::array<u32,4>& sources);
    void ObserveCopiedTextMemory(u32 engine,u32 line,u64 vramRevision,u64 extendedPaletteRevision);
    void ApplyCopiedFrame();
    void InvalidateFrame(u32 slot) { WideFrameReady[slot]=false; }
    bool Failed() const { return WidePresentationFailed; }
    bool Ready(u32 slot) const { return WideFrameReady[slot]; }
    void Present(u32 slot,const std::optional<VulkanRenderer3D::ExpandedRasterImage>& raster,u32 width,
                 VkDescriptorBufferInfo native,const void* top = nullptr,const void* bottom = nullptr);
    bool GetWindowPixels(u32 slot,std::vector<Vulkan::WindowPixels>& sources) const;
    bool GetFramebuffers(u32 slot,void** top,void** bottom,int& width,int& height);

private:
    void BeginWideFrame();
    void ObserveWideLine(u32 line);
    void ObserveWideCopiedLine(u32 engine,u32 line);
    void CheckWideCoverState(u32 engine);
    WideFramePlan BuildWideFramePlan(bool capture);

    melonDS::GPU& GPU;
    const Vulkan::Context& Context;
    std::unique_ptr<VulkanWidePresentation> WidePresentation;
    std::unique_ptr<VulkanWideCapture> WideCapture;
    WideCaptureHistory WideCaptureProducts;
    CaptureCopyTracker WideCopiedCaptures;
    struct WideCopiedFrame
    {
        CopiedCaptureFrameProof Proof;
        std::array<u32,13> Presentation{};
        u32 Layer=~0u;
        u32 TextMask=0, TextRows=0;
        std::array<u32,4> TextSources{};
        std::array<std::vector<u8>,4> TextBytes;
        u64 TextVRAMRevision=0, TextExtPaletteRevision=0;
    };
    std::array<WideCopiedFrame,2> WideCopiedFrames{};
    bool WideCopiedLogged=false;
    struct WideCoverSnapshot
    {
        std::array<u8,512> Palette{};
        std::array<u16,4> Control{};
        u32 Display=0,Unstable=0;
    };
    std::array<WideCoverSnapshot,2> WideCoverSnapshots{};
    std::array<u64,9> WideVRAMVersions{},WideFrameVRAMVersions{};
    u64 WideFrameMappingVersion=0;
    u32 WideObservedRows=0;
    struct { u32 Rows, VCount, Scene; } SavedPrefix{};
    bool WideCoversReady=false,WideCoverLogged=false;
    WidePatternRows WidePatterns{};
    WidePatternPermissions BannerPermissions{};
    u32 WideHorizontalCovers[2][192][2]{},WideVerticalCovers[2][256][2]{};
    u32 WideDrawLine=~0u;
    WideSceneRows WideRows{};
    std::array<std::array<u16,512>,2> WideOAM{};
    std::array<u32,2> WideOBJProof{};
    std::array<bool,2> WideOAMValid{};
    std::array<WideCoverOBJBounds,2> WideCoverOBJ{};
    std::array<std::array<u8,192>,2> WideCoverOBJRows{};
    std::array<std::array<std::bitset<256>,2>,2> WideCoverOBJColumns{};
    std::array<u32,2> WideOBJControl{};
    std::array<bool,2> WideOBJIdentity{};
    std::array<bool,2> WideFrameReady{};
    bool WideFrameLogged=false;
    bool WideCaptureLogged=false;
    bool WideFeedbackLogged=false;
    bool WideFeedbackRestartLogged=false;
    u32 WideCaptureConsumersLogged=0;
    bool WidePresentationFailed=false;
};
}
