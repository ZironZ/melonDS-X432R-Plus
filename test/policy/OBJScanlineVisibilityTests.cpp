// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "OBJScanlineVisibility.h"
#include <array>
using namespace melonDS;

POLICY_TEST(OBJWindowParticipationFollowsVisibleOAMAcrossTheLCD)
{
    std::array<u16,512> oam{};
    OBJScanlineVisibility visibility;
    auto seesWindow = [&] {
        visibility.Find(oam.data(), 90, true);
        return visibility.HasWindowOnLCD();
    };
    CHECK(!seesWindow());
    oam[0] = 0x800 | 16; // A window on another row still participates in the frame.
    CHECK(seesWindow());
    CHECK(seesWindow());
    oam[0] = 0x800 | 248; // An 8-pixel sprite ends before wrapping to line zero.
    CHECK(!seesWindow());
    oam[0]++;
    CHECK(seesWindow());
    oam[1] = 0x1F8; // x=-8, fully clipped.
    CHECK(!seesWindow());
    oam[1]++;
    CHECK(seesWindow());
    oam[0] |= 0x200;
    CHECK(!seesWindow());
}

POLICY_TEST(OBJVisibilityCachesExactOAMAndPreservesWrapClippingAndDisabledModes)
{
    std::array<u16,512> oam{};
    for (u32 i=0;i<128;++i) oam[i*4]=0x200;
    oam[0]=252; // ordinary 8x8 crossing VCOUNT 255
    oam[4]=20|0x300;oam[5]=0x1F4; // double-size affine at x=-12, partially visible
    oam[8]=20|0x300;oam[9]=0x1F0; // exactly offscreen at x=-16
    oam[12]=20|0x800; // OBJ window is native coverage, not color ownership
    oam[16]=20|0xC00; // bitmap alpha zero
    oam[20]=20|0xC00;oam[22]=0x1000;
    OBJScanlineVisibility visibility;
    auto row=visibility.Find(oam.data(),252);
    CHECK(row[0]);CHECK(!row[1]);
    row=visibility.Find(oam.data(),0);CHECK(row[0]);
    row=visibility.Find(oam.data(),3);CHECK(row[0]);
    row=visibility.Find(oam.data(),4);CHECK(!row[0]);
    row=visibility.Find(oam.data(),20);
    CHECK(row[1]);CHECK(!row[2]);CHECK(!row[3]);CHECK(!row[4]);CHECK(row[5]);
    row=visibility.Find(oam.data(),35);CHECK(row[1]);CHECK(!row[5]);
    row=visibility.Find(oam.data(),36);CHECK(!row[1]);
    row=visibility.Find(oam.data(),20,true);CHECK(row[3]);CHECK(row[1]);CHECK(!row[4]);
    row=visibility.Find(oam.data(),20,true);CHECK(row[3]);
    row=visibility.Find(oam.data(),20);CHECK(!row[3]);
    oam[4]=100|0x300;
    row=visibility.Find(oam.data(),20);CHECK(!row[1]); // changed snapshot's cold path
    row=visibility.Find(oam.data(),100);CHECK(row[1]); // rebuild after stability
    oam[4]=50|0x300;
    row=visibility.Find(oam.data(),50);CHECK(row[1]); // another consecutive change
    oam[4]=51|0x200;
    row=visibility.Find(oam.data(),51);CHECK(!row[1]);
    row=visibility.Find(oam.data(),51);CHECK(!row[1]);
}
