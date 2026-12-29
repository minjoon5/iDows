// SPDX-License-Identifier: GPL-3.0-or-later

// The dynamic linker of a root that has nothing to link: on to the program, whose code begins a
// page after its header ([sp] is the header's address).
    .globl _start
_start:
    ldr x0, [sp]
    add x0, x0, #0x4000
    br x0
