// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "WideCapturePolicy.h"
#include "WideCaptureLayout.h"
#include "WideCaptureHistory.h"
#include "WideCaptureOBJ.h"
using namespace melonDS;

namespace
{
WideCaptureHistory::Token CompleteWide(WideCaptureHistory& history,u32 bank=0,u32 extra=0)
{
    const u32 control=(3u<<20)|(bank<<16)|(1u<<24)|extra;
    history.Begin(DisplayCaptureLayout::Decode(control),control);
    CHECK(!history.CanPublish());
    for(u32 row=0;row<192;++row)history.Record(control,row,true);
    CHECK(history.CanPublish());
    return history.Finish(true);
}
}
POLICY_TEST(WideAuxiliaryCapturePinsEarlierRowsAcrossBankReplacement)
{
    WideCaptureHistory history;
    const auto previous=CompleteWide(history);CHECK(previous);
    history.Pin(previous);
    const auto current=CompleteWide(history);CHECK(current);
    CHECK(previous.Serial!=current.Serial);CHECK(previous.Slot!=current.Slot);
    CHECK_EQ(history.Get(0).Serial,current.Serial);
    history.BeginFrame();history.Reset();
    const auto afterReset=CompleteWide(history);CHECK(afterReset);
    CHECK(afterReset.Serial>current.Serial);
}

POLICY_TEST(WideRAMCopiesRetainGPUProductsAcrossBankReuseAndRelease)
{
    WideCaptureHistory history;
    std::array<WideCaptureHistory::Token,CaptureCopyTracker::Capacity> copies{};
    for(size_t i=0;i<copies.size();++i)
    {
        copies[i]=CompleteWide(history);history.RetainCopy(i,copies[i]);history.BeginFrame();
    }
    for(u32 frame=0;frame<40;++frame)
    {
        history.BeginFrame();const auto current=CompleteWide(history,frame&3);CHECK(current);
        for(size_t i=0;i<copies.size();++i)
        {CHECK_EQ(history.GetCopy(i).Serial,copies[i].Serial);CHECK(current.Slot!=copies[i].Slot);}
    }
    for(size_t i=0;i<copies.size();++i)history.RetainCopy(i,{});
    bool reused=false;
    for(u32 frame=0;frame<16;++frame)
    {
        history.BeginFrame();const auto current=CompleteWide(history,frame&3);CHECK(current);
        for(auto copy:copies)reused|=current.Slot==copy.Slot;
    }
    CHECK(reused);history.Reset();for(size_t i=0;i<copies.size();++i)CHECK(!history.GetCopy(i));
}
POLICY_TEST(WideAuxiliaryCaptureRejectsPartialChangingAndUnprovedInputs)
{
    const u32 control=(3u<<20)|(1u<<24);
    for(u32 failure=0;failure<6;++failure)
    {
        WideCaptureHistory history;
        const u32 initial=control|(failure==0?1u<<18:failure==1?1u<<29:0);
        history.Begin(DisplayCaptureLayout::Decode(initial),initial);
        for(u32 row=0;row<(failure==2?191u:192u);++row)
            history.Record(initial|(failure==3&&row==100?1u<<16:0),row,failure!=4||row!=99);
        CHECK_EQ(history.CanPublish(),failure==5);
        CHECK(!history.Finish(failure!=5));CHECK(!history.Get(0));
    }
}
POLICY_TEST(WideAuxiliaryCaptureRetainsOnlyPermittedPendingHistoryAndInvalidatesWrites)
{
    WideCaptureHistory history;const auto old=CompleteWide(history);
    const u32 control=(3u<<20)|(1u<<24);
    history.Begin(DisplayCaptureLayout::Decode(control),control);
    CHECK(!history.Get(0));CHECK_EQ(history.Get(0,true).Serial,old.Serial);
    history.Invalidate(0,8);CHECK_EQ(history.Get(0,true).Serial,old.Serial);
    history.Invalidate(0,2);CHECK(!history.Get(0,true));CHECK(!history.Finish(true));
    CHECK(CompleteWide(history));history.Invalidate(0,8);CHECK(history.Get(0));
    history.Invalidate(0,1);CHECK(!history.Get(0));
}
POLICY_TEST(WideAuxiliaryCaptureStorageKeepsExactSourceTexels)
{
    for(const auto size:{std::array<unsigned,2>{342,192},{256,258},{344,258}})
        for(unsigned scale:{1u,2u,4u})for(unsigned overlap:{0u,2u})
        {
            const WideCaptureStorage storage{size[0],size[1],scale,size[0]>256?overlap:0,size[1]>192?overlap:0};
            for(unsigned y=0;y<storage.StoredHeight();++y)for(unsigned x=0;x<storage.StoredWidth();++x)
            {
                const auto expanded=storage.Expanded(x,y),stored=storage.Stored(expanded[0],expanded[1]);
                CHECK_EQ(stored[0],x);CHECK_EQ(stored[1],y);
                CHECK(expanded[0]<size[0]*scale);CHECK(expanded[1]<size[1]*scale);
            }
        }
}

