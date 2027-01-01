// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "NativeLCDReference.h"
#include "VulkanScanoutProbe.h"
#include "GPU_ColorOp.h"
#include "NDS.h"
#include "Savestate.h"
#include "VulkanTestScene.h"
#include "LCDRouteShadow.h"
#include <cstdio>
#include <optional>

namespace
{
using namespace melonDS;
using SceneMode = RendererSettings::WholeScene2DScaleMode;
enum class Access { Read, Write, Remap, Save, Completed, AfterWrite, AfterRemap, AfterSave, AfterAlloc };

bool StagedCaptureReadback()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    gpu.ScreensEnabled = gpu.GPU2D_A.Enabled = true;
    gpu.GPU2D_A.DispCnt = 1u << 16;
    gpu.MapVRAM_AB(0, 0x80);
    gpu.MapVRAM_AB(1, 0x80);
    const auto draw = [&](u32 bank, u16 color, u32 start = 1, u32 size = 0, u32 lines = 192) {
        gpu.WritePalette<u16>(0, color);
        gpu.CaptureCnt = (1u << 31) | (size << 20) | (start << 18) | (bank << 16);
        gpu.StartScanline(0);
        nds->CancelEvent(Event_LCD);
        for (u32 y = 0; y < lines; ++y)
        {
            gpu.VCount = y;
            renderer->DrawScanline(y);
        }
        renderer->VBlank();
        renderer->SwapBuffers();
    };
    const auto remap = [&] {
        gpu.MapVRAM_AB(1, 0x81);
        gpu.MapVRAM_AB(1, 0x80);
    };
    const auto pixel = [&](u32 bank, u32 offset) { return *reinterpret_cast<u16*>(gpu.VRAM[bank] + offset); };

    // Repeated capture alone must never schedule a host transfer.
    for (int i = 0; i < 5; ++i) draw(1, 1);
    if (renderer->GetCaptureStageCount() || renderer->CaptureDownloads) return false;
    remap();
    draw(1, 2);
    remap();
    if (renderer->GetCaptureStageCount() || pixel(1, 0x8000) != 0x8002) return false;

    // A 128x128 capture at a nonzero offset exercises both ends of the range.
    draw(1, 3);
    if (renderer->GetCaptureStageCount() != 1 || pixel(1, 0x8000) != 0x8002) return false;
    remap();
    if (renderer->GetCaptureStageHits() != 1 || pixel(1, 0x8000) != 0x8003 ||
        pixel(1, 0xfffe) != 0x8003) return false;

    // A second bank using the same host buffer retires the staged snapshot.
    draw(0, 4);
    draw(1, 5);
    if (renderer->GetCaptureStageCount() != 2) return false;
    renderer->SyncVRAMCapture(0, 1, 0, true, false);
    remap();
    if (renderer->GetCaptureStageHits() != 1 || pixel(0, 0x8000) != 0x8004 ||
        pixel(1, 0x8000) != 0x8005) return false;

    // A skipped remap must stop prediction and never reuse the old pixels.
    draw(1, 6);
    draw(1, 7);
    remap();
    if (renderer->GetCaptureStageCount() != 3 || renderer->GetCaptureStageHits() != 1 ||
        pixel(1, 0x8000) != 0x8007) return false;
    draw(1, 8);
    remap();
    draw(1, 9, 1, 0, 8);
    remap();
    if (renderer->GetCaptureStageCount() != 3 || pixel(1, 0x8000) != 0x8009 ||
        pixel(1, 0xfffe) != 0x8008) return false;
    draw(1, 10, 3, 3);
    remap();
    return renderer->GetCaptureStageCount() == 3 && pixel(1, 0x18000) == 0x800a &&
           pixel(1, 0) == 0x800a;
}

