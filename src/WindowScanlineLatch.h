// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <algorithm>
#include "types.h"
namespace melonDS
{
// Capture the rectangular-window regions and horizontal latch carried between
// rows. The caller owns the register update: GL consumes the returned latch;
// Vulkan records the same row while its native renderer updates the registers.
template<typename Row,typename Engine>
std::array<u8,2> LatchWindowScanline(Row& row,const Engine& engine,u32 objProof)
{
    row.WinRegs=(engine.DispCnt&0xE000)?engine.WinCnt[2]:255u;
    row.WinRegs|=(engine.DispCnt&(1u<<15))?u32(engine.WinCnt[3])<<8:0xFF00u;
    row.WinRegs|=(engine.DispCnt&(1u<<14))?u32(engine.WinCnt[1])<<16:0xFF0000u;
    row.WinRegs|=(engine.DispCnt&(1u<<13))?u32(engine.WinCnt[0])<<24:0xFF000000u;
    row.OBJWindowEnabled=(engine.DispCnt&(1u<<15))?1u|objProof:0u;
    row.WinMask=0;
    std::array<u8,2> active{engine.Win0Active,engine.Win1Active};
    const u8* coords[2]{engine.Win0Coords,engine.Win1Coords};
    for(u32 window=0;window<2;++window)
    {
        row.WinPos[window*2]=row.WinPos[window*2+1]=256;
        if(!(engine.DispCnt&(1u<<(13+window)))||!(active[window]&1))continue;
        const int x0=coords[window][0],x1=coords[window][1];
        row.WinPos[window*2]=std::min(x0,x1);row.WinPos[window*2+1]=std::max(x0,x1);
        if(active[window]==3)row.WinMask|=1u<<(window*3);
        row.WinMask|=1u<<(window*3+(x0<=x1?1:2));
        active[window]=x0<=x1?active[window]&~2u:active[window]|2u;
    }
    return active;
}
}
