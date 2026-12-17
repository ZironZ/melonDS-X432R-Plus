.arm
.global _start
_start:
 ldr r0,=0x04000301
 mov r1,#0x80
1: strb r1,[r0]
 b 1b
