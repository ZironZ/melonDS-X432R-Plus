// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MELONDS_WIDE_BORDER_REPAIR
#define MELONDS_WIDE_BORDER_REPAIR
#ifdef __cplusplus
#include "types.h"
namespace melonDS {
#define BORDER_UINT u32
#define BORDER_FN inline constexpr
#else
#define BORDER_UINT uint
#define BORDER_FN
#endif
// Shared CPU/GLSL decisions. Repair affects presentation overlap, not guest
// framebuffers. A captured source must have both visibility and provenance.
BORDER_FN bool ShouldFillWideNarrowBorder(BORDER_UINT current,BORDER_UINT captured,bool usesCapture)
{
    return (current&3u)==3u&&(!usesCapture||(captured&3u)==3u)&&
        ((current|(usesCapture?captured:0u))&(1u<<28u))!=0u;
}
BORDER_FN BORDER_UINT WideCaptureRepairBits(BORDER_UINT mode,BORDER_UINT eva,BORDER_UINT evb,
    BORDER_UINT sourceA,BORDER_UINT sourceB)
{
    return (((mode!=1u&&(mode==0u||eva!=0u))?sourceA:0u)|
        ((mode!=0u&&(mode==1u||evb!=0u))?sourceB:0u))&(1u<<28u);
}
#undef BORDER_UINT
#undef BORDER_FN
#ifdef __cplusplus
}
#endif
#endif
