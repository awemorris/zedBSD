/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fixed cells of the heap of vm/cell.h: the ones that are never moved,
 * whose addresses C code may keep.
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * Nothing here collects.  A cell gets the smallest of HEAP_FIXED_CLASSES
 * sizes that holds it, and the cells of one size are in blocks of
 * HEAP_FIXED_BLOCK bytes, each of which begins at a multiple of that: the
 * block of a cell is found by its address alone.  A cell larger than all of
 * the sizes is an allocation of its own.
 *
 * A block without a cell goes back to the C library, but one of each size
 * stays for the next cell.  It is on no list of blocks with free cells, so
 * that the blocks in use are filled first.
 *
 * A place without a cell has no type.  The free places of a block are linked
 * by their numbers; a cell that was freed while modes.bodies looks for errors
 * is none of them for some collections, which its gc word counts: whoever
 * still reads it finds it poisoned.
 */

#include "vm/heap-space.h"
#include "base/os-system.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* Where the cells of a block begin. */
#define FIXED_FIRST		((sizeof(struct heap_block) + 15U) & ~(size_t)15U)

/* The collections of the old cells through which a freed cell is not used again (modes.bodies). */
#define FIXED_QUARANTINE	4U

/* The sizes of the cells in blocks, in bytes. */
static const uint16_t fixed_sizes[] = {
	16, 32, 48, 64, 80, 96, 112, 128,
	144, 160, 176, 192, 208, 224, 240, 256,
	320, 384, 448, 512,
	640, 768, 896, 1024,
	1536, 2048, 4096, 8192
};

/* Every size has its lists, a cell of any of them is whole, and a block's numbers fit. */
_Static_assert(sizeof(fixed_sizes) / sizeof(fixed_sizes[0]) == HEAP_FIXED_CLASSES, "a list for each size of fixed cells");
_Static_assert(HEAP_FIXED_MOST == 8192U && HEAP_FIXED_BLOCK >= 4U * HEAP_FIXED_MOST, "a block has room for some cells of the largest size");

/* Forward declarations. */
static unsigned fixed_class(size_t bytes);
static void *fixed_memory(struct heap_space *space, size_t bytes, int block);
static struct heap_block *fixed_block_new(struct heap_space *space, unsigned class);
static void fixed_block_free(struct heap_space *space, struct heap_block *block);
static void fixed_block_offer(struct heap_space *space, struct heap_block *block, unsigned class);
static void fixed_block_withdraw(struct heap_space *space, struct heap_block *block, unsigned class);
static struct vm_cell *fixed_cell(struct heap_block *block, uint32_t index);
static struct vm_cell *fixed_take_block(struct heap_space *space, size_t bytes);
static struct vm_cell *fixed_take_large(struct heap_space *space, size_t bytes);
static void fixed_free(struct heap_space *space, struct vm_cell *cell);
static void fixed_free_large(struct heap_space *space, struct vm_cell *cell);
static void fixed_each_block(struct heap_space *space, struct heap_block *block, void (*each)(struct heap_space *space, struct vm_cell *cell, void *context), void *context);

/*
 * Makes a fixed cell, all zero after the header, which may be visited from
 * then on.
 *
 * It never collects, but a heap that uses more than it was to grow to asks
 * for a collection at the next place for one.  Returns NULL without memory.
 */
void *
vm_cell_new_fixed(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	size_t bytes)
{
	struct heap_space *space;
	struct vm_cell *cell;
	size_t used;

	/* A visit or a finalize makes no cell. */
	space = heap_space_of(heap);
	assert(!space->collecting);
	assert(!space->young_counted);
	assert(bytes >= HEAP_CELL_MIN);

	/* The place, whose header has all but the type. */
	cell = heap_fixed_take(space, bytes);
	if (cell == NULL) {
		space->counts.cells_refused++;
		return NULL;
	}

	/* From here on it is a cell. */
	cell->type = type;

	/* Fixed cells are freed only by a collection of the old ones, which no allocation here runs. */
	used = space->tenure_used + space->large_used + space->fixed_used + space->external_used;
	if (used > space->soft)
		heap_due_raise(space, HEAP_DUE_SIZE);

	/* Succeeded: the caller fills it. */
	return cell;
}