// An unrelated LCDC store invalidates whole-image eligibility immediately,
// but must not split the scanout batch or discard untouched enhanced chunks.
bool DeferredCaptureWrites()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    auto device = std::make_unique<VulkanScanoutRenderer>(*nds);
    auto& renderer = *device;
    gpu.SetRenderer(std::move(device));
    RendererSettings settings {};
    settings.ScaleFactor = 2;
    settings.VulkanFinalNativeUpscale = settings.VulkanFinal3DResolve = true;
    settings.VulkanHighResolutionCapture = true;
    settings.VulkanSceneMode = SceneMode::FinalNativeUpscale;
    renderer.SetRenderSettings(settings);
    gpu.ScreensEnabled = gpu.GPU2D_A.Enabled = true;
    gpu.GPU2D_A.DispCnt = 1u << 16;
    gpu.GPU2D_A.LayerEnable = 0;
    gpu.WritePalette<u16>(0, 0x001f);
    gpu.MapVRAM_AB(1, 0x80);
    constexpr u32 base = 0x06820000;
    gpu.CaptureCnt = (1u << 31) | (3u << 20) | (1u << 16);
    gpu.StartScanline(0);
    nds->CancelEvent(Event_LCD);
    const auto draw = [&](u32 y) {
        gpu.VCount = y;
        renderer.DrawSprites(y);
        renderer.DrawScanline(y);
    };
    draw(0);
    nds->ARM9Write16(base, 0x1234); // publish row zero and retire the allocation
    const auto prefix = renderer.CaptureDownloads;
    draw(1);
    draw(2);
    nds->ARM9Write16(base + 510, 0x3456); // previous enhanced half-row
    draw(3);
    nds->ARM9Write32(base + 4 * 512, 0x98765432); // ahead of the capture
    if (!VulkanScanoutProbe::PendingCaptureChunk(renderer, 1, 2) ||
        !VulkanScanoutProbe::PendingCaptureChunk(renderer, 1, 6) ||
        renderer.CaptureDownloads != prefix) return false;
    draw(4);
    draw(5);
    if (nds->ARM9Read32(base + 4 * 512) != 0x801f801f ||
        nds->ARM9Read16(base) != 0x1234 || nds->ARM9Read16(base + 510) != 0x3456 ||
        renderer.CaptureDownloads != prefix + 1) return false;
    // The last store supersedes earlier whole-image metadata, even for
    // rows submitted after the store. Only later rows can rebuild it.
    for (u32 row = 1; row <= 5; ++row)
    {
        if (VulkanScanoutProbe::PreciseCaptureRow(renderer, 1, row) != (row >= 4) ||
            !VulkanScanoutProbe::EnhancedCaptureChunk(renderer, 1, 2 * row) ||
            !VulkanScanoutProbe::EnhancedCaptureChunk(renderer, 1, 2 * row + 1)) return false;
    }
    if (VulkanScanoutProbe::EnhancedCaptureChunk(renderer, 1, 1)) return false;
    draw(6);
    draw(7);
    nds->ARM9Write16(base + 7 * 512 + 2, 0x4321); // a real overlap still drains
    return renderer.CaptureDownloads == prefix + 2 &&
           nds->ARM9Read32(base + 7 * 512) == 0x4321801f &&
           !VulkanScanoutProbe::PreciseCaptureRow(renderer, 1, 6) &&
           !VulkanScanoutProbe::EnhancedCaptureChunk(renderer, 1, 14) &&
           VulkanScanoutProbe::EnhancedCaptureChunk(renderer, 1, 15);
}

