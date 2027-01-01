/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "src/libc/heap.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * What every allocation is aligned to.
 *
 * An allocator must return memory that any object may be placed in, which
 * means the strictest alignment the machine asks for of an ordinary type.
 * On x86 that is sixteen: the SSE registers are that wide, and the aligned
 * forms of the instructions that move them fault on anything less.  Eight
 * was enough for as long as nothing put such a type on the heap, which is
 * a thing that holds until it does not: a compiler allocating a thirty-two
 * byte object and clearing it with one aligned store found it.
 */
#define HEAP_ALIGNMENT 16U
#define HEAP_MAGIC 0x42393848U
#define HEAP_FREE 0x46524545U
#define HEAP_USED 0x55534544U

/*
 * The used bytes of a block held in a thread's cache of small blocks
 * (below).  The block stays HEAP_USED, out of the heap's free list and its
 * neighbours' reach, and only the thread that holds it writes its header;
 * a used count above the capacity, which no block in use has, makes a
 * second free of it an error.
 */
#define HEAP_CACHED_USED ((size_t)-1)

/*
 * Each thread keeps freed small blocks, by the size class of their
 * capacity (16 bytes apart up to HEAP_CACHE_LARGEST), and hands them out
 * again without the heap's lock: a program of many threads otherwise
 * takes the one lock for every allocation and every free, and the threads
 * wait on each other for most of the time an allocation takes.  A class
 * keeps at most HEAP_CACHE_DEPTH blocks; a fuller one gives half of them
 * back under one hold of the lock, and an empty one takes
 * HEAP_CACHE_REFILL new blocks under one hold.  A thread's blocks go back
 * to the heap when the thread exits.
 */
#define HEAP_CACHE_LARGEST 512U
#define HEAP_CACHE_CLASSES (HEAP_CACHE_LARGEST / HEAP_ALIGNMENT)
#define HEAP_CACHE_DEPTH 32U
#define HEAP_CACHE_REFILL 8U

/* How many blocks of a power-of-two free list an allocation looks at before it takes the next list. */
#define HEAP_FIT_LOOKS 16U

/*
 * The free memory in pages a heap may hold before it gives some back: the
 * bytes in use divided by the first, and at the most the second times that.
 */
#ifndef HEAP_DISCARD_SHARE
#define HEAP_DISCARD_SHARE 16U
#define HEAP_DISCARD_MOST 4U
#endif

struct heap_block {
	uint32_t magic;
	uint32_t state;
	size_t capacity;
	/*
	 * In a block in use, the bytes asked for.  In a free block, how many of
	 * its bytes may be in memory: what was in use and has not been given back
	 * since (an estimate once the block was cut, never more than the capacity).
	 */
	size_t used;
	struct heap_block *previous_physical;
	struct heap_block *next_physical;
	struct heap_block *previous_free;
	struct heap_block *next_free;
};

/* The two uses of a mapping the heap took for itself. */
enum heap_segment_kind {
	/* Holds many blocks, small ones, that are joined and split like the grown memory's. */
	HEAP_SEGMENT_SHARED = 1,
	/* Holds one block, taken for one large request, and goes back whole. */
	HEAP_SEGMENT_DEDICATED = 2
};

/*
 * One mapping the heap took for itself.
 *
 * The heap keeps these in a table ordered by address, so that a pointer is
 * judged without reading the memory it points to: only a pointer inside a
 * mapping of the table, or inside the grown memory, may have a header.  The
 * blocks of a mapping lie from its first block to its end.
 */
struct heap_segment {
	uint8_t *map_begin;
	uint8_t *map_end;
	struct heap_block *first;
	unsigned kind;
};

/* One thread's cache of small blocks of the active heap. */
struct heap_cache {
	/* The heap generation the blocks belong to; 0 before the first use. */
	unsigned long generation;
	/*
	 * Each class's blocks, chained through the free-list link of their
	 * headers (a block in use has no other use for it), so that a cached
	 * block's bytes stay as its last owner left them.
	 */
	struct heap_block *head[HEAP_CACHE_CLASSES];
	unsigned count[HEAP_CACHE_CLASSES];
	/*
	 * The change in the bytes in use that the thread made without the
	 * lock, given to the heap's count at the next hold of it.  A cached
	 * block counts no bytes (its used is HEAP_CACHED_USED).
	 */
	long bytes_delta;
};

static struct heap_allocator default_heap;
static struct heap_allocator *active_heap = &default_heap;

/*
 * The active heap's generation: a new one each time the active heap is
 * set or reset, so that a thread drops the blocks of a heap that no longer
 * holds them.  Starts at 1, so that a cache's 0 never matches.
 */
static volatile unsigned long active_generation = 1UL;

/* The calling thread's cache. */
static _Thread_local struct heap_cache thread_cache;

static int block_in_range(const uint8_t *low, const uint8_t *high, const struct heap_block *block);
static int block_in_brk(const struct heap_allocator *heap, const struct heap_block *block);
static struct heap_block *pointer_block(const struct heap_allocator *heap, void *pointer);
static int block_is_counted(const struct heap_allocator *heap, const struct heap_block *block);
static size_t touched_share(const struct heap_block *block, size_t part);
static void note_retaken(struct heap_allocator *heap, const struct heap_block *block, size_t capacity);
static void discard_free(struct heap_allocator *heap);
static void discard_limit_update(struct heap_allocator *heap);
static void discard_block(struct heap_allocator *heap, struct heap_block *block);
static int extend_heap(struct heap_allocator *heap, size_t minimum, int allow_segment);
static int extend_brk(struct heap_allocator *heap, size_t minimum);
static int segment_create_shared(struct heap_allocator *heap, size_t minimum);
static void shared_block_freed(struct heap_allocator *heap, struct heap_block *block);
static int segment_is_whole_free(const struct heap_segment *segment);
static void trim_brk(struct heap_allocator *heap);
static int extend_last_block(struct heap_allocator *heap, struct heap_block *block, size_t capacity);
static struct heap_block *take_previous_free(struct heap_allocator *heap, struct heap_block *block, size_t capacity, size_t size);
static void account_resize(struct heap_allocator *heap, size_t old_used, size_t size);
static size_t segment_find(const struct heap_allocator *heap, const uint8_t *address);
static size_t segment_insert_position(const struct heap_allocator *heap, const uint8_t *begin);
static void segment_insert(struct heap_allocator *heap, uint8_t *begin, uint8_t *end, struct heap_block *first, unsigned kind);
static void segment_remove(struct heap_allocator *heap, size_t index);
static int segment_reserve(struct heap_allocator *heap);
static void segment_release_all(struct heap_allocator *heap);
static void *block_publish(struct heap_allocator *heap, struct heap_block *block, size_t requested);
static void *dedicated_alloc(struct heap_allocator *heap, size_t capacity, size_t alignment, size_t requested);
static void *alloc_block(struct heap_allocator *heap, size_t size, int *zeroed);
static void dedicated_free(struct heap_allocator *heap, size_t index, struct heap_block *block);
static int dedicated_resize(struct heap_allocator *heap, size_t index, struct heap_block *block, size_t size, size_t capacity);
static int validate_chain(const struct heap_allocator *heap, struct heap_block *first, const uint8_t *low, const uint8_t *high, size_t *used, size_t *cached, size_t *free_count, struct heap_block **last);
static int chain_contains(struct heap_block *first, const struct heap_block *wanted);
static unsigned free_bin(size_t capacity);
static struct heap_block *first_free(const struct heap_allocator *heap);
static struct heap_block *first_free_from(const struct heap_allocator *heap, unsigned bin);
static struct heap_block *next_free(const struct heap_allocator *heap, const struct heap_block *block);
static struct heap_block *find_free(struct heap_allocator *heap, size_t capacity);
static struct heap_cache *cache_for_heap(void);
static unsigned cache_class(size_t capacity);
static void *cache_take(size_t size);
static int cache_put(void *pointer);
static struct heap_block *cache_judge(void *pointer);
static void *cache_realloc(void *pointer, size_t size);
static void cache_return(struct heap_cache *cache, unsigned class_index, unsigned keep);

#ifdef KERN_KERNEL_HEAP_TRACE
/* Private kernel builds override this hook with a non-allocating ring writer. */
__attribute__((weak)) void
__heap_trace_pointer_walk(void *pointer, void *caller)
{
	(void)pointer;
	(void)caller;
}

/*
 * Linear physical-chain validation for the private kernel provenance build.
 * Check the expected in-range address before dereferencing each link, so a
 * cycle or foreign link is reported without following it indefinitely.
 */
int
heap_allocator_trace_validate(const struct heap_allocator *heap)
{
	const struct heap_block *block;
	const struct heap_block *free_block;
	const struct heap_block *previous;
	const struct heap_block *previous_free;
	uintptr_t expected;
	uintptr_t end;
	size_t block_limit;
	size_t free_count;
	size_t free_steps;
	size_t physical_steps;
	size_t used;
	size_t header;

	if (heap->begin == NULL)
		return heap->first == NULL;
	header = (sizeof(struct heap_block) + HEAP_ALIGNMENT - 1U) &
	    ~(size_t)(HEAP_ALIGNMENT - 1U);
	expected = (uintptr_t)heap->begin;
	end = (uintptr_t)heap->end;
	previous = NULL;
	used = 0;
	free_count = 0;
	physical_steps = 0;
	block_limit = (end - expected) / header + 1U;
	for (block = heap->first; block != NULL; block = block->next_physical) {
		if (++physical_steps > block_limit)
			return 0;
		if ((uintptr_t)block != expected || expected > end ||
		    expected % HEAP_ALIGNMENT != 0 ||
		    end - expected < header)
			return 0;
		if (block->magic != HEAP_MAGIC ||
		    block->previous_physical != previous ||
		    block->capacity > end - expected - header ||
		    block->used > block->capacity)
			return 0;
		if (block->state != HEAP_FREE && block->state != HEAP_USED)
			return 0;
		if (block->state == HEAP_USED)
			used += block->used;
		else
			free_count++;
		expected += header + block->capacity;
		previous = block;
	}
	if (expected != end || used != heap->current_bytes)
		return 0;
	previous_free = NULL;
	free_steps = 0;
	for (free_block = first_free(heap); free_block != NULL;
	     free_block = next_free(heap, free_block)) {
		int found = 0;
		if (free_block->previous_free == NULL)
			previous_free = NULL;
		if (++free_steps > block_limit || free_steps > free_count)
			return 0;
		physical_steps = 0;
		for (block = heap->first; block != NULL;
		     block = block->next_physical) {
			if (++physical_steps > block_limit)
				return 0;
			if (block == free_block) {
				found = 1;
				break;
			}
		}
		if (!found || free_block->state != HEAP_FREE ||
		    free_block->previous_free != previous_free)
			return 0;
		previous_free = free_block;
	}
	return free_steps == free_count;
}
#endif

__attribute__((weak)) void __libc_heap_lock(void) { }
__attribute__((weak)) void __libc_heap_unlock(void) { }

static size_t
aligned_size(size_t size)
{
	if (size > SIZE_MAX - (HEAP_ALIGNMENT - 1U))
		return 0;

	/* The mask is as wide as the size: an unsigned int mask would cut a size of 4 GiB or more. */
	return (size + HEAP_ALIGNMENT - 1U) & ~(size_t)(HEAP_ALIGNMENT - 1U);
}

static size_t
block_header_size(void)
{
	return aligned_size(sizeof(struct heap_block));
}

