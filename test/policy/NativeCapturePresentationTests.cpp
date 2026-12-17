// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "GPU_ColorOp.h"
#include "NativeCapturePresentation.h"
#include "PolicyTestHarness.h"
#include "ScreenTemporalFilter.h"

using namespace melonDS;

POLICY_TEST(ScreenHistoryContinuityPreservesDuplicateFramesAndCounterWrap)
{
    CHECK(ScreenEffects::TemporalHistorySlots(1)==4);
    CHECK(ScreenEffects::TemporalHistorySlots(2)==5);
    CHECK(!ScreenEffects::TemporalFrameDiscontinuity(false,10,100));
    CHECK(!ScreenEffects::TemporalFrameDiscontinuity(true,10,10));
    CHECK(!ScreenEffects::TemporalFrameDiscontinuity(true,10,11));
    CHECK(!ScreenEffects::TemporalFrameDiscontinuity(true,~0u,0));
    CHECK(ScreenEffects::TemporalFrameDiscontinuity(true,10,12));
    CHECK(ScreenEffects::TemporalFrameDiscontinuity(true,10,9));
}

POLICY_TEST(CaptureProductsOwnCompleteLinear16KiBPages)
{
    for(u32 size=0;size<4;++size)for(u32 start=0;start<4;++start)
    {
        const DisplayCaptureLayout layout{0,start,size};
        const u32 bytes=layout.Width()*layout.Height()*2;
        CHECK_EQ(bytes%0x4000,0u);
        for(u32 page=0;page<8;++page)
        {
            const u32 first=layout.ByteOffset(page*0x4000);
            CHECK((first<bytes)==(layout.ByteOffset(page*0x4000+0x3FFE)<bytes));
            for(u32 offset:{0u,2u,254u,256u,8190u,16382u})
                CHECK_EQ(layout.ByteOffset(page*0x4000+offset),first+offset);
        }
    }
}

namespace
{

constexpr u32 CaptureC = 0x80320000;
constexpr u32 CaptureD = 0x80330000;
constexpr u32 SampleLine = 31;

void RecordFrame(NativeCapturePresentation& capture, u32 control, const u32* alternate)
{
    for (u32 y = 0; y < NativeCapturePresentation::Height; ++y)
        capture.RecordLine(control, y, y == SampleLine ? alternate : nullptr);
}

}

POLICY_TEST(NativeCapturePresentationPublishesOnlyCompletedAlternateRows)
{
    NativeCapturePresentation capture;
    std::array<u32, NativeCapturePresentation::Width> alternate {};
    alternate[0] = 0x1F123456;
    alternate[255] = 0x003E3E3E;
    capture.Begin(CaptureC);
    RecordFrame(capture, CaptureC, alternate.data());
    CHECK(!capture.FindRow(2, SampleLine));

    capture.Finish(CaptureC);
    const auto* row = capture.FindRow(2, SampleLine);
    CHECK(row);
    if (row)
    {
        CHECK_EQ(row[0], alternate[0]);
        CHECK_EQ(row[255], alternate[255]);
        CHECK_EQ(PackCaptureColor(row[0]), 0xA74B);
        CHECK_EQ(PackCaptureColor(row[255]), 0x7FFF);
    }
    CHECK(!capture.FindRow(3, SampleLine));
    CHECK(!capture.FindRow(2, SampleLine + 1));
    CHECK(!capture.FindRow(2, NativeCapturePresentation::Height));
}

