// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "OBJArtworkSnapshot.h"
#include "ConnectedOBJSourcePlan.h"
#include "OBJReconstructionExtent.h"
#include "OBJAssemblyArtworkSnapshot.h"
#include <array>
#include <vector>
using namespace melonDS;

POLICY_TEST(WideConnectedOBJKeepsExplicitExtentCompleteCoverageAndByteRegion)
{
    std::array<u16,512> oam{};for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    for(u32 i=0;i<6;++i){oam[i*4]=(i/3)*64|0x2000;oam[i*4+1]=(i%3)*64|0xC000;oam[i*4+2]=4+(i%3)*16+(i/3)*256;}
    ConnectedOBJSourcePlan plan;plan.Update(oam.data(),0,true,false,128);
    for(u32 i=0;i<6;++i)CHECK_EQ(plan.Get(i).Region,0u);
    plan.Update(oam.data(),0,true,false,192);
    for(u32 i=0;i<6;++i){CHECK_EQ(plan.Get(i).Layout.Width,192u);CHECK_EQ(plan.Get(i).Layout.Height,128u);
        CHECK_EQ(plan.Get(i).Region,(i%3)*64|((i/3)*64<<8)|(192u<<16)|(128u<<24));}
    CHECK_EQ(OBJReconstructionBlocks(192,8),9u);CHECK_EQ(OBJReconstructionBlocks(128,8),4u);
    CHECK_EQ(OBJReconstructionExtent(8,192),192u);CHECK_EQ(OBJReconstructionBlocks(193,8),0u);
    oam[20]=0x200;plan.Update(oam.data(),0,true,false,192);
    for(u32 i=0;i<6;++i)CHECK_EQ(plan.Get(i).Region,0u);
    std::vector<u8> bytes(256*1024,0x11);VRAMUploadSnapshot memory;
    memory.Observe(bytes.data(),bytes.size(),NonStupidBitField<1024>(0,512));
    std::array<u16,256> palette{};palette[1]=31;
    auto layout=OBJSourceLayout::Decode(0,0,0,0);layout.Width=192;layout.Height=128;
    OBJArtworkSnapshot snapshot;CHECK(!snapshot.Decode(layout,memory,palette.data(),1,128));
    CHECK(snapshot.Decode(layout,memory,palette.data(),1,192));CHECK_EQ(snapshot.GetPixels().size(),192u*128u);
    CHECK(snapshot.Matches(layout,memory,palette.data(),1));
}

POLICY_TEST(LargeConnectedOBJAcceptsFourNative64SquarePiecesWithinExplicit128Bound)
{
    std::array<u16,512> oam{};for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    for(u32 i=0;i<4;++i){oam[i*4]=(i/2)*64|0x2000;oam[i*4+1]=(i%2)*64|0xC000;oam[i*4+2]=4+(i%2)*16+(i/2)*256;}
    ConnectedOBJSourcePlan plan;plan.Update(oam.data(),0,true);
    for(u32 i=0;i<4;++i)CHECK_EQ(plan.Get(i).Region,0u);
    plan.Update(oam.data(),0,true,false,128);
    for(u32 i=0;i<4;++i){CHECK_EQ(plan.Get(i).Layout.Width,128u);CHECK_EQ(plan.Get(i).Layout.Height,128u);
        CHECK_EQ(plan.Get(i).Region,(i%2)*64|((i/2)*64<<8)|(128u<<16)|(128u<<24));}
    oam[12]=0x200;plan.Update(oam.data(),0,true,false,128);
    for(u32 i=0;i<4;++i)CHECK_EQ(plan.Get(i).Region,0u);
}

