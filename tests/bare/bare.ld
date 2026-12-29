/* SPDX-License-Identifier: GPL-3.0-or-later */

/* A program one page after its header, its data in pages of its own. */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS {
  . = BASE + 0x4000;
  .text : { *(.text.start) *(.text .text.*) *(.rodata .rodata.*) } :text
  . = ALIGN(0x4000);
  .data : { *(.data .data.*) QUAD(0) } :data
  .bss : { *(.bss .bss.*) } :data
  /DISCARD/ : { *(.eh_frame .comment .note.*) }
}