static uint8_t *
block_payload(struct heap_block *block)
{
	return (uint8_t *)block + block_header_size();
}

/*
 * Returns the list of free blocks a capacity belongs in: one list for each
 * capacity up to HEAP_SMALL_BIN_LARGEST, so that the first block of a list
 * fits any request of its size, then one for each power of two above.
 */
static unsigned
free_bin(
	size_t capacity)
{
	unsigned top;

	/* A small capacity has a list of its own. */
	if (capacity <= HEAP_SMALL_BIN_LARGEST) {
		if (capacity < HEAP_ALIGNMENT)
			return 0U;
		return (unsigned)(capacity / HEAP_ALIGNMENT) - 1U;
	}

	/* A larger one shares the list of its highest bit (1 KiB to 2 KiB is the first). */
	top = 63U - (unsigned)__builtin_clzll((unsigned long long)capacity);
	return HEAP_SMALL_BINS + (top - 10U);
}

static void
remove_free(struct heap_allocator *heap, struct heap_block *block)
{
	unsigned bin;

	if (block_is_counted(heap, block))
		heap->touched_bytes -= block->used;
	bin = free_bin(block->capacity);
	if (block->previous_free != NULL)
		block->previous_free->next_free = block->next_free;
	else
		heap->free_bins[bin] = block->next_free;
	if (block->next_free != NULL)
		block->next_free->previous_free = block->previous_free;
	block->previous_free = NULL;
	block->next_free = NULL;

	/* An emptied list is marked empty. */
	if (heap->free_bins[bin] == NULL)
		heap->free_bin_map[bin / 64U] &= ~((uint64_t)1 << (bin % 64U));
}

static void
insert_free(struct heap_allocator *heap, struct heap_block *block)
{
	unsigned bin;

	if (block_is_counted(heap, block))
		heap->touched_bytes += block->used;
	bin = free_bin(block->capacity);
	block->previous_free = NULL;
	block->next_free = heap->free_bins[bin];
	if (heap->free_bins[bin] != NULL)
		heap->free_bins[bin]->previous_free = block;
	heap->free_bins[bin] = block;
	heap->free_bin_map[bin / 64U] |= (uint64_t)1 << (bin % 64U);
}

/* Returns the first free block of the lowest nonempty list, or NULL. */
static struct heap_block *
first_free(
	const struct heap_allocator *heap)
{
	return first_free_from(heap, 0U);
}

/* Returns the first free block of the lowest nonempty list from a list on, or NULL. */
static struct heap_block *
first_free_from(
	const struct heap_allocator *heap,
	unsigned bin)
{
	for (; bin < HEAP_FREE_BINS; bin++) {
		if (heap->free_bins[bin] != NULL)
			return heap->free_bins[bin];
	}
	return NULL;
}

/* Returns the free block after one, through the lists in order, or NULL. */
static struct heap_block *
next_free(
	const struct heap_allocator *heap,
	const struct heap_block *block)
{
	unsigned bin;

	if (block->next_free != NULL)
		return block->next_free;
	for (bin = free_bin(block->capacity) + 1U; bin < HEAP_FREE_BINS; bin++) {
		if (heap->free_bins[bin] != NULL)
			return heap->free_bins[bin];
	}
	return NULL;
}

/*
 * Finds a free block with at least a capacity: the first block of the
 * capacity's own list when it is a small one, else the first that fits in
 * its power-of-two list, else the first block of the next nonempty list
 * (every block there is larger).  Returns NULL when none fits.
 */
static struct heap_block *
find_free(
	struct heap_allocator *heap,
	size_t capacity)
{
	struct heap_block *block;
	unsigned bin;
	unsigned word;
	unsigned looked;
	uint64_t bits;

	/*
	 * The capacity's own list: its first block for a small capacity, else
	 * the first that fits among the first few (a power-of-two list may
	 * hold many blocks too small; the next list is sure to fit).
	 */
	bin = free_bin(capacity);
	looked = 0U;
	for (block = heap->free_bins[bin]; block != NULL && looked < HEAP_FIT_LOOKS;
	     block = block->next_free) {
		if (block->capacity >= capacity)
			return block;
		looked++;
	}

	/* The next nonempty list above it, through the map. */
	bin++;
	while (bin < HEAP_FREE_BINS) {
		word = bin / 64U;
		bits = heap->free_bin_map[word] & (~(uint64_t)0 << (bin % 64U));
		if (bits != 0U) {
			bin = word * 64U + (unsigned)__builtin_ctzll((unsigned long long)bits);
			if (bin >= HEAP_FREE_BINS)
				return NULL;
			return heap->free_bins[bin];
		}
		bin = (word + 1U) * 64U;
	}

	/* No free block is large enough. */
	return NULL;
}

/*
 * Cuts a block after a capacity and makes what follows a free block, of which
 * at most touched bytes may be in memory.  Returns the free block, or NULL
 * when the rest is too small for one.
 */
static struct heap_block *
split_block(struct heap_allocator *heap, struct heap_block *block, size_t capacity, size_t touched)
{
	struct heap_block *tail;
	size_t header = block_header_size();

	if (capacity > block->capacity ||
	    block->capacity - capacity < header + HEAP_ALIGNMENT)
		return NULL;
	tail = (struct heap_block *)(block_payload(block) + capacity);
	tail->magic = HEAP_MAGIC;
	tail->state = HEAP_FREE;
	tail->capacity = block->capacity - capacity - header;
	tail->used = touched < tail->capacity ? touched : tail->capacity;
	tail->previous_physical = block;
	tail->next_physical = block->next_physical;
	if (tail->next_physical != NULL)
		tail->next_physical->previous_physical = tail;
	else if (block_in_brk(heap, tail))
		heap->last = tail;
	tail->previous_free = NULL;
	tail->next_free = NULL;
	block->next_physical = tail;
	block->capacity = capacity;
	insert_free(heap, tail);
	return tail;
}

/*
 * Joins the free block after a block to it.  Returns how many of the bytes
 * that gives the block may be in memory, 0 when nothing was joined.
 */
static size_t
merge_with_next(struct heap_allocator *heap, struct heap_block *block)
{
	struct heap_block *next = block->next_physical;
	size_t touched;

	if (next == NULL || next->state != HEAP_FREE)
		return 0;
	remove_free(heap, next);
	touched = block_header_size() + next->used;

	/* A free block leaves its list while its capacity, and so its list, changes. */
	if (block->state == HEAP_FREE)
		remove_free(heap, block);
	block->capacity += block_header_size() + next->capacity;
	if (block->state == HEAP_FREE) {
		block->used += touched;
		insert_free(heap, block);
	}

	block->next_physical = next->next_physical;
	if (block->next_physical != NULL)
		block->next_physical->previous_physical = block;
	else if (block_in_brk(heap, block))
		heap->last = block;
	next->magic = 0;
	return touched;
}

/* Returns whether a free block is large enough that its pages are counted and given back. */
static int
block_is_counted(
	const struct heap_allocator *heap,
	const struct heap_block *block)
{
	/* A heap that cannot give pages back counts none. */
	if (heap->ops == NULL || heap->ops->discard == NULL)
		return 0;
	if (block->capacity < heap->ops->discard_minimum)
		return 0;
	return 1;
}

/*
 * Returns how many of a part's bytes may be in memory when the part is cut
 * from a free block: the block's count in proportion to the part.
 */
static size_t
touched_share(
	const struct heap_block *block,
	size_t part)
{
	uint64_t share;

	/* All or nothing needs no proportion. */
	if (block->used == 0)
		return 0;
	if (block->used == block->capacity)
		return part;

	/* The proportion in kibibytes, so that the product fits; a kibibyte is never lost. */
	share = (uint64_t)(part / 1024U + 1U) * (uint64_t)(block->used / 1024U + 1U);
	share = share / (uint64_t)(block->capacity / 1024U + 1U) + 1U;
	return (size_t)share * 1024U;
}

/*
 * Counts the bytes an allocation takes again from pages that were given back,
 * before it takes the block off its list.  The end of the grown memory is left
 * out: what is untouched there was never given back.
 */
static void
note_retaken(
	struct heap_allocator *heap,
	const struct heap_block *block,
	size_t capacity)
{
	size_t touched;

	/* Only a counted block whose pages went back holds any. */
	if (heap->discarded_bytes == 0 || block == heap->last)
		return;
	if (!block_is_counted(heap, block))
		return;
	touched = touched_share(block, capacity);
	if (touched < capacity)
		heap->retaken_bytes += capacity - touched;
}

/*
 * Sets how many bytes of free memory in pages the heap may hold.
 *
 * The least is the amount to keep, or a share of the bytes in use when that is
 * more.  When half or more of what the last round gave back was allocated
 * again, the limit doubles, up to HEAP_DISCARD_MOST times the least: a program
 * that fills and empties the same memory over and over then keeps it.  When
 * less was, the limit comes back by halves.
 */
static void
discard_limit_update(
	struct heap_allocator *heap)
{
	size_t least;
	size_t limit;

	/* The least the heap may hold. */
	least = heap->current_bytes / HEAP_DISCARD_SHARE;
	if (least < heap->ops->discard_keep)
		least = heap->ops->discard_keep;

	/* The last round is judged once: up when it was for nothing, down when it was not. */
	limit = heap->touched_limit;
	if (heap->discarded_bytes != 0) {
		if (heap->retaken_bytes >= heap->discarded_bytes / 2U)
			limit *= 2U;
		else
			limit /= 2U;
		heap->discarded_bytes = 0;
		heap->retaken_bytes = 0;
	}

	/* Between the least and its most. */
	if (limit < least)
		limit = least;
	if (limit > least * HEAP_DISCARD_MOST)
		limit = least * HEAP_DISCARD_MOST;
	heap->touched_limit = limit;
}

/* Gives back the whole pages of a free block; its header and the edges stay. */
static void
discard_block(
	struct heap_allocator *heap,
	struct heap_block *block)
{
	uintptr_t begin;
	uintptr_t end;
	uintptr_t page;
	size_t size;
	int error;

	/* The whole pages between the header and the next block. */
	page = heap->ops->page_size;
	begin = ((uintptr_t)block_payload(block) + page - 1U) & ~(page - 1U);
	end = ((uintptr_t)block_payload(block) + block->capacity) & ~(page - 1U);
	if (end <= begin)
		return;
	size = (size_t)(end - begin);

	/* A range the system keeps (a locked page, for one) counts as given back too: it is not asked about again until it is used. */
	error = heap->ops->discard(heap->ops->context, (void *)begin, size);
	heap->touched_bytes -= block->used;
	if (error == 0)
		heap->discarded_bytes += block->used < size ? block->used : size;
	block->used = block->capacity - size;
	heap->touched_bytes += block->used;
}

/*
 * Gives pages of large free blocks back to the system when the heap holds
 * more of them than its limit, down to half of the limit, the largest blocks
 * first.  The blocks stay free and the memory stays committed, so that a later
 * allocation takes them as before and no store in them can fail.
 */
static void
discard_free(
	struct heap_allocator *heap)
{
	struct heap_block *block;
	size_t target;
	unsigned lowest;
	unsigned bin;

	/* Nothing to do below the mark, which is where nearly every free ends. */
	if (heap->touched_bytes <= heap->touched_mark)
		return;

	/* The limit follows the bytes in use and what the last round achieved. */
	discard_limit_update(heap);
	heap->touched_mark = heap->touched_limit;
	if (heap->touched_bytes <= heap->touched_mark)
		return;

