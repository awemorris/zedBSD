/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decoder of a compressed block.  It is not written yet: a frame that
 * holds one is refused.
 */

#include <stdlib.h>

#include "zstd-private.h"

/* What a compressed block leaves for the next; nothing while the decoder is not written. */
struct zstd_tables {
	unsigned char unused;
};

/*
 * Decodes a compressed block: every one is refused for now.
 */
int
zstd_block_decode(
	struct zstd_tables *tables,
	struct zstd_history *history,
	const unsigned char *block,
	size_t length,
	size_t limit)
{
	(void)tables;
	(void)history;
	(void)block;
	(void)length;
	(void)limit;

	/* Reports that the block's kind is not read. */
	return ZSTD_error_parameter_unsupported;
}

/*
 * Makes the tables of a decoder.
 */
struct zstd_tables *
zstd_tables_new(void)
{
	struct zstd_tables *tables;

	/* Takes the memory. */
	tables = calloc(1, sizeof(*tables));

	/* Succeeded: the tables, or NULL without memory. */
	return tables;
}

/*
 * Forgets what the blocks of the last frame left behind.
 */
void
zstd_tables_reset(
	struct zstd_tables *tables)
{
	(void)tables;
}

/*
 * Frees the tables of a decoder.
 */
void
zstd_tables_free(
	struct zstd_tables *tables)
{
	/* Gives the memory back. */
	free(tables);
}