// Remapping an active capture and then writing to it retires the core's
// allocation flags. Later GPU rows still have to win in guest access order.
bool PendingCaptureBlocks()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor = 2;
    settings.VulkanHighResolutionCapture = true;
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled = gpu.GPU2D_A.Enabled = true;
    gpu.GPU2D_A.DispCnt = 1u << 16;
    gpu.GPU2D_A.LayerEnable = 0;
    gpu.MasterBrightnessA = 0x4010;
    gpu.WritePalette<u16>(0, 0x001f);
    constexpr u16 red = 0x801f;
    constexpr DisplayCaptureLayout layout {3, 3, 3};
    constexpr u32 base = 0x06860000;
    const auto address = [&](u32 y) { return base + layout.RowAddress(y); };
    const auto raw = [&](u32 y) { return reinterpret_cast<const u16*>(gpu.VRAM[3])[layout.RowAddress(y)/2]; };
    gpu.MapVRAM_CD(3, 0x80);
    std::fill_n(reinterpret_cast<u16*>(gpu.VRAM[3]), 65536, u16(0x1234));
    gpu.CaptureCnt = (1u << 31) | (layout.Size << 20) | (layout.Start << 18) | (layout.Bank << 16);
    gpu.StartScanline(0);
    nds->CancelEvent(Event_LCD);
    u32 next = 0;
    const auto drawTo = [&](u32 last) {
        for (; next <= last; ++next)
        {
            gpu.VCount = next;
            renderer->DrawSprites(next);
            renderer->DrawScanline(next);
        }
    };
    const auto dma = [&](u32 src, u32 dst, bool word) {
        DMA channel(0, 0, *nds);
        channel.Reset();
        channel.SrcAddr = src;
        channel.DstAddr = dst;
        nds->ARM9Target = nds->ARM9Timestamp + 1024;
        channel.WriteCnt(0x80000001u | (word ? 1u << 26 : 0));
        channel.Run9();
        return !channel.IsRunning();
    };

    drawTo(5);
    gpu.MapVRAM_CD(3, 0);
    gpu.MapVRAM_CD(3, 0x80);
    const auto prefix = renderer->CaptureDownloads;
    if (raw(5) != red || raw(6) != 0x1234) return false;
    drawTo(14);
    // The capture wraps through blocks 3, 0 and 1. Block 2 is unrelated.
    if (nds->ARM9Read16(base + 0x10000) != 0x1234 || renderer->CaptureDownloads != prefix) return false;
    if (nds->ARM9Read16(address(14)) != red || renderer->CaptureDownloads != prefix + 1) return false;
    nds->ARM9Write16(address(7), 0x5678);
    if (gpu.GetCaptureBlock_LCDC(address(7) - 0x06800000) >= 0) return false;

    drawTo(17);
    // Writes on either side of the pending rows share their 32 KiB block.
    // Neither may force a download. Row 18 will be overwritten by capture.
    nds->ARM9Write32(address(15) - 4, 0xabcddcba);
    nds->ARM9Write16(address(18), 0x4567);
    if (renderer->CaptureDownloads != prefix + 1 || raw(16) != 0x1234 ||
        raw(18) != 0x4567) return false;
    // Interleave two consoles on this thread, both pending in the same block.
    // Resetting and draining the second renderer must not drop the first mask.
    {
        auto other = std::make_unique<NDS>();
        other->Reset();
        auto& second = other->GPU;
        second.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*other));
        auto* peer = dynamic_cast<VulkanScanoutRenderer*>(&second.GetRenderer());
        if (!peer) return false;
        peer->SetRenderSettings(settings);
        second.ScreensEnabled = second.GPU2D_A.Enabled = true;
        second.GPU2D_A.DispCnt = 1u << 16;
        second.GPU2D_A.LayerEnable = 0;
        second.WritePalette<u16>(0, 0x03e0);
        second.MapVRAM_CD(3, 0x80);
        second.CaptureCnt = gpu.CaptureCnt;
        second.StartScanline(0);
        other->CancelEvent(Event_LCD);
        peer->DrawSprites(0);
        peer->DrawScanline(0);
        other->ARM9Write16(address(0), 0x1357);
        second.VCount = 1;
        peer->DrawSprites(1);
        peer->DrawScanline(1);
        if (other->ARM9Read16(address(1)) != 0x83e0 ||
            renderer->CaptureDownloads != prefix + 1 || raw(16) != 0x1234) return false;
    }
    constexpr u32 ram = 0x02001000;
    if (!dma(address(16), ram, true) || nds->ARM9Read32(ram) != 0x801f801f ||
        renderer->CaptureDownloads != prefix + 2) return false;
    drawTo(20);
    nds->ARM9Write32(ram, 0x98766789);
    if (!dma(ram, address(21), true) || renderer->CaptureDownloads != prefix + 2 ||
        !dma(ram, address(20), false) || renderer->CaptureDownloads != prefix + 3) return false;
    // A partial store must preserve all adjacent captured bytes, including
    // the second half of the row, and must not clobber either earlier store.
    if (nds->ARM9Read32(address(20)) != 0x801f6789 ||
        nds->ARM9Read32(address(20) + 508) != 0x801f801f ||
        nds->ARM9Read32(address(15) - 4) != 0xabcddcba ||
        nds->ARM9Read32(address(21)) != 0x98766789 || raw(18) != red) return false;
    nds->ARM9Write16(address(27), 0x3456); // a future GPU write must replace this
    drawTo(65);
    if (renderer->CaptureDownloads != prefix + 3 || nds->ARM9Read16(address(65)) != red ||
        renderer->CaptureDownloads != prefix + 5 || raw(20) != 0x6789 || raw(7) != 0x5678 ||
        raw(21) != red || raw(27) != red || raw(63) != red || raw(66) != 0x1234) return false;

    drawTo(72);
    gpu.MapVRAM_CD(3, 0x82);
    if (nds->ARM7Read16(0x06000000 + layout.RowAddress(72)) != red) return false;
    gpu.MapVRAM_CD(3, 0x80);
    drawTo(85);
    Savestate save;
    gpu.DoSavestate(&save);
    save.Finish();
    if (save.Error || raw(85) != red || raw(86) != 0x1234) return false;
    drawTo(91);
    Savestate load(save.Buffer(), save.Length(), false);
    gpu.DoSavestate(&load);
    if (load.Error || raw(91) != 0x1234) return false;
    next = 86;
    drawTo(94);
    if (nds->ARM9Read16(address(94)) != red) return false;
    drawTo(191);
    gpu.StartScanline(192);
    nds->CancelEvent(Event_LCD);
    if (raw(191) != red) return false;

    // On a renderer switch there may no longer be any core allocation to sync.
    gpu.CaptureCnt |= 1u << 31;
    gpu.StartScanline(0);
    nds->CancelEvent(Event_LCD);
    next = 0;
    gpu.WritePalette<u16>(0, 0x03e0);
    drawTo(1);
    nds->ARM9Write16(address(1), 0x1357);
    drawTo(6);
    gpu.SetRenderer(nullptr);
    return raw(1) == 0x1357 && raw(6) == 0x83e0;
}