	/* From the largest list down, each block with enough to give back. */
	target = heap->touched_limit / 2U;
	lowest = free_bin(heap->ops->discard_minimum);
	bin = HEAP_FREE_BINS;
	while (bin > lowest) {
		bin--;
		for (block = heap->free_bins[bin]; block != NULL; block = block->next_free) {
			if (block->used < heap->ops->discard_minimum)
				continue;
			discard_block(heap, block);
			if (heap->touched_bytes <= target)
				return;
		}
	}

	/*
	 * What is left lies in pieces too small to give back.  Another round
	 * waits until as much again was freed, or each free would look at every
	 * block once more.
	 */
	if (heap->touched_mark < heap->touched_bytes + target)
		heap->touched_mark = heap->touched_bytes + target;
}

/*
 * Returns whether a block lies in the memory the heap grows at its end, as
 * opposed to a mapping of its own.
 */
static int
block_in_brk(
	const struct heap_allocator *heap,
	const struct heap_block *block)
{
	const uint8_t *bytes;

	/* Measures the block's address against the grown memory. */
	bytes = (const uint8_t *)block;
	if (bytes < heap->begin)
		return 0;
	if (bytes >= heap->end)
		return 0;

	/* The block is in the grown memory. */
	return 1;
}

/*
 * Returns whether a block header lies wholly inside a range at an aligned
 * address, so that its fields may be read.
 */
static int
block_in_range(
	const uint8_t *low,
	const uint8_t *high,
	const struct heap_block *block)
{
	const uint8_t *bytes;
	size_t header;

	/* Measures a header against the address. */
	bytes = (const uint8_t *)block;
	header = block_header_size();

	/* Refuses an address before the range or too near its end for a header. */
	if (bytes < low)
		return 0;
	if (bytes >= high)
		return 0;
	if ((size_t)(high - bytes) < header)
		return 0;

	/* Refuses an address no block could start at. */
	if ((uintptr_t)bytes % HEAP_ALIGNMENT != 0)
		return 0;

	/* A header fits here and may be read. */
	return 1;
}

/*
 * Returns the block whose payload a pointer is, or NULL for a pointer the
 * heap never returned.
 *
 * The header before the pointer must carry the magic, and its neighbours must
 * point back at it: the previous block's next and the next block's previous
 * are the block itself, and a block with no neighbour on a side is the first
 * or the last.  A block merged into another has lost its magic, so a stale
 * pointer is refused as well.  This asks the same question as a walk of the
 * whole chain did, without the walk: that made every free and realloc cost
 * time in proportion to the number of blocks (BUG-033).
 */
static struct heap_block *
pointer_block(
	const struct heap_allocator *heap,
	void *pointer)
{
	struct heap_block *block;
	struct heap_block *previous;
	struct heap_block *next;
	struct heap_block *first;
	const struct heap_segment *segment;
	const uint8_t *low;
	const uint8_t *high;
	uint8_t *bytes;
	size_t header;
	size_t index;
	size_t room;
	int inside;
	int in_brk;

	/* Refuses a pointer when there is no heap to hold it. */
	if (heap == NULL || pointer == NULL || heap->begin == NULL)
		return NULL;

	/* Finds what holds the pointer: the grown memory, or a mapping of the table. */
	bytes = pointer;
	header = block_header_size();
	segment = NULL;
	in_brk = 0;
	if (bytes >= heap->begin && bytes < heap->end) {
		in_brk = 1;
		low = heap->begin;
		high = heap->end;
		first = heap->first;
	} else {
		index = segment_find(heap, bytes);
		if (index == heap->segment_count)
			return NULL;
		segment = &heap->segments[index];
		low = (const uint8_t *)segment->first;
		high = segment->map_end;
		first = segment->first;
	}

	/* Refuses a pointer that cannot follow a header inside what holds it. */
	if (bytes < low + header)
		return NULL;

	/* Refuses a pointer whose header is not a block's. */
	block = (struct heap_block *)(bytes - header);
	inside = block_in_range(low, high, block);
	if (!inside)
		return NULL;
	if (block->magic != HEAP_MAGIC)
		return NULL;

	/* Refuses a block the previous one does not lead to. */
	previous = block->previous_physical;
	if (previous == NULL) {
		if (block != first)
			return NULL;
	} else {
		inside = block_in_range(low, high, previous);
		if (!inside)
			return NULL;
		if (previous->next_physical != block)
			return NULL;
	}

	/* Refuses a block the next one does not lead back from. */
	next = block->next_physical;
	if (next == NULL) {
		if (in_brk) {
			if (block != heap->last)
				return NULL;
		} else {
			/* The last block of a mapping reaches the mapping's end. */
			room = (size_t)(high - (const uint8_t *)block);
			if (block->capacity != room - header)
				return NULL;
		}
	} else {
		inside = block_in_range(low, high, next);
		if (!inside)
			return NULL;
		if (next->previous_physical != block)
			return NULL;
	}

	/* The block is in the chain. */
	return block;
}

/*
 * Returns the index of the mapping that holds an address, or the count of
 * mappings when none does.
 */
static size_t
segment_find(
	const struct heap_allocator *heap,
	const uint8_t *address)
{
	size_t low;
	size_t high;
	size_t middle;
	size_t index;

	/* Finds the first mapping that starts after the address. */
	low = 0;
	high = heap->segment_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (heap->segments[middle].map_begin <= address)
			low = middle + 1U;
		else
			high = middle;
	}

	/* No mapping starts at or before the address. */
	if (low == 0)
		return heap->segment_count;

	/* The mapping before it holds the address when it reaches it. */
	index = low - 1U;
	if (address < heap->segments[index].map_end)
		return index;
	return heap->segment_count;
}

/* Returns the index a mapping that starts at an address takes in the table. */
static size_t
segment_insert_position(
	const struct heap_allocator *heap,
	const uint8_t *begin)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Finds the first mapping that starts after the address. */
	low = 0;
	high = heap->segment_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (heap->segments[middle].map_begin <= begin)
			low = middle + 1U;
		else
			high = middle;
	}
	return low;
}

/*
 * Adds a mapping to the table.  The table has room: segment_reserve() made
 * it before the mapping was taken, so that taking one never fails here.
 */
static void
segment_insert(
	struct heap_allocator *heap,
	uint8_t *begin,
	uint8_t *end,
	struct heap_block *first,
	unsigned kind)
{
	size_t position;
	size_t after;

	/* Opens a place for the entry, after the mappings that start before it. */
	position = segment_insert_position(heap, begin);
	after = heap->segment_count - position;
	memmove(&heap->segments[position + 1U], &heap->segments[position],
		after * sizeof(heap->segments[0]));

	/* Writes the entry. */
	heap->segments[position].map_begin = begin;
	heap->segments[position].map_end = end;
	heap->segments[position].first = first;
	heap->segments[position].kind = kind;
	heap->segment_count++;
}

/* Takes the entry at an index out of the table. */
static void
segment_remove(
	struct heap_allocator *heap,
	size_t index)
{
	size_t after;

	/* Closes the gap the entry leaves. */
	after = heap->segment_count - index - 1U;
	memmove(&heap->segments[index], &heap->segments[index + 1U],
		after * sizeof(heap->segments[0]));
	heap->segment_count--;
}

/*
 * Makes room for one more entry in the table, growing it into memory of its
 * own when it is full.  It reports 1 when there is room.
 *
 * It is called before a mapping is taken, so that a mapping that was taken
 * always finds its place in the table and no failure has to undo it.  An old
 * table that cannot be given back is simply left behind.
 */
static int
segment_reserve(
	struct heap_allocator *heap)
{
	const struct heap_memory_ops *ops;
	struct heap_segment *table;
	void *start;
	size_t wanted;
	size_t mapped;
	size_t entries;
	int error;

	/* A table with a free entry needs nothing. */
	if (heap->segment_count < heap->segment_capacity)
		return 1;

	/* Refuses when the heap has no memory of its own to take. */
	ops = heap->ops;
	if (ops == NULL)
		return 0;

	/* The first table is a page, and each later one is twice the one before. */
	wanted = ops->page_size;
	if (heap->segment_table_bytes != 0) {
		if (heap->segment_table_bytes > SIZE_MAX / 2U)
			return 0;
		wanted = heap->segment_table_bytes * 2U;
	}

	/* Takes the memory of the new table. */
	start = NULL;
	mapped = ops->map(ops->context, wanted, &start);
	if (mapped == 0 || start == NULL)
		return 0;
	if (mapped < wanted) {
		(void)ops->unmap(ops->context, start, mapped);
		return 0;
	}

	/* Moves the entries over and gives the old table back. */
	table = start;
	entries = mapped / sizeof(struct heap_segment);
	if (heap->segment_count != 0)
		memcpy(table, heap->segments, heap->segment_count * sizeof(table[0]));
	if (heap->segments != NULL) {
		error = ops->unmap(ops->context, heap->segments, heap->segment_table_bytes);
		(void)error;
	}
	heap->segments = table;
	heap->segment_capacity = entries;
	heap->segment_table_bytes = mapped;
	return 1;
}

/*
 * Gives back every mapping of the heap, and its table, as far as the system
 * takes them.  The heap forgets them either way.
 */
static void
segment_release_all(
	struct heap_allocator *heap)
{
	const struct heap_memory_ops *ops;
	size_t index;
	int error;

	/* A heap with no memory of its own holds no mappings. */
	ops = heap->ops;
	if (ops == NULL)
		return;

	/* Gives back each mapping, then the table. */
	for (index = 0; index < heap->segment_count; index++) {
		error = ops->unmap(ops->context, heap->segments[index].map_begin,
				   (size_t)(heap->segments[index].map_end - heap->segments[index].map_begin));
		(void)error;
	}
	if (heap->segments != NULL) {
		error = ops->unmap(ops->context, heap->segments, heap->segment_table_bytes);
		(void)error;
	}
	heap->segments = NULL;
	heap->segment_count = 0;
	heap->segment_capacity = 0;
	heap->segment_table_bytes = 0;
	heap->spare = NULL;
}

void
heap_allocator_init(struct heap_allocator *heap, void *base, size_t size)
{
	uintptr_t raw = (uintptr_t)base;
	uintptr_t aligned;
	size_t skipped;
	size_t usable;

	if (heap == NULL)
		return;
	memset(heap, 0, sizeof(*heap));
	heap->original_base = base;
	heap->original_size = size;
	heap->fail_after = SIZE_MAX;
	if (base == NULL || raw > UINTPTR_MAX - (HEAP_ALIGNMENT - 1U))
		return;
	aligned = (raw + HEAP_ALIGNMENT - 1U) &
		~(uintptr_t)(HEAP_ALIGNMENT - 1U);
	skipped = (size_t)(aligned - raw);
	if (skipped > size)
		return;
	usable = (size - skipped) & ~(size_t)(HEAP_ALIGNMENT - 1U);
	if (usable < block_header_size() + HEAP_ALIGNMENT ||
	    usable > UINTPTR_MAX - aligned)
		return;
	heap->begin = (uint8_t *)aligned;
	__atomic_store_n(&heap->end, heap->begin + usable, __ATOMIC_RELEASE);
	heap->first = (struct heap_block *)heap->begin;
	heap->first->magic = HEAP_MAGIC;
	heap->first->state = HEAP_FREE;
	heap->first->capacity = usable - block_header_size();
	heap->first->used = 0;
	heap->first->previous_physical = NULL;
	heap->first->next_physical = NULL;
	heap->first->previous_free = NULL;
	heap->first->next_free = NULL;
	heap->last = heap->first;
	heap->brk_floor = heap->begin + usable;
	insert_free(heap, heap->first);
}

