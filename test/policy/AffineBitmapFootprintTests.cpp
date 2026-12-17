// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "AffineBitmapFootprint.h"
using namespace melonDS;

POLICY_TEST(OrdinaryBGGeometryPreservesFinalFilteringWhenNativeTexelsAlreadyMatch)
{
    for (u32 scale : {2u,3u,4u})
    {
        for (s32 d : {-256,0,1,128,256}) CHECK(!BitmapNeedsSubpixelGeometry(0,0,256,0,0,d,scale));
        CHECK(!BitmapNeedsSubpixelGeometry(0,0,128,0,0,128,scale));
        CHECK(!BitmapNeedsSubpixelGeometry(0,0,0,-256,256,0,scale));
        CHECK(BitmapNeedsSubpixelGeometry(128,0,256,0,0,256,scale));
        CHECK(BitmapNeedsSubpixelGeometry(0,0,384,0,0,256,scale));
    }
    CHECK(!BitmapNeedsSubpixelGeometry(93,117,384,64,-32,128,1));
}

POLICY_TEST(OrdinaryBGGeometryAdmissionMatchesEveryEnhancedSampleCell)
{
    const auto floorDiv=[](s64 n,s64 divisor) { return n>=0?n/divisor:-((-n+divisor-1)/divisor); };
    constexpr s32 matrices[][4]={{256,0,0,0},{256,0,0,1},{256,0,0,128},{256,0,0,256},
        {0,0,0,0},{128,0,0,128},{-256,0,0,256},{0,-256,256,0},{384,64,-32,192},
        {181,-181,181,181},{1,0,0,0},{129,0,0,128},{256,128,0,256},{32767,-32768,32767,32767}};
    for (u32 scale : {2u,3u,4u}) for (s32 x : {-4096,-257,-128,-1,0,1,93,127,128,255,256,319})
    for (s32 y : {0,117,-131}) for (const auto& m : matrices)
    {
        bool actual=false;
        for (u32 nx=0;nx<256 && !actual;++nx)
        {
            const s64 bx=s64(x)+s64(m[0])*nx, by=s64(y)+s64(m[2])*nx;
            const s64 nativeX=floorDiv(bx*2+m[0]+m[1],512), nativeY=floorDiv(by*2+m[2]+m[3],512);
            for (u32 sy=0;sy<scale;++sy) for (u32 sx=0;sx<scale;++sx)
                actual|=floorDiv(bx*2*scale+s64(m[0])*(2*sx+1)+s64(m[1])*(2*sy+1),512*scale)!=nativeX ||
                    floorDiv(by*2*scale+s64(m[2])*(2*sx+1)+s64(m[3])*(2*sy+1),512*scale)!=nativeY;
        }
        CHECK_EQ(BitmapNeedsSubpixelGeometry(x,y,m[0],m[1],m[2],m[3],scale),actual);
    }
}

POLICY_TEST(AffineBitmapFootprintDoesNotRequestUnseenCaptureTailPages)
{
    BitmapRowSampling row {5,256,256,0,0,191*256,256,0,0,0,false};
    const auto missing = [](u32 page) { return page >= 6; };
    for (u32 scale : {2u,3u,4u})
    {
        CHECK(!AffineBitmapTouchesPage(row,scale,0x7FFFF,false,missing));
        row.Y = 192*256;
        CHECK(AffineBitmapTouchesPage(row,scale,0x7FFFF,false,missing));
        row.Y = -256;
        CHECK(!AffineBitmapTouchesPage(row,scale,0x7FFFF,false,missing));
        CHECK(AffineBitmapTouchesPage(row,scale,0x7FFFF,true,missing));
        row.Y = 191*256+192; row.D = 256;
        CHECK(AffineBitmapTouchesPage(row,scale,0x7FFFF,false,missing));
        row.Y = 191*256; row.D = 0;
    }
}

POLICY_TEST(AffineBitmapFootprintContainsEveryActuallySampledMissingPageOrCaptureChunk)
{
    const auto floorDiv = [](s64 a,s64 b) { return a>=0?a/b:-((-a+b-1)/b); };
    constexpr s32 matrices[][4] = {{256,0,0,0},{128,0,0,128},{384,64,-32,192},
        {-256,0,0,256},{0,-256,256,0},{181,-181,181,181},{-192,320,64,0},{32767,-32768,32767,32767}};
    for (bool large : {false,true}) for (u32 size=0;size<4;++size) for (u32 mask : {0x1FFFFu,0x7FFFFu})
    for (bool wrap : {false,true}) for (u32 scale : {2u,3u,4u}) for (u32 shift : {8u,14u}) for (u32 m=0;m<8;++m)
    {
        const auto layout=large ? ExtendedBitmapLayout::DecodeLarge(size<<14) : ExtendedBitmapLayout::Decode((size<<14)|0x1F00);
        const s32 sign=m&1?-1:1;
        BitmapRowSampling row {large||m&1?4u:5u,layout.Width,layout.Height,layout.MapOffset,
            sign*s32(m*31*256+93),sign*s32((191+m*17)*256+117),
            matrices[m][0],matrices[m][1],matrices[m][2],matrices[m][3],false};
        const auto missing=[m](u32 page) { return (page*5+m)%7<2; };
        const bool bound=AffineBitmapTouchesPage(row,scale,mask,wrap,missing,256,shift);
        bool actual=false;
        for (u32 y=0;y<scale;++y) for (u32 x=0;x<256*scale;++x)
        {
            s32 sx=s32(floorDiv(s64(row.X)*2*scale+s64(row.A)*(2*x+1)+s64(row.B)*(2*y+1),512*scale));
            s32 sy=s32(floorDiv(s64(row.Y)*2*scale+s64(row.C)*(2*x+1)+s64(row.D)*(2*y+1),512*scale));
            if(wrap) { sx=WrapAffineSample(sx,row.Width); sy=WrapAffineSample(sy,row.Height); }
            else if(sx<0||sy<0||sx>=s32(row.Width)||sy>=s32(row.Height))continue;
            const u32 address=(row.MapOffset+(sy*row.Width+sx)*(row.Type==5?2:1))&mask;
            actual|=missing(address>>shift);
        }
        CHECK(!actual||bound);
    }
}
