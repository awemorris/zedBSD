/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_HEAP_H
#define KERN_HEAP_H

#include <stddef.h>
#include <stdint.h>

enum heap_event {
	KERN_HEAP_ALLOCATED = 0,
	KERN_HEAP_FREED,
};

typedef void (*heap_observer_fn)(void *context, void *pointer,
					size_t size,
					enum heap_event event);

struct heap_block;
struct heap_segment;

/* The lists of free blocks by size (struct heap_allocator). */
#define HEAP_SMALL_BIN_LARGEST 1024U
#define HEAP_SMALL_BINS (HEAP_SMALL_BIN_LARGEST / 16U)
#define HEAP_FREE_BINS (HEAP_SMALL_BINS + 54U)
typedef size_t (*heap_grow_fn)(void *context, void *end,
				      size_t minimum_size);

/*
 * What the C library gives a heap beyond the memory it grows at its end.
 *
 * With these the heap takes memory of its own from the system: a mapping for
 * each large block, and a mapping for small blocks when the end cannot grow.
 * Every byte it takes is committed when it is taken, so a request the system
 * cannot back fails there (the hook reports 0) and the allocation returns NULL.
 */
struct heap_memory_ops {
	/* Takes new committed read-write memory anywhere: stores its start and returns its size (a page multiple), or 0. */
	size_t (*map)(void *context, size_t minimum, void **start);
	/* Takes the same exactly at an address when nothing is mapped there: its size, or 0. */
	size_t (*map_at)(void *context, void *address, size_t minimum);
	/* Gives back a range the heap took: 0, or nonzero when it stays mapped. */
	int (*unmap)(void *context, void *address, size_t size);
	/* Gives back amount bytes at the end of the memory grown at its end: amount, or 0 when nothing was given back. */
	size_t (*shrink)(void *context, void *end, size_t amount);
	void *context;
	/* The size of a page, a power of two. */
	size_t page_size;
	/* The capacity at or above which a block has a mapping of its own. */
	size_t map_threshold;
	/* The size of a mapping that holds small blocks when the end cannot grow. */
	size_t segment_size;
	/* A free end of the grown memory at least this large is given back. */
	size_t trim_threshold;
	/* What a giving back leaves of that free end. */
	size_t trim_keep;
	/* Nonzero when map gives memory that reads as zero (a fresh anonymous mapping). */
	int map_zeroed;
	/*
	 * Gives back the pages of a range that stays the heap's: 0, or nonzero
	 * when they stay.  What was in them is lost; the memory stays committed,
	 * so a later store in it cannot fail.  NULL when the system has no such call.
	 */
	int (*discard)(void *context, void *address, size_t size);
	/* The least capacity of a free block whose pages are given back. */
	size_t discard_minimum;
	/* How much free memory in pages the heap keeps, whatever it has in use. */
	size_t discard_keep;
};

/*
 * Allocator state is explicit.  Long-lived kernel users must use an explicit
 * instance; the active instance exists only for libc/Noct compatibility.
 */
struct heap_allocator {
	void *original_base;
	size_t original_size;
	uint8_t *begin;
	uint8_t *end;
	struct heap_block *first;
	/* The block at the end of the heap: growth extends it or follows it. */
	struct heap_block *last;
	/*
	 * The free blocks by size: one list for each capacity up to
	 * HEAP_SMALL_BIN_LARGEST bytes, then one for each power of two, and a
	 * bit for each list that has a block (src/libc/heap.c).
	 */
	struct heap_block *free_bins[HEAP_FREE_BINS];
	uint64_t free_bin_map[(HEAP_FREE_BINS + 63) / 64];
	size_t current_bytes;
	size_t peak_bytes;
	size_t largest_failed_allocation;
	size_t errors;
	size_t fail_after;
	size_t successful_allocations;
	heap_observer_fn observer;
	void *observer_context;
	heap_grow_fn grow;
	void *grow_context;
	/* The memory the heap may take beyond its end, or NULL when it has none. */
	const struct heap_memory_ops *ops;
	/* The mappings of the heap, by address (src/libc/heap.c). */
	struct heap_segment *segments;
	size_t segment_count;
	size_t segment_capacity;
	size_t segment_table_bytes;
	/* The start of the one small-block mapping kept while it is free, or NULL. */
	uint8_t *spare;
	/* The end of the memory the heap was given at the start: giving back never goes below it. */
	uint8_t *brk_floor;
	/* Of the free blocks whose pages are given back, the bytes that may be in memory. */
	size_t touched_bytes;
	/* How many of them the heap may hold, and the count at which it next gives pages back. */
	size_t touched_limit;
	size_t touched_mark;
	/* What the last round gave back, and how much of it was allocated again since. */
	size_t discarded_bytes;
	size_t retaken_bytes;
};

