/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arena: memory handed out in pieces from large blocks and freed all at
 * once.
 */

#include "base/base.h"

#include <stdlib.h>
#include <string.h>

/* The block size used when the caller asks for none. */
#define ARENA_DEFAULT_BLOCK	(64U * 1024U)

/* A new block of a growing arena is this part of what the arena holds, up to the largest block. */
#define ARENA_GROWTH_PART	4U
#define ARENA_LARGEST_BLOCK	(1024U * 1024U)

/* The alignment of every piece, enough for any scalar and a pointer. */
#define ARENA_ALIGN		16U

/*
 * Under the address sanitizer every piece is a block of its own, exactly its
 * size, so that a read or a write past its end is reported.
 */
#if defined(__SANITIZE_ADDRESS__)
#define ARENA_EXACT	1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ARENA_EXACT	1
#endif
#endif
#ifndef ARENA_EXACT
#define ARENA_EXACT	0
#endif

static size_t arena_round(size_t size);
static struct wb_arena_block *arena_add_block(struct wb_arena *arena, size_t size);

/*
 * Prepares an empty arena.
 *
 * block_size is the size of the blocks it takes from malloc; zero picks
 * the default.  A piece larger than a block gets a block of its own.
 */
void
wb_arena_init(
	struct wb_arena *arena,
	size_t block_size)
{
	/* Starts with no blocks, which is what release leaves too. */
	arena->head = NULL;
	arena->block_size = block_size;
	arena->growing = 0;
	if (block_size == 0)
		arena->block_size = ARENA_DEFAULT_BLOCK;
}

/*
 * Prepares an empty arena whose blocks become larger as it holds more.
 *
 * It is for what may become very large and is freed soon.  A C library gives
 * a large block a mapping of its own, which goes back to the system when it is
 * freed.  Small blocks would leave their memory with the library: whatever
 * small thing is allocated after them and lives on keeps it from going back.
 */
void
wb_arena_init_growing(
	struct wb_arena *arena,
	size_t block_size)
{
	/* An arena like any other, until it holds enough for a larger block. */
	wb_arena_init(arena, block_size);
	arena->growing = 1;
}

/*
 * Hands out size bytes of the arena, aligned to 16 bytes.
 *
 * Returns NULL when memory runs out.  The bytes are not cleared.
 */
void *
wb_arena_alloc(
	struct wb_arena *arena,
	size_t size)
{
	struct wb_arena_block *block;
	size_t rounded;
	unsigned char *piece;

	/* Refuses a size whose rounding would overflow. */
	if (size > (size_t)-1 - ARENA_ALIGN)
		return NULL;
#if ARENA_EXACT
	/* A block of exactly the piece's size, which the piece fills. */
	rounded = size;
	block = arena_add_block(arena, size);
	if (block == NULL)
		return NULL;
#else
	rounded = arena_round(size);

	/* Takes a new block when the newest one has no room left. */
	block = arena->head;
	if (block == NULL || block->size - block->used < rounded) {
		block = arena_add_block(arena, rounded);
		if (block == NULL)
			return NULL;
	}
#endif

	/* Carves the piece from the free end of the block. */
	piece = (unsigned char *)block + arena_round(sizeof(*block)) + block->used;
	block->used += rounded;

	/* Succeeded: the piece lives until the arena is released. */
	return piece;
}

/*
 * Hands out size bytes of the arena, cleared to zero.
 */
void *
wb_arena_zalloc(
	struct wb_arena *arena,
	size_t size)
{
	void *piece;

	/* Takes the piece. */
	piece = wb_arena_alloc(arena, size);
	if (piece == NULL)
		return NULL;

	/* Clears it. */
	memset(piece, 0, size);

	/* Succeeded: the piece is zero. */
	return piece;
}

/*
 * Copies length bytes of a string into the arena and ends the copy with a
 * NUL.
 */
char *
wb_arena_strndup(
	struct wb_arena *arena,
	const char *string,
	size_t length)
{
	char *copy;

	/* Takes room for the bytes and the NUL. */
	copy = wb_arena_alloc(arena, length + 1);
	if (copy == NULL)
		return NULL;

	/* Copies the bytes and ends them. */
	memcpy(copy, string, length);
	copy[length] = '\0';

	/* Succeeded: the copy lives as long as the arena. */
	return copy;
}

/*
 * Frees every block of the arena; every piece it handed out is gone.
 */
void
wb_arena_release(
	struct wb_arena *arena)
{
	struct wb_arena_block *block;
	struct wb_arena_block *next;

	/* Frees the blocks from the newest to the oldest. */
	block = arena->head;
	while (block != NULL) {
		next = block->next;
		free(block);
		block = next;
	}

	/* An arena with no head owns nothing and can be used again. */
	arena->head = NULL;
}

/* Reports how much of an arena is taken, for wb_arena_rewind. */
struct wb_arena_mark
wb_arena_mark(
	const struct wb_arena *arena)
{
	struct wb_arena_mark mark;

	/* The newest block and what is taken of it (an arena of no block has neither). */
	mark.head = arena->head;
	mark.used = 0;
	if (arena->head != NULL)
		mark.used = arena->head->used;

	/* Succeeded: the mark. */
	return mark;
}

/* Gives back every piece taken since a mark; the pieces taken before it stay where they are. */
void
wb_arena_rewind(
	struct wb_arena *arena,
	struct wb_arena_mark mark)
{
	struct wb_arena_block *block;

