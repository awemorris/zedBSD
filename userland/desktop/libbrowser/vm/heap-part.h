/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of a collection that the files of the heap share: how a block
 * and a large cell are found and their marks read, and the steps a major
 * collection is made of (vm/heap.c).  Only the heap's own files include
 * this; the rest of the program uses vm/vm.h and vm/internal.h.
 */

#ifndef KEILAND_BROWSER_VM_HEAP_PART_H
#define KEILAND_BROWSER_VM_HEAP_PART_H

#include "vm/internal.h"

#include <stdio.h>
#include <stdlib.h>

/* The room kept before a large cell for its header, a multiple of the cell alignment. */
#define HEAP_LARGE_HEADER	32U
_Static_assert(sizeof(struct vm_large) <= HEAP_LARGE_HEADER, "the header of a large cell fits before it");

/* How many cells the mark stack has room for at first (it doubles when full). */
#define HEAP_MARK_STACK_MIN	1024U

/* How the running collection reaches a cell: by value or a stack word (pinned), and precisely (not a stack word's guess). */
#define HEAP_REACH_PIN		0x1U
#define HEAP_REACH_PRECISE	0x2U

/* The marks: clearing them, marking from the atoms (whether slots are left), from the roots and from the stack, and a cell reached (HEAP_REACH_*). */
void heap_clear_marks(struct vm_heap *heap);
int heap_mark_atoms(struct vm_heap *heap, size_t *cursor, uint64_t until_ns);
void heap_mark_root_set(struct vm_heap *heap);
PORTABLE_NOINLINE void heap_scan_stack(struct vm_heap *heap);
void heap_mark_cell(struct vm_heap *heap, struct vm_cell *cell, unsigned reach);

/* What follows the marks: the cells waiting to be traced, the weak cells, and the index of the ephemerons that wait for their keys. */
void heap_drain(struct vm_heap *heap);
void heap_settle_weak(struct vm_heap *heap);
size_t heap_ephemeron_bucket(const struct vm_heap *heap, const struct vm_cell *key);
int heap_ephemeron_grow(struct vm_heap *heap);
void heap_ephemeron_fire(struct vm_heap *heap, struct vm_cell *cell);
void heap_ephemeron_release(struct vm_heap *heap);

/* The sweeps, and the end of a collection whose marks are complete. */
void heap_sweep(struct vm_heap *heap);
size_t heap_sweep_pending(struct vm_heap *heap, uint64_t budget_us);
void heap_collect_end(struct vm_heap *heap, int64_t started);

/* The write barrier: its cards made clean, and the ranges it looks at. */
void heap_clean_cards(struct vm_heap *heap);
void heap_barrier_range(struct vm_heap *heap);

/* Reads one bit of a block's bitmap. */
static __inline int
heap_bit(
	const uint8_t *bits,
	uint32_t index)
{
	/* A set bit reads as one. */
	if ((bits[index / 8U] & (1U << (index % 8U))) != 0)
		return 1;

	/* A clear bit reads as zero. */
	return 0;
}

/* Sets one bit of a block's bitmap. */
static __inline void
heap_set_bit(
	uint8_t *bits,
	uint32_t index)
{
	/* Sets the bit. */
	bits[index / 8U] = (uint8_t)(bits[index / 8U] | (1U << (index % 8U)));
}

/* Clears one bit of a block's bitmap. */
static __inline void
heap_clear_bit(
	uint8_t *bits,
	uint32_t index)
{
	/* Clears the bit. */
	bits[index / 8U] = (uint8_t)(bits[index / 8U] & ~(1U << (index % 8U)));
}

/* Reads 64 bits of a bitmap (or 8 cards), which begin at a byte that is a multiple of 8, for a test of all of them at once. */
static __inline uint64_t
heap_word(
	const uint8_t *bytes,
	uint32_t at)
{
	uint64_t word;

	/* The bytes, in the machine's order. */
	memcpy(&word, bytes + at, sizeof(word));
	return word;
}

/* Finds the address of a cell of a block by its index. */
static __inline unsigned char *
heap_block_cell(
	struct vm_block *block,
	uint32_t index)
{
	/* Reports the cell's address. */
	return (unsigned char *)block + block->first_offset + (size_t)index * block->cell_size;
}

