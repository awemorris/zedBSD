/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PC/AT MBR Stage 1: load and validate ZBL2 from the configured disk LBA.
 */

.code16
.section .text
.global _start

#include "bootloader/include/disk-layout.inc"
#include "bootloader/include/stage2-header.inc"

_start:
	.byte 0xea
	.word start
	.word 0x07c0

start:
	cli
	cld
	movw %cs, %ax
	movw %ax, %ds
	xorw %ax, %ax
	movw %ax, %ss
	movw $0x7c00, %sp
	sti
	movb %dl, boot_drive
	movb $0x31, %al	/* '1' */
	calll putc

	/* Require INT 13h extensions. */
	movw $0x55aa, %bx
	movb $0x41, %ah
	movb boot_drive, %dl
	int $0x13
	jc error_edd
	cmpw $0xaa55, %bx
	jne error_edd
	testw $1, %cx
	jz error_edd

	movw $ZBL_STAGE2_SEG, dap_segment
	movl stage1_metadata + 8, %eax
	movl %eax, dap_lba
	calll read_one

	pushw %ds
	movw $ZBL_STAGE2_SEG, %ax
	movw %ax, %ds
	cmpl $ZBL2_MAGIC, 0
	jne error_header_ds
	cmpw $ZBL2_VERSION, 4
	jne error_header_ds
	cmpw $ZBL2_HEADER_SIZE, 6
	jne error_header_ds
	cmpw $ZBL2_MACHINE_PCAT, ZBL2_MACHINE
	jne error_header_ds
	movw ZBL2_SECTOR_COUNT, %cx
	testw %cx, %cx
	jz error_header_ds
	cmpw $ZBL_STAGE2_MAX_SECT, %cx
	ja error_header_ds
	movl ZBL2_IMAGE_SIZE, %eax
	testl %eax, %eax
	jz error_header_ds
	movzwl %cx, %edx
	shll $9, %edx
	cmpl %edx, %eax
	ja error_header_ds
	movw ZBL2_ENTRY_OFFSET, %bx
	cmpl %eax, ZBL2_ENTRY_OFFSET
	jae error_header_ds
	popw %ds

	/* Load sectors 2..count at consecutive 512-byte paragraphs. */
	decw %cx
	jz loaded
	movw $ZBL_STAGE2_SEG + 0x20, %ax
	incl dap_lba

load_loop:
	movw %ax, dap_segment
	calll read_one
	addw $0x20, %ax
	incl dap_lba
	loop load_loop

loaded:
	/* A dword additive checksum over the padded image must be zero. */
	pushw %ds
	movw $ZBL_STAGE2_SEG, %ax
	movw %ax, %ds
	movzwl ZBL2_SECTOR_COUNT, %ecx
	shll $7, %ecx
	xorl %esi, %esi
	xorl %eax, %eax

checksum_loop:
	addl (%esi), %eax
	addl $4, %esi
	loop checksum_loop
	testl %eax, %eax
	jnz error_checksum_ds
	movw ZBL2_ENTRY_OFFSET, %bx
	popw %ds
	movb boot_drive, %dl
	movb $0x32, %al	/* '2' */
	calll putc
	pushw $ZBL_STAGE2_SEG
	pushw %bx
	/* LLVM IAS otherwise selects the ELF32 operand size (66 CB). */
	.byte 0xcb

error_header_ds:
	popw %ds
	movb $0x48, %al	/* 'H' */
	jmp fatal

error_checksum_ds:
	popw %ds
	movb $0x43, %al	/* 'C' */
	jmp fatal

error_edd:
	movb $0x45, %al	/* 'E' */
	jmp fatal

error_disk:
	movb $0x44, %al	/* 'D' */

fatal:
	calll putc
	cli
1:	hlt
	jmp 1b

read_one:
	pushw %ax
	pushw %bx
	pushw %cx
	pushw %dx
	pushw %si
	movb $3, retry
1:	movw $dap, %si
	movb $0x42, %ah
	movb boot_drive, %dl
	int $0x13
	jnc 2f
	xorb %ah, %ah
	int $0x13
	decb retry
	jnz 1b
	popw %si
	popw %dx
	popw %cx
	popw %bx
	popw %ax
	jmp error_disk
2:	popw %si
	popw %dx
	popw %cx
	popw %bx
	popw %ax
	retl

putc:
	retl

.balign 4
dap:
	.byte 0x10, 0
	.word 1
	.word 0
dap_segment:
	.word 0
dap_lba:
	.quad 0
boot_drive:
	.byte 0
retry:
	.byte 0

.org ZBL1_METADATA_OFFSET
stage1_metadata:
	.long ZBL1_MAGIC
	.word ZBL1_VERSION
	.word ZBL1_HEADER_SIZE
	.long ZBL_STAGE2_LBA
	.word ZBL2_MACHINE_PCAT
	.word 0

.org 0x01be
	.space 64
.org 0x01fe
	.word 0xaa55
