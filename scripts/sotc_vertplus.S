# sotc: the Vert+ projection rewrite (sotc_modes.py VERT_PLUS_CODE), assembled at 0x5580a0:
#   as --64 -o p.o sotc_vertplus.S && ld -Ttext=0x5580a0 --defsym tanf=0x138f410 --defsym half=0x13aad0c \
#     --defsym one=0x13aad10 --defsym sign=0x13aad30 -o p.elf p.o && objcopy -O binary -j .text p.elf p.bin
# 0x11111111 = ADD (4 - bits of the window aspect A), 0x22222222 = INVK (A*9/16 as a float).
.intel_syntax noprefix
.text
.globl _start
_start:
 push rbp
 mov rbp,rsp
 push r14
 push rbx
 sub rsp,0x10
 mov rbx,rdi
 vmovss dword ptr [rbp-0x1c],xmm0
 test dl,dl
 je 2f
 vsubss xmm3,xmm1,xmm2
 vdivss xmm4,xmm1,xmm3
 jmp 3f
2:
 vsubss xmm3,xmm2,xmm1
 vdivss xmm4,xmm2,xmm3
3:
 vmulss xmm5,xmm1,xmm2
 vxorps xmm5,xmm5,xmmword ptr [rip+sign]
 vdivss xmm5,xmm5,xmm3
 vmovss dword ptr [rbx+0x28],xmm4
 vmovss dword ptr [rbx+0x38],xmm5
 vxorps xmm2,xmm2,xmm2
 vmovups xmmword ptr [rbx+4],xmm2
 vmovups xmmword ptr [rbx+0x18],xmm2
 mov qword ptr [rbx+0x2c],0x3f800000
 xor ecx,ecx
 mov dword ptr [rbx+0x34],ecx
 mov dword ptr [rbx+0x3c],ecx
 vmovss xmm0,dword ptr [rsi]
 vmulss xmm0,xmm0,dword ptr [rip+half]
 call tanf
 vmovss xmm1,dword ptr [rip+one]
 mov eax,dword ptr [rbp-0x1c]
 add eax,0x11111111
 cmp eax,8
 ja 1f
 mov eax,0x22222222
 vmovd xmm1,eax
1:
 vdivss xmm0,xmm1,xmm0
 vmovss dword ptr [rbx+0x14],xmm0
 vdivss xmm0,xmm0,dword ptr [rbp-0x1c]
 vmovss dword ptr [rbx],xmm0
 mov rax,rbx
 add rsp,0x10
 pop rbx
 pop r14
 pop rbp
 ret