bool Run(bool useGPU, Access access, std::vector<u16>& observed, bool enhanced = false, bool vramBlend = false,
         u32 coefficients = 16, u32 indexedBG = 0, bool rectangle = false,
         std::optional<SceneMode> layerFeedback = std::nullopt)
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    if (useGPU) gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    else gpu.SetRenderer(std::make_unique<NativeLCDReference>(*nds));
    auto& renderer=gpu.GetRenderer();
    auto* gpuScanout=dynamic_cast<VulkanScanoutRenderer*>(&renderer);
    if (useGPU ? !gpuScanout : !dynamic_cast<NativeLCDReference*>(&renderer)) return false;
    RendererSettings settings {};
    settings.ScaleFactor = enhanced ? 4 : 1;
    settings.VulkanFinalNativeUpscale = enhanced;
    settings.VulkanHighResolutionCapture = enhanced;
    settings.VulkanFinal3DResolve = enhanced;
    if (enhanced) settings.VulkanSceneMode = layerFeedback.value_or(SceneMode::ConservativeHybridUpscale);
    if (vramBlend) settings.WholeScene2D.HybridStrictAffineHighRes = !layerFeedback;
    renderer.SetRenderSettings(settings);
    gpu.ScreensEnabled = true;
    gpu.GPU3D.SetEnabled(true, true);
    gpu.MapVRAM_CD(2, 0x80);
    gpu.MapVRAM_AB(0, 0x82);
    auto& engine = gpu.GPU2D_A;
    engine.Enabled = engine.OBJEnable = true;
    engine.DispCnt = (1u << 16) | 8u;
    engine.LayerEnable = 17;
    gpu.MasterBrightnessA = vramBlend ? 0 : 0x4010;
    if (rectangle)
    {
        gpu.MasterBrightnessA = 0;
        engine.DispCnt |= 1u << 13;
        engine.WinCnt[0] = engine.WinCnt[2] = 0x3f;
        engine.Win0Coords[0] = 248;
        engine.Win0Coords[1] = 6;
    }
    if (vramBlend)
    {
        engine.DispCnt = (2u << 18) | (2u << 16) | (1u << 13) | 8u;
        engine.WinCnt[0] = engine.WinCnt[2] = 0x3f;
    }
    gpu.WritePalette<u16>(0, 0x001f);
    gpu.WritePalette<u16>(0x202, 0x03e0);
    if (indexedBG)
    {
        gpu.MapVRAM_AB(1, 0x81);
        engine.DispCnt |= (indexedBG == 3 ? 3u : 5u) | (1u << 30);
        engine.LayerEnable |= 1u << indexedBG;
        gpu.MasterBrightnessA = 0;
        gpu.WritePalette<u16>(2, 0x4210);
        gpu.WritePalette<u16>(4, 0x2c13);
        for (u32 at = 0x4000; at < 0x20000; at += 2)
            gpu.WriteVRAM_ABG<u16>(at, (at & 0x10) && (at & 0x200) ? 0x0201 : 0x0100);
    }
    auto* oam = reinterpret_cast<u16*>(gpu.OAM);
    for (int i = 0; i < 128; ++i) oam[4*i] = 0x200;
    if (layerFeedback)
    {
        // An eight-pixel OBJ window covers rows 34..41 at x=4.
        oam[4] = 34 | (2u << 10);
        oam[5] = 4;
        oam[6] = 0;
    }
    oam[0] = 34; oam[1] = 2; oam[2] = 0;
    for (int i = 0; i < 32; i += 2) gpu.WriteVRAM_AOBJ<u16>(i, 0x1111);
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    if (access != Access::Save && access != Access::AfterSave) TestScenes::SetTriangle(gpu.GPU3D, triangle, vertices);
    renderer.Start3DRendering();
    constexpr u32 base = 0x06840000;
    const DisplayCaptureLayout layout {2, vramBlend ? 0u : 3u, 3};
    auto address = [&](u32 y, u32 x) { return base + layout.RowAddress(y) + x * 2; };
    std::fill_n(reinterpret_cast<u16*>(gpu.VRAM[2]), 65536, u16(0x1234));
    gpu.CaptureCnt = (1u << 31) | (3u << 20) | (layout.Start << 18) | (2u << 16);
    auto oldPixel = [&](u32 x) -> u16 { return vramBlend && (x & 2) ? 0xed35 : 0x1234; };
    if (vramBlend)
    {
        gpu.CaptureCnt |= (2u << 29) | coefficients;
        for (u32 y = 0; y < 192; ++y)
            for (u32 x = 0; x < 256; ++x)
                reinterpret_cast<u16*>(gpu.VRAM[2])[y*256+x] = oldPixel(x);
    }
    auto captured = [&](u16 a, u16 b) {
        return vramBlend ? BlendCaptureColor(a, b, std::min(coefficients & 31u,16u),
                                             std::min((coefficients >> 8) & 31u,16u)) : a;
    };
    LCDRouteShadow shadow;
    LCDRouteShadow::Scope observe(shadow, &gpu);
    gpu.StartScanline(0);
    nds->CancelEvent(Event_LCD);
    auto draw = [&](u32 y) {
        gpu.VCount = y;
        if (indexedBG)
        {
            const u32 r = indexedBG - 2;
            engine.BGCnt[indexedBG] = 0x0183 | ((y / 48) << 14) | ((y & 1) << 13);
            const bool skew = y >= 49 && y < 65;
            engine.BGXRefInternal[r] = skew ? -128 : 0;
            engine.BGYRefInternal[r] = y * 256;
            engine.BGRotA[r] = skew ? -192 : 256;
            engine.BGRotB[r] = 0;
            engine.BGRotC[r] = skew ? 64 : 0;
            engine.BGRotD[r] = 256;
            if (y == 32) gpu.WritePalette<u16>(2, 0x7fe0);
            // Previously recorded rows still own their source VRAM snapshot.
            if (y == 180) gpu.WriteVRAM_ABG<u16>(0x4000 + y * 512 + 100, 0x0202);
        }
        renderer.DrawSprites(y);
        if (rectangle)
        {
            engine.Win0Active |= 1;
            engine.WinCnt[0] = y == 40 ? 0x2f : 0x3f;
        }
        if (layerFeedback)
        {
            engine.DispCnt &= ~0xE000u;
            engine.WinCnt[0] = engine.WinCnt[2] = 0x3f;
            if (y >= 20 && y < 34)
            {
                engine.DispCnt |= 1u << 13;
                engine.Win0Coords[0] = 0;
                engine.Win0Coords[1] = 192;
                engine.Win0Active = 1;
                // Each inside mask is used for two rows. Change the outside byte at row 28.
                constexpr u8 inside[] = {0x3f, 0x3b, 0x1f, 0x35, 0xff, 0xff, 0x7f};
                engine.WinCnt[0] = inside[(y - 20) / 2];
                if (y >= 28) engine.WinCnt[2] = 0x7f;
            }
            if (y >= 34 && y < 44)
            {
                engine.DispCnt |= 1u << 15;
                engine.WinCnt[3] = 0x3b;
            }
            engine.BlendCnt = 0x00bf;
            engine.EVY = 8;
        }
        else if (vramBlend) engine.WinCnt[2] = y == 60 ? 0x3e : 0x3f;
        // Palette lookup is at draw time, after the OBJ address/index latch.
        if (y == 36) gpu.WritePalette<u16>(0x202, 0x7c00);
        shadow.Latch(gpu, y);
        renderer.DrawScanline(y);
        shadow.authority.CaptureWrite(gpu.CaptureCnt, y, gpu.VRAMMap_LCDC);
        if (rectangle) observed.push_back(engine.Win0Active);
    };
    for (u32 y = 0; y < 65; ++y) draw(y);
    const auto identity = [&](u32 y) {
        return shadow.authority.Read(layout.Bank, layout.RowAddress(y) / 512, gpu.VRAMMap_LCDC);
    };
    const auto prefix = identity(64);
    if (!prefix.event || prefix.origin != s16(layout.Bank * 256 + layout.RowAddress(64) / 512) ||
        identity(65).event) return false;
    if (gpuScanout && (gpuScanout->LCDDownloads || gpuScanout->RasterReadbackCopies()))
        return false;
    if (access < Access::Completed)
    {
        if (access == Access::Write) nds->ARM9Write16(address(1, 0), 0x4567);
        if (access == Access::Save)
        {
            Savestate state;
            gpu.DoSavestate(&state);
            state.Finish();
            if (state.Error) return false;
            nds->ARM9Write16(address(34, 2), 0x1234);
            Savestate load(state.Buffer(), state.Length(), false);
            gpu.DoSavestate(&load);
            if (load.Error) return false;
        }
        if (access == Access::Remap)
        {
            gpu.MapVRAM_CD(2, 0x82);
            observed.push_back(reinterpret_cast<const u16*>(gpu.VRAM[2])[layout.RowAddress(64)/2]);
            gpu.MapVRAM_CD(2, 0x80);
        }
        // The first normal read goes through the ARM9 memory bus. The following
        // scans check both sides of the wrap and the not-yet-produced suffix.
        for (u32 y : {0u, 1u, 34u, 35u, 36u, 64u, 65u, 191u})
            for (u32 x : {0u, 2u, 32u, 255u}) observed.push_back(nds->ARM9Read16(address(y,x)));
        if (access == Access::Save ? identity(64).event != 0 : !(identity(64) == prefix)) return false;
        if (identity(65).event) return false;
        if (indexedBG && (nds->ARM9Read16(address(1, 3)) != 0xc210 ||
                          nds->ARM9Read16(address(32, 3)) != 0xffe0)) return false;
        if (nds->ARM9Read16(address(34,2)) != captured(0x83e0, oldPixel(2)) || nds->ARM9Read16(address(36,2)) != captured(0xfc00, oldPixel(2)) ||
            nds->ARM9Read16(address(65,0)) != 0x1234) return false;
        nds->ARM9Write16(address(0, 0), 0x6ace);
        nds->ARM9Write16(address(65, 0), 0x1357);
    }
    for (u32 y = 65; y < 192; ++y) draw(y);
    gpu.StartScanline(192); nds->CancelEvent(Event_LCD);
    if (access == Access::AfterWrite)
        nds->ARM9Write16(address(34, 2), 0x4567);
    if (access == Access::AfterRemap)
    {
        gpu.MapVRAM_CD(2, 0x82);
        for (u32 y = 0; y < 192; ++y)
            observed.push_back(reinterpret_cast<const u16*>(gpu.VRAM[2])[layout.RowAddress(y)/2]);
        gpu.MapVRAM_CD(2, 0x80);
    }
    if (access == Access::AfterSave)
    {
        Savestate state;
        gpu.DoSavestate(&state);
        state.Finish();
        if (state.Error) return false;
        nds->ARM9Write16(address(1, 0), 0x1234);
        Savestate load(state.Buffer(), state.Length(), false);
        gpu.DoSavestate(&load);
        if (load.Error) return false;
    }
    if (access == Access::AfterAlloc)
    {
        gpu.CaptureCnt = (1u << 31) | (1u << 20) | (2u << 18) | (2u << 16);
        gpu.StartScanline(0);
        nds->CancelEvent(Event_LCD);
    }
    for (u32 y = 0; y < 192; ++y)
        for (u32 x = 0; x < 256; ++x) observed.push_back(nds->ARM9Read16(address(y,x)));
    if (access < Access::Completed && (nds->ARM9Read16(address(0,0)) != 0x6ace ||
        nds->ARM9Read16(address(65,0)) != captured(0x801f, 0x1357))) return false;
    renderer.SwapBuffers();
    void* top;
    void* bottom;
    if (!renderer.GetFramebuffers(&top, &bottom)) return false;
    for (auto* framebuffer : {top, bottom})
    {
        const auto* bytes = static_cast<const u16*>(framebuffer);
        observed.insert(observed.end(), bytes, bytes + 2 * 256 * 192);
    }
    if (layerFeedback && useGPU)
    {
        // Read the retained capture back through scanout on the next frame.
        gpu.StartScanline(0);
        nds->CancelEvent(Event_LCD);
        if (gpu.CaptureEnable) return false;
        for (u32 y = 0; y < 192; ++y)
        {
            gpu.VCount = y;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        gpu.StartScanline(192);
        nds->CancelEvent(Event_LCD);
        renderer.SwapBuffers();
        int width, height;
        if (!renderer.GetPresentationFramebuffers(&top, &bottom, width, height) ||
            width != 4 * 256 || height != 4 * 192) return false;
    }
    return !gpuScanout || !gpuScanout->RasterReadbackCopies();
}