POLICY_TEST(LargeConnectedOBJRequiresExplicitExtentAndCompleteCompatibleCoverage)
{
    std::array<u16,512> oam{};
    for(u32 i=0;i<128;++i){oam[i*4]=(i/16)*8;oam[i*4+1]=(i%16)*8;oam[i*4+2]=(i%16)+(i/16)*32;}
    ConnectedOBJSourcePlan plan;plan.Update(oam.data(),0,true);
    for(u32 i=0;i<128;++i)CHECK_EQ(plan.Get(i).Region,0u);
    plan.Update(oam.data(),0,true,false,128);
    for(u32 i=0;i<128;++i){
        CHECK_EQ(plan.Get(i).Region,(i%16)*8|((i/16)*8<<8)|(128u<<16)|(64u<<24));
        CHECK(plan.Get(i).Layout==plan.Get(0).Layout);
    }
    plan.Update(oam.data(),0,true); // Extent is part of the cached plan identity.
    for(u32 i=0;i<128;++i)CHECK_EQ(plan.Get(i).Region,0u);
    oam[127*4]=0x200;plan.Update(oam.data(),0,true,false,128);
    for(u32 i=0;i<128;++i)CHECK_EQ(plan.Get(i).Region,0u); // No guessed pairs from an incomplete component.
}

POLICY_TEST(LargeJoinedOBJDecoderKeepsDefaultNativeBoundsAndExactDependencies)
{
    std::vector<u8> bytes(256*1024,0x11);VRAMUploadSnapshot memory;
    memory.Observe(bytes.data(),bytes.size(),NonStupidBitField<1024>(0,512));
    std::array<u16,256> palette{};palette[1]=31;
    auto layout=OBJSourceLayout::Decode(0,0,0,0);layout.Width=layout.Height=128;layout.Stride=512;
    OBJArtworkSnapshot source;CHECK(!source.Decode(layout,memory,palette.data(),1));
    CHECK(source.Decode(layout,memory,palette.data(),1,128));
    CHECK_EQ(source.GetPixels().size(),128u*128u);
    for(u32 p:source.GetPixels())CHECK_EQ(p,0xFF00003Eu);
    CHECK(source.Matches(layout,memory,palette.data(),1));const auto retained=source.GetPixels();
    bytes[8191]=0x22;memory.Observe(bytes.data(),bytes.size(),NonStupidBitField<1024>(15,1));
    CHECK(!source.Matches(layout,memory,palette.data(),1));CHECK(source.GetPixels()==retained);
    CHECK(!source.Decode(layout,memory,palette.data(),1,129));
}

POLICY_TEST(OpaqueOBJArtworkKeepsOrderedMixedPaletteDependenciesAndImmutablePixels)
{
    std::vector<u8> bytes(256*1024);
    std::fill_n(bytes.data(),256,1);std::fill_n(bytes.data()+512,32,0x22);bytes[512]=0;
    std::fill_n(bytes.data()+1024,64,1);
    std::array<u16,256> palette{};std::array<u16,4096> extended{};
    palette[1]=0x7C00;palette[18]=31;extended[257]=0x3E0;
    OBJAssemblyLayout layout{16,16,{
        {{0,8,8,512,32,16,false,true},4,4},
        {{1,8,8,1024,64,256,true,true},4,4},
        {{1,16,16,0,128,0,false,true},0,0}}};
    VRAMUploadSnapshot memory;NonStupidBitField<1024> all(0,512);memory.Observe(bytes.data(),u32(bytes.size()),all);
    OBJAssemblyArtworkSnapshot art;CHECK(art.Decode(layout,memory,palette.data(),1,extended.data(),1));
    CHECK(art.Matches(layout,memory,palette.data(),1,extended.data(),1));
    std::vector<u32> front(64),middle(64),root(256);
    DecodeOBJSource(layout.Parts[0].Source,bytes.data(),u32(bytes.size()-1),palette.data(),nullptr,front.data(),8);
    DecodeOBJSource(layout.Parts[1].Source,bytes.data(),u32(bytes.size()-1),nullptr,extended.data(),middle.data(),8);
    DecodeOBJSource(layout.Parts[2].Source,bytes.data(),u32(bytes.size()-1),palette.data(),nullptr,root.data(),16);
    CHECK_EQ(art.GetPixels()[0],root[0]);CHECK_EQ(art.GetPixels()[4*16+4],middle[0]);
    CHECK_EQ(art.GetPixels()[5*16+5],front[9]);
    const auto retained=art.GetPixels();
    palette[200]=0x7FFF;CHECK(art.Matches(layout,memory,palette.data(),2,extended.data(),1));
    extended[257]^=31;CHECK(!art.Matches(layout,memory,palette.data(),2,extended.data(),2));
    CHECK(art.GetPixels()==retained);extended[257]^=31;
    palette[1]^=31;CHECK(!art.Matches(layout,memory,palette.data(),3,extended.data(),3));palette[1]^=31;
    auto reversed=layout;std::swap(reversed.Parts[0],reversed.Parts[1]);
    CHECK(!art.Matches(reversed,memory,palette.data(),4,extended.data(),3));
    OBJAssemblyArtworkSnapshot back;CHECK(back.Decode(reversed,memory,palette.data(),4,extended.data(),3));
    CHECK_EQ(back.GetPixels()[5*16+5],middle[9]);
    bytes[512]=0x33;NonStupidBitField<1024> dirty(1,1);memory.Observe(bytes.data(),u32(bytes.size()),dirty);
    CHECK(!art.Matches(layout,memory,palette.data(),4,extended.data(),3));CHECK(art.GetPixels()==retained);
}

