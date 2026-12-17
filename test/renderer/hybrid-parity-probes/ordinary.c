#include "common.h"
__attribute__((noreturn)) void _start(void){
 init();
 for(unsigned f=0;;++f){
  blank();
  unsigned p=f/16%48,t=f/8%2,sub=p==2||p==10||p==42,k=0;
  start(sub);mark(sub,p,t);
  if(p<3||(p>=13&&p<=20)||(p>=25&&p<=30)||p==33||p==35||p==36||p>=43)disp|=BG1;
  if((p>=3&&p<=12)||(p>=21&&p<=24)||p==31||p==32||p==34||p==37||p==42)
   normal(0,88,72,0,0,0);
  switch(p){
  case 0:break; // Text BG1 8bpp
  case 1:REG(10)=0x1005;break; // Text BG1 4bpp
  case 2:break; // Sub text BG1
  case 3:break; // OBJ tiled 8bpp 1D
  case 4:setobj(0,72,0x8058,128);break; // OBJ tiled 4bpp
  case 5:disp&=~16;normal(0,88,72,768,0,0);break; // OBJ tiled 2D
  case 6:H(oa+2)|=4096;break; // OBJ horizontal flip
  case 7:H(oa+2)|=8192;break; // OBJ vertical flip
  case 8:disp|=64;setobj(0,0xc48,0x8058,0xf080);break; // Bitmap OBJ opaque
  case 9:disp|=64|BG2;setobj(0,0xc48,0x8058,0x7080);break; // Bitmap OBJ half alpha
  case 10:break; // Sub OBJ
  case 11:normal(1,104,77,256,0,0);break; // Same priority OBJ overlap
  case 12:disp|=BG3;REG(0x1c)=496;H(oa+4)=1024;break; // OBJ behind text BG
  case 13:disp|=BG2;REG(0x50)=0x442;REG(0x52)=0x808;break; // BG alpha 8 + 8
  case 14:disp|=BG2;REG(0x50)=0x442;REG(0x52)=0xc05;break; // BG alpha 5 + 12
  case 15:disp|=BG2;REG(0x50)=0x442;REG(0x52)=0x1010;break; // Saturating BG add
  case 16:REG(0x50)=0x2042;REG(0x52)=0x808;break; // BG over backdrop
  case 17:REG(0x50)=0x82;REG(0x54)=9;break; // BG brighten
  case 18:REG(0x50)=0xc2;REG(0x54)=9;break; // BG darken
  case 19:REG(0x6c)=0x4008;break; // Master brighten
  case 20:REG(0x6c)=0x8008;break; // Master darken
  case 21:disp|=BG2;REG(0x50)=0x450;REG(0x52)=0xc05;break; // OBJ alpha 5 + 12
  case 22:disp|=BG2;REG(0x50)=0x400;REG(0x52)=0x808;H(oa)|=1024;break; // Semitransparent OBJ
  case 23:disp|=BG2|8192;REG(0x50)=0x450;REG(0x52)=0x808;REG(0x4a)=0x1f;break; // WIN0 effect mask
  case 24:disp|=8192;REG(0x4a)=0x2f;break; // WIN0 OBJ clip
  case 25:disp|=8192;REG(0x4a)=0x3d;break; // WIN0 BG clip
  case 26:disp|=16384;REG(0x4a)=0x3d;break; // WIN1 band
  case 27:disp|=0x8000;normal(0,97,74,0,0,2048);REG(0x4a)=0x3f00;break; // OBJ window clips BG
  case 28:disp|=8192;REG(0x4a)=0x3d;k=2;break; // Sloping WIN0 per row
  case 29:k=3;break; // Mid-screen BG palette
  case 30:k=4;break; // Mid-screen BG scroll
  case 31:k=1;break; // Mid-screen master fade
  case 32:H(oa)|=4096;REG(0x4c)=0x3333;break; // OBJ mosaic 4x4
  case 33:REG(10)|=64;REG(0x4c)=0x3333;break; // BG mosaic 4x4
  case 34:disp|=LIVE;break; // OBJ above live 3D
  case 35:disp|=LIVE;break; // Text above live 3D
  case 36:disp|=LIVE;REG(8)=0;REG(0x50)=0x200;break; // Translucent 3D over text
  case 37:disp|=LIVE;H(oa)|=1024;REG(0x50)=0x100;REG(0x52)=0x808;break; // Translucent OBJ over 3D
  case 38: // Identity affine tile
  case 39: // Identity extended tile
  case 40: // Identity indexed bitmap
  case 41:format(p-38);bg_mtx(3,256,0,0,256,0,0);break; // Identity direct bitmap
  case 42:disp|=BG2;H(oa)|=1024;REG(0x50)=0x400;REG(0x52)=0x808;break; // Sub OBJ alpha
  case 43:H(0x5000002)=t?RED:WHITE;break; // Palette replacement
  case 44:REG(0x14)=t?3:0;break; // Scroll by three pixels
  case 45:REG(0x6c)=t?0x800f:0x8010;break; // Black to first fade step
  case 46:disp|=BG2;normal(0,99,70,256,0,1024);REG(0x50)=0x600;REG(0x52)=0x808;break; // OBJ alpha over two BGs
  case 47:disp|=8192|16384;REG(0x48)=0x3d3f;break; // WIN0 over WIN1
  }
  W(base)=disp;draw3d(p==36?14:31);
  if(k)rows(k);
 }
}
