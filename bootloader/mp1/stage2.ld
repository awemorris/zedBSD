/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stage 2 is loaded at 0xBF020000 and starts with its 64-byte header.  The
 * image and bss end by 0xBF100000; the stack grows down from 0xBF110000.
 */

OUTPUT_ARCH(riscv)
ENTRY(_start)

SECTIONS
{
	. = 0xBF020000;

	.header : {
		KEEP(*(.header))
	}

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

	.bss (NOLOAD) : {
		. = ALIGN(8);
		__bss_start = .;
		*(.sbss .sbss.* .bss .bss.* COMMON)
		. = ALIGN(8);
		__bss_end = .;
	}

	ASSERT(__bss_end <= 0xBF100000, "stage 2 does not fit below its stack")
	ASSERT(_start == 0xBF020040, "stage 2 must enter right after its header")
	__stack_top = 0xBF110000;

	/DISCARD/ : {
		*(.eh_frame .note .note.* .comment)
	}
}
