// SPDX-License-Identifier: GPL-3.0-or-later
// Matched affine sprite poses under a 50/50 HUD, an opaque HUD and no HUD.
#include <stdint.h>
#include <stdbool.h>

#define R32(a) (*(volatile uint32_t *)(a))
#define R16(a) (*(volatile uint16_t *)(a))
#define R8(a) (*(volatile uint8_t *)(a))

enum { Display=1<<16, BG0=1<<8, BG1=1<<9, OBJ=1<<12, Period=112 };
enum { PanelMap=0x6000, HudMap=0x6800 };
#define RGB15(r,g,b) ((r)|((g)<<5)|((b)<<10))

typedef struct { uint32_t Reg, BG, OBJ, Palette, OAM; } Screen;
static const Screen top={0x04000000,0x06000000,0x06400000,0x05000000,0x07000000};
static const Screen bottom={0x04001000,0x06200000,0x06600000,0x05000400,0x07000400};

static unsigned marker(unsigned x,unsigned y)
{
    // An asymmetric disc with a visible cut and a second interior color.
    int a=(int)x-15,b=(int)y-15;
    if (a*a+b*b>221 || (a<0 && b<-1 && a+b<-14)) return 0;
    return (a>=-1 && a<=3) || (b>=0 && b<=3 && a>0) ? 2 : 1;
}

static void prepare(const Screen* screen)
{
    const uint32_t vram=screen->BG;
    const uint32_t palette=screen->Palette;
    R16(palette)=RGB15(4,7,12);
    R16(palette+2)=RGB15(26,6,6);
    R16(palette+4)=RGB15(31,27,15);
    R16(palette+6)=RGB15(31,31,31);
    R16(palette+8)=RGB15(31,12,6);
    R16(palette+0x202)=RGB15(4,28,24);
    R16(palette+0x204)=RGB15(8,19,31);
    for (unsigned i=0;i<1024;i++) {
        R16(vram+PanelMap+2*i)=0;
        R16(vram+HudMap+2*i)=0;
    }
    for (unsigned i=0;i<16;i++) {
        R16(vram+2*i)=0;
        R16(vram+32+2*i)=0x1111;
        R16(vram+96+2*i)=0x3333;
        R16(vram+128+2*i)=0x4444;
    }
    for (unsigned y=0;y<8;y++) {
        // High-contrast fine detail far from the moving sprite. This never
        // belongs to BG0, the only first target of the blend equation.
        R16(vram+64+4*y)=(uint16_t)(2u<<(y%4*4));
        R16(vram+66+4*y)=(uint16_t)(0x3000u|2u<<(y%4*4));
    }
    for (unsigned y=9;y<14;y++)
        for (unsigned x=13;x<19;x++) R16(vram+PanelMap+2*(y*32+x))=(y==9 || y==13)?4:1;
    for (unsigned y=3;y<6;y++)
        for (unsigned x=2;x<7;x++) R16(vram+HudMap+2*(y*32+x))=2;
    R16(screen->Reg+0x08)=0x0c00;
    R16(screen->Reg+0x0a)=0x0d00;

    for (unsigned ty=0;ty<4;ty++) for (unsigned tx=0;tx<4;tx++)
        for (unsigned y=0;y<8;y++) for (unsigned x=0;x<8;x+=4) {
            uint16_t packed=0;
            for (unsigned n=0;n<4;n++) packed|=(uint16_t)(marker(8*tx+x+n,8*ty+y)<<(4*n));
            R16(screen->OBJ+32*(ty*4+tx)+4*y+x/2)=packed;
        }
    for (unsigned i=0;i<128;i++) R16(screen->OAM+8*i)=0x0200;
#if HUD_MARKER_OVERLAP
    if (screen==&bottom) {
        R16(palette)=0;
        R16(palette+0x202)=R16(palette+0x204)=RGB15(0,0,31);
        R16(palette+0x206)=RGB15(31,0,0);
        for (int y=0;y<8;y++) for (int x=0;x<8;x+=4) {
            unsigned packed=0;
            for (int n=0;n<4;n++) {
                int a=x+n-3,b=y-3;
                int distance=(a<0?-a:a)+(b<0?-b:b);
                if (distance<=3) packed|=3u<<(4*n);
            }
            R16(screen->OBJ+32*16+4*y+x/2)=packed;
        }
        R16(screen->OAM+0x0a)=124;
        R16(screen->OAM+0x0c)=16; // Priority zero, in front of the disc.
    }
#endif
    R16(screen->OAM+0x04)=1<<10; // priority 1, below panel BG0
    // Non-identity, same matrix for every pose and both LCDs.
    R16(screen->OAM+0x06)=239;
    R16(screen->OAM+0x0e)=(uint16_t)-92;
    R16(screen->OAM+0x16)=92;
    R16(screen->OAM+0x1e)=239;
}

static void draw(const Screen* screen,unsigned tick,unsigned take,bool panel);

__attribute__((noreturn)) void _start(void)
{
    R16(0x04000304)=0x820f;
    R32(top.Reg)=R32(bottom.Reg)=0x80;
    R8(0x04000240)=0x81;
    R8(0x04000241)=0x82;
    R8(0x04000242)=0x84;
    R8(0x04000243)=0x84;
    prepare(&top);
    prepare(&bottom);
    // BG0 + OBJ or backdrop, coefficients 8/16 + 8/16. BG1 is not a target.
    R16(top.Reg+0x50)=0x3041;
    R16(top.Reg+0x52)=0x0808;

    unsigned tick=0,take=0;
    for (;;) {
        while (R16(0x04000006)>=192) {}
        while (R16(0x04000006)<192) {}
        draw(&top,tick,take,1);
#if HUD_MARKER_OVERLAP
        draw(&bottom,tick,take,0);
        if (++tick==Period) { tick=0; take=(take+1)%3; }
#else
        draw(&bottom,tick,take,!take);
        if (++tick==Period) { tick=0; take^=1; }
#endif
    }
}

static void draw(const Screen* screen,unsigned tick,unsigned take,bool panel)
{
    bool visible=tick>=20 && tick<=100;
    const unsigned x=visible ? 48+2*(tick-20) : 48;
#if HUD_MARKER_OVERLAP
    if (screen==&bottom) {
        R16(screen->OAM+0x08)=take==2 ? 0x0200 : 92;
        if (take==1) visible=false;
    }
#endif
    R16(screen->OAM)=visible ? 0x0300|(96-32) : 0x0200;
    R16(screen->OAM+2)=0x8000|(x-32);
    // Binary witness of the guest pose, outside all measured crops.
    const unsigned stamp=tick|(take<<8);
    for (unsigned i=0;i<(HUD_MARKER_OVERLAP ? 10 : 9);i++)
        R16(screen->BG+HudMap+2*(21*32+22+i))=(stamp&(1<<i))?3:0;
    R32(screen->Reg)=Display|BG1|OBJ|16|(panel ? BG0 : 0);
}