void
heap_allocator_reset(struct heap_allocator *heap)
{
	void *base;
	size_t size;
	size_t failure;
	heap_grow_fn grow;
	void *grow_context;
	const struct heap_memory_ops *ops;

	if (heap == NULL)
		return;

	/* Gives back the mappings first: the heap forgets them. */
	segment_release_all(heap);
	ops = heap->ops;
	base = heap->original_base;
	size = heap->original_size;
	failure = heap->fail_after;
	grow = heap->grow;
	grow_context = heap->grow_context;
	heap_allocator_init(heap, base, size);
	heap->fail_after = failure;
	heap->grow = grow;
	heap->grow_context = grow_context;
	heap->ops = ops;
}

void
heap_allocator_set_failure_after(struct heap_allocator *heap,
				       size_t successful_allocations)
{
	if (heap == NULL)
		return;
	heap->fail_after = successful_allocations;
	heap->successful_allocations = 0;
}

void
heap_allocator_set_observer(struct heap_allocator *heap,
				  heap_observer_fn observer,
				  void *context)
{
	if (heap == NULL)
		return;
	heap->observer = observer;
	heap->observer_context = context;
}

void
heap_allocator_set_grow(struct heap_allocator *heap,
			      heap_grow_fn grow, void *context)
{
	if (heap == NULL)
		return;
	heap->grow = grow;
	heap->grow_context = context;
}

/*
 * Gives the heap the memory it may take beyond its end.
 *
 * It is set before the heap is used.  A heap without it grows at its end and
 * nowhere else.
 */
void
heap_allocator_set_memory_ops(
	struct heap_allocator *heap,
	const struct heap_memory_ops *ops)
{
	/* Remembers the operations. */
	if (heap == NULL)
		return;
	heap->ops = ops;
}

/*
 * Grows the heap by at least a minimum, at its end or, when the end cannot
 * grow and the caller allows it, in a mapping of its own.  It reports 1 when
 * the heap grew.
 */
static int
extend_heap(
	struct heap_allocator *heap,
	size_t minimum,
	int allow_segment)
{
	int grown;

	/* Tries the end of the heap first. */
	grown = extend_brk(heap, minimum);
	if (grown)
		return 1;

	/* A caller that may be given memory elsewhere takes a mapping for small blocks. */
	if (!allow_segment)
		return 0;
	return segment_create_shared(heap, minimum);
}

/*
 * Takes a mapping for small blocks and makes it one free block.  It reports 1
 * when the heap has the memory.
 *
 * The mapping is at least the size a mapping of small blocks is meant to be,
 * and larger when the request needs it.
 */
static int
segment_create_shared(
	struct heap_allocator *heap,
	size_t minimum)
{
	const struct heap_memory_ops *ops;
	struct heap_block *block;
	uint8_t *start;
	void *mapped_start;
	size_t wanted;
	size_t mapped;
	size_t header;
	int reserved;

	/* Refuses when the heap has no memory of its own to take. */
	ops = heap->ops;
	if (ops == NULL || heap->begin == NULL)
		return 0;

	/* Makes room in the table first, so that the mapping taken has its place. */
	reserved = segment_reserve(heap);
	if (!reserved)
		return 0;

	/* Takes the mapping. */
	wanted = ops->segment_size;
	if (wanted < minimum)
		wanted = minimum;
	mapped_start = NULL;
	mapped = ops->map(ops->context, wanted, &mapped_start);
	if (mapped == 0 || mapped_start == NULL)
		return 0;
	header = block_header_size();
	if (mapped < minimum || mapped < header + HEAP_ALIGNMENT) {
		(void)ops->unmap(ops->context, mapped_start, mapped);
		return 0;
	}

	/* The mapping is one free block, entered in the table and on the lists. */
	start = mapped_start;
	block = (struct heap_block *)start;
	block->magic = HEAP_MAGIC;
	block->state = HEAP_FREE;
	block->capacity = mapped - header;
	block->used = 0;
	block->previous_physical = NULL;
	block->next_physical = NULL;
	block->previous_free = NULL;
	block->next_free = NULL;
	segment_insert(heap, start, start + mapped, block, HEAP_SEGMENT_SHARED);
	insert_free(heap, block);
	return 1;
}

/* Returns whether a mapping of small blocks is one free block. */
static int
segment_is_whole_free(
	const struct heap_segment *segment)
{
	/* One block, and it is free. */
	if (segment->first->state != HEAP_FREE)
		return 0;
	if (segment->first->next_physical != NULL)
		return 0;
	return 1;
}

/*
 * Decides the fate of a mapping of small blocks after a block of it was
 * freed.
 *
 * A mapping that is wholly free goes back to the system, except that one such
 * mapping is kept as the spare: a program that allocates and frees a little
 * past the end of the grown memory would otherwise map and unmap on every
 * round.
 */
static void
shared_block_freed(
	struct heap_allocator *heap,
	struct heap_block *block)
{
	struct heap_segment *segment;
	size_t index;
	size_t spare_index;
	size_t size;
	int error;
	int spare_free;

	/* Only a mapping that is now one free block is a candidate. */
	index = segment_find(heap, (const uint8_t *)block);
	if (index == heap->segment_count)
		return;
	segment = &heap->segments[index];
	if (segment->kind != HEAP_SEGMENT_SHARED)
		return;
	if (!segment_is_whole_free(segment))
		return;

	/* Finds out whether another mapping is already kept, and still wholly free. */
	spare_free = 0;
	if (heap->spare != NULL && heap->spare != segment->map_begin) {
		spare_index = segment_find(heap, heap->spare);
		if (spare_index != heap->segment_count)
			spare_free = segment_is_whole_free(&heap->segments[spare_index]);
	}

	/* This one becomes the spare when there is none to keep. */
	if (!spare_free) {
		heap->spare = segment->map_begin;
		return;
	}

	/* Otherwise it goes back; when the system keeps it, it stays free memory. */
	remove_free(heap, segment->first);
	size = (size_t)(segment->map_end - segment->map_begin);
	error = heap->ops->unmap(heap->ops->context, segment->map_begin, size);
	if (error != 0) {
		insert_free(heap, segment->first);
		return;
	}
	segment_remove(heap, index);
}

/*
 * Gives the system the free end of the grown memory when it is large.
 *
 * When the last block is free and at least the trim threshold, all of it but
 * the amount to keep is given back, in whole pages and never below the
 * memory the heap started with.  What is in the middle of the grown memory
 * stays: a hole there cannot be unmapped without breaking the memory the end
 * grows from.
 */
static void
trim_brk(
	struct heap_allocator *heap)
{
	const struct heap_memory_ops *ops;
	struct heap_block *last;
	size_t amount;
	size_t room;
	size_t page;
	size_t given;

	/* Only a heap with a way to give back, and a large free end, trims. */
	ops = heap->ops;
	if (ops == NULL || ops->shrink == NULL)
		return;
	last = heap->last;
	if (last == NULL)
		return;
	if (last->state != HEAP_FREE)
		return;
	if (last->capacity < ops->trim_threshold)
		return;
	if (last->capacity <= ops->trim_keep)
		return;

	/* Measures what may go: all but the part to keep, within the memory the heap started with. */
	page = ops->page_size;
	amount = last->capacity - ops->trim_keep;
	room = (size_t)(heap->end - heap->brk_floor);
	if (amount > room)
		amount = room;
	amount &= ~(page - 1U);
	if (amount == 0)
		return;

	/* Asks the system to take it. */
	given = ops->shrink(ops->context, heap->end, amount);
	if (given != amount)
		return;

	/* The last block and the heap's end are what is left. */
	remove_free(heap, last);
	last->capacity -= amount;
	if (last->used > last->capacity)
		last->used = last->capacity;
	insert_free(heap, last);
	__atomic_store_n(&heap->end, heap->end - amount, __ATOMIC_RELEASE);
	heap->original_size -= amount;
}

/*
 * Grows the heap's end by at least a minimum.
 *
 * The growth joins the last block when that is free, and otherwise becomes a
 * free block of its own after it.  It reports 1 when the heap grew.
 */
static int
extend_brk(
	struct heap_allocator *heap,
	size_t minimum)
{
	struct heap_block *last;
	struct heap_block *block;
	size_t added;
	size_t header;

	/* Refuses to grow a heap that has no way to grow. */
	if (heap->grow == NULL || heap->end == NULL)
		return 0;

	/* Asks for the memory after the heap's end. */
	added = heap->grow(heap->grow_context, heap->end, minimum);
	if (added < minimum || (added & (HEAP_ALIGNMENT - 1U)) != 0)
		return 0;
	if (added > UINTPTR_MAX - (uintptr_t)heap->end)
		return 0;
	if (heap->original_size > SIZE_MAX - added)
		return 0;

	/* Finds the block the growth follows. */
	last = heap->last;
	if (last == NULL)
		return 0;

	/* A free last block takes the growth into its own capacity. */
	if (last->state == HEAP_FREE) {
		remove_free(heap, last);
		last->capacity += added;
		insert_free(heap, last);
		__atomic_store_n(&heap->end, heap->end + added, __ATOMIC_RELEASE);
		heap->original_size += added;

		/* The heap grew inside its last block. */
		return 1;
	}

	/* Refuses a growth too small to hold a block of its own. */
	header = block_header_size();
	if (added < header + HEAP_ALIGNMENT)
		return 0;

	/* Places a free block over the growth and links it after the last. */
	block = (struct heap_block *)heap->end;
	block->magic = HEAP_MAGIC;
	block->state = HEAP_FREE;
	block->capacity = added - header;
	block->used = 0;
	block->previous_physical = last;
	block->next_physical = NULL;
	block->previous_free = NULL;
	block->next_free = NULL;
	last->next_physical = block;
	heap->last = block;
	insert_free(heap, block);

	/* Moves the heap's end past the new block. */
	__atomic_store_n(&heap->end, heap->end + added, __ATOMIC_RELEASE);
	heap->original_size += added;

	/* The heap grew by a block. */
	return 1;
}

/*
 * Takes a block for heap_allocator_alloc() and heap_allocator_calloc().
 * When zeroed is not NULL, it is set to 1 when the block is the start of a
 * fresh mapping that the system gave already cleared, and to 0 otherwise.
 */
static void *
alloc_block(struct heap_allocator *heap, size_t size, int *zeroed)
{
	struct heap_block *block;
	void *payload;
	size_t requested = size;
	size_t capacity;
	int allow_segment;

	if (zeroed != NULL)
		*zeroed = 0;
	if (heap == NULL)
		return NULL;
	if (size == 0)
		size = 1;
	capacity = aligned_size(size);
	if (capacity == 0 ||
	    heap->successful_allocations >= heap->fail_after) {
		if (requested > heap->largest_failed_allocation)
			heap->largest_failed_allocation = requested;
		return NULL;
	}

	/*
	 * A large block has a mapping of its own.  When the system refuses one,
	 * the free blocks and the end of the grown memory are still tried: the
	 * address space may be too scattered for a large mapping while the grown
	 * memory has room.
	 */
	allow_segment = 1;
	if (heap->ops != NULL && capacity >= heap->ops->map_threshold) {
		payload = dedicated_alloc(heap, capacity, HEAP_ALIGNMENT, requested);
		if (payload != NULL) {
			/* A new mapping reads as zero past the block header. */
			if (zeroed != NULL && heap->ops->map_zeroed)
				*zeroed = 1;
			return payload;
		}
		allow_segment = 0;
	}

	/* A free block, or one the heap grows for the request. */
	block = find_free(heap, capacity);
	if (block == NULL && capacity <= SIZE_MAX - block_header_size() &&
	    extend_heap(heap, capacity + block_header_size(), allow_segment))
		block = find_free(heap, capacity);
	if (block == NULL) {
		if (requested > heap->largest_failed_allocation)
			heap->largest_failed_allocation = requested;
		return NULL;
	}
	note_retaken(heap, block, capacity);
	remove_free(heap, block);
	(void)split_block(heap, block, capacity, touched_share(block, block->capacity - capacity));
	return block_publish(heap, block, requested);
}

