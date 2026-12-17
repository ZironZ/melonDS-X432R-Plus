// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <optional>
#include "DisplayCaptureLayout.h"

namespace melonDS
{

// Engine A reads 256 consecutive guest words. A 128-wide capture can
// supply those words but cannot replace this row as an enhanced image.
struct VRAMDisplayRow
{
    u32 Bank;
    u32 Address;
    bool Mapped;

    static constexpr VRAMDisplayRow Request(u32 display, u32 mapping, u32 line)
    {
        const u32 bank = (display >> 18) & 3;
        return {bank, line * 512, line < 192 && (mapping & (1u << bank)) != 0};
    }

    constexpr std::optional<u32> WordOffset(DisplayCaptureLayout layout) const
    {
        if (!Mapped || Bank != layout.Bank) return {};
        const u32 offset = layout.ByteOffset(Address) / sizeof(u16);
        if (offset + 256 > layout.Width() * layout.Height()) return {};
        return offset;
    }

    constexpr std::optional<u32> ImageRow(DisplayCaptureLayout layout) const
    {
        if (layout.Width() != 256) return {};
        if (const auto offset = WordOffset(layout)) return *offset / 256;
        return {};
    }
};

}
