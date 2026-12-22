/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PC/AT ZBL2 Stage 2: MBR/FAT16 and ELF32/ELF64 loader.
 */

.code16
.section .text
.global stage2_entry

#include "bootloader/include/disk-layout.inc"
#include "bootloader/include/stage2-header.inc"
#include "bootloader/include/mbr.inc"
#include "bootloader/include/fat16.inc"
#include "bootloader/include/elf.inc"
#include "bootloader/include/amd64-handoff.h"
#include "bootloader/include/boot-parameter-record.inc"
#include "bootloader/bios/fat-directory.h"
#include "bootloader/bios/logo.h"
#include "bootloader/common/logo-path.h"
#include "bootloader/uefi/zedbsd-config.h"

.set PH_RECORD_SIZE, 28
.set FAT_ATTRIBUTE_DIRECTORY, 0x10
.set KERNEL_PHYSICAL_MIN, 0x00100000
.set KERNEL_PHYSICAL_LIMIT, 0x40000000
.set KERNEL_HIGH_WINDOW_MIN, 0x80000000
.set KERNEL_HIGH_WINDOW_LIMIT, 0xc0000000

stage2_header:
	.long ZBL2_MAGIC
	.word ZBL2_VERSION
	.word ZBL2_HEADER_SIZE
	.long stage2_end
	.word 0                         /* finalized sector count */
	.word ZBL2_MACHINE_PCAT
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
	 * DOS loaded the MZ module at an arbitrary paragraph.  Remember the
	 * current DOS drive, then move the complete loader to its fixed address.
	 */
	movw %ax, %ds
	sti
	movb $0x19, %ah
	int $0x21
	addb $0x7e, %al                  /* DOS C:=02 -> BIOS fixed disk 80h. */
	cli
	movw %cs, %dx
	movw %dx, %ds
	pushw %ds
	xorw %dx, %dx
	movw %dx, %ds
	movl $0x3142545a, 0x0700
	movb %al, 0x0704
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
	movw %ax, %ss
	movl $0xf000, %esp
	xorl %eax, %eax
	sti
	pushw %ds
	xorw %ax, %ax
	movw %ax, %ds
	cmpl $0x3142545a, 0x0700
	jne 9f
	movb 0x0704, %dl
9:	popw %ds
	movb %dl, boot_drive
	movw $msg_start, %si
	callw puts

	/* Conventional-memory query used by the Multiboot v1 handoff. */
	movw $0x8800, %ax
	int $0x15
	jnc 1f
	movw $0x3c00, %ax
1:	testw %ax, %ax
	jnz 2f
	movw $0x3c00, %ax
2:	movzwl %ax, %eax
	movl %eax, mbi_mem_upper
	callw sample_vga_font

	xorl %eax, %eax
	callw disk_read_one
	cmpw $0xaa55, %es:MBR_SIGNATURE
	jne fatal_mbr
	movw $msg_mbr, %si
	callw puts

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
	je mbr_type_ok
	cmpb $MBR_TYPE_FAT32, %al
	je mbr_type_ok
	cmpb $MBR_TYPE_FAT32_LBA, %al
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
	movl %eax, partition_end_lba
	movw $5, %ax
	subw %cx, %ax
	movb %al, partition_index

mbr_status_ok:
	addw $MBR_ENTRY_SIZE, %si
	loop mbr_loop
	testw %bx, %bx
	jz fatal_partition
	movw $msg_partition, %si
	callw puts

	callw fat16_mount
	callw load_kern_configuration
	movb $1, path_role
	movw $bios_configuration, %si
	callw fat_find_path
	movw $msg_kernel, %si
	callw puts

	xorl %eax, %eax
	callw fat16_read_file_sector
	cmpl $0x464c457f, %es:0
	jne fatal_elf
	movb %es:EI_CLASS, %al
	cmpb $ELFCLASS32, %al
	je parse_elf32
	cmpb $ELFCLASS64, %al
	je parse_elf64
	jmp fatal_elf

/* ------------------------------------------------------------------ */

/*
 * ELF32/i386.
 */
parse_elf32:
	cmpl $52, file_size
	jb fatal_elf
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
	jc fatal_elf
	cmpl file_size, %eax
	ja fatal_elf
	cmpl $512, %eax
	ja fatal_elf
	movl %es:24, %eax
	cmpl $KERNEL_PHYSICAL_MIN, %eax
	jb fatal_elf
	cmpl $KERNEL_PHYSICAL_LIMIT, %eax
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
	addl %es:16(%si), %eax
	jc fatal_elf
	cmpl file_size, %eax
	ja fatal_elf
	movl %es:12(%si), %eax
	cmpl $KERNEL_PHYSICAL_MIN, %eax
	jb fatal_elf
	cmpl $KERNEL_PHYSICAL_LIMIT, %eax
	jae fatal_elf
	movl %eax, 4(%di)
	movl %es:16(%si), %eax
	movl %eax, 8(%di)
	movl %es:20(%si), %edx
	cmpl %edx, %eax
	ja fatal_elf
	movl %edx, 12(%di)
	movl 4(%di), %eax
	addl %edx, %eax
	jc fatal_elf
	cmpl $KERNEL_PHYSICAL_LIMIT, %eax
	ja fatal_elf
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
	decl %ecx
	jnz elf32_ph_loop
	cmpw $0, ph_load_count
	je fatal_elf
	cmpb $1, elf_entry_executable
	jne fatal_elf
	movw $msg_elf32, %si
	callw puts
	jmp load_all_segments

/* ------------------------------------------------------------------ */

/*
 * ELF64/x86-64, deliberately restricted to a small bootstrap subset.
 */
parse_elf64:
	cmpl $64, file_size
	jb fatal_elf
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
	jc fatal_elf64
	cmpl file_size, %eax
	ja fatal_elf64
	cmpl $512, %eax
	ja fatal_elf
	movl %es:24, %eax
	movl %es:28, %edx
	cmpl $0xffffffff, %edx
	jne fatal_elf64
	cmpl $KERNEL_HIGH_WINDOW_MIN, %eax
	jb fatal_elf64
	cmpl $KERNEL_HIGH_WINDOW_LIMIT, %eax
	jae fatal_elf64
	movl %eax, elf_entry_low
	movl %edx, elf_entry_high
	movb $ELFCLASS64, elf_class
	movb $0, elf_entry_executable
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
	addl %es:32(%si), %eax
	jc fatal_elf64
	cmpl file_size, %eax
	ja fatal_elf64
	cmpl $0, %es:28(%si)
	jne fatal_elf64
	movl %es:24(%si), %eax
	cmpl $KERNEL_PHYSICAL_MIN, %eax
	jb fatal_elf64
	cmpl $KERNEL_PHYSICAL_LIMIT, %eax
	jae fatal_elf64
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
	movl 4(%di), %eax
	addl %edx, %eax
	jc fatal_elf64
	cmpl $KERNEL_PHYSICAL_LIMIT, %eax
	ja fatal_elf64
	movl %es:16(%si), %eax
	movl %es:20(%si), %edx
	cmpl $0xffffffff, %edx
	jne fatal_elf64
	cmpl $KERNEL_HIGH_WINDOW_MIN, %eax
	jb fatal_elf64
	cmpl $KERNEL_HIGH_WINDOW_LIMIT, %eax
	jae fatal_elf64
	movl %eax, %ebx
	subl $KERNEL_HIGH_WINDOW_MIN, %ebx
	cmpl 4(%di), %ebx
	jne fatal_elf64
	movl %eax, 16(%di)
	movl %edx, 20(%di)
	movl %es:4(%si), %eax
	movl %eax, 24(%di)
	testl $PF_X, %eax
	jz 1f
	movl elf_entry_low, %eax
	cmpl 16(%di), %eax
	jb 1f
	movl 16(%di), %edx
	addl 12(%di), %edx
	cmpl %edx, %eax
	jae 1f
	movb $1, elf_entry_executable
1:
	addw $PH_RECORD_SIZE, %di
	incw ph_load_count
elf64_ph_next:
	addw $56, %si
	decl %ecx
	jnz elf64_ph_loop
	cmpw $0, ph_load_count
	je fatal_elf
	cmpb $1, elf_entry_executable
	jne fatal_elf64
	movw $msg_elf64, %si
	callw puts

/* ------------------------------------------------------------------ */

load_all_segments:
	callw unreal_gs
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

load_file_loop:
	movl load_remaining, %eax
	testl %eax, %eax
	jz zero_bss
	movl load_file_sector, %eax
	callw fat16_read_file_sector
	movl $512, %ecx
	cmpl %ecx, load_remaining
	jae 1f
	movl load_remaining, %ecx
1:	movl %ecx, copy_count
	cli
	xorw %bx, %bx
	movl load_destination, %edi

copy_sector_loop:
	movl %ecx, %edx
	shrl $2, %ecx
	jz copy_sector_tail

copy_sector_dword:
	movl %es:(%bx), %eax
	movl %eax, %gs:(%edi)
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
	movb %al, %gs:(%edi)
	incw %bx
	incl %edi
	decl %ecx
	jnz copy_sector_byte

copy_sector_done:
	sti
	movl copy_count, %eax
	addl %eax, load_destination
	subl %eax, load_remaining
	incl load_file_sector
	jmp load_file_loop

zero_bss:
	cli
	cmpb $ELFCLASS64, elf_class
	je next_ph
	movw ph_cursor, %si
	movl 12(%si), %ecx
	subl 8(%si), %ecx
	movl 4(%si), %edi
	addl 8(%si), %edi
	movl %ecx, load_remaining

zero_bss_chunk:
	movl load_remaining, %ecx
	testl %ecx, %ecx
	jz next_ph
	cmpl $0xfffc, %ecx
	jbe 1f
	movl $0xfffc, %ecx
1:	movl %ecx, copy_count
	movl %ecx, %edx
	shrl $2, %ecx
	xorl %eax, %eax
	jz zero_bss_tail

zero_bss_dword:
	movl %eax, %gs:(%edi)
	addl $4, %edi
	decl %ecx
	jnz zero_bss_dword

zero_bss_tail:
	movl %edx, %ecx
	andl $3, %ecx
	jz zero_bss_chunk_done

zero_bss_byte:
	movb $0, %gs:(%edi)
	incl %edi
	decl %ecx
	jnz zero_bss_byte

zero_bss_chunk_done:
	movl copy_count, %eax
	subl %eax, load_remaining
	jmp zero_bss_chunk

next_ph:
	sti
	addw $PH_RECORD_SIZE, ph_cursor
	decw ph_remaining
	jmp load_ph_loop

load_complete:
	movw $msg_loaded, %si
	callw puts
	cmpb $ELFCLASS64, elf_class
	je enter_long_mode
	jmp enter_protected_mode

/* ------------------------------------------------------------------ */

/*
 * FAT12/16/32.
 */
fat16_mount:
	movl partition_lba, %eax
	callw disk_read_one
	cmpw $512, %es:BPB_BYTES_PER_SECTOR
	jne fatal_fat
	movb %es:BPB_SECTORS_CLUSTER, %al
	testb %al, %al
	jz fatal_fat
	movb %al, %ah
	decb %ah
	testb %ah, %al
	jnz fatal_fat
	movb %al, fat_spc
	movzwl %es:BPB_TOTAL16, %eax
	testl %eax, %eax
	jnz 1f
	movl %es:BPB_TOTAL32, %eax
1:	testl %eax, %eax
	jz fatal_fat
	cmpl partition_blocks, %eax
	ja fatal_fat
	movl %eax, fat_total_sectors
	addl partition_lba, %eax
	jc fatal_fat
	movl %eax, fat_volume_end_lba
	movzwl %es:BPB_RESERVED_SECTORS, %eax
	testl %eax, %eax
	jz fatal_fat
	addl partition_lba, %eax
	jc fatal_fat
	movl %eax, fat_lba
	movzwl %es:BPB_SECTORS_FAT16, %eax
	testl %eax, %eax
	jz fat32_mount
	cmpb $0x29, %es:BPB_EXT_SIGNATURE16
	jne 1f
	movl %es:BPB_VOLUME_SERIAL16, %edx
	movl %edx, boot_volume_serial
	movb $1, boot_uuid_valid
1:
	movl %eax, fat_sectors
	movl fat_lba, %edx
	addl %eax, %edx
	jc fatal_fat
	cmpl fat_volume_end_lba, %edx
	ja fatal_fat
	movl %edx, fat_end_lba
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
	jc fatal_fat
	addl $511, %eax
	jc fatal_fat
	shrl $9, %eax
	movl %eax, root_sectors
	addl root_lba, %eax
	jc fatal_fat
	movl %eax, data_lba

	/*
	 * FAT12 and FAT16 share the fixed-root BPB.  Classify by the Microsoft
	 * data-cluster thresholds instead of trusting the cosmetic type string.
	 */
	movl fat_total_sectors, %eax
	movl data_lba, %edx
	subl partition_lba, %edx
	cmpl %edx, %eax
	jbe fatal_fat
	subl %edx, %eax
	movzbl fat_spc, %ecx
	xorl %edx, %edx
	divl %ecx
	movl %eax, fat_cluster_count
	addl $2, %eax
	jc fatal_fat
	movl %eax, fat_cluster_limit
	movb $FAT_TYPE_16, fat_type
	cmpl $4085, fat_cluster_count
	jae 2f
	movb $FAT_TYPE_12, fat_type
	cmpl $0x0ff0, fat_cluster_limit
	jae fatal_fat
	jmp 3f
