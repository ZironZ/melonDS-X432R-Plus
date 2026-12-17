// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../NDS_Header.h"
#include "../CRC32.h"
#include <cstring>
#include <vector>

namespace melonDS::WideGamePatches
{
// Only DS main-RAM code is inspected. Bound both file reads and the expanded
// Nitro SDK modules, including when loading a damaged cartridge.
constexpr u32 MainRAM = 0x02000000, MainRAMSize = 0x400000;

struct Bytes
{
    const u8* Data;
    u32 Size;

    bool Contains(u32 offset, u32 length) const
    {
        return offset <= Size && length <= Size - offset;
    }
    u32 Word(u32 offset) const
    {
        if (!Contains(offset, 4)) return 0;
        u32 value;
        std::memcpy(&value, Data + offset, sizeof(value));
        return value;
    }
};

struct Module
{
    u32 Base = 0;
    std::vector<u8> Data;

    Bytes View() const { return {Data.data(), u32(Data.size())}; }
    u32 Read(u32 address) const { return View().Word(address - Base); }
    bool Matches(u32 address, u32 size, u32 crc) const
    {
        const u32 offset = address - Base;
        return View().Contains(offset, size) && CRC32(Data.data() + offset, size) == crc;
    }

    bool Load(Bytes rom, u32 offset, u32 size, u32 base, u32 packedEnd);
};

bool LoadARM9(Bytes rom, const NDSHeader& header, Module& module);
bool LoadOverlay(Bytes rom, const NDSHeader& header, u32 id, Module& module);
inline void PutWord(Module& module, u32 address, u32 value)
{
    std::memcpy(module.Data.data() + (address - module.Base), &value, sizeof(value));
}
}