POLICY_TEST(NativeCapturePresentationRejectsIncompleteAndMixedCaptureRows)
{
    NativeCapturePresentation capture;
    std::array<u32, NativeCapturePresentation::Width> alternate {};
    for (u32 unsupported : {CaptureC | (1u << 24), CaptureC | (1u << 29),
                            CaptureC | (1u << 18), CaptureC & ~(1u << 20)})
    {
        capture.Begin(unsupported);
        RecordFrame(capture, unsupported, alternate.data());
        capture.Finish(unsupported);
        CHECK(!capture.FindRow(2, SampleLine));
    }

    for (u32 interrupted : {CaptureC, CaptureD})
    {
        capture.Begin(CaptureC);
        for (u32 y = 0; y < NativeCapturePresentation::Height - 1; ++y)
            capture.RecordLine(CaptureC, y, y == SampleLine ? alternate.data() : nullptr);
        if (interrupted == CaptureD)
            capture.RecordLine(CaptureD, NativeCapturePresentation::Height - 1, nullptr);
        capture.Finish(CaptureC);
        CHECK(!capture.FindRow(2, SampleLine));
    }
}

POLICY_TEST(NativeCapturePresentationInvalidatesWritesAndReusedBanks)
{
    NativeCapturePresentation capture;
    std::array<u32, NativeCapturePresentation::Width> alternate {};
    capture.Begin(CaptureC);
    RecordFrame(capture, CaptureC, alternate.data());
    capture.Finish(CaptureC);
    capture.Begin(CaptureD);
    RecordFrame(capture, CaptureD, alternate.data());
    capture.Finish(CaptureD);

    CHECK(capture.FindRow(2, SampleLine));
    capture.Invalidate(2);
    CHECK(!capture.FindRow(2, SampleLine));
    CHECK(capture.FindRow(3, SampleLine));

    capture.Begin(CaptureD);
    CHECK(!capture.FindRow(3, SampleLine));
    RecordFrame(capture, CaptureD, alternate.data());
    capture.Invalidate(3);
    capture.Finish(CaptureD);
    CHECK(!capture.FindRow(3, SampleLine));

    capture.Begin(CaptureC);
    RecordFrame(capture, CaptureC, alternate.data());
    capture.Finish(CaptureC);
    capture.Reset();
    CHECK(!capture.FindRow(2, SampleLine));
}

POLICY_TEST(NativeCapturePresentationRetainsUnquantizedFullSourceA)
{
    NativeCapturePresentation capture;
    std::array<u32, NativeCapturePresentation::Width> source {};
    source[0] = 0xFF3F1701;
    for (u32 control : {CaptureC, CaptureC | (1u << 24)})
    {
        capture.Begin(control, true);
        for (u32 y = 0; y < NativeCapturePresentation::Height; ++y)
            capture.RecordLine(control, y, nullptr, source.data());
        CHECK(!capture.FindRow(2, SampleLine, true));
        capture.Finish(control);
        const auto* row = capture.FindRow(2, SampleLine, true);
        CHECK(row);
        if (row)
            CHECK_EQ(row[0], source[0]);
        CHECK(!capture.FindRow(2, SampleLine));
        capture.Invalidate(2);
        CHECK(!capture.FindRow(2, SampleLine, true));
    }

    capture.Begin(CaptureC, true);
    for (u32 y = 0; y < NativeCapturePresentation::Height; ++y)
        capture.RecordLine(CaptureC, y, nullptr, y == SampleLine ? nullptr : source.data());
    capture.Finish(CaptureC);
    CHECK(!capture.FindRow(2, SampleLine, true));
}

POLICY_TEST(NativeCapturePresentationTracksWrappedAndIndependentBlocks)
{
    NativeCapturePresentation capture;
    std::array<u32, NativeCapturePresentation::Width> pixels {};
    constexpr u32 wrapped = 0x802E0000;
    constexpr u32 small = 0x80060000;
    for (u32 control : {wrapped, small})
    {
        const auto layout = DisplayCaptureLayout::Decode(control);
        capture.Begin(control, true);
        for (u32 y = 0; y < layout.Height(); ++y)
        {
            pixels[0] = y + 1;
            capture.RecordLine(control, y, nullptr, pixels.data());
        }
        capture.Finish(control);
    }

    const auto* last = capture.FindBlock(11, 3, 256);
    const auto* first = capture.FindBlock(11, 0, 256);
    const auto* smallCapture = capture.FindBlock(9, 1, 128);
    CHECK(last && first && smallCapture);
    if (last && first && smallCapture)
    {
        CHECK_EQ(last[0], 1u);
        CHECK_EQ(first[0], 65u);
        CHECK_EQ(smallCapture[0], 1u);
    }
    CHECK(!capture.FindBlock(11, 1, 256));
    CHECK(!capture.FindBlock(9, 1, 256));
    capture.InvalidateBlocks(2, 1u << 0);
    CHECK(!capture.FindBlock(11, 3, 256));
    CHECK(capture.FindBlock(9, 1, 128));
}

