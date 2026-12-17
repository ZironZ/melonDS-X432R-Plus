// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "BitmapRowSampling.h"
#include "MovieCoverage.h"
#include "PixelCenterSampling.h"
using namespace melonDS;

POLICY_TEST(OpaqueMovieRequiresEveryPixelAndAnEmptySubtitleRow)
{
    std::vector<u8> memory(128 * 1024);
    const u32 last = memory.size() - 512;
    std::fill(memory.begin() + last, memory.end(), 0xff);
    CHECK_EQ(MovieCoverage::OpaqueRow(memory.data(), memory.size(), last), true);
    CHECK_EQ(MovieCoverage::OpaqueRow(memory.data(), memory.size(), last + 2), false);
    for (u32 x = 0; x < 256; ++x)
    {
        memory[last + x*2 + 1] = 0x7f;
        CHECK_EQ(MovieCoverage::OpaqueRow(memory.data(), memory.size(), last), false);
        memory[last + x*2 + 1] = 0xff;
    }

    for (u32 type : {0u, 1u})
    {
        const TiledBGSourceLayout text {512, 512, type, 0, 16384, 0, 0};
        const u32 map = text.MapAddress(504, 256);
        memory[map] = 3;
        memory[map + 1] = 0x0c; // Both flips, bottom-right screen block.
        const u32 dot = text.TileOffset + (3*8 + 7) * (type ? 8 : 4);
        CHECK_EQ(MovieCoverage::EmptyTextRow(memory.data(), memory.size(), text, 256), true);
        memory[dot] = 1;
        CHECK_EQ(MovieCoverage::EmptyTextRow(memory.data(), memory.size(), text, 256), false);
        CHECK_EQ(MovieCoverage::EmptyTextRow(memory.data(), memory.size(), text, 257), true);
        memory[dot] = 0;
        VRAMUploadSnapshot missing;
        CHECK_EQ(MovieCoverage::EmptyTextRow(memory.data(), memory.size(), text, 256, &missing), false);
    }
}

POLICY_TEST(SpriteMosaicVerticalClampMatchesOpenGLBeforeTransform)
{
    for(s32 scale:{1,2,3,4})for(s32 row=-64;row<128;++row)for(s32 sub=0;sub<scale;++sub)
        for(s32 minimum:{-32,0})for(s32 delta:{-15,0,1,7,15})for(s32 derivative:{-384,0,256,511})
        {
            const s32 original=row*scale*2+sub*2+1,lower=minimum*scale*2;
            const s32 shifted=original-delta*scale*2;
            const s32 expected=original<lower?original:std::max(lower,shifted);
            CHECK_EQ(SpriteMosaicNumerator(12345,derivative,original,lower,delta,scale),
                12345+derivative*(expected-original));
            const float coordinate=float(original)/float(scale*2);
            const float old=coordinate<minimum?coordinate:std::max(float(minimum),coordinate-float(delta));
            CHECK_EQ(SpriteMosaicCoordinate(coordinate,float(minimum),delta),old);
        }
}

POLICY_TEST(AffineMosaicKeepsTheFirstTransformedSampleOnTheCaptureGrid)
{
    for(s32 scale:{2,3,4}) for(s32 origin:{-65537,-257,-1,0,129,65535})
    for(s32 step:{-384,0,64,256,511}) for(s32 size:{0,1,7,15})
    for(s32 x=0;x<256;++x)
    {
        const s32 block=x-HorizontalMosaicPhase(x,size);
        const s32 position=origin+step*block;
        const s32 native=FloorAffineSample(position,256);
        const s32 phase=((position-native*256)*scale)/256;
        const s32 first=x/(size+1)*(size+1);
        CHECK_EQ(native*scale+phase,FloorAffineSample((origin+step*first)*scale,256));
    }
    CHECK_EQ(FloorAffineSample((-2147483647-1),3),-715827883);
}

