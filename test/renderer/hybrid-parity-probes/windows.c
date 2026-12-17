// SPDX-License-Identifier: GPL-3.0-or-later
// Two poses per configuration. Keep the primary mask and the artwork
// identical while unrelated sprites enter, cross its rows and leave.
#include "common.h"

__attribute__((noreturn)) void _start(void){
 init();
 for(unsigned f=0;;++f){
  blank();
  unsigned p=f/16%26,t=f/8%2,j=p%12;
  start(0);mark(0,p,t);
  disp|=0x8000;
  REG(0x4a)=0x3f00;
  if(p>=24){
   // Move a distant, inverted mask across a continuously scrolling BG.
   // Its first/last row must not interrupt interpolation in the centre.
   format(0);
   normal(0,176,p==24?12:86,0,0,2048);
   REG(0x4a)=0x003f;
   bg_mtx(3,256,0,0,0,t*32,-88*192);
   W(base)=disp;draw3d(31);rows(5);
   continue;
  }
  if(p<12){
   format(0);
   normal(0,96,74,0,0,2048);
   bg_mtx(3,192,128,-128,192,t*32,0);
  }else{
   disp|=OBJ|BG2;
   setobj(0,0x2948,0x8058,0);
   object_mtx(193+t,128,-128,192);
  }
  switch(j){
  case 1:case 2:case 9:case 10:
   normal(1,176,j==2?12:86+(j==9?t*11:0),0,0,0);
   if(j!=10)REG(0x4a)=0x3f10;
   break;
  case 3:disp|=8192;REG(0x40)=0x0826;break; // WIN0 separate
  case 4:disp|=8192;REG(0x48)=0;break; // WIN0 clips left
  case 5:normal(1,176,86,0,0,2048);break; // separate mask
  case 6:normal(1,106,86,0,0,2048);break; // intersecting masks
  case 7:REG(0x4a)=0x003f;break; // inverted
  case 8:REG(0x6c)=0x8008;break; // master darken
  case 11:disp|=16384;REG(0x48)=0;break; // WIN1 clips centre
  }
  W(base)=disp;draw3d(31);
 }
}
