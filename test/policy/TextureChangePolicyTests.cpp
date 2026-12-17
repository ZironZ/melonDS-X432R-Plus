// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "TextureChangePolicy.h"
#include "TextureSourceHash.h"
#include "TextureSourceSnapshot.h"
#include <vector>
using namespace melonDS;

POLICY_TEST(TextureChangeHistoryPreservesQualifiedGLTransitions)
{
    TextureChangeHistory history;
    history.RecordInvalidation(1); history.RecordInvalidation(7);
    CHECK(!history.UseFallback(7));
    history.RecordInvalidation(13);
    CHECK(history.UseFallback(13)); // Each successive invalidation is within six frames.
    CHECK(history.UseFallback(25)); // Cooldown includes its twelfth frame.
    CHECK(!history.UseFallback(26));
    history.SecondaryCacheReuseSeen=true;
    CHECK(history.IsHot(14)); CHECK(!history.UseFallback(14));
    history.RecordInvalidation(26);
    CHECK(!history.Hot); CHECK(!history.SecondaryCacheReuseSeen);
    history.RecordInvalidation(33); // Outside the burst window restarts the count.
    CHECK_EQ(history.BurstCount,1u);
}

POLICY_TEST(TextureSourceRangeHashPreservesGLRepeatedWrapContract)
{
    const u8 data[8]{1,2,3,4,5,6,7,8};
    u64 expected=XXH64(data+6,2,0);
    expected=XXH64(data,8,expected);expected=XXH64(data,2,expected);
    CHECK_EQ(HashTextureSourceRange(data,8,6,12),expected);
    CHECK_EQ(HashTextureSourceRange(nullptr,8,0,0),0u);
}

POLICY_TEST(TextureChangeContentIsIndependentOfConservativeResourceStamps)
{
    std::vector<u8> texture(512*1024),palette(128*1024);
    VRAMUploadSnapshot tex,pal;
    NonStupidBitField<1024> allTexture(0,1024),textureDirty(0,1);
    NonStupidBitField<256> allPalette(0,256),paletteDirty(0,1);
    tex.Observe(texture.data(),u32(texture.size()),allTexture);
    pal.Observe(palette.data(),u32(palette.size()),allPalette);
    const auto layout=TextureSourceLayout::Decode(1u<<26,0);
    TextureSourceSnapshot snapshot;CHECK(snapshot.Capture(layout,tex,pal));
    const auto before=HashTextureSourceContent(layout,texture.data(),palette.data());
    texture[256]=91;tex.Observe(texture.data(),u32(texture.size()),textureDirty);
    CHECK(!snapshot.Matches(tex,pal)); // Required conservative image invalidation remains intact.
    CHECK(HashTextureSourceContent(layout,texture.data(),palette.data())==before);
    palette[128]=29;pal.Observe(palette.data(),u32(palette.size()),paletteDirty);
    CHECK(HashTextureSourceContent(layout,texture.data(),palette.data())==before);
    texture[0]=1;
    CHECK(HashTextureSourceContent(layout,texture.data(),palette.data())!=before);
    texture[0]=0;palette[0]=1;
    CHECK(HashTextureSourceContent(layout,texture.data(),palette.data())!=before);
}

POLICY_TEST(CompressedChangeContentTracksSelectedPaletteWordsAndWrap)
{
    std::vector<u8> texture(512*1024),palette(128*1024);
    auto layout=TextureSourceLayout::Decode(5u<<26,0);
    for(u32 mode=0;mode<4;++mode)
    {
        for(u32 block=0;block<4;++block)texture[0x20000+block*2+1]=u8(mode<<6);
        const auto before=HashTextureSourceContent(layout,texture.data(),palette.data());
        palette[16]^=1;
        CHECK(HashTextureSourceContent(layout,texture.data(),palette.data())==before);
        palette[0]^=1;
        CHECK(HashTextureSourceContent(layout,texture.data(),palette.data())!=before);
    }
    layout=TextureSourceLayout::Decode(5u<<26,0x1FFF);
    for(u32 block=0;block<4;++block){texture[0x20000+block*2]=3;texture[0x20000+block*2+1]=0x80;}
    const auto before=HashTextureSourceContent(layout,texture.data(),palette.data());
    palette[32]^=1;
    CHECK(HashTextureSourceContent(layout,texture.data(),palette.data())==before);
    palette[0]^=1;
    CHECK(HashTextureSourceContent(layout,texture.data(),palette.data())!=before);
}
