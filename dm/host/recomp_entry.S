// Static recompilation bridge (recomp.c): native code <-> the recompiled game library's C functions (LAS Recomp's lifter, cpu.h's Cpu layout).
// Written as entry.S is (Apple symbol names; elf_asm.py makes the ELF copy for Android).
//
// 1) _recomp_enter: a switched function's native entry jumps here through its thunk with x16 = the recompiled function (x16 / x17 are free at a call).
//    As dm_gate does: every register saved in a frame on the game's stack, the thread's host stack taken for the C side (a game thread's stack can be
//    16 KB; a lifted function's C frames are large), _recomp_run(frame, fn) builds the Cpu from the frame, runs fn, writes the registers back; then
//    every register is reloaded from the frame (x18 left alone: the guest's x18 is rewritten to the thread slot) and the call returns to its caller.
//    Frame: x0..x30 at 0..240, q0..q31 at 256..767, nzcv 768, fpsr 776, fpcr 784, fn 800; 816 bytes (16-aligned).
// 2) _recomp_call_native(Cpu *c, uint64_t addr): the recompiled code calls code that is not recompiled (the game's own native code, or a host HLE function):
//    x0..x8 and q0..q7 from c, sp = c->sp (the guest's stack, as the original call ran), call, x0..x8 and q0..q7 back into c. The guest's callee-saved
//    registers stay in c untouched (the callee preserves the host's ones it uses), as they would across the real call.

    .text
    .align 4
    .globl _recomp_enter
_recomp_enter:
    sub sp, sp, #816
    stp x0, x1, [sp, #0]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp x8, x9, [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x19, [sp, #144]
    stp x20, x21, [sp, #160]
    stp x22, x23, [sp, #176]
    stp x24, x25, [sp, #192]
    stp x26, x27, [sp, #208]
    stp x28, x29, [sp, #224]
    str x30, [sp, #240]
    str x16, [sp, #800]
    stp q0, q1, [sp, #256]
    stp q2, q3, [sp, #288]
    stp q4, q5, [sp, #320]
    stp q6, q7, [sp, #352]
    stp q8, q9, [sp, #384]
    stp q10, q11, [sp, #416]
    stp q12, q13, [sp, #448]
    stp q14, q15, [sp, #480]
    stp q16, q17, [sp, #512]
    stp q18, q19, [sp, #544]
    stp q20, q21, [sp, #576]
    stp q22, q23, [sp, #608]
    stp q24, q25, [sp, #640]
    stp q26, q27, [sp, #672]
    stp q28, q29, [sp, #704]
    stp q30, q31, [sp, #736]
    mrs x9, nzcv
    str x9, [sp, #768]
    mrs x9, fpsr
    str x9, [sp, #776]
    mrs x9, fpcr
    str x9, [sp, #784]
    mov x19, sp
    mov x0, sp
    bl _recomp_host_stack        // where the C side runs: this thread's recompiled-code stack (below the frames already there when nested)
    mov sp, x0
    mov x0, x19                  // frame
    ldr x1, [x19, #800]          // fn
    bl _recomp_run
    mov sp, x19
    ldr x9, [sp, #784]
    msr fpcr, x9
    ldr x9, [sp, #776]
    msr fpsr, x9
    ldr x9, [sp, #768]
    msr nzcv, x9
    ldp q0, q1, [sp, #256]
    ldp q2, q3, [sp, #288]
    ldp q4, q5, [sp, #320]
    ldp q6, q7, [sp, #352]
    ldp q8, q9, [sp, #384]
    ldp q10, q11, [sp, #416]
    ldp q12, q13, [sp, #448]
    ldp q14, q15, [sp, #480]
    ldp q16, q17, [sp, #512]
    ldp q18, q19, [sp, #544]
    ldp q20, q21, [sp, #576]
    ldp q22, q23, [sp, #608]
    ldp q24, q25, [sp, #640]
    ldp q26, q27, [sp, #672]
    ldp q28, q29, [sp, #704]
    ldp q30, q31, [sp, #736]
    ldp x0, x1, [sp, #0]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x9, [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldr x19, [sp, #152]
    ldp x20, x21, [sp, #160]
    ldp x22, x23, [sp, #176]
    ldp x24, x25, [sp, #192]
    ldp x26, x27, [sp, #208]
    ldp x28, x29, [sp, #224]
    ldr x30, [sp, #240]
    add sp, sp, #816
    ret

    .align 4
    .globl _recomp_call_native_raw
_recomp_call_native_raw:
    stp x29, x30, [sp, #-160]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp x23, x24, [sp, #48]
    stp x25, x26, [sp, #64]
    stp x27, x28, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    mov x19, x0                  // Cpu
    mov x20, sp                  // the host stack, back after the call
    mov x16, x1                  // target
    ldp q0, q1, [x19, #512]
    ldp q2, q3, [x19, #544]
    ldp q4, q5, [x19, #576]
    ldp q6, q7, [x19, #608]
    ldr x9, [x19, #256]          // c->sp: the guest's stack
    mov sp, x9
    ldp x0, x1, [x19, #0]
    ldp x2, x3, [x19, #16]
    ldp x4, x5, [x19, #32]
    ldp x6, x7, [x19, #48]
    ldr x8, [x19, #64]
    blr x16
    stp x0, x1, [x19, #0]
    stp x2, x3, [x19, #16]
    stp x4, x5, [x19, #32]
    stp x6, x7, [x19, #48]
    str x8, [x19, #64]
    stp q0, q1, [x19, #512]
    stp q2, q3, [x19, #544]
    stp q4, q5, [x19, #576]
    stp q6, q7, [x19, #608]
    mov sp, x20
    ldp d14, d15, [sp, #144]
    ldp d12, d13, [sp, #128]
    ldp d10, d11, [sp, #112]
    ldp d8, d9, [sp, #96]
    ldp x27, x28, [sp, #80]
    ldp x25, x26, [sp, #64]
    ldp x23, x24, [sp, #48]
    ldp x21, x22, [sp, #32]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #160
    ret
