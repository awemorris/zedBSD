/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot loaders' read-only reader of a GUID partition table.
 *
 * It checks the protective MBR, takes the primary table, or a backup when the
 * primary cannot be used, and then hands out, one at a time and in the table's
 * order, the partitions whose type a FAT32 volume may have.  It is
 * freestanding: the caller supplies the block reads and the storage, and
 * nothing is allocated.
 *
 * A table is used only when every one of its used entries is good, as the
 * kernel's reader of the same table also asks, so that the loader does not
 * start a disk whose partitions the kernel then cannot see.
 *
 * The outcomes are those of the FAT32 reader, which the caller goes on with.
 */

#ifndef KERN_BOOTLOADER_COMMON_GPT_READ_H
#define KERN_BOOTLOADER_COMMON_GPT_READ_H

#include <stdint.h>

#include "bootloader/common/fat32-read.h"

/* The most partitions the kernel takes of one disk (PARTITION_MAX in include/kern/partition.h). */
#define ZBL_GPT_USED_MAX 16U

/* A used entry's extent and GUID, kept to compare the later ones with. */
struct zbl_gpt_used {
	uint64_t first;
	uint64_t last;
	uint8_t guid[16];
};

/*
 * A GPT that has been checked, and how far its table has been gone through.
 *
 * The caller owns it; the read function and its context must outlive it.
 * read() fills blocks blocks of 512 bytes from lba on into a buffer aligned to
 * 4 bytes and returns 0 on success.
 */
struct zbl_gpt {
	int (*read)(void *context, uint64_t lba, uint32_t blocks, void *buffer);
	void *context;
	uint64_t first_usable;
	uint64_t last_usable;
	uint64_t table_lba;
	uint64_t cached;			/* the block in words, 0 for none */
	uint32_t entry_count;
	uint32_t entry_bytes;
	uint32_t next;				/* the next entry to look at */
	uint32_t backup;			/* 1 when the backup is in use */
	uint32_t used_count;
	struct zbl_gpt_used used[ZBL_GPT_USED_MAX];	/* for the check of the entries only */
	uint32_t words[ZBL_FAT32_SECTOR_WORDS];
};

/* Whether block 0 says that the disk has a GPT: an entry of type 0xEE under the boot signature. */
int zbl_gpt_present(const uint8_t sector[512]);
/* sector is block 0 and must not be gpt->words. */
enum zbl_fat32_result zbl_gpt_open(struct zbl_gpt *gpt, const uint8_t sector[512], int (*read)(void *context, uint64_t lba, uint32_t blocks, void *buffer), void *context);
/* The next partition that may hold FAT32; ZBL_FAT32_NO_PARTITION after the last. */
enum zbl_fat32_result zbl_gpt_next_fat(struct zbl_gpt *gpt, uint32_t *first, uint32_t *blocks);

#endif
