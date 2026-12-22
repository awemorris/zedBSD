/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PC-98 ZBL2 Stage 2: PC/AT MBR/FAT16 and ELF32 loader.
 */

.code16
.section .text
.global stage2_entry

#include "bootloader/include/disk-layout.inc"
#include "bootloader/include/stage2-header.inc"
#include "bootloader/include/mbr.inc"
#include "bootloader/include/fat16.inc"
#include "bootloader/include/elf.inc"
#include "include/kern/boot.h"
#include "src/hal/i386/bsp-pc98/handoff.h"
#include "bootloader/bios/fat-directory.h"
#include "bootloader/uefi/zedbsd-config.h"

.set PH_RECORD_SIZE, 28

stage2_header:
	.long ZBL2_MAGIC
	.word ZBL2_VERSION
	.word ZBL2_HEADER_SIZE
	.long stage2_end
	.word 0                         /* finalized sector count */
	.word ZBL2_MACHINE_PC98
	.long stage2_entry
	.long 0                         /* finalized dword checksum */
	.long 0
	.long 0

stage2_entry:
	cli
	cld
	movw %cs, %ax
	cmpw $0x1000, %ax
	je stage2_resident

	/*
	 * DOS MZ entry: preserve the current drive and relocate the loader to
	 * the physical address used by its protected-mode handoff tables.
	 */
	movw %ax, %ds
	sti
	movb $0x19, %ah
	int $0x21
	addb $0x80, %al /* NEC DOS fixed disk A:=00 -> BIOS 80h. */
	cli
	movw %cs, %dx
	movw %dx, %ds
	pushw %ds
	xorw %dx, %dx
	movw %dx, %ds
	movl $0x3150395a, 0x0700
	movb %al, 0x0704
	movb $8, 0x0705
	movb $17, 0x0706
	movl $0x31534f44, 0x0714 /* DOS1: discover native table. */
	popw %ds
	movw $0x1000, %ax
	movw %ax, %es
	xorw %si, %si
	xorw %di, %di
	movw ZBL2_SECTOR_COUNT, %cx
	shlw $8, %cx
	rep movsw

	/* 16:16 immediate far jump (EA offset16 segment16). */
	.byte 0xea
	.word stage2_entry
	.word 0x1000

stage2_resident:
	movw %ax, %ds
	movzwl ZBL2_SECTOR_COUNT, %ecx
	shll $7, %ecx
	xorl %esi, %esi
	xorl %eax, %eax

stage2_checksum_loop:
	addl (%si), %eax
	addw $4, %si
	loop stage2_checksum_loop
	testl %eax, %eax
	jnz fatal_stage2_checksum
	movw %ds, %ax
	movw %ax, %ss
	movl $0x9000, %esp
	sti

	/*
	 * The first message comes after the checksum: putc advances
	 * text_cursor, which lies inside the image the checksum covers.
	 */
	movw $msg_init, %si
	calll puts

	pushw %ds
	xorw %ax, %ax
	movw %ax, %ds
	cmpl $0x3150395a, 0x0700
	jne fatal_bootinfo_ds
	movb 0x0704, %al
	movb 0x0705, %ah
	movb 0x0706, %dl
	movw 0x0708, %cx
	movw 0x070a, %si
	movw 0x070c, %di
	popw %ds
	movb %al, boot_drive
	movb %ah, boot_heads
	movb %dl, boot_sectors
	movw %cx, boot_cylinders
	movw %si, bios_si
	movw %di, bios_di
	pushw %ds
	xorw %ax, %ax
	movw %ax, %ds
	cmpl $0x31545250, 0x0714
	je 3f
	cmpl $0x31534f44, 0x0714
	jne 1f
	popw %ds
	movb $1, dos_boot
	jmp 2f
3:
	movl 0x0710, %eax
	popw %ds
	movl %eax, partition_lba
	movl $0xffffffff, partition_blocks
	movb $1, partition_index
	movb $1, pbr_boot
	jmp 2f
1:	popw %ds
2:
	movw $msg_start, %si
	calll puts

	cmpb $0, pbr_boot
	jne partition_ready
	cmpb $0, dos_boot
	jne native_partition

	xorl %eax, %eax
	calll disk_read_one
	cmpw $0xaa55, %es:MBR_SIGNATURE
	jne fatal_mbr
	movw $msg_mbr, %si
	calll puts

	/* Validate statuses, then select the first active primary entry. */
	movw $MBR_TABLE_OFFSET, %si
	xorw %bx, %bx
	movw $4, %cx

mbr_loop:
	movb %es:(%si), %al
	cmpb $0, %al
	je mbr_status_ok
	cmpb $MBR_ACTIVE, %al
	jne fatal_mbr
	testw %bx, %bx
	jnz mbr_status_ok
	movb $1, %bl
	movb %es:4(%si), %al
	cmpb $MBR_TYPE_FAT16_16M, %al
	je mbr_type_ok
	cmpb $MBR_TYPE_FAT16, %al
	je mbr_type_ok
	cmpb $MBR_TYPE_FAT16_LBA, %al
	jne fatal_partition

mbr_type_ok:
	movl %es:8(%si), %eax
	testl %eax, %eax
	jz fatal_partition
	movl %eax, partition_lba
	movl %es:12(%si), %edx
	testl %edx, %edx
	jz fatal_partition
	movl %edx, partition_blocks
	addl %edx, %eax
	jc fatal_partition
	movw $5, %ax
	subw %cx, %ax
	movb %al, partition_index

mbr_status_ok:
	addw $MBR_ENTRY_SIZE, %si
	loop mbr_loop
	testw %bx, %bx
	jz fatal_partition
	jmp partition_ready

native_partition:
	/*
	 * NEC HDD table is always the physical sector at LBA 1.  DOS drive C:
	 * denotes its first allocated partition, which is the first live entry.
	 */
	movl $1, %eax
	calll disk_read_one
	xorw %si, %si
	movw $16, %cx

native_loop:
	cmpb $0, %es:(%si)
	jne native_found
	addw $32, %si
	loop native_loop
	jmp fatal_partition

native_found:
	movzwl %es:10(%si), %eax /* data-start cylinder */
	movzbl %es:9(%si), %edx /* head */
	imull $8, %eax
	addl %edx, %eax
	imull $17, %eax
	movzbl %es:8(%si), %edx /* sector */
	addl %edx, %eax
	movl %eax, partition_lba
	movl $0xffffffff, partition_blocks
	movb $1, partition_index

partition_ready:
	movw $msg_partition, %si
	calll puts

	calll fat16_mount
	movw $config_name, lookup_name
	calll fat16_find_root_file
	jc fatal_config_missing
	movw $msg_config_found, %si
	calll puts
	calll load_config_file
	movw $msg_config_read, %si
	calll puts
	calll parse_bootzbsd_config
	movw $msg_config_parsed, %si
	calll puts
	movw $parsed_configuration, %si
	calll fat16_find_path
	jc fatal_kernel_missing
	movw $msg_vmunix, %si
	calll puts

	cmpl $52, file_size
	jb fatal_elf
	xorl %eax, %eax
	calll fat16_read_file_sector
	cmpl $0x464c457f, %es:0
	jne fatal_elf
	movb %es:EI_CLASS, %al
	cmpb $ELFCLASS32, %al
	je parse_elf32
	cmpb $ELFCLASS64, %al
	je fatal_elf64
	jmp fatal_elf

/* ------------------------------------------------------------------ */

/* ELF32/i386. */
parse_elf32:
	cmpw $EM_386, %es:18
	jne fatal_elf
	cmpw $52, %es:40
	jne fatal_elf
	cmpw $32, %es:42
	jne fatal_elf
	movzwl %es:44, %ecx
	testl %ecx, %ecx
	jz fatal_elf
	cmpl $8, %ecx
	ja fatal_elf
	cmpw $0, %es:30
	jne fatal_elf
	movzwl %es:28, %esi
	movl %ecx, %eax
	shll $5, %eax
	addl %esi, %eax
	cmpl $512, %eax
	ja fatal_elf
	cmpl file_size, %eax
	ja fatal_elf
	movl %es:24, %eax
	andl $0x7fffffff, %eax
	cmpl $0x00100000, %eax
	jb fatal_elf
	cmpl $0x00f00000, %eax
	jae fatal_elf
	movl %eax, elf_entry_low
	movl $0, elf_entry_high
	movb $ELFCLASS32, elf_class
	movb $0, elf_entry_executable
	movw $0, ph_load_count
	movw $ph_table, %di

elf32_ph_loop:
	cmpl $PT_LOAD, %es:(%si)
	jne elf32_ph_next
	cmpw $8, ph_load_count
	jae fatal_elf
	movl %es:4(%si), %eax
	testl $511, %eax
	jnz fatal_elf
	movl %eax, 0(%di)
	movl %es:12(%si), %eax
	andl $0x7fffffff, %eax
	cmpl $0x00100000, %eax
	jb fatal_elf
	movl %eax, 4(%di)
	movl %es:16(%si), %eax
	movl %eax, 8(%di)
	movl 0(%di), %edx
	addl %eax, %edx
	jc fatal_elf
	cmpl file_size, %edx
	ja fatal_elf
	movl %es:20(%si), %edx
	cmpl %edx, %eax
	ja fatal_elf
	movl %edx, 12(%di)
	addl 4(%di), %edx
	jc fatal_elf
	cmpl $0x00f00000, %edx
	jae fatal_elf
	movl %es:8(%si), %eax
	movl %eax, 16(%di)
	movl $0, 20(%di)
	movl %es:24(%si), %eax
	movl %eax, 24(%di)
	testl $PF_X, %eax
	jz 1f
	movl elf_entry_low, %eax
	cmpl 4(%di), %eax
	jb 1f
	movl 4(%di), %edx
	addl 12(%di), %edx
	cmpl %edx, %eax
	jae 1f
	movb $1, elf_entry_executable
