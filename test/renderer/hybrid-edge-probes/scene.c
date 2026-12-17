// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdint.h>

#define R32(a) (*(volatile uint32_t *)(a))
#define R16(a) (*(volatile uint16_t *)(a))
#define R8(a) (*(volatile uint8_t *)(a))
#define GX(cmd) R32(0x04000400 + 4*(cmd))

enum { BG0=1<<8, BG3=1<<11, OBJ=1<<12, WIN0=1<<13, OBJWIN=1<<15, Display=1<<16 };
enum { Window, ObjectWindow, Alpha, Transparent, Bitmap, Steep, MovingWindow, AffineCapture };
enum { RectBlend, UnwindowedBlend, Mixed3D, BitmapBlend, CaptureBlend, PaletteWrite };
enum { PhaseFrames=40 };

static unsigned artwork(unsigned x, unsigned y)
{
    return ((x+2*y)&15)<5 ? 1 : ((x-y)&15)<6 ? 2 : 3;
}

static void upload_artwork(unsigned address, int transparent)
{
    for (unsigned tile=0;tile<256;++tile)
        for (unsigned j=0;j<8;++j)
            for (unsigned i=0;i<8;i+=2) {
                unsigned x=(tile&15)*8+i, y=(tile>>4)*8+j;
                unsigned lo=artwork(x,y), hi=artwork(x+1,y);
                if (transparent && ((x+3*y)&7)==0) lo=0;
                if (transparent && ((x+1+3*y)&7)==0) hi=0;
                R16(address+64*tile+8*j+i)=lo|(hi<<8);
            }
}

static void upload_mask(void)
{
    for (unsigned tile=0;tile<64;++tile)
        for (unsigned j=0;j<8;++j)
            for (unsigned i=0;i<8;i+=4) {
                unsigned word=0;
                for (int k=0;k<4;++k) {
                    int x=(tile&7)*8+i+k-31, y=(tile>>3)*8+j-31;
                    // Deliberate hole and diagonal outline distinguish the mask from its box.
                    if (x*x+y*y<30*30 && (x+9)*(x+9)+y*y>10*10 && x+y<31)
                        word|=1u<<(4*k);
                }
                R16(0x06400000+32*tile+4*j+i/2)=word;
            }
}

#if PROBE_BATCH
static void vertex(int x, int y, unsigned color)
{
    GX(0x20)=color;
    GX(0x23)=((uint32_t)(uint16_t)y<<16)|(uint16_t)x;
    GX(0x23)=900;
}

static void triangle(void)
{
    GX(0x29)=(1<<24)|(31<<16)|(3<<6);
    GX(0x40)=0;
    vertex(-2460,2550,0x7fff);
    vertex(1230,2550,0x7fff);
    vertex(-615,-2800,0x7fff);
    GX(0x41)=0;
}
#endif

// Report the guest's actual VRAM reads as 32 black/white cells on the sub LCD.
// Sample every eighth row so the read completes within the VBlank budget.
static uint32_t capture_signature(void)
{
    uint32_t hash=2166136261u;
    for (unsigned y=0;y<192;y+=8)
        for (unsigned x=((y>>3)&15);x<256;x+=16)
            hash=(hash^R16(0x06860000+512*y+2*x))*16777619u;
    return hash;
}

static void mark_sub(unsigned phase,unsigned pose,uint32_t signature)
{
    for (unsigned i=0;i<8;++i)
        R16(0x06202000+2*i)=(phase==i ? 1 : 0);
    R16(0x06202000+2*9)=pose;
    for (unsigned i=0;i<32;++i)
        R16(0x06202000+64+2*i)=(signature>>i)&1;
}

static void set_row(unsigned phase,unsigned y)
{
#if PROBE_BATCH
    unsigned band=y/12;
    R16(0x04000050)=(band&1 ? 0x80 : 0xc0)|8; // Alternate brighten/darken on BG3.
    R16(0x04000054)=2+(band&7);
    if (phase==Mixed3D) R16(0x04000010)=(band&1) ? 32 : 0;
    if (phase==PaletteWrite && y==96) R16(0x05000002)=0x03ff;
    R32(0x0400003c)=y*192;
#else
    // The last third of Steep has a deliberate source cut at line 128.
    int sourceY=(int)y*192;
    if (phase==Steep)
        sourceY=y<76 ? (int)y*1024 : 76*1024+((int)y-76)*192+(y>=128 ? 13*256 : 0);
    if (phase==MovingWindow)
        R16(0x04000040)=((16+y/4)<<8)|(208-y/8);
    R32(0x0400003c)=(uint32_t)sourceY;
#endif
}

