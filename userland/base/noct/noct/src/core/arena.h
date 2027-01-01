/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * Noct Programming Language
 * Copyright (c) 2025, 2026, Awe Morris
 */

/*
 * Arena Allocator
 */

#ifndef NOCT_ARENA_H
#define NOCT_ARENA_H

#include <noct/noct.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ARENA_ALIGN	(8UL)
#define HEADER_SIZE	((sizeof(size_t) + ARENA_ALIGN - 1UL) & ~(ARENA_ALIGN - 1UL))

/*
 * Bump-pointer memory arena used for fast sequential allocations.
 */
struct arena_info {
	char *top;
	char *cur;
	size_t size;
};

/*
 * Initialize the arena allocator.
 */
static INLINE bool
arena_init(
	struct arena_info *arena,
	size_t size)
{
	/* Allocates the backing buffer for the arena. */
	arena->top = noct_calloc(1, size);
	if (arena->top == NULL)
		return false;

	/* Records the initial cursor and total capacity. */
	arena->cur = arena->top;
	arena->size = size;

	/* Succeeded: the arena is ready for allocations. */
	return true;
}

/*
 * Cleanup the arena allocator.
 */
static INLINE void
arena_cleanup(
	struct arena_info *arena)
{
	/* Releases the backing buffer of the arena. */
	noct_free(arena->top);
}

/*
 * Allocate a block.
 */
static INLINE void *
arena_alloc(
	struct arena_info *arena,
	size_t size)
{
	void *p;

	/* Aligns the requested block size up to the arena boundary. */
	size = (size + ARENA_ALIGN - 1UL) & ~(ARENA_ALIGN - 1UL);

	/* Refuses the allocation if the arena lacks enough space. */
	if (arena->cur + HEADER_SIZE + size >= arena->top + arena->size)
		return NULL;

	/* Reserves the block, stores its size header, and advances the cursor. */
	p = arena->cur + HEADER_SIZE;
	*(size_t *)arena->cur = size;
	arena->cur += HEADER_SIZE + size;

	/* Succeeded: returns the aligned payload pointer. */
	return p;
}

/*
 * Get the size of a block.
 */
static INLINE size_t
arena_get_block_size(
	const void *p)
{
	/* Returns the payload size stored in the block header. */
	return *(size_t *)((const char *)p - HEADER_SIZE);
}

/*
 * Unwind the arena.
 */
static INLINE void
arena_unwind(
	struct arena_info *arena)
{
	/* Resets the cursor and clears the arena backing buffer. */
	arena->cur = arena->top;
	memset(arena->top, 0, arena->size);
}

/*
 * Arena that grows by chunks.  Its memory is zero-filled, and the blocks are
 * released all at once.
 */
struct chunk_arena {
	char *chunk;	/* Newest chunk.  It begins with the one before it. */
	char *cur;
	char *end;
};

/*
 * Add a chunk with room for "size" bytes of blocks.
 */
static INLINE bool
chunk_arena_grow(
	struct chunk_arena *arena,
	size_t size)
{
	char *chunk;

	/* Refuses a size that overflows with the link of the chunk. */
	if (size > SIZE_MAX - HEADER_SIZE)
		return false;

	chunk = noct_calloc(1, HEADER_SIZE + size);
	if (chunk == NULL)
		return false;

	/* Links the chunk before the older ones and starts to fill it. */
	*(char **)(void *)chunk = arena->chunk;
	arena->chunk = chunk;
	arena->cur = chunk + HEADER_SIZE;
	arena->end = arena->cur + size;

	/* Succeeded: the arena has room for "size" bytes. */
	return true;
}

/*
 * Initialize a growing arena whose first chunk has room for "size" bytes.
 */
static INLINE bool
chunk_arena_init(
	struct chunk_arena *arena,
	size_t size)
{
	bool ok;

	/* Starts from no chunk and adds the first one. */
	arena->chunk = NULL;
	arena->cur = NULL;
	arena->end = NULL;
	ok = chunk_arena_grow(arena, size);
	if (!ok)
		return false;

	/* Succeeded: the arena is ready for allocations. */
	return true;
}

/*
 * Release every chunk of a growing arena.
 */
static INLINE void
chunk_arena_cleanup(
	struct chunk_arena *arena)
{
	char *older;

	/* Follows the links from the newest chunk. */
	while (arena->chunk != NULL) {
		older = *(char **)(void *)arena->chunk;
		noct_free(arena->chunk);
		arena->chunk = older;
	}

	arena->cur = NULL;
	arena->end = NULL;
}

/*
 * Allocate a block from a growing arena, whose chunks have "chunk_size" bytes.
 */
static INLINE void *
chunk_arena_alloc(
	struct chunk_arena *arena,
	size_t size,
	size_t chunk_size)
{
	size_t needed;
	char *block;
	bool ok;

	/* Refuses a size that overflows with its header and a chunk. */
	if (size > SIZE_MAX - ARENA_ALIGN - HEADER_SIZE - chunk_size)
		return NULL;

	/* Aligns the block and counts its header. */
	size = (size + ARENA_ALIGN - 1UL) & ~(ARENA_ALIGN - 1UL);
	needed = HEADER_SIZE + size;

	/* Adds a chunk when the newest one lacks the room. */
	if (needed > (size_t)(arena->end - arena->cur)) {
		if (chunk_size < needed)
			chunk_size = needed;
		ok = chunk_arena_grow(arena, chunk_size);
		if (!ok)
			return NULL;
	}

	/* Stores the size header and advances the cursor. */
	block = arena->cur;
	*(size_t *)(void *)block = size;
	arena->cur += needed;

	/* Succeeded: returns the aligned payload pointer. */
	return block + HEADER_SIZE;
}

#endif /* NOCT_ARENA_H */