1:
	addw $PH_RECORD_SIZE, %di
	incw ph_load_count

elf32_ph_next:
	addw $32, %si
	decw %cx
	jz elf32_ph_done
	jmp elf32_ph_loop

elf32_ph_done:
	cmpw $0, ph_load_count
	je fatal_elf
	cmpb $1, elf_entry_executable
	jne fatal_elf
	movw $msg_elf32, %si
	calll puts
	jmp load_all_segments

/* ------------------------------------------------------------------ */

/* ELF64/x86-64, deliberately restricted to a small bootstrap subset. */
parse_elf64:
	cmpw $EM_X86_64, %es:18
	jne fatal_elf
	cmpw $64, %es:52
	jne fatal_elf
	cmpw $56, %es:54
	jne fatal_elf
	movzwl %es:56, %ecx
	testl %ecx, %ecx
	jz fatal_elf
	cmpl $8, %ecx
	ja fatal_elf
	cmpl $0, %es:36
	jne fatal_elf
	movl %es:32, %esi
	movl %ecx, %eax
	imull $56, %eax
	addl %esi, %eax
	cmpl $512, %eax
	ja fatal_elf
	movl %es:24, %eax
	movl %es:28, %edx
	cmpl $0xffffffff, %edx
	jne fatal_elf64
	cmpl $0x80000000, %eax
	jb fatal_elf64
	movl %eax, elf_entry_low
	movl %edx, elf_entry_high
	movb $ELFCLASS64, elf_class
	movw $0, ph_load_count
	movw $ph_table, %di

elf64_ph_loop:
	cmpl $PT_LOAD, %es:(%si)
	jne elf64_ph_next
	cmpw $8, ph_load_count
	jae fatal_elf
	cmpl $0, %es:12(%si)
	jne fatal_elf64
	movl %es:8(%si), %eax
	testl $511, %eax
	jnz fatal_elf64
	movl %eax, 0(%di)
	cmpl $0, %es:28(%si)
	jne fatal_elf64
	movl %es:24(%si), %eax
	movl %eax, 4(%di)
	cmpl $0, %es:36(%si)
	jne fatal_elf64
	movl %es:32(%si), %eax
	movl %eax, 8(%di)
	cmpl $0, %es:44(%si)
	jne fatal_elf64
	movl %es:40(%si), %edx
	cmpl %edx, %eax
	ja fatal_elf64
	movl %edx, 12(%di)
	movl %es:16(%si), %eax
	movl %es:20(%si), %edx
	cmpl $0xffffffff, %edx
	jne fatal_elf64
	cmpl $0x80000000, %eax
	jb fatal_elf64
	movl %eax, 16(%di)
	movl %edx, 20(%di)
	movl %es:4(%si), %eax
	movl %eax, 24(%di)
	addw $PH_RECORD_SIZE, %di
	incw ph_load_count

elf64_ph_next:
	addw $56, %si
	decl %ecx
	jnz elf64_ph_loop
	cmpw $0, ph_load_count
	je fatal_elf
	movw $msg_elf64, %si
	calll puts

/* ------------------------------------------------------------------ */

load_all_segments:
	/*
	 * Each step between the ELF check and the final handoff reports its
	 * completion on the text screen, so a stop on real hardware shows the
	 * last step that finished and, during the copy, the last 256 KiB block.
	 */
	calll enable_a20_pc98
	movw $msg_a20, %si
	calll puts
	calll enable_dma_high_pc98
	movw $msg_dma_high, %si
	calll puts
	calll unreal_fs
	movw $msg_unreal, %si
	calll puts
	calll check_a20
	movw $msg_a20_checked, %si
	calll puts
	calll check_load_memory
	movw $ph_table, ph_cursor
	movw ph_load_count, %ax
	movw %ax, ph_remaining

load_ph_loop:
	cmpw $0, ph_remaining
	je load_complete
	movw ph_cursor, %si
	movl 0(%si), %eax
	shrl $9, %eax
	movl %eax, load_file_sector
	movl 4(%si), %eax
	movl %eax, load_destination
	movl 8(%si), %eax
	movl %eax, load_remaining
	movb $0x43, %al /* 'C' */
	movl load_destination, %edi
	calll progress_begin

load_file_loop:
	movl load_remaining, %eax
	testl %eax, %eax
	jz zero_bss
	movl load_file_sector, %eax
	calll fat16_read_file_sector

	/*
	 * A firmware disk call may pass through protected mode and leave FS
	 * with a real-mode limit; restore the flat limit before each copy.
	 */
	calll unreal_fs
	movl $512, %ecx
	cmpl %ecx, load_remaining
	jae 1f
	movl load_remaining, %ecx
1:	movl %ecx, copy_count
	xorw %bx, %bx
	movl load_destination, %edi
	cli
	calll exception_hooks_install

copy_sector_loop:
	movl %ecx, %edx
	shrl $2, %ecx
	jz copy_sector_tail

copy_sector_dword:
	/* Store one dword and read it back, so missing memory stops here. */
	movl %es:(%bx), %eax
	movl %eax, %fs:(%edi)
	cmpl %eax, %fs:(%edi)
	jne fatal_write_verify
	addw $4, %bx
	addl $4, %edi
	decl %ecx
	jnz copy_sector_dword

copy_sector_tail:
	movl %edx, %ecx
	andl $3, %ecx
	jz copy_sector_done

copy_sector_byte:
	movb %es:(%bx), %al
	movb %al, %fs:(%edi)
	cmpb %al, %fs:(%edi)
	jne fatal_write_verify
	incw %bx
	incl %edi
	decl %ecx
	jnz copy_sector_byte

copy_sector_done:
	calll exception_hooks_remove
	sti
	calll progress_update
	movl copy_count, %eax
	addl %eax, load_destination
	subl %eax, load_remaining
	incl load_file_sector
	jmp load_file_loop

zero_bss:
	calll unreal_fs
	movw ph_cursor, %si
	movl 12(%si), %ecx
	subl 8(%si), %ecx
	movl 4(%si), %edi
	addl 8(%si), %edi
	movb $0x5a, %al /* 'Z' */
	calll progress_begin
	cli
	calll exception_hooks_install

	/*
	 * Clear the dword-sized part first.  The zero value is set before the
	 * count is tested so that the test sees the count, not the zeroing.
	 */
	movl %ecx, %edx
	xorl %eax, %eax
	shrl $2, %ecx
	jz zero_bss_tail

zero_bss_dword:
	movl %eax, %fs:(%edi)
	cmpl %eax, %fs:(%edi)
	jne fatal_write_verify
	addl $4, %edi
	testl $0x3ffff, %edi
	jnz 1f
	calll progress_update
1:	decl %ecx
	jnz zero_bss_dword

zero_bss_tail:
	movl %edx, %ecx
	andl $3, %ecx
	jz zero_bss_done

zero_bss_byte:
	movb $0, %fs:(%edi)
	cmpb $0, %fs:(%edi)
	jne fatal_write_verify
	incl %edi
	decl %ecx
	jnz zero_bss_byte

zero_bss_done:
	calll exception_hooks_remove
	sti
	calll progress_update

next_ph:
	addw $PH_RECORD_SIZE, ph_cursor
	decw ph_remaining
	jmp load_ph_loop

load_complete:
	movw $msg_loaded, %si
	calll puts
	cmpb $ELFCLASS64, elf_class
	je enter_long_mode
	jmp enter_protected_mode

/* ------------------------------------------------------------------ */

/* FAT16. */
fat16_mount:
	movl partition_lba, %eax
	calll disk_read_one
	cmpw $512, %es:BPB_BYTES_PER_SECTOR
	je 1f
	cmpw $1024, %es:BPB_BYTES_PER_SECTOR
	jne fatal_fat
	movb $2, fat_sector_scale
	jmp 2f
1:	movb $1, fat_sector_scale
2:
	movb %es:BPB_SECTORS_CLUSTER, %al
	testb %al, %al
	jz fatal_fat
	movb %al, %ah
	decb %ah
	testb %ah, %al
	jnz fatal_fat
	movzbw %al, %ax
	movzbw fat_sector_scale, %cx
	imulw %cx, %ax
	testw %ax, %ax
	jz fatal_fat
	cmpw $0xff, %ax
	ja fatal_fat
	movb %al, fat_spc
	movzwl %es:BPB_RESERVED_SECTORS, %eax
	movzbl fat_sector_scale, %ecx
	mull %ecx
	testl %eax, %eax
	jz fatal_fat
	addl partition_lba, %eax
	jc fatal_fat
	movl %eax, fat_lba
	movzwl %es:BPB_SECTORS_FAT16, %eax
	testl %eax, %eax
	jz fat32_mount
	movzbl fat_sector_scale, %ecx
	mull %ecx
	testl %eax, %eax
	jz fatal_fat
	movl %eax, fat_sectors
	movzbl %es:BPB_FAT_COUNT, %ecx
	testl %ecx, %ecx
	jz fatal_fat
	mull %ecx
	testl %edx, %edx
	jnz fatal_fat
	addl fat_lba, %eax
	jc fatal_fat
	movl %eax, root_lba
	movzwl %es:BPB_ROOT_ENTRIES, %eax
	testl %eax, %eax
	jz fatal_fat
	movl %eax, root_entries
	shll $5, %eax
	addl $511, %eax
	shrl $9, %eax
	movl %eax, root_sectors
	addl root_lba, %eax
	jc fatal_fat
	movl %eax, data_lba
	movzwl %es:BPB_TOTAL16, %eax
	testl %eax, %eax
	jnz 1f
	movl %es:BPB_TOTAL32, %eax
