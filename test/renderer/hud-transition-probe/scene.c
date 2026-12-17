// SPDX-License-Identifier: GPL-3.0-or-later
// A deterministic DS presentation probe. No pixels near either HUD item
// change in native resolution when an independent source elsewhere changes.
#include <stdint.h>

#define R32(a) (*(volatile uint32_t *)(a))
#define R16(a) (*(volatile uint16_t *)(a))
#define R8(a) (*(volatile uint8_t *)(a))
#define GX(cmd) R32(0x04000400 + 4*(cmd))

enum { Display=1<<16, BG0=1<<8, BG1=1<<9, BG2=1<<10, BG3=1<<11, OBJ=1<<12 };
enum { Plain, Hidden3D, Live3D, AfterLive, Affine, AfterAffine, Occluded3D, AfterOccluded, PhaseCount };
enum { PhaseFrames=40 };
#ifndef HUD_AFFINE_OVERLAP
#define HUD_AFFINE_OVERLAP 0
#endif
static const uint16_t sky=(9<<10)|(4<<5)|3;

static unsigned glyph(int x,int y,int shape)
{
    // Thin diagonal, holes and shaded edge make a route change visible.
    int a=x-15, b=y-15;
    if (shape==0) {
        int r=a*a+b*b;
        if (r>198 || (r<145 && a+b<5 && (a-b>2 || b-a>2))) return 0;
        return r>163 ? 2 : 1;
    }
    int d=(a<0?-a:a)+(b<0?-b:b);
    if (d>14 || (d<10 && (a< -2 || a>2) && (b< -2 || b>2))) return 0;
    return d>=12 ? 2 : 3;
}

static void writeGlyph(uint32_t dest,int shape)
{
    // DS VRAM does not accept ARM9 byte stores.
    for (int ty=0;ty<4;ty++)
        for (int tx=0;tx<4;tx++)
            for (int y=0;y<8;y++)
                for (int x=0;x<8;x+=4) {
                    uint16_t word=0;
                    for (int i=0;i<4;i++) word|=(uint16_t)(glyph(8*tx+x+i,8*ty+y,shape)<<(4*i));
                    R16(dest+32*(ty*4+tx)+4*y+x/2)=word;
                }
}

static void tileHUD(uint32_t vram,uint32_t pal)
{
    R16(pal)=sky;
    R16(pal+2)=0x03ff;
    R16(pal+4)=0x0176;
    for (unsigned i=0;i<16;i++) R16(vram+2*i)=0;
    for (unsigned i=0;i<32*32;i++) R16(vram+0x6000+2*i)=0;
    writeGlyph(vram+32,0); // Tile zero is transparent.
    for (unsigned y=0;y<4;y++)
        for (unsigned x=0;x<4;x++)
            R16(vram+0x6000+2*((y+3)*32+x+3))=1+y*4+x;
}

static void vertex(int x,int y,unsigned color)
{
    GX(0x20)=color;
    GX(0x23)=((uint32_t)(uint16_t)y<<16)|(uint16_t)x;
    GX(0x23)=900;
}

static void polygon(void)
{
    GX(0x29)=(1<<24)|(31<<16)|(3<<6);
    GX(0x40)=0;
    vertex(1100,1450,0x7c1f);
    vertex(3200,1000,0x7fe0);
    vertex(2400,-1750,0x3fff);
    GX(0x41)=0;
}

