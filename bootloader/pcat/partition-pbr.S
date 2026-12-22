/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PC/AT FAT16 stage 3: load BOOTZBSD.EXE and enter its MZ entry point.
 */

.code16
.section .text
.global _start

#include "bootloader/include/stage2-header.inc"

.set LOAD_SEG,  0x0ffc             /* MZ header ends at physical 0x10000. */
.set TABLE_SEG, 0x0a00

_start:
	jmp pbr_start
	nop
	.ascii "ZEDBSD  "
	/* FAT16 ends its extended BPB at 0x3e; FAT32 extends it to 0x5a. */
	.fill 0x005a - (. - _start), 1, 0

pbr_start:
	/* 16:16 immediate far jump (EA offset16 segment16). */
	.byte 0xea
	.word pbr_rebased
	.word 0x07c0

pbr_rebased:
	cli
	cld
	movw %cs, %ax
	movw %ax, %ds
	xorw %ax, %ax
	movw %ax, %ss
	movw $0x7c00, %sp
	sti
	movb %dl, boot_drive

	/* Fetch the remaining three reserved sectors containing Stage 3. */
	cmpw $512, 0x000b
	jne fatal
	movzwl 0x0013, %edx
	testl %edx, %edx
	jnz 1f
	movl 0x0020, %edx
1:	testl %edx, %edx
	jz fatal
	movl 0x001c, %eax
	addl %eax, %edx
	jc fatal
	movl %edx, %ebx
	cmpw $0, 0x0016
	jne 2f
	cmpw $5, 0x000e
	jb fatal
	addl $2, %eax                    /* Keep FAT32 FSInfo in reserved sector 1. */
	jmp 3f
2:	cmpw $4, 0x000e
	jb fatal
	incl %eax
3:	movl %eax, %edx
	addl $3, %edx
	jc fatal
	cmpl %ebx, %edx
	ja fatal
	movw $0x0200, dap_offset
	movw $0x07c0, dap_segment
	movw $3, %cx
4:
	calll read_one
	incl %eax
	addw $512, dap_offset
	loop 4b
	pushw %cs
	pushw $pbr_continue
	/* LLVM IAS otherwise selects the ELF32 operand size (66 CB). */
	.byte 0xcb

fatal:
	cli
1:	hlt
	jmp 1b

read_one:
	movl %eax, dap_lba
	pushl %eax
	pushl %ecx
	pushl %edx
	pushw %si
	movw $dap, %si
	movb $0x42, %ah
	movb boot_drive, %dl
	int $0x13
	jc fatal
	popw %si
	popl %edx
	popl %ecx
	popl %eax
	retl

read_volume_one:
	cmpl 0x001c, %eax
	jb fatal
	cmpl volume_end_lba, %eax
	jae fatal
	jmp read_one

.balign 4
dap:		.byte 0x10, 0
		.word 1
dap_offset:	.word 0
dap_segment:	.word 0
dap_lba:	.quad 0
boot_drive:	.byte 0

.org 0x01fe
	.word 0xaa55

.org 0x0200
pbr_continue:
	/* Stage 4 also uses this marker to distinguish PBR and DOS entry. */
	pushw %es
	xorw %ax, %ax
	movw %ax, %es
	movl $0x3142545a, %es:0x0700
	movb boot_drive, %al
	movb %al, %es:0x0704
	popw %es
	cmpw $512, 0x000b
	jne fatal
	cmpw $2, 0x000e
	jb fatal
	movzwl 0x0013, %edx
	testl %edx, %edx
	jnz 1f
	movl 0x0020, %edx
1:	testl %edx, %edx
	jz fatal
	addl 0x001c, %edx
	jc fatal
	movl %edx, volume_end_lba

	movl 0x001c, %eax
	movzwl 0x000e, %ecx
	addl %ecx, %eax
	jc fatal
	movl %eax, fat_lba
	movzbl 0x0010, %ecx
	testl %ecx, %ecx
	jz fatal
	movzwl 0x0016, %edx
	testl %edx, %edx
	jz fat32_layout
	imull %edx, %ecx
	jo fatal
	addl %ecx, %eax
	jc fatal
	movl %eax, root_lba
	movzwl 0x0011, %ecx
	shll $5, %ecx
	addl $511, %ecx
	shrl $9, %ecx
	movw %cx, root_sectors
	addl %ecx, %eax
	jc fatal
	movl %eax, data_lba
	cmpl volume_end_lba, %eax
	jae fatal
	jmp root_layout_ready

