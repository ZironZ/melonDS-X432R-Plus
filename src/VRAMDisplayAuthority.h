// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include "DisplayCaptureLayout.h"

namespace melonDS
{
class GPU;

// Evidence for a single reader: one 512-byte Engine A LCDC display row.
// Origin is the producer's physical bank/row, independent of its current address.
class VRAMDisplayAuthority
{
public:
    enum class State : u8 { Unknown, Capture, GuestWrite, Unmapped, Partial };
    struct Row
    {
        u32 event = 0;
        s16 origin = 0;
        State state = State::Unknown;
        bool operator==(const Row& b) const { return event == b.event && origin == b.origin && state == b.state; }
        Row RelativeTo(unsigned y) const
        {
            Row value = *this;
            if (event) value.origin -= s16(y);
            return value;
        }
    };
    static constexpr unsigned RowBytes = 512;
    static Row ProductRow(u32 event, u32 bank, u32 row)
    {
        return event && bank < 4 && row < 256 ? Row{event, s16(bank * 256 + row), State::Capture} : Row{};
    }
    void Reset();
    void Begin(u32 control);
    u32 Producer(DisplayCaptureLayout layout) const;
    void CaptureWrite(u32 control, u32 vcount, u32 lcdcMask);
    void GuestWrite(u32 bank, u32 offset, u32 bytes);
    Row Read(u32 bank, u32 row, u32 lcdcMask) const;
    void BeginCopy(unsigned channel, const GPU& gpu, u32 src, u32 dst, u32 units, u32 unitBytes);
    void EndCopy(unsigned channel, const GPU& gpu, u32 src, u32 dst, u32 bytes);
private:
    struct Cell { Row identity; u64 writes = 0; };
    struct Copy
    {
        Row identity;
        u64 mapping = 0, sourceWrites = 0, destinationWrites = 0;
        u32 src = 0, dst = 0, units = 0;
    };
    std::array<std::array<Cell,256>,4> cells {};
    std::array<Copy,4> copies {};
    u32 active = 0, activeControl = 0, nextLine = 0;
};
}
