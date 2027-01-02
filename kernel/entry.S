// SPDX-License-Identifier: GPL-3.0-or-later

// Access to guest memory that may fault, and a system call that may be cancelled. The signal
// handler (signals.cpp) knows these by their addresses.

    .intel_syntax noprefix

// ---- guest memory ----
//
// A fault in [idows_guest_word_fault_lo, idows_guest_word_fault_hi) that ikernel has no page for
// goes on at idows_guest_word_recover, which returns -1. Nothing here pushes on the stack, except
// the 16-byte exchange, which keeps rbx in a register.
// In their own section so host tests linking this file with --gc-sections drop the rest.
    .section .text.guest_word,"ax",@progbits
    .globl idows_guest_word_fault_lo
    .globl idows_guest_word_fault_hi
    .globl idows_guest_word_recover

    .macro function name
    .globl \name
    .type \name, @function
    .p2align 4
\name:
    .endm

idows_guest_word_fault_lo:

// int idows_guest_store32(void* addr, uint32_t value)
    function idows_guest_store32
    mov dword ptr [rdi], esi
    xor eax, eax
    ret

// int idows_guest_write(void* dst, const void* src, size_t n)
// Copies n bytes into or out of guest memory. An aligned 1, 2, 4 or 8 bytes is one load and one
// store, as XNU's copyin and copyout keep a word whole: another guest thread never sees half a
// port name.
    function idows_guest_write
    cmp rdx, 8
    jb 2f
    cmp rdx, 256
    jae 7f
1:  mov rax, qword ptr [rsi]
    mov qword ptr [rdi], rax
    add rsi, 8
    add rdi, 8
    sub rdx, 8
    cmp rdx, 8
    jae 1b
2:  test dl, 4
    jz 4f
    mov eax, dword ptr [rsi]
    mov dword ptr [rdi], eax
    add rsi, 4
    add rdi, 4
4:  test dl, 2
    jz 5f
    movzx eax, word ptr [rsi]
    mov word ptr [rdi], ax
    add rsi, 2
    add rdi, 2
5:  test dl, 1
    jz 3f
    movzx eax, byte ptr [rsi]
    mov byte ptr [rdi], al
3:  xor eax, eax
    ret
7:  mov rcx, rdx
    rep movsb
    xor eax, eax
    ret

// int idows_guest_casN(uintN_t* addr, uintN_t* expected, uintN_t desired)
// Sequentially consistent. 1 on swap, 0 on mismatch (*expected updated), -1 on a fault. The
// expected value is ikernel's own memory.
    .macro cas name, a, d, size
    function \name
    mov \a, \size ptr [rsi]
    lock cmpxchg \size ptr [rdi], \d
    jne 1f
    mov eax, 1
    ret
1:  mov \size ptr [rsi], \a
    xor eax, eax
    ret
    .endm
    cas idows_guest_cas8, al, dl, byte
    cas idows_guest_cas16, ax, dx, word
    cas idows_guest_cas32, eax, edx, dword
    cas idows_guest_cas64, rax, rdx, qword

// int idows_guest_cas128(void* addr, void* expected, const void* desired), addr 16-byte aligned
    function idows_guest_cas128
    mov r8, rbx
    mov r9, rdx
    mov rbx, qword ptr [r9]
    mov rcx, qword ptr [r9 + 8]
    mov rax, qword ptr [rsi]
    mov rdx, qword ptr [rsi + 8]
    .globl idows_guest_cas128_site
idows_guest_cas128_site:
    lock cmpxchg16b xmmword ptr [rdi]
    mov rbx, r8
    jne 1f
    mov eax, 1
    ret
1:  mov qword ptr [rsi], rax
    mov qword ptr [rsi + 8], rdx
    xor eax, eax
    ret