POLICY_TEST(NestedOBJPlanSupportsOrdinarySpritesAndRetainsInterferenceBounds)
{
    std::array<u16,512> oam{};for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    oam[0]=4;oam[1]=4;oam[2]=16; // 8x8 centered in a 16x16 backing.
    oam[8]=0;oam[9]=0x4000;oam[10]=64;
    ConnectedOBJSourcePlan plan;plan.Update(oam.data(),0,true,true);
    CHECK_EQ(plan.GetNested().size(),1u);
    CHECK_EQ(plan.GetNested()[0].Root,2);
    CHECK_EQ(plan.GetNested()[0].Layout.Parts[0].X,4u);
    CHECK_EQ(plan.GetNested()[0].Layout.Parts.size(),2u);
    oam[4]=0x400|4;oam[5]=4; // A semi-transparent operator between child and root.
    plan.Update(oam.data(),0,true,true);
    CHECK(plan.GetNested().empty());
    oam[5]=100;plan.Update(oam.data(),0,true,true);
    CHECK_EQ(plan.GetNested().size(),1u);
    oam[1]|=0x1000;oam[9]|=0x1000;
    plan.Update(oam.data(),0,true,true);
    CHECK_EQ(plan.GetNested().size(),1u); // Matching ordinary horizontal flips.
}

POLICY_TEST(ExtendedOBJPlanSupportsNonAffineFlippedRunsAndFourPieceMaps)
{
    std::array<u16,512> oam{};
    for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    for(u32 i=0;i<4;++i){oam[i*4]=(i/2)*8;oam[i*4+1]=(i%2)*8;oam[i*4+2]=(i%2)+(i/2)*32;}
    ConnectedOBJSourcePlan plan;plan.Update(oam.data(),0);
    CHECK_EQ(plan.Get(0).Region,0u);
    plan.Update(oam.data(),0,true);
    for(u32 i=0;i<4;++i)
    {
        CHECK_EQ(plan.Get(i).Region,(i%2)*8|((i/2)*8<<8)|(16u<<16)|(16u<<24));
        CHECK(plan.Get(i).Layout==plan.Get(0).Layout);
    }
    // Three adjoining horizontally flipped pieces retain original local axes.
    oam[12]=0x200;
    for(u32 i=0;i<3;++i){oam[i*4]=0;oam[i*4+1]=0x1000+(2-i)*8;oam[i*4+2]=i;}
    plan.Update(oam.data(),0,true);
    CHECK_EQ(plan.Get(0).Layout.Width,24u);
    for(u32 i=0;i<3;++i){CHECK_EQ(plan.Get(i).Region&255,i*8);CHECK(plan.Get(i).Layout==plan.Get(0).Layout);}
    oam[5]^=0x1000;
    plan.Update(oam.data(),0,true);
    for(u32 i=0;i<3;++i)CHECK_EQ(plan.Get(i).Region,0u);
}

