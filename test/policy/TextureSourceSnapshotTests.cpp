// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "TextureSourceSnapshot.h"
#include <vector>
using namespace melonDS;

POLICY_TEST(TextureSourceLayoutsCoverEveryNativeFormatAndCompressedAuxiliaryStorage)
{
    constexpr u32 bytes[8]={0,64,16,32,64,16,64,128};
    constexpr u32 palettes[8]={0,64,8,32,512,128*1024,16,0};
    for(u32 format=0;format<8;++format)
    {
        const auto layout=TextureSourceLayout::Decode((format<<26)|0xC00F0003,0x3FFF);
        CHECK_EQ(layout.Format,format);CHECK_EQ(layout.Width,8u);CHECK_EQ(layout.Height,8u);
        CHECK_EQ(layout.NormalizedParam,(format<<26)|3u);
        CHECK_EQ(layout.Texture[0].Address,24u);CHECK_EQ(layout.Texture[0].Bytes,bytes[format]);
        CHECK_EQ(layout.Palette.Bytes,palettes[format]);
        if(format&&format!=7)CHECK_EQ(layout.Palette.Address,format==2?0x1FFF8u:0x1FFF0u);
    }
    const auto compressed=TextureSourceLayout::Decode((5u<<26)|0xBFFF,0);
    CHECK_EQ(compressed.Texture[0].Address,0x5FFF8u);
    CHECK_EQ(compressed.Texture[1].Address,0x3FFFCu);CHECK_EQ(compressed.Texture[1].Bytes,8u);
    const auto large=TextureSourceLayout::Decode((7u<<26)|(7u<<20)|(7u<<23),0);
    CHECK_EQ(large.Width,1024u);CHECK_EQ(large.Height,1024u);
    CHECK_EQ(large.Texture[0].Bytes,2u*1024*1024);
}

POLICY_TEST(TextureSnapshotsRetainUnchangedSourcesAndInvalidateWrappedUsedBytes)
{
    std::vector<u8> texels(512*1024),colors(128*1024);
    VRAMUploadSnapshot texture,palette;
    NonStupidBitField<1024> noTextureWrites;
    NonStupidBitField<256> noPaletteWrites;
    CHECK(texture.Observe(texels.data(),u32(texels.size()),noTextureWrites));
    CHECK(palette.Observe(colors.data(),u32(colors.size()),noPaletteWrites));
    TextureSourceSnapshot snapshot;
    const auto layout=TextureSourceLayout::Decode((3u<<26)|0xFFFF,0x1FFF);
    CHECK(snapshot.Capture(layout,texture,palette));
    CHECK(snapshot.Matches(texture,palette));
    NonStupidBitField<1024> dirtyTexture(1,1);
    texels[512]=1;CHECK(texture.Observe(texels.data(),u32(texels.size()),dirtyTexture));
    CHECK(snapshot.Matches(texture,palette));
    const u64 epoch=texture.GetEpoch();
    CHECK(!texture.Observe(texels.data(),u32(texels.size()),dirtyTexture));
    CHECK_EQ(texture.GetEpoch(),epoch);
    NonStupidBitField<256> dirtyPalette(1,1);
    colors[512]=1;CHECK(palette.Observe(colors.data(),u32(colors.size()),dirtyPalette));
    CHECK(snapshot.Matches(texture,palette));
    colors[0]=1;dirtyPalette=NonStupidBitField<256>(0,1);
    CHECK(palette.Observe(colors.data(),u32(colors.size()),dirtyPalette));
    CHECK(!snapshot.Matches(texture,palette)); // palette wraps from 0x1FFF0
    CHECK(snapshot.Capture(layout,texture,palette));
    texels[0]=1;dirtyTexture=NonStupidBitField<1024>(0,1);
    CHECK(texture.Observe(texels.data(),u32(texels.size()),dirtyTexture));
    CHECK(!snapshot.Matches(texture,palette)); // texels wrap from 0x7FFF8
    CHECK(snapshot.Capture(layout,texture,palette));
    texture.Reset();
    CHECK(!snapshot.Matches(texture,palette));
    CHECK(texture.Observe(texels.data(),u32(texels.size()),noTextureWrites));
    CHECK(snapshot.Capture(layout,texture,palette));
}

