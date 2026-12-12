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

static void out_of_memory(void);
static size_t chunk_header_size(void);
static unsigned char *chunk_bytes(struct zc_arena_chunk *chunk);
static struct zc_arena_chunk *new_chunk(size_t capacity);

/*
 * Allocates size bytes, or exits.
 */
void *
zc_xmalloc(
	size_t size)
{
	void *pointer;

	/* A request for nothing still takes one byte, so NULL always means failure. */
	if (size == 0)
		size = 1;

	/* Allocates the block, and gives up the whole run when none is left. */
	pointer = malloc(size);
	if (pointer == NULL)
		out_of_memory();

	/* Succeeded: the caller owns the block. */
	return pointer;
}

/*
 * Allocates count * size zero-filled bytes, or exits.
 */
void *
zc_xcalloc(
	size_t count,
	size_t size)
{
	void *pointer;
	size_t total;

	/* A product that does not fit in size_t is treated as exhaustion. */
	if (count != 0 && size > SIZE_MAX / count)
		out_of_memory();

	/* A request for nothing still takes one byte, so NULL always means failure. */
	total = count * size;
	if (total == 0)
		total = 1;

	/* Allocates the zero-filled block, and gives up the whole run when none is left. */
	pointer = calloc(1, total);
	if (pointer == NULL)
		out_of_memory();

	/* Succeeded: the caller owns the zero-filled block. */
	return pointer;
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
	void *pointer;
	size_t total;

	/* A product that does not fit in size_t is treated as exhaustion. */
	if (count != 0 && size > SIZE_MAX / count)
		out_of_memory();

	/* A new size of nothing keeps one byte, so NULL always means failure. */
	total = count * size;
	if (total == 0)
		total = 1;

	/* Resizes the block; old stays valid on failure, but the run ends anyway. */
	pointer = realloc(old, total);
	if (pointer == NULL)
		out_of_memory();

	/* Succeeded: the caller owns the resized block. */
	return pointer;
}

/*
 * Returns a malloc'd copy of the NUL-terminated text (not NULL), or exits.
 */
char *
zc_xstrdup(
	const char *text)
{
	char *copy;
	size_t length;

	/* Measures the text so the copy can be taken whole. */
	length = strlen(text);

	/* Copies the text and its terminator. */
	copy = zc_xstrndup(text, length);

	/* Succeeded: the caller owns the copy. */
	return copy;
}

/*
 * Returns a malloc'd copy of the first length bytes of text plus a NUL.
 */
char *
zc_xstrndup(
	const char *text,
	size_t length)
{
	char *copy;

	/* One byte more than the text is needed for the terminator. */
	if (length == SIZE_MAX)
		out_of_memory();

	/* Allocates room for the text and its terminator. */
	copy = zc_xmalloc(length + 1);

	/* Copies the bytes as they are, NUL bytes inside the range included. */
	if (length != 0)
		memcpy(copy, text, length);
	copy[length] = '\0';

	/* Succeeded: the caller owns the copy. */
	return copy;
}

/*
 * Initializes an empty arena.
 */
void
zc_arena_init(
	struct zc_arena *arena,
	size_t chunk_size)
{
	/* A chunk size of 0 asks for the default. */
	if (chunk_size == 0)
		chunk_size = 65536;

	/* Starts with no chunk; the first allocation makes one. */
	arena->chunks = NULL;
	arena->chunk_size = chunk_size;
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
	struct zc_arena_chunk *chunk;
	size_t offset;
	size_t capacity;
	size_t header;
	unsigned char *pointer;

	/* The alignment is limited to what a chunk's start guarantees. */
	if (align == 0 || align > 16)
		zc_internal_error(__FILE__, __LINE__, "arena alignment is not 1..16");
	if ((align & (align - 1)) != 0)
		zc_internal_error(__FILE__, __LINE__, "arena alignment is not a power of two");

	/* A zero-size request still takes one byte, so every result is distinct. */
	if (size == 0)
		size = 1;

	/* Looks for room in the newest chunk, after aligning the next free offset. */
	chunk = arena->chunks;
	offset = 0;
	if (chunk != NULL)
		offset = (chunk->used + align - 1) & ~(align - 1);

	/* Starts a new chunk when the newest one cannot hold the request. */
	if (chunk == NULL ||
	    offset > chunk->capacity ||
	    size > chunk->capacity - offset) {
		/* A request beyond the default size gets a chunk of exactly that size. */
		capacity = arena->chunk_size;
		if (size > capacity)
			capacity = size;

		/* Refuses a chunk whose header and padding would overflow the size type. */
		header = chunk_header_size();
		if (capacity > SIZE_MAX - 16 - header)
			out_of_memory();

		/* Links the new chunk in front, and starts handing out from its first byte. */
		chunk = new_chunk(capacity);
		chunk->next = arena->chunks;
		arena->chunks = chunk;
		offset = 0;
	}

	/* Hands out the bytes, zero-filled. */
	pointer = chunk_bytes(chunk) + offset;
	memset(pointer, 0, size);
	chunk->used = offset + size;

	/* Succeeded: the zero-filled, aligned bytes. */
	return pointer;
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
	char *copy;

	/* One byte more than the text is needed for the terminator. */
	if (length == SIZE_MAX)
		out_of_memory();

	/* Takes room for the text and its terminator; the bytes start out zero. */
	copy = zc_arena_alloc(arena, length + 1, 1);

	/* Copies the bytes as they are; the zero fill supplies the terminator. */
	if (length != 0)
		memcpy(copy, text, length);

	/* Succeeded: the copy lives until the arena is freed. */
	return copy;
}

