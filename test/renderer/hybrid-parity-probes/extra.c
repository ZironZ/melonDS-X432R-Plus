#include "common.h"
// Additional controls. Two-pose translation for BGs, coefficient pair for OBJ.
__attribute__((noreturn)) void _start(void){
 init();
 B(BASE+0x244)=0x80;B(BASE+0x245)=0x80;
 for(int i=0;i<4;i++){
  H(0x06880000+8192*i+2)=H(0x06890002)=WHITE;
  H(0x06880000+8192*i+4)=H(0x06890004)=GOLD;
 }
 B(BASE+0x244)=0x84;B(BASE+0x245)=0x85;
 for(unsigned f=0;;f++){
  blank();
  unsigned p=f/16%24,t=f/8%2;
  start(0);mark(0,p,t);
  if(p<8)normal(0,88,72,0,0,0);
  else if(p<16){disp|=OBJ;setobj(0,0x2148,0x8058,0);object_mtx(193+t,128,-128,192);}
  else {format(0);bg_mtx(3,192,128,-128,192,0,t*32);}
  switch(p){
  case 0:disp|=64|BG2;setobj(0,0xc48,0x8058,0x7080);REG(0x50)=0x400;break; // Bitmap OBJ 8 over BG
  case 1:disp|=64|BG2;setobj(0,0xc48,0x8058,0x3080);REG(0x50)=0x400;break; // Bitmap OBJ 4 over BG
  case 2:disp|=1u<<31;break; // Extended palette OBJ
  case 3:disp=0x40010210;break; // Extended palette text
  case 4:disp|=BG2;REG(0x50)=0x450;REG(0x52)=0x1000;break; // Alpha hides OBJ
  case 5:disp|=BG2;REG(0x50)=0x450;REG(0x52)=0x0010;break; // Alpha keeps OBJ
  case 6:disp|=BG2;REG(0x50)=0x450;REG(0x52)=0x1010;break; // Additive OBJ
  case 7:normal(1,102,76,256,0,0);disp|=BG2;H(oa)|=1024;REG(0x50)=0x1400;REG(0x52)=0x808;break; // Alpha over overlapping OBJ
  case 8:disp|=64|BG2;setobj(0,0xd48,0x8058,0x7080);REG(0x50)=0x400;break; // Bitmap OBJ 8 over BG
  case 9:disp|=64|BG2;setobj(0,0xd48,0x8058,0x3080);REG(0x50)=0x400;break; // Bitmap OBJ 4 over BG
  case 10:disp|=1u<<31;break; // Extended palette OBJ
  case 11:REG(0x50)=0xd0;REG(0x54)=6;break; // OBJ darken
  case 12:REG(0x6c)=0x8008;break; // Master darken on OBJ
  case 13:REG(0x50)=0x2050;REG(0x52)=0x808;break; // OBJ alpha over backdrop
  case 14:disp|=LIVE;REG(8)=0;H(oa+4)=1024;break; // OBJ behind live 3D
  case 15:object_mtx(193+t,128,-128,192);setobj(1,0x2148,0x8078,0);break; // Side-by-side affine OBJs
  case 16:break; // Affine BG vertical shift
  case 17:REG(0x6c)=0x8008;break; // Master darken on BG
  case 18:REG(0x50)=0x88;REG(0x54)=6;break; // BG brighten
  case 19:disp|=BG1;REG(10)=0x1182;REG(0x50)=0x248;REG(0x52)=0x808;break; // BG alpha over text
  case 20:disp|=BG1;REG(10)=0x1182;REG(0x50)=0x248;REG(0x52)=0x1010;break; // BG additive over text
  case 21:disp|=LIVE;REG(8)=0;break; // BG behind 3D
  case 22:disp|=LIVE;REG(0x50)=0x148;REG(0x52)=0x808;break; // BG alpha over 3D
  case 23:disp|=LIVE;REG(8)=0;REG(0x50)=0x800;break; // Translucent 3D atop BG
  }
  W(base)=disp;draw3d(p==23?14:31);
 }
}