bool RunCompanion(bool useGPU, std::vector<u32>& observed)
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    if (useGPU) gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    else gpu.SetRenderer(std::make_unique<NativeLCDReference>(*nds));
    auto& renderer=gpu.GetRenderer();
    auto* gpuScanout=dynamic_cast<VulkanScanoutRenderer*>(&renderer);
    if (useGPU ? !gpuScanout : !dynamic_cast<NativeLCDReference*>(&renderer)) return false;
    RendererSettings settings {};
    settings.ScaleFactor = 4;
    settings.VulkanFinalNativeUpscale = settings.VulkanHighResolutionCapture = settings.VulkanFinal3DResolve = true;
    settings.VulkanSceneMode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    settings.WholeScene2D.CaptureBacked = true;
    renderer.SetRenderSettings(settings);
    gpu.ScreensEnabled = true;
    gpu.GPU3D.SetEnabled(true, true);
    auto& a = gpu.GPU2D_A;
    auto& b = gpu.GPU2D_B;
    a.Enabled = b.Enabled = b.OBJEnable = true;
    a.DispCnt = (1u << 16) | 8u;
    a.LayerEnable = 1;
    b.DispCnt = (1u << 16) | (1u << 12) | 0x20u | 5u;
    b.LayerEnable = 16;
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D, triangle, vertices);
    renderer.Start3DRendering();
    auto* oam = reinterpret_cast<u16*>(gpu.OAM + 0x400);
    for (u32 i = 0; i < 128; ++i) oam[4*i] = 0x200;
    // Twelve 64x64 bitmap OBJs present the previous 256x192 capture.
    for (u32 y = 0; y < 192; y += 64) for (u32 x = 0; x < 256; x += 64)
    {
        const u32 i = y / 64 * 4 + x / 64;
        oam[4*i] = (3u << 10) | y;
        oam[4*i+1] = (3u << 14) | x;
        oam[4*i+2] = 0xf000 | ((y/8)*32 + x/8);
    }
    gpu.WritePalette<u16>(0, 0x7c1f);
    for (u32 bank : {3u, 2u})
    {
        if (bank == 2) gpu.MapVRAM_CD(3, 0x84);
        gpu.MapVRAM_CD(bank, 0x80);
        gpu.CaptureCnt = (1u << 31) | (3u << 20) | (bank << 16);
        gpu.StartScanline(0);
        nds->CancelEvent(Event_LCD);
        for (u32 y = 0; y < 192; ++y)
        {
            gpu.VCount = y;
            renderer.DrawSprites(y);
            // Change one row after OBJ prefetch. Both compositors must
            // use the latched sprite and apply the new brightness at draw.
            if (bank == 2 && y == 80) gpu.MasterBrightnessB = 0x4008;
            if (bank == 2 && y == 81)
            {
                // A second enabled layer requires the full compositor. The
                // OAM entry disappears after prefetch but still covers this row.
                b.LayerEnable |= 1;
                oam[4*4] = 0x200;
            }
            renderer.DrawScanline(y);
            if (bank == 2 && y == 81)
            {
                b.LayerEnable = 16;
                oam[4*4] = (3u << 10) | 64u;
            }
            gpu.MasterBrightnessB = 0;
        }
        gpu.StartScanline(192);
        nds->CancelEvent(Event_LCD);
        const auto readbacks=[&]() { return gpuScanout ? gpuScanout->LCDDownloads : 0; };
        const auto previousReads = readbacks();
        observed.push_back(nds->ARM9Read16(0x06800000 + bank*0x20000));
        if (readbacks() != previousReads) return false;
        renderer.SwapBuffers();
        void *top, *bottom;
        if (!renderer.GetFramebuffers(&top, &bottom)) return false;
        if (useGPU && readbacks() != previousReads + 1) return false;
        for (auto* screen : {top, bottom})
        {
            const auto* pixels = static_cast<const u32*>(screen);
            observed.insert(observed.end(), pixels, pixels + 256*192);
        }
        for (u32 offset = 0; offset < 256*192*2; offset += 2)
            observed.push_back(nds->ARM9Read16(0x06800000 + bank*0x20000 + offset));
    }
    if (gpuScanout && (gpuScanout->RasterReadbackCopies() || !gpuScanout->CaptureDownloads)) return false;
    return true;
}
}

