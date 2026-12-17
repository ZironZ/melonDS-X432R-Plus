// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone ARM9. Keep one real capture resident through all UI changes.
#include <stdint.h>
#define R32(a) (*(volatile uint32_t *)(a))
#define R16(a) (*(volatile uint16_t *)(a))
#define R8(a) (*(volatile uint8_t *)(a))
#define GX(cmd) R32(0x04000400 + 4*(cmd))
#define RGB(r,g,b) ((r) | ((g)<<5) | ((b)<<10))
#define DISPLAY R32(0x04000000)
#define OAM ((volatile uint16_t *)0x07000000)
static void vblank(void)
{
    while (R16(0x04000006) >= 192) {}
    while (R16(0x04000006) < 192) {}
}
static void vertex(int x, int y)
{
    GX(0x23) = ((unsigned)y << 16) | (uint16_t)x;
    GX(0x23) = 256;
}
static void capture(void)
{
    R16(0x04000304) = 0x820f;
    R8(0x04000242) = 0x80;
    DISPLAY = 0x10108;
    R32(0x04000350) = 0x001f0000 | RGB(20,10,6);
    R16(0x04000354) = 0x7fff;
    GX(0x10) = 0; GX(0x15) = 0;
    GX(0x10) = 1; GX(0x15) = 0;
    GX(0x60) = 0xbfff0000;
    GX(0x29) = (1<<24) | (31<<16) | (3<<6);
    GX(0x40) = 0;
    GX(0x20) = RGB(6,20,28);
    vertex(128,-3584); vertex(3968,-3584); vertex(3968,3584);
    GX(0x41) = 0;
    GX(0x50) = 0;
    for (int i=0; i<8; ++i) vblank();
    R32(0x04000064) = 0x80320010;
    vblank();
    while (R32(0x04000064) >> 31) {}
    R8(0x04000242) = 0x89; // C at main BG +128 KiB
}
static void artwork(void)
{
    R8(0x04000240) = 0x81;
    R8(0x04000241) = 0x82;
    R16(0x05000002) = RGB(24,4,14);
    R16(0x05000004) = RGB(2,28,8);
    R16(0x05000202) = RGB(6,12,30);
    R16(0x05000204) = RGB(31,30,0);
    for (unsigned i=0; i<48; ++i)
        R32(0x06000000+4*i) = i/16 * 0x01010101u;
    for (unsigned i=0; i<1024; ++i) {
        unsigned x=i%32, y=i/32;
        R16(0x06000800+2*i) = x>=3 && x<29 && y>=6 && y<18;
        R16(0x06001000+2*i) = x>=9 && x<23 && y>=9 && y<21 ? 2 : 0;
        R32(0x06400000+4*i) = i<256 ? 0x01010101 : 0x02020202;
    }
    for (unsigned i=0; i<128; ++i) OAM[i*4] = 0x200;
    R16(0x04000008) = 0x0181; // BG0 red, priority 1
    R16(0x0400000a) = 0x0282; // BG1 green, priority 2
    R16(0x0400000c) = 0x4887; // BG2 direct colour, priority 3
    R16(0x04000020) = R16(0x04000026) = 256;
    R32(0x04000028) = R32(0x0400002c) = 0;
    R16(0x04000040) = 0x0080;
    R16(0x04000044) = 0x00c0;
    R16(0x04000048) = 0x3f3f;
    R16(0x0400004a) = 0x3f1f; // effects only inside WIN0 or OBJ window
}
static void show(unsigned phase)
{
    unsigned display=0x10415; // mode 5, BG2, 1D OBJ
    if (phase) display |= 0x100;
    if (phase==4) display |= 0x2000;
    if (phase==5) display |= 0x1200;
    if (phase==6) display |= 0x9000;
    OAM[0] = 0x2000 | (phase==6 ? 0x800 : 0x400) | 80;
    OAM[1] = 0x8000 | 56;
    OAM[2] = 0;
    OAM[4] = phase==5 ? 0x2400 | 88 : 0x200;
    OAM[5] = 0x8000 | 72;
    OAM[6] = 32;
    R16(0x04000050) = phase==5 ? 0x0743 : 0x0441;
    R16(0x04000052) = phase==2 ? 0x050a : phase==3 ? 0x0c10 : 0x0808;
    DISPLAY = display;
}
__attribute__((noreturn)) void _start(void)
{
    capture();
    artwork();
    for (unsigned frame=0;; ++frame) {
        vblank();
        if (frame < 256) {
            show((frame/32)%7);
        } else if (frame < 320) {
            // Read C for display while replacing it with 3D + translucent BG1.
            // Change the artwork without changing the bank or coefficients.
            R8(0x04000242) = 0x80;
            R16(0x04000008) = 3;
            R16(0x0400000a) = frame < 288 ? 0x0181 : 0x0281;
            R16(0x04000050) = 0x0142;
            R16(0x04000052) = 0x050a;
            DISPLAY = 0xa0308;
            R32(0x04000064) = 0xc0320010;
        } else {
            // A CPU write must replace any retained presentation.
            DISPLAY = 0xa0000;
            for (unsigned i=0; i<256*192/2; ++i)
                R32(0x06840000+4*i) = 0x83e083e0;
            for (;;) vblank();
        }
    }
}
