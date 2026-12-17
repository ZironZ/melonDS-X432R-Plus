// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "NativeCapturePresentation.h"
#include "LCDRouteShadow.h"

#include <algorithm>

namespace melonDS
{
void NativeCapturePresentation::Begin(u32 captureCnt, bool retainPrecision, bool preserveFeedback)
{
    const auto layout = DisplayCaptureLayout::Decode(captureCnt);
    auto& product = Banks[layout.Bank][layout.Start];
    const bool keepFeedback = preserveFeedback && product.FullPrecision && product.Size != 0;
    FeedbackValid = false;
    if (keepFeedback)
    {
        // Reuse the prior product as a read-only source while this capture
        // overwrites the same VRAM rows.
        FeedbackShadowEvent = product.ShadowEvent;
        FeedbackPixels.swap(product.Pixels);
        FeedbackLayout = {layout.Bank, layout.Start, product.Size};
    }
    InvalidateBlocks(layout.Bank, layout.BlockMask());
    FeedbackValid = keepFeedback;
    Active = nullptr;
    const auto sources = DisplayCaptureLayout::DecodeSources(captureCnt);
    const bool legacyAlternate = layout.Start == 0 && layout.Size == 3 &&
        !sources.Direct3D && sources.Mode == 0;
    if (retainPrecision || legacyAlternate)
    {
        Active = &product;
        Active->Size = layout.Size;
        auto* shadow = LCDRouteShadow::Current();
        Active->ShadowEvent = shadow ? shadow->authority.Producer(layout) : 0;
        ActiveControl = DisplayCaptureLayout::ProductControl(captureCnt);
        NextLine = 0;
        RetainPrecision = retainPrecision;
    }
}

void NativeCapturePresentation::RecordLine(u32 captureCnt, u32 line, const u32* alternate, const u32* source)
{
    const u32* pixels = alternate ? alternate : source;
    if (auto* dest = ReserveLine(captureCnt, line, alternate != nullptr, pixels != nullptr))
        std::copy_n(pixels, DisplayCaptureLayout::Decode(captureCnt).Width(), dest);
}

u32* NativeCapturePresentation::ReserveLine(u32 captureCnt, u32 line, bool alternate, bool sourceAvailable)
{
    const auto layout = DisplayCaptureLayout::Decode(captureCnt);
    if (!Active || DisplayCaptureLayout::ProductControl(captureCnt) != ActiveControl || line != NextLine ||
        line >= layout.Height())
    {
        // Register changes can write a different destination without AllocCapture.
        InvalidateBlocks(layout.Bank, 1u << (layout.RowAddress(line) / DisplayCaptureLayout::BlockBytes));
        Active = nullptr;
        FeedbackValid = false;
        return nullptr;
    }

    ++NextLine;
    if (!alternate && !(RetainPrecision && sourceAvailable))
    {
        RetainPrecision = false;
        return nullptr;
    }

    // A slot can be reused with a larger capture layout.
    if (!Active->Pixels)
        Active->Pixels.reset(new u32[Width * Height]);

    Active->AlternateRows.set(line, alternate);
    return Active->Pixels.get() + line * Width;
}

void NativeCapturePresentation::Finish(u32 captureCnt)
{
    const auto layout = DisplayCaptureLayout::Decode(captureCnt);
    if (Active && DisplayCaptureLayout::ProductControl(captureCnt) == ActiveControl && NextLine == layout.Height())
    {
        Active->FullPrecision = RetainPrecision;
        if (RetainPrecision)
            PrecisionProducts |= 1u << (layout.Bank * 4 + layout.Start);
        Active->Complete = Active->FullPrecision || Active->AlternateRows.any();
    }
    Active = nullptr;
    FeedbackValid = false;
}

void NativeCapturePresentation::Invalidate(u32 bank)
{
    InvalidateBlocks(bank, 0xF);
}

void NativeCapturePresentation::InvalidateBlocks(u32 bank, u32 mask)
{
    if (FeedbackValid && bank == FeedbackLayout.Bank && (mask & FeedbackLayout.BlockMask()))
        FeedbackValid = false;
    for (u32 start = 0; start < 4; ++start)
    {
        auto& product = Banks[bank][start];
        if (!(DisplayCaptureLayout{bank, start, product.Size}.BlockMask() & mask))
            continue;
        product.Complete = false;
        product.FullPrecision = false;
        PrecisionProducts &= ~(1u << (bank * 4 + start));
        product.AlternateRows.reset();
        if (Active == &product)
            Active = nullptr;
    }
}

void NativeCapturePresentation::Reset()
{
    for (u32 bank = 0; bank < Banks.size(); ++bank)
        Invalidate(bank);
    CopiedCaptures.Reset();
}

void NativeCapturePresentation::RetainCopy(u32 bank, u32 ramAddress, const u8* bytes)
{
    const auto* capture = FindRow(bank, 0, true);
    if (!capture || !CaptureCopyTracker::IsOpaque(bytes))
        return;

    const auto slot = CopiedCaptures.Store(ramAddress, bytes);
    auto& pixels = CopiedPixels[slot];
    if (!pixels)
        pixels.reset(new u32[Width * Height]);
    std::copy_n(capture, Width * Height, pixels.get());
}

const u32* NativeCapturePresentation::FindCopiedRow(u32 address, const u8* bytes, u32 line) const
{
    const auto row = CopiedCaptures.Match(address, bytes);
    return row && row->Y == line ? CopiedPixels[row->Slot].get() + line * Width : nullptr;
}

const u32* NativeCapturePresentation::FindRow(u32 bank, u32 line, bool fullPrecision) const
{
    if (bank >= Banks.size() || line >= Height)
        return nullptr;
    const auto& product = Banks[bank][0];
    return product.Complete && product.Size == 3 &&
        (fullPrecision ? product.FullPrecision : product.AlternateRows.test(line))
        ? product.Pixels.get() + line * Width : nullptr;
}

bool NativeCapturePresentation::NeedsPrecision(u32 control, u32 line) const
{
    return Active && RetainPrecision && NextLine == line && DisplayCaptureLayout::ProductControl(control) == ActiveControl;
}

const u32* NativeCapturePresentation::DisplayRow(VRAMDisplayRow row, int capture, bool feedback) const
{
    if (feedback)
    {
        if (FeedbackValid)
            if (const auto y = row.ImageRow(FeedbackLayout))
                return FeedbackPixels.get() + *y * Width;
    }
    else if (capture >= 0 && capture < 16)
    {
        const u32 bank = u32(capture) >> 2, start = u32(capture) & 3;
        const auto& product = Banks[bank][start];
        if (product.FullPrecision)
            if (const auto y = row.ImageRow({bank, start, product.Size}))
                return product.Pixels.get() + *y * Width;
    }
    return nullptr;
}

const u32* NativeCapturePresentation::FindFeedbackBlock(u32 bank, u32 physicalBlock) const
{
    if (!FeedbackValid || bank != FeedbackLayout.Bank || !(FeedbackLayout.BlockMask() & (1u << physicalBlock)))
        return nullptr;
    const u32 blockOffset = (physicalBlock - FeedbackLayout.Start) & 3;
    return FeedbackPixels.get() + blockOffset * (DisplayCaptureLayout::BlockBytes / sizeof(u16));
}

const u32* NativeCapturePresentation::FindBlock(u32 captureBlock, u32 physicalBlock, u32 width) const
{
    if (captureBlock >= 16 || physicalBlock >= 4)
        return nullptr;
    const auto& product = Banks[captureBlock >> 2][captureBlock & 3];
    const DisplayCaptureLayout layout {captureBlock >> 2, captureBlock & 3, product.Size};
    if (!product.FullPrecision || width != layout.Width() || !(layout.BlockMask() & (1u << physicalBlock)))
        return nullptr;
    const u32 blockOffset = (physicalBlock - layout.Start) & 3;
    return product.Pixels.get() + blockOffset * (DisplayCaptureLayout::BlockBytes / sizeof(u16));
}

}
