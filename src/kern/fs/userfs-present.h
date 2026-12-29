/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Presence bitmap tracking which 64 KiB units of a userfs backing file are
 * already populated.
 *
 * Every function is pure with respect to concurrency and allocation: callers
 * hold their own lock and allocate or free bitmap chunks outside this module.
 */

#ifndef KERN_FS_USERFS_PRESENT_H
#define KERN_FS_USERFS_PRESENT_H

#include <stddef.h>
#include <stdint.h>

#define USERFS_PRESENT_CHUNK_BYTES	4096U	/* 32768 units, 2 GiB of the file */
#define USERFS_PRESENT_CHUNKS		512U	/* 1 TiB */

/*
 * Tracks which USERFS_UNIT blocks of one backing file are already populated.
 *
 * When all is nonzero every byte up to size is present and chunks is ignored,
 * though previously given chunks remain attached until taken back at teardown.
 */
struct userfs_present {
	uint64_t size;		/* of the file, in bytes */
	uint64_t units;		/* how many are present */
	unsigned all;		/* every byte is present; the chunks are not looked at */
	uint32_t *chunks[USERFS_PRESENT_CHUNKS];	/* a bit for each unit; NULL when none of its units is present */
};

int userfs_present_init(struct userfs_present *present, uint64_t size, int all);
unsigned userfs_present_missing_chunk(const struct userfs_present *present, uint64_t offset, uint64_t end, unsigned from);
int userfs_present_give_chunk(struct userfs_present *present, unsigned index, uint32_t *zeroed);
uint32_t *userfs_present_take_chunk(struct userfs_present *present);
size_t userfs_present_ready(const struct userfs_present *present, uint64_t offset, size_t length);
int userfs_present_next_absent(const struct userfs_present *present, uint64_t offset, uint64_t end, uint64_t maximum, uint64_t *start, uint64_t *length);
int userfs_present_unit(const struct userfs_present *present, uint64_t offset);
void userfs_present_mark(struct userfs_present *present, uint64_t start, uint64_t end);
void userfs_present_all(struct userfs_present *present);

#endif
