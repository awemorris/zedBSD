/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checked allocation and arenas.
 *
 * The zc_x* allocators never return NULL: running out of memory prints one
 * line and exits with status 2, so no caller carries a failure path for it.
 * An arena hands out zero-filled blocks from large chunks and frees them all
 * at once; a translation unit's syntax tree, types and IR live in arenas.
 * Every chunk's usable bytes start on a 16-byte boundary, so aligning an
 * offset within the chunk aligns the address.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"

/*
 * One block of arena memory.  The header is followed by the usable bytes,
 * starting at the first 16-byte boundary after the header.
 */
struct zc_arena_chunk {
	struct zc_arena_chunk *next;	/* older chunk */
	size_t capacity;		/* usable bytes after the header */
	size_t used;			/* bytes handed out */
};

ZC_STUB_STATIC static void out_of_memory(void);
ZC_STUB_STATIC static size_t chunk_header_size(void);
ZC_STUB_STATIC static unsigned char *chunk_bytes(struct zc_arena_chunk *chunk);
ZC_STUB_STATIC static struct zc_arena_chunk *new_chunk(size_t capacity);

/*
 * Allocates size bytes, or exits.
 */
void *
zc_xmalloc(
	size_t size)
{
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}

/*
 * Allocates count * size zero-filled bytes, or exits.
 */
void *
zc_xcalloc(
	size_t count,
	size_t size)
{
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}

/*
 * Resizes old to count * size bytes, or exits.
 */
void *
zc_xrealloc(
	void *old,
	size_t count,
	size_t size)
{
	ZC_UNUSED_PARAMETER(old);
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}

/*
 * Returns a malloc'd copy of the NUL-terminated text (not NULL), or exits.
 */
char *
zc_xstrdup(
	const char *text)
{
	ZC_UNUSED_PARAMETER(text);

	ZC_STUB();
	return NULL;
}

/*
 * Returns a malloc'd copy of the first length bytes of text plus a NUL.
 */
char *
zc_xstrndup(
	const char *text,
	size_t length)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return NULL;
}

/*
 * Initializes an empty arena.
 */
void
zc_arena_init(
	struct zc_arena *arena,
	size_t chunk_size)
{
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(chunk_size);

	ZC_STUB();
}

/*
 * Allocates size zero-filled bytes aligned to align from the arena.
 */
void *
zc_arena_alloc(
	struct zc_arena *arena,
	size_t size,
	size_t align)
{
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return NULL;
}

/*
 * Copies length bytes of text and a NUL into the arena.
 */
char *
zc_arena_strndup(
	struct zc_arena *arena,
	const char *text,
	size_t length)
{
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return NULL;
}

/*
 * Frees every chunk of the arena; it may be allocated from again.
 */
void
zc_arena_free(
	struct zc_arena *arena)
{
	ZC_UNUSED_PARAMETER(arena);

	ZC_STUB();
}

/*
 * Rounds value up to a multiple of align.
 */
uint64_t
zc_align_up(
	uint64_t value,
	uint64_t align)
{
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether value is a power of two (0 is not): 1 or 0.
 */
int
zc_is_power_of_two(
	uint64_t value)
{
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Prints "<program>: out of memory" to stderr and exit(2) */
ZC_STUB_STATIC static void
out_of_memory(void)
{
	ZC_STUB();
}

/* Sizeof(struct zc_arena_chunk) rounded up to 16. */
ZC_STUB_STATIC static size_t
chunk_header_size(void)
{
	ZC_STUB();
	return 0;
}

/* Returns the first usable byte of a chunk. */
ZC_STUB_STATIC static unsigned char *
chunk_bytes(
	struct zc_arena_chunk *chunk)
{
	ZC_UNUSED_PARAMETER(chunk);

	ZC_STUB();
	return NULL;
}

/* Allocates the header and capacity bytes, used = 0. */
ZC_STUB_STATIC static struct zc_arena_chunk *
new_chunk(
	size_t capacity)
{
	ZC_UNUSED_PARAMETER(capacity);

	ZC_STUB();
	return NULL;
}