POLICY_TEST(NativeCapturePresentationKeepsOnlyProvenCopiedRows)
{
    NativeCapturePresentation capture;
    std::array<u32, NativeCapturePresentation::Width> pixels {};
    std::vector<u8> bytes(CaptureCopyTracker::ImageBytes, 0xFF);
    capture.Begin(CaptureC, true);
    for (u32 y = 0; y < NativeCapturePresentation::Height; ++y)
    {
        pixels[0] = 0xFF3F0100 | y;
        capture.RecordLine(CaptureC, y, nullptr, pixels.data());
    }
    capture.Finish(CaptureC);

    const auto address = capture.CopyTracker().ObserveDMA(0x06840000, 0x02001000,
        CaptureCopyTracker::ImageBytes, 0x3FFFFF);
    CHECK(address);
    if (!address)
        return;
    capture.RetainCopy(2, *address, bytes.data());
    capture.Invalidate(2); // The RAM snapshot owns the copied pixels.
    constexpr u32 dst = 0x06200000;
    constexpr u32 stride = CaptureCopyTracker::RowBytes;
    for (u32 y : {37u, 112u})
    {
        capture.CopyTracker().ObserveDMA(0x02001000 + y * stride, dst, stride, 0x3FFFFF);
        const auto* row = capture.FindCopiedRow(dst, bytes.data() + y * stride, y);
        CHECK(row);
        if (row)
            CHECK_EQ(row[0], 0xFF3F0100u | y);
        CHECK(!capture.FindCopiedRow(dst, bytes.data() + y * stride, y + 1));
    }
    bytes[112 * stride] = 0;
    CHECK(!capture.FindCopiedRow(dst, bytes.data() + 112 * stride, 112));
    capture.InvalidateCopiedVRAMLinks();
    CHECK(!capture.HasCopiedVRAMLinks());
}

POLICY_TEST(NativeCapturePresentationKeepsFeedbackPrivateUntilComplete)
{
    NativeCapturePresentation capture;
    std::array<u32, NativeCapturePresentation::Width> source {};
    constexpr u32 feedback = CaptureC | (1u << 29);
    source[0] = 0xFF3F0503;
    capture.Begin(CaptureC, true);
    for (u32 y = 0; y < NativeCapturePresentation::Height; ++y)
        capture.RecordLine(CaptureC, y, nullptr, source.data());
    capture.Finish(CaptureC);

    capture.Begin(feedback, true, true);
    CHECK(!capture.FindBlock(8, 0, 256));
    const auto* previous = capture.FindFeedbackBlock(2, 0);
    CHECK(previous);
    if (previous)
        CHECK_EQ(previous[0], source[0]);
    for (u32 y = 0; y < NativeCapturePresentation::Height; ++y)
    {
        CHECK(capture.NeedsPrecision(feedback, y));
        capture.RecordLine(feedback, y, nullptr, source.data());
    }
    capture.Finish(feedback);
    CHECK(!capture.FindFeedbackBlock(2, 0));
    CHECK(capture.FindBlock(8, 0, 256));

    capture.Begin(feedback, true, true);
    capture.InvalidateBlocks(2, 1);
    CHECK(!capture.FindFeedbackBlock(2, 0));
    CHECK(!capture.NeedsPrecision(feedback, 0));
}
