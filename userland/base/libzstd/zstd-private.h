/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the parts of libzstd share: the output a frame keeps, the decoder of
 * one compressed block (block.c) and the frame's checksum (hash.c).
 */

#ifndef LIBZSTD_ZSTD_PRIVATE_H
#define LIBZSTD_ZSTD_PRIVATE_H

#include <stddef.h>
#include <stdint.h>

#include <zstd/zstd.h>

/* The most bytes a block may make, and the most a compressed block may take. */
#define ZSTD_BLOCK_MAX		((size_t)128U * 1024U)

/* What decoding of one compressed block keeps from block to block of a frame (block.c, the tables come with it). */
struct zstd_tables;

/*
 * The output of a frame: its last bytes, at least a window of them, in one
 * piece.  bytes holds size bytes, of which made are decoded output and given
 * of those have been handed to the caller.  total counts the frame's output
 * from its start, and window is how far back a match may reach.
 */
struct zstd_history {
	unsigned char *bytes;
	size_t size;
	size_t made;
	size_t given;
	uint64_t total;
	size_t window;
};

/* The running checksum (XXH64, seed 0) of a frame's output: four lanes, the length and the bytes not yet taken. */
struct zstd_hash {
	uint64_t lane[4];
	uint64_t total;
	unsigned char rest[32];
	unsigned held;
};

/* Decodes a compressed block whole: at most limit bytes are added at history->bytes + made (there is room), and made
 * moves past them.  0 or a ZSTD_ErrorCode. */
int zstd_block_decode(struct zstd_tables *tables, struct zstd_history *history, const unsigned char *block, size_t length, size_t limit);

/* Makes the tables of a decoder; NULL when there is no memory. */
struct zstd_tables *zstd_tables_new(void);

/* Forgets what the blocks left behind: a new frame begins. */
void zstd_tables_reset(struct zstd_tables *tables);

/* Frees the tables (NULL is nothing). */
void zstd_tables_free(struct zstd_tables *tables);

/* Starts a checksum. */
void zstd_hash_start(struct zstd_hash *hash);

/* Takes more bytes into a checksum. */
void zstd_hash_add(struct zstd_hash *hash, const unsigned char *bytes, size_t length);

/* Reports the checksum of the bytes taken so far. */
uint64_t zstd_hash_end(const struct zstd_hash *hash);

#endif