1:	movzbl fat_sector_scale, %ecx
	mull %ecx
	testl %edx, %edx
	jnz fatal_fat
	movl %eax, %edx
	addl partition_lba, %edx
	jc fatal_fat
	movl %edx, fat_volume_end_lba
	movl partition_blocks, %ecx
	cmpl $0xffffffff, %ecx
	je 3f
	addl partition_lba, %ecx
	jc fatal_fat
	cmpl %ecx, %edx
	ja fatal_fat
3:
	movl data_lba, %edx
	subl partition_lba, %edx
	cmpl %edx, %eax
	jbe fatal_fat
	subl %edx, %eax
	movzbl fat_spc, %ecx
	xorl %edx, %edx
	divl %ecx
	testl %eax, %eax
	jz fatal_fat
	movl %eax, fat_cluster_count
	movb $FAT_TYPE_16, fat_type
	cmpl $4085, %eax
	jae 2f
	movb $FAT_TYPE_12, fat_type
2:
	cmpb $0x29, %es:BPB_EXT_SIGNATURE16
	jne fatal_fat
	movl %es:BPB_VOLUME_SERIAL16, %eax
	calll fat_uuid_format
	retl

fat32_mount:
	movl %es:BPB_SECTORS_FAT32, %eax
	movzbl fat_sector_scale, %ecx
	mull %ecx
	testl %edx, %edx
	jnz fatal_fat
	testl %eax, %eax
	jz fatal_fat
	movl %eax, fat_sectors
	movzbl %es:BPB_FAT_COUNT, %ecx
	testl %ecx, %ecx
	jz fatal_fat
	mull %ecx
	testl %edx, %edx
	jnz fatal_fat
	addl fat_lba, %eax
	jc fatal_fat
	movl %eax, data_lba
	movl %es:BPB_ROOT_CLUSTER32, %eax
	andl $0x0fffffff, %eax
	cmpl $2, %eax
	jb fatal_fat
	movl %eax, root_cluster32
	movl $0, root_entries
	movb $FAT_TYPE_32, fat_type
	movl %es:BPB_TOTAL32, %eax
	movzbl fat_sector_scale, %ecx
	mull %ecx
	testl %edx, %edx
	jnz fatal_fat
	movl %eax, %edx
	addl partition_lba, %edx
	jc fatal_fat
	movl %edx, fat_volume_end_lba
	movl partition_blocks, %ecx
	cmpl $0xffffffff, %ecx
	je 1f
	addl partition_lba, %ecx
	jc fatal_fat
	cmpl %ecx, %edx
	ja fatal_fat
1:
	movl data_lba, %edx
	subl partition_lba, %edx
	cmpl %edx, %eax
	jbe fatal_fat
	subl %edx, %eax
	movzbl fat_spc, %ecx
	xorl %edx, %edx
	divl %ecx
	testl %eax, %eax
	jz fatal_fat
	movl %eax, fat_cluster_count
	cmpb $0x29, %es:BPB_EXT_SIGNATURE32
	jne fatal_fat
	movl %es:BPB_VOLUME_SERIAL32, %eax
	calll fat_uuid_format
	retl

fat16_find_root_file:
	movb $0, file_cache_valid
	movb $0, fat_cache_valid
	cmpb $FAT_TYPE_32, fat_type
	je fat32_find_root_file
	movl root_lba, %eax
	movl %eax, scan_lba
	movl root_entries, %eax
	movl %eax, scan_entries

fat_root_sector:
	cmpl $0, scan_entries
	je fat_root_not_found
	movl scan_lba, %eax
	calll disk_read_one
	xorw %bx, %bx
	movw $16, %cx

fat_root_entry:
	cmpl $0, scan_entries
	je fat_root_not_found
	movb %es:(%bx), %al
	testb %al, %al
	jz fat_root_not_found
	cmpb $0xe5, %al
	je fat_root_next
	cmpb $0x0f, %es:11(%bx)
	je fat_root_next
	pushw %bx
	pushw %cx
	movw lookup_name, %si
	movw %bx, %di
	movw $11, %cx

fat_name_loop:
	movb (%si), %al
	cmpb %es:(%di), %al
	jne fat_name_no
	incw %si
	incw %di
	loop fat_name_loop
	popw %cx
	popw %bx
	movb %es:11(%bx), %al
	movb %al, file_attributes
	movzwl %es:26(%bx), %eax
	calll fat_cluster_validate
	jc fatal_fat_chain
	movw %ax, file_first_cluster
	movl %eax, file_first_cluster32
	movl %es:28(%bx), %eax
	movl %eax, file_size
	clc
	retl

fat_name_no:
	popw %cx
	popw %bx

fat_root_next:
	addw $32, %bx
	decl scan_entries
	loop fat_root_entry
	incl scan_lba
	jmp fat_root_sector

fat32_find_root_file:
	movl root_cluster32, %eax
	movl %eax, dir_cluster32
	movl fat_cluster_count, %eax
	movl %eax, scan_clusters

fat32_root_cluster:
	cmpl $0, scan_clusters
	je fat_root_not_found
	decl scan_clusters
	movb $0, dir_sector

fat32_root_sector:
	movl dir_cluster32, %eax
	calll fat_cluster_to_lba
	jc fat_root_not_found
	movl %eax, scan_lba
	movzbl dir_sector, %edx
	addl %edx, %eax
	jc fat_root_not_found
	cmpl fat_volume_end_lba, %eax
	jae fat_root_not_found
	calll disk_read_one
	xorw %bx, %bx
	movw $16, %cx

fat32_root_entry:
	movb %es:(%bx), %al
	testb %al, %al
	jz fat_root_not_found
	cmpb $0xe5, %al
	je fat32_root_next
	cmpb $0x0f, %es:11(%bx)
	je fat32_root_next
	pushw %bx
	pushw %cx
	movw lookup_name, %si
	movw %bx, %di
	movw $11, %cx

fat32_name_loop:
	movb (%si), %al
	cmpb %es:(%di), %al
	jne fat32_name_no
	incw %si
	incw %di
	loop fat32_name_loop
	popw %cx
	popw %bx
	movb %es:11(%bx), %al
	movb %al, file_attributes
	movzwl %es:20(%bx), %eax
	shll $16, %eax
	movw %es:26(%bx), %ax
	andl $0x0fffffff, %eax
	calll fat_cluster_validate
	jc fatal_fat_chain
	movl %eax, file_first_cluster32
	movl %es:28(%bx), %eax
	movl %eax, file_size
	clc
	retl

fat32_name_no:
	popw %cx
	popw %bx

fat32_root_next:
	addw $32, %bx
	loop fat32_root_entry
	incb dir_sector
	movb dir_sector, %al
	cmpb fat_spc, %al
	jb fat32_root_sector
	movl dir_cluster32, %eax
	calll fat32_next_cluster
	cmpl $0x0ffffff8, %eax
	jae fat_root_not_found
	movl %eax, dir_cluster32
	jmp fat32_root_cluster

fat_root_not_found:
	stc
	retl

/*
 * Validate a data-cluster number against both the FAT reserved ranges and
 * the data-cluster count derived from this volume.  EAX is preserved.
 */
fat_cluster_validate:
	cmpl $2, %eax
	jb 4f
	cmpb $FAT_TYPE_32, fat_type
	je 1f
	cmpb $FAT_TYPE_12, fat_type
	je 2f
	cmpl $0x0000fff0, %eax
	jae 4f
	jmp 3f
1:	cmpl $0x0ffffff0, %eax
	jae 4f
	jmp 3f
2:	cmpl $0x00000ff0, %eax
	jae 4f
3:	movl %eax, %edx
	subl $2, %edx
	cmpl fat_cluster_count, %edx
	jae 4f
	clc
	retl
4:	stc
	retl

/*
 * Convert a validated cluster to its first physical 512-byte LBA and prove
 * that the complete cluster remains within this FAT volume.
 */
fat_cluster_to_lba:
	calll fat_cluster_validate
	jc 1f
	subl $2, %eax
	movzbl fat_spc, %ecx
	mull %ecx
	testl %edx, %edx
	jnz 1f
	addl data_lba, %eax
	jc 1f
	cmpl fat_volume_end_lba, %eax
	jae 1f
	movl %eax, %edx
	addl %ecx, %edx
	jc 1f
	cmpl fat_volume_end_lba, %edx
	ja 1f
	clc
	retl
1:	stc
	retl

/*
 * EAX is the FAT volume serial.  Emit the canonical XXXX-XXXX spelling used
 * by every zedbsd.cfg parser.
 */
fat_uuid_format:
	pushal
	movl %eax, %edx
	movw $selected_uuid, %di
	movw $8, %cx
	xorw %bx, %bx

fat_uuid_digit:
	roll $4, %edx
	movb %dl, %al
	andb $0x0f, %al
	cmpb $10, %al
	jb 1f
	addb $0x41 - 10, %al /* 'A' */
	jmp 2f
1:	addb $0x30, %al /* '0' */
2:	movb %al, (%di)
	incw %di
	incw %bx
	cmpw $4, %bx
	jne 3f
	movb $0x2d, (%di) /* '-' */
	incw %di
3:	loop fat_uuid_digit
	movb $0, (%di)
	popal
	retl

/* Read a bounded BOOTZBSD.CFG into loader-owned conventional memory. */
load_config_file:
	testb $0x10, file_attributes
	jnz fatal_config_invalid
	movl file_size, %eax
	cmpl $ZBL_KERN_CONFIG_FILE_MAX, %eax
	ja fatal_config_too_long
	movl %eax, config_size
	movl %eax, config_remaining
	movl $0, config_sector
	movw $config_source, %di

load_config_sector:
	cmpl $0, config_remaining
	je load_config_done
	movl config_sector, %eax
	calll fat16_read_file_sector
	movl config_remaining, %ecx
	cmpl $512, %ecx
	jbe 1f
	movl $512, %ecx