void heap_allocator_init(struct heap_allocator *heap, void *base, size_t size);
void heap_allocator_reset(struct heap_allocator *heap);
void heap_allocator_set_failure_after(struct heap_allocator *heap,
					    size_t successful_allocations);
void heap_allocator_set_observer(struct heap_allocator *heap,
				       heap_observer_fn observer,
				       void *context);
void heap_allocator_set_grow(struct heap_allocator *heap,
				   heap_grow_fn grow, void *context);
void heap_allocator_set_memory_ops(struct heap_allocator *heap,
				   const struct heap_memory_ops *ops);
void *heap_allocator_alloc(struct heap_allocator *heap, size_t size);
void *heap_allocator_aligned_alloc(struct heap_allocator *heap,
    size_t alignment, size_t size);
void *heap_allocator_calloc(struct heap_allocator *heap, size_t count, size_t size);
void *heap_allocator_realloc(struct heap_allocator *heap, void *pointer, size_t size);
void heap_allocator_free(struct heap_allocator *heap, void *pointer);
size_t heap_allocator_usable_size(const struct heap_allocator *heap, void *pointer);
size_t heap_allocator_current(const struct heap_allocator *heap);
size_t heap_allocator_peak(const struct heap_allocator *heap);
size_t heap_allocator_largest_failed(const struct heap_allocator *heap);
size_t heap_allocator_error_count(const struct heap_allocator *heap);
size_t heap_allocator_largest_free(const struct heap_allocator *heap);
/*
 * Reads the heap's totals: the bytes handed out apart from the blocks that have
 * a mapping of their own (in_use, the sizes asked for), the bytes of the grown
 * memory and of every mapping the heap took (mapped), and the mappings of one
 * large block each (dedicated_count and dedicated_bytes, which are part of
 * mapped).  Any pointer may be NULL.  The caller holds the heap's lock.
 */
void heap_allocator_totals(const struct heap_allocator *heap, size_t *in_use,
    size_t *mapped, size_t *dedicated_count, size_t *dedicated_bytes);
int heap_allocator_validate(const struct heap_allocator *heap);
#ifdef KERN_KERNEL_HEAP_TRACE
int heap_allocator_trace_validate(const struct heap_allocator *heap);
#endif

/* Switch libc compatibility calls to heap and return the previous instance. */
struct heap_allocator *heap_active_set(struct heap_allocator *heap);
struct heap_allocator *heap_active_get(void);

void heap_active_init(void *base, size_t size);
void heap_active_reset(void);
void heap_active_set_failure_after(size_t successful_allocations);
void heap_active_set_observer(heap_observer_fn observer, void *context);
void *heap_alloc_active(size_t size);
void *heap_aligned_alloc_active(size_t alignment, size_t size);
void *heap_calloc_active(size_t count, size_t size);
void *heap_realloc_active(void *pointer, size_t size);
char *heap_strdup_active(const char *string);
void heap_free_active(void *pointer);
/* Gives the calling thread's cached small blocks back to the heap (pthread_exit). */
void __libc_heap_thread_exit(void);
size_t heap_usable_size_active(void *pointer);
/* Reads the totals of the active heap (heap_allocator_totals) under the heap's lock. */
void heap_active_totals(size_t *in_use, size_t *mapped, size_t *dedicated_count, size_t *dedicated_bytes);
size_t heap_active_current(void);
size_t heap_active_peak(void);
size_t heap_active_error_count(void);
size_t heap_active_largest_free(void);
int heap_active_validate(void);

#endif
