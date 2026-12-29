// SPDX-License-Identifier: GPL-3.0-or-later

// Access to guest memory that may fault, and a system call that may be cancelled. The signal
// handler (signals.cpp) knows these by their addresses.

    .intel_syntax noprefix

// ---- guest memory ----
//
// A fault in [idroid_guest_word_fault_lo, idroid_guest_word_fault_hi) that ikernel has no page for
// goes on at idroid_guest_word_recover, which returns -1. Nothing here pushes on the stack, except
// the 16-byte exchange, which keeps rbx in a register.
// In their own section so host tests linking this file with --gc-sections drop the rest.
    .section .text.guest_word,"ax",@progbits
    .globl idroid_guest_word_fault_lo
    .globl idroid_guest_word_fault_hi
    .globl idroid_guest_word_recover

    .macro function name
    .globl \name
    .type \name, @function
    .p2align 4
\name:
    .endm

idroid_guest_word_fault_lo:

// int idroid_guest_store32(void* addr, uint32_t value)
    function idroid_guest_store32
    mov dword ptr [rdi], esi
    xor eax, eax
    ret

// int idroid_guest_write(void* dst, const void* src, size_t n)
// Copies n bytes into or out of guest memory. An aligned 1, 2, 4 or 8 bytes is one load and one
// store, as XNU's copyin and copyout keep a word whole: another guest thread never sees half a
// port name.
    function idroid_guest_write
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

// int idroid_guest_casN(uintN_t* addr, uintN_t* expected, uintN_t desired)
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
    cas idroid_guest_cas8, al, dl, byte
    cas idroid_guest_cas16, ax, dx, word
    cas idroid_guest_cas32, eax, edx, dword
    cas idroid_guest_cas64, rax, rdx, qword

// int idroid_guest_cas128(void* addr, void* expected, const void* desired), addr 16-byte aligned
    function idroid_guest_cas128
    mov r8, rbx
    mov r9, rdx
    mov rbx, qword ptr [r9]
    mov rcx, qword ptr [r9 + 8]
    mov rax, qword ptr [rsi]
    mov rdx, qword ptr [rsi + 8]
    .globl idroid_guest_cas128_site
idroid_guest_cas128_site:
    lock cmpxchg16b xmmword ptr [rdi]
    mov rbx, r8
    jne 1f
    mov eax, 1
    ret
1:  mov qword ptr [rsi], rax
    mov qword ptr [rsi + 8], rdx
    xor eax, eax
    ret

// int idroid_guest_load_acq(const void* addr, uint64_t* out, unsigned size)   1, 2, 4 or 8 bytes
// Every load of this processor's is an acquire, aligned or not.
    function idroid_guest_load_acq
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

// int idroid_guest_store_rel(void* addr, uint64_t val, unsigned size)
// Every store of this processor's is a release.
    function idroid_guest_store_rel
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

idroid_guest_word_fault_hi:
    .globl idroid_guest_cas128_recover
idroid_guest_cas128_recover:
    mov rbx, r8
idroid_guest_word_recover:
    mov eax, -1
    ret

// ---- a system call that may be cancelled ----
//
// long idroid_cancel_syscall(const uint32_t* cancel_flags, long num,
//                            long a0, long a1, long a2, long a3, long a4, long a5)
// Looks at (flags & (UT_NOTCANCELPT|UT_CANCELDISABLE|UT_CANCEL|UT_CANCELED)) == UT_CANCEL,
// (flags & 0x3c) == 0x08, right before the system call. A kCancelSignal in
// [idroid_cancel_syscall_lo, idroid_cancel_syscall_hi) goes on at idroid_cancel_syscall_eintr
// (-EINTR), so none is lost between the look and the kernel.
    .section .text.cancel_syscall,"ax",@progbits
    .globl idroid_cancel_syscall_lo
    .globl idroid_cancel_syscall_hi
    .globl idroid_cancel_syscall_eintr
    function idroid_cancel_syscall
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
idroid_cancel_syscall_lo:
    mov ecx, dword ptr [r11]
    and ecx, 0x3c
    cmp ecx, 0x08
    je idroid_cancel_syscall_eintr
    syscall
idroid_cancel_syscall_hi:
    ret
1:  syscall
    ret
idroid_cancel_syscall_eintr:
    mov rax, -4
    ret

    .section .note.GNU-stack,"",%progbits
