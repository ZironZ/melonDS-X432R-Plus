/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#ifndef GPU_COLOROP_H
#define GPU_COLOROP_H

#include "types.h"

namespace melonDS
{

static constexpr u32 PackBGOBJColor(u16 color, u32 flags) noexcept
{
    return ((color & 0x001F) << 1) | ((color & 0x03E0) << 4) | ((color & 0x7C00) << 7) |
           ((color & 0x8000) >> 7) | flags;
}

static constexpr u16 PackCaptureColor(u32 color) noexcept
{
    return ((color >> 1) & 0x1F) | ((color >> 4) & 0x03E0) |
           ((color >> 7) & 0x7C00) | ((color >> 24) ? 0x8000 : 0);
}

static constexpr u32 UnpackCaptureColor(u16 color) noexcept
{
    return ((color & 0x001F) << 1) | ((color & 0x03E0) << 4) | ((color & 0x7C00) << 7) |
           ((color & 0x8000) ? 0xFF000000u : 0);
}

static constexpr u16 BlendCaptureColor(u16 a, u16 b, u32 eva, u32 evb) noexcept
{
    const u32 weightA = (a & 0x8000) ? eva : 0;
    const u32 weightB = (b & 0x8000) ? evb : 0;
    const auto channel = [&](u32 shift)
    {
        const u32 value = ((((a >> shift) & 31) * weightA + ((b >> shift) & 31) * weightB + 8) >> 4);
        return (value > 31 ? 31 : value) << shift;
    };
    return channel(0) | channel(5) | channel(10) | ((weightA || weightB) ? 0x8000 : 0);
}

static constexpr u32 ColorBlend4(u32 val1, u32 val2, u32 eva, u32 evb) noexcept
{
    u32 r =  (((val1 & 0x00003F) * eva) + ((val2 & 0x00003F) * evb) + 0x000008) >> 4;
    u32 g = ((((val1 & 0x003F00) * eva) + ((val2 & 0x003F00) * evb) + 0x000800) >> 4) & 0x007F00;
    u32 b = ((((val1 & 0x3F0000) * eva) + ((val2 & 0x3F0000) * evb) + 0x080000) >> 4) & 0x7F0000;

    if (r > 0x00003F) r = 0x00003F;
    if (g > 0x003F00) g = 0x003F00;
    if (b > 0x3F0000) b = 0x3F0000;

    return r | g | b | 0xFF000000;
}

static constexpr u32 ColorBlend5(u32 val1, u32 val2) noexcept
{
    u32 eva = ((val1 >> 24) & 0x1F) + 1;
    u32 evb = 32 - eva;

    if (eva == 32) return val1;

    u32 r =  (((val1 & 0x00003F) * eva) + ((val2 & 0x00003F) * evb) + 0x000010) >> 5;
    u32 g = ((((val1 & 0x003F00) * eva) + ((val2 & 0x003F00) * evb) + 0x001000) >> 5) & 0x007F00;
    u32 b = ((((val1 & 0x3F0000) * eva) + ((val2 & 0x3F0000) * evb) + 0x100000) >> 5) & 0x7F0000;

    if (r > 0x00003F) r = 0x00003F;
    if (g > 0x003F00) g = 0x003F00;
    if (b > 0x3F0000) b = 0x3F0000;

    return r | g | b | 0xFF000000;
}

static constexpr u32 ColorBrightnessUp(u32 val, u32 factor, u32 bias) noexcept
{
    u32 rb = val & 0x3F003F;
    u32 g = val & 0x003F00;

    rb += (((((0x3F003F - rb) * factor) + (bias*0x010001)) >> 4) & 0x3F003F);
    g +=  (((((0x003F00 - g ) * factor) + (bias*0x000100)) >> 4) & 0x003F00);

    return rb | g | 0xFF000000;
}

static constexpr u32 ColorBrightnessDown(u32 val, u32 factor, u32 bias) noexcept
{
    u32 rb = val & 0x3F003F;
    u32 g = val & 0x003F00;

    rb -= ((((rb * factor) + (bias*0x010001)) >> 4) & 0x3F003F);
    g -=  ((((g  * factor) + (bias*0x000100)) >> 4) & 0x003F00);

    return rb | g | 0xFF000000;
}

static constexpr u32 Apply2DColorEffect(u32 first, u32 second, u32 mode, u32 eva, u32 evb) noexcept
{
    switch (mode)
    {
    case 1: return ColorBlend4(first, second, eva, evb);
    case 2: return ColorBrightnessUp(first, eva, 8);
    case 3: return ColorBrightnessDown(first, eva, 7);
    case 4: return ColorBlend5(first, second);
    default: return first;
    }
}

}

#endif // GPU_COLOROP_H