static bool CheckpointRaster(int scale)
{
    using namespace melonDS;
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    if (!dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer())) return false;
    auto& renderer = gpu.GetRenderer();
    RendererSettings settings{};
    settings.ScaleFactor = scale;
    settings.VulkanHighResolutionCapture = scale > 1;
    renderer.SetRenderSettings(settings);
    gpu.GPU3D.SetEnabled(true, true);
    const auto read = [&](std::vector<u32>& pixels)
    {
        int w = 0, h = 0;
        return renderer.ReadWholeScene2DDebugView(0, WholeScene2DDebugView::Direct3D,
            w, h, pixels, nullptr, nullptr) && w == 256 * scale && h == 192 * scale;
    };
    gpu.GPU3D.RenderClearAttr1 = 0x001F001F;
    renderer.Start3DRendering();
    std::vector<u32> expected, pixels;
    if (!read(expected) || expected.front() != 0xFF0000FF) return false;
    Savestate saved;
    gpu.DoSavestate(&saved);
    saved.Finish();
    if (saved.Error || !read(pixels) || pixels != expected) return false;

    gpu.GPU3D.RenderClearAttr1 = 0x001F03E0;
    gpu.GPU3D.RenderFrameIdentical = false;
    renderer.Start3DRendering();
    if (!read(pixels) || pixels.front() != 0xFF00FF00) return false;
    Savestate loaded(saved.Buffer(), saved.Length(), false);
    gpu.DoSavestate(&loaded);
    return !loaded.Error && read(pixels) && pixels == expected;
}