void *
heap_allocator_alloc(struct heap_allocator *heap, size_t size)
{
	return alloc_block(heap, size, NULL);
}

/*
 * Makes a block the heap took from its free lists a block in use, counts it,
 * and returns its payload.
 */
static void *
block_publish(
	struct heap_allocator *heap,
	struct heap_block *block,
	size_t requested)
{
	/* The block is in use for the bytes asked for. */
	block->state = HEAP_USED;
	block->used = requested;

	/* Counts the bytes in use and the peak. */
	heap->current_bytes += requested;
	if (heap->current_bytes > heap->peak_bytes)
		heap->peak_bytes = heap->current_bytes;
	heap->successful_allocations++;

	/* Tells the observer. */
	if (heap->observer != NULL)
		heap->observer(heap->observer_context, block_payload(block),
			       requested, KERN_HEAP_ALLOCATED);
	return block_payload(block);
}

void *
heap_allocator_aligned_alloc(struct heap_allocator *heap, size_t alignment,
    size_t size)
{
	struct heap_block *block;
	struct heap_block *aligned_block;
	uint8_t *payload;
	uintptr_t aligned_payload;
	void *dedicated;
	size_t requested = size;
	size_t capacity;
	size_t extension;
	size_t touched;
	int allow_segment;

	if (heap == NULL || alignment == 0 ||
	    (alignment & (alignment - 1U)) != 0)
		return NULL;
	if (alignment <= HEAP_ALIGNMENT)
		return heap_allocator_alloc(heap, size);
	if (size == 0)
		size = 1;
	capacity = aligned_size(size);
	if (capacity == 0 ||
	    heap->successful_allocations >= heap->fail_after)
		goto fail;

	/* A large block has a mapping of its own, aligned inside it. */
	allow_segment = 1;
	if (heap->ops != NULL && capacity >= heap->ops->map_threshold) {
		dedicated = dedicated_alloc(heap, capacity, alignment, requested);
		if (dedicated != NULL)
			return dedicated;
		allow_segment = 0;
	}

	/*
	 * The search starts at the capacity's own list: no block of a list
	 * below it has the room, and a heap may hold very many small ones,
	 * which the search would otherwise read under the heap's lock while
	 * every other thread waits for it.
	 */
retry:
	for (block = first_free_from(heap, free_bin(capacity)); block != NULL;
	     block = next_free(heap, block)) {
		uintptr_t first;
		uintptr_t end;
		size_t prefix;

		payload = block_payload(block);
		if ((uintptr_t)payload > UINTPTR_MAX - (alignment - 1U))
			continue;
		first = ((uintptr_t)payload + alignment - 1U) &
		    ~(uintptr_t)(alignment - 1U);
		prefix = (size_t)(first - (uintptr_t)payload);
		if (prefix != 0 && prefix < block_header_size() + HEAP_ALIGNMENT) {
			size_t minimum = block_header_size() + HEAP_ALIGNMENT;
			size_t missing = minimum - prefix;
			size_t advance;

			if (missing > SIZE_MAX - (alignment - 1U))
				continue;
			advance = (missing + alignment - 1U) &
			    ~(alignment - 1U);
			if (first > UINTPTR_MAX - advance)
				continue;
			first += advance;
		}
		if (first > UINTPTR_MAX - capacity)
			continue;
		end = first + capacity;
		if (end <= (uintptr_t)payload + block->capacity) {
			aligned_payload = first;
			break;
		}
	}
	if (block == NULL) {
		if (capacity > SIZE_MAX - alignment ||
		    capacity + alignment > SIZE_MAX - block_header_size())
			goto fail;
		extension = capacity + alignment + block_header_size();
		if (!extend_heap(heap, extension, allow_segment))
			goto fail;
		goto retry;
	}

	note_retaken(heap, block, capacity);
	remove_free(heap, block);
	touched = touched_share(block, block->capacity);
	payload = block_payload(block);
	if (aligned_payload == (uintptr_t)payload) {
		aligned_block = block;
	} else {
		struct heap_block *next = block->next_physical;
		uint8_t *old_end = payload + block->capacity;

		aligned_block = (struct heap_block *)(aligned_payload -
		    block_header_size());
		block->used = touched_share(block, (size_t)((uint8_t *)aligned_block - payload));
		block->capacity = (size_t)((uint8_t *)aligned_block - payload);
		if (block->used > block->capacity)
			block->used = block->capacity;
		block->next_physical = aligned_block;
		aligned_block->magic = HEAP_MAGIC;
		aligned_block->state = HEAP_FREE;
		aligned_block->capacity = (size_t)(old_end -
		    (uint8_t *)aligned_payload);
		aligned_block->used = aligned_block->capacity;
		aligned_block->previous_physical = block;
		aligned_block->next_physical = next;
		aligned_block->previous_free = NULL;
		aligned_block->next_free = NULL;
		if (next != NULL)
			next->previous_physical = aligned_block;
		else if (block_in_brk(heap, aligned_block))
			heap->last = aligned_block;
		insert_free(heap, block);
	}
	(void)split_block(heap, aligned_block, capacity, touched);
	return block_publish(heap, aligned_block, requested);

fail:
	if (requested > heap->largest_failed_allocation)
		heap->largest_failed_allocation = requested;
	return NULL;
}

void *
heap_allocator_calloc(struct heap_allocator *heap, size_t count, size_t size)
{
	void *pointer;
	size_t total;
	int zeroed;

	if (count != 0 && size > SIZE_MAX / count) {
		if (heap != NULL && SIZE_MAX > heap->largest_failed_allocation)
			heap->largest_failed_allocation = SIZE_MAX;
		return NULL;
	}
	total = count * size;

	/*
	 * A block of a new mapping is already zero: clearing it again would
	 * touch, and so populate, every page of a large block that the program
	 * may use only a little of.
	 */
	pointer = alloc_block(heap, total, &zeroed);
	if (pointer != NULL && !zeroed)
		memset(pointer, 0, total);
	return pointer;
}

void
heap_allocator_free(struct heap_allocator *heap, void *pointer)
{
	struct heap_block *block;
	struct heap_block *previous;
	size_t index;
	int in_brk;

	if (pointer == NULL)
		return;
	if (heap == NULL)
		return;
#ifdef KERN_KERNEL_HEAP_TRACE
	__heap_trace_pointer_walk(pointer, __builtin_return_address(0));
#endif
	block = pointer_block(heap, pointer);
	if (block == NULL || block->state != HEAP_USED ||
	    block->used > block->capacity) {
		heap->errors++;
		return;
	}
	if (heap->observer != NULL)
		heap->observer(heap->observer_context, pointer, block->used,
			       KERN_HEAP_FREED);
	heap->current_bytes -= block->used;

	/* All of a freed block may be in memory. */
	block->used = block->capacity;

	/* A block with a mapping of its own goes back with the mapping. */
	in_brk = block_in_brk(heap, block);
	if (!in_brk) {
		index = segment_find(heap, (const uint8_t *)block);
		if (heap->segments[index].kind == HEAP_SEGMENT_DEDICATED) {
			dedicated_free(heap, index, block);
			return;
		}
	}
	block->used += merge_with_next(heap, block);
	block->state = HEAP_FREE;
	previous = block->previous_physical;
	if (previous != NULL && previous->state == HEAP_FREE) {
		remove_free(heap, previous);
		previous->capacity += block_header_size() + block->capacity;
		previous->used += block_header_size() + block->used;
		previous->next_physical = block->next_physical;
		if (previous->next_physical != NULL)
			previous->next_physical->previous_physical = previous;
		else if (block_in_brk(heap, previous))
			heap->last = previous;
		block->magic = 0;
		block = previous;
	}
	insert_free(heap, block);

	/* A mapping of small blocks that is now empty may go back, and a free end of the grown memory may be given back. */
	if (!in_brk)
		shared_block_freed(heap, block);
	else
		trim_brk(heap);

	/* The pages of what stays free may go back. */
	discard_free(heap);
}

/*
 * Takes a mapping of its own for one large block and returns its payload, or
 * NULL when the request cannot be met.
 *
 * The block takes all of the mapping from its payload to the end of it, so
 * that nothing of the mapping is left over.  When an alignment is asked for,
 * the payload is placed at the first aligned address that leaves room for the
 * header.
 */
static void *
dedicated_alloc(
	struct heap_allocator *heap,
	size_t capacity,
	size_t alignment,
	size_t requested)
{
	const struct heap_memory_ops *ops;
	struct heap_block *block;
	uint8_t *start;
	uint8_t *end;
	uint8_t *payload;
	void *mapped_start;
	size_t header;
	size_t need;
	size_t mapped;
	uintptr_t aligned;
	int reserved;

	/* Measures the mapping, refusing a request whose size cannot be written down. */
	ops = heap->ops;
	header = block_header_size();
	if (capacity > SIZE_MAX - header)
		return NULL;
	need = header + capacity;
	if (alignment > HEAP_ALIGNMENT) {
		if (alignment > SIZE_MAX - need)
			return NULL;
		need += alignment;
	}

	/* Makes room in the table first, so that a mapping taken always has its place. */
	reserved = segment_reserve(heap);
	if (!reserved)
		return NULL;

	/* Takes the mapping. */
	mapped_start = NULL;
	mapped = ops->map(ops->context, need, &mapped_start);
	if (mapped == 0 || mapped_start == NULL)
		return NULL;
	if (mapped < need) {
		(void)ops->unmap(ops->context, mapped_start, mapped);
		return NULL;
	}

	/* Places the payload at its alignment, and the block before it. */
	start = mapped_start;
	end = start + mapped;
	aligned = (uintptr_t)(start + header);
	aligned = (aligned + alignment - 1U) & ~(uintptr_t)(alignment - 1U);
	payload = (uint8_t *)aligned;
	block = (struct heap_block *)(payload - header);

	/* The block is the only one of the mapping and takes it to its end. */
	block->magic = HEAP_MAGIC;
	block->state = HEAP_FREE;
	block->capacity = (size_t)(end - payload);
	block->used = 0;
	block->previous_physical = NULL;
	block->next_physical = NULL;
	block->previous_free = NULL;
	block->next_free = NULL;

	/* Enters the mapping in the table and hands the block out. */
	segment_insert(heap, start, end, block, HEAP_SEGMENT_DEDICATED);
	return block_publish(heap, block, requested);
}

/*
 * Gives back the mapping of a freed block of its own.
 *
 * When the system does not take it back (a locked page, for one), the block
 * stays as free memory of a mapping shared with whatever is allocated next,
 * so nothing is lost and the memory is used again.
 */