POLICY_TEST(WideRAMRetentionPreservesLegacyAtlasMemoryLimits)
{
    const WideCaptureStorage storage{640,480,3};
    const u64 bytes=u64(storage.Pixels())*4;
    CHECK_EQ(storage.SlotCapacity(bytes*9,WideCaptureHistory::Slots),9u);
    CHECK_EQ(storage.SlotCapacity(bytes*13,WideCaptureHistory::Slots),13u);
    CHECK_EQ(storage.SlotCapacity(bytes*9-1,WideCaptureHistory::Slots),8u);
    CHECK_EQ(storage.SlotCapacity(128u*1024*1024,WideCaptureHistory::Slots),12u);
    WideCaptureHistory history;const u32 control=(3u<<20)|(1u<<24);
    for(u32 frame=0;frame<40;++frame)
    {
        history.BeginFrame();history.Begin(DisplayCaptureLayout::Decode(control),control);
        for(u32 y=0;y<192;++y)history.Record(control,y,true);
        const auto token=history.Finish(true,9);CHECK(token);CHECK(token.Slot<9);
    }
}

POLICY_TEST(WideFeedbackPinsCompletedSourcesAndRejectsChangedRows)
{
    for(bool self:{false,true})for(u32 mode:{1u,2u,3u})
    {
        WideCaptureHistory history;const auto old=CompleteWide(history,0);
        const u32 bank=self?0:1;
        const u32 control=(3u<<20)|(bank<<16)|(mode<<29)|7u|(9u<<8);
        history.Begin(DisplayCaptureLayout::Decode(control),control,0);
        CHECK_EQ(history.SourceB().Serial,old.Serial);
        history.BeginFrame();
        for(u32 y=0;y<192;++y)history.Record(control,y,mode!=1,y*512);
        CHECK(history.CanPublish());const auto result=history.Finish(true);
        CHECK(result);CHECK(result.Feedback);CHECK(result.Slot!=old.Slot);
    }
    for(u32 failure=0;failure<6;++failure)
    {
        WideCaptureHistory history;CHECK(CompleteWide(history));
        const u32 control=(3u<<20)|(1u<<16)|(2u<<29)|7u|(9u<<8)|(failure==0?1u<<25:0);
        history.Begin(DisplayCaptureLayout::Decode(control),control,failure==1?0x8000:failure==2?~0u:0u);
        for(u32 y=0;y<192;++y)
        {
            if(failure==3&&y==100)history.Invalidate(0,1);
            history.Record(control,y,failure!=4||y!=100,y*512+(failure==5&&y==100?512:0));
        }
        CHECK(!history.CanPublish());CHECK(!history.Finish(true));
    }
}

POLICY_TEST(WideFeedbackRestartRequiresSameBankComposedBlendAndExplicitProof)
{
    CHECK(CanRestartWideFeedback(2,true,false,7));
    CHECK(CanRestartWideFeedback(3,true,false,7));
    CHECK(!CanRestartWideFeedback(1,true,false,7));
    CHECK(!CanRestartWideFeedback(2,false,false,7));
    CHECK(!CanRestartWideFeedback(2,true,true,7));
    CHECK(!CanRestartWideFeedback(2,true,false,0));
    const u32 control=(3u<<20)|(2u<<29)|7u|(9u<<8);
    for(bool proved:{false,true})
    {
        WideCaptureHistory history;history.Begin(DisplayCaptureLayout::Decode(control),control,0,true);
        CHECK(history.NeedsDarkRestartProof());CHECK(!history.SourceB());
        for(u32 y=0;y<192;++y)history.Record(control,y,true,y*512);
        CHECK(history.CanPublish());const auto result=history.Finish(proved);
        CHECK_EQ(bool(result),proved);
        if(result){CHECK(!result.Feedback);CHECK_EQ(result.Control>>29,0u);}
    }
    for(u32 failure=0;failure<6;++failure)
    {
        WideCaptureHistory history;
        const u32 changed=control|(failure==0?1u<<24:failure==1?1u<<16:failure==2?1u<<25:0);
        history.Begin(DisplayCaptureLayout::Decode(changed),changed,failure==3?0x8000:0,failure!=4);
        for(u32 y=0;y<192;++y)history.Record(changed,y,failure!=5||y!=99,y*512);
        CHECK(!history.CanPublish());CHECK(!history.Finish(true));
    }
}