fat32_layout:
	movl 0x0024, %edx
	testl %edx, %edx
	jz fatal
	movl %edx, fat_sectors
	imull %edx, %ecx
	jo fatal
	addl %ecx, %eax
	jc fatal
	movl %eax, data_lba
	cmpl volume_end_lba, %eax
	jae fatal
	movl volume_end_lba, %edx
	subl %eax, %edx
	movzbl 0x000d, %ecx
	testl %ecx, %ecx
	jz fatal
	movl %edx, %eax
	xorl %edx, %edx
	divl %ecx
	testl %eax, %eax
	jz fatal
	movl %eax, cluster_count
	addl $2, %eax
	jc fatal
	movl %eax, cluster_limit
	movl fat_sectors, %eax
	cmpl $0x01ffffff, %eax
	ja fatal
	shll $7, %eax
	cmpl cluster_limit, %eax
	jb fatal
	movl 0x002c, %edx
	andl $0x0fffffff, %edx
	cmpl $2, %edx
	jb fatal
	cmpl cluster_limit, %edx
	jae fatal
	movl %edx, root_cluster
	movl cluster_count, %eax
	movl %eax, root_cluster_budget
	subl $2, %edx
	movzbl 0x000d, %ecx
	imull %ecx, %edx
	jo fatal
	movl data_lba, %eax
	addl %edx, %eax
	jc fatal
	movl %eax, root_lba
	movzbl 0x000d, %ecx
	movw %cx, root_sectors
	movb $1, fat32_volume

root_layout_ready:
	movl root_lba, %eax
	movl %eax, root_scan_lba
	movw root_sectors, %dx

root_sector:
	testw %dx, %dx
	jz root_cluster_next
	movl root_scan_lba, %eax
	movw $0, dap_offset
	movw $TABLE_SEG, dap_segment
	calll read_volume_one
	movw $TABLE_SEG, %ax
	movw %ax, %es
	xorw %di, %di
	movw $16, %cx

root_entry:
	cmpb $0, %es:(%di)
	je fatal
	cmpb $0xe5, %es:(%di)
	je next_entry
	cmpb $0x0f, %es:11(%di)
	je next_entry
	pushw %cx
	pushw %di
	movw $loader_name, %si
	movw $11, %cx
	repe cmpsb
	popw %di
	popw %cx
	je loader_found

next_entry:
	addw $32, %di
	loop root_entry
	incl root_scan_lba
	decw %dx
	jmp root_sector

root_cluster_next:
	cmpb $0, fat32_volume
	je fatal
	cmpl $0, root_cluster_budget
	je fatal
	decl root_cluster_budget
	movl root_cluster, %eax
	calll pbr_fat32_next
	cmpl $0x0ffffff8, %eax
	jae fatal
	cmpl $2, %eax
	jb fatal
	cmpl cluster_limit, %eax
	jae fatal
	movl %eax, root_cluster
	subl $2, %eax
	movzbl 0x000d, %ecx
	mull %ecx
	testl %edx, %edx
	jnz fatal
	addl data_lba, %eax
	jc fatal
	movl %eax, root_scan_lba
	movzbl 0x000d, %edx
	addl %eax, %edx
	jc fatal
	cmpl volume_end_lba, %edx
	ja fatal
	movzbl 0x000d, %edx
	jmp root_sector

pbr_fat32_next:
	pushl %ebx
	pushl %ecx
	pushl %edx
	shll $2, %eax
	movl %eax, %ebx
	andl $511, %ebx
	movw %bx, fat_entry_offset
	shrl $9, %eax
	addl fat_lba, %eax
	jc fatal
	movl fat_lba, %edx
	addl fat_sectors, %edx
	jc fatal
	cmpl %edx, %eax
	jae fatal
	movw $0, dap_offset
	movw $TABLE_SEG, dap_segment
	calll read_volume_one
	movw $TABLE_SEG, %ax
	movw %ax, %es
	movzwl fat_entry_offset, %ebx
	movl %es:(%bx), %eax
	andl $0x0fffffff, %eax
	popl %edx
	popl %ecx
	popl %ebx
	retl