2:	cmpl $0xfff0, fat_cluster_limit
	jae fatal_fat
3:
	retw

fat32_mount:
	cmpb $0x29, %es:BPB_EXT_SIGNATURE32
	jne 1f
	movl %es:BPB_VOLUME_SERIAL32, %edx
	movl %edx, boot_volume_serial
	movb $1, boot_uuid_valid
1:
	movl %es:BPB_SECTORS_FAT32, %eax
	testl %eax, %eax
	jz fatal_fat
	movl %eax, fat_sectors
	movl fat_lba, %edx
	addl %eax, %edx
	jc fatal_fat
	cmpl fat_volume_end_lba, %edx
	ja fatal_fat
	movl %edx, fat_end_lba
	movzbl %es:BPB_FAT_COUNT, %ecx
	testl %ecx, %ecx
	jz fatal_fat
	mull %ecx
	testl %edx, %edx
	jnz fatal_fat
	addl fat_lba, %eax
	jc fatal_fat
	movl %eax, data_lba
	cmpl fat_volume_end_lba, %eax
	jae fatal_fat
	movl %es:BPB_ROOT_CLUSTER32, %eax
	andl $0x0fffffff, %eax
	cmpl $2, %eax
	jb fatal_fat
	movl %eax, root_cluster32
	movl $0, root_entries
	movb $FAT_TYPE_32, fat_type
	movl data_lba, %eax
	subl partition_lba, %eax
	movl fat_total_sectors, %edx
	cmpl %eax, %edx
	jbe fatal_fat
	subl %eax, %edx
	movl %edx, %eax
	movzbl fat_spc, %ecx
	xorl %edx, %edx
	divl %ecx
	testl %eax, %eax
	jz fatal_fat
	movl %eax, fat_cluster_count
	addl $2, %eax
	jc fatal_fat
	movl %eax, fat_cluster_limit
	cmpl $0x0ffffff0, %eax
	jae fatal_fat
	movl fat_sectors, %edx
	cmpl $0x01ffffff, %edx
	ja fatal_fat
	shll $7, %edx
	cmpl %eax, %edx
	jb fatal_fat
	movl root_cluster32, %eax
	cmpl fat_cluster_limit, %eax
	jae fatal_fat
	retw

/*
 * Resolve a bounded, NUL-terminated selected-volume path.  The configuration
 * parser has already rejected empty, dot, dot-dot, device, and volume
 * components.  This resolver still enforces its own component and directory bounds so a
 * malformed filesystem cannot widen that contract.
 */
fat_find_path:
	movb $0, file_cache_valid
	movb $0, fat_cache_valid
	movw %si, path_cursor
	movb $1, directory_is_root

fat_path_component:
	movw path_cursor, %si
	movw %si, path_component
	xorw %cx, %cx
1:	movb (%si), %al
	testb %al, %al
	jz 2f
	cmpb $0x2f, %al /* '/' */
	je 2f
	incw %si
	incw %cx
	cmpw $255, %cx
	ja fatal_path
	jmp 1b
2:	testw %cx, %cx
	jz fatal_path
	movw %cx, path_component_length
	movb (%si), %al
	movb $1, path_component_final
	testb %al, %al
	jz 3f
	movb $0, path_component_final
	incw %si
3:	movw %si, path_cursor
	callw fat_find_directory_component
	movb found_attribute, %al
	cmpb $0, path_component_final
	je fat_path_directory
	testb $FAT_ATTRIBUTE_DIRECTORY, %al
	jnz fatal_path
	movl found_cluster, %eax
	cmpl $2, %eax
	jb fatal_path
	cmpl fat_cluster_limit, %eax
	jae fatal_path
	movw %ax, file_first_cluster
	movl %eax, file_first_cluster32
	movl found_size, %eax
	testl %eax, %eax
	jz fatal_path
	movl %eax, file_size
	movb $0, file_cache_valid
	movb $0, fat_cache_valid
	retw

fat_path_directory:
	testb $FAT_ATTRIBUTE_DIRECTORY, %al
	jz fatal_path
	movl found_cluster, %eax
	cmpl $2, %eax
	jb fatal_path
	cmpl fat_cluster_limit, %eax
	jae fatal_path
	movl %eax, directory_cluster
	movb $0, directory_is_root
	jmp fat_path_component

fat_find_directory_component:
	pushw %es
	movw %ds, %ax
	movw %ax, %es
	movw $directory_state, %di
	xorl %eax, %eax
	movw $ZBL_BIOS_FAT_DIRECTORY_STATE_SIZE / 4, %cx
	rep stosl
	popw %es
	cmpb $0, directory_is_root
	je fat_scan_cluster_directory
	cmpb $FAT_TYPE_32, fat_type
	je fat_scan_root32
	movl root_lba, %eax
	movl %eax, scan_lba
	movl root_sectors, %eax
	movl %eax, scan_sectors

fat_scan_fixed_sector:
	cmpl $0, scan_sectors
	je fatal_path
	movl scan_lba, %eax
	callw fat_scan_one_sector
	cmpl $-2, %eax
	je fatal_path
	cmpl $-1, %eax
	jne fat_scan_found
	incl scan_lba
	decl scan_sectors
	jmp fat_scan_fixed_sector

fat_scan_root32:
	movl root_cluster32, %eax
	movl %eax, directory_cluster

fat_scan_cluster_directory:
	movl fat_cluster_count, %eax
	movl %eax, scan_clusters

fat_scan_cluster:
	cmpl $0, scan_clusters
	je fatal_path
	decl scan_clusters
	movl directory_cluster, %eax
	cmpl $2, %eax
	jb fatal_path
	cmpl fat_cluster_limit, %eax
	jae fatal_path
	subl $2, %eax
	movzbl fat_spc, %ecx
	mull %ecx
	testl %edx, %edx
	jnz fatal_path
	addl data_lba, %eax
	jc fatal_path
	movl %eax, scan_lba
	movzbl fat_spc, %eax
	movl %eax, scan_sectors
	addl scan_lba, %eax
	jc fatal_path
	cmpl fat_volume_end_lba, %eax
	ja fatal_path

fat_scan_cluster_sector:
	cmpl $0, scan_sectors
	je fat_scan_next_cluster
	movl scan_lba, %eax
	callw fat_scan_one_sector
	cmpl $-2, %eax
	je fatal_path
	cmpl $-1, %eax
	jne fat_scan_found
	incl scan_lba
	decl scan_sectors
	jmp fat_scan_cluster_sector