static bool CheckpointCaptureProducts()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor = 2;
    settings.VulkanHighResolutionCapture = true;
    renderer->SetRenderSettings(settings);
    gpu.ScreensEnabled = gpu.ScreenSwap = gpu.GPU2D_A.Enabled = true;
    gpu.GPU2D_A.DispCnt = 1u << 16;
    for (u32 bank : {0u, 1u}) gpu.MapVRAM_AB(bank, 0x80);
    const auto paint = [&](u32 bank, u16 color)
    {
        gpu.WritePalette<u16>(0, color);
        gpu.CaptureCnt = (1u << 31) | (3u << 20) | (bank << 16);
        gpu.StartScanline(0);
        nds->CancelEvent(Event_LCD);
        for (u32 y = 0; y < 192; ++y)
        {
            gpu.VCount = y;
            renderer->DrawScanline(y);
        }
        gpu.StartScanline(192);
        nds->CancelEvent(Event_LCD);
        renderer->SwapBuffers();
    };
    const auto read = [&](u32 bank, std::vector<u32>& image)
    {
        int w = 0, h = 0;
        const auto view = bank ? WholeScene2DDebugView::CaptureOutput256Bank1 :
                                 WholeScene2DDebugView::CaptureOutput256Bank0;
        return renderer->ReadWholeScene2DDebugView(0, view, w, h, image) && w == 512 && h == 384;
    };
    std::vector<u32> expected[2], actual;
    paint(0, 0x001f);
    paint(1, 0x03e0);
    if (!read(0, expected[0]) || !read(1, expected[1]) || expected[0] == expected[1] ||
        !renderer->RetainCheckpointCapture()) return false;
    for (unsigned n = 0; n < 6; ++n)
    {
        paint(n % 2, 0x7c00 | n);
        if (!read(n % 2, actual) || actual == expected[n % 2]) return false;
    }
    renderer->PostSavestate(SavestateBoundary::Load);
    if (read(0, actual)) return false;
    renderer->RestoreCheckpointCapture();
    for (unsigned bank = 0; bank < 2; ++bank)
        if (!read(bank, actual) || actual != expected[bank]) return false;
    renderer->NotifyVRAMWrite(0, 32, 2, true);
    if (read(0, actual) || !read(1, actual) || actual != expected[1]) return false;
    renderer->Reset();
    renderer->RestoreCheckpointCapture();
    return !read(1, actual);
}

int RunVulkanCaptureCompanionTests()
{
    {
        melonDS::Vulkan::Context context;
        if (!context.Init()) return 77;
    }
    std::vector<melonDS::u32> reference, actual;
    if (RunCompanion(false,reference) && RunCompanion(true,actual) && reference==actual)
    {
        std::puts("Engine B retained capture, late brightness change and deferred native LCDs exact");
        return 0;
    }
    std::fprintf(stderr,"Retained Engine B capture or native LCD mismatch (%zu/%zu words)\n",
        reference.size(),actual.size());
    const auto diff=std::mismatch(reference.begin(),reference.end(),actual.begin(),actual.end());
    if (diff.first!=reference.end() && diff.second!=actual.end())
        std::fprintf(stderr,"First differing companion word %zu: reference %08x, scanout %08x\n",
            size_t(diff.first-reference.begin()),unsigned(*diff.first),unsigned(*diff.second));
    return 1;
}

