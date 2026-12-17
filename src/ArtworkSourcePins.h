// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <bitset>
#include <cstddef>
#include <vector>
#include "types.h"

namespace melonDS
{
// CPU ownership of immutable artwork revisions. Queue completion before changing
// device storage remains the backend's responsibility, even after retiring rows.
template<size_t Capacity, size_t RowCount, size_t BatchCount = 2>
class ArtworkSourcePins
{
    static_assert(Capacity <= 65536 && RowCount <= 65535);
public:
    void Reset()
    {
        References = {};
        for (auto& row : Rows) { row.Slots.clear(); row.Seen.reset(); }
        Pending = {};
    }
    void BeginBatch(u32 batch) { Pending[batch].reset(); }
    void PinPending(u32 batch, u32 slot) { Pending[batch].set(slot); }
    bool IsPinned(u32 slot) const
    {
        if (References[slot]) return true;
        for (const auto& batch : Pending) if (batch[slot]) return true;
        return false;
    }
    void ClearRows(u32 first, u32 count)
    {
        for (u32 i = first; i < first + count; ++i)
        {
            for (u32 slot : Rows[i].Slots) --References[slot];
            Rows[i].Slots.clear();
            Rows[i].Seen.reset();
        }
    }
    void PinRow(u32 row, u32 slot)
    {
        if (Rows[row].Seen[slot]) return;
        Rows[row].Seen.set(slot);
        Rows[row].Slots.push_back(slot);
        ++References[slot];
    }
private:
    std::array<u16, Capacity> References {};
    struct Row { std::vector<u16> Slots; std::bitset<Capacity> Seen; };
    std::array<Row, RowCount> Rows;
    std::array<std::bitset<Capacity>, BatchCount> Pending;
};
}
