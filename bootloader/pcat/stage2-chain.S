/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PC/AT ZBL2 Stage 2: select the active partition and chain its PBR.
 */

.code16
.section .text
.global stage2_entry

#include "bootloader/include/stage2-header.inc"

stage2_header:
	.long ZBL2_MAGIC
	.word ZBL2_VERSION
	.word ZBL2_HEADER_SIZE
	.long stage2_end
	.word 0
	.word ZBL2_MACHINE_PCAT
	.long stage2_entry
	.long 0
	.long 0
	.long 0

stage2_entry:
	cli
	cld
	movw %cs, %ax
	movw %ax, %ds
	xorw %ax, %ax
	movw %ax, %ss
	movw $0x7c00, %sp
	sti
	movb %dl, boot_drive

	/* Reload the MBR into a scratch buffer and select its active entry. */
	movw $0, dap_offset
	movw $0x0800, dap_segment
	movl $0, dap_lba
	calll read_one
	movw $0x0800, %ax
	movw %ax, %es
	cmpw $0xaa55, %es:0x1fe
	jne fatal
	movw $0x01be, %si
	movw $4, %cx

find_active:
	cmpb $0x80, %es:(%si)
	je active_found
	addw $16, %si
	loop find_active
	jmp fatal

active_found:
	movl %es:8(%si), %eax
	testl %eax, %eax
	jz fatal
	movl %eax, dap_lba
	movw $0x7c00, dap_offset
	movw $0, dap_segment
	calll read_one
	movb $0x33, %al	/* '3' */
	calll putc
	movb boot_drive, %dl
	/* 16:16 immediate far jump (EA offset16 segment16). */
	.byte 0xea
	.word 0x7c00
	.word 0x0000

read_one:
	movw $dap, %si
	movb $0x42, %ah
	movb boot_drive, %dl
	int $0x13
	jc fatal
	retl

fatal:
	movb $0x42, %al	/* 'B' */
	calll putc
	cli
1:	hlt
	jmp 1b

putc:
	retl

.balign 4
dap:
	.byte 0x10, 0
	.word 1
dap_offset:
	.word 0
dap_segment:
	.word 0
dap_lba:
	.quad 0
boot_drive:
	.byte 0
stage2_end:
