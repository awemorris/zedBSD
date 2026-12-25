/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware's layout: loaded and run at 0x80000000, with its two
 * megabytes reserved from the supervisor.  The device tree goes at
 * 0x80100000, so the image and the stacks must end below it.  The entry is
 * first, so that a flat image can be jumped to at its start.
 */

OUTPUT_ARCH(riscv)
ENTRY(_start)

PHDRS
{
	text PT_LOAD FLAGS(5);
	rodata PT_LOAD FLAGS(4);
	data PT_LOAD FLAGS(6);
}

SECTIONS
{
	. = 0x80000000;

	.text : {
		KEEP(*(.text.start))
		*(.text .text.*)
	} :text

	. = ALIGN(4096);

	.rodata : {
		*(.rodata .rodata.*)
		*(.srodata .srodata.*)
		. = ALIGN(8);
		*(.got .got.plt)
	} :rodata

	. = ALIGN(4096);

	.data : {
		*(.data.start)
		*(.data .data.*)
		*(.sdata .sdata.*)
	} :data

	.bss (NOLOAD) : {
		. = ALIGN(8);
		__bss_start = .;
		*(.sbss .sbss.*)
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(8);
		__bss_end = .;
	} :data

	.stack (NOLOAD) : {
		. = ALIGN(16);
		__stacks_start = .;
		. += 8 * 4096;
	} :data

	ASSERT(. <= 0x80100000, "the firmware reaches into the device tree's place")

	/DISCARD/ : {
		*(.note.*)
		*(.comment)
		*(.eh_frame)
	}
}