fat_scan_next_cluster:
	movl directory_cluster, %eax
	cmpb $FAT_TYPE_32, fat_type
	je 1f
	callw fat16_next_cluster
	movzwl %ax, %eax
	cmpl $0xfff8, %eax
	jae fatal_path
	jmp 2f
1:	callw fat32_next_cluster
	cmpl $0x0ffffff8, %eax
	jae fatal_path
2:	cmpl $2, %eax
	jb fatal_path
	cmpl fat_cluster_limit, %eax
	jae fatal_path
	movl %eax, directory_cluster
	jmp fat_scan_cluster

	/* Return entry offset, -1 for no match, or -2 for directory end. */
fat_scan_one_sector:
	callw fat_read_one
	xorw %bx, %bx
	movw $directory_sector, %di
	movw $512 / 4, %cx
1:	movl %es:(%bx), %eax
	movl %eax, (%di)
	addw $4, %bx
	addw $4, %di
	loop 1b
	.code16gcc
	movzwl path_component_length, %eax
	pushl %eax
	movzwl path_component, %eax
	pushl %eax

	/* LLVM IAS does not apply .code16gcc to immediate pushes. */
	.byte 0x66, 0x68
	.long 512
	movl $directory_sector, %eax
	pushl %eax
	movl $directory_state, %eax
	pushl %eax
	calll zbl_bios_fat_directory_search
	addl $20, %esp
	.code16
	retw

fat_scan_found:
	movw %ax, %bx
	addw $directory_sector, %bx
	movb 11(%bx), %al
	movb %al, found_attribute
	movzwl 26(%bx), %eax
	cmpb $FAT_TYPE_32, fat_type
	jne 1f
	movzwl 20(%bx), %edx
	shll $16, %edx
	orl %edx, %eax
	andl $0x0fffffff, %eax
1:	movl %eax, found_cluster
	movl 28(%bx), %eax
	movl %eax, found_size
	retw

load_kern_configuration:
	cmpb $0, boot_uuid_valid
	je fatal_config
	callw format_boot_uuid
	movb $0, path_role
	movw $kern_config_path, %si
	callw fat_find_path
	movl file_size, %eax
	cmpl $ZBL_KERN_CONFIG_FILE_MAX, %eax
	ja fatal_config
	movl %eax, config_size
	movl $0, config_read_sector
	movw $0, config_copy_offset
1:	movzwl config_copy_offset, %edx
	cmpl config_size, %edx
	jae 3f
	movl config_read_sector, %eax
	callw fat16_read_file_sector
	xorw %bx, %bx
	movw config_copy_offset, %di
	addw $config_source, %di
	movw $512 / 4, %cx
2:	movl %es:(%bx), %eax
	movl %eax, (%di)
	addw $4, %bx
	addw $4, %di
	loop 2b
	incl config_read_sector
	addw $512, config_copy_offset
	jmp 1b
3:
	.code16gcc
	/* LLVM IAS does not apply .code16gcc to immediate pushes. */
	/* The failing-line pointer is NULL: the BIOS loader has no use for the line. */
	.byte 0x66, 0x68
	.long 0
	.byte 0x66, 0x68
	.long 10
	movl $boot_uuid_text, %eax
	pushl %eax
	pushl config_size
	movl $config_source, %eax
	pushl %eax
	movl $bios_configuration, %eax
	pushl %eax
	calll zbl_uefi_kern_config_parse
	addl $24, %esp
	.code16
	testl %eax, %eax
	jnz fatal_config
	pushw %es
	movw %ds, %ax
	movw %ax, %es
	movw $bios_configuration + \
		ZBL_KERN_CONFIG_PARAMETER_RECORD_OFFSET, %si
	movw $long_handoff + ZBL6_HANDOFF_V5_BIOS_PARAMETERS_OFFSET, %di
	movw $KERN_BOOT_PARAMETER_RECORD_SIZE / 4, %cx
	rep movsl
	popw %es
	movw $msg_config, %si
	callw puts
	movw $boot_uuid_text, %si
	callw puts
	movw $msg_config_kernel, %si
	callw puts
	movw $bios_configuration, %si
	callw puts
	movw $msg_config_parameters, %si
	callw puts
	movw $bios_configuration + \
		ZBL_KERN_CONFIG_PARAMETER_RECORD_OFFSET + \
	    KERN_BOOT_PARAMETER_RECORD_TEXT_OFFSET, %si
	callw puts
	movb $0x0a, %al /* '\n' */
	callw putc
	retw

format_boot_uuid:
	movl boot_volume_serial, %ebx
	movw $boot_uuid_text, %di
	movw $8, %cx
1:	roll $4, %ebx
	movb %bl, %al
	andb $0x0f, %al
	cmpb $10, %al
	jb 2f
	addb $0x41 - 10, %al /* 'A' */
	jmp 3f
2:	addb $0x30, %al /* '0' */
3:	movb %al, (%di)
	incw %di
	cmpw $5, %cx
	jne 4f
	movb $0x2d, (%di) /* '-' */
	incw %di
4:	loop 1b
	movb $0, (%di)
	retw

/* EAX=file-relative sector; returns it in ES:0000. */
fat16_read_file_sector:
	movl file_size, %edx
	addl $511, %edx
	jc fatal_fat_chain
	shrl $9, %edx
	cmpl %edx, %eax
	jae fatal_fat_chain
	cmpb $FAT_TYPE_32, fat_type
	je fat32_read_file_sector
	movl %eax, desired_sector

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
	callw fat16_next_cluster
	movzwl %ax, %eax
	cmpl fat_cluster_limit, %eax
	jae fatal_fat_chain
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
	callw fat16_next_cluster
	movzwl %ax, %edx
	cmpl fat_cluster_limit, %edx
	jae fatal_fat_chain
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
	subl $2, %eax
	movzbl fat_spc, %ecx
	mull %ecx
	addl data_lba, %eax
	jc fatal_fat_chain
	movzbl cached_sector_in_cluster, %edx
	addl %edx, %eax
	jc fatal_fat_chain
	cmpl fat_volume_end_lba, %eax
	jae fatal_fat_chain
	callw fat_read_one
	movl requested_sector, %eax
	cmpl desired_sector, %eax
	jae fat_file_read_done
	incl %eax
	jmp fat_file_next_request

fat_file_read_done:
	retw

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
	callw fat32_next_cluster
	cmpl $0x0ffffff8, %eax
	jae fatal_fat_chain
	cmpl $2, %eax
	jb fatal_fat_chain
	cmpl fat_cluster_limit, %eax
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
	callw fat32_next_cluster
	cmpl $0x0ffffff8, %eax
	jae fatal_fat_chain
	cmpl $2, %eax
	jb fatal_fat_chain
	cmpl fat_cluster_limit, %eax
	jae fatal_fat_chain
	decl cluster_steps
	jmp fat32_file_walk

