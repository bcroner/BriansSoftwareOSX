/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (C) 2026 Brian Croner - BriansSoftwareOSX */

ENTRY(_start)

PHDRS {
    text   PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data   PT_LOAD FLAGS(6);
}

SECTIONS {
    . = 1M;
    kernel_start = .;

    .text ALIGN(4K) : {
        KEEP(*(.multiboot2))
        *(.text .text.*)
    } :text

    .rodata ALIGN(4K) : { *(.rodata .rodata.*) } :rodata

    .data ALIGN(4K) : { *(.data .data.*) } :data

    .bss ALIGN(4K) : {
        *(COMMON)
        *(.bss .bss.*)
    } :data

    kernel_end = .;

    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
