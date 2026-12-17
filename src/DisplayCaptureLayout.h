// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "types.h"

namespace melonDS
{

// Values are also used in the GL epoch invalidation diagnostics.
enum class CaptureSync : u32 { Read, BeforeWrite, Reallocate, Bulk };

struct DisplayCaptureLayout
{
    static constexpr u32 BlockBytes = 0x8000;
    static constexpr u32 BankBytes = BlockBytes * 4;

    u32 Bank;
    u32 Start;
    u32 Size;

    static constexpr DisplayCaptureLayout Decode(u32 control)
    {
        return {(control >> 16) & 3, (control >> 18) & 3, (control >> 20) & 3};
    }

    static constexpr u32 SourceBOffset(u32 control, u32 dispCnt)
    {
        return ((dispCnt >> 16) & 3) == 2 ? 0 : (control >> 26) & 3;
    }

    static constexpr u32 ProductControl(u32 control)
    {
        constexpr u32 product = (0x3Fu << 16) | (1u << 24) | (3u << 29);
        constexpr u32 feedback = (7u << 25) | (0x1Fu << 8) | 0x1Fu;
        return control & (product | (((control >> 29) & 3) ? feedback : 0));
    }

    struct Sources
    {
        u32 Mode, EVA, EVB;
        bool Direct3D, FIFO;

        // Selecting a source for hardware reads and contributing to the
        // result are distinct. In particular a zero factor does not cancel
        // a FIFO access. Both 2 and 3 select blending.
        constexpr bool ReadsA() const { return Mode != 1; }
        constexpr bool ReadsB() const { return Mode != 0; }
        constexpr bool UsesA() const { return Mode == 0 || (Mode >= 2 && EVA); }
        constexpr bool UsesB() const { return Mode == 1 || (Mode >= 2 && EVB); }
        constexpr bool Mixed() const { return UsesA() && UsesB(); }
        // Blends discard RGB under zero alpha. Only an opaque Engine A
        // scene can substitute for the complete, unattenuated composition.
        constexpr bool FullSceneA() const
        {
            return !Direct3D && (Mode == 0 || (Mode >= 2 && EVA == 16 && !EVB));
        }
    };

    static constexpr Sources DecodeSources(u32 control)
    {
        const auto coefficient = [](u32 value) { return (value & 31) < 16 ? value & 31 : 16u; };
        return {(control >> 29) & 3, coefficient(control), coefficient(control >> 8),
                bool(control & (1u << 24)), bool(control & (1u << 25))};
    }

    static constexpr bool BlendsBothSources(u32 control)
    {
        return DecodeSources(control).Mixed();
    }

    // A-only still includes attenuated blends. The reader must apply EVA.
    static constexpr bool IsFullSourceAOnly(u32 control)
    {
        const auto sources = DecodeSources(control);
        return Decode(control).Size == 3 && sources.UsesA() && !sources.UsesB();
    }

    // A full-size composited image may be attenuated or start partway
    // through a bank. It is not necessarily a complete LCD replacement.
    static constexpr bool IsFullCompositeAOnly(u32 control)
    {
        return !DecodeSources(control).Direct3D && IsFullSourceAOnly(control);
    }

    static constexpr bool IsFullSceneA(u32 control)
    {
        const auto layout = Decode(control);
        return !layout.Start && layout.Size == 3 && DecodeSources(control).FullSceneA();
    }

    // Matching full-width rows let scanout and source B consume the old VRAM
    // row before its replacement. With disjoint banks only the full-A shortcut
    // is supported, since it has no dependency on source B.
    static constexpr bool CanCaptureBehindVRAM(u32 control, u32 display)
    {
        const auto layout = Decode(control);
        const auto sources = DecodeSources(control);
        return ((display >> 16) & 3) == 2 && layout.Width() == 256 &&
               (((display >> 18) & 3) != layout.Bank || layout.Start == 0) &&
               !sources.Direct3D && sources.Mode >= 2 &&
               (sources.FullSceneA() ||
                (((display >> 18) & 3) == layout.Bank && layout.Start == 0 && !sources.FIFO));
    }

    static constexpr u32 SourceBRowAddress(u32 control, u32 dispCnt, u32 line)
    {
        return (SourceBOffset(control, dispCnt) * BlockBytes + line * 512) & (BankBytes - 1);
    }

    constexpr u32 Width() const { return Size ? 256 : 128; }
    constexpr u32 Height() const { return Size ? 64 * Size : 128; }
    constexpr u32 Blocks() const { return Size ? Size : 1; }
    constexpr u32 BlockMask() const
    {
        const u32 shifted = ((1u << Blocks()) - 1) << Start;
        return (shifted | (shifted >> 4)) & 0xF;
    }

    constexpr u32 ByteOffset(u32 address) const
    {
        return (address - Start * BlockBytes) & (BankBytes - 1);
    }

    constexpr u32 RowAddress(u32 row) const
    {
        return (Start * BlockBytes + row * Width() * sizeof(u16)) & (BankBytes - 1);
    }
};

}