POLICY_TEST(ConnectedOBJPlanRejectsIneligibleNeighborsAndTracksOnlySourceControls)
{
    std::array<u16,512> oam{};
    for(u32 i=0;i<128;++i)oam[i*4]=0x200;
    oam[0]=oam[4]=0x100;oam[1]=31<<9;oam[5]=(31<<9)|8;oam[2]=4;oam[6]=5;
    oam[31*16+3]=oam[31*16+15]=256;
    ConnectedOBJSourcePlan plan;plan.Update(oam.data(),16);
    const auto original=plan.Get(0);
    CHECK(original.Region!=0);
    plan.Update(oam.data(),16|(1u<<16)|0xE180u);
    CHECK_EQ(plan.Get(0).Region,original.Region);
    CHECK(plan.Get(0).Layout==original.Layout);
    // A real address-boundary change invalidates the apparent adjacency.
    plan.Update(oam.data(),16|(1u<<20));
    CHECK_EQ(plan.Get(0).Region,0u);
    for(u16 attr0:{u16(0x500),u16(0x1100),u16(0)})
    {
        oam[4]=0x100;plan.Update(oam.data(),16);CHECK(plan.Get(0).Region!=0);
        oam[4]=attr0;plan.Update(oam.data(),16);
        CHECK_EQ(plan.Get(0).Region,0u);CHECK_EQ(plan.Get(1).Region,0u);
    }
    oam[4]=0x100;oam[5]=(30<<9)|8;plan.Update(oam.data(),16);
    CHECK_EQ(plan.Get(0).Region,0u);
    oam[5]=(31<<9)|8;plan.Update(oam.data(),16);
    CHECK_EQ(plan.Get(0).Region,original.Region);
    CHECK(plan.Get(0).Layout==original.Layout);
}

POLICY_TEST(ConnectedOBJSourcePlanUsesWholeOAMAndExactJoinedDependencies)
{
    std::array<u16,512> oam {};
    for (u32 i = 0; i < 128; ++i) oam[i*4] = 0x200;
    oam[0] = oam[4] = 0x100;
    oam[1] = 31 << 9; oam[5] = (31 << 9) | 8;
    oam[2] = 4; oam[6] = 5;
    oam[31*16+3] = oam[31*16+15] = 256;
    ConnectedOBJSourcePlan plan;
    plan.Update(oam.data(), 0);
    const auto a = plan.Get(0), b = plan.Get(1);
    CHECK_EQ(a.Region, (16u << 16) | (8u << 24));
    CHECK_EQ(b.Region, a.Region | 8u);
    CHECK(a.Layout == b.Layout);
    CHECK_EQ(a.Layout.Width, 16u);
    CHECK_EQ(a.Layout.Stride, 1024u);
    std::vector<u8> bytes(256*1024,0x11);
    std::fill_n(bytes.data()+160,32,0x22);
    VRAMUploadSnapshot memory;
    NonStupidBitField<1024> all(0,512);
    memory.Observe(bytes.data(),u32(bytes.size()),all);
    std::array<u16,256> palette {}; palette[1]=31; palette[2]=31<<10;
    OBJArtworkSnapshot joined, isolated;
    CHECK(joined.Decode(a.Layout,memory,palette.data(),1));
    auto original = OBJSourceLayout::Decode(oam[0],oam[1],oam[2],0);
    CHECK(isolated.Decode(original,memory,palette.data(),1));
    for (int member = 0; member < 2; ++member)
    {
        original = OBJSourceLayout::Decode(oam[member*4],oam[member*4+1],oam[member*4+2],0);
        std::vector<u32> pixels(64);
        DecodeOBJSource(original,bytes.data(),u32(bytes.size()-1),palette.data(),nullptr,pixels.data(),8);
        for (u32 y=0;y<8;++y) for(u32 x=0;x<8;++x)
            CHECK_EQ(joined.GetPixels()[y*16+x+member*8],pixels[y*8+x]);
    }
    const auto retained = joined.GetPixels();
    palette[2] = 31<<5;
    CHECK(!joined.Matches(a.Layout,memory,palette.data(),2));
    CHECK(isolated.Matches(OBJSourceLayout::Decode(oam[0],oam[1],oam[2],0),memory,palette.data(),2));
    CHECK(joined.GetPixels() == retained);
    // OAM changed between prefetches: a priority split breaks the plan.
    oam[6] |= 1u<<10;
    plan.Update(oam.data(),0);
    CHECK_EQ(plan.Get(0).Region,0u);
    CHECK_EQ(plan.Get(1).Region,0u);
    oam[6] = 5;
    plan.Update(oam.data(),0);
    CHECK(plan.Get(0).Layout == a.Layout);
    // Control-only changes must refresh the layout even with identical OAM.
    plan.Update(oam.data(),16);
    CHECK_EQ(plan.Get(0).Layout.Stride,32u);
    // A vertically adjacent member need not be visible on the same scanline.
    oam[0] = 0x100|248; oam[4] = 0x100;
    oam[5] = 31<<9; oam[6] = 36;
    plan.Update(oam.data(),0);
    CHECK_EQ(plan.Get(0).Region,(8u<<16)|(16u<<24));
    CHECK_EQ(plan.Get(1).Region,plan.Get(0).Region|(8u<<8));
    CHECK(plan.Get(0).Layout == plan.Get(1).Layout);
    // A third contiguous piece interrupts both edges, including across wrap.
    oam[8] = 0x100|8; oam[9] = 31<<9; oam[10] = 68;
    plan.Update(oam.data(),0);
    for (u32 i=0;i<3;++i) CHECK_EQ(plan.Get(i).Region,0u);
}

