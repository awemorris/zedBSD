/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stage 1.  The ROM loads 32 blocks of the card, from block 64 on, at
 * 0xBF000000 and jumps to 0xBF000200; the first of them is a copy of the ROM's
 * header and holds no code, so the image starts 512 bytes in.  The image may
 * fill up to 16 KiB from 0xBF000000.  bss and the stack are above it and below
 * the record at 0xBF010000.
 */

OUTPUT_ARCH(riscv)
ENTRY(_start)

SECTIONS
{
	. = 0xBF000200;

	.text : {
		*(.text.start)
		*(.text .text.*)
	}

	.rodata : {
		*(.rodata .rodata.* .srodata .srodata.*)
	}

	.data : {
		*(.data .data.* .sdata .sdata.*)
	}

	__image_end = .;
	ASSERT(__image_end <= 0xBF004000, "stage 1 does not fit in 16 KiB")

	. = 0xBF004000;

	.bss (NOLOAD) : {
		. = ALIGN(8);
		__bss_start = .;
		*(.sbss .sbss.* .bss .bss.* COMMON)
		. = ALIGN(8);
		__bss_end = .;
	}

	ASSERT(__bss_end <= 0xBF00F000, "stage 1 bss leaves no room for the stack")
	__stack_top = 0xBF010000;

	/DISCARD/ : {
		*(.eh_frame .note .note.* .comment)
	}
}