fat32_file_cluster_ready:
	cmpl $2, %eax
	jb fatal_fat_chain
	cmpl fat_cluster_limit, %eax
	jae fatal_fat_chain
	movl %eax, cached_cluster32
	movl sector_in_cluster, %edx
	movb %dl, cached_sector_in_cluster
	movl desired_sector, %edx
	movl %edx, cached_file_sector
	movb $1, file_cache_valid

fat32_file_cluster_cached:
	subl $2, %eax
	movzbl fat_spc, %ecx
	mull %ecx
	testl %edx, %edx
	jnz fatal_fat_chain
	addl data_lba, %eax
	jc fatal_fat_chain
	addl sector_in_cluster, %eax
	jc fatal_fat_chain
	cmpl fat_volume_end_lba, %eax
	jae fatal_fat_chain
	callw fat_read_one
	movl desired_sector, %eax
	retw

fat32_next_cluster:
	pushl %ebx
	pushl %edx
	cmpl $2, %eax
	jb fatal_fat_chain
	cmpl fat_cluster_limit, %eax
	jae fatal_fat_chain
	movl %eax, %edx
	shll $2, %eax
	movl %eax, %ebx
	andl $511, %ebx
	movw %bx, fat_offset32
	shrl $9, %eax
	addl fat_lba, %eax
	jc fatal_fat_chain
	cmpl fat_end_lba, %eax
	jae fatal_fat_chain
	callw fat_read_one
	movzwl fat_offset32, %ebx
	movl %es:(%bx), %eax
	andl $0x0fffffff, %eax
	popl %edx
	popl %ebx
	retw

/* AX=current cluster, AX=next cluster. */
fat16_next_cluster:
	movb %al, fat_cluster_odd
	andb $1, fat_cluster_odd
	movzwl %ax, %eax
	cmpl $2, %eax
	jb fatal_fat_chain
	cmpl fat_cluster_limit, %eax
	jae fatal_fat_chain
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
	addl fat_lba, %eax
	jc fatal_fat_chain
	cmpl fat_end_lba, %eax
	jae fatal_fat_chain
	cmpb $0, fat_cache_valid
	je fat_cache_fill
	cmpl fat_cache_lba, %eax
	je fat_cache_ready

fat_cache_fill:
	movl %eax, fat_cache_lba
	callw fat_read_one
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
	cmpb $FAT_TYPE_12, fat_type
	jne fat_cache_mark_valid
	movl fat_cache_lba, %eax
	incl %eax
	cmpl fat_end_lba, %eax
	jae fatal_fat_chain
	callw fat_read_one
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

fat_cache_mark_valid:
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
	retw

/* ------------------------------------------------------------------ */

fat_read_one:
	cmpl partition_lba, %eax
	jb fatal_fat_chain
	cmpl fat_volume_end_lba, %eax
	jae fatal_fat_chain
	jmp disk_read_one

disk_read_one:
	movl %eax, dap_lba
	movl $0, dap_lba + 4
	movw $0, dap_offset
	movw $ZBL_BOUNCE_SEG, dap_segment
	movb $3, disk_retry
1:	movw $dap, %si
	movb $0x42, %ah
	movb boot_drive, %dl
	int $0x13
	jnc 2f
	xorb %ah, %ah
	int $0x13
	decb disk_retry
	jnz 1b
	jmp fatal_disk
2:	movw $ZBL_BOUNCE_SEG, %ax
	movw %ax, %es
	retw

/*
 * Preserve the BIOS 8x16 ASCII font before entering protected mode.  The
 * kernel copies this low-memory handoff during its earliest BSP setup.
 */
.set VGA_FONT_HANDOFF, 0x7000
.set VGA_FONT_MAGIC, 0x3854465a        /* "ZFT8" */
sample_vga_font:
	pushw %ax
	pushw %bx
	pushw %cx
	pushw %dx
	pushw %si
	pushw %di
	pushw %bp
	pushw %ds
	pushw %es
	xorw %ax, %ax
	movw %ax, %es
	movl $0, %es:VGA_FONT_HANDOFF
	movw $0x1130, %ax
	movb $0x06, %bh                    /* ROM 8x16 font */
	int $0x10
	cmpw $16, %cx
	jne 1f
	movw %es, %ax
	movw %ax, %ds
	movw %bp, %si
	xorw %ax, %ax
	movw %ax, %es
	movw $VGA_FONT_HANDOFF + 16, %di
	movw $128 * 16, %cx
	rep movsb
	movl $VGA_FONT_MAGIC, %es:VGA_FONT_HANDOFF
	movw $1, %es:VGA_FONT_HANDOFF + 4
	movw $16, %es:VGA_FONT_HANDOFF + 6
	movw $128, %es:VGA_FONT_HANDOFF + 8
1:	popw %es
	popw %ds
	popw %bp
	popw %di
	popw %si
	popw %dx
	popw %cx
	popw %bx
	popw %ax
	retw

#include "bootloader/pcat/vbe.inc"

/*
 * The boot logo: the file zedbsd.cfg names with
 * logo=PATH, a binary PPM on the boot FAT, drawn on the VBE framebuffer the
 * way the UEFI loader draws it (the screen in the first pixel's colour, the
 * logo in the middle).  Sectors are read one at a time and decoded in C
 * (bootloader/bios/logo.c); the writes it gives are stored through GS.  A
 * missing or bad logo, or a broken chain in its file, only ends the drawing:
 * fatal_path and fatal_fat_chain come back to bios_logo_abort while
 * path_role is 2.
 */
bios_draw_logo:
	testw $0x0008, long_handoff + ZBL6_HANDOFF_FLAGS_OFFSET
	jnz 1f
	retw
1:	pushal
	pushw %es
	movw %sp, bios_logo_sp

	/* The logo's path among the parameters. */
	.code16gcc
	/* LLVM IAS does not apply .code16gcc to immediate pushes. */
	.byte 0x66, 0x68
	.long ZBL_LOGO_PATH_MAX + 1
	movl $bios_logo_path, %eax
	pushl %eax
	movzwl bios_configuration + ZBL_KERN_CONFIG_PARAMETER_RECORD_OFFSET + KERN_BOOT_PARAMETER_RECORD_LENGTH_OFFSET, %eax
	pushl %eax
	movl $bios_configuration + ZBL_KERN_CONFIG_PARAMETER_RECORD_OFFSET + KERN_BOOT_PARAMETER_RECORD_TEXT_OFFSET, %eax
	pushl %eax
	calll zbl_logo_path
	addl $16, %esp
	.code16
	cmpl $1, %eax
	jne bios_logo_abort

	/* The file, not fatally. */
	movb $2, path_role
	movw $bios_logo_path, %si
	callw fat_find_path
	movl file_size, %eax
	addl $511, %eax
	shrl $9, %eax
	movl %eax, bios_logo_sectors
	movl $0, bios_logo_sector

	/* The decoder, for the mode VBE set. */
	.code16gcc
	pushl vbe_best_format
	pushl vbe_best_stride
	movzwl vbe_best_height, %eax
	pushl %eax
	movzwl vbe_best_width, %eax
	pushl %eax
	movl $bios_logo_state, %eax
	pushl %eax
	calll zbl_bios_logo_begin
	addl $20, %esp
	.code16

