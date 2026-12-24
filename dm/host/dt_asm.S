    .text
    .p2align 2
    .macro save_x base
    stp x0, x1, [\base]
    stp x2, x3, [\base, #0x10]
    stp x4, x5, [\base, #0x20]
    stp x6, x7, [\base, #0x30]
    stp x8, x9, [\base, #0x40]
    stp x10, x11, [\base, #0x50]
    stp x12, x13, [\base, #0x60]
    stp x14, x15, [\base, #0x70]
    stp x18, x19, [\base, #0x90]
    stp x20, x21, [\base, #0xa0]
    stp x22, x23, [\base, #0xb0]
    stp x24, x25, [\base, #0xc0]
    stp x26, x27, [\base, #0xd0]
    stp x28, x29, [\base, #0xe0]
    .endm
// a probe: in from the island by BLR with x16, x17, x30 already on the stack (32 bytes), x16 = its values { this, callback, user, place }
    .globl dt_ctx_common
    .hidden dt_ctx_common
dt_ctx_common:
    sub sp, sp, #0x330
    save_x sp
    add x2, sp, #0x330
    ldp x0, x1, [x2]
    stp x0, x1, [sp, #0x80]
    ldr x0, [sp, #0x340]
    add x1, sp, #0x350
    stp x0, x1, [sp, #0xf0]
    mrs x0, nzcv
    ldr x1, [x16, #24]
    stp x0, x1, [sp, #0x100]
    str x30, [sp, #0x320]
    add x0, sp, #0x110
    stp q0, q1, [x0]
    stp q2, q3, [x0, #0x20]
    stp q4, q5, [x0, #0x40]
    stp q6, q7, [x0, #0x60]
    stp q8, q9, [x0, #0x80]
    stp q10, q11, [x0, #0xa0]
    stp q12, q13, [x0, #0xc0]
    stp q14, q15, [x0, #0xe0]
    stp q16, q17, [x0, #0x100]
    stp q18, q19, [x0, #0x120]
    stp q20, q21, [x0, #0x140]
    stp q22, q23, [x0, #0x160]
    stp q24, q25, [x0, #0x180]
    stp q26, q27, [x0, #0x1a0]
    stp q28, q29, [x0, #0x1c0]
    stp q30, q31, [x0, #0x1e0]
    mov x0, sp
    ldp x2, x1, [x16, #8]
    blr x2
    add x0, sp, #0x110
    ldp q0, q1, [x0]
    ldp q2, q3, [x0, #0x20]
    ldp q4, q5, [x0, #0x40]
    ldp q6, q7, [x0, #0x60]
    ldp q8, q9, [x0, #0x80]
    ldp q10, q11, [x0, #0xa0]
    ldp q12, q13, [x0, #0xc0]
    ldp q14, q15, [x0, #0xe0]
    ldp q16, q17, [x0, #0x100]
    ldp q18, q19, [x0, #0x120]
    ldp q20, q21, [x0, #0x140]
    ldp q22, q23, [x0, #0x160]
    ldp q24, q25, [x0, #0x180]
    ldp q26, q27, [x0, #0x1a0]
    ldp q28, q29, [x0, #0x1c0]
    ldp q30, q31, [x0, #0x1e0]
    ldr x0, [sp, #0x100]
    msr nzcv, x0
    ldp x0, x1, [sp, #0x80]
    add x2, sp, #0x330
    stp x0, x1, [x2]
    ldr x0, [sp, #0xf0]
    str x0, [sp, #0x340]
    ldr x30, [sp, #0x320]
    ldp x0, x1, [sp]
    ldp x2, x3, [sp, #0x10]
    ldp x4, x5, [sp, #0x20]
    ldp x6, x7, [sp, #0x30]
    ldp x8, x9, [sp, #0x40]
    ldp x10, x11, [sp, #0x50]
    ldp x12, x13, [sp, #0x60]
    ldp x14, x15, [sp, #0x70]
    ldp x18, x19, [sp, #0x90]
    ldp x20, x21, [sp, #0xa0]
    ldp x22, x23, [sp, #0xb0]
    ldp x24, x25, [sp, #0xc0]
    ldp x26, x27, [sp, #0xd0]
    ldp x28, x29, [sp, #0xe0]
    add sp, sp, #0x330
    ret
// a function under test: x16 = its dt_rec. The game's or ours at once, or a compared call
    .globl dt_checked_entry
    .hidden dt_checked_entry
dt_checked_entry:
    ldr w17, [x16]
    cmp w17, #1
    b.lo 1f
    b.eq 2f
    ldr w17, [x16, #8]
    add w17, w17, #1
    str w17, [x16, #8]
    stp x0, x1, [sp, #-16]!
    ldr w0, [x16, #4]
    sub w0, w0, #1
    tst w17, w0
    ldp x0, x1, [sp], #16
    b.eq 3f
1:  ldr x17, [x16, #0x18]
    br x17
2:  ldr x17, [x16, #0x10]
    br x17
3:  stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #0x310
    save_x sp
    add x17, sp, #0x320
    str x17, [sp, #0xf8]
    add x17, sp, #0x110
    stp q0, q1, [x17]
    stp q2, q3, [x17, #0x20]
    stp q4, q5, [x17, #0x40]
    stp q6, q7, [x17, #0x60]
    mov x0, x16
    mov x1, sp
    bl dt_run_check
    ldp x0, x1, [sp]
    add x17, sp, #0x110
    ldp q0, q1, [x17]
    ldp q2, q3, [x17, #0x20]
    add sp, sp, #0x310
    ldp x29, x30, [sp], #16
    ret
// int dt_call(fn, ctx, guard, stack units): the arguments from ctx, the results back into it
    .globl dt_call
    .hidden dt_call
    .globl dt_trip
    .hidden dt_trip
dt_call:
    stp x29, x30, [sp, #-0xc0]!
    mov x29, sp
    stp x19, x20, [sp, #0x10]
    stp x21, x22, [sp, #0x20]
    stp x23, x24, [sp, #0x30]
    stp x25, x26, [sp, #0x40]
    stp x27, x28, [sp, #0x50]
    stp d8, d9, [sp, #0x60]
    stp d10, d11, [sp, #0x70]
    stp d12, d13, [sp, #0x80]
    stp d14, d15, [sp, #0x90]
    stp x1, x2, [sp, #0xa0]
    mov x16, x0
    mov x17, x1
    cbz x2, 1f
    mov x4, sp
    str x4, [x2]
    mov w4, #1
    str w4, [x2, #20]
1:  cbz x3, 3f
    ldr x4, [x17, #0xf8]
    add x4, x4, x3, lsl #4
2:  ldp x5, x6, [x4, #-16]!
    stp x5, x6, [sp, #-16]!
    subs x3, x3, #1
    b.ne 2b
3:  add x0, x17, #0x110
    ldp q0, q1, [x0]
    ldp q2, q3, [x0, #0x20]
    ldp q4, q5, [x0, #0x40]
    ldp q6, q7, [x0, #0x60]
    ldp x0, x1, [x17]
    ldp x2, x3, [x17, #0x10]
    ldp x4, x5, [x17, #0x20]
    ldp x6, x7, [x17, #0x30]
    ldr x8, [x17, #0x40]
    blr x16
    mov sp, x29
    ldp x16, x17, [sp, #0xa0]
    stp x0, x1, [x16]
    add x16, x16, #0x110
    stp q0, q1, [x16]
    stp q2, q3, [x16, #0x20]
    cbz x17, 4f
    str wzr, [x17, #20]
4:  mov w0, #0
5:  ldp x19, x20, [sp, #0x10]
    ldp x21, x22, [sp, #0x20]
    ldp x23, x24, [sp, #0x30]
    ldp x25, x26, [sp, #0x40]
    ldp x27, x28, [sp, #0x50]
    ldp d8, d9, [sp, #0x60]
    ldp d10, d11, [sp, #0x70]
    ldp d12, d13, [sp, #0x80]
    ldp d14, d15, [sp, #0x90]
    ldp x29, x30, [sp], #0xc0
    ret
dt_trip:                       // (dt_fault sent us here: x0 = the stack dt_call had)
    mov sp, x0
    mov w0, #1
    b 5b
    .section .note.GNU-stack,"",%progbits