__attribute__((noreturn)) void _start(void)
{
    R16(0x04000304)=0x820f; // Engine A on the physical top.
    R32(0x04000000)=0x80;   // Forced blank during memory setup.
    R32(0x04001000)=0x80;
    R8(0x04000240)=0x81; // A: main BG
    R8(0x04000241)=0x82; // B: main OBJ
    R8(0x04000242)=0x84; // C: sub BG
    tileHUD(0x06000000,0x05000000);
    tileHUD(0x06200000,0x05000400);
    R16(0x0400000a)=0x0c01; // BG1 normal text, map 0x6000, priority 1.
    R16(0x0400100a)=0x0c01;
    R16(0x04000008)=3;      // 3D BG0 behind the HUD and the opaque carrier.
    R32(0x04001000)=Display|BG1;

    // Non-affine 32x32 OBJ, static and separated from the tile HUD.
    for (unsigned i=0;i<128;i++) R16(0x07000000+8*i)=0x0200;
    writeGlyph(0x06400000,1);
    R16(0x05000204)=0x28c7;
    R16(0x05000206)=0x7f1f;
    R16(0x07000000)=88;
    R16(0x07000002)=(2<<14)|24;
    R16(0x07000004)=0;

    // A flat tile the same color as the backdrop. When enabled, it covers
    // the triangle but leaves the completed screen identical to the 2D phase.
    R16(0x05000008)=sky;
    for (unsigned i=0;i<16;i++) R16(0x06000000+17*32+i*2)=0x4444;
    for (unsigned i=0;i<32*32;i++) R16(0x06006800+2*i)=0;
    for (unsigned y=6;y<18;y++)
        for (unsigned x=18;x<30;x++)
            R16(0x06006800+2*(y*32+x))=17;
    R16(0x0400000c)=0x0d02;

    // A separate 256x256 affine BG whose only nontransparent area is a
    // 32x32 shape at the right. Rotate it about its center, never the HUD.
    R16(0x05000006)=0x7f04;
    R16(0x05000004)=0x0176;
    R16(0x0400000e)=0x4f06; // 256 square, map 0x7800, char base 0x4000.
    for (unsigned i=0;i<32;i++) R16(0x06004000+2*i)=0;
    for (unsigned i=0;i<32*32/2;i++) R16(0x06007800+2*i)=0;
    for (unsigned y=0;y<32;y++)
        for (unsigned x=0;x<32;x+=2)
            R16(0x06004000+64*(1+y/8*4+x/8)+(y%8)*8+x%8)=
                (glyph(x,y,1) ? 3u : 0u)|(glyph(x+1,y,1) ? 0x300u : 0u);
    for (unsigned y=0;y<4;y++) {
        // Columns 23..26 share words with the transparent columns 22 and 27.
        unsigned map=0x06007800+(y+13)*32;
        R16(map+22)=(1+y*4)<<8;
        R16(map+24)=(2+y*4)|((3+y*4)<<8);
        R16(map+26)=4+y*4;
    }

    R16(0x04000060)=0;
    R32(0x04000350)=63u<<24; // Alpha zero outside the polygon.
    R16(0x04000354)=0x7fff;
    GX(0x10)=0; GX(0x15)=0;
    GX(0x10)=1; GX(0x15)=0;
    GX(0x60)=0xBFFF0000;
    GX(0x2a)=0;

    unsigned phase=Plain, tick=0;
    for (;;) {
        while (R16(0x04000006)>=192) {}
        while (R16(0x04000006)<192) {}
        unsigned disp=Display|BG1|OBJ|16;
        if (phase==Hidden3D || phase==Live3D || phase==Occluded3D) {
            disp|=8;
            if (phase!=Hidden3D) disp|=BG0;
            if (phase==Occluded3D) disp|=BG2;
            polygon();
        } else if (phase==Affine) {
            disp|=1|BG3;
            R16(0x04000030)=236;
            R16(0x04000032)=(uint16_t)-95;
            R16(0x04000034)=95;
            R16(0x04000036)=236;
            // The overlap control moves the same source under the fixed OBJ.
            const int x=HUD_AFFINE_OVERLAP ? 40 : 200;
            const int y=HUD_AFFINE_OVERLAP ? 104 : 120;
            R32(0x04000038)=(uint32_t)(200*256-x*236+y*95);
            R32(0x0400003c)=(uint32_t)(120*256-x*95-y*236);
        }
        // Empty swaps when leaving 3D prevent a stale polygon from becoming
        // an accidental witness on a later phase.
        GX(0x50)=0;
        R32(0x04000000)=disp;
        if (++tick==PhaseFrames) {
            tick=0;
            if (++phase==PhaseCount) phase=Plain;
        }
    }
}