/* The block of the young pool at an index. */
static __inline struct vm_block *
heap_pool_block(
	const struct vm_heap *heap,
	uint32_t index)
{
	/* The pool's blocks follow each other. */
	return (struct vm_block *)(heap->young_base + (uintptr_t)index * VM_BLOCK_SIZE);
}

/* The block of the young pool a word points into, whatever its role, or NULL for a word outside the pool. */
static __inline struct vm_block *
heap_pool_of(
	const struct vm_heap *heap,
	uintptr_t word)
{
	/* One compare over the pool's range. */
	if (word - heap->young_base >= heap->young_size)
		return NULL;

	/* The address rounded down to its block. */
	return (struct vm_block *)(word & ~(uintptr_t)(VM_BLOCK_SIZE - 1U));
}

/* Finds the block a word points into, or NULL when the word is in no block. */
static __inline struct vm_block *
heap_block_of(
	const struct vm_heap *heap,
	uintptr_t word)
{
	struct vm_block *candidate;
	size_t slot;

	/* A block of the young pool, unless it is free. */
	if (word - heap->young_base < heap->young_size) {
		candidate = (struct vm_block *)(word & ~(uintptr_t)(VM_BLOCK_SIZE - 1U));
		if (candidate->role == VM_ROLE_FREE)
			return NULL;
		return candidate;
	}

	/* A heap without blocks has none to find. */
	if (heap->block_set_capacity == 0)
		return NULL;

	/* Probes the set from the hash of the word's 64 KiB region. */
	candidate = (struct vm_block *)(word & ~(uintptr_t)(VM_BLOCK_SIZE - 1U));
	slot = (word / VM_BLOCK_SIZE) & (heap->block_set_capacity - 1U);
	while (heap->block_set[slot] != NULL) {
		/* The region is a block of this heap. */
		if (heap->block_set[slot] == candidate)
			return candidate;

		/* Moves to the next slot of the probe. */
		slot = (slot + 1U) & (heap->block_set_capacity - 1U);
	}

	/* The region is not one of the heap's blocks. */
	return NULL;
}

/* Finds the cell of a large allocation, after its header. */
static __inline struct vm_cell *
heap_large_cell(
	struct vm_large *large)
{
	/* Reports the address after the header. */
	return (struct vm_cell *)((unsigned char *)large + HEAP_LARGE_HEADER);
}

/* Finds the large cell a word points into, by binary search over the sorted list. */
static __inline struct vm_large *
heap_large_of(
	const struct vm_heap *heap,
	uintptr_t word)
{
	struct vm_large *large;
	uintptr_t start;
	size_t low;
	size_t high;
	size_t middle;

	/* Finds the last large cell that starts at or below the word. */
	low = 0;
	high = heap->large_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		start = (uintptr_t)heap_large_cell(heap->large[middle]);
		if (start <= word) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* No large cell starts at or below the word. */
	if (low == 0)
		return NULL;

	/* The word must lie inside that cell. */
	large = heap->large[low - 1U];
	start = (uintptr_t)heap_large_cell(large);
	if (word >= start + large->size)
		return NULL;

	/* Succeeded: the word is inside this large cell. */
	return large;
}

/* Queues a cell that was just marked for tracing. */
static __inline void
heap_queue_cell(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_cell **items;
	size_t capacity;

	/* A string without a buffer refers to no cell, so there is nothing to trace. */
	if (cell->type == &vm_string_type && (((const struct vm_string *)cell)->flags & VM_STRING_BUFFERED) == 0)
		return;

	/* Makes room for the cell when the stack is full; a collector without memory cannot go on. */
	if (heap->mark_count == heap->mark_capacity) {
		capacity = heap->mark_capacity == 0 ? HEAP_MARK_STACK_MIN : heap->mark_capacity * 2U;
		items = realloc(heap->mark_items, capacity * sizeof(*items));
		if (items == NULL) {
			fprintf(stderr, "browser: out of memory while collecting\n");
			abort();
		}
		heap->mark_items = items;
		heap->mark_capacity = capacity;
	}

	/* Queues the cell for tracing. */
	heap->mark_items[heap->mark_count++] = cell;
}

#endif