POLICY_TEST(OBJArtworkSnapshotsFollowUsedBytesAndPaletteWithoutHashApproximations)
{
    std::vector<u8> bytes(256*1024);bytes[0]=0x10;
    VRAMUploadSnapshot memory;
    const auto commit=[&](u32 offset)
    {
        NonStupidBitField<1024> dirty(offset/512,1);
        memory.FilterUnchanged(bytes.data(),u32(bytes.size()),dirty);
        for(auto it=dirty.Begin();it!=dirty.End();++it)if(*it<bytes.size()/512)memory.RecordUpload(bytes.data(),*it*512,512);
    };
    NonStupidBitField<1024> all(0,512);memory.FilterUnchanged(bytes.data(),u32(bytes.size()),all);
    memory.RecordUpload(bytes.data(),0,u32(bytes.size()));
    std::array<u16,256> palette{};palette[0]=0x1F;palette[1]=0x3E0;
    auto layout=OBJSourceLayout::Decode(0,0,0,0);
    OBJArtworkSnapshot artwork;
    CHECK(artwork.Decode(layout,memory,palette.data(),1));
    CHECK_EQ(artwork.OccupiedBounds().Left,1);
    CHECK_EQ(artwork.OccupiedBounds().Top,0);
    CHECK_EQ(artwork.OccupiedBounds().Right,2);
    CHECK_EQ(artwork.OccupiedBounds().Bottom,1);
    const auto original=artwork.GetPixels();
    CHECK(artwork.Matches(layout,memory,palette.data(),1));
    const u64 epoch=memory.GetEpoch();commit(0);
    CHECK_EQ(memory.GetEpoch(),epoch); // repeated identical writes do not invalidate
    bytes.back()=1;commit(u32(bytes.size()-512));
    CHECK(artwork.Matches(layout,memory,palette.data(),1));
    palette[200]=0x7FFF;
    CHECK(artwork.Matches(layout,memory,palette.data(),2));
    palette[1]=0x7C00;
    CHECK(!artwork.Matches(layout,memory,palette.data(),3));
    CHECK(artwork.GetPixels()==original); // queued revision remains immutable
    palette[1]=0x3E0;
    CHECK(artwork.Matches(layout,memory,palette.data(),4));
    palette[0]^=1;
    CHECK(!artwork.Matches(layout,memory,palette.data(),5)); // transparent RGB is reconstruction input
    palette[0]^=1;
    bytes[0]=0x11;commit(0);
    CHECK(!artwork.Matches(layout,memory,palette.data(),6));
    CHECK(artwork.GetPixels()==original);
    OBJArtworkSnapshot changed;CHECK(changed.Decode(layout,memory,palette.data(),6));
    CHECK_EQ(changed.OccupiedBounds().Left,0);
    CHECK_EQ(artwork.OccupiedBounds().Left,1); // pinned version retains the old footprint
    CHECK(changed.GetPixels()!=original);
    memory.Reset();
    CHECK(!changed.Matches(layout,memory,palette.data(),6));
    CHECK(!artwork.Decode(layout,memory,palette.data(),6));
}
