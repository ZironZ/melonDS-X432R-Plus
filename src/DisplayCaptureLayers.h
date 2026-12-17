// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"

namespace melonDS
{
// Native operands before effects/master brightness. Preserve every BG and the
// native OAM winner: two enhanced layers can both uncover a third contributor.
struct DisplayCaptureLayerPixel
{
    u32 BG[4];
    u32 OBJ;
    u32 WindowPriority; // window mask, OBJ priority in bits 8..9; optional fallback OAM index in bits 16..22
};
}