/*
 * Frees every chunk of the arena; it may be allocated from again.
 */
void
zc_arena_free(
	struct zc_arena *arena)
{
	struct zc_arena_chunk *chunk;
	struct zc_arena_chunk *next;

	/* Releases the chunks one by one, newest first. */
	chunk = arena->chunks;
	while (chunk != NULL) {
		next = chunk->next;
		free(chunk);
		chunk = next;
	}

	/* Leaves the arena empty, ready for a new first allocation. */
	arena->chunks = NULL;
}

/*
 * Rounds value up to a multiple of align.
 */
uint64_t
zc_align_up(
	uint64_t value,
	uint64_t align)
{
	uint64_t mask;

	/* The rounding below only works for a power of two. */
	if (align == 0)
		zc_internal_error(__FILE__, __LINE__, "alignment is 0");
	if ((align & (align - 1)) != 0)
		zc_internal_error(__FILE__, __LINE__, "alignment is not a power of two");

	/* Reports an overflowing rounding as 0, which the caller turns into an error. */
	mask = align - 1;
	if (value > UINT64_MAX - mask)
		return 0;

	/* Succeeded: the next multiple of align at or above value. */
	return (value + mask) & ~mask;
}

/*
 * Tells whether value is a power of two (0 is not): 1 or 0.
 */
int
zc_is_power_of_two(
	uint64_t value)
{
	/* Zero has no bit set, so it is not a power of two. */
	if (value == 0)
		return 0;

	/* A power of two has exactly one bit set, so clearing the lowest leaves 0. */
	if ((value & (value - 1)) != 0)
		return 0;

	/* Succeeded: exactly one bit is set. */
	return 1;
}

/* Prints "<program>: out of memory" to stderr and exits with status 2. */
static void
out_of_memory(void)
{
	/* Names the program as the last diagnostic sink did. */
	fprintf(stderr, "%s: out of memory\n", zc_diag_program());
	fflush(stderr);

	/* Ends the run: no caller handles exhaustion. */
	exit(2);
}

/* Returns sizeof(struct zc_arena_chunk) rounded up to 16. */
static size_t
chunk_header_size(void)
{
	size_t size;

	/* Rounds the header up so the bytes after it start on a 16-byte boundary. */
	size = sizeof(struct zc_arena_chunk);
	size = (size + 15) & ~(size_t)15;

	/* Succeeded: the header size. */
	return size;
}

/* Returns the first usable byte of a chunk, on a 16-byte boundary. */
static unsigned char *
chunk_bytes(
	struct zc_arena_chunk *chunk)
{
	uintptr_t address;

	/* Aligns the address itself, since malloc may only promise less than 16. */
	address = (uintptr_t)chunk + chunk_header_size();
	address = (address + 15) & ~(uintptr_t)15;

	/* Succeeded: the first usable byte. */
	return (unsigned char *)address;
}

/* Allocates the header and capacity bytes (plus alignment padding), used = 0. */
static struct zc_arena_chunk *
new_chunk(
	size_t capacity)
{
	struct zc_arena_chunk *chunk;
	size_t header;

	/* Refuses a size that would overflow the size type. */
	header = chunk_header_size();
	if (capacity > SIZE_MAX - 16 - header)
		out_of_memory();

	/* Allocates the header, the usable bytes and up to 15 bytes of alignment padding. */
	chunk = zc_xmalloc(header + capacity + 15);

	/* Starts the chunk empty. */
	chunk->next = NULL;
	chunk->capacity = capacity;
	chunk->used = 0;

	/* Succeeded: an empty chunk. */
	return chunk;
}