__attribute__((noreturn)) void _start(void)
{
    R16(0x04000304)=0x820f;
    R32(0x04000000)=R32(0x04001000)=0x80;
    R8(0x04000240)=0x81; // A main BG, B main OBJ, C sub BG, D LCDC capture.
    R8(0x04000241)=0x82;
    R8(0x04000242)=0x84;
    R8(0x04000243)=0x80;
    upload_artwork(0x06000000,0);
    upload_artwork(0x06004000,1);
    upload_mask();
    for (unsigned i=0;i<256;i+=2) R16(0x0600c000+i)=i|((i+1)<<8);
    for (unsigned y=0;y<128;++y)
        for (unsigned x=0;x<128;x+=2)
            R16(0x06008000+128*y+x)=artwork(x,y)|(artwork(x+1,y)<<8);
    for (unsigned i=0;i<128;++i) R16(0x07000000+8*i)=0x0200;
    R16(0x05000202)=0x7fff;
    R16(0x05000000)=0x2419;
    R16(0x05000002)=0x7edf;
    R16(0x05000004)=0x4a10;
    R16(0x05000006)=0x14a2;
    R16(0x05000400)=0;
    R16(0x05000402)=0x7fff;
    for (unsigned i=0;i<16;++i) {
        R16(0x06200000+2*i)=0;
        R16(0x06200020+2*i)=0x1111;
    }
    for (unsigned i=0;i<1024;++i) R16(0x06202000+2*i)=0;
    R16(0x04001008)=0x0400;
    R32(0x04001000)=Display|BG0;
    R16(0x04000008)=0;
    R16(0x04000030)=256;
    R16(0x04000032)=0;
    R16(0x04000034)=0;
    R16(0x04000036)=0; // No implicit line step. The CPU rewrites the origin in HBlank.
    R32(0x04000038)=0;
    R16(0x04000044)=(12<<8)|180;
    R16(0x04000052)=0x0808;
    R16(0x04000060)=0;
    R32(0x04000350)=63u<<24;
    R16(0x04000354)=0x7fff;
    GX(0x10)=0; GX(0x15)=0;
    GX(0x10)=1; GX(0x15)=0;
    GX(0x60)=0xbfff0000;
    GX(0x2a)=0;

    unsigned phase=0, tick=0;
    uint32_t signature=0;
    int key_down=0, hold=0, previous_capture=0;
    for (;;) {
        while (R16(0x04000006)>=192) {}
        while (R16(0x04000006)<192) {}
        unsigned keys=(~R16(0x04000130))&0x30;
        const unsigned count=PROBE_BATCH ? 6 : 8;
        if (keys && !key_down) {
            hold=1;
            tick=0;
            phase=(phase+(keys&0x10 ? 1 : count-1))%count;
        }
        key_down=keys!=0;
        const unsigned pose=(tick/20)&1;
        if (tick==0) signature=0;
        if (tick==8 && previous_capture) signature=capture_signature();
        mark_sub(phase,pose,signature);
#if PROBE_BATCH
        const int bitmap=phase==BitmapBlend;
        const int capture=phase==CaptureBlend;
        const int transparent=0;
        unsigned disp=Display|BG3|(bitmap ? 3 : 1);
        if (phase!=UnwindowedBlend) disp|=WIN0;
        if (phase==Mixed3D) { disp|=BG0|8; triangle(); }
        R16(0x04000040)=(8<<8)|248;
        R16(0x04000048)=0x3f;
        R16(0x0400004a)=0x1f;
#else
        const int bitmap=phase==Bitmap;
        const int capture=phase==AffineCapture;
        const int transparent=phase==Transparent;
        // The first pose hits holes but repeats the same opaque texel.
        // Scroll half a texel off grid in the second to mix distinct colours.
        R32(0x04000038)=transparent && pose ? (tick-20)*256+128 : 0;
        unsigned disp=Display|BG3|WIN0|(bitmap ? 3 : 1);
        if (phase==ObjectWindow) disp|=OBJ|OBJWIN|16;
        R16(0x07000000)=(2<<10)|68;
        R16(0x07000002)=(3<<14)|(pose ? 136 : 62);
        R16(0x07000004)=0;
        R16(0x04000040)=phase==ObjectWindow ? ((8<<8)|38) : ((16<<8)|(phase==Alpha ? 128 : 240));
        R16(0x04000048)=phase==Alpha ? 0x28 : 8;
        R16(0x0400004a)=phase==ObjectWindow ? 0x0800 : phase==MovingWindow ? 0 : 8;
        R16(0x04000050)=phase==Alpha ? 0x2048 : 0;
#endif
        R16(0x05000002)=0x7edf;
        R16(0x0400000e)=bitmap ? 0x2281 : 0x3801|(transparent ? 4 : 0);
        GX(0x50)=0;
        R32(0x04000000)=disp;
        R32(0x04000064)=capture ? (1u<<31)|(3u<<20)|(3u<<16) : 0;
        previous_capture=capture;
        set_row(phase,0);
        for (unsigned line=0;line<191;++line) {
            while (R16(0x04000006)!=line) {}
            while (!(R16(0x04000004)&2)) {}
            set_row(phase,line+1);
        }
        if (++tick==PhaseFrames) {
            tick=0;
            if (!hold && ++phase==count) phase=0;
        }
    }
}
