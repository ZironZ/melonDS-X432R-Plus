#include "common.h"
__attribute__((noreturn)) void _start(void){
 init();
 for(unsigned f=0;;++f){
  blank();unsigned p=f/16%48,t=f/8%2,sub=p==4||p==27,k=0;
  start(sub);mark(sub,p,t);
  int a=192,b=128,c=-128,d=192,dx=t*32,dy=0;
  if(p<24){
   format(p<4?p:0);
  }else{
   disp|=OBJ;
   setobj(0,0x2148,0x8058,0);
   a+=1+t;
  }
  switch(p){
  case 0:break; // Affine tiles
  case 1:break; // Extended tiles
  case 2:break; // Indexed bitmap
  case 3:break; // Direct bitmap
  case 4:break; // Sub BG
  case 5:REG(14)|=8192;dx+=128*256;break; // Wraparound BG
  case 6:a=256;b=c=0;d=256;break; // Fractional pan at 1x
  case 7:a=d=0;b=256;c=-256;break; // Quarter turn BG
  case 8:a=d=128;b=c=0;break; // Magnify 2x BG
  case 9:a=d=384;b=c=0;break; // Minify BG
  case 10:a=-192;break; // Reflected BG
  case 11:disp|=8192;REG(0x4a)=0x37;break; // WIN0 clips BG
  case 12:disp|=0x8000;normal(0,96,74,0,0,2048);REG(0x4a)=0x3f00;break; // OBJ window clips BG
  case 13:REG(0x50)=0x2048;REG(0x52)=0x808;break; // BG alpha over backdrop
  case 14:REG(0x50)=0xc8;REG(0x54)=6;break; // Darkened BG
  case 15:REG(14)|=64;REG(0x4c)=0x3333;break; // BG mosaic 4x4
  case 16:disp|=LIVE;break; // BG above 3D
  case 17:normal(0,111,74,256,0,0);break; // Fixed OBJ covers BG
  case 18:disp|=BG2;disp=(disp&~7)|2;REG(12)=0x1402;
    bg_mtx(2,256,0,0,256,-19*256,0);break; // Two affine BGs
  case 19: // Per-line BG slow Y
  case 20: // Per-line BG Y jump
  case 21: // Per-line BG steep Y
  case 22:k=p-14;a=256;b=c=d=0;dy=-88*192;
    if(p==22){disp|=8192;REG(0x4a)=0x37;}break; // Per-line BG with moving WIN0
  case 23:disp|=BG1;REG(10)=0x1080;REG(0x14)=16;break; // Text in front of BG
  case 24:break; // Affine OBJ 8bpp
  case 25:setobj(0,0x148,0x8058,128);break; // Affine OBJ 4bpp
  case 26:setobj(0,0x2348-16,0x8048,0);break; // Double-size OBJ
  case 27:break; // Sub OBJ
  case 28:disp&=~16;H(oa+4)=768;break; // OBJ 2D mapping
  case 29:disp|=64;setobj(0,0xd48,0x8058,0xf080);break; // Opaque bitmap OBJ
  case 30:disp|=64|BG2;setobj(0,0xd48,0x8058,0x7080);break; // Half-alpha bitmap OBJ
  case 31:disp|=BG2;H(oa)|=1024;REG(0x50)=0x400;REG(0x52)=0x808;break; // Semitransparent OBJ
  case 32:disp|=BG2;REG(0x50)=0x450;REG(0x52)=0xc05;break; // OBJ alpha 5 + 12
  case 33:disp|=BG2;REG(0x50)=0x450;REG(0x52)=0x1010;break; // OBJ additive
  case 34:disp|=8192;REG(0x4a)=0x2f;break; // WIN0 clips OBJ
  case 35:disp|=BG2|8192;REG(0x4a)=0x1f;REG(0x50)=0x450;REG(0x52)=0x808;break; // WIN0 gates OBJ alpha
  case 36:disp|=0x8000|BG2;H(oa)|=2048;REG(0x4a)=0x3f00;break; // Affine OBJ is window
  case 37:H(oa)|=4096;REG(0x4c)=0x3333;break; // OBJ mosaic 4x4
  case 38:disp|=LIVE;break; // OBJ over live 3D
  case 39:disp|=LIVE;H(oa)|=1024;REG(0x50)=0x100;REG(0x52)=0x808;break; // Semitransparent OBJ over 3D
  case 40:normal(1,101,77,256,0,0);break; // Ordinary OBJ behind
  case 41:normal(1,101,77,256,0,0);H(oa+4)=1024;break; // Priority OBJ in front
  case 42:setobj(1,0x214e,0x8066,0);break; // Two intersecting affine OBJs
  case 43:normal(1,152,77,256,0,0);break; // Separate HUD beside OBJ
  case 44:a=129+t;b=c=0;d=128;setobj(0,0x2338,0x8048,0);break; // Double-size 2x zoom
  case 45:a=1+t;b=256;c=-256;d=0;break; // Near quarter turn OBJ
  case 46:a=-191+t;break; // Reflected OBJ
  case 47:disp|=BG1;REG(0x14)=14;REG(10)=0x1080;H(oa+4)=1024;break; // Text covers OBJ
  }
  if(p<24)bg_mtx(3,a,b,c,d,dx,dy);else object_mtx(a,b,c,d);
  W(base)=disp;draw3d(31);
  if(k)rows(k);
 }
}
