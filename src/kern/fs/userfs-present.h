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

/*
 * Initializes present for a file of size bytes.
 *
 * Returns 0 on success (with all set when size is 0 or all is nonzero),
 * EINVAL when present is NULL, or EFBIG when all is 0 and size exceeds 1 TiB.
 * On failure all chunk slots are cleared to NULL, and the failed table must
 * not be passed to any function other than userfs_present_take_chunk().
 */
int userfs_present_init(struct userfs_present *present, uint64_t size, int all);

/*
 * Returns the first missing chunk index at or after from covering [offset, end),
 * or USERFS_PRESENT_CHUNKS when no chunks are needed.
 */
unsigned userfs_present_missing_chunk(const struct userfs_present *present, uint64_t offset, uint64_t end, unsigned from);

/*
 * Installs a caller-allocated zeroed chunk at index if the slot is empty.
 *
 * Returns 0 if ownership transferred to present, or 1 if the chunk was refused
 * (invalid arguments, all already set, or slot already populated) and must be
 * freed by the caller.
 */
int userfs_present_give_chunk(struct userfs_present *present, unsigned index, uint32_t *zeroed);

/*
 * Detaches and returns one installed chunk pointer for teardown cleanup, or
 * NULL once no chunks remain attached.
 */
uint32_t *userfs_present_take_chunk(struct userfs_present *present);

/*
 * Returns how many contiguous bytes starting at offset are ready for transfer.
 *
 * Bytes at or beyond present->size are treated as present.
 */
size_t userfs_present_ready(const struct userfs_present *present, uint64_t offset, size_t length);

/*
 * Finds the first contiguous run of absent units overlapping [offset, end).
 *
 * Returns 1 when an absent unit exists and stores a unit-aligned *start and a
 * *length ending on a unit boundary or at present->size.  The span is capped
 * at maximum bytes, except that at least one absent unit is always returned
 * even when maximum is smaller than one unit (or smaller than a partial tail
 * unit).  Returns 0 when no absent unit overlaps [offset, end).
 */
int userfs_present_next_absent(const struct userfs_present *present, uint64_t offset, uint64_t end, uint64_t maximum, uint64_t *start, uint64_t *length);

/* Reports 1 if the unit containing offset is present (or offset >= size), 0 otherwise. */
int userfs_present_unit(const struct userfs_present *present, uint64_t offset);

/*
 * Marks the units covering [start, end) as present.
 *
 * Caller preconditions: start is aligned to a USERFS_UNIT boundary, end is
 * aligned to a USERFS_UNIT boundary or equals present->size, and every chunk
 * covering [start, end) has already been installed with give_chunk().
 */
void userfs_present_mark(struct userfs_present *present, uint64_t start, uint64_t end);

/* Marks the entire file present without detaching already installed chunks. */
void userfs_present_all(struct userfs_present *present);

#endif