1:	movl %ecx, copy_count
	xorw %bx, %bx

load_config_copy:
	movb %es:(%bx), %al
	movb %al, (%di)
	incw %bx
	incw %di
	decw %cx
	jnz load_config_copy
	movl copy_count, %eax
	subl %eax, config_remaining
	incl config_sector
	jmp load_config_sector

load_config_done:
	retl

/*
 * Split one parser-validated path component without narrowing its character
 * or length contract.  The shared C matcher resolves either its case-folded
 * LFN or its 8.3 alias from the on-disk directory entries.
 */
fat_path_component:
	movw path_cursor, %si
	movw %si, path_component
	xorw %cx, %cx

fat_path_character:
	movb (%si), %al
	testb %al, %al
	jz fat_path_component_done
	cmpb $0x2f, %al /* '/' */
	je fat_path_more
	incw %si
	incw %cx
	cmpw $255, %cx
	ja fat_path_component_fail
	jmp fat_path_character

fat_path_more:
	movb $1, path_has_more
	incw %si
	jmp 1f

fat_path_component_done:
	movb $0, path_has_more
1:	cmpw $0, %cx
	je fat_path_component_fail
	movw %cx, path_component_length
	movw %si, path_cursor
	movw $fat_directory_state, %di
	movw $ZBL_BIOS_FAT_DIRECTORY_STATE_SIZE / 4, %cx
	xorl %eax, %eax
2:	movl %eax, (%di)
	addw $4, %di
	loop 2b
	clc
	retl

fat_path_component_fail:
	stc
	retl

/*
 * Copy the latest physical directory sector into DS and call the shared
 * stateful LFN/8.3 matcher.  Its state persists across sector boundaries.
 */
fat_search_loaded_sector:
	xorw %si, %si
	movw $directory_sector_buffer, %di
	movw $512 / 4, %cx
1:	movl %es:(%si), %eax
	movl %eax, (%di)
	addw $4, %si
	addw $4, %di
	loop 1b
	movzwl %sp, %esp
	.code16gcc
	movzwl path_component_length, %eax
	pushl %eax
	movzwl path_component, %eax
	pushl %eax
	movzwl directory_search_size, %eax
	pushl %eax
	movl $directory_sector_buffer, %eax
	pushl %eax
	movl $fat_directory_state, %eax
	pushl %eax
	calll zbl_bios_fat_directory_search
	addl $20, %esp
	.code16
	retl

/* Capture a matched short entry from directory_sector_buffer+AX. */
fat_capture_entry:
	movw %ax, %di
	movb directory_sector_buffer + 11(%di), %al
	movb %al, file_attributes
	cmpb $FAT_TYPE_32, fat_type
	je fat_capture_entry32
	movzwl directory_sector_buffer + 26(%di), %eax
	movw %ax, file_first_cluster
	movl %eax, file_first_cluster32
	jmp fat_capture_entry_size

fat_capture_entry32:
	movzwl directory_sector_buffer + 20(%di), %eax
	shll $16, %eax
	movw directory_sector_buffer + 26(%di), %ax
	andl $0x0fffffff, %eax
	movl %eax, file_first_cluster32

fat_capture_entry_size:
	movl directory_sector_buffer + 28(%di), %eax
	movl %eax, file_size
	movl file_first_cluster32, %eax
	calll fat_cluster_validate
	jc 1f
	clc
	retl
1:	stc
	retl

/* Search a FAT12/16 fixed root or the FAT32 root cluster. */
fat_find_root_component:
	movb $0, file_cache_valid
	movb $0, fat_cache_valid
	cmpb $FAT_TYPE_32, fat_type
	je fat_find_root_component32
	movl root_lba, %eax
	movl %eax, scan_lba
	movl root_entries, %eax
	movl %eax, scan_entries

fat_component_root_sector:
	cmpl $0, scan_entries
	je fat_component_not_found
	movl scan_entries, %eax
	cmpl $16, %eax
	jbe 1f
	movl $16, %eax
1:	shll $5, %eax
	movw %ax, directory_search_size
	movl scan_lba, %eax
	calll disk_read_one
	calll fat_search_loaded_sector
	testl %eax, %eax
	jns fat_component_found
	cmpl $-2, %eax
	je fat_component_not_found
	cmpl $16, scan_entries
	jbe fat_component_not_found
	addl $1, scan_lba
	subl $16, scan_entries
	jmp fat_component_root_sector

fat_find_root_component32:
	movl root_cluster32, %eax
	movl %eax, directory_cluster
	jmp fat_find_cluster_component

/*
 * Scan a subdirectory cluster chain with matcher state retained across all
 * physical sectors in the chain (PC-98 FAT uses 1024-byte logical sectors).
 */
fat_find_cluster_component:
	movb $0, file_cache_valid
	movb $0, fat_cache_valid
	movw $512, directory_search_size
	movl directory_cluster, %eax
	movl %eax, dir_cluster32
	movl fat_cluster_count, %eax
	movl %eax, scan_clusters

fat_component_dir_cluster:
	cmpl $0, scan_clusters
	je fat_component_not_found
	decl scan_clusters
	/*
	 * Reject free, reserved, end-of-chain, and out-of-volume cluster
	 * numbers before using one as an LBA or FAT-chain cursor.
	 */
	movl dir_cluster32, %eax
	calll fat_cluster_to_lba
	jc fat_component_not_found
	movl %eax, scan_lba
	movb $0, dir_sector

fat_component_dir_sector:
	/* scan_lba is the checked first physical sector of this cluster. */
	movl scan_lba, %eax
	movzbl dir_sector, %edx
	addl %edx, %eax
	jc fat_component_not_found
	cmpl fat_volume_end_lba, %eax
	jae fat_component_not_found
	calll disk_read_one
	calll fat_search_loaded_sector
	testl %eax, %eax
	jns fat_component_found
	cmpl $-2, %eax
	je fat_component_not_found
	incb dir_sector
	movb dir_sector, %al
	cmpb fat_spc, %al
	jb fat_component_dir_sector
	movl dir_cluster32, %eax
	cmpb $FAT_TYPE_32, fat_type
	je fat_component_dir_next32
	cmpl $0xffff, %eax
	ja fat_component_not_found
	calll fat16_next_cluster
	movzwl %ax, %eax
	cmpw $0xfff8, %ax
	jae fat_component_not_found
	jmp fat_component_dir_next_ready

fat_component_dir_next32:
	calll fat32_next_cluster
	cmpl $0x0ffffff8, %eax
	jae fat_component_not_found

fat_component_dir_next_ready:
	movl %eax, dir_cluster32
	jmp fat_component_dir_cluster

fat_component_found:
	calll fat_capture_entry
	retl

fat_component_not_found:
	stc
	retl

/* Resolve the parser-validated configured kernel path. */
fat16_find_path:
	movw %si, path_cursor
	movb $1, path_at_root

fat_path_next:
	calll fat_path_component
	jc fat_path_not_found
	cmpb $0, path_at_root
	je 1f
	calll fat_find_root_component
	jmp 2f
1:	calll fat_find_cluster_component
2:	jc fat_path_not_found
	cmpb $0, path_has_more
	je fat_path_final
	testb $0x10, file_attributes
	jz fat_path_not_found
	movl file_first_cluster32, %eax
	cmpb $FAT_TYPE_32, fat_type
	je 3f
	movzwl file_first_cluster, %eax
3:	movl %eax, directory_cluster
	cmpl $2, %eax
	jb fat_path_not_found
	movb $0, path_at_root
	jmp fat_path_next

fat_path_final:
	testb $0x10, file_attributes
	jnz fat_path_not_found
	cmpl $0, file_size
	je fat_path_not_found
	clc
	retl

fat_path_not_found:
	stc
	retl

/*
 * Invoke the exact configuration parser compiled for the BIOS loader's
 * 16-bit GCC calling convention, then copy its versioned record into the
 * PC-98 handoff.
 * The kernel path is the first member of parsed_configuration.
 */
parse_bootzbsd_config:
	movzwl %sp, %esp
	.code16gcc
	/* The failing-line pointer is NULL: the BIOS loader has no use for the line. */
	xorl %eax, %eax
	pushl %eax
	movl $10, %eax
	pushl %eax
	movl $selected_uuid, %eax
	pushl %eax
	pushl config_size
	movl $config_source, %eax
	pushl %eax
	movl $parsed_configuration, %eax
	pushl %eax
	calll zbl_uefi_kern_config_parse
	addl $24, %esp
	.code16
	testl %eax, %eax
	jnz fatal_config_invalid
	movw $parsed_configuration + ZBL_KERN_CONFIG_PARAMETER_RECORD_OFFSET, %si
	movw $pc98_handoff + PC98_PARAMETER_RECORD_OFFSET, %di
	movw $KERN_BOOT_PARAMETER_RECORD_SIZE / 4, %cx
1:	movl (%si), %eax
	movl %eax, (%di)
	addw $4, %si
	addw $4, %di
	loop 1b
	retl

/* EAX=file-relative sector; returns it in ES:0000. */
fat16_read_file_sector:
	/* No caller may walk beyond the directory-advertised file size. */
	movl %eax, desired_sector
	movl file_size, %edx
	testl %edx, %edx
	jz fatal_fat_chain
	decl %edx
	shrl $9, %edx
	cmpl %edx, %eax
	ja fatal_fat_chain
	/*
	 * A corrupt size field must not make a cyclic or overlong file chain
	 * consume more clusters than the mounted data area can contain.
	 */
	movzbl fat_spc, %ecx
	xorl %edx, %edx
	divl %ecx
	cmpl fat_cluster_count, %eax
	jae fatal_fat_chain
	movl desired_sector, %eax
	cmpb $FAT_TYPE_32, fat_type
	je fat32_read_file_sector

