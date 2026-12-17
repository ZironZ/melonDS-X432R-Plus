#include "common.h"
__attribute__((noreturn)) void _start(void){
 init();
 H(0x500000a)=SKY;
 for(unsigned i=0;i<16;i++) W(TEX+64*21+4*i)=0x05050505;
 for(int i=0;i<1024;i++){
  unsigned t=H(TEX+0x8000+i*2);
  H(TEX+0xb000+2*i)=t?t+32:21;
 }
 for(unsigned i=0;i<16*64;i+=2){
  int v=H(TEX+64+i),lo=v&255,hi=v>>8;
  H(TEX+33*64+i)=(lo?lo:5)|((hi?hi:5)<<8);
 }
 B(BASE+0x241)=0x80;
 for(unsigned i=0;i<256*192;i++){
  unsigned x=i%256,y=i/256;
  unsigned n=x>=88&&x<120&&y>=72&&y<104?code(x-88,y-72):0;
  H(0x06820000+2*i)=0x8000|(n==1?WHITE:n==2?GOLD:SKY);
 }
 for(unsigned y=0;y<32;y++)for(unsigned x=0;x<32;x+=4){
  unsigned v=0;
  for(int k=0;k<4;k++)v|=code(x+k,y)<<(k*8);
  W(TEX+(y+160)*512+x+48)=v;
 }
 for(unsigned f=0;;++f){
  blank();unsigned p=f/16%16,t=f/8%2;
  start(0);mark(0,p,t);
  disp|=BG1;
  switch(p){
  case 0:REG(10)=0x1681;break; // Opaque version of BG1
  case 1:REG(10)=0x1083;break; // Transparent BG1 priority 3
  case 2:disp=0x10110;REG(8)=0x1081;break; // Text BG0
  case 3:disp=0x10410;REG(12)=0x1081;break; // Text BG2
  case 4:disp=0x10810;REG(14)=0x1081;break; // Text BG3
  case 5:disp|=BG2;break; // Two planes with opaque base
  case 6:disp|=BG2;REG(12)=0x1082;REG(0x18)=482;break; // Two transparent planes
  case 7:disp|=OBJ;break; // OBJ enabled and empty
  case 8:disp|=8192;break; // WIN0 with no exclusions
  case 9:REG(0x50)=0x82;REG(0x54)=0;break; // Zero brightness effect
  case 10:disp|=5;break; // Text plane in mode 5
  case 11:disp=0x60000;break; // CPU-written VRAM scanout
  case 12:disp=0x10416;REG(12)=1;bg_mtx(2,256,0,0,256,0,112*256);break; // Large bitmap identity
  case 13:disp=0x10416;REG(12)=1;bg_mtx(2,192,128,-128,192,32*t,112*256);break; // Large bitmap rotated
  case 14:disp=0x10412;REG(12)=0x1401;bg_mtx(2,192,128,-128,192,32*t,0);break; // BG2 affine tiles
  case 15:disp=0x10415;REG(12)=0x0685;bg_mtx(2,192,128,-128,192,32*t,0);break; // BG2 bitmap mode 5
  }
  W(base)=disp;
 }
}
