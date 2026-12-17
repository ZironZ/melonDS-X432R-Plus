// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace melonDS
{
// Exact input bytes, not a cache of rendered results. A successful submission
// publishes the recorded shadow; abandoning a recording invalidates it. The
// caller owns device lifetime and synchronization. Slots must map to disjoint
// destination ranges that GPU consumers do not modify; a slot may request
// different prefixes of its range.
class BufferUploadCache
{
public:
    struct Stats
    {
        std::uint64_t RequestedBytes = 0, UploadedBytes = 0, ReusedBytes = 0;
        std::uint64_t SnapshotBytes = 0, BypassedBytes = 0;
    };

    void Configure(std::size_t bytes, std::size_t slots)
    {
        Shadow.resize(bytes);
        Entries.assign(slots, {});
        Recording = false;
        Counters = {};
    }
    void Invalidate()
    {
        std::fill(Entries.begin(), Entries.end(), Entry{});
        Recording = false;
    }
    void InvalidateSlot(std::size_t slot) { Entries.at(slot) = {}; }
    void Begin()
    {
        if (Recording) Invalidate();
        Recording = true;
    }
    void Commit() { Recording = false; }
    const Stats& GetStats() const { return Counters; }

    // True means the caller must upload this entire range. A changing range
    // backs off after three misses, avoiding a full CPU snapshot every frame
    // when there is no reuse. Persistent misses increase that interval up to
    // 64 requests; a hit restores the short interval. Backoff always uploads
    // and invalidates the entry.
    bool Update(std::size_t slot, std::size_t offset, std::size_t bytes, const void* source)
    {
        assert(Recording && slot < Entries.size() && offset <= Shadow.size() && bytes <= Shadow.size()-offset);
        auto& entry = Entries[slot];
        Counters.RequestedBytes += bytes;
        if (entry.Offset != offset) entry = {};
        entry.Offset = offset;
        if (entry.Cooldown)
        {
            --entry.Cooldown;
            entry.Bytes = 0;
            Counters.BypassedBytes += bytes;
        }
        else
        {
            if (entry.Bytes >= bytes)
            {
                if (!std::memcmp(Shadow.data()+offset, source, bytes))
                {
                    entry.Misses = 0;
                    entry.Backoff = 8;
                    Counters.ReusedBytes += bytes;
                    return false;
                }
                if (++entry.Misses == 3)
                {
                    entry.Cooldown = entry.Backoff;
                    entry.Backoff = std::min(entry.Backoff * 2, 64u);
                    entry.Misses = 0;
                    entry.Bytes = 0;
                    Counters.BypassedBytes += bytes;
                }
            }
            if (!entry.Cooldown)
            {
                std::memcpy(Shadow.data()+offset, source, bytes);
                entry.Bytes = bytes;
                Counters.SnapshotBytes += bytes;
            }
        }
        Counters.UploadedBytes += bytes;
        return true;
    }

private:
    struct Entry { std::size_t Offset = 0, Bytes = 0; unsigned Misses = 0, Cooldown = 0, Backoff = 8; };
    std::vector<std::byte> Shadow;
    std::vector<Entry> Entries;
    bool Recording = false;
    Stats Counters;
};
}
