// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cassert>
#include <array>
#include <cstring>
#include <vector>
#include "NonStupidBitfield.h"

namespace melonDS
{
// Renderer-local shadow of bytes committed to a renderer source snapshot.
// Dirty memory is not necessarily changed memory (for example HBlank DMA
// rewriting the same tilemap). Never suppress a block until it was uploaded.
class VRAMUploadSnapshot
{
public:
    static constexpr u32 BlockSize = 512;

    void Reset() { Valid.Clear(); ++Epoch; }

    const std::vector<u8>& UploadedBytes() const { return Bytes; }
    u64 GetEpoch() const { return Epoch; }
    u64 BlockVersion(u32 block) const { return Versions[block]; }

    bool IsUploaded(u32 address) const
    {
        return address < Bytes.size() && Valid[address / BlockSize];
    }

    // Commit a coherent CPU source snapshot. OpenGL's upload adapter can keep
    // using FilterUnchanged/RecordUpload around its own GPU transfers instead.
    template<u32 Size>
    bool Observe(const u8* source, u32 byteSize, const NonStupidBitField<Size>& changed)
    {
        static_assert(Size <= 1024);
        assert(byteSize / BlockSize <= Size);
        NonStupidBitField<1024> dirty;
        std::copy_n(changed.Data, changed.DataLength, dirty.Data);
        const u32 blocks = byteSize / BlockSize;
        if (Bytes.size() != byteSize) dirty.SetRange(0, blocks);
        else
            for (u32 word = 0; word < blocks / 64; ++word) dirty.Data[word] |= ~Valid.Data[word];
        FilterUnchanged(source, byteSize, dirty);
        const u64 before = Epoch;
        u32 first = ~0u, count = 0;
        for (auto it = dirty.Begin(); it != dirty.End(); ++it)
        {
            const u32 block = *it;
            if (block >= blocks) break;
            if (count && block != first + count)
            {
                RecordUpload(source, first * BlockSize, count * BlockSize);
                count = 0;
            }
            if (!count) first = block;
            ++count;
        }
        if (count) RecordUpload(source, first * BlockSize, count * BlockSize);
        return Epoch != before;
    }

    void FilterUnchanged(const u8* source, u32 byteSize, NonStupidBitField<1024>& dirty)
    {
        assert(byteSize == 128 * 1024 || byteSize == 256 * 1024 || byteSize == 512 * 1024);
        if (Bytes.size() != byteSize)
        {
            Bytes.resize(byteSize);
            Reset();
        }
        const u32 blocks = byteSize / BlockSize;
        for (auto it = dirty.Begin(); it != dirty.End(); ++it)
        {
            const u32 block = *it;
            if (block >= blocks) break;
            const u32 offset = block * BlockSize;
            if (Valid[block] && std::memcmp(source + offset, Bytes.data() + offset, BlockSize) == 0)
                dirty[block] = false;
        }
        // The sub engine mirrors its 128 KiB address space in BG range tests.
        for (u32 first = blocks; first < 1024; first += blocks)
            std::memcpy(&dirty.Data[first / 64], dirty.Data, blocks / 8);
    }

    void RecordUpload(const u8* source, u32 offset, u32 length)
    {
        assert(offset % BlockSize == 0 && length % BlockSize == 0);
        assert(offset <= Bytes.size() && length <= Bytes.size() - offset);
        std::memcpy(Bytes.data() + offset, source + offset, length);
        Valid.SetRange(offset / BlockSize, length / BlockSize);
        for (u32 block=offset/BlockSize; block<(offset+length)/BlockSize; ++block) ++Versions[block];
        ++Epoch;
    }

private:
    std::vector<u8> Bytes;
    u64 Epoch = 1;
    std::array<u64,1024> Versions {};
    NonStupidBitField<1024> Valid;
};
}