/*
 * Takes a place for a fixed cell of bytes bytes.
 *
 * All of it is zero but the header, which has the size, that of the place,
 * and the gc word of a new cell; the type is NULL until the caller writes it.
 * fixed_used counts the place.  Returns NULL without memory, for which the
 * spare chunks were given up, or for a size no header can hold.
 */
void *
heap_fixed_take(
	struct heap_space *space,
	size_t bytes)
{
	struct vm_cell *cell;

	/* Refuses a size the header cannot hold, or that would wrap when it is rounded up. */
	if (bytes > SIZE_MAX - 7U - HEAP_FIXED_LARGE_BEGIN || ((uint64_t)bytes + 7U) / 8U > (uint64_t)UINT32_MAX)
		return NULL;

	/* A cell in a block, or an allocation of its own. */
	if (bytes <= HEAP_FIXED_MOST)
		cell = fixed_take_block(space, bytes);
	else
		cell = fixed_take_large(space, (bytes + 7U) & ~(size_t)7U);

	/* The caller goes on without it, or writes its type. */
	return cell;
}

/*
 * Frees a fixed cell, which nothing refers to any more; a body was finalized
 * before.
 *
 * With modes.bodies its place is not used again before some collections of
 * the old cells have gone by.
 */
void
heap_fixed_give(
	struct heap_space *space,
	struct vm_cell *cell)
{
	struct heap_fixed_large *large;
	size_t bytes;
	int error;

	assert(cell->type != NULL);
	assert((cell->gc & VM_GC_FIXED) != 0U);

	/* The memory it had, with the record of one that is by itself. */
	bytes = (size_t)cell->size * 8U;
	if ((cell->gc & VM_GC_LARGE) != 0U) {
		large = (struct heap_fixed_large *)(void *)((unsigned char *)cell - HEAP_FIXED_LARGE_BEGIN);
		space->fixed_used -= large->bytes;
	} else {
		space->fixed_used -= bytes;
	}

	/* The place has no cell, which every walk sees. */
	cell->type = NULL;
	if (space->modes.poison != 0U)
		heap_poison(cell + 1, bytes - sizeof(*cell));

	/* It waits, with the number of collections it waits for in the place of its age; without memory for the list it does not. */
	if (space->modes.bodies != 0U) {
		cell->gc = (cell->gc & VM_GC_LARGE) | (FIXED_QUARANTINE << VM_GC_AGE_SHIFT);
		error = heap_list_push(space, &space->quarantine, cell);
		if (error == 0)
			return;
	}

	/* The place is free. */
	fixed_free(space, cell);
}

/*
 * Calls a function with context for every fixed cell.
 *
 * The function may free the cell it is given, and no other, and makes none.
 * Those that were freed already and wait (modes.bodies) are passed over.
 */
void
heap_fixed_each(
	struct heap_space *space,
	void (*each)(struct heap_space *space, struct vm_cell *cell, void *context),
	void *context)
{
	struct heap_block *block;
	struct heap_block *next;
	struct heap_fixed_large *large;
	struct heap_fixed_large *next_large;
	struct vm_cell *cell;

	/* The blocks: one may go with its last cell. */
	for (block = space->blocks; block != NULL; block = next) {
		next = block->next;
		fixed_each_block(space, block, each, context);
	}

	/* The cells that are by themselves go with their records. */
	for (large = space->fixed_larges; large != NULL; large = next_large) {
		next_large = large->next;
		cell = (struct vm_cell *)(void *)((unsigned char *)large + HEAP_FIXED_LARGE_BEGIN);
		if (cell->type != NULL)
			each(space, cell, context);
	}
}

