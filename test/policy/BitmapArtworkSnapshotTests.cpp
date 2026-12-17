// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "BitmapArtworkSnapshot.h"
using namespace melonDS;

POLICY_TEST(LargeBitmapLayoutsIgnoreExtendedBaseAndDirectColorFields)
{
    constexpr u32 dimensions[][2] = {{512,1024},{1024,512},{512,256},{512,512}};
    for (u32 size = 0; size < 4; ++size) for (u32 fields : {0u,0x3FFFu})
    {
        const auto layout = ExtendedBitmapLayout::DecodeLarge((size << 14) | fields);
        CHECK_EQ(layout.Width, dimensions[size][0]);
        CHECK_EQ(layout.Height, dimensions[size][1]);
        CHECK_EQ(1u << layout.RowShift, layout.Width);
        CHECK_EQ(layout.MapOffset, 0u);
    }
}

POLICY_TEST(LargeIndexedBitmapsDecodeEveryPixelAcrossPhysicalVRAMAliases)
{
    std::array<u16,256> palette {};
    for (u32 i = 0; i < palette.size(); ++i) palette[i] = u16(i * 719 + 0x8000);
    for (u32 byteSize : {128u*1024,512u*1024})
    {
        std::vector<u8> bytes(byteSize);
        for (u32 i = 0; i < byteSize; ++i) bytes[i] = u8(i*37 ^ (i>>8) ^ (i>>17));
        VRAMUploadSnapshot memory;
        NonStupidBitField<1024> dirty(0,byteSize/512);
        memory.Observe(bytes.data(),byteSize,dirty);
        for (u32 size = 0; size < 4; ++size)
        {
            const auto layout = ExtendedBitmapLayout::DecodeLarge(size << 14);
            BitmapArtworkSnapshot source;
            CHECK(source.Decode(layout,memory,false,palette.data(),1));
            const auto saved = source.GetPixels();
            CHECK_EQ(saved.size(),size_t(layout.Width*layout.Height));
            for (u32 i = 0; i < saved.size(); ++i)
            {
                const u32 index = bytes[i & (byteSize-1)];
                CHECK_EQ(saved[i],PackBGOBJColor(palette[index],0)|(index?0xFF000000u:0u));
            }
            CHECK(source.Matches(layout,memory,false,palette.data(),1));
            bytes.back() ^= 0xFF;
            memory.Observe(bytes.data(),byteSize,dirty);
            if (layout.Width*layout.Height >= byteSize)
                CHECK(!source.Matches(layout,memory,false,palette.data(),1));
            else CHECK(source.Matches(layout,memory,false,palette.data(),1));
            CHECK(source.GetPixels()==saved);
            if (size < 2) CHECK(!source.Decode(layout,memory,true));
        }
    }
}

POLICY_TEST(IndexedBitmapSnapshotsFollowUsedPaletteColorsIncludingTransparentRGB)
{
    std::vector<u8> bytes(128 * 1024, 3);
    bytes[1] = 0;
    VRAMUploadSnapshot memory;
    NonStupidBitField<1024> dirty(0, 256);
    memory.Observe(bytes.data(), u32(bytes.size()), dirty);
    std::array<u16, 256> palette {};
    palette[0] = 0x801F; palette[3] = 0x83E0;
    const auto layout = ExtendedBitmapLayout::Decode(0);
    BitmapArtworkSnapshot source;
    CHECK(source.Decode(layout, memory, false, palette.data(), 1));
    const auto saved = source.GetPixels();
    CHECK_EQ(saved[0], 0xFF003F00u); // palette bit 15 contributes low green
    CHECK_EQ(saved[1], 0x0000013Eu); // transparent RGB remains reconstruction input
    CHECK(source.Matches(layout, memory, false, palette.data(), 1));
    CHECK(!source.Matches(layout, memory)); // direct/indexed interpretations cannot alias
    bytes.back() ^= 1;
    memory.Observe(bytes.data(), u32(bytes.size()), dirty);
    CHECK(source.Matches(layout, memory, false, palette.data(), 1));
    palette[100] = 0xFFFF;
    CHECK(source.Matches(layout, memory, false, palette.data(), 2));
    palette[0] ^= 1;
    CHECK(!source.Matches(layout, memory, false, palette.data(), 3));
    CHECK(source.GetPixels() == saved);
    palette[0] ^= 1; palette[3] ^= 0x4000;
    CHECK(!source.Matches(layout, memory, false, palette.data(), 4));
    CHECK(source.Decode(layout, memory, false, palette.data(), 4));
    CHECK(source.GetPixels() != saved);
}

POLICY_TEST(BitmapArtworkSnapshotsTrackWrappedSourcesWithoutChangingQueuedPixels)
{
    for (u32 byteSize : {128u * 1024, 512u * 1024})
    {
        std::vector<u8> bytes(byteSize);
        for (u32 i = 0; i < byteSize; ++i) bytes[i] = u8(i * 31 + (i >> 8));
        VRAMUploadSnapshot memory;
        NonStupidBitField<1024> all(0, byteSize / 512);
        memory.Observe(bytes.data(), byteSize, all);
        for (u32 size = 0; size < 4; ++size)
        {
            const auto layout = ExtendedBitmapLayout::Decode((size << 14) | 0x1F00);
            BitmapArtworkSnapshot artwork;
            CHECK(artwork.Decode(layout, memory));
            CHECK(artwork.Matches(layout, memory));
            const auto saved = artwork.GetPixels();
            CHECK_EQ(saved.size(), size_t(layout.Width * layout.Height));
            for (u32 i : {0u, layout.Width - 1, layout.Width * layout.Height - 1})
            {
                const u32 address = (layout.MapOffset + i * 2) & (byteSize - 1);
                const u16 value = bytes[address] | (u16(bytes[(address + 1) & (byteSize - 1)]) << 8);
                const u32 expected = ((value & 31) << 1) | (((value >> 5) & 31) << 9) |
                    (((value >> 10) & 31) << 17) | ((value & 0x8000) ? 0xFF000000u : 0u);
                CHECK_EQ(saved[i], expected);
            }
            const u32 changed = layout.MapOffset & (byteSize - 1);
            bytes[changed] ^= 1;
            memory.Observe(bytes.data(), byteSize, all);
            CHECK(!artwork.Matches(layout, memory));
            CHECK(artwork.GetPixels() == saved);
            CHECK(artwork.Decode(layout, memory));
            CHECK(artwork.GetPixels() != saved);
            memory.Reset();
            CHECK(!artwork.Matches(layout, memory));
            CHECK(!artwork.Decode(layout, memory));
            all.SetRange(0, byteSize / 512);
            memory.Observe(bytes.data(), byteSize, all);
        }
    }
}