static void
dedicated_free(
	struct heap_allocator *heap,
	size_t index,
	struct heap_block *block)
{
	const struct heap_memory_ops *ops;
	struct heap_segment *segment;
	size_t size;
	int error;

	/* Gives the whole mapping back. */
	ops = heap->ops;
	segment = &heap->segments[index];
	size = (size_t)(segment->map_end - segment->map_begin);
	error = ops->unmap(ops->context, segment->map_begin, size);
	if (error != 0) {
		/* The mapping stays: its block is free memory of a shared mapping. */
		segment->kind = HEAP_SEGMENT_SHARED;
		block->state = HEAP_FREE;
		block->used = block->capacity;
		insert_free(heap, block);
		return;
	}

	/* The mapping is gone from the table, and every pointer into it is refused from now on. */
	segment_remove(heap, index);
}

/*
 * Resizes the block of a mapping of its own where it is.  It reports 1 when
 * the block now holds the size, and 0 when it has to move.
 *
 * A smaller block gives back the pages after it; when the system will not,
 * the block keeps what it has, which is still enough.  A larger one asks for
 * the pages that follow it, which only an empty place is given.
 */
static int
dedicated_resize(
	struct heap_allocator *heap,
	size_t index,
	struct heap_block *block,
	size_t size,
	size_t capacity)
{
	const struct heap_memory_ops *ops;
	struct heap_segment *segment;
	uint8_t *payload;
	uint8_t *cut;
	size_t page;
	size_t extra;
	size_t mapped;
	size_t old_used;
	uintptr_t wanted;
	int error;

	/* Measures the block against the pages of its mapping. */
	ops = heap->ops;
	segment = &heap->segments[index];
	payload = block_payload(block);
	page = ops->page_size;
	old_used = block->used;

	/* A block that gets smaller gives back the pages it no longer needs. */
	if (capacity <= block->capacity) {
		wanted = (uintptr_t)(payload + capacity);
		wanted = (wanted + page - 1U) & ~(uintptr_t)(page - 1U);
		cut = (uint8_t *)wanted;
		if (cut < segment->map_end) {
			error = ops->unmap(ops->context, cut, (size_t)(segment->map_end - cut));
			if (error == 0) {
				segment->map_end = cut;
				block->capacity = (size_t)(cut - payload);
			}
		}
		block->used = size;
		account_resize(heap, old_used, size);
		return 1;
	}

	/* A block that gets larger asks for the pages after its mapping. */
	if (capacity > (size_t)(UINTPTR_MAX - (uintptr_t)payload))
		return 0;
	wanted = (uintptr_t)payload + capacity;
	if (wanted > UINTPTR_MAX - (page - 1U))
		return 0;
	wanted = (wanted + page - 1U) & ~(uintptr_t)(page - 1U);
	extra = (size_t)(wanted - (uintptr_t)segment->map_end);
	mapped = ops->map_at(ops->context, segment->map_end, extra);
	if (mapped < extra)
		return 0;

	/* The mapping and its block reach the new end. */
	segment->map_end += mapped;
	block->capacity = (size_t)(segment->map_end - payload);
	block->used = size;
	account_resize(heap, old_used, size);
	return 1;
}

/*
 * Counts a resized block's new bytes in use, in place of its old ones.
 */
static void
account_resize(
	struct heap_allocator *heap,
	size_t old_used,
	size_t size)
{
	/* The bytes in use change by the difference of the sizes. */
	heap->current_bytes = heap->current_bytes - old_used + size;

	/* The peak follows the bytes in use. */
	if (heap->current_bytes > heap->peak_bytes)
		heap->peak_bytes = heap->current_bytes;
}

/*
 * Grows the end of the heap so that a block at the end of it can reach a
 * capacity without moving.
 *
 * The block is the last one, or is followed by a free last one.  The growth
 * becomes a free block after the last, or joins the free last block, and the
 * block takes it.  It reports 1 when the block holds the capacity now, and 0
 * when the heap could not grow or the block is not at the end; nothing has
 * changed then.
 */
static int
extend_last_block(
	struct heap_allocator *heap,
	struct heap_block *block,
	size_t capacity)
{
	struct heap_block *next;
	size_t header;
	size_t have;
	size_t shortfall;
	size_t minimum;
	int grown;

	header = block_header_size();
	next = block->next_physical;

	/* Decides what the growth has to add, by where the block is. */
	if (block == heap->last) {
		/* The growth is a new block after this one, with a header of its own. */
		shortfall = capacity - block->capacity;
		if (shortfall > SIZE_MAX - header)
			return 0;
		minimum = shortfall + header;
	} else if (next != NULL && next == heap->last && next->state == HEAP_FREE) {
		/* The growth joins the free block after this one. */
		have = block->capacity + header + next->capacity;
		if (have >= capacity)
			return 0;
		minimum = capacity - have;
	} else {
		/* The block is not at the end. */
		return 0;
	}

	/* Grows the heap, without taking memory from anywhere but its end. */
	grown = extend_heap(heap, minimum, 0);
	if (!grown)
		return 0;

	/* The block takes the free block that follows it. */
	(void)merge_with_next(heap, block);
	if (block->capacity < capacity)
		return 0;

	/* The block holds the capacity. */
	return 1;
}

/*
 * Moves a block's contents into the free block before it and returns the
 * joined block, or NULL when there is none that is large enough.
 *
 * The free block before it, the block, and the free block after it when there
 * is one, become a single block that holds the size.  The contents move down
 * to its start, overlapping where they were.  Nothing has changed when it
 * returns NULL.
 */
static struct heap_block *
take_previous_free(
	struct heap_allocator *heap,
	struct heap_block *block,
	size_t capacity,
	size_t size)
{
	struct heap_block *previous;
	struct heap_block *next;
	struct heap_block *after;
	size_t header;
	size_t have;
	size_t old_used;
	uint8_t *source;
	uint8_t *destination;
	int next_free;

	/* A free block must come before this one. */
	previous = block->previous_physical;
	if (previous == NULL)
		return NULL;
	if (previous->state != HEAP_FREE)
		return NULL;

	/* Measures what the joined block would hold. */
	header = block_header_size();
	next = block->next_physical;
	next_free = 0;
	if (next != NULL && next->state == HEAP_FREE)
		next_free = 1;
	have = previous->capacity + header + block->capacity;
	if (next_free)
		have += header + next->capacity;
	if (have < capacity)
		return NULL;

	/* Takes the free neighbours off their lists. */
	old_used = block->used;
	source = block_payload(block);
	destination = block_payload(previous);
	remove_free(heap, previous);
	after = next;
	if (next_free) {
		remove_free(heap, next);
		after = next->next_physical;
		next->magic = 0;
	}
	block->magic = 0;

	/* Moves the contents down to the start of the joined block. */
	memmove(destination, source, old_used);

	/* Links the joined block to what follows it. */
	previous->state = HEAP_USED;
	previous->capacity = have;
	previous->used = size;
	previous->next_physical = after;
	if (after != NULL) {
		after->previous_physical = previous;
	} else if (block_in_brk(heap, previous)) {
		heap->last = previous;
	}

	/* Gives back what the size does not need, and counts the bytes. */
	(void)split_block(heap, previous, capacity, have);
	account_resize(heap, old_used, size);
	return previous;
}

void *
heap_allocator_realloc(struct heap_allocator *heap, void *pointer, size_t size)
{
	struct heap_block *block;
	struct heap_block *tail;
	struct heap_block *joined;
	void *replacement;
	size_t capacity;
	size_t old_used;
	size_t index;
	size_t touched;
	int grown;
	int resized;
	int dedicated;

	if (pointer == NULL)
		return heap_allocator_alloc(heap, size);
	if (heap == NULL)
		return NULL;

	/* A zero size keeps a minimal block, as malloc does. */
	if (size == 0)
		size = 1;
	block = pointer_block(heap, pointer);
	if (block == NULL || block->state != HEAP_USED ||
	    block->used > block->capacity) {
		heap->errors++;
		return NULL;
	}
	capacity = aligned_size(size);
	if (capacity == 0)
		return NULL;
	old_used = block->used;

	/* A block with a mapping of its own is resized as a mapping. */
	dedicated = 0;
	index = heap->segment_count;
	if (!block_in_brk(heap, block)) {
		index = segment_find(heap, (const uint8_t *)block);
		if (heap->segments[index].kind == HEAP_SEGMENT_DEDICATED)
			dedicated = 1;
	}
	if (dedicated) {
		resized = dedicated_resize(heap, index, block, size, capacity);
		if (resized)
			return pointer;
		goto move;
	}

	if (capacity <= block->capacity) {
		tail = split_block(heap, block, capacity, block->capacity);
		if (tail != NULL)
			(void)merge_with_next(heap, tail);
		block->used = size;
		account_resize(heap, old_used, size);

		/* What the block gave up may end the grown memory and be large. */
		if (block_in_brk(heap, block))
			trim_brk(heap);
		return pointer;
	}
	if (block->next_physical != NULL &&
	    block->next_physical->state == HEAP_FREE &&
	    block->capacity + block_header_size() +
	    block->next_physical->capacity >= capacity) {
		touched = merge_with_next(heap, block);
		(void)split_block(heap, block, capacity, touched);
		block->used = size;
		account_resize(heap, old_used, size);
		return pointer;
	}

	/* A block that has grown large moves into a mapping of its own. */
	if (heap->ops != NULL && capacity >= heap->ops->map_threshold &&
	    heap->successful_allocations < heap->fail_after) {
		replacement = dedicated_alloc(heap, capacity, HEAP_ALIGNMENT, size);
		if (replacement != NULL) {
			memcpy(replacement, pointer, old_used);
			heap_allocator_free(heap, pointer);
			return replacement;
		}
	}

	/* A block at the end of the heap grows by growing the heap under it. */
	grown = extend_last_block(heap, block, capacity);
	if (grown) {
		(void)split_block(heap, block, capacity, 0);
		block->used = size;
		account_resize(heap, old_used, size);
		return pointer;
	}

	/* A free block before this one is joined, and the contents move down into it. */
	joined = take_previous_free(heap, block, capacity, size);
	if (joined != NULL)
		return block_payload(joined);

move:
	replacement = heap_allocator_alloc(heap, size);
	if (replacement == NULL)
		return NULL;
	memcpy(replacement, pointer, old_used < size ? old_used : size);
	heap_allocator_free(heap, pointer);
	return replacement;
}

/*
 * Reports the bytes of an allocation its owner may use: the size it was
 * asked for, which realloc keeps, or 0 for a pointer the heap did not give
 * or has taken back.
 */
size_t
heap_allocator_usable_size(
	const struct heap_allocator *heap,
	void *pointer)
{
	struct heap_block *block;

	/* The block the pointer is the payload of, while it is in use. */
	block = pointer_block(heap, pointer);
	if (block == NULL)
		return 0;
	if (block->state != HEAP_USED)
		return 0;
	if (block->used > block->capacity)
		return 0;

	/* Succeeded: the bytes asked for. */
	return block->used;
}

size_t
heap_allocator_current(const struct heap_allocator *heap)
{
	return heap != NULL ? heap->current_bytes : 0;
}

size_t
heap_allocator_peak(const struct heap_allocator *heap)
{
	return heap != NULL ? heap->peak_bytes : 0;
}

size_t
heap_allocator_largest_failed(const struct heap_allocator *heap)
{
	return heap != NULL ? heap->largest_failed_allocation : 0;
}

