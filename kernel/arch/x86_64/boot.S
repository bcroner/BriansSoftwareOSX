/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (C) 2026 Brian Croner - BriansSoftwareOSX */

/* Multiboot2 enters in 32-bit protected mode with paging off, and the kernel stays there. */

.section .multiboot2, "a"
.align 8
mb2_header_start:
    .long 0xE85250D6
    .long 0
    .long mb2_header_end - mb2_header_start
    .long -(0xE85250D6 + 0 + (mb2_header_end - mb2_header_start))
    .short 0
    .short 0
    .long 8
mb2_header_end:

.section .bss
.align 16
stack_bottom:
    .skip 32768
stack_top:

/* GRUB's descriptor table may be overwritten, so use our own: null, code, data. */
.section .rodata
.align 8
gdt:
    .quad 0
    .quad 0x00CF9A000000FFFF
    .quad 0x00CF92000000FFFF
gdt_end:
gdt_ptr:
    .short gdt_end - gdt - 1
    .long gdt

.section .text
.global _start
.extern kernel_main
.extern interrupt_dispatch
.code32
_start:
    cli
    cld
    mov $stack_top, %esp
    mov %eax, %esi
    lgdt gdt_ptr
    ljmp $0x08, $1f
1:
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    xor %ebp, %ebp
    sub $8, %esp            /* keep the stack 16-byte aligned at the call */
    push %ebx
    push %esi
    call kernel_main
2:
    cli
    hlt
    jmp 2b

/* One stub per vector, 16 bytes apart. CPU exceptions 8, 10-14, 17, 21, 29 and 30 push an
   error code themselves; the others push a zero so every frame has the same shape. */
.macro STUB num
    .align 16
    .if (\num == 8) || (\num >= 10 && \num <= 14) || (\num == 17) || (\num == 21) || (\num == 29) || (\num == 30)
    .else
    push $0
    .endif
    push $\num
    jmp interrupt_common
.endm

.align 16
.global interrupt_stubs
interrupt_stubs:
.set vec, 0
.rept 48
    STUB vec
    .set vec, vec + 1
.endr

interrupt_common:
    pusha
    cld
    mov %esp, %eax
    mov %esp, %ebx          /* ebx survives the call */
    and $-16, %esp
    sub $12, %esp
    push %eax
    call interrupt_dispatch
    mov %ebx, %esp
    popa
    add $8, %esp
    iret

.section .note.GNU-stack, "", @progbits