bios_logo_next_sector:
	movl bios_logo_sector, %eax
	cmpl bios_logo_sectors, %eax
	jae bios_logo_abort
	callw fat16_read_file_sector
	xorw %bx, %bx
	movw $bios_logo_sector_bytes, %di
	movw $512 / 4, %cx
1:	movl %es:(%bx), %eax
	movl %eax, (%di)
	addw $4, %bx
	addw $4, %di
	loop 1b

	/* The bytes of this sector that are the file's. */
	movl bios_logo_sector, %eax
	shll $9, %eax
	movl file_size, %edx
	subl %eax, %edx
	cmpl $512, %edx
	jbe 2f
	movl $512, %edx
2:	incl bios_logo_sector
	.code16gcc
	pushl %edx
	movl $bios_logo_sector_bytes, %eax
	pushl %eax
	movl $bios_logo_state, %eax
	pushl %eax
	calll zbl_bios_logo_feed
	addl $12, %esp
	.code16
	movl %eax, bios_logo_result
	cmpl $-1, %eax
	je bios_logo_abort

	/* GS reaches the framebuffer (a BIOS call may have reloaded it). */
	callw unreal_gs

	/* The background over the whole screen, once. */
	cmpl $0, bios_logo_state + ZBL_BIOS_LOGO_FILL_NOW
	je 4f
	movl $0, bios_logo_state + ZBL_BIOS_LOGO_FILL_NOW
	movl vbe_best_base, %edi
	movl vbe_best_size, %ecx
	shrl $2, %ecx
	movl bios_logo_state + ZBL_BIOS_LOGO_BACKGROUND, %eax
3:	movl %eax, %gs:(%edi)
	addl $4, %edi
	decl %ecx
	jnz 3b

	/* The writes of this sector. */
4:	movl bios_logo_state + ZBL_BIOS_LOGO_COUNT, %ecx
	xorw %si, %si
5:	testl %ecx, %ecx
	jz 6f
	movl bios_logo_state + ZBL_BIOS_LOGO_OFFSETS(%si), %edi
	addl vbe_best_base, %edi
	movl bios_logo_state + ZBL_BIOS_LOGO_PIXELS(%si), %eax
	movl %eax, %gs:(%edi)
	addw $4, %si
	decl %ecx
	jmp 5b

	/* The next sector, until the logo is complete. */
6:	cmpl $1, bios_logo_result
	jne bios_logo_next_sector

bios_logo_abort:
	movw bios_logo_sp, %sp
	movb $1, path_role
	popw %es
	popal
	retw

/* Give GS a flat hidden descriptor while returning to real mode. */
unreal_gs:
	cli
	lgdt gdt_pointer
	movl %cr0, %eax
	orl $1, %eax
	movl %eax, %cr0
	movw $0x10, %ax
	movw %ax, %gs
	movl %cr0, %eax
	andl $0xfffffffe, %eax
	movl %eax, %cr0
	sti
	retw

/* ------------------------------------------------------------------ */

enter_protected_mode:
	movl $7, mbi_flags
	movl $640, mbi_mem_lower
	movzbl boot_drive, %eax
	shll $24, %eax
	movzbl partition_index, %edx
	decl %edx
	shll $16, %edx
	orl %edx, %eax
	orl $0x0000ffff, %eax
	movl %eax, mbi_boot_device
	movw $msg_go, %si
	callw puts
	cli
	lgdt gdt_pointer
	movl %cr0, %eax
	orl $1, %eax
	movl %eax, %cr0
	.byte 0x66, 0xea
	.long 0x10000 + protected_entry
	.word 0x08

/* Collects complete 20/24-byte E820 records before leaving BIOS services. */
collect_e820:
	pushw %es
	pushw %ds
	popw %es
	xorl %ebx, %ebx
	movl $0, e820_count
	movl $0, e820_count + 4
.Le820_next:
	cmpl $ZBL6_MAX_MEMORY_RANGES, e820_count
	jae fatal_memory
	movl e820_count, %eax
	imull $24, %eax, %edi
	addl $e820_raw, %edi
	movl $1, 20(%edi)
	movl $0xe820, %eax
	movl $0x534d4150, %edx
	movl $24, %ecx
	pushw %ds
	pushw %es
	int $0x15
	popw %es
	popw %ds
	setc e820_carry
.code16gcc
	pushl %ebx
	pushl %ecx
	pushl %eax
	movzbl e820_carry, %eax
	pushl %eax
	movl $ZBL6_MAX_MEMORY_RANGES, %eax
	pushl %eax
	movl $e820_raw, %eax
	pushl %eax
	movl $e820_count, %eax
	pushl %eax
	calll zbl_bios_e820_accept
	addl $28, %esp
.code16
	testl %eax, %eax
	jz .Le820_next
	cmpl $1, %eax
	je .Le820_complete
	cmpl $2, %eax
	jne fatal_memory
	/* Only an unavailable first call retains the explicit legacy form. */
	movw $msg_e820_legacy, %si
	callw puts
	popw %es
	retw
.Le820_complete:

	/* C receives offsets in the loader's DS, using its 32-bit call ABI. */
.code16gcc
	movl $long_memory + ZBL6_MEMORY_COUNT_OFFSET, %eax
	pushl %eax
	movl $ZBL6_MAX_MEMORY_RANGES, %eax
	pushl %eax
	movl $e820_ranges, %eax
	pushl %eax
	pushl e820_count
	movl $e820_raw, %eax
	pushl %eax
	calll zbl_bios_normalize_memory_map
	addl $20, %esp

.code16
	testl %eax, %eax
	jnz fatal_memory
	/* Derives the exact loaded extent from validated ELF64 load records. */
	movl $ph_table, %esi
	movzwl ph_load_count, %ecx
	movl $0xffffffff, %ebx
	xorl %edx, %edx
.Le820_kernel:
	movl 4(%esi), %eax
	cmpl %ebx, %eax
	jae 1f
	movl %eax, %ebx
1:	addl 12(%esi), %eax
	jc fatal_memory
	cmpl %edx, %eax
	jbe 2f
	movl %eax, %edx