// int idows_guest_load_acq(const void* addr, uint64_t* out, unsigned size)   1, 2, 4 or 8 bytes
// Every load of this processor's is an acquire, aligned or not.
    function idows_guest_load_acq
    cmp edx, 8
    je 8f
    cmp edx, 4
    je 4f
    cmp edx, 2
    je 2f
    cmp edx, 1
    jne 9f
    movzx eax, byte ptr [rdi]
    jmp 1f
2:  movzx eax, word ptr [rdi]
    jmp 1f
4:  mov eax, dword ptr [rdi]
    jmp 1f
8:  mov rax, qword ptr [rdi]
1:  mov qword ptr [rsi], rax
    xor eax, eax
    ret
9:  mov eax, -1
    ret

// int idows_guest_store_rel(void* addr, uint64_t val, unsigned size)
// Every store of this processor's is a release.
    function idows_guest_store_rel
    cmp edx, 8
    je 8f
    cmp edx, 4
    je 4f
    cmp edx, 2
    je 2f
    cmp edx, 1
    jne 9f
    mov byte ptr [rdi], sil
    jmp 1f
2:  mov word ptr [rdi], si
    jmp 1f
4:  mov dword ptr [rdi], esi
    jmp 1f
8:  mov qword ptr [rdi], rsi
1:  xor eax, eax
    ret
9:  mov eax, -1
    ret

// int idows_guest_move(void* dst, const void* src, size_t n), n > 0
// As memmove. Up to 256 bytes, and the ends of more, are all loaded before any is stored, so that it
// does not matter how the two lie. An aligned 2, 4 or 8 bytes is one load and one store.
    function idows_guest_move
    cmp rdx, 16
    ja 3f
    cmp edx, 8
    jb 1f
    mov rax, qword ptr [rsi]
    mov rcx, qword ptr [rsi + rdx - 8]
    mov qword ptr [rdi], rax
    mov qword ptr [rdi + rdx - 8], rcx
    xor eax, eax
    ret
1:  cmp edx, 4
    jb 1f
    mov eax, dword ptr [rsi]
    mov ecx, dword ptr [rsi + rdx - 4]
    mov dword ptr [rdi], eax
    mov dword ptr [rdi + rdx - 4], ecx
    xor eax, eax
    ret
1:  cmp edx, 2
    jb 1f
    movzx eax, word ptr [rsi]
    movzx ecx, byte ptr [rsi + rdx - 1]
    mov word ptr [rdi], ax
    je 2f
    mov byte ptr [rdi + 2], cl
2:  xor eax, eax
    ret
1:  movzx eax, byte ptr [rsi]
    mov byte ptr [rdi], al
    xor eax, eax
    ret
3:  cmp rdx, 32
    ja 4f
    vmovdqu xmm0, xmmword ptr [rsi]
    vmovdqu xmm1, xmmword ptr [rsi + rdx - 16]
    vmovdqu xmmword ptr [rdi], xmm0
    vmovdqu xmmword ptr [rdi + rdx - 16], xmm1
    xor eax, eax
    ret
4:  cmp rdx, 64
    ja 5f
    vmovdqu ymm0, ymmword ptr [rsi]
    vmovdqu ymm1, ymmword ptr [rsi + rdx - 32]
    vmovdqu ymmword ptr [rdi], ymm0
    vmovdqu ymmword ptr [rdi + rdx - 32], ymm1
    jmp 9f
5:  vmovdqu ymm0, ymmword ptr [rsi]
    vmovdqu ymm1, ymmword ptr [rsi + 32]
    vmovdqu ymm4, ymmword ptr [rsi + rdx - 32]
    vmovdqu ymm5, ymmword ptr [rsi + rdx - 64]
    cmp rdx, 128
    ja 6f
    vmovdqu ymmword ptr [rdi], ymm0
    vmovdqu ymmword ptr [rdi + 32], ymm1
    vmovdqu ymmword ptr [rdi + rdx - 64], ymm5
    vmovdqu ymmword ptr [rdi + rdx - 32], ymm4
    jmp 9f