size_t
heap_allocator_error_count(const struct heap_allocator *heap)
{
	return heap != NULL ? heap->errors : 0;
}

size_t
heap_allocator_largest_free(const struct heap_allocator *heap)
{
	struct heap_block *block;
	size_t largest = 0;

	if (heap == NULL)
		return 0;
	for (block = first_free(heap); block != NULL; block = next_free(heap, block))
		if (block->capacity > largest)
			largest = block->capacity;
	return largest;
}

void
heap_allocator_totals(
	const struct heap_allocator *heap,
	size_t *in_use,
	size_t *mapped,
	size_t *dedicated_count,
	size_t *dedicated_bytes)
{
	const struct heap_segment *segment;
	size_t index;
	size_t size;
	size_t bytes;
	size_t large_used;
	size_t large_count;
	size_t large_bytes;
	size_t total;

	/* Starts from the grown memory. */
	total = 0;
	bytes = 0;
	large_used = 0;
	large_count = 0;
	large_bytes = 0;
	if (heap != NULL) {
		if (heap->end > heap->begin)
			total = (size_t)(heap->end - heap->begin);
		bytes = heap->current_bytes;

		/* Adds each mapping the heap took, and sets the large blocks apart. */
		for (index = 0; index < heap->segment_count; index++) {
			segment = &heap->segments[index];
			size = (size_t)(segment->map_end - segment->map_begin);
			total += size;
			if (segment->kind != HEAP_SEGMENT_DEDICATED)
				continue;
			large_count++;
			large_bytes += size;
			if (segment->first != NULL && segment->first->state == HEAP_USED)
				large_used += segment->first->used;
		}
	}

	/* The large blocks' sizes are counted with their mappings, not with the bytes in use. */
	bytes = bytes > large_used ? bytes - large_used : 0;

	/* Reports what was asked for. */
	if (in_use != NULL)
		*in_use = bytes;
	if (mapped != NULL)
		*mapped = total;
	if (dedicated_count != NULL)
		*dedicated_count = large_count;
	if (dedicated_bytes != NULL)
		*dedicated_bytes = large_bytes;
}

/*
 * Walks one chain of blocks, from its first block to the end of the memory it
 * lies in, and totals what it finds.  It reports 1 when the chain is sound:
 * every block has its magic, links back to the one before, lies where the
 * sizes before it say, and has a state; no two free blocks are neighbours; and
 * the last block ends exactly at the end.
 */
static int
validate_chain(
	const struct heap_allocator *heap,
	struct heap_block *first,
	const uint8_t *low,
	const uint8_t *high,
	size_t *used,
	size_t *cached,
	size_t *free_count,
	struct heap_block **last)
{
	struct heap_block *block;
	struct heap_block *previous;
	size_t span;
	size_t header;

	(void)heap;

	/* Follows the links from the first block. */
	header = block_header_size();
	previous = NULL;
	span = 0;
	for (block = first; block != NULL; block = block->next_physical) {
		if (block->magic != HEAP_MAGIC)
			return 0;
		if (block->previous_physical != previous)
			return 0;
		if ((uint8_t *)block != low + span)
			return 0;
		if (block->state != HEAP_FREE && block->state != HEAP_USED)
			return 0;
		if (header > (size_t)(high - (uint8_t *)block))
			return 0;
		if (block->capacity > (size_t)(high - (uint8_t *)block) - header)
			return 0;
		span += header + block->capacity;

		/* Totals the block by its state. */
		if (block->state == HEAP_USED && block->used == HEAP_CACHED_USED) {
			(*cached)++;
		} else if (block->state == HEAP_USED) {
			if (block->used > block->capacity)
				return 0;
			*used += block->used;
		} else {
			(*free_count)++;
			if (block->next_physical != NULL &&
			    block->next_physical->state == HEAP_FREE)
				return 0;
		}
		previous = block;
	}

	/* The chain covers its memory exactly. */
	if (low + span != high)
		return 0;
	*last = previous;
	return 1;
}

/* Returns whether a block is in the chain that starts at the first. */
static int
chain_contains(
	struct heap_block *first,
	const struct heap_block *wanted)
{
	struct heap_block *block;

	/* Looks for the block along the chain. */
	for (block = first; block != NULL; block = block->next_physical) {
		if (block == wanted)
			return 1;
	}
	return 0;
}

int
heap_allocator_validate(const struct heap_allocator *heap)
{
	struct heap_block *free_block;
	struct heap_block *previous_free = NULL;
	struct heap_block *slow;
	struct heap_block *fast;
	struct heap_block *last;
	const struct heap_segment *segment;
	size_t used = 0;
	size_t physical_free_count = 0;
	size_t list_free_count = 0;
	size_t cached = 0;
	size_t found;
	size_t index;
	int sound;

	if (heap == NULL)
		return 0;
	if (heap->first == NULL)
		return heap->begin == NULL && first_free(heap) == NULL;

	/* The grown memory is one sound chain that ends at the heap's last block. */
	last = NULL;
	sound = validate_chain(heap, heap->first, heap->begin, heap->end,
			       &used, &cached, &physical_free_count, &last);
	if (!sound)
		return 0;
	if (last != heap->last)
		return 0;

	/* The table is ordered, its mappings are apart from each other and from the grown memory. */
	if (heap->segment_count > heap->segment_capacity)
		return 0;
	for (index = 0; index < heap->segment_count; index++) {
		segment = &heap->segments[index];
		if (segment->map_begin >= segment->map_end)
			return 0;
		if (index != 0 && heap->segments[index - 1U].map_end > segment->map_begin)
			return 0;
		if (segment->map_begin < heap->end && segment->map_end > heap->begin)
			return 0;
		if ((uint8_t *)segment->first < segment->map_begin)
			return 0;
		if ((uint8_t *)segment->first >= segment->map_end)
			return 0;
		if (segment->kind != HEAP_SEGMENT_SHARED &&
		    segment->kind != HEAP_SEGMENT_DEDICATED)
			return 0;

		/* Each mapping is a sound chain to its end. */
		last = NULL;
		sound = validate_chain(heap, segment->first, (const uint8_t *)segment->first,
				       segment->map_end, &used, &cached,
				       &physical_free_count, &last);
		if (!sound)
			return 0;

		/* A mapping of its own holds one block in use. */
		if (segment->kind == HEAP_SEGMENT_DEDICATED) {
			if (segment->first->next_physical != NULL)
				return 0;
			if (segment->first->state != HEAP_USED)
				return 0;
		}
	}

	/* The spare is a mapping of the table. */
	if (heap->spare != NULL) {
		index = segment_find(heap, heap->spare);
		if (index == heap->segment_count)
			return 0;
		if (heap->segments[index].map_begin != heap->spare)
			return 0;
		if (heap->segments[index].kind != HEAP_SEGMENT_SHARED)
			return 0;
	}

	slow = first_free(heap);
	fast = slow;
	while (fast != NULL && next_free(heap, fast) != NULL) {
		slow = next_free(heap, slow);
		fast = next_free(heap, next_free(heap, fast));
		if (slow == fast)
			return 0;
	}
	for (free_block = first_free(heap); free_block != NULL;
	     free_block = next_free(heap, free_block)) {
		/* A list's first block is the list's head; each other block follows the one before it. */
		if (free_block->previous_free == NULL) {
			if (heap->free_bins[free_bin(free_block->capacity)] != free_block)
				return 0;
			previous_free = NULL;
		}
		if (free_block->magic != HEAP_MAGIC ||
		    free_block->state != HEAP_FREE ||
		    free_block->previous_free != previous_free ||
		    free_bin(free_block->capacity) != free_bin(previous_free != NULL ?
		    previous_free->capacity : free_block->capacity))
			return 0;

		/* Every free block is in exactly one chain, once. */
		found = 0;
		if (chain_contains(heap->first, free_block))
			found++;
		for (index = 0; index < heap->segment_count; index++) {
			if (chain_contains(heap->segments[index].first, free_block))
				found++;
		}
		if (found != 1)
			return 0;
		previous_free = free_block;
		list_free_count++;
		if (list_free_count > physical_free_count)
			return 0;
	}
	/*
	 * The count of bytes in use is exact once every thread gave its change
	 * to the heap; a thread with cached blocks may not have yet.
	 */
	return (cached != 0 || used == heap->current_bytes) &&
		list_free_count == physical_free_count;
}

struct heap_allocator *
heap_active_set(struct heap_allocator *heap)
{
	struct heap_allocator *previous = active_heap;

	active_heap = heap != NULL ? heap : &default_heap;
	active_generation++;
	return previous;
}

struct heap_allocator *
heap_active_get(void)
{
	return active_heap;
}

void heap_active_init(void *base, size_t size)
{
	heap_allocator_init(active_heap, base, size);
	active_generation++;
}
void heap_active_reset(void)
{
	heap_allocator_reset(active_heap);
	active_generation++;
}
void heap_active_set_failure_after(size_t n)
{
	heap_allocator_set_failure_after(active_heap, n);
}
void heap_active_set_observer(heap_observer_fn observer, void *context)
{
	heap_allocator_set_observer(active_heap, observer, context);
}
void *heap_alloc_active(size_t size)
{
	void *result;

	/* A small block from the thread's cache, without the lock. */
	result = cache_take(size);
	if (result != NULL)
		return result;

	__libc_heap_lock();
	result = heap_allocator_alloc(active_heap, size);
	__libc_heap_unlock();
	return result;
}
void *heap_aligned_alloc_active(size_t alignment, size_t size)
{
	void *result;
	__libc_heap_lock();
	result = heap_allocator_aligned_alloc(active_heap, alignment, size);
	__libc_heap_unlock();
	return result;
}
void *heap_calloc_active(size_t count, size_t size)
{
	void *result;

	/* A small block from the thread's cache, cleared, without the lock. */
	if (count != 0 && size <= HEAP_CACHE_LARGEST / count) {
		result = cache_take(count * size);
		if (result != NULL) {
			memset(result, 0, count * size);
			return result;
		}
	}

	__libc_heap_lock();
	result = heap_allocator_calloc(active_heap, count, size);
	__libc_heap_unlock();
	return result;
}
void *heap_realloc_active(void *pointer, size_t size)
{
	void *result;

	/* A new allocation, or a small change of a small block, without the lock. */
	if (pointer == NULL)
		return heap_alloc_active(size);
	result = cache_realloc(pointer, size);
	if (result != NULL)
		return result;

	__libc_heap_lock();
	result = heap_allocator_realloc(active_heap, pointer, size);
	__libc_heap_unlock();
	return result;
}
/*
 * Reports the usable bytes of an allocation of the active heap.
 */
size_t
heap_usable_size_active(
	void *pointer)
{
	size_t usable;

	/* Reads the block under the lock that guards the heap's changes. */
	__libc_heap_lock();

	usable = heap_allocator_usable_size(active_heap, pointer);

	__libc_heap_unlock();

	/* Reports the bytes. */
	return usable;
}

/*
 * Reads the totals of the active heap.
 */
void
heap_active_totals(
	size_t *in_use,
	size_t *mapped,
	size_t *dedicated_count,
	size_t *dedicated_bytes)
{
	/* Reads the heap under the lock that guards its changes. */
	__libc_heap_lock();

	heap_allocator_totals(active_heap, in_use, mapped, dedicated_count, dedicated_bytes);

	__libc_heap_unlock();
}