/*
 * Counts one collection of the old cells for the freed cells that wait
 * (modes.bodies), and lets the places be used again of those that have
 * waited long enough.  Such a collection calls it once, before it frees any.
 */
void
heap_quarantine_turn(
	struct heap_space *space)
{
	struct vm_cell *cell;
	size_t index;
	size_t kept;

	/* Looks at each; those that wait on move to the front of the list. */
	kept = 0;
	for (index = 0; index < space->quarantine.count; index++) {
		cell = space->quarantine.items[index];
		cell->gc -= 1U << VM_GC_AGE_SHIFT;
		if ((cell->gc & VM_GC_AGE_MASK) != 0U) {
			space->quarantine.items[kept] = cell;
			kept++;
			continue;
		}

		/* It has waited long enough. */
		fixed_free(space, cell);
	}

	/* The list has the others. */
	space->quarantine.count = kept;
}

/*
 * Frees the memory of every fixed cell, of a heap whose creation failed too,
 * and of one that is all zero.  No cell is looked at: the bodies were
 * finalized before.
 */
void
heap_fixed_destroy(
	struct heap_space *space)
{
	struct heap_fixed_large *large;

	/* The blocks, the empty ones included. */
	while (space->blocks != NULL)
		fixed_block_free(space, space->blocks);

	/* The lists had their addresses. */
	memset(space->block_free, 0, sizeof(space->block_free));
	memset(space->block_empty, 0, sizeof(space->block_empty));

	/* The cells that are by themselves. */
	while (space->fixed_larges != NULL) {
		large = space->fixed_larges;
		space->fixed_larges = large->next;
		free(large);
	}

	/* None waits any more, and nothing is in use. */
	space->quarantine.count = 0;
	space->fixed_used = 0;
}

/* Reports the smallest of the sizes that holds bytes bytes, HEAP_FIXED_MOST at most, by its number. */
static unsigned
fixed_class(
	size_t bytes)
{
	unsigned class;

	/* A size for every 16 bytes. */
	if (bytes <= 256U)
		return (unsigned)((bytes + 15U) / 16U - 1U);

	/* Few enough that they are looked at one after the other. */
	class = 16U;
	while (fixed_sizes[class] < bytes)
		class++;

	/* The first that is large enough. */
	return class;
}

/*
 * Takes memory for a block, which begins at a multiple of its size, or for a
 * cell by itself.  Spare chunks are given up for it, one after the other,
 * until there is room: the caller cannot collect.
 */
static void *
fixed_memory(
	struct heap_space *space,
	size_t bytes,
	int block)
{
	void *memory;
	int fail;
	int given;

	/* Asks until there is memory, or nothing more to give up. */
	do {
		memory = NULL;
		if (block) {
			fail = heap_fail_now(space);
			if (!fail)
				(void)wb_os_aligned_alloc(HEAP_FIXED_BLOCK, bytes, &memory);
		} else {
			memory = heap_memory_take(space, bytes);
		}

		/* The caller has it. */
		if (memory != NULL)
			return memory;

		/* A copy that lacks the chunk asks for one again. */
		given = heap_spare_give(space);
	} while (given);

	/* There is no memory. */
	return NULL;
}

/* Makes a block of cells of a size, all of them free, or reports NULL.  It is on the list of all blocks, and on no other. */
static struct heap_block *
fixed_block_new(
	struct heap_space *space,
	unsigned class)
{
	struct heap_block *block;
	struct vm_cell *cell;
	uint32_t index;

	/* The block. */
	block = fixed_memory(space, HEAP_FIXED_BLOCK, 1);
	if (block == NULL)
		return NULL;

	/* What is in it. */
	memset(block, 0, sizeof(*block));
	block->cell_bytes = fixed_sizes[class];
	block->first = (uint32_t)FIXED_FIRST;
	block->count = (uint32_t)((HEAP_FIXED_BLOCK - FIXED_FIRST) / block->cell_bytes);

	/* Each place leads to the one after it, and the last to none. */
	for (index = 0; index < block->count; index++) {
		cell = fixed_cell(block, index);
		cell->type = NULL;
		cell->size = 0;
		if (index + 1U < block->count)
			cell->size = index + 2U;

		/* It is free, and does not wait. */
		cell->gc = 0;
	}

	/* The first one is used first. */
	block->free_head = 1U;

	/* The walks begin with the newest block. */
	block->next = space->blocks;
	if (space->blocks != NULL)
		space->blocks->previous = block;

	/* Succeeded: the heap has it. */
	space->blocks = block;
	return block;
}