fat_file_next_request:
	cmpb $0, file_cache_valid
	je fat_file_request_selected
	movl cached_file_sector, %edx
	incl %edx
	cmpl %edx, %eax
	je fat_file_request_selected
	jb fat_file_request_selected
	/* Keep BIOS disk access sequential even across gaps between PT_LOADs. */
	movl %edx, %eax

fat_file_request_selected:
	movl %eax, requested_sector
	cmpb $0, file_cache_valid
	je fat_file_walk_from_start
	movl cached_file_sector, %edx
	incl %edx
	cmpl %edx, %eax
	jne fat_file_walk_from_start
	movw cached_cluster, %ax
	movb cached_sector_in_cluster, %dl
	incb %dl
	cmpb fat_spc, %dl
	jb fat_file_cache_ready
	xorb %dl, %dl
	calll fat16_next_cluster
	xorb %dl, %dl

fat_file_cache_ready:
	movw %ax, cached_cluster
	movb %dl, cached_sector_in_cluster
	movl requested_sector, %eax
	movl %eax, cached_file_sector
	jmp fat_cluster_cached

fat_file_walk_from_start:
	movl requested_sector, %eax
	movzbl fat_spc, %ecx
	xorl %edx, %edx
	divl %ecx
	movl %eax, cluster_steps
	cmpl fat_cluster_count, %eax
	jae fatal_fat_chain
	movl %edx, sector_in_cluster
	movw file_first_cluster, %ax

fat_cluster_walk:
	cmpl $0, cluster_steps
	je fat_cluster_found
	calll fat16_next_cluster
	decl cluster_steps
	jmp fat_cluster_walk

fat_cluster_found:
	cmpw $2, %ax
	jb fatal_fat_chain
	cmpw $0xfff8, %ax
	jae fatal_fat_chain
	movw %ax, cached_cluster
	movb sector_in_cluster, %dl
	movb %dl, cached_sector_in_cluster
	movl requested_sector, %eax
	movl %eax, cached_file_sector
	movb $1, file_cache_valid

fat_cluster_cached:
	movw cached_cluster, %ax
	movzwl %ax, %eax
	calll fat_cluster_to_lba
	jc fatal_fat_chain
	movzbl cached_sector_in_cluster, %edx
	addl %edx, %eax
	jc fatal_fat_chain
	cmpl fat_volume_end_lba, %eax
	jae fatal_fat_chain
	calll disk_read_one
	movl requested_sector, %eax
	cmpl desired_sector, %eax
	jae fat_file_read_done
	incl %eax
	jmp fat_file_next_request

fat_file_read_done:
	retl

fat32_read_file_sector:
	movl %eax, desired_sector
	cmpb $0, file_cache_valid
	je fat32_file_from_start
	movl cached_file_sector, %edx
	incl %edx
	cmpl %edx, %eax
	jne fat32_file_from_start
	movl cached_cluster32, %eax
	movb cached_sector_in_cluster, %bl
	incb %bl
	cmpb fat_spc, %bl
	jb fat32_file_cache_ready
	xorb %bl, %bl
	calll fat32_next_cluster
	cmpl $0x0ffffff8, %eax
	jae fatal_fat_chain

fat32_file_cache_ready:
	movl %eax, cached_cluster32
	movb %bl, cached_sector_in_cluster
	movzbl %bl, %edx
	movl %edx, sector_in_cluster
	movl desired_sector, %edx
	movl %edx, cached_file_sector
	jmp fat32_file_cluster_cached

fat32_file_from_start:
	movl desired_sector, %eax
	movzbl fat_spc, %ecx
	xorl %edx, %edx
	divl %ecx
	movl %eax, cluster_steps
	cmpl fat_cluster_count, %eax
	jae fatal_fat_chain
	movl %edx, sector_in_cluster
	movl file_first_cluster32, %eax

fat32_file_walk:
	cmpl $0, cluster_steps
	je fat32_file_cluster_ready
	calll fat32_next_cluster
	cmpl $0x0ffffff8, %eax
	jae fatal_fat_chain
	decl cluster_steps
	jmp fat32_file_walk

fat32_file_cluster_ready:
	cmpl $2, %eax
	jb fatal_fat_chain
	movl %eax, cached_cluster32
	movl sector_in_cluster, %edx
	movb %dl, cached_sector_in_cluster
	movl desired_sector, %edx
	movl %edx, cached_file_sector
	movb $1, file_cache_valid

fat32_file_cluster_cached:
	calll fat_cluster_to_lba
	jc fatal_fat_chain
	addl sector_in_cluster, %eax
	jc fatal_fat_chain
	cmpl fat_volume_end_lba, %eax
	jae fatal_fat_chain
	calll disk_read_one
	movl desired_sector, %eax
	retl

fat32_next_cluster:
	pushl %ebx
	pushl %edx
	calll fat_cluster_validate
	jc fatal_fat_chain
	shll $2, %eax
	movl %eax, %ebx
	andl $511, %ebx
	movw %bx, fat_offset32
	shrl $9, %eax
	cmpl fat_sectors, %eax
	jae fatal_fat_chain
	addl fat_lba, %eax
	jc fatal_fat_chain
	cmpl fat_volume_end_lba, %eax
	jae fatal_fat_chain
	calll disk_read_one
	movzwl fat_offset32, %ebx
	movl %es:(%bx), %eax
	andl $0x0fffffff, %eax
	popl %edx
	popl %ebx
	retl

/* AX=current cluster, AX=next cluster. */
fat16_next_cluster:
	movzwl %ax, %eax
	calll fat_cluster_validate
	jc fatal_fat_chain
	movb %al, fat_cluster_odd
	andb $1, fat_cluster_odd
	cmpb $FAT_TYPE_12, fat_type
	je fat12_next_cluster
	shll $1, %eax
	jmp fat_entry_offset_ready

fat12_next_cluster:
	movl %eax, %edx
	shrl $1, %edx
	addl %edx, %eax

fat_entry_offset_ready:
	movw %ax, %dx
	andw $511, %dx
	movw %dx, fat_offset
	shrl $9, %eax
	cmpl fat_sectors, %eax
	jae fatal_fat_chain
	addl fat_lba, %eax
	jc fatal_fat_chain
	cmpl fat_volume_end_lba, %eax
	jae fatal_fat_chain
	cmpb $0, fat_cache_valid
	je fat_cache_fill
	cmpl fat_cache_lba, %eax
	je fat_cache_ready

fat_cache_fill:
	movl %eax, fat_cache_lba
	calll disk_read_one
	xorw %bx, %bx
	movw $fat_cache, %di
	movl $512 / 4, %ecx

fat_cache_copy:
	movl %es:(%bx), %eax
	movl %eax, (%di)
	addw $4, %bx
	addw $4, %di
	decl %ecx
	jnz fat_cache_copy

	/*
	 * FAT16 entries never straddle a 512-byte physical sector.  A FAT12
	 * entry needs one byte from the following sector only at offset 511;
	 * reject that case if it would cross this FAT copy's own boundary.
	 */
	cmpb $FAT_TYPE_12, fat_type
	jne fat_cache_fill_done
	cmpw $511, fat_offset
	jne fat_cache_fill_done
	movl fat_cache_lba, %eax
	incl %eax
	jc fatal_fat_chain
	movl fat_lba, %edx
	addl fat_sectors, %edx
	jc fatal_fat_chain
	cmpl %edx, %eax
	jae fatal_fat_chain
	cmpl fat_volume_end_lba, %eax
	jae fatal_fat_chain
	calll disk_read_one
	xorw %bx, %bx
	movw $fat_cache + 512, %di
	movl $512 / 4, %ecx

fat_cache_copy_second:
	movl %es:(%bx), %eax
	movl %eax, (%di)
	addw $4, %bx
	addw $4, %di
	decl %ecx
	jnz fat_cache_copy_second

fat_cache_fill_done:
	movb $1, fat_cache_valid

fat_cache_ready:
	movzwl fat_offset, %ebx
	movw fat_cache(%bx), %ax
	cmpb $FAT_TYPE_12, fat_type
	jne fat_next_value_ready
	cmpb $0, fat_cluster_odd
	jz 1f
	shrw $4, %ax
	jmp 2f
1:	andw $0x0fff, %ax
2:	cmpw $0x0ff8, %ax
	jb fat_next_value_ready
	movw $0xfff8, %ax

fat_next_value_ready:
	cmpw $2, %ax
	jb fatal_fat_chain
	retl

/* ------------------------------------------------------------------ */

disk_read_one:
	movl %eax, disk_lba
	pushal
	pushw %ds
	pushw %es
	pushw %bp
	movl %cs:disk_lba, %eax
	xorl %edx, %edx
	movzbl %cs:boot_heads, %edi
	movzbl %cs:boot_sectors, %ecx
	imull %ecx, %edi
	testl %edi, %edi
	jz pc98_disk_fail
	divl %edi
	cmpl $0xffff, %eax
	ja pc98_disk_fail
	movw %ax, %cx
	movl %edx, %eax
	xorl %edx, %edx
	movzbl %cs:boot_sectors, %edi
	divl %edi
	movb %al, %dh
	movw $ZBL_BOUNCE_SEG, %ax
	movw %ax, %es
	xorw %bp, %bp
	xorw %ax, %ax
	movw %ax, %ds
	movb %cs:boot_drive, %al
	movb $0x06, %ah
	movw $512, %bx
	movw %cs:bios_si, %si
	movw %cs:bios_di, %di
	int $0x1b
	jc pc98_disk_fail
	cmpb $0x20, %ah
	jae pc98_disk_fail
	popw %bp
	popw %es
	popw %ds
	popal
	movw $ZBL_BOUNCE_SEG, %ax
	movw %ax, %es
	retl

pc98_disk_fail:
	popw %bp
	popw %es
	popw %ds
	popal
	jmp fatal_disk