void heap_free_active(void *pointer)
{
	/* A small block goes to the thread's cache, without the lock. */
	if (cache_put(pointer))
		return;

	__libc_heap_lock();
	heap_allocator_free(active_heap, pointer);
	__libc_heap_unlock();
}
size_t heap_active_current(void)
{
	return heap_allocator_current(active_heap);
}
size_t heap_active_peak(void) { return heap_allocator_peak(active_heap); }
size_t heap_active_error_count(void)
{
	return heap_allocator_error_count(active_heap);
}
size_t heap_active_largest_free(void)
{
	return heap_allocator_largest_free(active_heap);
}
int heap_active_validate(void)
{
	return heap_allocator_validate(active_heap);
}

char *
heap_strdup_active(const char *string)
{
	size_t length;
	char *copy;

	if (string == NULL)
		return NULL;
	length = strlen(string);
	if (length == SIZE_MAX)
		return NULL;
	copy = heap_alloc_active(length + 1U);
	if (copy != NULL)
		memcpy(copy, string, length + 1U);
	return copy;
}

/* Standard names are real symbols; Noct's generated sources redefine these
 * locally and therefore cannot use global preprocessor aliases. */
void *
malloc(size_t size)
{
	void *result = heap_alloc_active(size);

	if (result == NULL && size != 0)
		errno = ENOMEM;
	return result;
}

void *
calloc(size_t count, size_t size)
{
	void *result = heap_calloc_active(count, size);

	if (result == NULL && count != 0 && size != 0)
		errno = ENOMEM;
	return result;
}

void *
realloc(void *pointer, size_t size)
{
	void *result = heap_realloc_active(pointer, size);

	if (result == NULL)
		errno = ENOMEM;
	return result;
}

void
free(void *pointer)
{
	heap_free_active(pointer);
}

/*
 * Gives the calling thread's cached blocks back to the heap, as the thread
 * exits (pthread_exit).
 */
void
__libc_heap_thread_exit(
	void)
{
	struct heap_cache *cache;
	unsigned class_index;

	/* A cache of another heap holds nothing that heap still has. */
	cache = &thread_cache;
	if (cache->generation != active_generation)
		return;

	/* Every class gives all its blocks back. */
	for (class_index = 0U; class_index < HEAP_CACHE_CLASSES; class_index++) {
		if (cache->count[class_index] != 0U)
			cache_return(cache, class_index, 0U);
	}
}

/*
 * Returns the calling thread's cache when the active heap may be served from
 * one, or NULL.
 *
 * A heap that is observed or set to fail after some allocations (tests)
 * sees every allocation itself.  A cache filled from an earlier heap, or
 * from this one before it was reset, starts empty again: its blocks are no
 * longer the heap's to give.
 */
static struct heap_cache *
cache_for_heap(
	void)
{
	struct heap_allocator *heap;
	struct heap_cache *cache;
	unsigned long generation;

	/* Refuses a heap that is not set up or that tests watch. */
	heap = active_heap;
	if (heap->begin == NULL)
		return NULL;
	if (heap->observer != NULL)
		return NULL;
	if (heap->fail_after != SIZE_MAX)
		return NULL;

	/* Starts the cache over for a heap it was not filled from. */
	cache = &thread_cache;
	generation = active_generation;
	if (cache->generation != generation) {
		memset(cache, 0, sizeof(*cache));
		cache->generation = generation;
	}

	/* The cache serves this heap. */
	return cache;
}

/*
 * Returns the cache class of a block capacity, or HEAP_CACHE_CLASSES for
 * one that no class holds.
 */
static unsigned
cache_class(
	size_t capacity)
{
	/* Refuses a capacity that is not a small multiple of the alignment. */
	if (capacity == 0U)
		return HEAP_CACHE_CLASSES;
	if (capacity > HEAP_CACHE_LARGEST)
		return HEAP_CACHE_CLASSES;
	if (capacity % HEAP_ALIGNMENT != 0U)
		return HEAP_CACHE_CLASSES;

	/* The class of that many alignment units. */
	return (unsigned)(capacity / HEAP_ALIGNMENT) - 1U;
}

/*
 * Hands out a small block from the calling thread's cache, filling an empty
 * class from the heap under one hold of the lock.  Returns NULL for a size
 * the cache does not serve or when the heap has no block; the caller then
 * takes the heap's own path.
 */
static void *
cache_take(
	size_t size)
{
	struct heap_allocator *heap;
	struct heap_cache *cache;
	struct heap_block *block;
	unsigned class_index;
	unsigned filled;
	size_t capacity;
	void *payload;
	void *result;

	/* Serves small sizes of a heap a cache may serve. */
	if (size > HEAP_CACHE_LARGEST)
		return NULL;
	cache = cache_for_heap();
	if (cache == NULL)
		return NULL;
	if (size == 0U)
		size = 1U;
	capacity = aligned_size(size);
	class_index = cache_class(capacity);
	if (class_index >= HEAP_CACHE_CLASSES)
		return NULL;

	/* An empty class takes new blocks of its capacity under one hold of the lock; the first is the answer. */
	result = NULL;
	if (cache->head[class_index] == NULL) {
		heap = active_heap;
		__libc_heap_lock();
		for (filled = 0U; filled < HEAP_CACHE_REFILL; filled++) {
			payload = heap_allocator_alloc(heap, capacity);
			if (payload == NULL)
				break;
			block = (struct heap_block *)((uint8_t *)payload - block_header_size());

			/* The first block is handed out, whatever room it has past the size. */
			if (result == NULL) {
				result = payload;
				cache->bytes_delta += (long)size - (long)block->used;
				block->used = size;
				continue;
			}

			/* A block with more room than the class goes back. */
			if (block->capacity != capacity) {
				heap_allocator_free(heap, payload);
				continue;
			}

			/* The others wait in the class, counting no bytes. */
			cache->bytes_delta -= (long)block->used;
			block->used = HEAP_CACHED_USED;
			block->next_free = cache->head[class_index];
			cache->head[class_index] = block;
			cache->count[class_index]++;
		}
		heap->current_bytes += (size_t)cache->bytes_delta;
		cache->bytes_delta = 0;
		__libc_heap_unlock();
		return result;
	}

	/* Otherwise the class's first block, in use again. */
	block = cache->head[class_index];
	payload = block_payload(block);
	cache->head[class_index] = block->next_free;
	block->next_free = NULL;
	cache->count[class_index]--;
	block->used = size;
	cache->bytes_delta += (long)size;
	return payload;
}

/*
 * Keeps a freed small block in the calling thread's cache.  Returns 1 when
 * the pointer needs nothing more (it is cached, or NULL), 0 when the caller
 * frees it under the lock: a block of another size, or one whose header
 * does not show a block in use (the heap's own path then judges it, and
 * counts the error).
 */
static int
cache_put(
	void *pointer)
{
	struct heap_cache *cache;
	struct heap_block *block;
	unsigned class_index;

	/* Nothing to free. */
	if (pointer == NULL)
		return 1;

	/* Refuses a heap a cache may not serve. */
	cache = cache_for_heap();
	if (cache == NULL)
		return 0;

	/* Refuses what is not a small block in use. */
	block = cache_judge(pointer);
	if (block == NULL)
		return 0;
	class_index = cache_class(block->capacity);
	if (class_index >= HEAP_CACHE_CLASSES)
		return 0;

	/* A full class gives half its blocks back first. */
	if (cache->count[class_index] >= HEAP_CACHE_DEPTH)
		cache_return(cache, class_index, HEAP_CACHE_DEPTH / 2U);

	/* The block waits in its class, counting no bytes. */
	cache->bytes_delta -= (long)block->used;
	block->used = HEAP_CACHED_USED;
	block->next_free = cache->head[class_index];
	cache->head[class_index] = block;
	cache->count[class_index]++;
	return 1;
}

/*
 * Judges a pointer without the lock.  Returns its block when it follows the
 * header of a block in use inside the grown memory, or NULL for any other,
 * which the heap's own path then judges.  A cached block has more used bytes
 * than room, so it is not one in use.
 */
static struct heap_block *
cache_judge(
	void *pointer)
{
	struct heap_allocator *heap;
	struct heap_block *block;
	uint8_t *bytes;
	uint8_t *end;

	/* Refuses a pointer that cannot follow a header inside the heap. */
	heap = active_heap;
	bytes = pointer;
	if (bytes < heap->begin + block_header_size())
		return NULL;
	end = __atomic_load_n(&heap->end, __ATOMIC_ACQUIRE);
	if (bytes >= end)
		return NULL;
	if ((uintptr_t)bytes % HEAP_ALIGNMENT != 0U)
		return NULL;

	/* Refuses a header that does not show a block in use. */
	block = (struct heap_block *)(bytes - block_header_size());
	if (block->magic != HEAP_MAGIC)
		return NULL;
	if (block->state != HEAP_USED)
		return NULL;
	if (block->used > block->capacity)
		return NULL;

	/* The block is the caller's: no other thread changes its header. */
	return block;
}

/*
 * Resizes a block without the lock: in its place when the size fits it and
 * leaves no room worth giving back, or by a move between two small blocks of
 * the calling thread's cache.  Returns NULL, with nothing changed, when the
 * caller has to resize it under the lock.
 */
static void *
cache_realloc(
	void *pointer,
	size_t size)
{
	struct heap_cache *cache;
	struct heap_block *block;
	size_t capacity;
	unsigned class_index;
	void *moved;
	int kept;

	/* Serves a block in use of a heap a cache may serve. */
	cache = cache_for_heap();
	if (cache == NULL)
		return NULL;
	block = cache_judge(pointer);
	if (block == NULL)
		return NULL;

	/* A zero size keeps a minimal block, as the heap's own path does. */
	if (size == 0U)
		size = 1U;
	capacity = aligned_size(size);
	if (capacity == 0U)
		return NULL;

	/* A size that fits stays, unless the rest is enough for a block of its own. */
	if (capacity <= block->capacity) {
		if (block->capacity - capacity >= block_header_size() + HEAP_ALIGNMENT)
			return NULL;
		cache->bytes_delta += (long)size - (long)block->used;
		block->used = size;
		return pointer;
	}

	/* A small block that grows moves to another small one. */
	class_index = cache_class(block->capacity);
	if (class_index >= HEAP_CACHE_CLASSES)
		return NULL;
	moved = cache_take(size);
	if (moved == NULL)
		return NULL;
	memcpy(moved, pointer, block->used);

	/* The old block waits in its class; the cache that gave the new one takes it. */
	kept = cache_put(pointer);
	if (!kept)
		heap_free_active(pointer);
	return moved;
}

/*
 * Gives a class's blocks back to the heap under one hold of the lock until
 * keep of them are left.
 */
static void
cache_return(
	struct heap_cache *cache,
	unsigned class_index,
	unsigned keep)
{
	struct heap_allocator *heap;
	struct heap_block *block;
	void *payload;

	/* Gives the heap the thread's change in the bytes in use, then frees blocks from the front of the class. */
	heap = active_heap;
	__libc_heap_lock();
	heap->current_bytes += (size_t)cache->bytes_delta;
	cache->bytes_delta = 0;
	while (cache->count[class_index] > keep) {
		block = cache->head[class_index];
		payload = block_payload(block);
		cache->head[class_index] = block->next_free;
		block->next_free = NULL;
		cache->count[class_index]--;

		/* In use with no bytes for the moment, so that the heap's free takes it. */
		block->used = 0U;
		heap_allocator_free(heap, payload);
	}
	__libc_heap_unlock();
}