/* Gives a block back to the C library; it is on no list but that of all blocks. */
static void
fixed_block_free(
	struct heap_space *space,
	struct heap_block *block)
{
	/* The one after it follows the one before it. */
	if (block->next != NULL)
		block->next->previous = block->previous;

	/* And that one, or the list's head, leads past it. */
	if (block->previous != NULL) {
		block->previous->next = block->next;
	} else {
		space->blocks = block->next;
	}

	/* The cells go with it. */
	wb_os_aligned_free(block);
}

/* Puts a block at the head of those of its size that have a free place. */
static void
fixed_block_offer(
	struct heap_space *space,
	struct heap_block *block,
	unsigned class)
{
	/* It leads the others. */
	block->free_previous = NULL;
	block->free_next = space->block_free[class];
	if (block->free_next != NULL)
		block->free_next->free_previous = block;

	/* The next cell is made in it. */
	space->block_free[class] = block;
}

/* Takes a block off the list of those of its size that have a free place. */
static void
fixed_block_withdraw(
	struct heap_space *space,
	struct heap_block *block,
	unsigned class)
{
	/* The one after it follows the one before it. */
	if (block->free_next != NULL)
		block->free_next->free_previous = block->free_previous;

	/* And that one, or the list's head, leads past it. */
	if (block->free_previous != NULL) {
		block->free_previous->free_next = block->free_next;
	} else {
		space->block_free[class] = block->free_next;
	}

	/* It is not on the list. */
	block->free_next = NULL;
	block->free_previous = NULL;
}

/* Reports a place of a block by its number, from 0. */
static struct vm_cell *
fixed_cell(
	struct heap_block *block,
	uint32_t index)
{
	/* The places follow one another. */
	return (struct vm_cell *)(void *)((unsigned char *)block + block->first + (size_t)index * block->cell_bytes);
}

/* Takes a place in a block for a cell of bytes bytes, or reports NULL. */
static struct vm_cell *
fixed_take_block(
	struct heap_space *space,
	size_t bytes)
{
	struct heap_block *block;
	struct vm_cell *cell;
	unsigned class;

	/* A block of the size with a free place; after those the empty one, and then a new one. */
	class = fixed_class(bytes);
	block = space->block_free[class];
	if (block == NULL) {
		block = space->block_empty[class];
		space->block_empty[class] = NULL;
		if (block == NULL)
			block = fixed_block_new(space, class);

		/* There is no memory. */
		if (block == NULL)
			return NULL;

		/* The cells that follow are made in it too. */
		fixed_block_offer(space, block, class);
	}

	/* The first free place, after which the next one is. */
	cell = fixed_cell(block, block->free_head - 1U);
	assert(cell->type == NULL && cell->gc == 0U);
	block->free_head = cell->size;
	block->used++;
	if (block->free_head == 0U)
		fixed_block_withdraw(space, block, class);

	/* What an earlier cell left there may not be read, but all of it be written. */
	bytes = block->cell_bytes;
	if (space->modes.poison != 0U)
		heap_unpoison(cell + 1, bytes - sizeof(*cell));

	/* The place is zero, and has its header. */
	memset(cell, 0, bytes);
	cell->size = (uint32_t)(bytes / 8U);
	cell->gc = space->head.color | VM_GC_FIXED;
	space->fixed_used += bytes;

	/* Succeeded: the cell has no type yet. */
	return cell;
}

