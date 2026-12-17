// SPDX-License-Identifier: GPL-3.0-or-later
// Stream tiles to both OBJ banks. Keep OAM and the palette stable so
// restoring the sprite cannot depend on an unrelated invalidation.
#include "common.h"

static void display(unsigned flags){
 W(BASE)=W(BASE+4096)=0x10010|flags;
}

static void word(unsigned i,unsigned color){
 // Two adjacent tile rows include the first visible line of the sprite.
 unsigned addr=OBJV+(1+4*((i/16)%2))*64+4*(i%16);
 W(addr)=W(addr+0x200000)=color*0x01010101;
}

__attribute__((noreturn)) void _start(void){
 init();
 for(unsigned sub=0;sub<2;sub++){
  start(sub);
  normal(0,96,80,0,0,0);
  for(unsigned i=0;i<1024;i+=4)W(OBJV+(sub<<21)+i)=0x02020202;
  REG(0x4a)=0x3f00;
 }
 for(unsigned f=0;;f++){
  blank();
  unsigned phase=(f/16)%4,pose=(f/8)%2;
  // 0 reveals mid-frame. 1 stays hidden. 2 shows the last tile from
  // phase 1 without another write. 3 uses the new tile as an OBJ window.
  if(f%16==0 && (phase==0 || phase==3))
   H(OAM)=H(OAM+1024)=0x2000|80|(phase==3?0x800:0);
  display(phase==2?OBJ:phase==3?BG2:0);
  if(phase==2)continue;
  unsigned color=phase==3?pose:phase==1?3:pose?4:1;
  for(unsigned y=0;y<64;y++){
   while(H(BASE+6)!=y){}
   while(!(H(BASE+4)&2)){}
   word(y,y<32?2:color);
  }
  if(phase==3){
   while(H(BASE+6)!=75){}
   display(OBJ|BG2);
  }
  while(H(BASE+6)!=80){}
  if(phase==0)display(OBJ);
  if(phase==3)display(OBJ|BG2|0x8000);
 }
}
