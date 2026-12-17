// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef NATIVE_CAPTURE_PRESENTATION_H
#define NATIVE_CAPTURE_PRESENTATION_H

#include <array>
#include <bitset>
#include <memory>

#include "CaptureCopyTracker.h"
#include "VRAMDisplayRow.h"

namespace melonDS
{

// Presentation-only rows associated with a completed native display capture.
class NativeCapturePresentation
{
public:
    static constexpr u32 Width = 256;
    static constexpr u32 Height = 192;
    static constexpr u32 VRAMBytes = Width * Height * sizeof(u16);

    void Begin(u32 captureCnt, bool retainPrecision = false, bool preserveFeedback = false);
    void RecordLine(u32 captureCnt, u32 line, const u32* alternate, const u32* source = nullptr);
    void Finish(u32 captureCnt);
    void Invalidate(u32 bank);
    void InvalidateBlocks(u32 bank, u32 mask);
    void Reset();

    // Rows use the 2D compositor's RGB6 channel layout, with opacity in the high byte.
    const u32* FindRow(u32 bank, u32 line, bool fullPrecision = false) const;
    CaptureCopyTracker& CopyTracker() { return CopiedCaptures; }
    void RetainCopy(u32 bank, u32 ramAddress, const u8* bytes);
    void InvalidateCopiedVRAMLinks() { CopiedCaptures.InvalidateVRAMLinks(); }
    bool HasCopiedVRAMLinks() const { return CopiedCaptures.HasVRAMLinks(); }
    const u32* FindCopiedRow(u32 address, const u8* bytes, u32 line) const;

    const u32* DisplayRow(VRAMDisplayRow row, int capture, bool feedback) const;
    bool NeedsPrecision(u32 control, u32 line) const;
    const u32* FindFeedbackBlock(u32 bank, u32 physicalBlock) const;
    bool HasPrecision() const { return PrecisionProducts != 0; }
    u32 BlockShadowEvent(u32 captureBlock, bool feedback) const
    {
        return feedback ? FeedbackShadowEvent : (captureBlock < 16 ? Banks[captureBlock >> 2][captureBlock & 3].ShadowEvent : 0);
    }
    const u32* FindBlock(u32 captureBlock, u32 physicalBlock, u32 width) const;

private:
    u32* ReserveLine(u32 captureCnt, u32 line, bool alternate, bool sourceAvailable);
    struct Product
    {
        std::unique_ptr<u32[]> Pixels;
        std::bitset<Height> AlternateRows;
        u32 Size = 0, ShadowEvent = 0;
        bool Complete = false;
        bool FullPrecision = false;
    };

    std::array<std::array<Product, 4>, 4> Banks;
    CaptureCopyTracker CopiedCaptures;
    std::array<std::unique_ptr<u32[]>, CaptureCopyTracker::Capacity> CopiedPixels;
    std::unique_ptr<u32[]> FeedbackPixels;
    DisplayCaptureLayout FeedbackLayout {};
    bool FeedbackValid = false;
    u32 FeedbackShadowEvent = 0;
    u16 PrecisionProducts = 0;
    u32 ActiveControl = 0;
    Product* Active = nullptr;
    u32 NextLine = 0;
    bool RetainPrecision = false;
};

}

#endif
