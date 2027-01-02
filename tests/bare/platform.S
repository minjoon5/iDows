// SPDX-License-Identifier: GPL-3.0-or-later

// What stands for libsystem_platform in the shared cache of mkroot.py: functions of that library's names,
// 256 bytes apart, as simple as can be. Each leaves a mark in x9, so that the program sees whether this
// code ran or ikernel's (kernel/routines.cpp).
    .globl _start
_start:
    .balign 256             // x0 = _platform_memmove(x0, x1, x2)
    mov x9, #0x77
    cbz x2, 9f
    sub x3, x0, x1
    cmp x3, x2
    b.lo 2f
    mov x3, #0
1:  ldrb w4, [x1, x3]
    strb w4, [x0, x3]
    add x3, x3, #1
    cmp x3, x2
    b.ne 1b
    ret
2:  sub x2, x2, #1
    ldrb w4, [x1, x2]
    strb w4, [x0, x2]
    cbnz x2, 2b
9:  ret
    .balign 256             // x0 = _platform_memset(x0, w1, x2)
    mov x9, #0x77
    mov x3, #0
1:  cmp x3, x2
    b.eq 9f
    strb w1, [x0, x3]
    add x3, x3, #1
    b 1b
9:  ret
    .balign 256             // _platform_bzero(x0, x1)
    mov x9, #0x77
1:  cbz x1, 9f
    sub x1, x1, #1
    strb wzr, [x0, x1]
    b 1b
9:  ret
    .balign 256             // _platform_memset_pattern4: one that ikernel leaves as it is
    mov x9, #0x77
    ret
