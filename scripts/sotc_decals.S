# sotc: the projected decals are culled with the rest of the scene (sotc_modes.py DECAL_CULL).
#
# The game culls its scene on the GPU in the frame's first job (0xc6670: the shadow views, then the main view)
# and its decals later, in a dispatch recorded after the shadow maps (0xc53d0). Its render thread then waits for
# that dispatch's end-of-pipe label (0x11e1cf) to know which decals to draw. The port writes a label when its
# draw thread gets there, so that wait lasts until every shadow draw of the frame is recorded (thousands).
# What the game builds after the decals cannot be sent until then: once per frame the draw thread runs out of work.
#
# The decals' cull only needs what the main view's cull has just used: the camera, the section list and the
# occluder depth map. So it is recorded right behind it, in the first job, and its label comes before the shadow
# maps. Same shader, same inputs, same bits: the picture does not change.
#   0xca99b  the label is cleared with the other two, before the first job is launched
#   0xc7264  the first job culls the decals after the main view (early, below)
#   0xc549c  the later job is not launched
#
# Placed over a function nothing calls (0x1a8dd0, 0x216 bytes). Assembled with:
#   as --64 -o d.o sotc_decals.S && ld -Ttext=0x1a8dd0 --defsym gpu_label=0x925c0 --defsym decal_cull=0xc5200 \
#     -o d.elf d.o && objcopy -O binary -j .text d.elf d.bin
.intel_syntax noprefix
.text
.globl _start
_start:

# In place of "call 0x925c0" at 0xc7264 (the main view's label). r12 = the job's render context.
early:
 push rax
 call gpu_label
 mov rax,qword ptr [r12+0xe0]           # the view's constants as the CPU wrote them: ctx+0x98 is the buffer the
 xchg rax,qword ptr [r12+0x98]          # GPU copies them to, and that copy may still be queued
 mov qword ptr [rsp],rax
 mov rdi,r12
 call decal_cull
 pop rax
 mov qword ptr [r12+0x98],rax
 ret
end:
