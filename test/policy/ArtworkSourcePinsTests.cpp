// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "ArtworkSourcePins.h"
using namespace melonDS;

POLICY_TEST(ArtworkRevisionsStayPinnedAcrossCaptureAndDisplayRetirement)
{
    ArtworkSourcePins<8, 6> pins;
    pins.PinPending(0, 2);
    pins.PinRow(0, 2);
    pins.PinRow(0, 2); // duplicate source in one scene
    pins.PinRow(4, 2); // capture still needs the same revision
    pins.PinPending(1, 3);
    pins.ClearRows(0, 4);
    pins.BeginBatch(0);
    CHECK(pins.IsPinned(2));
    CHECK(pins.IsPinned(3));
    pins.ClearRows(4, 2);
    CHECK(!pins.IsPinned(2));
    pins.BeginBatch(1);
    CHECK(!pins.IsPinned(3));
    pins.PinRow(1, 4);
    pins.ClearRows(1, 1);
    pins.PinRow(1, 5);
    CHECK(!pins.IsPinned(4));
    CHECK(pins.IsPinned(5));
    pins.Reset();
    for (u32 i = 0; i < 8; ++i) CHECK(!pins.IsPinned(i));
}