namespace
{
std::array<u16,512> CaptureSprites()
{
    std::array<u16,512> oam{};for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    for(u32 y=0;y<3;++y)for(u32 x=0;x<4;++x)
    {
        const u32 index=y*4+x;
        oam[index*4]=0xC00|y*64;oam[index*4+1]=0xC000|x*64;
        oam[index*4+2]=0xF000|y*256+x*8;
    }
    return oam;
}
}
POLICY_TEST(WideCapturedOBJRequiresACompleteOpaqueIdentityAssembly)
{
    const auto good=CaptureSprites();CHECK(IsWideCaptureOBJLayout(good.data(),0x20));
    for(u32 failure=0;failure<7;++failure)
    {
        auto oam=good;
        if(failure==0)oam[0]|=0x100;
        if(failure==1)oam[0]|=0x1000;
        if(failure==2)oam[1]|=0x1000;
        if(failure==3)oam[2]^=0x1000;
        if(failure==4)oam[2]++;
        if(failure==5)oam[0]=0x200;
        if(failure==6)oam[5]=oam[1];
        CHECK(!IsWideCaptureOBJLayout(oam.data(),0x20));
    }
}
POLICY_TEST(WideCapturedOBJPreservesWrappedYAndPriorityProof)
{
    auto oam=CaptureSprites(); // y=128 remains 128 rather than signed -128
    CHECK(IsWideCaptureOBJLayout(oam.data(),0x20));
    oam[12*4]=64;oam[12*4+1]=64;oam[12*4+2]=0;
    for(u32 i=0;i<12;++i)oam[i*4+2]|=1u<<10;
    CHECK(!IsWideCaptureOBJLayout(oam.data(),0x20));
    oam[12*4+2]|=2u<<10;CHECK(IsWideCaptureOBJLayout(oam.data(),0x20));
    oam[12*4]=224;CHECK(IsWideCaptureOBJLayout(oam.data(),0x20));
}

POLICY_TEST(NativeCompositionWideCaptureKeepsSeparateMargins)
{
    // Mario Kart captures BG0 3D plus a text BG and OBJ in Native Stack or
    // Postprocessing. The margin source still belongs to that frame.
    CHECK(CanRetainNativeCompositionWideSource(true, false, true, 3, 6, 0));
    CHECK(CanRetainNativeCompositionWideSource(true, false, true, 1, 6, 0));
    CHECK(CanRetainNativeCompositionWideSource(true, false, true, 15, 0x01010106, 0));
    // A 3D-only capture ignores the 2D layer configuration.
    CHECK(CanRetainNativeCompositionWideSource(true, true, false, 0, 0, 15));
    CHECK(!CanRetainNativeCompositionWideSource(false, true, true, 1, 6, 0));
    CHECK(!CanRetainNativeCompositionWideSource(false, false, true, 3, 6, 0));
    CHECK(!CanRetainNativeCompositionWideSource(true, false, false, 3, 6, 0));
    CHECK(!CanRetainNativeCompositionWideSource(true, false, true, 2, 6, 0));
    CHECK(!CanRetainNativeCompositionWideSource(true, false, true, 3, 6, 2));
    CHECK(!CanRetainNativeCompositionWideSource(true, false, true, 3, 0, 0));
    for (u32 type : {2u, 3u, 4u, 5u, 6u, 7u, 8u})
        for (int layer = 1; layer < 4; ++layer)
            CHECK(!CanRetainNativeCompositionWideSource(true, false, true,
                1u | (1u << layer), 6u | (type << (layer * 8)), 0));
    // Disabled layers do not contribute to the captured composition.
    CHECK(CanRetainNativeCompositionWideSource(true, false, true, 1, 0x08080806, 0));
}

