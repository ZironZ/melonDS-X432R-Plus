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

#include "NDS.h"
#include "GPU_Soft.h"
#include "LCDRouteShadow.h"
#include "GPU_ColorOp.h"
#include "NativeCapturePresentation.h"

namespace melonDS
{
namespace
{

constexpr u32 SubBGCaptureBank = 2;
constexpr u32 SubOBJCaptureBank = 3;

}

SoftRenderer::SoftRenderer(melonDS::NDS& nds)
    : SoftRenderer(nds, false)
{
}

SoftRenderer::SoftRenderer(melonDS::NDS& nds, bool matchOpenGLAffineSampling)
    : Renderer(nds.GPU)
    , CapturePresentation(matchOpenGLAffineSampling ? std::make_unique<NativeCapturePresentation>() : nullptr)
{
    const size_t len = 256 * 192;
    Framebuffer[0][0] = new u32[len];
    Framebuffer[0][1] = new u32[len];
    Framebuffer[1][0] = new u32[len];
    Framebuffer[1][1] = new u32[len];
    BackBuffer = 0;

    using AffineSampling = SoftRenderer2D::AffineSampling;
    Rend2D_A = std::make_unique<SoftRenderer2D>(GPU.GPU2D_A, *this, matchOpenGLAffineSampling
        ? AffineSampling::PixelCentersWithNativeCapture : AffineSampling::Native);
    Rend2D_B = std::make_unique<SoftRenderer2D>(GPU.GPU2D_B, *this, matchOpenGLAffineSampling
        ? AffineSampling::PixelCenters : AffineSampling::Native);
    Rend3D = std::make_unique<SoftRenderer3D>(GPU.GPU3D, *this);
}

SoftRenderer::~SoftRenderer()
{
    delete[] Framebuffer[0][0];
    delete[] Framebuffer[0][1];
    delete[] Framebuffer[1][0];
    delete[] Framebuffer[1][1];
}

void SoftRenderer::Reset()
{
    ResetCapturePresentation();
    const size_t len = 256 * 192 * sizeof(u32);
    memset(Framebuffer[0][0], 0, len);
    memset(Framebuffer[0][1], 0, len);
    memset(Framebuffer[1][0], 0, len);
    memset(Framebuffer[1][1], 0, len);

    Rend2D_A->Reset();
    Rend2D_B->Reset();
    Rend3D->Reset();
}

void SoftRenderer::Stop()
{
    // clear framebuffers to black
    const size_t len = 256 * 192 * sizeof(u32);
    memset(Framebuffer[0][0], 0, len);
    memset(Framebuffer[0][1], 0, len);
    memset(Framebuffer[1][0], 0, len);
    memset(Framebuffer[1][1], 0, len);
}


void SoftRenderer::PreSavestate()
{
    auto rend3d = dynamic_cast<SoftRenderer3D*>(Rend3D.get());
    if (rend3d->IsThreaded())
        rend3d->SetupRenderThread();
}

void SoftRenderer::PostSavestate(SavestateBoundary boundary)
{
    auto rend3d = static_cast<SoftRenderer3D*>(Rend3D.get());
    if (boundary == SavestateBoundary::Load)
    {
        ResetCapturePresentation();
        // Rebuild the row-zero OBJ buffer prefetched during HBlank 262.
        if (GPU.VCount == 262) DrawSprites(0);
        // Refresh the texture and palette mirrors before either rasterizer consumes them.
        rend3d->RenderFrame();
    }
    else if (rend3d->IsThreaded())
        rend3d->ResumeRenderThreadAfterStateIO(boundary == SavestateBoundary::Save);
}


void SoftRenderer::SetRenderSettings(RendererSettings& settings)
{
    auto rend3d = dynamic_cast<SoftRenderer3D*>(Rend3D.get());
    rend3d->SetThreaded(settings.Threaded);
}


const u32* SoftRenderer::FindCapturePrecisionB(u32 bank, u32 address, bool feedback) const
{
    if (!CapturePresentation) return nullptr;
    constexpr u32 blockBytes = DisplayCaptureLayout::BlockBytes;
    const u32 index = address / blockBytes;
    const auto* block = feedback ? CapturePresentation->FindFeedbackBlock(bank, index) : nullptr;
    if (!block)
        block = CapturePresentation->FindBlock(GPU.GetCaptureBlock_LCDC((bank << 17) + address), index, 256);
    return block ? block + (address % blockBytes) / sizeof(u16) : nullptr;
}

void SoftRenderer::DrawScanline(u32 line)
{
    u32 *dstA, *dstB;
    u32 dstoffset = 256 * line;
    if (GPU.ScreenSwap)
    {
        dstA = &Framebuffer[BackBuffer][0][dstoffset];
        dstB = &Framebuffer[BackBuffer][1][dstoffset];
    }
    else
    {
        dstA = &Framebuffer[BackBuffer][1][dstoffset];
        dstB = &Framebuffer[BackBuffer][0][dstoffset];
    }

    if (auto* shadow = LCDRouteShadow::Current())
    {
        using S = LCDRouteShadow;
        const unsigned main = dstA == &Framebuffer[BackBuffer][0][dstoffset] ? 0 : 1;
        for (unsigned engine = 0; engine < 2; ++engine)
        {
            const auto& regs = engine ? GPU.GPU2D_B : GPU.GPU2D_A;
            const auto mode = (regs.DispCnt >> 16) & (engine ? 1u : 3u);
            const auto source = !GPU.ScreensEnabled ? S::Source::Off :
                GPU.VCount >= 192 ? S::Source::White : S::DisplayMode(mode);
            const auto state = engine ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
            const u16 brightness = source == S::Source::Off || source == S::Source::White ? 0 :
                S::BrightnessValue(state >> 14, state & 31);
            const u8 bank = source == S::Source::VRAM ? u8((regs.DispCnt >> 18) & 3) : S::Unknown;
            shadow->Select(S::Phase::Native, main ^ engine, line, line + 1,
                           {source, brightness ? S::Brightness::Physical : S::Brightness::None, u8(engine), bank, brightness});
        }
    }
    // The physical destination and emulated VCOUNT can diverge.
    line = GPU.VCount;
    if (line < 192)
    {
        Output3D = Rend3D->GetLine(line);
        MainDisplayLine = Output2D[0];
        Rend2D_A->DrawScanline(line);
        Rend2D_B->DrawScanline(line);
        DrawScanlineA(line, dstA);
        DrawScanlineB(line, dstB);

        if (GPU.CaptureEnable)
            DoCapture(line);
    }
    else
    {
        // if scanlines outside VCOUNT range 0..191 were to be visible, fill them white
        // this may happen if VCOUNT is written to during active display
        // the actual hardware behavior depends on the screen model, and suggests that
        // no video signal is output for such scanlines

        for (int i = 0; i < 256; i++)
        {
            dstA[i] = 0x3F3F3F;
            dstB[i] = 0x3F3F3F;
        }
    }

    if (GPU.ScreensEnabled)
    {
        // expand the color from 6-bit to 8-bit
        ExpandColor(dstA);
        ExpandColor(dstB);
    }
    else
    {
        // if the screens are disabled: fill the framebuffer black
        for (int i = 0; i < 256; i++)
        {
            dstA[i] = 0xFF000000;
            dstB[i] = 0xFF000000;
        }
    }
}

void SoftRenderer::PrepareEngineALayerOperands(u32 y, EngineAPresentationLine& line, DisplayCaptureLayerPixel* pixels)
{
    static_cast<SoftRenderer2D&>(*Rend2D_A).PrepareEngineALayerOperands(y, line, pixels);
}

const DisplayCaptureCompositionPixel* SoftRenderer::GetEngineACompositionLine() const
{
    const auto& engine = static_cast<const SoftRenderer2D&>(*Rend2D_A);
    return engine.Capture3DCompositionReady ? engine.Capture3DComposition.data() : nullptr;
}

void SoftRenderer::SetCaptureLayers(u32 engine, DisplayCaptureLayerPixel* pixels, bool unwindowed,
                                    std::array<const AffineTileBounds*, 2> affineBounds)
{
    auto& renderer = static_cast<SoftRenderer2D&>(engine ? *Rend2D_B : *Rend2D_A);
    renderer.CaptureLayers = pixels;
    renderer.AffineBounds = affineBounds;
    renderer.CaptureUnwindowedLayers = pixels && unwindowed;
}

void SoftRenderer::DrawSprites(u32 line)
{
    Rend2D_A->DrawSprites(line);
    Rend2D_B->DrawSprites(line);
}

void SoftRenderer::DrawScanlineA(u32 line, u32* dst)
{
    u32 dispcnt = GPU.GPU2D_A.DispCnt;
    switch ((dispcnt >> 16) & 0x3)
    {
    case 0: // screen off
        {
            for (int i = 0; i < 256; i++)
                dst[i] = 0x3F3F3F;
        }
        return;

    case 1: // regular display
        {
            for (int i = 0; i < 256; i+=2)
                *(u64*)&dst[i] = *(const u64*)&MainDisplayLine[i];
        }
        break;

    case 2: // VRAM display
        {
            const auto row = VRAMDisplayRow::Request(dispcnt, GPU.VRAMMap_LCDC, line);
            const u32 vrambank = row.Bank;
            if (row.Mapped)
            {
                u16* vram = (u16*)GPU.VRAM[vrambank];
                vram += row.Address / sizeof(u16);

                if (CapturePresentationFullPrecision)
                {
                    const auto layout = GPU.GetVRAMDisplayCapture(row);
                    const int capture = layout ? int(layout->Bank * 4 + layout->Start) : -1;
                    const auto* block = CapturePresentation->DisplayRow(row, capture, false);
                    const bool feedback = !block;
                    if (!block && GPU.CaptureEnable && CapturePresentation->NeedsPrecision(GPU.CaptureCnt, line))
                    {
                        const auto layout = DisplayCaptureLayout::Decode(GPU.CaptureCnt);
                        if (layout.Bank == vrambank && layout.RowAddress(line) == row.Address)
                            block = CapturePresentation->DisplayRow(row, capture, true);
                    }
                    if (block)
                    {
                        if (auto* shadow = LCDRouteShadow::Current(); shadow && GPU.ScreensEnabled)
                        {
                            using S = LCDRouteShadow;
                            const unsigned lcd = GPU.ScreenSwap ? 0 : 1;
                            const auto y = unsigned(dst - Framebuffer[BackBuffer][lcd]) / 256;
                            auto selected = shadow->Observed(S::Phase::Native, lcd, y);
                            selected.source = S::Source::Capture;
                            selected.replacement = S::Replacement::PrecisionBlock;
                            selected.capture = VRAMDisplayAuthority::ProductRow(
                                CapturePresentation->BlockShadowEvent(capture, feedback), vrambank, line).RelativeTo(y);
                            shadow->Select(S::Phase::Native, lcd, y, y + 1, selected);
                        }
                        std::memcpy(dst, block, 256 * sizeof(u32));
                        break;
                    }
                }

                for (int i = 0; i < 256; i++)
                {
                    u16 color = vram[i];
                    u8 r = (color & 0x001F) << 1;
                    u8 g = (color & 0x03E0) >> 4;
                    u8 b = (color & 0x7C00) >> 9;

                    dst[i] = r | (g << 8) | (b << 16);
                }
            }
            else
            {
                for (int i = 0; i < 256; i++)
                    dst[i] = 0;
            }
        }
        break;

    case 3: // FIFO display
        {
            for (int i = 0; i < 256; i++)
            {
                u16 color = GPU.DispFIFOBuffer[i];
                u8 r = (color & 0x001F) << 1;
                u8 g = (color & 0x03E0) >> 4;
                u8 b = (color & 0x7C00) >> 9;

                dst[i] = r | (g << 8) | (b << 16);
            }
        }
        break;
    }

    ApplyMasterBrightness(GPU.MasterBrightnessA, dst);
}

void SoftRenderer::DrawScanlineB(u32 line, u32* dst)
{
    u32 dispcnt = GPU.GPU2D_B.DispCnt;
    switch ((dispcnt >> 16) & 0x1)
    {
    case 0: // screen off
        {
            for (int i = 0; i < 256; i++)
                dst[i] = 0xFF3F3F3F;
        }
        return;

    case 1: // regular display
        {
            for (int i = 0; i < 256; i+=2)
                *(u64*)&dst[i] = *(u64*)&Output2D[1][i];
        }
        break;
    }

    ApplyMasterBrightness(GPU.MasterBrightnessB, dst);
}

void SoftRenderer::AllocCapture(u32 bank, u32, u32)
{
    if (!CapturePresentation)
        return;
    if (bank == SubBGCaptureBank || CapturePresentationFullPrecision)
    {
        const u32 control = GPU.CaptureCnt;
        const auto sources = DisplayCaptureLayout::DecodeSources(control);
        const u32 dispCnt = GPU.GPU2D_A.DispCnt;
        const bool readsVRAM = !sources.FIFO && sources.UsesB();
        const auto layout = DisplayCaptureLayout::Decode(control);
        const bool sameBank = ((dispCnt >> 18) & 3) == bank;
        const bool captureReadsDestination = readsVRAM &&
            DisplayCaptureLayout::SourceBOffset(control, dispCnt) == layout.Start;
        // VRAM display reads each row before DoCapture overwrites it. Preserve
        // the completed presentation pixels even when capture uses only source A.
        const bool lcdReadsDestination = ((dispCnt >> 16) & 3) == 2 &&
            layout.Start == 0 && layout.Width() == 256;
        const bool preserve = CapturePresentationFullPrecision && sameBank &&
            (captureReadsDestination || lcdReadsDestination);
        CapturePresentation->Begin(control, CapturePresentationFullPrecision, preserve);
    }
    else
        CapturePresentation->Invalidate(bank);
}

void SoftRenderer::VBlank()
{
    if (CapturePresentation)
        CapturePresentation->Finish(GPU.CaptureCnt);
}

void SoftRenderer::SyncVRAMCapture(u32 bank, u32 start, u32 size, bool, bool invalidate, CaptureSync)
{
    if (CapturePresentation && invalidate)
        CapturePresentation->InvalidateBlocks(bank, DisplayCaptureLayout{bank, start, size}.BlockMask());
}

void SoftRenderer::NotifyVRAMWrite(u32 bank, u32 offset, u32 bytes, bool)
{
    if (!CapturePresentation || bank >= 4 || !bytes)
        return;
    constexpr u32 blockBytes = DisplayCaptureLayout::BlockBytes;
    const u32 first = offset / blockBytes;
    const u32 last = (offset + bytes - 1) / blockBytes;
    u32 mask = 0;
    for (u32 block = first; block <= last; ++block)
        mask |= 1u << (block & 3);
    CapturePresentation->InvalidateBlocks(bank, mask);
}

void SoftRenderer::NotifyCaptureBankMapping(u32 bank, u8 cnt)
{
    if (!CapturePresentation)
        return;
    CapturePresentation->InvalidateCopiedVRAMLinks();
    const u8 mode = cnt & 7;
    // C and D can be exposed to ARM7, which bypasses the 2D VRAM write hooks.
    if ((bank == SubBGCaptureBank || bank == SubOBJCaptureBank) &&
        (cnt & 0x80) && mode == 2)
        CapturePresentation->Invalidate(bank);
}

void SoftRenderer::NotifyDMA9Copy(u32 source, u32 destination, u32 bytes)
{
    if (!CapturePresentation)
        return;
    const auto copy = GPU.ObserveCaptureCopy(CapturePresentation->CopyTracker(), source, destination, bytes);
    if (CapturePresentationFullPrecision && copy)
        CapturePresentation->RetainCopy(copy->Bank, copy->RAMOffset, copy->Data);
}

void SoftRenderer::ResetCapturePresentation()
{
    if (CapturePresentation)
        CapturePresentation->Reset();
}

const u32* SoftRenderer::FindSubCapturePresentationLine(u32 line, bool fullPrecision)
{
    // The native alternate has an identity-mapped 256x192 consumer in sub BG VRAM.
    constexpr u32 visiblePages = NativeCapturePresentation::VRAMBytes / 0x4000;
    constexpr u32 bankMask = 1u << SubBGCaptureBank;
    constexpr int captureBlock = SubBGCaptureBank << 2;
    const auto& mapping = GPU.VRAMMap_BBG;
    if (!CapturePresentation || mapping[0] != bankMask)
        return nullptr;

    const u32* row = CapturePresentation->FindRow(SubBGCaptureBank, line, fullPrecision);
    if (!row)
        return nullptr;

    int captureInfo[8];
    GPU.GetCaptureInfo_BBG(captureInfo);
    for (u32 page = 0; page < visiblePages; ++page)
    {
        if (mapping[page] != bankMask || captureInfo[page] != captureBlock)
            return nullptr;
    }

    return row;
}

void SoftRenderer::DoCapture(u32 line)
{
    u32 captureCnt = GPU.CaptureCnt;

    const auto layout = DisplayCaptureLayout::Decode(captureCnt);
    const u32 width = layout.Width();
    const u32 height = layout.Height();

    if (line >= height)
        return;

    const u32 dstvram = layout.Bank;
    if (!(GPU.VRAMMap_LCDC & (1<<dstvram)))
        return;

    u16* dst = (u16*)GPU.VRAM[dstvram];
    const u32 dstaddr = layout.RowAddress(line) / sizeof(u16);
    dst += dstaddr;

    const auto sources = DisplayCaptureLayout::DecodeSources(captureCnt);
    const u32* srcA = sources.Direct3D ? Output3D : Output2D[0];
    const u32 mode = sources.Mode;
    const u32 eva = sources.EVA, evb = sources.EVB;
    const u32 dispCnt = GPU.GPU2D_A.DispCnt;
    const u32 srcBank = (dispCnt >> 18) & 3;
    const u32 srcAddress = DisplayCaptureLayout::SourceBRowAddress(captureCnt, dispCnt, line);
    const u16* srcB = nullptr;
    if (sources.ReadsB())
    {
        if (sources.FIFO)
            srcB = GPU.DispFIFOBuffer;
        else if (GPU.VRAMMap_LCDC & (1u << srcBank))
            srcB = reinterpret_cast<const u16*>(GPU.VRAM[srcBank] + srcAddress);
    }

    const u32* displaySourceA = sources.Direct3D ? srcA : MainDisplayLine;
    alignas(8) u32 composedCapture[256];
    const u32* presentation = displaySourceA;
    if (sources.ReadsB() && CapturePresentation && CapturePresentation->NeedsPrecision(captureCnt, line))
    {
        const u32* retainedB = nullptr;
        if (srcB && !sources.FIFO && sources.UsesB())
        {
            retainedB = FindCapturePrecisionB(srcBank, srcAddress,
                srcBank == dstvram && srcAddress == layout.RowAddress(line));
        }
        for (u32 x = 0; x < width; ++x)
        {
            const u16 b = retainedB ? PackCaptureColor(retainedB[x]) : srcB ? srcB[x] : 0;
            if (mode == 1)
                composedCapture[x] = retainedB ? retainedB[x] : UnpackCaptureColor(b);
            else
                composedCapture[x] = UnpackCaptureColor(BlendCaptureColor(PackCaptureColor(displaySourceA[x]), b, eva, evb));
        }
        presentation = composedCapture;
    }

    if (ObserveCaptureLines)
    {
        const u32 lcdcAddress = srcB && !sources.FIFO
            ? srcBank * DisplayCaptureLayout::BankBytes + srcAddress : NoCaptureAddress;
        ObserveCaptureLine({captureCnt, line, displaySourceA, srcB, GetEngineACompositionLine(), lcdcAddress});
    }

    static_assert(VRAMDirtyGranularity == 512);
    GPU.VRAMDirty[dstvram][(dstaddr * 2) / VRAMDirtyGranularity] = true;

    switch (mode)
    {
    case 0:
        for (u32 i = 0; i < width; ++i)
            dst[i] = PackCaptureColor(srcA[i]);
        break;
    case 1:
        if (srcB)
            for (u32 i = 0; i < width; ++i)
                dst[i] = srcB[i];
        else
            std::fill_n(dst, width, 0);
        break;
    default:
        for (u32 i = 0; i < width; ++i)
            dst[i] = BlendCaptureColor(PackCaptureColor(srcA[i]), srcB ? srcB[i] : 0, eva, evb);
        break;
    }
    if (CapturePresentation)
    {
        // The presentation product can retain six-bit color and centered sampling.
        // VRAM always receives the RGB555 result above.
        const bool alternate = mode == 0 && !sources.Direct3D && MainDisplayLine != Output2D[0];
        CapturePresentation->RecordLine(captureCnt, line, alternate ? MainDisplayLine : nullptr,
                                        mode == 0 || presentation == composedCapture ? presentation : nullptr);
    }
}

void SoftRenderer::ApplyMasterBrightness(u16 regval, u32* dst)
{
    u16 mode = regval >> 14;
    if (mode == 1)
    {
        // up
        u32 factor = regval & 0x1F;
        if (factor > 16) factor = 16;

        for (int i = 0; i < 256; i++)
            dst[i] = ColorBrightnessUp(dst[i], factor, 0x0);
    }
    else if (mode == 2)
    {
        // down
        u32 factor = regval & 0x1F;
        if (factor > 16) factor = 16;

        for (int i = 0; i < 256; i++)
            dst[i] = ColorBrightnessDown(dst[i], factor, 0xF);
    }
}

void SoftRenderer::ExpandColor(u32* dst)
{
    // convert to 32-bit BGRA
    // note: 32-bit RGBA would be more straightforward, but
    // BGRA seems to be more compatible (Direct2D soft, cairo...)
    for (int i = 0; i < 256; i+=2)
    {
        u64 c = *(u64*)&dst[i];

        u64 r = (c << 18) & 0xFC000000FC0000;
        u64 g = (c << 2) & 0xFC000000FC00;
        u64 b = (c >> 14) & 0xFC000000FC;
        c = r | g | b;

        *(u64*)&dst[i] = c | ((c & 0x00C0C0C000C0C0C0) >> 6) | 0xFF000000FF000000;
    }
}


bool SoftRenderer::GetFramebuffers(void** top, void** bottom)
{
    *top = Framebuffer[BackBuffer ^ 1][0];
    *bottom = Framebuffer[BackBuffer ^ 1][1];
    return true;
}

}
