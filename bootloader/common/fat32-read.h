/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot loaders' read-only FAT32 reader.
 *
 * It finds the first FAT32 partition of an MBR disk, finds a regular file
 * by its path and reads its bytes.  It is freestanding: the caller supplies
 * the block reads and the storage, and nothing is allocated.  The partitions
 * of a GPT disk are found by gpt-read.c, which reports in the same results.
 *
 * What it takes from the disk is checked against the volume's bounds before
 * it is used, so a damaged volume stops a read or ends it, and never makes
 * it run without end or read outside the partition.
 *
 * The chain of a file is checked only as far as it is read.  Whether the
 * chain ends where the file's size says it does is checked by the read that
 * reaches the file's last cluster, so until a file has been read to its end
 * the end of its chain has not been checked.
 */

#ifndef KERN_BOOTLOADER_COMMON_FAT32_READ_H
#define KERN_BOOTLOADER_COMMON_FAT32_READ_H

#include <stddef.h>
#include <stdint.h>

/* The size of one block, which is the only sector size the reader takes. */
#define ZBL_FAT32_SECTOR_SIZE 512U

/* The words one cached sector takes; words keep the sector aligned. */
#define ZBL_FAT32_SECTOR_WORDS (ZBL_FAT32_SECTOR_SIZE / 4U)

/* The most blocks the reader asks of one read. */
#define ZBL_FAT32_READ_BLOCKS_MAX 128U

/* The size of the text of a volume's serial, with its end mark. */
#define ZBL_FAT32_UUID_SIZE 10

/* The outcome of a reader call; every value but OK stops the read. */
enum zbl_fat32_result {
	ZBL_FAT32_OK = 0,
	ZBL_FAT32_INVALID_ARGUMENT,
	ZBL_FAT32_IO,
	ZBL_FAT32_BAD_MBR,
	ZBL_FAT32_NOT_FAT32,
	ZBL_FAT32_BAD_BPB,
	ZBL_FAT32_BAD_CHAIN,
	ZBL_FAT32_NOT_FOUND,
	ZBL_FAT32_WRONG_TYPE,
	ZBL_FAT32_OUT_OF_RANGE,
	ZBL_FAT32_BAD_GPT,
	ZBL_FAT32_NO_PARTITION
};

/*
 * A FAT32 volume the reader has checked.
 *
 * The caller owns it; it lives as long as files of the volume are read, and
 * the read function and its context must outlive it.  read() fills blocks
 * blocks of 512 bytes from lba on, at most ZBL_FAT32_READ_BLOCKS_MAX at a
 * time, and returns 0 on success.  The reader only gives it addresses inside
 * the partition and buffers aligned to 4 bytes.
 *
 * serial_marked is 1 when the boot sector carries the mark that says the
 * serial is one; without it the volume has no serial to name it by.
 *
 * The two sectors at the end cache the last FAT sector and the last other
 * sector read; a sector number of 0 means the cache holds nothing, since
 * sector 0 is the boot sector and is never cached.
 */
struct zbl_fat32_volume {
	int (*read)(void *context, uint64_t lba, uint32_t blocks, void *buffer);
	void *context;
	uint64_t first;
	uint32_t fat_start;
	uint32_t data_start;
	uint32_t sectors_per_cluster;
	uint32_t clusters;
	uint32_t root_cluster;
	uint32_t serial;
	uint32_t serial_marked;
	uint32_t fat_cached;
	uint32_t spare_cached;
	uint32_t fat_words[ZBL_FAT32_SECTOR_WORDS];
	uint32_t spare_words[ZBL_FAT32_SECTOR_WORDS];
};

/*
 * One regular file the reader found.
 *
 * Besides the file's first cluster and size it keeps where the last read
 * got to in the chain, so reading a file in order walks the chain once.
 */
struct zbl_fat32_file {
	uint32_t first_cluster;
	uint32_t size;
	uint32_t cluster;
	uint32_t cluster_index;
	uint32_t end_checked;
};

enum zbl_fat32_result zbl_mbr_find_fat32(const uint8_t sector[512], uint32_t *first, uint32_t *blocks);
/* first and blocks are the ones zbl_mbr_find_fat32() or zbl_gpt_next_fat() reports, so their sum fits 32 bits. */
enum zbl_fat32_result zbl_fat32_open(struct zbl_fat32_volume *volume, int (*read)(void *context, uint64_t lba, uint32_t blocks, void *buffer), void *context, uint32_t first, uint32_t blocks);
enum zbl_fat32_result zbl_fat32_uuid(const struct zbl_fat32_volume *volume, char text[ZBL_FAT32_UUID_SIZE]);
enum zbl_fat32_result zbl_fat32_lookup(struct zbl_fat32_volume *volume, const char *path, struct zbl_fat32_file *file);
enum zbl_fat32_result zbl_fat32_read(struct zbl_fat32_volume *volume, struct zbl_fat32_file *file, uint32_t offset, void *buffer, uint32_t bytes);
const char *zbl_fat32_result_name(enum zbl_fat32_result result);

#endif