2:	addl $PH_RECORD_SIZE, %esi
	loop .Le820_kernel
	movl %ebx, long_memory + ZBL6_MEMORY_KERNEL_START_OFFSET
	movl %edx, long_memory + ZBL6_MEMORY_KERNEL_END_OFFSET
	movl %ebx, e820_allocations
	addl $4095, %edx
	jc fatal_memory
	andl $0xfffff000, %edx
	subl %ebx, %edx
	movl %edx, e820_allocations + 8
	movw $ZBL6_HANDOFF_V6_VERSION, long_handoff + ZBL6_HANDOFF_VERSION_OFFSET
	movw $ZBL6_HANDOFF_V6_BIOS_SIZE, long_handoff + ZBL6_HANDOFF_SIZE_OFFSET
	orw $ZBL6_HANDOFF_FLAG_MEMORY_MAP | ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS, long_handoff + ZBL6_HANDOFF_FLAGS_OFFSET
	movw $msg_e820_ok, %si
	callw puts
	popw %es
	retw

/*
 * Build a one-GiB identity map and the usual ffffffff80000000 window.
 */
enter_long_mode:
	movl $0x80000000, %eax
	cpuid
	cmpl $0x80000001, %eax
	jb fatal_elf64
	movl $0x80000001, %eax
	cpuid
	andl $0x20100000, %edx
	cmpl $0x20100000, %edx
	jne fatal_elf64
	callw vbe_setup_framebuffer
	callw bios_draw_logo
	movw $msg_go, %si
	callw puts
	cmpb $0, boot_uuid_valid
	je 1f
	orw $0x0010, long_handoff + ZBL6_HANDOFF_FLAGS_OFFSET
	movl boot_volume_serial, %eax
	movl %eax, long_handoff + ZBL6_HANDOFF_BOOT_SERIAL_OFFSET
1:
	movb boot_drive, %al
	movb %al, long_handoff + ZBL6_HANDOFF_BOOT_DRIVE_OFFSET
	movb partition_index, %al
	movb %al, long_handoff + ZBL6_HANDOFF_PARTITION_OFFSET
	movl mbi_mem_lower, %eax
	movl %eax, long_handoff + ZBL6_HANDOFF_MEM_LOWER_OFFSET
	movl mbi_mem_upper, %eax
	movl %eax, long_handoff + ZBL6_HANDOFF_MEM_UPPER_OFFSET
	callw collect_e820
	callw unreal_gs
	movl $0x00050000, %edi
	movl $0x6000 / 4, %ecx
	xorl %eax, %eax
1:	movl %eax, %gs:(%edi)
	addl $4, %edi
	loop 1b
	movl $0x00050000, %edi
	movl $0x00051003, %gs:(%edi)
	movl $0, %gs:4(%edi)
	movl $0x00050000 + 511 * 8, %edi
	movl $0x00053003, %gs:(%edi)
	movl $0, %gs:4(%edi)
	movl $0x00051000, %edi
	movl $0x00052003, %gs:(%edi)
	movl $0x00053000 + 510 * 8, %edi
	movl $0x00054003, %gs:(%edi)
	movl $0x00052000, %edi
	movl $0x00000083, %ebx
	movl $512, %ecx
2:	movl %ebx, %gs:(%edi)
	movl $0, %gs:4(%edi)
	addl $0x00200000, %ebx
	addl $8, %edi
	loop 2b
	movl $0x00054000, %edi
	movl $0x00000083, %ebx
	movl $512, %ecx
3:	movl %ebx, %gs:(%edi)
	movl $0, %gs:4(%edi)
	addl $0x00200000, %ebx
	addl $8, %edi
	loop 3b
	callw vbe_map_framebuffer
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

/*
 * 32-bit entry point
 */
.code32
protected_entry:
	/* The operand-size prefix before each segment load is kept as is. */
	movw $0x10, %ax
	.byte 0x66
	movw %ax, %ds
	.byte 0x66
	movw %ax, %es
	.byte 0x66
	movw %ax, %fs
	.byte 0x66
	movw %ax, %gs
	.byte 0x66
	movw %ax, %ss
	movl $0x0009f000, %esp
	cld
	movl $0x2badb002, %eax
	movl $mbi, %ebx
	addl $0x10000, %ebx
	jmp *0x10000 + elf_entry_low

/*
 * 64-bit entry point
 */
.code64
long_entry:
	/* The operand-size prefix before each segment load is kept as is. */
	movw $0x10, %ax
	.byte 0x66
	movw %ax, %ds
	.byte 0x66
	movw %ax, %es
	.byte 0x66
	movw %ax, %ss
	movq $0x000000000009f000, %rsp
	xorq %rbp, %rbp
	cld
	/*
	 * Clear every ELF64 p_memsz - p_filesz range through the native
	 * identity map.  Do not depend on unreal-mode segment cache state.
	 */
	movl $ph_load_count, %ebx
	addl $0x10000, %ebx
	movzwl (%rbx), %r8d
	movl $ph_table, %ebx
	addl $0x10000, %ebx
.Lzero64_next:
	testl %r8d, %r8d
	jz .Lzero64_done
	movl 12(%rbx), %ecx
	subl 8(%rbx), %ecx
	movl 4(%rbx), %edi
	addl 8(%rbx), %edi
	xorl %eax, %eax
	rep stosb
	addl $PH_RECORD_SIZE, %ebx
	decl %r8d
	jmp .Lzero64_next
.Lzero64_done:
	movl $long_handoff, %edi
	addl $0x10000, %edi
	movl $elf_entry_low, %ebx
	addl $0x10000, %ebx
	movl (%rbx), %eax
	movl 4(%rbx), %edx
	shlq $32, %rdx
	orq %rdx, %rax
	jmp *%rax

/*
 * Console output
 */
.code16
puts:
	lodsb
	testb %al, %al
	jz 1f
	callw putc
	jmp puts
1:	retw

putc:
	retw

/*
 * Fatal
 */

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
	cmpb $2, path_role
	je bios_logo_abort
	movb $0x4b, %al /* 'K' */
	jmp fatal

fatal_path:
	cmpb $2, path_role
	je bios_logo_abort
	cmpb $0, path_role
	je fatal_config
	movb $0x56, %al /* 'V' */
	jmp fatal

fatal_config:
	movb $0x43, %al /* 'C' */
	jmp fatal

fatal_elf:
	movb $0x45, %al /* 'E' */
	jmp fatal

fatal_elf64:
	movb $0x36, %al /* '6' */
	jmp fatal

fatal_memory:
	movb $0x52, %al /* 'R' */
	jmp fatal

fatal_disk:
	movb $0x44, %al /* 'D' */