/* Open the A20 gate through both PC-98 gate ports. */
enable_a20_pc98:
	xorb %al, %al
	outb %al, $0xf2
	movb $0x02, %al
	outb %al, $0xf6
	retl

/*
 * Allow DMA above 1 MiB on machines with the access-control port, clear a
 * stale coprocessor busy latch, and give the bus a short settle delay.
 */
enable_dma_high_pc98:
	movw $0x0439, %dx
	inb %dx, %al
	andb $0xfb, %al
	outb %al, %dx
	xorb %al, %al
	outb %al, $0xf8
	outb %al, $0x5f
	retl

/*
 * Prove that 1 MiB is not an alias of address 0 with the flat FS segment.
 * The interrupt vector at 0 is restored whatever the result.
 */
check_a20:
	cli
	calll exception_hooks_install
	movl %fs:0, %eax
	pushl %eax
	movw $msg_a20_read_low, %si
	calll puts
	popl %eax
	movl %eax, %edx
	notl %edx
	movl $0x00100000, %ebx
	pushl %eax
	movw $msg_a20_write_high, %si
	calll puts
	popl %eax
	movl %edx, %fs:(%ebx)
	pushl %eax
	movw $msg_a20_written_high, %si
	calll puts
	popl %eax
	movl %fs:0, %ecx
	movl %eax, %fs:0
	calll exception_hooks_remove
	sti
	cmpl %eax, %ecx
	jne fatal_a20
	cmpl %edx, %fs:(%ebx)
	jne fatal_write_verify_ebx
	retl

/*
 * Compare each ELF32 load range with the extended memory the BIOS reports
 * below 16 MiB, and show where that memory ends.
 */
check_load_memory:
	cmpb $ELFCLASS32, elf_class
	jne 3f
	pushw %ds
	xorw %ax, %ax
	movw %ax, %ds
	movzbl 0x0401, %edx
	popw %ds
	shll $17, %edx
	addl $0x00100000, %edx
	movl %edx, extended_memory_end
	/* Show the memory end in 64 KiB units with three digits (100 = 16 MiB). */
	movb $0x4d, %al /* 'M' */
	calll putc
	movl %edx, %eax
	shrl $16, %eax
	movw $3, %cx
	calll put_hex
	movb $0x20, %al /* ' ' */
	calll putc
	movw $ph_table, %si
	movw ph_load_count, %cx

1:	movl 4(%si), %ebx
	addl 12(%si), %ebx
	cmpl extended_memory_end, %ebx
	ja fatal_memory_small
	addw $PH_RECORD_SIZE, %si
	loop 1b
3:	retl

/*
 * AL is the phase letter and EDI the first address of the phase.  Show the
 * letter and that address, and arm the next 256 KiB boundary.
 */
progress_begin:
	calll putc
	movl %edi, %eax
	calll put_progress_address
	movl %edi, %eax
	andl $0xfffc0000, %eax
	addl $0x00040000, %eax
	movl %eax, progress_next
	retl

/*
 * EDI is the first address not yet written and checked.  Show every 256 KiB
 * boundary that the phase has passed.
 */
progress_update:
	pushl %eax

1:	cmpl progress_next, %edi
	jb 2f
	movl progress_next, %eax
	calll put_progress_address
	addl $0x00040000, progress_next
	jmp 1b
2:	popl %eax
	retl

/* Show EAX in 64 KiB units as two hex digits and a space. */
put_progress_address:
	pushl %eax
	pushw %cx
	shrl $16, %eax
	movw $2, %cx
	calll put_hex
	movb $0x20, %al /* ' ' */
	calll putc
	popw %cx
	popl %eax
	retl

/* Show the low CX hex digits of EAX, most significant first. */
put_hex:
	pushal
	movl %eax, %edx
	movw $8, %bx
	subw %cx, %bx
	shlw $2, %bx
	pushw %cx
	movb %bl, %cl
	roll %cl, %edx
	popw %cx

1:	roll $4, %edx
	movb %dl, %al
	andb $0x0f, %al
	cmpb $10, %al
	jb 2f
	addb $0x41 - 10, %al /* 'A' */
	jmp 3f
2:	addb $0x30, %al /* '0' */
3:	calll putc
	loop 1b
	popal
	retl

/*
 * Give FS a flat hidden descriptor while returning to real mode.
 *
 * A 386 decodes the instructions after a write to CR0 before the write
 * takes effect, so a jump follows each write and discards the prefetched
 * ones.  The real-mode interrupt table cannot serve an NMI while PE is set,
 * so NMI is masked through the PC-98 NMI ports (0x50 masks, 0x52 unmasks)
 * for that window.  The first call shows a mark after each step.
 */
unreal_fs:
	pushfw
	cli
	outb %al, $0x50
	lgdt gdt_pointer
	cmpb $0, unreal_marks
	je 1f
	movw $msg_unreal_gdt, %si
	calll puts
1:	movl %cr0, %eax
	orl $1, %eax
	movl %eax, %cr0
	jmp 2f
2:	movw $0x10, %ax
	movw %ax, %fs
	movl %cr0, %eax
	andl $0xfffffffe, %eax
	movl %eax, %cr0
	jmp 3f
3:	cmpb $0, unreal_marks
	je 4f
	movw $msg_unreal_real, %si
	calll puts
4:	outb %al, $0x52
	cmpb $0, unreal_marks
	je 5f
	movw $msg_unreal_nmi, %si
	calll puts
	movb $0, unreal_marks
5:	popfw
	retl

/*
 * Point the #UD (06h), #SS (0Ch) and #GP (0Dh) vectors at the loader's
 * handlers.  The caller has interrupts disabled for as long as the hooks
 * are installed, since 0Ch and 0Dh are also the vectors of IRQ4 and IRQ5.
 */
exception_hooks_install:
	pushw %es
	pushw %ax
	xorw %ax, %ax
	movw %ax, %es
	movw %es:0x06 * 4, %ax
	movw %ax, saved_vector_06
	movw %es:0x06 * 4 + 2, %ax
	movw %ax, saved_vector_06 + 2
	movw %es:0x0c * 4, %ax
	movw %ax, saved_vector_0c
	movw %es:0x0c * 4 + 2, %ax
	movw %ax, saved_vector_0c + 2
	movw %es:0x0d * 4, %ax
	movw %ax, saved_vector_0d
	movw %es:0x0d * 4 + 2, %ax
	movw %ax, saved_vector_0d + 2
	movw $exception_06, %es:0x06 * 4
	movw %cs, %es:0x06 * 4 + 2
	movw $exception_0c, %es:0x0c * 4
	movw %cs, %es:0x0c * 4 + 2
	movw $exception_0d, %es:0x0d * 4
	movw %cs, %es:0x0d * 4 + 2
	popw %ax
	popw %es
	retl

/* Put back the vectors exception_hooks_install replaced. */
exception_hooks_remove:
	pushw %es
	pushw %ax
	xorw %ax, %ax
	movw %ax, %es
	movw saved_vector_06, %ax
	movw %ax, %es:0x06 * 4
	movw saved_vector_06 + 2, %ax
	movw %ax, %es:0x06 * 4 + 2
	movw saved_vector_0c, %ax
	movw %ax, %es:0x0c * 4
	movw saved_vector_0c + 2, %ax
	movw %ax, %es:0x0c * 4 + 2
	movw saved_vector_0d, %ax
	movw %ax, %es:0x0d * 4
	movw saved_vector_0d + 2, %ax
	movw %ax, %es:0x0d * 4 + 2
	popw %ax
	popw %es
	retl

/*
 * A CPU exception while the hooks are installed: show EX, the vector and
 * the CS:IP the exception pushed, then stop.
 */
exception_06:
	pushw %ax
	movb $0x06, %al
	jmp exception_report

exception_0c:
	pushw %ax
	movb $0x0c, %al
	jmp exception_report

exception_0d:
	pushw %ax
	movb $0x0d, %al

exception_report:
	cli
	movw %sp, %bp
	pushw %cs
	popw %ds
	pushw %ax
	movb $0x45, %al /* 'E' */
	calll putc
	movb $0x58, %al /* 'X' */
	calll putc
	popw %ax
	movzbl %al, %eax
	movw $2, %cx
	calll put_hex
	movb $0x20, %al /* ' ' */
	calll putc
	movzwl %ss:4(%bp), %eax
	movw $4, %cx
	calll put_hex
	movb $0x3a, %al /* ':' */
	calll putc
	movzwl %ss:2(%bp), %eax
	movw $4, %cx
	calll put_hex
	movb $0xa, %al /* '\n' */
	calll putc
1:	hlt
	jmp 1b

/* ------------------------------------------------------------------ */

prepare_pc98_handoff:
	movl $0x48323842, pc98_handoff + 0
	movw $PC98_HANDOFF_VERSION_NATIVE, pc98_handoff + 4
	movw $PC98_PARAMETER_HANDOFF_SIZE, pc98_handoff + 6
	movb boot_drive, %al
	movb %al, pc98_handoff + 9

	/*
	 * Version 2 selects the native PC-98 partition by LBA.  The scheme and
	 * index bytes are reserved and must remain zero.
	 */
	movw $0, pc98_handoff + 10
	movl $device_table, %eax
	addl $0x10000, %eax
	movl %eax, pc98_handoff + 12
	movl $bios_gateway32, %eax
	addl $0x10000, %eax
	movl %eax, pc98_handoff + 16
	movl partition_lba, %eax
	movl %eax, pc98_handoff + 20

	movb $2, device_table + 0
	movb boot_drive, %al
	movb %al, %ah
	andb $0x0f, %ah
	movb %ah, device_table + 1
	movb %al, device_table + 2
	movb $7, device_table + 3
	movw $512, device_table + 4
	movw boot_cylinders, %ax
	movw %ax, device_table + 6
	movb boot_heads, %al
	movb %al, device_table + 8
	movb boot_sectors, %al
	movb %al, device_table + 9
	movb boot_drive, %al
	andb $0x0f, %al
	movb %al, device_table + 10
	movl $0, device_table + 11
	movb $0, device_table + 15
	movb $1, device_count
	calll enumerate_ide_devices
	movb device_count, %al
	movb %al, pc98_handoff + 8
	retl