6:  vmovdqu ymm2, ymmword ptr [rsi + 64]
    vmovdqu ymm3, ymmword ptr [rsi + 96]
    vmovdqu ymm6, ymmword ptr [rsi + rdx - 96]
    vmovdqu ymm7, ymmword ptr [rsi + rdx - 128]
    lea r8, [rdi + rdx]  // dst's end
    cmp rdx, 256
    ja 7f
    vmovdqu ymmword ptr [rdi], ymm0
    vmovdqu ymmword ptr [rdi + 32], ymm1
    vmovdqu ymmword ptr [rdi + 64], ymm2
    vmovdqu ymmword ptr [rdi + 96], ymm3
    jmp 8f
// More: the middle, in aligned stores, and then the ends.
7:  mov r9, rdi
    mov rax, rdi
    sub rax, rsi
    cmp rax, rdx
    jb 7f  // dst is within src's bytes: from the last to the first
    mov rcx, rdi
    or rdi, 63
    inc rdi
    sub rcx, rdi
    sub rsi, rcx
    cmp rdx, 4096
    jb 1f
    neg rax
    cmp rax, rdx
    jb 1f
    mov rcx, r8
    sub rcx, rdi
    rep movsb
    vmovdqu ymmword ptr [r9], ymm0
    vmovdqu ymmword ptr [r9 + 32], ymm1
    jmp 9f
1:  lea r10, [r8 - 128]
2:  vmovdqu ymm8, ymmword ptr [rsi]
    vmovdqu ymm9, ymmword ptr [rsi + 32]
    vmovdqu ymm10, ymmword ptr [rsi + 64]
    vmovdqu ymm11, ymmword ptr [rsi + 96]
    vmovdqa ymmword ptr [rdi], ymm8
    vmovdqa ymmword ptr [rdi + 32], ymm9
    vmovdqa ymmword ptr [rdi + 64], ymm10
    vmovdqa ymmword ptr [rdi + 96], ymm11
    sub rsi, -128
    sub rdi, -128
    cmp rdi, r10
    jb 2b
    vmovdqu ymmword ptr [r9], ymm0
    vmovdqu ymmword ptr [r9 + 32], ymm1
8:  vmovdqu ymmword ptr [r8 - 128], ymm7
    vmovdqu ymmword ptr [r8 - 96], ymm6
    vmovdqu ymmword ptr [r8 - 64], ymm5
    vmovdqu ymmword ptr [r8 - 32], ymm4
    jmp 9f
7:  add rsi, rdx
    lea rcx, [r8 - 1]
    and rcx, -32
    mov rdi, rcx
    sub rcx, r8
    add rsi, rcx
    lea r10, [r9 + 128]
2:  vmovdqu ymm8, ymmword ptr [rsi - 32]
    vmovdqu ymm9, ymmword ptr [rsi - 64]
    vmovdqu ymm10, ymmword ptr [rsi - 96]
    vmovdqu ymm11, ymmword ptr [rsi - 128]
    vmovdqa ymmword ptr [rdi - 32], ymm8
    vmovdqa ymmword ptr [rdi - 64], ymm9
    vmovdqa ymmword ptr [rdi - 96], ymm10
    vmovdqa ymmword ptr [rdi - 128], ymm11
    add rsi, -128
    add rdi, -128
    cmp rdi, r10
    ja 2b
    vmovdqu ymmword ptr [r8 - 32], ymm4
    vmovdqu ymmword ptr [r9], ymm0
    vmovdqu ymmword ptr [r9 + 32], ymm1
    vmovdqu ymmword ptr [r9 + 64], ymm2
    vmovdqu ymmword ptr [r9 + 96], ymm3
9:  vzeroupper
    xor eax, eax
    ret