fatal:
	pushw %ax
	movw $msg_error, %si
	callw puts
	popw %ax
	callw putc
	movb $0x0a, %al /* '\n' */
	callw putc
	cli
1:	hlt
	jmp 1b

/*
 * Messages
 */
msg_e820_ok:		.asciz "E820 v6 complete\n"
msg_e820_legacy:	.asciz "E820 unavailable: legacy memory fallback\n"
msg_start:		.asciz "S4 "
msg_mbr:		.asciz "MB "
msg_partition:		.asciz "P1 "
msg_kernel:		.asciz "KF "
msg_config:		.asciz "CF UUID="
msg_config_kernel:	.asciz " KERNEL="
msg_config_parameters:	.asciz " PARAMS="
msg_elf32:		.asciz "E3 "
msg_elf64:		.asciz "E6 "
msg_loaded:		.asciz "LD "
msg_go:			.asciz "GO\n"
msg_error:		.asciz "ERR "
kern_config_path:	.asciz "zedbsd.cfg"
boot_uuid_text:		.space 10

/*
 * GDT
 */
.balign 8
gdt:
	.quad 0
	.quad 0x00cf9a000000ffff
	.quad 0x00cf92000000ffff
	.quad 0x00af9a000000ffff
gdt_end:
gdt_pointer:
	.word gdt_end - gdt - 1
	.long 0x10000 + gdt

/*
 * Working area
 */

.balign 4
dap:			.byte 0x10, 0
			.word 1
dap_offset:		.word 0
dap_segment:		.word 0
dap_lba:		.quad 0
ph_table:		.space PH_RECORD_SIZE * 8
boot_drive:		.byte 0
partition_index:  	.byte 0
elf_class:        	.byte 0
elf_entry_executable:	.byte 0
fat_spc:		.byte 0
fat_type:		.byte FAT_TYPE_16
fat_cluster_odd:	.byte 0
dir_sector:		.byte 0
disk_retry:		.byte 0
file_cache_valid:	.byte 0
fat_cache_valid:	.byte 0
boot_uuid_valid:	.byte 0
path_role:		.byte 0
directory_is_root:	.byte 0
path_component_final:	.byte 0
found_attribute:	.byte 0

.balign 2
cached_cluster:			.word 0
cached_sector_in_cluster:	.byte 0

.balign 2
file_first_cluster:	.word 0
fat_offset:		.word 0
fat_offset32:		.word 0
ph_load_count:		.word 0
ph_cursor:		.word 0
ph_remaining:		.word 0
path_cursor:		.word 0
path_component:		.word 0
path_component_length:	.word 0
config_copy_offset:	.word 0

.balign 4
partition_lba:		.long 0
partition_end_lba:	.long 0
root_cluster32:		.long 0
dir_cluster32:		.long 0
file_first_cluster32:	.long 0
cached_cluster32:	.long 0
partition_blocks:	.long 0
fat_total_sectors:	.long 0
fat_volume_end_lba:	.long 0
boot_volume_serial:	.long 0
fat_lba:		.long 0
fat_end_lba:		.long 0
fat_sectors:		.long 0
fat_cluster_count:	.long 0
fat_cluster_limit:	.long 0
root_lba:		.long 0
root_sectors:		.long 0
root_entries:		.long 0
data_lba:		.long 0
scan_lba:		.long 0
scan_entries:		.long 0
scan_sectors:		.long 0
scan_clusters:		.long 0
directory_cluster:	.long 0
found_cluster:		.long 0
found_size:		.long 0
file_size:		.long 0
config_size:		.long 0
config_read_sector:	.long 0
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

.balign 8
mbi:
mbi_flags:
	.long 7
mbi_mem_lower:
	.long 640
mbi_mem_upper:
	.long 0
mbi_boot_device:
	.long 0
mbi_cmdline:
	.long 0x10000 + long_handoff + \
	    ZBL6_HANDOFF_V5_BIOS_PARAMETERS_OFFSET + \
	    KERN_BOOT_PARAMETER_RECORD_TEXT_OFFSET
long_handoff:
	.long ZBL6_HANDOFF_MAGIC
	.word ZBL6_HANDOFF_V5_VERSION
	.word ZBL6_HANDOFF_V5_BIOS_SIZE
	.byte 0	/* boot drive, populated at runtime */
	.byte 0	/* partition index, populated at runtime */
	.word ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS
	.long 0	/* conventional memory, KiB */
	.long 0	/* extended memory, KiB */
	.long 0
	.space ZBL6_HANDOFF_FB_SIZE - ZBL6_HANDOFF_SIZE
	.space KERN_BOOT_PARAMETER_RECORD_SIZE
long_memory:
	.long ZBL6_MEMORY_SOURCE_BIOS_E820, ZBL6_MEMORY_MAP_COMPLETE
	.long 0, ZBL6_MEMORY_RANGE_V6_SIZE
	.long 0x10000 + e820_ranges, 0
	.long 4, ZBL6_BOOT_ALLOCATION_SIZE
	.long 0x10000 + e820_allocations, 0
	.quad 0x50000, 0, 0

.balign 8
e820_allocations:
	.quad 0, 0
	.long ZBL6_BOOT_OWNER_KERNEL, ZBL6_BOOT_KEEP
	.quad 0x10000, 0x10000
	.long ZBL6_BOOT_OWNER_LOADER, ZBL6_BOOT_AFTER_INIT
	.quad 0x50000, 0x6000
	.long ZBL6_BOOT_OWNER_BOOTSTRAP, ZBL6_BOOT_AFTER_INIT
	.quad 0x9d000, 0x2000
	.long ZBL6_BOOT_OWNER_STACK, ZBL6_BOOT_AFTER_INIT
e820_count:	.long 0, 0
e820_carry:	.byte 0

.balign 8
e820_raw:		.space ZBL6_MAX_MEMORY_RANGES * 24
e820_ranges:		.space ZBL6_MAX_MEMORY_RANGES * ZBL6_MEMORY_RANGE_V6_SIZE

fat_cache:		.space 1024
directory_state:	.space ZBL_BIOS_FAT_DIRECTORY_STATE_SIZE
directory_sector:	.space 512

.balign 4
bios_logo_state:	.space ZBL_BIOS_LOGO_SIZE
bios_logo_sector_bytes:	.space 512
bios_logo_path:		.space ZBL_LOGO_PATH_MAX + 1

.balign 4
bios_logo_sectors:	.long 0
bios_logo_sector:	.long 0
bios_logo_result:	.long 0
bios_logo_sp:		.word 0

.balign 4
bios_configuration:
	.space ZBL_KERN_CONFIG_RESULT_SIZE
config_source:
	.space ZBL_KERN_CONFIG_FILE_MAX
