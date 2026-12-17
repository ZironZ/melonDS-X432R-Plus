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

    R8(0x04000240)=0x81;
    R8(0x04000243)=0x80;
    R16(0x05000002)=RGB(31,31,31);
    R16(0x05000004)=RGB(0,30,3);
    R16(0x04000008)=2;
    R16(0x0400000a)=0x181;
    for(unsigned i=0;i<16;i++) R32(0x06000000+4*i)=0;
    for(unsigned i=0;i<32;i++) R32(0x06000040+4*i)=i<16 ? 0x01010101 : 0x02020202;
    for(unsigned i=0;i<1024;i++){
        unsigned x=i%32,y=i/32;
        int panel=(x>=4 && x<12 && y>=6 && y<14);
        R16(0x06000800+2*i)=panel;
        R16(0x06001000+2*i)=(x>=6 && x<14 && y>=6 && y<14) ? 2 : 0;
    }
}
static void bitmap(unsigned p, unsigned sub) {
    unsigned io=sub ? 0x04001000:0x04000000;
    R8(0x04000242)=sub ? 0x84:0x89;
    R16(io+0x0c)=sub ? 0x4084:0x4884;
    R16(io+0x20)=p==13? 224:256;
    R16(io+0x22)=p==13? 64:0;
    R16(io+0x24)=p==13? -64:0;
    R16(io+0x26)=p==13? 224:256;
    R32(io+0x28)=p==12 ? 128:0;
    R32(io+0x2c)=p==13 ? 32*256:0;
    R32(io)=0x10405;
}
__attribute__((noreturn)) void _start(void){
    capture();
    for(unsigned frame=0;;frame++){
        vblank();
        unsigned p=frame/16, step=frame%16;
        if(p>20) continue;
#ifdef REMAP_CAPTURE
        // Keep C as the last capture so a full product is available.
        // After the main BG2 test repeat it on the other engine.
        if(p>=7 && p<=10) p=7;
        if(p>=15){
            DISPLAY=0x10000;
            bitmap(p-4,1);
            continue;
        }
#endif
        if(p>=11 && p<=13){ bitmap(p,0);continue; }
        if(p==14 && !step) R8(0x04000242)=0x80;
        unsigned bank=p==8 || p==10 || p==20 ? 3:2;
        DISPLAY=0x20308 | (bank<<18);
        R16(0x0400006c)=p==1 ? 0x8001 : p==2 ? 0x8008 : 0;
        R16(0x0400000a)=(p==8 || p>=16) ? 0x281 : 0x181;
        if((p==0 || p==4 || p==7 || p==8 || p==15) && step<4)
            R32(0x04000064)=0xc0300010 | (bank<<16);
        if((p==5 || p==6) && !step){
            unsigned y0=p==5 ? 148:76;
            for(unsigned y=y0;y<y0+8;y++)
                for(unsigned x=8;x<16;x++) R16(0x06840000+2*(y*256+x))=0x801f;
        }
        if(p>=16 && p<=19 && !step) R32(0x04000064)=0xc0320808;
        if(p==20 && !step) {
            const unsigned xs[6]={20,36,64,100,180,235};
            for(unsigned i=0;i<6;i++){
                uint16_t sample=R16(0x06840000+2*(80*256+xs[i]));
                for(unsigned k=0;k<16;k++)
                  for(unsigned y=0;y<8;y++)
                    for(unsigned x=0;x<8;x++)
                      R16(0x06860000+2*((16+20*i+y)*256+16+12*k+x))=(sample>>k)&1 ? 0xffff:0x8000;
            }
        }
    }
}