/* Enumerate only BIOS-advertised IDE units; SENSE on absent units may hang. */
enumerate_ide_devices:
	pushal
	pushw %ds
	xorw %ax, %ax
	movw %ax, %ds
	movb 0x055d, %bl
	popw %ds
	andb $0x0f, %bl
	movb $0x80, %al
	movw $4, %cx

enumerate_ide_loop:
	testb $1, %bl
	jz enumerate_ide_next
	cmpb boot_drive, %al
	je enumerate_ide_next
	movb %al, sense_bios_id
	pushw %ax
	pushw %bx
	pushw %cx
	pushw %ds
	xorw %bx, %bx
	movw %bx, %ds
	movb %cs:sense_bios_id, %al
	movb $0x84, %ah
	movw $0x0100, %bx
	movw %cs:bios_si, %si
	movw %cs:bios_di, %di
	int $0x1b
	movw %cx, %cs:sense_cylinders
	movb %dh, %cs:sense_heads
	movb %dl, %cs:sense_sectors
	movb %ah, %cs:sense_status
	popw %ds
	popw %cx
	popw %bx
	popw %ax
	cmpb $0x20, sense_status
	jae enumerate_ide_next
	cmpb $0, sense_heads
	je enumerate_ide_next
	cmpb $0, sense_sectors
	je enumerate_ide_next
	movzbl device_count, %edi
	cmpl $4, %edi
	jae enumerate_ide_done
	shlw $4, %di
	movb $2, device_table + 0(%edi)
	movb %al, %ah
	andb $0x0f, %ah
	movb %ah, device_table + 1(%edi)
	movb %al, device_table + 2(%edi)
	movb $3, device_table + 3(%edi)
	movw $512, device_table + 4(%edi)
	movw sense_cylinders, %dx
	movw %dx, device_table + 6(%edi)
	movb sense_heads, %dl
	movb %dl, device_table + 8(%edi)
	movb sense_sectors, %dl
	movb %dl, device_table + 9(%edi)
	movb sense_status, %dl
	movb %dl, device_table + 10(%edi)
	incb device_count

enumerate_ide_next:
	shrb $1, %bl
	incb %al
	decw %cx
	jnz enumerate_ide_loop

enumerate_ide_done:
	popal
	retl

/* ------------------------------------------------------------------ */

.code32
bios_gateway32:
	pushl %ebp
	pushl %edi
	pushl %esi
	pushl %ebx
	movl 20(%esp), %eax
	testl %eax, %eax
	jz gateway32_invalid
	cmpw $1, (%eax)
	jne gateway32_invalid
	movl %eax, 0x10000 + gateway_request
	movb 4(%eax), %dl
	movb %dl, 0x10000 + gateway_bios_id
	movb 5(%eax), %dl
	testb %dl, %dl
	jz gateway32_invalid
	movb %dl, 0x10000 + gateway_heads
	movb 6(%eax), %dl
	testb %dl, %dl
	jz gateway32_invalid
	movb %dl, 0x10000 + gateway_sectors
	movl 8(%eax), %edx
	movl %edx, 0x10000 + gateway_lba
	movl 12(%eax), %edx
	testl %edx, %edx
	jz gateway32_invalid
	movl %edx, 0x10000 + gateway_buffer
	movl %cr0, %eax
	movl %eax, 0x10000 + gateway_saved_cr0
	sgdt 0x10000 + gateway_saved_gdtr
	lgdt 0x10000 + gdt_pointer
	movl %esp, 0x10000 + gateway_saved_esp
	cli
	ljmp $0x18, $gateway16_pm

gateway32_invalid:
	movl $0xffffffff, %eax
	popl %ebx
	popl %esi
	popl %edi
	popl %ebp
	ret

gateway32_return:
	movw $0x10, %ax
	.byte 0x66, 0x8e, 0xd8
	.byte 0x66, 0x8e, 0xc0
	.byte 0x66, 0x8e, 0xd0
	.byte 0x66, 0x8e, 0xe0
	.byte 0x66, 0x8e, 0xe8
	cmpl $0, 0x10000 + gateway_result
	jne gateway32_finish
	movl $0x00080000, %esi
	movl 0x10000 + gateway_buffer, %edi
	movl $512 / 4, %ecx
	cld
	rep movsl

gateway32_finish:
	lgdt 0x10000 + gateway_saved_gdtr
	movl 0x10000 + gateway_saved_esp, %esp
	movl 0x10000 + gateway_result, %eax
	popl %ebx
	popl %esi
	popl %edi
	popl %ebp
	ret

.code16
gateway16_pm:
	movw $0x20, %ax
	movw %ax, %ds
	movw %ax, %ss
	movw $0xeff0, %sp
	movl gateway_saved_cr0, %eax
	andl $0x7ffffffe, %eax
	movl %eax, %cr0
	ljmp $0x1000, $gateway_real

gateway_real:
	movw %cs, %ax
	movw %ax, %ds
	movw $0x9000, %ax
	movw %ax, %ss
	movw $0xeff0, %sp
	sti
	movl gateway_lba, %eax
	xorl %edx, %edx
	movzbl gateway_heads, %ebx
	movzbl gateway_sectors, %ecx
	imull %ecx, %ebx
	testl %ebx, %ebx
	jz gateway_disk_error
	divl %ebx
	cmpl $0xffff, %eax
	ja gateway_disk_error
	movw %ax, %cx
	movl %edx, %eax
	xorl %edx, %edx
	movzbl gateway_sectors, %ebx
	divl %ebx
	movb %al, %dh
	movw $ZBL_BOUNCE_SEG, %ax
	movw %ax, %es
	xorw %bp, %bp
	xorw %ax, %ax
	movw %ax, %ds
	movb %cs:gateway_bios_id, %al
	movb $0x06, %ah
	movw $512, %bx
	movw %cs:bios_si, %si
	movw %cs:bios_di, %di
	int $0x1b
	jc gateway_disk_error_cs
	cmpb $0x20, %ah
	jae gateway_disk_error_cs
	movl $0, %cs:gateway_result
	jmp gateway_real_return

gateway_disk_error:
	movl $0xffffffff, gateway_result
	jmp gateway_real_return

gateway_disk_error_cs:
	movl $0xffffffff, %cs:gateway_result

gateway_real_return:
	cli
	pushw %cs
	popw %ds
	lgdt gdt_pointer
	movl gateway_saved_cr0, %eax
	movl %eax, %cr0
	ljmpl *gateway_pm_return

/* ------------------------------------------------------------------ */

enter_protected_mode:
	calll prepare_pc98_handoff
	movw $msg_go, %si
	calll puts
	cli
	lgdt gdt_pointer
	movl %cr0, %eax
	orl $1, %eax
	movl %eax, %cr0
	.byte 0x66, 0xea
	.long 0x10000 + protected_entry
	.word 0x08

/* Build a one-GiB identity map and the usual ffffffff80000000 window. */
enter_long_mode:
	movw $msg_go, %si
	calll puts
	calll unreal_fs
	movl $0x00050000, %edi
	movl $0x5000 / 4, %ecx
	xorl %eax, %eax
1:	movl %eax, %fs:(%edi)
	addl $4, %edi
	loop 1b
	movl $0x00050000, %edi
	movl $0x00051003, %fs:(%edi)
	movl $0, %fs:4(%edi)
	movl $0x00050000 + 511 * 8, %edi
	movl $0x00053003, %fs:(%edi)
	movl $0, %fs:4(%edi)
	movl $0x00051000, %edi
	movl $0x00052003, %fs:(%edi)
	movl $0x00053000 + 510 * 8, %edi
	movl $0x00054003, %fs:(%edi)
	movl $0x00052000, %edi
	movl $0x00000083, %ebx
	movl $512, %ecx
2:	movl %ebx, %fs:(%edi)
	movl $0, %fs:4(%edi)
	addl $0x00200000, %ebx
	addl $8, %edi
	loop 2b
	movl $0x00054000, %edi
	movl $0x00000083, %ebx
	movl $512, %ecx
3:	movl %ebx, %fs:(%edi)
	movl $0, %fs:4(%edi)
	addl $0x00200000, %ebx
	addl $8, %edi
	loop 3b
	cli
	movl %cr4, %eax
	orl $0x20, %eax
	movl %eax, %cr4
	movl $0xc0000080, %ecx
	rdmsr
	orl $0x100, %eax
	wrmsr
	movl $0x00050000, %eax
	movl %eax, %cr3
	lgdt gdt_pointer
	movl %cr0, %eax
	orl $0x80000001, %eax
	movl %eax, %cr0
	.byte 0x66, 0xea
	.long 0x10000 + long_entry
	.word 0x18

.code32
protected_entry:
	movw $0x10, %ax
	.byte 0x66, 0x8e, 0xd8
	.byte 0x66, 0x8e, 0xc0
	.byte 0x66, 0x8e, 0xe0
	.byte 0x66, 0x8e, 0xe8
	.byte 0x66, 0x8e, 0xd0
	movl $0x0009f000, %esp
	cld
	movl $pc98_handoff, %ebx
	addl $0x10000, %ebx
	jmp *0x10000 + elf_entry_low

/*
 * Of course, no real PC-98 machine has a 64-bit CPU, but we use this on QEMU.
 */
