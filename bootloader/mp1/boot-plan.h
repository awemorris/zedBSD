/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loading of the system by stage 2, without the machine: the caller gives
 * the block reads, the memory and a place to announce each file, so that the
 * same code runs on the SoC and on a host that tests it.
 */

#ifndef KERN_BOOTLOADER_MP1_BOOT_PLAN_H
#define KERN_BOOTLOADER_MP1_BOOT_PLAN_H

#include <stddef.h>
#include <stdint.h>

#include "bootloader/common/fat32-read.h"
#include "bootloader/common/gpt-read.h"
#include "bootloader/uefi/elf64.h"
#include "bootloader/uefi/zedbsd-config.h"

#include "fdt-fill.h"
#include "mp1.h"

/* The results of mp1_boot_load(). */
#define MP1_BOOT_OK			0
#define MP1_BOOT_FAILED			(-1)

/*
 * The names of the files the loader takes from the card.  The kernel's name is
 * the one the configuration file gives.
 */
#define MP1_CONFIG_PATH			"/zedbsd.cfg"
#define MP1_SBI_PATH			"/sbi.bin"
#define MP1_DEVICE_TREE_PATH		"/mp1.dtb"
#define MP1_RAMDISK_PATH		"/ramdisk.img"

/* The most partitions passed over whose reasons are kept for the report. */
#define MP1_BOOT_SKIPPED_MAX		4U

/*
 * Where the plan puts what it reads, and how it reads it.
 *
 * read() takes 512-byte blocks of the card and returns 0 on success, in the
 * shape the FAT32 reader wants.  memory() returns where bytes bytes of
 * physical memory at physical can be written, or NULL when there is no such
 * memory.  note() is told of each file of the system before it is read.
 * cpu_hz and peripheral_hz are the clock rates the SoC reports, which go into
 * the device tree when they are believed.
 */
struct mp1_boot_target {
	int (*read)(void *context, uint64_t lba, uint32_t blocks, void *buffer);
	void *read_context;
	void *(*memory)(void *context, uint64_t physical, uint64_t bytes);
	void *memory_context;
	void (*note)(void *context, const char *what, uint64_t bytes);
	void *note_context;
	uint32_t cpu_hz;
	uint32_t peripheral_hz;
};

/*
 * How the numbers of a failure are read, and so how its line is written: not
 * at all, as a line of the configuration file (number[0]), as a file of
 * number[0] bytes against a limit of number[1] bytes, or as a property of
 * number[0] bytes where number[1] bytes are needed.
 */
enum mp1_boot_detail {
	MP1_BOOT_DETAIL_NONE = 0,
	MP1_BOOT_DETAIL_LINE,
	MP1_BOOT_DETAIL_TOO_LARGE,
	MP1_BOOT_DETAIL_TOO_SMALL,
	MP1_BOOT_DETAIL_ROOM
};

/*
 * Why the load stopped, for the caller to report: the LED code, the thing that
 * is bad, the reason and the numbers that go with it.  what and how point at
 * constant strings or into the state, which the caller keeps until the report
 * is made.
 */
struct mp1_boot_failure {
	uint32_t led;
	const char *what;
	const char *how;
	enum mp1_boot_detail detail;
	uint64_t number[2];
};

/*
 * A partition of a GPT that was passed over: where it starts, and the LED
 * code, thing and reason of the failure that rejected it.
 */
struct mp1_boot_skipped {
	uint32_t first;
	uint32_t led;
	const char *what;
	const char *how;
};

/*
 * Everything one load keeps: the volume, the parsed configuration, the plan of
 * the kernel, the files found and the buffers they are read through.
 *
 * It is about 11 KiB, so the caller keeps it in bss rather than on the stack;
 * it needs no initialization, because mp1_boot_load() fills what it uses.
 *
 * backup_gpt, skipped_count and rates are for the report after the load:
 * whether the backup GPT was used, how many partitions were passed over, of
 * which skipped keeps the first ones, and, after a load that succeeded, what
 * became of the clock rates in the device tree.  skipped_count is 0 when a
 * partition was taken.
 */
struct mp1_boot_state {
	struct zbl_fat32_volume volume;
	struct zbl_uefi_kern_config config;
	struct zbl_elf64_plan plan;
	struct zbl_fat32_file config_file;
	struct zbl_fat32_file sbi;
	struct zbl_fat32_file device_tree;
	struct zbl_fat32_file kernel;
	struct zbl_fat32_file ramdisk;
	uint32_t has_ramdisk;
	char uuid[ZBL_FAT32_UUID_SIZE];
	char kernel_path[ZBL_KERN_CONFIG_KERNEL_PATH_STORAGE_SIZE + 1];
	uint32_t block[MP1_BLOCK_BYTES / 4U];	/* block 0, then the kernel's first block */
	uint8_t config_text[MP1_CONFIG_MAX_BYTES];
	struct zbl_gpt gpt;
	uint32_t backup_gpt;
	struct mp1_boot_skipped skipped[MP1_BOOT_SKIPPED_MAX];
	uint32_t skipped_count;
	struct mp1_fdt_rates rates;
};

/*
 * Loads the SBI firmware, the device tree, the kernel and the ramdisk from the
 * boot FAT32 partition of the card into the places of the memory map, and
 * fills the tree's command line, ramdisk range and clock rates.  The partition
 * is the first FAT32 one of an MBR, or of a GPT the first that holds the
 * configuration.
 * On MP1_BOOT_FAILED, failure says why.
 */
int mp1_boot_load(struct mp1_boot_state *state, const struct mp1_boot_target *target, struct mp1_boot_failure *failure);

#endif