// int idows_guest_fill(void* dst, int byte, size_t n), n > 0: as memset
    function idows_guest_fill
    movzx esi, sil
    mov rax, 0x0101010101010101
    imul rax, rsi
    cmp rdx, 16
    ja 3f
    cmp edx, 8
    jb 1f
    mov qword ptr [rdi], rax
    mov qword ptr [rdi + rdx - 8], rax
    xor eax, eax
    ret
1:  cmp edx, 4
    jb 1f
    mov dword ptr [rdi], eax
    mov dword ptr [rdi + rdx - 4], eax
    xor eax, eax
    ret
1:  mov byte ptr [rdi + rdx - 1], al
    cmp edx, 2
    jb 1f
    mov word ptr [rdi], ax
1:  mov byte ptr [rdi], al
    xor eax, eax
    ret
3:  vmovq xmm0, rax
    vpbroadcastq ymm0, xmm0
    cmp rdx, 32
    ja 4f
    vmovdqu xmmword ptr [rdi], xmm0
    vmovdqu xmmword ptr [rdi + rdx - 16], xmm0
    jmp 9f
4:  vmovdqu ymmword ptr [rdi], ymm0
    vmovdqu ymmword ptr [rdi + rdx - 32], ymm0
    cmp rdx, 64
    jbe 9f
    vmovdqu ymmword ptr [rdi + 32], ymm0
    vmovdqu ymmword ptr [rdi + rdx - 64], ymm0
    cmp rdx, 128
    jbe 9f
    lea r8, [rdi + rdx]
    or rdi, 63
    inc rdi
    cmp rdx, 4096
    jb 1f
    mov rcx, r8
    sub rcx, rdi
    rep stosb
    jmp 9f
1:  lea r10, [r8 - 64]
    cmp rdi, r10
    jae 9f
2:  vmovdqa ymmword ptr [rdi], ymm0
    vmovdqa ymmword ptr [rdi + 32], ymm0
    add rdi, 64
    cmp rdi, r10
    jb 2b
9:  vzeroupper
    xor eax, eax
    ret

// int idows_guest_writable(void* p): whether the byte there can be written, which leaves it as it is
    function idows_guest_writable
    lock add byte ptr [rdi], 0
    xor eax, eax
    ret

idows_guest_word_fault_hi:
    .globl idows_guest_cas128_recover
idows_guest_cas128_recover:
    mov rbx, r8
idows_guest_word_recover:
    vzeroupper
    mov eax, -1
    ret

// ---- a system call that may be cancelled ----
//
// long idows_cancel_syscall(const uint32_t* cancel_flags, long num,
//                            long a0, long a1, long a2, long a3, long a4, long a5)
// Looks at (flags & (UT_NOTCANCELPT|UT_CANCELDISABLE|UT_CANCEL|UT_CANCELED)) == UT_CANCEL,
// (flags & 0x3c) == 0x08, right before the system call. A kCancelSignal in
// [idows_cancel_syscall_lo, idows_cancel_syscall_hi) goes on at idows_cancel_syscall_eintr
// (-EINTR), so none is lost between the look and the kernel.
    .section .text.cancel_syscall,"ax",@progbits
    .globl idows_cancel_syscall_lo
    .globl idows_cancel_syscall_hi
    .globl idows_cancel_syscall_eintr
    function idows_cancel_syscall
    mov r11, rdi
    mov rax, rsi
    mov rdi, rdx
    mov rsi, rcx
    mov rdx, r8
    mov r10, r9
    mov r8, qword ptr [rsp + 8]
    mov r9, qword ptr [rsp + 16]
    test r11, r11
    jz 1f
idows_cancel_syscall_lo:
    mov ecx, dword ptr [r11]
    and ecx, 0x3c
    cmp ecx, 0x08
    je idows_cancel_syscall_eintr
    syscall
idows_cancel_syscall_hi:
    ret
1:  syscall
    ret
idows_cancel_syscall_eintr:
    mov rax, -4
    ret

    .section .note.GNU-stack,"",%progbits