POLICY_TEST(AffineSourceWrappingHandlesNegativeCoordinatesAndNonPowerOfTwoEnhancedGrids)
{
    for(s32 scale=1;scale<=4;++scale)for(s32 width:{128,256,512})
    {
        const s32 extent=scale*width;
        for(s32 value:{(-2147483647-1),-65537,-769,-768,-767,-3,-1,0,1,255,767,768,769,2147483647})
        {
            const s32 expected=s32((s64(value)%extent+extent)%extent);
            CHECK_EQ(WrapAffineSample(value,extent),expected);
        }
    }
}

POLICY_TEST(CapturedBitmapMosaicAdmitsOnlyNativeAndOpenGLEquivalentUnitSampling)
{
    for (u32 size=0;size<16;++size)
    {
        for (s32 x=0;x<256;++x) CHECK_EQ(HorizontalMosaicPhase(x,size),x%s32(size+1));
        CHECK(CaptureBitmapMosaicEligible(true,size,-256,256,256,0,0,256));
        if (!size) continue;
        CHECK(!CaptureBitmapMosaicEligible(true,size,1,0,256,0,0,256));
        CHECK(!CaptureBitmapMosaicEligible(true,size,0,1,256,0,0,256));
        for (u32 axis=0;axis<4;++axis)
        {
            s32 m[4]={256,0,0,256};m[axis]+=64;
            CHECK(!CaptureBitmapMosaicEligible(true,size,0,0,m[0],m[1],m[2],m[3]));
            CHECK(CaptureBitmapMosaicEligible(false,size,0,0,m[0],m[1],m[2],m[3]));
        }
    }
}
POLICY_TEST(BitmapRowsPreserveExactNativeSamplingAndRejectOtherGeometry)
{
    for (u32 type : {4u,5u})
    {
        BitmapRowSampling row{type,256,256,16384,0,0,256,0,0,1,false};
        const u32 stride = type == 5 ? 512 : 256;
        for (int y : {0,1,191,255,256,3840,65535})
        {
            row.Y=y;
            CHECK_EQ(BitmapRowSourceAddress(row, 256*1024), 16384+(y>>8)*stride);
        }
        row.Y=0;
        for (int field=0; field<10; ++field)
        {
            auto changed=row;
            switch(field) {
            case 0: changed.Type=3; break;
            case 1: changed.Width=512; break;
            case 2: changed.Height=128; break;
            case 3: changed.X=1; break;
            case 4: changed.Y=-1; break;
            case 5: changed.A=255; break;
            case 6: changed.B=1; break;
            case 7: changed.C=1; break;
            case 8: changed.D=2; break;
            case 9: changed.Mosaic=true; break;
            }
            CHECK_EQ(BitmapRowSourceAddress(changed,256*1024),-1);
        }
        row.D=0; CHECK_EQ(BitmapRowSourceAddress(row,256*1024),16384);
        row.D=-1; CHECK_EQ(BitmapRowSourceAddress(row,256*1024),-1);
        row.D=1; row.Y=65536; CHECK_EQ(BitmapRowSourceAddress(row,256*1024),-1);
        row.Y=0; row.MapOffset=128*1024-stride;
        CHECK_EQ(BitmapRowSourceAddress(row,128*1024),128*1024-stride);
        row.MapOffset++; CHECK_EQ(BitmapRowSourceAddress(row,128*1024),-1);
        row.MapOffset=0xFFFFFF00; CHECK_EQ(BitmapRowSourceAddress(row,128*1024),-1);
    }
}

POLICY_TEST(BitmapRowsRespectTheMainAndSubEngineAddressSpaces)
{
    for (u32 type : {4u, 5u})
    {
        const u32 stride = type == 5 ? 512 : 256;
        BitmapRowSampling row{type, 256, 256, 256 * 1024, 0, 255 * 256,
                              256, 0, 0, 1, false};
        CHECK_EQ(BitmapRowSourceAddress(row, 512 * 1024), 256 * 1024 + 255 * stride);
        CHECK_EQ(BitmapRowSourceAddress(row, 128 * 1024), -1);
        row.MapOffset = 512 * 1024 - 256 * stride;
        CHECK_EQ(BitmapRowSourceAddress(row, 512 * 1024), 512 * 1024 - stride);
        row.MapOffset++;
        CHECK_EQ(BitmapRowSourceAddress(row, 512 * 1024), -1);
    }
}
