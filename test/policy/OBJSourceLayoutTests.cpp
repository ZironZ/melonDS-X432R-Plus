// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "OBJSourceLayout.h"
#include "OBJSourceDecoder.h"
#include <array>
using namespace melonDS;

POLICY_TEST(OBJSourceLayoutsPreserveTileRowsAndMappingBoundaries)
{
    auto s=OBJSourceLayout::Decode(0,0x4000,0xA155,0);
    CHECK_EQ(s.Width,16u);CHECK_EQ(s.Height,16u);
    CHECK_EQ(s.Base,0x2AA0u);CHECK_EQ(s.Stride,1024u);CHECK_EQ(s.PaletteBase,160u);
    CHECK_EQ(OBJSourceAddress(s.Format,s.Base,s.Stride,7,7),0x2ABFu);
    CHECK_EQ(OBJSourceAddress(s.Format,s.Base,s.Stride,8,0),0x2AC0u);
    CHECK_EQ(OBJSourceAddress(s.Format,s.Base,s.Stride,0,8),0x2EA0u);
    s=OBJSourceLayout::Decode(0,0x4000,0xA155,16|(2u<<20));
    CHECK_EQ(s.Base,0xAA80u);CHECK_EQ(s.Stride,64u);
    CHECK_EQ(OBJSourceAddress(s.Format,s.Base,s.Stride,0,8),0xAAC0u);
    CHECK_EQ(OBJSourceIndex(0,0xA5,0),5u);CHECK_EQ(OBJSourceIndex(0,0xA5,1),10u);
    CHECK_EQ(OBJSourceIndex(1,0xA5,1),165u);

    s=OBJSourceLayout::Decode(0x2000,0x4000,0xF155,16|(1u<<31));
    CHECK_EQ(s.Format,1u);CHECK_EQ(s.Stride,128u);
    CHECK(s.ExtendedPalette);CHECK_EQ(s.PaletteBase,3840u);
    CHECK_EQ(OBJSourceAddress(s.Format,s.Base,s.Stride,7,7),0x2ADFu);
    CHECK_EQ(OBJSourceAddress(s.Format,s.Base,s.Stride,8,0),0x2AE0u);
    CHECK_EQ(OBJSourceAddress(s.Format,s.Base,s.Stride,0,8),0x2B20u);
    s=OBJSourceLayout::Decode(0x2000,0x4000,0xF155,16);
    CHECK(!s.ExtendedPalette);CHECK_EQ(s.PaletteBase,0u);
}

POLICY_TEST(OBJBitmapLayoutsPreserveStrideWrapAndReservedMapping)
{
    auto s=OBJSourceLayout::Decode(0xC00,0xC000,0xFFFF,0);
    CHECK_EQ(s.Format,2u);CHECK_EQ(s.Base,0x1F8F0u);CHECK_EQ(s.Stride,256u);
    CHECK_EQ(OBJSourceAddress(2,s.Base,s.Stride,8,1),0x1FA00u);
    s=OBJSourceLayout::Decode(0xC00,0xC000,0xFFFF,0x20);
    CHECK_EQ(s.Base,0x1F1F0u);CHECK_EQ(s.Stride,512u);
    s=OBJSourceLayout::Decode(0xC00,0xC000,0xFFFF,0x40);
    CHECK(s.Valid);CHECK_EQ(s.Base,0x1FF80u);CHECK_EQ(s.Stride,128u);
    CHECK_EQ(OBJSourceAddress(2,s.Base,s.Stride,0,1)&0x1FFFF,0u);
    s=OBJSourceLayout::Decode(0xC00,0xC000,0xFFFF,0x40|(1u<<22));
    CHECK_EQ(s.Base,0x3FF00u);
    CHECK(!OBJSourceLayout::Decode(0xC00,0xC000,0xFFFF,0x60).Valid);
}

POLICY_TEST(OBJSourceDecodingPreservesTransparencyPaletteAndNativePrecision)
{
    std::array<u8,512> bytes{};
    std::array<u16,256> palette{};
    std::array<u16,4096> extended{};
    std::array<u32,64> pixels{};
    auto s=OBJSourceLayout::Decode(0,0,0x2000,0);
    bytes[0]=0x10;palette[32]=0x001F;palette[33]=0x7FFF;
    DecodeOBJSource(s,bytes.data(),511,palette.data(),extended.data(),pixels.data(),8);
    CHECK_EQ(pixels[0],0x0000003Eu);CHECK_EQ(pixels[1],0xFF3E3E3Eu);
    s=OBJSourceLayout::Decode(0x2000,0,0xF000,1u<<31);
    bytes[0]=1;extended[3841]=0x3E0;
    DecodeOBJSource(s,bytes.data(),511,palette.data(),extended.data(),pixels.data(),8);
    CHECK_EQ(pixels[0],0xFF003E00u);CHECK_EQ(pixels[1],0u);
    s=OBJSourceLayout::Decode(0xC00,0,0,0x40);
    bytes[0]=0x1F;bytes[1]=0;bytes[2]=0x1F;bytes[3]=0x80;
    DecodeOBJSource(s,bytes.data(),511,palette.data(),extended.data(),pixels.data(),8);
    CHECK_EQ(pixels[0],0x0000003Eu);CHECK_EQ(pixels[1],0xFF00003Eu);
}
