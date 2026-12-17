// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <array>

namespace melonDS
{
// std140 and std430 share this layout. Each edge holds 16 native palette
// colors packed in screen order. A zero policy leaves the ordinary wing intact.
struct alignas(16) WidePatternRow
{
    u32 Colors[2][8]{};
    u32 Policy[2]{};
    u32 Padding[2]{};
};
using WidePatternRows = std::array<WidePatternRow,192>;
using WidePatternPermissions = std::array<std::array<u16,2>,192>;
static_assert(sizeof(WidePatternRow)==80);
}