.code64
long_entry:
	movw $0x10, %ax
	.byte 0x66, 0x8e, 0xd8
	.byte 0x66, 0x8e, 0xc0
	.byte 0x66, 0x8e, 0xd0
	movq $0x000000000009f000, %rsp
	xorq %rbp, %rbp
	cld

	/*
	 * Keep this unreachable compatibility stub representable in the ELF32
	 * container used by the active i386 loader.  These are the ordinary
	 * x86-64 encodings with 32-bit absolute relocation fields.
	 */
	.byte 0x48, 0xc7, 0xc7
	.long long_handoff
	addq $0x10000, %rdi
	.byte 0x8b, 0x04, 0x25
	.long 0x10000 + elf_entry_low
	.byte 0x8b, 0x14, 0x25
	.long 0x10000 + elf_entry_high
	shlq $32, %rdx
	orq %rdx, %rax
	jmp *%rax

.code16
puts:
	lodsb
	testb %al, %al
	jz 1f
	calll putc
	jmp puts
1:	retl
putc:
	pushw %ax
	pushw %bx
	pushw %dx
	pushw %es
	cmpb $10, %al
	jne 1f
	movw text_cursor, %ax
	xorw %dx, %dx
	movw $160, %bx
	divw %bx
	incw %ax
	mulw %bx
	movw %ax, text_cursor
	jmp 2f
1:	movw text_cursor, %bx
	pushw %ax
	movw $0xa000, %ax
	movw %ax, %es
	popw %ax
	movb %al, %es:(%bx)
	movb $0, %es:1(%bx)
	pushw %ax
	movw $0xa200, %ax
	movw %ax, %es
	movb $0xe1, %es:(%bx)
	popw %ax
	addw $2, text_cursor
2:	popw %es
	popw %dx
	popw %bx
	popw %ax
	retl

fatal_bootinfo_ds:
	popw %ds
	movb $0x42, %al /* 'B' */
	jmp fatal

fatal_mbr:
	movb $0x4d, %al /* 'M' */
	jmp fatal

fatal_partition:
	movb $0x50, %al /* 'P' */
	jmp fatal

fatal_fat:
	movb $0x46, %al /* 'F' */
	jmp fatal

fatal_fat_chain:
	movb $0x4b, %al /* 'K' */
	jmp fatal

fatal_config_missing:
	movb $0x51, %al /* 'Q' */
	jmp fatal

fatal_config_too_long:
	movb $0x4c, %al /* 'L' */
	jmp fatal

fatal_config_invalid:
	movb $0x47, %al /* 'G' */
	jmp fatal

fatal_kernel_missing:
	movb $0x56, %al /* 'V' */
	jmp fatal

fatal_elf:
	movb $0x45, %al /* 'E' */
	jmp fatal

fatal_elf64:
	movb $0x36, %al /* '6' */
	jmp fatal

fatal_stage2_checksum:
	movb $0x43, %al /* 'C' */
	jmp fatal

fatal_disk:
	movb $0x44, %al /* 'D' */
	jmp fatal

fatal_a20:
	movb $0x41, %al /* 'A' */
	jmp fatal

/* EDI is the address whose stored value did not read back. */
fatal_write_verify:
	movl %edi, %ebx

/* EBX is the address whose stored value did not read back. */
fatal_write_verify_ebx:
	movb $0x57, %al /* 'W' */
	jmp fatal_address

/* EBX is the end of the load range beyond the reported memory. */
fatal_memory_small:
	movb $0x58, %al /* 'X' */

/* Show the error letter, then EBX as eight hex digits. */
fatal_address:
	pushw %ax
	movw $msg_error, %si
	calll puts
	popw %ax
	calll putc
	movb $0x20, %al /* ' ' */
	calll putc
	movl %ebx, %eax
	movw $8, %cx
	calll put_hex
	movb $0xa, %al /* '\n' */
	calll putc
	cli
1:	hlt
	jmp 1b

fatal:
	pushw %ax
	movw $msg_error, %si
	calll puts
	popw %ax
	calll putc
	movb $0xa, %al /* '\n' */
	calll putc
	cli
1:	hlt
	jmp 1b

msg_init:		.asciz "Booting zedBSD... "
msg_start:		.asciz "S4 "
msg_mbr:		.asciz "MB "
msg_partition:		.asciz "P1 "
msg_config_found:	.asciz "CF "
msg_config_read:	.asciz "CR "
msg_config_parsed:	.asciz "CP "
msg_vmunix:		.asciz "VF "
msg_elf32:		.asciz "E3 "
msg_elf64:		.asciz "E6 "
msg_loaded:		.asciz "LD "
msg_a20:		.asciz "A2 "
msg_dma_high:		.asciz "DA "
msg_unreal:		.asciz "UR "
msg_a20_checked:	.asciz "AC "
msg_unreal_gdt:		.asciz "U1 "
msg_unreal_real:	.asciz "U2 "
msg_unreal_nmi:		.asciz "U3 "
msg_a20_read_low:	.asciz "R0 "
msg_a20_write_high:	.asciz "W1 "
msg_a20_written_high:	.asciz "W2 "
msg_go:			.asciz "GO\n"
msg_error:		.asciz "ERR "
config_name:		.ascii "BOOTZBSDCFG"

.balign 8
gdt:
	.quad 0
	.quad 0x00cf9a000000ffff
	.quad 0x00cf92000000ffff
	.quad 0x00009a010000ffff
	.quad 0x000092010000ffff
gdt_end:
gdt_pointer:
	.word gdt_end - gdt - 1
	.long 0x10000 + gdt
gateway_pm_return:
	.long 0x10000 + gateway32_return
	.word 0x08


.balign 4
dap:			.byte 0x10, 0
			.word 1
dap_offset:		.word 0
dap_segment:		.word 0
dap_lba:		.quad 0
ph_table:		.space PH_RECORD_SIZE * 8
boot_drive:		.byte 0
boot_heads:		.byte 0
boot_sectors:		.byte 0
partition_index:	.byte 0
elf_class:		.byte 0
elf_entry_executable:	.byte 0
fat_spc:		.byte 0
fat_sector_scale:	.byte 1
fat_type:		.byte FAT_TYPE_16
fat_cluster_odd:	.byte 0
dir_sector:		.byte 0
disk_retry:		.byte 0
pbr_boot:		.byte 0
dos_boot:		.byte 0
file_cache_valid:	.byte 0
fat_cache_valid:	.byte 0
device_count:		.byte 0
sense_bios_id:		.byte 0
sense_heads:		.byte 0
sense_sectors:		.byte 0
sense_status:		.byte 0
file_attributes:	.byte 0
path_at_root:		.byte 0
path_has_more:		.byte 0

.balign 2
cached_cluster:			.word 0
cached_sector_in_cluster:	.byte 0

.balign 2
boot_cylinders:		.word 0
sense_cylinders:	.word 0
bios_si:		.word 0
bios_di:		.word 0
text_cursor:		.word 0
unreal_marks:		.byte 1
.balign 4
saved_vector_06:	.long 0
saved_vector_0c:	.long 0
saved_vector_0d:	.long 0
file_first_cluster:	.word 0
fat_offset:		.word 0
fat_offset32:		.word 0
ph_load_count:		.word 0
ph_cursor:		.word 0
ph_remaining:		.word 0
lookup_name:		.word 0
path_cursor:		.word 0
path_component:		.word 0
path_component_length:	.word 0
directory_search_size:	.word 0

.balign 4
partition_lba:		.long 0
root_cluster32:		.long 0
dir_cluster32:		.long 0
file_first_cluster32:	.long 0
cached_cluster32:	.long 0
partition_blocks:	.long 0
fat_lba:		.long 0
fat_sectors:		.long 0
fat_cluster_count:	.long 0
root_lba:		.long 0
root_sectors:		.long 0
root_entries:		.long 0
data_lba:		.long 0
fat_volume_end_lba:	.long 0
scan_lba:		.long 0
scan_entries:		.long 0
scan_clusters:		.long 0
file_size:		.long 0
requested_sector:	.long 0
desired_sector:		.long 0
cached_file_sector:	.long 0
fat_cache_lba:		.long 0
cluster_steps:		.long 0
sector_in_cluster:	.long 0
elf_entry_low:		.long 0
elf_entry_high:		.long 0
load_file_sector:	.long 0
load_destination:	.long 0
load_remaining:		.long 0
copy_count:		.long 0
progress_next:		.long 0
extended_memory_end:	.long 0
disk_lba:		.long 0
gateway_request:	.long 0
gateway_saved_esp:	.long 0
gateway_saved_cr0:	.long 0
gateway_result:		.long 0
gateway_lba:		.long 0
gateway_buffer:		.long 0
config_size:		.long 0
config_remaining:	.long 0
config_sector:		.long 0
directory_cluster:	.long 0
gateway_saved_gdtr:	.space 6
gateway_bios_id:	.byte 0
gateway_heads:		.byte 0
gateway_sectors:	.byte 0

.balign 8
mbi:
mbi_flags:		.long 3
mbi_mem_lower:		.long 640
mbi_mem_upper:		.long 0
mbi_boot_device:	.long 0

long_handoff:
	.long 0x364c425a                 /* ZBL6 */
	.long 1
	.long partition_index
	.long boot_drive

.balign 4
pc98_handoff:
	.space PC98_HANDOFF_COMMON_SIZE
	.space KERN_BOOT_PARAMETER_RECORD_SIZE
device_table:
	.space 16 * 4
fat_cache:
	.space 1024

.balign 4
selected_uuid:
	.space 10
config_source:
	.space ZBL_KERN_CONFIG_FILE_MAX
parsed_configuration:
	.space ZBL_KERN_CONFIG_RESULT_SIZE
directory_sector_buffer:
	.space 512
fat_directory_state:
	.space ZBL_BIOS_FAT_DIRECTORY_STATE_SIZE