POLICY_TEST(TextureSnapshotsIncludeCompressedDescriptorsAndIgnoreUnusedBitmapPalettes)
{
    std::vector<u8> texels(512*1024),colors(128*1024);
    VRAMUploadSnapshot texture,palette;
    NonStupidBitField<1024> dirtyTexture;
    NonStupidBitField<256> dirtyPalette;
    texture.Observe(texels.data(),u32(texels.size()),dirtyTexture);
    palette.Observe(colors.data(),u32(colors.size()),dirtyPalette);
    TextureSourceSnapshot compressed,bitmap,large;
    CHECK(compressed.Capture(TextureSourceLayout::Decode((5u<<26)|0xBFFF,0),texture,palette));
    CHECK(bitmap.Capture(TextureSourceLayout::Decode((7u<<26)|0x20,0),texture,palette));
    CHECK(large.Capture(TextureSourceLayout::Decode((7u<<26)|(7u<<20)|(7u<<23),0),texture,palette));
    colors.back()=1;dirtyPalette[255]=true;
    palette.Observe(colors.data(),u32(colors.size()),dirtyPalette);
    CHECK(compressed.Matches(texture,palette)); // descriptors select palette block zero
    CHECK(bitmap.Matches(texture,palette));
    CHECK(compressed.Capture(TextureSourceLayout::Decode((5u<<26)|0xBFFF,0),texture,palette));
    texels[0x40000]=1;dirtyTexture[0x40000/512]=true;
    texture.Observe(texels.data(),u32(texels.size()),dirtyTexture);
    CHECK(!compressed.Matches(texture,palette)); // descriptor crosses 0x3FFFF
    CHECK(bitmap.Matches(texture,palette));
    CHECK(!large.Matches(texture,palette)); // larger than VRAM covers every block
}

POLICY_TEST(CompressedTextureSnapshotsTrackEveryDescriptorModeAndWrappedPaletteBlocks)
{
    constexpr u32 consumed[4]={6,4,8,4};
    for(u32 mode=0;mode<4;++mode)
    {
        std::vector<u8> texels(512*1024),colors(128*1024);
        VRAMUploadSnapshot texture,palette;
        NonStupidBitField<1024> dirtyTexture;
        NonStupidBitField<256> dirtyPalette;
        const auto layout=TextureSourceLayout::Decode(5u<<26,0x1FFF);
        for(u32 i=0;i<layout.Texture[1].Bytes;i+=2)
        {
            // First descriptor uses address 0x1FFFC, the other three wrap
            // farther forward to the second palette block after zero.
            const u16 descriptor=(mode<<14)|(i?0x84:3);
            texels[layout.Texture[1].Address+i]=descriptor&255;
            texels[layout.Texture[1].Address+i+1]=descriptor>>8;
        }
        const auto block=CompressedTextureBlockLayout::Decode(layout.Palette.Address,u16((mode<<14)|3));
        CHECK_EQ(block.PaletteAddress,0x1FFFCu);CHECK_EQ(block.PaletteBytes,consumed[mode]);CHECK_EQ(block.Mode,mode);
        texture.Observe(texels.data(),u32(texels.size()),dirtyTexture);
        palette.Observe(colors.data(),u32(colors.size()),dirtyPalette);
        TextureSourceSnapshot snapshot;CHECK(snapshot.Capture(layout,texture,palette));
        colors[1024]=1;dirtyPalette[2]=true;
        palette.Observe(colors.data(),u32(colors.size()),dirtyPalette);
        CHECK(snapshot.Matches(texture,palette));
        colors[0]=1;dirtyPalette.Clear();dirtyPalette[0]=true;
        palette.Observe(colors.data(),u32(colors.size()),dirtyPalette);
        // Only modes 0 and 2 consume entries beyond the end of the window.
        CHECK_EQ(snapshot.Matches(texture,palette),mode==1||mode==3);
        CHECK(snapshot.Capture(layout,texture,palette));
        colors[0x200]=1;dirtyPalette.Clear();dirtyPalette[1]=true;
        palette.Observe(colors.data(),u32(colors.size()),dirtyPalette);
        CHECK(!snapshot.Matches(texture,palette)); // a different descriptor's range
        CHECK(snapshot.Capture(layout,texture,palette));
        colors[0x1FFFC]=1;dirtyPalette.Clear();dirtyPalette[255]=true;
        palette.Observe(colors.data(),u32(colors.size()),dirtyPalette);
        CHECK(!snapshot.Matches(texture,palette));
    }
}