int RunVulkanGuestCaptureTests()
{
    melonDS::Vulkan::Context context;
    if (!context.Init()) return 77;
    if (!StagedCaptureReadback())
    {
        std::fprintf(stderr, "Vulkan capture staging or remap prediction failed\n");
        return 1;
    }
    if (!DeferredCaptureWrites())
    {
        std::fprintf(stderr, "LCDC store split pending capture or restored invalid row metadata\n");
        return 1;
    }
    if (!PendingCaptureBlocks())
    {
        std::fprintf(stderr, "Pending capture block synchronization failed\n");
        return 1;
    }
    for (int scale : {1, 4})
        if (!CheckpointRaster(scale))
        {
            std::fprintf(stderr, "Vulkan %dx checkpoint raster continuity failed\n", scale);
            return 1;
        }
    if (!CheckpointCaptureProducts())
    {
        std::fprintf(stderr, "Enhanced checkpoint capture retention failed\n");
        return 1;
    }
    for (Access access : {Access::Read, Access::Completed})
    {
        std::vector<melonDS::u16> reference, actual;
        if (!Run(false, access, reference, true, false, 16, 0, true) ||
            !Run(true, access, actual, true, false, 16, 0, true) || reference != actual)
        {
            std::fprintf(stderr, "Rectangular capture window changed guest pixels, LCDs or window state\n");
            return 1;
        }
    }
    for (auto mode : {SceneMode::FinalNativeUpscale, SceneMode::ConservativeHybridUpscale})
    {
        std::vector<u16> reference, actual;
        if (!Run(false, Access::Completed, reference, true, true, 0x0808, 2, false, mode) ||
            !Run(true, Access::Completed, actual, true, true, 0x0808, 2, false, mode) || reference != actual)
        {
            std::fprintf(stderr, "Windowed VRAM feedback changed the capture or LCDs in mode %u\n", unsigned(mode));
            return 1;
        }
    }
    for (u32 layer : {2u, 3u})
        for (Access access : {Access::Read, Access::Completed})
        {
            std::vector<melonDS::u16> reference, actual;
            if (!Run(false, access, reference, true, false, 16, layer) ||
                !Run(true, access, actual, true, false, 16, layer) || reference != actual)
            {
                std::fprintf(stderr, "Indexed affine BG%u and live 3D differ on access %d (%zu/%zu words)\n",
                             layer, int(access), reference.size(), actual.size());
                const auto diff=std::mismatch(reference.begin(),reference.end(),actual.begin(),actual.end());
                if (diff.first!=reference.end() && diff.second!=actual.end())
                    std::fprintf(stderr,"First differing word %zu: reference %04x, scanout %04x\n",
                        size_t(diff.first-reference.begin()),unsigned(*diff.first),unsigned(*diff.second));
                return 1;
            }
        }
    for (Access access : {Access::Read, Access::Write, Access::Remap, Access::Completed})
    {
        std::vector<melonDS::u16> baseline, candidate;
        if (!Run(false, access, baseline, true, true) || !Run(true, access, candidate, true, true) || baseline != candidate)
        {
            std::fprintf(stderr, "VRAM display and blended capture differ on access %d (%zu/%zu words)\n",
                         int(access), baseline.size(), candidate.size());
            return 1;
        }
    }
    // Source B includes both opaque and transparent old pixels. Cover asymmetric,
    // clamped and zero weights as well as writes to rows yet to be captured.
    for (u32 weights : {0x0808u, 0x050cu, 0x1f1fu, 0u})
        for (Access access : {Access::Read, Access::Write, Access::Remap, Access::Completed})
        {
            std::vector<melonDS::u16> baseline, candidate;
            if (!Run(false, access, baseline, true, true, weights) ||
                !Run(true, access, candidate, true, true, weights) || baseline != candidate)
            {
                std::fprintf(stderr, "Same-bank feedback mismatch for weights %04x, access %d\n", weights, int(access));
                return 1;
            }
        }
    for (Access access : {Access::Read, Access::Write, Access::Remap, Access::Save, Access::Completed})
    {
        std::vector<melonDS::u16> baseline, candidate;
        if (!Run(false, access, baseline) || !Run(true, access, candidate) || baseline != candidate)
        {
            std::fprintf(stderr, "Guest Engine A capture mismatch on access %d (%zu/%zu words)\n",
                         int(access), baseline.size(), candidate.size());
            return 1;
        }
    }
    for (Access access : {Access::Read, Access::Completed, Access::AfterWrite, Access::AfterRemap,
                          Access::AfterSave, Access::AfterAlloc})
    {
        std::vector<melonDS::u16> baseline, candidate;
        if (!Run(false, access, baseline, true) || !Run(true, access, candidate, true) || baseline != candidate)
        {
            std::fprintf(stderr, "Shared 4x capture mismatch on access %d (%zu/%zu words)\n",
                         int(access), baseline.size(), candidate.size());
            return 1;
        }
    }
    std::puts("Shared 4x capture: ARM9 mid-capture read/write, all capture words and native LCDs exact");
    std::puts("Guest Engine A capture: ARM9 partial read/write, bank wrap, remap, save/load and completed capture exact");
    return 0;
}