	/* The blocks added since (the newest is the first). */
	while (arena->head != mark.head) {
		block = arena->head;
		arena->head = block->next;
		free(block);
	}

	/* The rest of the block that was the newest. */
	if (arena->head != NULL)
		arena->head->used = mark.used;
}

/*
 * Takes over every block of another arena: what it handed out lives as long
 * as this arena does, and the other owns nothing afterwards.  The blocks go
 * behind this arena's own, so that new pieces still come from its newest one.
 */
void
wb_arena_adopt(
	struct wb_arena *arena,
	struct wb_arena *other)
{
	struct wb_arena_block *block;

	/* Nothing to take. */
	if (other->head == NULL)
		return;

	/* Behind the last block, or as the only ones. */
	if (arena->head == NULL) {
		arena->head = other->head;
	} else {
		block = arena->head;
		while (block->next != NULL)
			block = block->next;
		block->next = other->head;
	}
	other->head = NULL;
}

/*
 * Grows or shrinks a loose piece: memory laid out as an arena's block, but in
 * no arena yet, so that it can still change size (a NULL piece is taken
 * anew).  Returns the piece, which may have moved, or NULL when memory runs
 * out (the old piece is then as it was).  wb_arena_keep hands it to an arena;
 * one that is not kept is freed with wb_arena_loose_free.
 */
void *
wb_arena_loose_resize(
	void *piece,
	size_t size)
{
	struct wb_arena_block *block;
	size_t header;

	/* Refuses a size whose header would overflow it. */
	header = arena_round(sizeof(*block));
	if (size > (size_t)-1 - header)
		return NULL;

	/* Resizes the block the piece sits in, or takes one. */
	block = NULL;
	if (piece != NULL)
		block = (struct wb_arena_block *)((unsigned char *)piece - header);
	block = realloc(block, header + size);
	if (block == NULL)
		return NULL;
	block->next = NULL;
	block->size = size;
	block->used = size;

	/* Succeeded: the piece holds size bytes. */
	return (unsigned char *)block + header;
}

/* Frees a loose piece that no arena was given (NULL is nothing to free). */
void
wb_arena_loose_free(
	void *piece)
{
	/* Nothing to free. */
	if (piece == NULL)
		return;

	/* Frees the block the piece sits in. */
	free((unsigned char *)piece - arena_round(sizeof(struct wb_arena_block)));
}

/*
 * Hands a loose piece to an arena, cut down to its first size bytes: it lives
 * until the arena is released, and is never copied.  Returns the piece, which
 * may have moved when it was cut.
 */
void *
wb_arena_keep(
	struct wb_arena *arena,
	void *piece,
	size_t size)
{
	struct wb_arena_block *block;
	struct wb_arena_block *smaller;
	size_t header;

	/* Gives back the room past size; when the library will not, the block keeps it. */
	header = arena_round(sizeof(*block));
	block = (struct wb_arena_block *)((unsigned char *)piece - header);
	if (size < block->size) {
		smaller = realloc(block, header + size);
		if (smaller != NULL) {
			block = smaller;
			block->size = size;
		}
	}

	/* Full, so nothing is carved from it; behind the newest block, whose free room stays in use. */
	block->used = block->size;
	if (arena->head == NULL) {
		block->next = NULL;
		arena->head = block;
	} else {
		block->next = arena->head->next;
		arena->head->next = block;
	}

	/* Succeeded: the piece lives as long as the arena. */
	return (unsigned char *)block + header;
}

/* Tells how many bytes the blocks of the arena hold in all (what it took from malloc, less the blocks' own headers). */
size_t
wb_arena_bytes(
	const struct wb_arena *arena)
{
	const struct wb_arena_block *block;
	size_t bytes;

	bytes = 0;
	for (block = arena->head; block != NULL; block = block->next)
		bytes += block->size;
	return bytes;
}

/* Rounds a size up to the arena's alignment. */
static size_t
arena_round(
	size_t size)
{
	/* Reports the size rounded up to the next multiple of the alignment. */
	return (size + ARENA_ALIGN - 1U) & ~(size_t)(ARENA_ALIGN - 1U);
}

/* Adds a block with room for at least size bytes in front of the arena's list. */
static struct wb_arena_block *
arena_add_block(
	struct wb_arena *arena,
	size_t size)
{
	struct wb_arena_block *block;
	size_t capacity;
	size_t header;
#if !ARENA_EXACT
	size_t grown;
#endif

#if ARENA_EXACT
	/* Under the sanitizer a block holds one piece and nothing beyond it. */
	capacity = size;
#else
	/* A growing arena takes a part of what it holds already, within the largest block. */
	capacity = arena->block_size;
	if (arena->growing) {
		grown = wb_arena_bytes(arena) / ARENA_GROWTH_PART;
		if (grown > ARENA_LARGEST_BLOCK)
			grown = ARENA_LARGEST_BLOCK;
		if (grown > capacity)
			capacity = grown;
	}

	/* A piece larger than a block gets a block of exactly its size. */
	if (size > capacity)
		capacity = size;
#endif
	header = arena_round(sizeof(*block));

	/* Takes the block from the C library. */
	block = malloc(header + capacity);
	if (block == NULL)
		return NULL;

	/* Puts the empty block at the head of the list. */
	block->next = arena->head;
	block->size = capacity;
	block->used = 0;
	arena->head = block;

	/* Succeeded: the new block is the arena's newest. */
	return block;
}
