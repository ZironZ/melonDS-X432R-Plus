// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU_ColorOp.h"

namespace melonDS
{
inline u32 ReadDirectBitmapColor(const u8* bytes, u32 address, u32 mask)
{
    const u16 value = bytes[address & mask] | (u16(bytes[(address + 1) & mask]) << 8);
    return PackBGOBJColor(value & 0x7FFF, 0) | ((value & 0x8000) ? 0xFF000000u : 0u);
}
}