loader_found:
	movzwl %es:26(%di), %eax
	cmpb $0, fat32_volume
	je 1f
	movzwl %es:20(%di), %edx
	shll $16, %edx
	orl %edx, %eax
	andl $0x0fffffff, %eax
1:
	cmpl $2, %eax
	jb fatal
	cmpb $0, fat32_volume
	je 2f
	cmpl cluster_limit, %eax
	jae fatal
2:
	subl $2, %eax
	movzbl 0x000d, %ecx
	mull %ecx
	testl %edx, %edx
	jnz fatal
	addl data_lba, %eax
	jc fatal
	movl %es:28(%di), %ecx
	movl %ecx, loader_size
	addl $511, %ecx
	jc fatal
	shrl $9, %ecx
	jz fatal
	cmpl $127, %ecx
	ja fatal
	movl %eax, %edx
	addl %ecx, %edx
	jc fatal
	cmpl volume_end_lba, %edx
	ja fatal
	movw $0, dap_offset
	movw $LOAD_SEG, dap_segment

load_file:
	calll read_volume_one
	incl %eax
	addw $0x20, dap_segment
	loop load_file

	movw $LOAD_SEG, %ax
	movw %ax, %es
	cmpw $0x5a4d, %es:0
	jne fatal
	cmpw $0, %es:6
	jne fatal
	cmpw $4, %es:8
	jne fatal
	cmpw $ZBL2_HEADER_SIZE, %es:0x14
	jne fatal
	cmpw $0, %es:0x16
	jne fatal
	cmpl $ZBL2_MAGIC, %es:0x40
	jne fatal
	cmpw $ZBL2_VERSION, %es:0x44
	jne fatal
	cmpw $ZBL2_HEADER_SIZE, %es:0x46
	jne fatal
	cmpw $ZBL2_MACHINE_PCAT, %es:0x4e
	jne fatal
	movzwl %es:0x4c, %eax
	testl %eax, %eax
	jz fatal
	cmpl $127, %eax
	ja fatal
	shll $9, %eax
	addl $64, %eax
	jc fatal
	cmpl loader_size, %eax
	jne fatal
	movl %es:0x48, %edx
	cmpl $ZBL2_HEADER_SIZE, %edx
	jb fatal
	movzwl %es:0x4c, %eax
	shll $9, %eax
	cmpl %eax, %edx
	ja fatal
	movl %edx, %eax
	addl $511, %eax
	jc fatal
	shrl $9, %eax
	movzwl %es:0x4c, %ecx
	cmpl %ecx, %eax
	jne fatal
	movl %es:0x50, %eax
	cmpl $ZBL2_HEADER_SIZE, %eax
	jb fatal
	cmpl %edx, %eax
	jae fatal
	movw %es:0x4c, %cx
	shlw $7, %cx
	movw $0x40, %bx
	xorl %eax, %eax
1:	addl %es:(%bx), %eax
	addw $4, %bx
	loop 1b
	testl %eax, %eax
	jnz fatal
	movw %es:8, %ax
	addw %es:0x16, %ax
	addw $LOAD_SEG, %ax
	movw %ax, entry_seg
	movw %es:0x14, %ax
	movw %ax, entry_off
	movb boot_drive, %dl
	pushw entry_seg
	pushw entry_off
	/* LLVM IAS otherwise selects the ELF32 operand size (66 CB). */
	.byte 0xcb

loader_name:		.ascii "BOOTZBSDEXE"
root_lba:		.long 0
root_scan_lba:		.long 0
data_lba:		.long 0
fat_lba:		.long 0
fat_sectors:		.long 0
root_cluster:		.long 0
root_cluster_budget:	.long 0
cluster_count:		.long 0
cluster_limit:		.long 0
volume_end_lba:		.long 0
fat_entry_offset:	.word 0
root_sectors:		.word 0
entry_off:		.word 0
entry_seg:		.word 0
loader_size:		.long 0
fat32_volume:		.byte 0

.org 0x07fe
	.word 0xaa55
