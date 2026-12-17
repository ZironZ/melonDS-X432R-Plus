// SPDX-License-Identifier: GPL-3.0-or-later
// No display capture. A 32-pixel asymmetric test mark, different encodings.
#include <stdint.h>
#define W(a) (*(volatile uint32_t*)(a))
#define H(a) (*(volatile uint16_t*)(a))
#define B(a) (*(volatile uint8_t*)(a))
#define GX(n) W(0x4000400+4*(n))
#define BASE 0x4000000
#define REG(n) H(base+(n))
#define BG1 512
#define BG2 1024
#define BG3 2048
#define OBJ 4096
#define TEX 0x06000000
#define OBJV 0x06400000
#define OAM 0x07000000
#define WHITE 0x7fff
#define GOLD 0x02df
#define SKY 0x3505
#define LEAF 0x1f44
#define RED 0x249c
#define LIVE 0x108
static void blank(void){
 while(H(BASE+6)>=192){}
 while(H(BASE+6)<192){}
}
static unsigned code(int x,int y){
 int i=x-15,j=y-15;
 if(i*i+j*j>211 || (x<12 && y>13 && y<19))return 0;
 if(x>=13&&x<19&&y>=9&&y<15)return 0;
 if(y>=x+5)return 2;
 return 1;
}
static void prepare(unsigned sub){
 unsigned bg=TEX+(sub<<21),obj=OBJV+(sub<<21),pal=0x5000000+(sub<<10);
 for(unsigned i=0;i<0x20000;i+=4) W(bg+i)=W(obj+i)=0;
 for(unsigned i=0;i<512;i+=4) W(pal+2*i)=W(pal+2*i+4)=0;
 H(pal)=SKY;
 for(unsigned i=0;i<2;++i){
  H(pal+512*i+2)=WHITE;H(pal+512*i+4)=GOLD;
  H(pal+512*i+6)=LEAF;H(pal+512*i+8)=RED;
 }
 for(unsigned i=0;i<16;i++) W(bg+64*20+4*i)=0x03030303;
 for(unsigned y=0;y<32;y++)for(unsigned x=0;x<32;x+=4){
  unsigned tile=(y/8)*4+x/8, off=(y%8)*8+x%8, eight=0,four=0;
  for(unsigned k=0;k<4;k++){
   unsigned c=code(x+k,y);
   eight|=c<<(8*k);four|=c<<(4*k);
   unsigned raw=c?(0x8000|(c==1?WHITE:GOLD)):0;
   H(bg+0x18000+2*((y+48)*128+x+48+k))=raw;
   H(obj+0x4000+2*(32*y+x+k))=raw;
  }
  W(bg+64*(tile+1)+off)=W(obj+64*tile+off)=eight;
  H(bg+0x4000+32*(tile+1)+off/2)=H(obj+0x1000+32*tile+off/2)=four;
  W(obj+0x2000+64*tile+off)=0x04040404;
  W(obj+0x6000+32*(32*(y/8)+2*(x/8))+off)=eight;
  W(bg+0x10000+(y+48)*128+x+48)=eight;
 }
 for(unsigned i=0;i<1024;i++){
  unsigned x=i%32,y=i/32,t=(x>=11&&x<15&&y>=9&&y<13)?1+(y-9)*4+x-11:0;
  H(bg+0x8000+2*i)=t; H(bg+0x8800+2*i)=20;
  H(bg+0x9000+2*i)=t?20:0;
 }
 for(unsigned y=0;y<4;y++)for(unsigned x=0;x<4;x++){
  unsigned i=(y+6)*16+x+6,t=1+x+y*4;
  H(bg+0xa800+2*i)=t;
  if(!(x&1))H(bg+0xa000+i)=t+((t+1)<<8);
 }
 for(unsigned i=0;i<128;i++) H(OAM+sub*1024+8*i)=512;
}
static void vertex(int x,int y){
 GX(0x23)=((unsigned)y<<16)|(uint16_t)x; GX(0x23)=384;
}
static void draw3d(unsigned alpha){
 GX(0x29)=(1u<<24)|(alpha<<16)|(3<<6);
 GX(0x40)=0;GX(0x20)=0x7227;
 vertex(-2800,-3600);vertex(3700,-2600);vertex(1320,3600);
 GX(0x41)=0; GX(0x50)=0;
}
static void init(void){
 H(BASE+0x304)=0x820f; W(BASE)=W(BASE+4096)=128;
 B(BASE+0x240)=0x81;B(BASE+0x241)=0x82;B(BASE+0x242)=0x84;B(BASE+0x243)=0x84;
 prepare(0);prepare(1);
 H(BASE+0x60)=8;
 W(BASE+0x350)=0;H(BASE+0x354)=0x7fff;
 GX(0x10)=0;GX(0x15)=0;GX(0x10)=1;GX(0x15)=0;GX(0x60)=0xbfff0000;
}
static unsigned base,oa,disp;
static void setobj(unsigned n,unsigned a,unsigned b,unsigned c){
 H(oa+8*n)=a; H(oa+8*n+2)=b; H(oa+8*n+4)=c;
}
static void start(unsigned sub){
 base=BASE+sub*4096;oa=OAM+sub*1024;disp=0x10010;
 W(BASE+(1-sub)*4096)=0x10000;
 for(int i=0;i<16;i++)H(oa+8*i)=512;
 REG(8)=3;REG(10)=0x1081;REG(12)=0x1182;REG(14)=0x1200|0x80;
 W(base+0x14)=W(base+0x18)=W(base+0x1c)=0;
 REG(0x50)=REG(0x52)=REG(0x54)=REG(0x4c)=REG(0x6c)=0;
 REG(0x40)=0x0068;REG(0x44)=0x00c0;REG(0x42)=0x5f73;REG(0x46)=0x00c0;
 REG(0x48)=0x3f3f;REG(0x4a)=0x3f3f;
}
static void normal(unsigned n,unsigned x,unsigned y,unsigned tile,unsigned pr,unsigned attr){
 setobj(n,0x2000|attr|y,0x8000|x,tile|(pr<<10));disp|=OBJ;
}
static void object_mtx(int a,int b,int c,int d){
 H(oa+6)=a;H(oa+14)=b;H(oa+22)=c;H(oa+30)=d;
}
static void bg_mtx(unsigned layer,int a,int b,int c,int d,int dx,int dy){
 unsigned addr=base+0x20+16*(layer-2);
 H(addr)=a;H(addr+2)=b;H(addr+4)=c;H(addr+6)=d;
 W(addr+8)=64*256-104*a-88*b+dx;W(addr+12)=64*256-104*c-88*d+dy;
}
// For a per-line rewrite D is zero. Keep all measurements in stable plateaux.
static void rows(unsigned kind){
 for(int y=0;y<191;y++){
  while(H(BASE+6)!=y){}
  while(!(H(BASE+4)&2)){}
  int z=y+1;
  if(kind==1)REG(0x6c)=z<88?0:0x8008;
  if(kind==2)REG(0x40)=84+z/4;
  if(kind==3)H(0x5000002)=z<88?WHITE:RED;
  if(kind==4)REG(0x14)=z<88?0:8;
  if(kind>=5){
   int pos=(z-88)*192+64*256;
   if(kind==6 && z>=88)pos+=8*256;
   if(kind==7)pos=(z-88)*768+64*256;
   W(base+0x3c)=pos;
   if(kind==8)REG(0x40)=84+z/4;
  }
 }
}

static void mark(unsigned sub,unsigned p,unsigned pose){
 H(0x5000000+(sub<<10))=SKY;
 H(0x5000000+((1-sub)<<10))=(4+p%16)|((6+p/16*6)<<5)|((7+14*pose)<<10);
 H(BASE+(1-sub)*4096+0x6c)=0;
 H(0x5000002)=WHITE;
 H(0x5000202)=WHITE;
}
static void format(unsigned fmt){
 disp|=BG3;
 switch(fmt){
 case 0:disp|=1;REG(14)=0x1401;break;
 case 1:disp|=3;REG(14)=0x1501;break;
 case 2:disp|=3;REG(14)=0x0481;break;
 case 3:disp|=3;REG(14)=0x0685;break;
 }
}