POLICY_TEST(WideCaptureOverlapPreservesSourceCoordinates)
{
    for (int width : {258, 342, 448, 682, 768})
        for (int overlap : {0, 2})
            for (int scale : {1, 2, 4, 8, 16})
            {
                const WideCaptureStrips strips {width, overlap};
                const int nativeLeft = (width - 256) / 2;
                CHECK_EQ(strips.StripWidth(), nativeLeft + overlap);
                CHECK_EQ(strips.RightSource(), nativeLeft + 256 - overlap);
                CHECK_EQ(strips.RightSource() + strips.StripWidth(), width);
                // Every texel in either packed strip maps to its original
                // viewport position, including the retained native overlap.
                for (int p = 0; p < strips.PackedWidth() * scale; ++p)
                {
                    const bool right = p >= strips.StripWidth() * scale;
                    const int source = p + (right ? strips.Gap() * scale : 0);
                    CHECK(source >= 0 && source < width * scale);
                    CHECK_EQ(source - (right ? strips.Gap() * scale : 0), p);
                }
            }
}

POLICY_TEST(WideFeedbackRequiresTrackedUnshiftedHistory)
{
    CHECK(CanUseWideFeedbackSource(false, true, 0, true, false, 7, 7));
    CHECK(!CanUseWideFeedbackSource(false, true, 0, true, false, 7, 8));
    CHECK(!CanUseWideFeedbackSource(true, true, 0, true, false, 7, 7));
    CHECK(!CanUseWideFeedbackSource(false, false, 0, true, false, 7, 7));
    CHECK(!CanUseWideFeedbackSource(false, true, 1, true, false, 7, 7));
    CHECK(!CanUseWideFeedbackSource(false, true, 0, false, false, 7, 7));
}

POLICY_TEST(WideFeedbackRetainsSameBankImageButNeverInventsOne)
{
    CHECK(CanUseWideFeedbackSource(false, true, 0, true, true, 7, 8));
    CHECK(CanUseWideFeedbackSource(false, true, 0, true, true, 7, 0));
    CHECK(!CanUseWideFeedbackSource(false, true, 0, true, true, 0, 8));
    CHECK(!CanUseWideFeedbackSource(false, true, 0, true, false, 0, 0));
    CHECK(!CanUseWideFeedbackSource(false, true, 0, false, true, 7, 8));
    CHECK(!CanUseWideFeedbackSource(false, false, 0, true, true, 7, 8));
    CHECK(!CanUseWideFeedbackSource(false, true, 1, true, true, 7, 8));
}

POLICY_TEST(WideVRAMDisplayRequiresMatchingCompletedCapture)
{
    CHECK(CanPresentWideVRAMCapture(true, true, true, 7, 7, 0));
    CHECK(!CanPresentWideVRAMCapture(true, true, true, 7, 8, 0));
    CHECK(!CanPresentWideVRAMCapture(true, true, true, 0, 0, 0));
    CHECK(!CanPresentWideVRAMCapture(false, true, true, 7, 7, 0));
    CHECK(!CanPresentWideVRAMCapture(true, false, true, 7, 7, 0));
    CHECK(!CanPresentWideVRAMCapture(true, true, false, 7, 7, 0));
    CHECK(CanPresentWideVRAMCapture(true, true, true, 0, 0, 7));
    CHECK(!CanPresentWideVRAMCapture(true, false, true, 0, 0, 7));
    CHECK(!CanPresentWideVRAMCapture(false, true, true, 0, 0, 7));
    CHECK(!CanPresentWideVRAMCapture(true, true, false, 0, 0, 7));
}

POLICY_TEST(WideCaptureIgnoresOnlyEntirelyUnmappedDirectColorBitmaps)
{
    u32 mapping[32] = {};
    CHECK(IsUnmappedWideBitmap(5, mapping, 32));
    for (u32 type : {0u,1u,2u,3u,4u,6u,7u,8u})
        CHECK(!IsUnmappedWideBitmap(type, mapping, 32));
    for (int i = 0; i < 32; ++i)
    {
        mapping[i] = 4;
        CHECK(!IsUnmappedWideBitmap(5, mapping, 32));
        mapping[i] = 0;
    }
}
