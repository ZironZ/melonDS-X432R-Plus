// SPDX-License-Identifier: GPL-3.0-or-later
#include "VRAMDisplayAuthority.h"
#include "GPU.h"

namespace melonDS
{
void VRAMDisplayAuthority::Reset()
{
    cells = {};
    copies = {};
    active = 0;
}

void VRAMDisplayAuthority::Begin(u32 control)
{
    // Core capture flags identify an allocation's layout, but two consecutive
    // writes at that layout have the same flags. Never recycle an observed event.
    static thread_local u32 sequence = 0;
    active = sequence == ~0u ? 0 : ++sequence;
    activeControl = DisplayCaptureLayout::ProductControl(control);
    nextLine = 0;
}

u32 VRAMDisplayAuthority::Producer(DisplayCaptureLayout layout) const
{
    const auto current = DisplayCaptureLayout::Decode(activeControl);
    return layout.Bank == current.Bank && layout.Start == current.Start && layout.Size == current.Size ? active : 0;
}

void VRAMDisplayAuthority::CaptureWrite(u32 control, u32 y, u32 lcdcMask)
{
    const auto layout = DisplayCaptureLayout::Decode(control);
    if (DisplayCaptureLayout::ProductControl(control) != activeControl) active = 0;
    if (y >= layout.Height() || !(lcdcMask & (1u << layout.Bank))) return;
    if (y != nextLine) active = 0;
    nextLine = y + 1;
    const unsigned row = layout.RowAddress(y) / RowBytes;
    auto& cell = cells[layout.Bank][row];
    ++cell.writes;
    cell.identity = layout.Width() == 256 ? ProductRow(active, layout.Bank, row) : Row{0, 0, State::Partial};
}

void VRAMDisplayAuthority::GuestWrite(u32 bank, u32 offset, u32 bytes)
{
    if (bank >= 4 || !bytes) return;
    for (u32 i = 0; i < bytes;)
    {
        const u32 address = (offset + i) % DisplayCaptureLayout::BankBytes;
        auto& cell = cells[bank][address / RowBytes];
        cell.identity = {0, 0, State::GuestWrite};
        ++cell.writes;
        i += RowBytes - address % RowBytes;
    }
}

VRAMDisplayAuthority::Row VRAMDisplayAuthority::Read(u32 bank, u32 row, u32 lcdcMask) const
{
    if (bank >= 4 || !(lcdcMask & (1u << bank))) return {0, 0, State::Unmapped};
    return row < 256 ? cells[bank][row].identity : Row{};
}

// Only a complete, aligned LCDC-to-LCDC row is eligible. Normal write
// notifications invalidate the destination throughout the transfer.
void VRAMDisplayAuthority::BeginCopy(unsigned channel, const GPU& gpu, u32 src, u32 dst, u32 units, u32 unitBytes)
{
    auto& copy = copies[channel];
    copy = {};
    const auto lcdcRow = [](u32 addr) { return addr >= 0x06800000 && addr < 0x06880000 && !(addr % RowBytes); };
    if (units * unitBytes != RowBytes || !lcdcRow(src) || !lcdcRow(dst) || src == dst) return;
    const u32 s = (src - 0x06800000) / RowBytes, d = (dst - 0x06800000) / RowBytes;
    const auto origin = Read(s / 256, s % 256, gpu.VRAMMap_LCDC);
    if (!origin.event || !(gpu.VRAMMap_LCDC & (1u << (d / 256)))) return;
    copy = {origin, gpu.VRAMMappingGeneration, cells[s/256][s%256].writes,
            cells[d/256][d%256].writes, src, dst, units};
}

void VRAMDisplayAuthority::EndCopy(unsigned channel, const GPU& gpu, u32 src, u32 dst, u32 bytes)
{
    const auto copy = copies[channel];
    copies[channel] = {};
    if (!copy.identity.event || bytes != RowBytes || copy.src != src || copy.dst != dst ||
        copy.mapping != gpu.VRAMMappingGeneration) return;
    const u32 s = (src - 0x06800000) / RowBytes, d = (dst - 0x06800000) / RowBytes;
    auto& dest = cells[d/256][d%256];
    if (cells[s/256][s%256].writes == copy.sourceWrites && dest.writes - copy.destinationWrites == copy.units)
        dest.identity = copy.identity;
}
}