/* Takes an allocation of its own for a cell of bytes bytes, a multiple of 8, or reports NULL. */
static struct vm_cell *
fixed_take_large(
	struct heap_space *space,
	size_t bytes)
{
	struct heap_fixed_large *large;
	struct vm_cell *cell;
	size_t whole;

	/* The record and the cell. */
	whole = HEAP_FIXED_LARGE_BEGIN + bytes;
	large = fixed_memory(space, whole, 0);
	if (large == NULL)
		return NULL;

	/* All of it is zero but the record and the header. */
	memset(large, 0, whole);
	large->bytes = whole;
	large->next = space->fixed_larges;
	if (space->fixed_larges != NULL)
		space->fixed_larges->previous = large;

	/* The heap has it from here on. */
	space->fixed_larges = large;
	space->fixed_used += whole;

	/* The header. */
	cell = (struct vm_cell *)(void *)((unsigned char *)large + HEAP_FIXED_LARGE_BEGIN);
	cell->size = (uint32_t)(bytes / 8U);
	cell->gc = space->head.color | VM_GC_FIXED | VM_GC_LARGE;

	/* Succeeded: the cell has no type yet. */
	return cell;
}

/* Lets the place of a freed cell be used again, whether it waited or not. */
static void
fixed_free(
	struct heap_space *space,
	struct vm_cell *cell)
{
	struct heap_block *block;
	unsigned class;
	uint32_t index;

	/* One that is by itself goes back to the C library. */
	if ((cell->gc & VM_GC_LARGE) != 0U) {
		fixed_free_large(space, cell);
		return;
	}

	/* The block of the place begins at the multiple of its size below it. */
	block = (struct heap_block *)(void *)((unsigned char *)cell - ((uintptr_t)cell & (HEAP_FIXED_BLOCK - 1U)));
	class = fixed_class(block->cell_bytes);
	index = (uint32_t)(((size_t)((unsigned char *)cell - (unsigned char *)block) - block->first) / block->cell_bytes);
	assert(cell == fixed_cell(block, index));

	/* A block that was full has a free place again. */
	if (block->free_head == 0U)
		fixed_block_offer(space, block, class);

	/* The place leads to the free one before it. */
	cell->gc = 0;
	cell->size = block->free_head;
	block->free_head = index + 1U;
	block->used--;
	if (block->used != 0U)
		return;

	/* An empty block stays when it is the only one of its size, away from those in use. */
	fixed_block_withdraw(space, block, class);
	if (space->block_empty[class] == NULL)
		space->block_empty[class] = block;
	else
		fixed_block_free(space, block);
}

/* Gives the memory of a cell that is by itself back to the C library. */
static void
fixed_free_large(
	struct heap_space *space,
	struct vm_cell *cell)
{
	struct heap_fixed_large *large;

	/* The one after it follows the one before it. */
	large = (struct heap_fixed_large *)(void *)((unsigned char *)cell - HEAP_FIXED_LARGE_BEGIN);
	if (large->next != NULL)
		large->next->previous = large->previous;

	/* And that one, or the list's head, leads past it. */
	if (large->previous != NULL) {
		large->previous->next = large->next;
	} else {
		space->fixed_larges = large->next;
	}

	/* The cell goes with its record. */
	free(large);
}

/* Calls a function for every cell of a block, which goes when the function frees the last of them. */
static void
fixed_each_block(
	struct heap_space *space,
	struct heap_block *block,
	void (*each)(struct heap_space *space, struct vm_cell *cell, void *context),
	void *context)
{
	struct vm_cell *cell;
	uint32_t index;
	uint32_t left;

	/* After the last place that is not free the block is not read again, for it may be gone. */
	left = block->used;
	for (index = 0; left != 0U; index++) {
		cell = fixed_cell(block, index);
		if (cell->type == NULL && cell->gc == 0U)
			continue;

		/* The place has a cell, or one that was freed and waits. */
		left--;
		if (cell->type != NULL)
			each(space, cell, context);
	}
}
