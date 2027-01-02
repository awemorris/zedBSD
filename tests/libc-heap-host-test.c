/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the C library's heap (src/libc/heap.c) on the host against a pretend
 * operating system.
 *
 * The pretend system is one reserved range of the host's address space, cut
 * into a brk area at the bottom and a map area above it, the way the kernel
 * lays a process out.  A page the heap owns is readable and writable; a page
 * the heap gave back is inaccessible again, so a heap that touches memory it
 * returned stops with a signal on the spot.  The pretend system counts the
 * bytes committed (the brk area's size plus every page mapped), refuses what
 * a limit forbids, and can be told to fail the nth call of each kind.
 *
 * The expected values come from the interface: what a heap must do with a
 * request, not what the code happens to return.
 *
 * Build and run from the top of the tree, once for a 64-bit and once for a
 * 32-bit program:
 *   B=build/bug723; mkdir -p $B
 *   F="-std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -I . \
 *      -Dmalloc=zh_malloc -Dcalloc=zh_calloc -Drealloc=zh_realloc -Dfree=zh_free"
 *   cc $F tests/libc-heap-host-test.c src/libc/heap.c -o $B/t64 && $B/t64
 *   cc -m32 $F tests/libc-heap-host-test.c src/libc/heap.c -o $B/t32 && $B/t32
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "src/libc/heap.h"

/* The size of the pretend process's address space, in bytes. */
#define FAKE_TOTAL ((size_t)256 << 20)

/* The most pages the pretend system tracks (the space divided by the smallest page). */
#define FAKE_MAX_PAGES (FAKE_TOTAL / 4096U)

/* The size the heap's first arena and each growth of it is rounded to. */
#define FAKE_ARENA ((size_t)64 << 10)

/*
 * What the pretend operating system holds.
 *
 * It lives for the whole run and is set up again by fake_start() for each
 * test, so one test's limits never leak into the next.
 */
struct fake_os {
	/* The first byte of the reserved range; the brk area starts here. */
	uint8_t *base;
	/* The size of one page, which the host's page size fixes. */
	size_t page;
	/* How many pages the range holds. */
	size_t page_count;
	/* The size of the brk area, above which the map area begins. */
	size_t brk_limit;
	/* The bytes of the brk area that are mapped now. */
	size_t brk_size;
	/* Whether each page is mapped (1) or not (0). */
	uint8_t mapped[FAKE_MAX_PAGES];
	/* The bytes committed now, the most it has been, and the most it may be. */
	size_t commit;
	size_t commit_peak;
	size_t commit_limit;
	/* How many calls of each hook were made. */
	size_t grow_calls;
	size_t map_calls;
	size_t map_at_calls;
	size_t unmap_calls;
	size_t shrink_calls;
	/* The call of a hook that fails (counted from 1, 0 for none), and whether every unmap fails. */
	size_t fail_map_call;
	size_t fail_map_at_call;
	size_t fail_unmap_call;
	int fail_every_unmap;
	/* How many of the next maps are placed at the top of the map area instead of the bottom. */
	size_t place_high;
	/* Pages the pretend system was asked to unmap while they were not mapped, which no heap may do. */
	size_t bad_unmaps;
};

static struct fake_os fake;

/* The memory operations the heap is given when a test turns them on, with values small enough to reach in a test. */
static struct heap_memory_ops fake_ops;

/* The heap the tests run on, which is also made the active heap. */
static struct heap_allocator heap;

/*
 * Whether the heap may serve small blocks from the thread's cache.
 *
 * A cache keeps blocks and the bytes in use out of the heap's own counts
 * until it gives them back, so the tests that count watch the heap through an
 * observer, which turns the cache off.  Only the test of the cache clears this.
 */
static int fake_use_cache;

/* How many checks failed. */
static int failures;

/* Reports one failed check with the line it is at. */
#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL line %d: %s\n", __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

static void fake_start(size_t brk_limit);
static void fake_observer(void *context, void *pointer, size_t size, enum heap_event event);
static size_t fake_grow(void *context, void *end, size_t minimum);
static size_t fake_map(void *context, size_t minimum, void **start);
static size_t fake_map_at(void *context, void *address, size_t minimum);
static int fake_unmap(void *context, void *address, size_t size);
static size_t fake_shrink(void *context, void *end, size_t amount);
static void fake_enable_ops(void);
static void fake_obstacle(void *address, size_t pages);
static int fake_page_mapped(const void *address);
static uint8_t *fake_mapping_end(const void *address);
static size_t fake_round_up(size_t bytes);
static size_t fake_table_bytes(void);
/* How often the heap took its lock. */
static unsigned long fake_locks;

void __libc_heap_lock(void);
static void test_totals(void);
static void fake_commit_add(size_t bytes);
static void fake_fill(uint8_t *start, size_t length, unsigned seed);
static int fake_verify(const uint8_t *start, size_t length, unsigned seed);
static void test_doubling_realloc_brk_only(void);
static void test_previous_free_reuse(void);
static void test_realloc_zero(void);
static void test_growth_at_the_end(void);
static void test_dedicated_mapping(void);
static void test_dedicated_realloc(void);
static void test_calloc_fresh_mapping(void);
static size_t resident_pages(const uint8_t *start, size_t length);
static void test_doubling_realloc_with_ops(void);
static void test_aligned(void);
static void test_invalid_pointers(void);
static void test_unmap_failure(void);
static void test_out_of_memory(void);
static void test_small_blocks_past_the_brk(void);
static void test_thread_cache_with_segments(void);
static void test_thread_cache_realloc(void);
static void test_thread_cache_roomy_holes(void);
static void test_trim(void);
static void test_random_operations(void);
static unsigned random_next(unsigned *state);

/* Counts the holds of the heap's lock, in place of the C library's lock. */
void
__libc_heap_lock(void)
{
	fake_locks++;
}

int
main(void)
{
	/* Runs every test on a fresh pretend system. */
	test_doubling_realloc_brk_only();
	test_previous_free_reuse();
	test_realloc_zero();
	test_growth_at_the_end();
	test_dedicated_mapping();
	test_dedicated_realloc();
	test_calloc_fresh_mapping();
	test_totals();
	test_doubling_realloc_with_ops();
	test_aligned();
	test_invalid_pointers();
	test_unmap_failure();
	test_out_of_memory();
	test_small_blocks_past_the_brk();
	test_thread_cache_with_segments();
	test_thread_cache_realloc();
	test_thread_cache_roomy_holes();
	test_trim();
	test_random_operations();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("libc-heap-host-test: %d checks failed\n", failures);
		return 1;
	}
	printf("libc-heap-host-test: all passed\n");
	return 0;
}

/*
 * Sets the pretend system up with a brk area of a size and a heap that has
 * one arena, and makes that heap the active one.
 */
static void
fake_start(
	size_t brk_limit)
{
	void *range;
	long page;
	int error;

	/* Reserves the address range once; later calls clear it. */
	page = sysconf(_SC_PAGESIZE);
	if (fake.base == NULL) {
		range = mmap(NULL, FAKE_TOTAL, PROT_NONE,
			     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		if (range == MAP_FAILED) {
			printf("cannot reserve the address range\n");
			exit(2);
		}
		fake.base = range;
	} else {
		error = mprotect(fake.base, FAKE_TOTAL, PROT_NONE);
		if (error != 0) {
			printf("cannot clear the address range\n");
			exit(2);
		}
		error = madvise(fake.base, FAKE_TOTAL, MADV_DONTNEED);
		if (error != 0) {
			printf("cannot discard the address range\n");
			exit(2);
		}
	}

	/* Forgets every page and every count. */
	fake.page = (size_t)page;
	fake.page_count = FAKE_TOTAL / fake.page;
	fake.brk_limit = brk_limit;
	fake.brk_size = 0;
	memset(fake.mapped, 0, sizeof(fake.mapped));
	fake.commit = 0;
	fake.commit_peak = 0;
	fake.commit_limit = SIZE_MAX;
	fake.grow_calls = 0;
	fake.map_calls = 0;
	fake.map_at_calls = 0;
	fake.unmap_calls = 0;
	fake.shrink_calls = 0;
	fake.fail_map_call = 0;
	fake.fail_map_at_call = 0;
	fake.fail_unmap_call = 0;
	fake.fail_every_unmap = 0;
	fake.place_high = 0;
	fake.bad_unmaps = 0;

	/* Gives the heap its first arena at the bottom of the brk area. */
	error = mprotect(fake.base, FAKE_ARENA, PROT_READ | PROT_WRITE);
	if (error != 0) {
		printf("cannot map the first arena\n");
		exit(2);
	}
	fake.brk_size = FAKE_ARENA;
	memset(fake.mapped, 1, FAKE_ARENA / fake.page);
	fake_commit_add(FAKE_ARENA);
	heap_allocator_init(&heap, fake.base, FAKE_ARENA);
	heap_allocator_set_grow(&heap, fake_grow, NULL);
	if (!fake_use_cache)
		heap_allocator_set_observer(&heap, fake_observer, NULL);
	(void)heap_active_set(&heap);
}

/* Watches every allocation and free, which keeps the thread's cache out of the way. */
static void
fake_observer(
	void *context,
	void *pointer,
	size_t size,
	enum heap_event event)
{
	(void)context;
	(void)pointer;
	(void)size;
	(void)event;
}

/* Adds bytes to the commit and keeps the peak. */
static void
fake_commit_add(
	size_t bytes)
{
	fake.commit += bytes;
	if (fake.commit > fake.commit_peak)
		fake.commit_peak = fake.commit;
}

/*
 * The grow hook, which does what the C library's does: it rounds a request up
 * to an arena, refuses when the end is not where the brk is or the brk area
 * or the commit has no room, and maps the growth.
 */
static size_t
fake_grow(
	void *context,
	void *end,
	size_t minimum)
{
	size_t amount;
	int error;

	/* Counts the call. */
	(void)context;
	fake.grow_calls++;

	/* Rounds the request up to a whole arena. */
	if (minimum > SIZE_MAX - (FAKE_ARENA - 1U))
		return 0;
	amount = (minimum + FAKE_ARENA - 1U) & ~(FAKE_ARENA - 1U);

	/* Refuses an end that is not the brk. */
	if ((uint8_t *)end != fake.base + fake.brk_size)
		return 0;

	/* Refuses growth past the brk area or the commit limit. */
	if (amount > fake.brk_limit - fake.brk_size)
		return 0;
	if (amount > fake.commit_limit - fake.commit)
		return 0;

	/* Maps the growth. */
	error = mprotect(fake.base + fake.brk_size, amount, PROT_READ | PROT_WRITE);
	if (error != 0)
		return 0;
	memset(fake.mapped + fake.brk_size / fake.page, 1, amount / fake.page);
	fake.brk_size += amount;
	fake_commit_add(amount);
	return amount;
}

/* Rounds a byte count up to whole pages, or returns 0 when that overflows. */
static size_t
fake_round_up(
	size_t bytes)
{
	if (bytes > SIZE_MAX - (fake.page - 1U))
		return 0;
	return (bytes + fake.page - 1U) & ~(fake.page - 1U);
}

/* Returns the bytes the heap's table of mappings takes, which are commit the heap holds besides its blocks. */
static size_t
fake_table_bytes(void)
{
	return heap.segment_table_bytes;
}

/* Makes some pages of the map area taken by something else, which a heap may not map over. */
static void
fake_obstacle(
	void *address,
	size_t pages)
{
	size_t first;

	first = (size_t)((uint8_t *)address - fake.base) / fake.page;
	memset(fake.mapped + first, 1, pages);
}

/* Returns whether the page that holds an address is mapped. */
static int
fake_page_mapped(
	const void *address)
{
	size_t index;

	index = (size_t)((const uint8_t *)address - fake.base) / fake.page;
	return fake.mapped[index];
}

/* Returns the first address after the run of mapped pages that holds an address. */
static uint8_t *
fake_mapping_end(
	const void *address)
{
	size_t index;

	index = (size_t)((const uint8_t *)address - fake.base) / fake.page;
	while (index < fake.page_count && fake.mapped[index])
		index++;
	return fake.base + index * fake.page;
}

/*
 * Maps new memory in the lowest free run of the map area, the way the kernel
 * places a mapping.  Failure sets errno, as a system call does; the hook of
 * the C library puts the old value back when the heap goes on to succeed.
 */
static size_t
fake_map(
	void *context,
	size_t minimum,
	void **start)
{
	size_t size;
	size_t pages;
	size_t first;
	size_t run;
	size_t index;
	size_t saved_errno;
	int error;

	(void)context;
	fake.map_calls++;
	saved_errno = (size_t)errno;

	/* Refuses on the injected call, on overflow, and when the commit has no room. */
	size = fake_round_up(minimum);
	if (fake.fail_map_call != 0 && fake.map_calls == fake.fail_map_call)
		size = 0;
	if (size == 0 || size > fake.commit_limit - fake.commit) {
		errno = ENOMEM;
		return 0;
	}

	/* Finds the lowest run of free pages in the map area, or the highest when a test asked. */
	pages = size / fake.page;
	first = fake.brk_limit / fake.page;
	run = 0;
	if (fake.place_high != 0) {
		fake.place_high--;
		for (index = fake.page_count; index > first; index--) {
			if (fake.mapped[index - 1U]) {
				run = 0;
				continue;
			}
			run++;
			if (run == pages)
				break;
		}
		if (run == pages)
			index = index - 1U + pages;
	} else {
		for (index = first; index < fake.page_count; index++) {
			if (fake.mapped[index]) {
				run = 0;
				continue;
			}
			run++;
			if (run == pages)
				break;
		}
		if (run == pages)
			index = index + 1U;
	}
	if (run != pages) {
		errno = ENOMEM;
		return 0;
	}
	first = index - pages;

	/* Maps it. */
	error = mprotect(fake.base + first * fake.page, size, PROT_READ | PROT_WRITE);
	if (error != 0) {
		errno = ENOMEM;
		return 0;
	}
	memset(fake.mapped + first, 1, pages);
	fake_commit_add(size);
	*start = fake.base + first * fake.page;
	errno = (int)saved_errno;
	return size;
}

/* Maps memory exactly at an address when every page there is free. */
static size_t
fake_map_at(
	void *context,
	void *address,
	size_t minimum)
{
	size_t size;
	size_t first;
	size_t index;
	size_t pages;
	int saved_errno;
	int error;

	(void)context;
	fake.map_at_calls++;
	saved_errno = errno;

	/* Refuses on the injected call, on overflow, and when the commit has no room. */
	size = fake_round_up(minimum);
	if (fake.fail_map_at_call != 0 && fake.map_at_calls == fake.fail_map_at_call)
		size = 0;
	if (size == 0 || size > fake.commit_limit - fake.commit) {
		errno = ENOMEM;
		return 0;
	}

	/* Refuses an address outside the map area or one that is not a page's. */
	if ((uint8_t *)address < fake.base + fake.brk_limit ||
	    (size_t)((uint8_t *)address - fake.base) % fake.page != 0 ||
	    size > FAKE_TOTAL - (size_t)((uint8_t *)address - fake.base)) {
		errno = EINVAL;
		return 0;
	}

	/* Refuses when any page of the range is taken, as MAP_FIXED_NOREPLACE does. */
	first = (size_t)((uint8_t *)address - fake.base) / fake.page;
	pages = size / fake.page;
	for (index = first; index < first + pages; index++) {
		if (fake.mapped[index]) {
			errno = EEXIST;
			return 0;
		}
	}

	/* Maps it. */
	error = mprotect(address, size, PROT_READ | PROT_WRITE);
	if (error != 0) {
		errno = ENOMEM;
		return 0;
	}
	memset(fake.mapped + first, 1, pages);
	fake_commit_add(size);
	errno = saved_errno;
	return size;
}

/*
 * Unmaps a range.  A range that is not wholly mapped pages is a bug of the
 * heap, which the test counts; the injected failure leaves the range mapped.
 */
static int
fake_unmap(
	void *context,
	void *address,
	size_t size)
{
	size_t first;
	size_t pages;
	size_t index;
	int error;

	(void)context;
	fake.unmap_calls++;

	/* Refuses on the injected call or when every call is to fail. */
	if (fake.fail_every_unmap)
		return 1;
	if (fake.fail_unmap_call != 0 && fake.unmap_calls == fake.fail_unmap_call)
		return 1;

	/* A range that is not whole mapped pages is a mistake of the caller. */
	first = (size_t)((uint8_t *)address - fake.base) / fake.page;
	pages = size / fake.page;
	if ((size_t)((uint8_t *)address - fake.base) % fake.page != 0 || size % fake.page != 0 ||
	    first + pages > fake.page_count) {
		fake.bad_unmaps++;
		return 1;
	}
	for (index = first; index < first + pages; index++) {
		if (!fake.mapped[index]) {
			fake.bad_unmaps++;
			return 1;
		}
	}

	/* Takes the pages away: they cannot be touched and come back empty. */
	error = mprotect(address, size, PROT_NONE);
	if (error != 0)
		return 1;
	error = madvise(address, size, MADV_DONTNEED);
	if (error != 0)
		return 1;
	memset(fake.mapped + first, 0, pages);
	fake.commit -= size;
	return 0;
}

/* Gives back the end of the brk area, which must be the brk's end. */
static size_t
fake_shrink(
	void *context,
	void *end,
	size_t amount)
{
	size_t first;
	size_t pages;
	int error;

	(void)context;
	fake.shrink_calls++;

	/* Refuses an end that is not the brk or an amount that is not whole pages of the area. */
	if ((uint8_t *)end != fake.base + fake.brk_size)
		return 0;
	if (amount == 0 || amount % fake.page != 0 || amount > fake.brk_size)
		return 0;

	/* Takes the pages away and lowers the brk. */
	first = (fake.brk_size - amount) / fake.page;
	pages = amount / fake.page;
	error = mprotect(fake.base + fake.brk_size - amount, amount, PROT_NONE);
	if (error != 0)
		return 0;
	error = madvise(fake.base + fake.brk_size - amount, amount, MADV_DONTNEED);
	if (error != 0)
		return 0;
	memset(fake.mapped + first, 0, pages);
	fake.brk_size -= amount;
	fake.commit -= amount;
	return amount;
}

/* Gives the heap the memory operations, with a threshold, segment, and trim sizes small enough to reach. */
static void
fake_enable_ops(void)
{
	fake_ops.map = fake_map;
	fake_ops.map_at = fake_map_at;
	fake_ops.unmap = fake_unmap;
	fake_ops.shrink = fake_shrink;
	fake_ops.context = NULL;
	fake_ops.page_size = fake.page;
	fake_ops.map_threshold = (size_t)8 << 10;
	fake_ops.segment_size = (size_t)64 << 10;
	fake_ops.trim_threshold = (size_t)32 << 10;
	fake_ops.trim_keep = (size_t)8 << 10;
	heap_allocator_set_memory_ops(&heap, &fake_ops);
}

/* Writes a pattern the seed and the offset decide over a range. */
static void
fake_fill(
	uint8_t *start,
	size_t length,
	unsigned seed)
{
	size_t offset;

	/* Every byte is a function of its offset. */
	for (offset = 0; offset < length; offset++)
		start[offset] = (uint8_t)(offset * 31U + seed);
}

/* Returns 1 when a range still holds the pattern the seed wrote. */
static int
fake_verify(
	const uint8_t *start,
	size_t length,
	unsigned seed)
{
	size_t offset;

	/* Compares every byte with what the pattern holds there. */
	for (offset = 0; offset < length; offset++) {
		if (start[offset] != (uint8_t)(offset * 31U + seed))
			return 0;
	}
	return 1;
}

/*
 * A block that is doubled again and again reaches half of the brk area, and
 * the memory committed never exceeds the block and one arena.
 */
static void
test_doubling_realloc_brk_only(void)
{
	uint8_t *block;
	uint8_t *grown;
	size_t limit;
	size_t size;
	size_t old_size;

	/* Starts a heap with a brk area of 64 MiB and no other source of memory. */
	limit = (size_t)64 << 20;
	fake_start(limit);

	/* Starts with a small block holding a pattern. */
	size = 1024;
	block = malloc(size);
	CHECK(block != NULL);
	fake_fill(block, size, 5);

	/* Doubles the block while it is within half of the area. */
	while (size < limit / 2U) {
		old_size = size;
		size *= 2U;
		grown = realloc(block, size);
		CHECK(grown != NULL);
		if (grown == NULL)
			return;
		block = grown;

		/* The contents kept their value and the heap is intact. */
		CHECK(fake_verify(block, old_size, 5));
		CHECK(heap_allocator_validate(&heap));

		/* The brk holds the block and at most one arena more. */
		CHECK(fake.commit_peak <= size + FAKE_ARENA + 4096U);
		fake_fill(block, size, 5);
	}

	/* The block reached half of the brk area. */
	CHECK(size == limit / 2U);
	free(block);
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_error_count(&heap) == 0);
}

/*
 * A block that grows when the block before it is free moves down into that
 * one: its address becomes the earlier block's, its contents stay, and the
 * brk does not grow.
 */
static void
test_previous_free_reuse(void)
{
	uint8_t *first;
	uint8_t *second;
	uint8_t *third;
	uint8_t *fourth;
	uint8_t *moved;
	size_t brk_before;

	/* Lays out four blocks, so that the second is not at the end. */
	fake_start((size_t)64 << 20);
	first = malloc(4096);
	second = malloc(4096);
	third = malloc(4096);
	fourth = malloc(64);
	CHECK(first != NULL && second != NULL && third != NULL && fourth != NULL);
	fake_fill(second, 4096, 9);

	/* Frees the block before the second and grows the second into it. */
	free(first);
	brk_before = fake.brk_size;
	moved = realloc(second, 6000);
	CHECK(moved == first);
	CHECK(fake.brk_size == brk_before);
	CHECK(fake_verify(moved, 4096, 9));
	CHECK(heap_allocator_validate(&heap));

	/* Frees the block after it as well, and grows past both neighbours' sizes. */
	fake_fill(moved, 6000, 11);
	free(third);
	moved = realloc(moved, 6000 + 3000);
	CHECK(moved == first);
	CHECK(fake.brk_size == brk_before);
	CHECK(fake_verify(moved, 6000, 11));
	CHECK(heap_allocator_validate(&heap));

	/* Frees the rest. */
	free(moved);
	free(fourth);
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_error_count(&heap) == 0);
	CHECK(heap_allocator_current(&heap) == 0);
}

/*
 * realloc of a block to size 0 returns a minimal block, as malloc(0) does,
 * and the old block is released: the call frees nothing twice and returns a
 * pointer that free accepts.  The same holds for a block with a mapping of
 * its own and for realloc of a null pointer.
 */
static void
test_realloc_zero(void)
{
	uint8_t *block;
	uint8_t *small;
	uint8_t *large;
	uint8_t *shrunk;
	uint8_t *fresh;

	/* A small block shrinks to the minimal block. */
	fake_start((size_t)64 << 20);
	block = malloc(100);
	CHECK(block != NULL);
	fake_fill(block, 100, 5);
	small = realloc(block, 0);
	CHECK(small != NULL);
	CHECK(heap_allocator_current(&heap) == 1);
	CHECK(heap_allocator_validate(&heap));
	free(small);
	CHECK(heap_allocator_current(&heap) == 0);

	/* A block with a mapping of its own does the same. */
	large = malloc(300 * 1024);
	CHECK(large != NULL);
	shrunk = realloc(large, 0);
	CHECK(shrunk != NULL);
	CHECK(heap_allocator_current(&heap) == 1);
	free(shrunk);
	CHECK(heap_allocator_current(&heap) == 0);

	/* A null pointer allocates the minimal block. */
	fresh = realloc(NULL, 0);
	CHECK(fresh != NULL);
	free(fresh);
	CHECK(heap_allocator_current(&heap) == 0);
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_error_count(&heap) == 0);
}

/*
 * A block at the end of the heap, or before a free block that ends it, grows
 * by growing the heap, and does not move.
 */
static void
test_growth_at_the_end(void)
{
	uint8_t *block;
	uint8_t *grown;
	size_t brk_before;
	size_t largest;

	/* A block followed by the free rest of the arena. */
	fake_start((size_t)64 << 20);
	block = malloc(1000);
	CHECK(block != NULL);
	fake_fill(block, 1000, 3);
	brk_before = fake.brk_size;
	grown = realloc(block, 200000);
	CHECK(grown == block);
	CHECK(fake.brk_size > brk_before);
	CHECK(fake_verify(grown, 1000, 3));
	CHECK(heap_allocator_validate(&heap));
	free(grown);
	CHECK(heap_allocator_validate(&heap));

	/* A block that is the whole of what is free, so that it ends the heap. */
	fake_start((size_t)64 << 20);
	largest = heap_allocator_largest_free(&heap);
	block = malloc(largest);
	CHECK(block != NULL);
	fake_fill(block, largest, 4);
	brk_before = fake.brk_size;
	grown = realloc(block, largest * 2U);
	CHECK(grown == block);
	CHECK(fake.brk_size > brk_before);
	CHECK(fake_verify(grown, largest, 4));
	CHECK(heap_allocator_validate(&heap));
	free(grown);
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_error_count(&heap) == 0);
}

/*
 * A block at or above the threshold has a mapping of its own in the map area,
 * and freeing it gives every committed byte back.
 */
/*
 * calloc() of a large block in a fresh zero-filled mapping returns zeros
 * without writing them, so the pages it does not use stay unpopulated; a
 * block the heap reuses is still cleared.
 */
static void
test_calloc_fresh_mapping(void)
{
	uint8_t *block;
	size_t size;
	size_t i;
	int zero;

	/* Starts a heap whose mappings read as zero. */
	fake_start((size_t)16 << 20);
	fake_enable_ops();
	fake_ops.map_zeroed = 1;
	size = (size_t)1 << 20;

	/* Dirties a mapping and gives it back, so a reuse would show its bytes. */
	block = malloc(size);
	CHECK(block != NULL);
	fake_fill(block, size, 33);
	free(block);

	/* The new block reads as zero and only the page of its header is populated. */
	block = calloc(1, size);
	CHECK(block != NULL);
	CHECK(resident_pages(block, size) <= 1U);
	zero = 1;
	for (i = 0; i < size; i++) {
		if (block[i] != 0) {
			zero = 0;
			break;
		}
	}
	CHECK(zero);
	free(block);

	/* A small block from memory the heap already used is still cleared. */
	block = malloc(1000);
	CHECK(block != NULL);
	fake_fill(block, 1000U, 34);
	free(block);
	block = calloc(10, 100);
	CHECK(block != NULL);
	zero = 1;
	for (i = 0; i < 1000U; i++) {
		if (block[i] != 0) {
			zero = 0;
			break;
		}
	}
	CHECK(zero);
	free(block);
	CHECK(heap_allocator_validate(&heap));
	fake_ops.map_zeroed = 0;
}

/* Counts the resident pages of a range, from the first whole page in it. */
static size_t
resident_pages(
	const uint8_t *start,
	size_t length)
{
	unsigned char vector[512];
	uintptr_t first;
	uintptr_t end;
	size_t pages;
	size_t count;
	size_t i;

	first = ((uintptr_t)start + fake.page - 1U) & ~(uintptr_t)(fake.page - 1U);
	end = ((uintptr_t)start + length) & ~(uintptr_t)(fake.page - 1U);
	if (end <= first)
		return 0;
	pages = (end - first) / fake.page;
	if (pages > sizeof(vector))
		pages = sizeof(vector);
	if (mincore((void *)first, pages * fake.page, vector) != 0)
		return (size_t)-1;
	count = 0;
	for (i = 0; i < pages; i++) {
		if ((vector[i] & 1U) != 0)
			count++;
	}
	return count;
}

static void
test_dedicated_mapping(void)
{
	uint8_t *small;
	uint8_t *large;
	size_t committed;
	size_t pages_bytes;

	/* Starts a heap that may take memory of its own. */
	fake_start((size_t)16 << 20);
	fake_enable_ops();
	committed = fake.commit;

	/* A small block stays in the grown memory. */
	small = malloc(1000);
	CHECK(small != NULL);
	CHECK(small >= fake.base && small < fake.base + fake.brk_limit);

	/* A large block lies in the map area and commits its pages. */
	large = malloc(100 * 1024);
	CHECK(large != NULL);
	CHECK(large >= fake.base + fake.brk_limit);
	CHECK(heap_allocator_usable_size(&heap, large) == 100U * 1024U);
	fake_fill(large, 100U * 1024U, 21);
	CHECK(fake_verify(large, 100U * 1024U, 21));
	pages_bytes = fake_round_up(100U * 1024U + 64U);
	CHECK(fake.commit >= committed + pages_bytes);
	CHECK(heap_allocator_validate(&heap));

	/* Freeing it unmaps the mapping, and the commit is what it was plus the table. */
	free(large);
	CHECK(fake.commit == committed + fake_table_bytes());
	CHECK(!fake_page_mapped(large));
	CHECK(fake.bad_unmaps == 0);
	CHECK(heap_allocator_usable_size(&heap, large) == 0);
	CHECK(heap_allocator_validate(&heap));
	free(small);
	CHECK(heap_allocator_error_count(&heap) == 0);
	CHECK(heap_allocator_current(&heap) == 0);
}

/*
 * The totals count the bytes handed out apart from the blocks that have a
 * mapping of their own, the grown memory and every mapping, and those
 * mappings of one block each.
 */
static void
test_totals(void)
{
	uint8_t *small;
	uint8_t *large;
	size_t committed;
	size_t in_use;
	size_t mapped;
	size_t large_count;
	size_t large_bytes;

	/* A heap with nothing handed out holds its first arena only. */
	fake_start((size_t)16 << 20);
	fake_enable_ops();
	committed = fake.commit;
	heap_allocator_totals(&heap, &in_use, &mapped, &large_count, &large_bytes);
	CHECK(in_use == 0);
	CHECK(mapped == FAKE_ARENA);
	CHECK(large_count == 0);
	CHECK(large_bytes == 0);

	/* A small block is in use, and the grown memory is the same size. */
	small = malloc(1000);
	CHECK(small != NULL);
	heap_allocator_totals(&heap, &in_use, &mapped, &large_count, &large_bytes);
	CHECK(in_use == 1000);
	CHECK(mapped == fake.brk_size);
	CHECK(large_count == 0);

	/* A large block has a mapping of its own: counted there, not in use. */
	large = malloc(100 * 1024);
	CHECK(large != NULL);
	heap_allocator_totals(&heap, &in_use, &mapped, &large_count, &large_bytes);
	CHECK(in_use == 1000);
	CHECK(large_count == 1);
	CHECK(large_bytes >= 100U * 1024U);
	CHECK(large_bytes % fake.page == 0);
	CHECK(large_bytes == fake.commit - committed - fake_table_bytes());
	CHECK(mapped == fake.brk_size + large_bytes);

	/* A null pointer is skipped, and the answers are the same. */
	heap_allocator_totals(&heap, NULL, &mapped, NULL, NULL);
	CHECK(mapped == fake.brk_size + large_bytes);

	/* Freeing the large block takes its mapping out of the totals. */
	free(large);
	heap_allocator_totals(&heap, &in_use, &mapped, &large_count, &large_bytes);
	CHECK(in_use == 1000);
	CHECK(large_count == 0);
	CHECK(large_bytes == 0);
	CHECK(mapped == fake.brk_size);

	/* Freeing the small block leaves nothing in use. */
	free(small);
	heap_allocator_totals(&heap, &in_use, &mapped, &large_count, &large_bytes);
	CHECK(in_use == 0);
	CHECK(heap_allocator_error_count(&heap) == 0);

	/* A heap that is not there has no totals. */
	heap_allocator_totals(NULL, &in_use, &mapped, &large_count, &large_bytes);
	CHECK(in_use == 0 && mapped == 0 && large_count == 0 && large_bytes == 0);
}

/*
 * A mapping of its own is resized as a mapping: it takes the free pages after
 * it, moves when something is there, and gives pages back when it shrinks, and
 * a failure to give them back still succeeds.
 */
static void
test_dedicated_realloc(void)
{
	uint8_t *block;
	uint8_t *grown;
	uint8_t *end;
	size_t committed;

	/* (a) Grows where the pages after it are free: the address stays. */
	fake_start((size_t)16 << 20);
	fake_enable_ops();
	block = malloc(100 * 1024);
	CHECK(block != NULL);
	fake_fill(block, 100U * 1024U, 31);
	grown = realloc(block, 200 * 1024);
	CHECK(grown == block);
	CHECK(fake.map_at_calls >= 1U);
	CHECK(fake_verify(grown, 100U * 1024U, 31));
	CHECK(heap_allocator_usable_size(&heap, grown) == 200U * 1024U);
	CHECK(heap_allocator_validate(&heap));

	/* The old address is a valid pointer for free, with the whole new size back. */
	fake_fill(grown, 200U * 1024U, 32);
	free(grown);
	CHECK(heap_allocator_validate(&heap));
	CHECK(fake.commit == FAKE_ARENA + fake_table_bytes());

	/* (b) Moves when something occupies the page after it. */
	block = malloc(100 * 1024);
	CHECK(block != NULL);
	fake_fill(block, 100U * 1024U, 33);
	end = fake_mapping_end(block);
	fake_obstacle(end, 1);
	grown = realloc(block, 300 * 1024);
	CHECK(grown != NULL);
	CHECK(grown != block);
	CHECK(fake_verify(grown, 100U * 1024U, 33));
	CHECK(!fake_page_mapped(block));
	CHECK(fake.bad_unmaps == 0);
	CHECK(heap_allocator_validate(&heap));
	free(grown);
	CHECK(heap_allocator_validate(&heap));

	/* (c) Shrinks: the pages after the block's end go back. */
	fake_start((size_t)16 << 20);
	fake_enable_ops();
	block = malloc(300 * 1024);
	CHECK(block != NULL);
	fake_fill(block, 300U * 1024U, 34);
	committed = fake.commit;
	grown = realloc(block, 20 * 1024);
	CHECK(grown == block);
	CHECK(fake.commit < committed);
	CHECK(fake_verify(grown, 20U * 1024U, 34));
	CHECK(!fake_page_mapped(grown + 200U * 1024U));
	CHECK(heap_allocator_usable_size(&heap, grown) == 20U * 1024U);
	CHECK(heap_allocator_validate(&heap));

	/* (d) A shrink the system refuses still succeeds, with the pages kept. */
	committed = fake.commit;
	fake.fail_every_unmap = 1;
	grown = realloc(grown, 9 * 1024);
	CHECK(grown == block);
	CHECK(fake.commit == committed);
	CHECK(fake_verify(grown, 9U * 1024U, 34));
	CHECK(heap_allocator_usable_size(&heap, grown) == 9U * 1024U);
	CHECK(heap_allocator_validate(&heap));
	fake.fail_every_unmap = 0;
	free(grown);
	CHECK(heap_allocator_validate(&heap));
	CHECK(fake.commit == FAKE_ARENA + fake_table_bytes());
	CHECK(heap_allocator_error_count(&heap) == 0);
}

/*
 * A block doubled until it is several times the brk area passes, and the
 * memory committed at any time is the old block, the new one, and a little.
 */
static void
test_doubling_realloc_with_ops(void)
{
	uint8_t *block;
	uint8_t *grown;
	size_t size;
	size_t old_size;
	size_t limit;
	size_t slack;

	/* A brk area of 4 MiB, and doubling up to 64 MiB of the 252 MiB map area. */
	limit = (size_t)4 << 20;
	fake_start(limit);
	fake_enable_ops();
	size = 1024;
	block = malloc(size);
	CHECK(block != NULL);
	fake_fill(block, size, 41);
	slack = FAKE_ARENA + fake_table_bytes() + 16U * fake.page;

	/* Doubles while the result fits. */
	while (size < ((size_t)64 << 20)) {
		old_size = size;
		size *= 2U;
		fake.commit_peak = fake.commit;
		grown = realloc(block, size);
		CHECK(grown != NULL);
		if (grown == NULL)
			return;
		block = grown;
		CHECK(fake_verify(block, old_size, 41));
		CHECK(heap_allocator_validate(&heap));
		CHECK(fake.commit_peak <= old_size + size + slack);
		CHECK(fake.commit <= size + slack);
		fake_fill(block, size, 41);
	}

	/* The block is several times the brk area. */
	CHECK(size > limit * 4U);
	free(block);
	CHECK(fake.commit == FAKE_ARENA + fake_table_bytes());
	CHECK(heap_allocator_error_count(&heap) == 0);
	CHECK(fake.bad_unmaps == 0);
}

/*
 * A block of a large size at an alignment is aligned, whole, and given back
 * whole.
 */
static void
test_aligned(void)
{
	static const size_t alignments[] = {4096U, 65536U, (size_t)1 << 20};
	uint8_t *block;
	size_t index;
	size_t alignment;
	size_t size;

	/* Each alignment, at a size above the threshold. */
	fake_start((size_t)16 << 20);
	fake_enable_ops();
	size = 64U * 1024U;
	for (index = 0; index < sizeof(alignments) / sizeof(alignments[0]); index++) {
		alignment = alignments[index];
		block = heap_allocator_aligned_alloc(&heap, alignment, size);
		CHECK(block != NULL);
		if (block == NULL)
			return;
		CHECK(((uintptr_t)block & (alignment - 1U)) == 0);
		CHECK(block >= fake.base + fake.brk_limit);
		fake_fill(block, size, 51);
		CHECK(fake_verify(block, size, 51));
		CHECK(heap_allocator_validate(&heap));
		heap_allocator_free(&heap, block);
		CHECK(heap_allocator_validate(&heap));
		CHECK(fake.commit == FAKE_ARENA + fake_table_bytes());
	}
	CHECK(fake.bad_unmaps == 0);
	CHECK(heap_allocator_error_count(&heap) == 0);
}

/*
 * A pointer the heap did not give is refused, and nothing is read through it
 * that is not the heap's: a freed mapping, the middle of one, the address just
 * after one, the end of the grown memory, a stack address.
 */
static void
test_invalid_pointers(void)
{
	uint8_t *block;
	uint8_t *other;
	uint8_t *end;
	uint8_t *brk_end;
	uint8_t *grown;
	uint8_t local[64];
	size_t errors;
	size_t limit;

	/* A heap whose grown memory can be filled, so that a mapping may begin where it ends. */
	limit = (size_t)128 << 10;
	fake_start(limit);
	fake_enable_ops();

	/* The table of mappings goes to the top of the map area, so that the bottom is free for a block. */
	fake.place_high = 1;
	block = malloc(100 * 1024);
	CHECK(block != NULL);
	errors = heap_allocator_error_count(&heap);

	/* A second free of a freed mapping is an error. */
	free(block);
	CHECK(heap_allocator_error_count(&heap) == errors);
	free(block);
	errors++;
	CHECK(heap_allocator_error_count(&heap) == errors);

	/* An address in the middle of a mapping's block is refused by free and realloc. */
	other = malloc(100 * 1024);
	CHECK(other != NULL);
	free(other + 4096);
	errors++;
	CHECK(heap_allocator_error_count(&heap) == errors);
	grown = realloc(other + 4096, 10);
	CHECK(grown == NULL);
	errors++;
	CHECK(heap_allocator_error_count(&heap) == errors);

	/* The address just after the mapping is refused. */
	end = fake_mapping_end(other);
	free(end);
	errors++;
	CHECK(heap_allocator_error_count(&heap) == errors);
	CHECK(heap_allocator_usable_size(&heap, end) == 0);
	free(other);

	/* A stack address is refused. */
	free(local);
	errors++;
	CHECK(heap_allocator_error_count(&heap) == errors);
	CHECK(realloc(local, 10) == NULL);
	errors++;
	CHECK(heap_allocator_error_count(&heap) == errors);
	CHECK(heap_allocator_validate(&heap));

	/* Fills the grown memory so that its end meets the map area, and puts a mapping there. */
	while ((uint8_t *)heap.end < fake.base + limit) {
		other = malloc(4000);
		CHECK(other != NULL);
		if (other == NULL)
			return;
	}
	brk_end = heap.end;
	block = malloc(100 * 1024);
	CHECK(block != NULL);
	CHECK(block - brk_end > 0 && block - brk_end < 256);
	free(brk_end);
	errors++;
	CHECK(heap_allocator_error_count(&heap) == errors);
	free(block);
	CHECK(heap_allocator_validate(&heap));
	CHECK(fake.bad_unmaps == 0);
}

/*
 * A mapping the system refuses to take back stays as free memory that the
 * next small request uses, and the heap is intact.
 */
static void
test_unmap_failure(void)
{
	uint8_t *block;
	uint8_t *small;
	uint8_t *again;
	size_t bytes_before;

	/* Frees a mapping while the system refuses to unmap. */
	fake_start((size_t)16 << 20);
	fake_enable_ops();

	/* Uses up what is free of the grown memory, so that the mapping's block is the one a small request meets. */
	while (heap_allocator_largest_free(&heap) >= 4000U) {
		small = malloc(4000);
		CHECK(small != NULL);
		if (small == NULL)
			return;
	}
	bytes_before = heap_allocator_current(&heap);
	block = malloc(100 * 1024);
	CHECK(block != NULL);
	fake.fail_every_unmap = 1;
	free(block);
	fake.fail_every_unmap = 0;
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_error_count(&heap) == 0);
	CHECK(heap_allocator_current(&heap) == bytes_before);

	/* A small request is served from the memory that stayed. */
	small = malloc(4000);
	CHECK(small != NULL);
	CHECK(small >= block - 64U && small < block + 100U * 1024U);
	CHECK(heap_allocator_validate(&heap));
	fake_fill(small, 4000, 61);
	free(small);
	CHECK(heap_allocator_validate(&heap));

	/* And again, after it was freed. */
	again = malloc(4000);
	CHECK(again != NULL);
	CHECK(again >= block - 64U && again < block + 100U * 1024U);
	free(again);
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_error_count(&heap) == 0);
}

/*
 * What the system cannot back fails at the request: NULL and ENOMEM, with the
 * old block of a realloc untouched and nothing leaked by a failure in the
 * middle of making a mapping.
 */
static void
test_out_of_memory(void)
{
	uint8_t *block;
	uint8_t *grown;
	void *result;
	size_t committed;
	size_t held;
	volatile size_t huge;

	/* The commit limit refuses malloc, calloc, aligned, and realloc of a large size. */
	fake_start((size_t)16 << 20);
	fake_enable_ops();
	block = malloc(100 * 1024);
	CHECK(block != NULL);
	fake_fill(block, 100U * 1024U, 71);
	fake.commit_limit = fake.commit + ((size_t)1 << 20);
	errno = 0;
	result = malloc((size_t)2 << 20);
	CHECK(result == NULL && errno == ENOMEM);
	errno = 0;
	result = calloc(1, (size_t)2 << 20);
	CHECK(result == NULL && errno == ENOMEM);
	result = heap_allocator_aligned_alloc(&heap, 65536, (size_t)2 << 20);
	CHECK(result == NULL);
	errno = 0;
	grown = realloc(block, (size_t)2 << 20);
	CHECK(grown == NULL && errno == ENOMEM);
	CHECK(fake_verify(block, 100U * 1024U, 71));
	CHECK(heap_allocator_usable_size(&heap, block) == 100U * 1024U);
	CHECK(heap_allocator_validate(&heap));

	/* A size no address space holds fails too. */
	errno = 0;
	huge = SIZE_MAX - 8U;
	result = malloc(huge);
	CHECK(result == NULL && errno == ENOMEM);
	errno = 0;
	huge = (size_t)0xFFFFF000U;
	result = malloc(huge);
	CHECK(result == NULL && errno == ENOMEM);
#if UINTPTR_MAX > 0xffffffffU
	/* A size just over 4 GiB is not rounded down to a small block. */
	huge = ((size_t)1 << 32) + 1000U;
	errno = 0;
	result = malloc(huge);
	CHECK(result == NULL && errno == ENOMEM);
#endif
	huge = SIZE_MAX - 16U;
	errno = 0;
	result = malloc(huge);
	CHECK(result == NULL && errno == ENOMEM);
	result = heap_allocator_aligned_alloc(&heap, 4096, SIZE_MAX - 4096U);
	CHECK(result == NULL);
	result = heap_allocator_aligned_alloc(&heap, (size_t)1 << 20, huge);
	CHECK(result == NULL);
	CHECK(heap_allocator_validate(&heap));
	free(block);

	/* A failure making the first table leaves nothing taken.  The grown memory cannot grow, so that a request has nowhere else to go. */
	fake_start(FAKE_ARENA);
	fake_enable_ops();
	committed = fake.commit;
	fake.fail_map_call = 1;
	CHECK(malloc(100 * 1024) == NULL);
	CHECK(fake.commit == committed);
	CHECK(fake_table_bytes() == 0);

	/* A failure making the mapping after the table was made leaves only the table. */
	fake.fail_map_call = fake.map_calls + 2U;
	CHECK(malloc(100 * 1024) == NULL);
	CHECK(fake.commit == committed + fake_table_bytes());
	CHECK(heap_allocator_validate(&heap));

	/* Afterwards a request succeeds. */
	block = malloc(100 * 1024);
	CHECK(block != NULL);
	free(block);
	CHECK(fake.commit == committed + fake_table_bytes());

	/* A failure growing a full table leaves the table and the mappings as they were. */
	held = 0;
	while (heap.segment_count < heap.segment_capacity || heap.segment_capacity == 0) {
		block = malloc(100 * 1024);
		CHECK(block != NULL);
		if (block == NULL)
			return;
		held++;
	}
	committed = fake.commit;
	fake.fail_map_call = fake.map_calls + 1U;
	CHECK(malloc(100 * 1024) == NULL);
	CHECK(fake.commit == committed);
	CHECK(heap_allocator_validate(&heap));
	block = malloc(100 * 1024);
	CHECK(block != NULL);
	CHECK(heap_allocator_validate(&heap));
	CHECK(held > 0);

	/* A reset gives every mapping and the table back, leaving the grown memory. */
	heap_allocator_reset(&heap);
	CHECK(heap_allocator_validate(&heap));
	CHECK(fake.commit == fake.brk_size);
	CHECK(fake.bad_unmaps == 0);
}

/*
 * Small blocks go on being given after the grown memory is full: they come
 * from mappings, and when all are freed one mapping is kept and the rest go
 * back.
 */
static void
test_small_blocks_past_the_brk(void)
{
	enum { BLOCK_SIZE = 64 };
	uint8_t **blocks;
	size_t limit;
	size_t count;
	size_t index;
	size_t total;
	size_t in_use;
	size_t mapped;
	size_t large_count;

	/* A grown memory of 256 KiB, filled four times over with 64-byte blocks. */
	limit = (size_t)256 << 10;
	fake_start(limit);
	fake_enable_ops();
	count = limit * 4U / BLOCK_SIZE;
	blocks = mmap(NULL, count * sizeof(blocks[0]), PROT_READ | PROT_WRITE,
		      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(blocks != MAP_FAILED);
	if (blocks == MAP_FAILED)
		return;
	total = 0;
	for (index = 0; index < count; index++) {
		blocks[index] = malloc(BLOCK_SIZE);
		if (blocks[index] == NULL)
			break;
		memset(blocks[index], (int)(index & 0xFFU), BLOCK_SIZE);
		total++;
	}
	CHECK(total == count);
	CHECK(heap.segment_count > 0);
	CHECK(heap_allocator_validate(&heap));

	/* The totals count every block, and the mappings beyond the grown memory (no large block). */
	heap_allocator_totals(&heap, &in_use, &mapped, &large_count, NULL);
	CHECK(in_use == count * BLOCK_SIZE);
	CHECK(large_count == 0);
	CHECK(mapped == fake.commit - fake_table_bytes());

	/* The contents survived, and each block is the one that was written. */
	for (index = 0; index < total; index++)
		CHECK(blocks[index][0] == (uint8_t)(index & 0xFFU) &&
		      blocks[index][BLOCK_SIZE - 1] == (uint8_t)(index & 0xFFU));

	/* Frees all of them: one mapping is left, and the system holds what it should. */
	for (index = 0; index < total; index++)
		free(blocks[index]);
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_current(&heap) == 0);
	CHECK(heap.segment_count == 1);
	CHECK(heap.spare != NULL);
	CHECK(fake.commit == fake.brk_size + fake_table_bytes() + fake_ops.segment_size);
	CHECK(fake.bad_unmaps == 0);
	CHECK(heap_allocator_error_count(&heap) == 0);

	/* The kept mapping serves the next request without a map. */
	index = fake.map_calls;
	blocks[0] = malloc(BLOCK_SIZE);
	CHECK(blocks[0] != NULL);
	CHECK(fake.map_calls == index);
	free(blocks[0]);
	munmap(blocks, count * sizeof(blocks[0]));
}

/*
 * Small blocks of a mapping pass through the thread's cache: one comes out of
 * it and goes back, and the free of a pointer into a mapping takes the heap's
 * own path.
 */
static void
test_thread_cache_with_segments(void)
{
	/* One more than a multiple of eight, so that the cache holds blocks when the heap is validated. */
	enum { COUNT = 6001 };
	static uint8_t *blocks[COUNT];
	size_t index;
	size_t limit;

	/* A heap that the cache may serve, with a grown memory that fills early. */
	fake_use_cache = 1;
	limit = (size_t)128 << 10;
	fake_start(limit);
	fake_enable_ops();
	for (index = 0; index < COUNT; index++) {
		blocks[index] = heap_alloc_active(48);
		CHECK(blocks[index] != NULL);
		if (blocks[index] == NULL)
			break;
		memset(blocks[index], 0x5A, 48);
	}
	CHECK(heap.segment_count > 0);
	CHECK(heap_allocator_validate(&heap));

	/* Frees them all, and gives the cache's blocks back. */
	for (index = 0; index < COUNT; index++) {
		if (blocks[index] != NULL)
			heap_free_active(blocks[index]);
	}
	__libc_heap_thread_exit();
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_current(&heap) == 0);
	CHECK(heap_allocator_error_count(&heap) == 0);
	fake_use_cache = 0;
}

/*
 * A small block resized through the thread's cache keeps its contents and its
 * place when the size still fits it, and leaves the heap's counts right; a
 * large one and a pointer that is not a block take the heap's own path.
 */
static void
test_thread_cache_realloc(void)
{
	uint8_t *block;
	uint8_t *grown;
	uint8_t *other;
	size_t size;
	unsigned long locks;

	locks = 0;

	/* A new block, one byte at a time up to where the cache serves no more, and past it. */
	fake_use_cache = 1;
	fake_start((size_t)16 << 20);
	block = heap_realloc_active(NULL, 1);
	CHECK(block != NULL);
	if (block == NULL)
		return;
	block[0] = 0;
	other = heap_alloc_active(48);
	for (size = 2; size < 1200U; size++) {
		grown = heap_realloc_active(block, size);
		CHECK(grown != NULL);
		if (grown == NULL)
			return;
		if ((size - 1U) % 16U != 0U && size < 512U)
			CHECK(grown == block);
		CHECK(grown[size - 2U] == (uint8_t)((size - 2U) * 7U));
		CHECK(heap_usable_size_active(grown) == size);
		block = grown;
		block[size - 1U] = (uint8_t)((size - 1U) * 7U);
	}
	for (size = 0; size < 1199U; size++)
		CHECK(block[size] == (uint8_t)(size * 7U));

	/* It shrinks, to nothing too, with its first bytes. */
	block = heap_realloc_active(block, 40);
	CHECK(block != NULL && block[39] == (uint8_t)(39U * 7U));
	block = heap_realloc_active(block, 0);
	CHECK(block != NULL && block[0] == 0);
	CHECK(heap_usable_size_active(block) == 1);

	/* A block that was freed, and an address inside one, are refused and counted. */
	heap_free_active(block);
	CHECK(heap_realloc_active(block, 20) == NULL);
	CHECK(heap_realloc_active(other + 16, 20) == NULL);
	CHECK(heap_allocator_error_count(&heap) == 2);

	/* A buffer that starts at 256 bytes and doubles once does not take the lock, once the cache has both. */
	for (size = 0; size < 20U; size++) {
		if (size == 1U)
			locks = fake_locks;
		block = heap_realloc_active(NULL, 256);
		CHECK(block != NULL);
		block = heap_realloc_active(block, 512);
		CHECK(block != NULL);
		heap_free_active(block);
	}
	CHECK(fake_locks == locks);

	/* Nothing is left in use once all is given back. */
	heap_free_active(other);
	__libc_heap_thread_exit();
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_current(&heap) == 0);
	fake_use_cache = 0;
}

/*
 * Small blocks are given from many free places a little larger than they are,
 * too little larger to be split: most requests do not take the lock, the heap
 * does not grow while there are such places, and a block keeps the place's
 * room, is judged when it is freed twice, and serves a request of the place's
 * size afterwards.
 *
 * The count is one more than a multiple of eight, so that the cache still holds
 * blocks when the heap is validated: its count of bytes in use is exact only
 * once the thread's change was given to it.
 */
static void
test_thread_cache_roomy_holes(void)
{
	enum { HOLES = 801, HOLE_SIZE = 160, WALL_SIZE = 32, BLOCK_SIZE = 128 };
	static uint8_t *holes[HOLES];
	static uint8_t *walls[HOLES];
	static uint8_t *blocks[HOLES];
	size_t index;
	size_t hole;
	size_t grown;
	size_t in_holes;
	unsigned long locks;
	uint8_t *block;

	/* Lays out the places, each with a block in use after it, and frees them past the cache. */
	fake_use_cache = 1;
	fake_start((size_t)16 << 20);
	for (index = 0; index < HOLES; index++) {
		holes[index] = heap_allocator_alloc(&heap, HOLE_SIZE);
		walls[index] = heap_allocator_alloc(&heap, WALL_SIZE);
		CHECK(holes[index] != NULL && walls[index] != NULL);
		if (holes[index] == NULL || walls[index] == NULL)
			return;
	}
	for (index = 0; index < HOLES; index++)
		heap_allocator_free(&heap, holes[index]);
	CHECK(heap_allocator_validate(&heap));

	/* Asks for as many smaller blocks: one request in eight takes the lock, and no memory is added. */
	grown = fake.brk_size;
	locks = fake_locks;
	for (index = 0; index < HOLES; index++) {
		blocks[index] = heap_alloc_active(BLOCK_SIZE);
		CHECK(blocks[index] != NULL);
		if (blocks[index] == NULL)
			return;
		fake_fill(blocks[index], BLOCK_SIZE, (unsigned)index);
	}
	CHECK(fake_locks - locks <= HOLES / 8U + 1U);
	CHECK(fake.brk_size == grown);
	CHECK(heap_allocator_validate(&heap));

	/* Each block lies in one of the places, holds what was written, and counts the bytes asked for. */
	in_holes = 0;
	for (index = 0; index < HOLES; index++) {
		for (hole = 0; hole < HOLES; hole++) {
			if (holes[hole] == blocks[index])
				in_holes++;
		}
		CHECK(fake_verify(blocks[index], BLOCK_SIZE, (unsigned)index));
		CHECK(heap_usable_size_active(blocks[index]) == BLOCK_SIZE);
	}
	CHECK(in_holes == HOLES);

	/* A block grows to the place's size where it is, and comes back for a request of that size. */
	locks = fake_locks;
	block = heap_realloc_active(blocks[1], HOLE_SIZE);
	CHECK(block == blocks[1]);
	heap_free_active(blocks[1]);
	block = heap_alloc_active(HOLE_SIZE);
	CHECK(block == blocks[1]);
	CHECK(fake_locks == locks);

	/* A second free of a block is counted as an error and changes nothing. */
	heap_free_active(blocks[0]);
	heap_free_active(blocks[0]);
	CHECK(heap_allocator_error_count(&heap) == 1);

	/* Nothing is left in use once all is given back. */
	for (index = 1; index < HOLES; index++)
		heap_free_active(blocks[index]);
	for (index = 0; index < HOLES; index++)
		heap_free_active(walls[index]);
	__libc_heap_thread_exit();
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_current(&heap) == 0);
	CHECK(heap_allocator_error_count(&heap) == 1);
	fake_use_cache = 0;
}

/*
 * A free end of the grown memory is given back down to what is to be kept,
 * never below the memory the heap started with, and the pages that went
 * cannot be touched; the heap grows again afterwards.
 */
static void
test_trim(void)
{
	enum { COUNT = 100, BLOCK_SIZE = 4000 };
	uint8_t *blocks[COUNT];
	size_t index;
	size_t before;
	size_t kept_size;

	/* Grows the grown memory to about 400 KiB with small blocks. */
	fake_start((size_t)16 << 20);
	fake_enable_ops();
	for (index = 0; index < COUNT; index++) {
		blocks[index] = malloc(BLOCK_SIZE);
		CHECK(blocks[index] != NULL);
		if (blocks[index] == NULL)
			return;
		fake_fill(blocks[index], BLOCK_SIZE, (unsigned)index);
	}
	before = fake.brk_size;
	CHECK(before > FAKE_ARENA * 4U);

	/* Frees all but one in the middle: the free end behind it is given back. */
	for (index = 0; index < COUNT; index++) {
		if (index != 60U)
			free(blocks[index]);
	}
	CHECK(fake.shrink_calls >= 1U);
	CHECK(fake.brk_size < before);
	CHECK((uint8_t *)heap.end == fake.base + fake.brk_size);
	CHECK(!fake_page_mapped(fake.base + fake.brk_size));
	CHECK(fake.commit == fake.brk_size);
	CHECK(fake_verify(blocks[60], BLOCK_SIZE, 60));
	CHECK(heap_allocator_validate(&heap));

	/* What is kept is the free end's keep, past the block that stays. */
	kept_size = (size_t)(heap.end - (uint8_t *)blocks[60]);
	CHECK(kept_size >= fake_ops.trim_keep);
	CHECK(kept_size < fake_ops.trim_keep + 2U * fake.page + BLOCK_SIZE + 64U);

	/* Freeing the last block gives back down to the memory the heap started with. */
	free(blocks[60]);
	CHECK(fake.brk_size == FAKE_ARENA);
	CHECK((uint8_t *)heap.end == fake.base + FAKE_ARENA);
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_current(&heap) == 0);

	/* The heap grows again at the end it has now. */
	for (index = 0; index < COUNT; index++) {
		blocks[index] = malloc(BLOCK_SIZE);
		CHECK(blocks[index] != NULL);
		if (blocks[index] == NULL)
			return;
	}
	CHECK(fake.brk_size > FAKE_ARENA * 4U);
	CHECK(heap_allocator_validate(&heap));
	for (index = 0; index < COUNT; index++)
		free(blocks[index]);
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_error_count(&heap) == 0);
}

/* The next number of a fixed pseudo-random sequence, so that a failure repeats. */
static unsigned
random_next(
	unsigned *state)
{
	*state = *state * 1103515245U + 12345U;
	return (*state >> 8) & 0xFFFFFFU;
}

/*
 * A long run of mixed requests across the threshold: each block holds a
 * pattern that is checked before it changes, and the heap is validated now
 * and then.
 */
static void
test_random_operations(void)
{
	enum { SLOTS = 400 };
	struct slot {
		uint8_t *pointer;
		size_t size;
		unsigned seed;
	};
	static struct slot slots[SLOTS];
	unsigned state;
	unsigned operation;
	unsigned choice;
	size_t index;
	size_t size;
	size_t step;
	size_t alignment;
	uint8_t *pointer;

	/* A small brk area, so that the grown memory fills and mappings are used. */
	fake_start((size_t)8 << 20);
	fake_enable_ops();
	memset(slots, 0, sizeof(slots));
	state = 12345U;

	/* Each step acts on one slot. */
	for (step = 0; step < 100000U; step++) {
		index = random_next(&state) % SLOTS;
		operation = random_next(&state) % 10U;
		choice = random_next(&state) % 100U;

		/* A size across the threshold: mostly small, sometimes large. */
		if (choice < 70U)
			size = 1U + random_next(&state) % 2000U;
		else if (choice < 90U)
			size = 1U + random_next(&state) % 30000U;
		else
			size = 1U + random_next(&state) % 400000U;

		/* An empty slot is filled by one of three ways of asking. */
		if (slots[index].pointer == NULL) {
			if (operation < 6U) {
				pointer = malloc(size);
			} else if (operation < 8U) {
				pointer = calloc(1, size);
				if (pointer != NULL) {
					size_t offset;
					for (offset = 0; offset < size; offset++)
						CHECK(pointer[offset] == 0);
				}
			} else {
				alignment = (size_t)32U << (random_next(&state) % 11U);
				pointer = heap_allocator_aligned_alloc(&heap, alignment, size);
				if (pointer != NULL)
					CHECK(((uintptr_t)pointer & (alignment - 1U)) == 0);
			}
			if (pointer != NULL) {
				slots[index].pointer = pointer;
				slots[index].size = size;
				slots[index].seed = random_next(&state);
				fake_fill(pointer, size, slots[index].seed);
			}
			continue;
		}

		/* A held slot is checked, and then freed or resized. */
		if (!fake_verify(slots[index].pointer, slots[index].size, slots[index].seed)) {
			printf("FAIL step %zu: contents of slot %zu changed\n", step, index);
			failures++;
			return;
		}
		if (operation < 5U) {
			free(slots[index].pointer);
			slots[index].pointer = NULL;
		} else {
			pointer = realloc(slots[index].pointer, size);
			if (pointer != NULL) {
				size_t kept;
				kept = size < slots[index].size ? size : slots[index].size;
				if (!fake_verify(pointer, kept, slots[index].seed)) {
					printf("FAIL step %zu: realloc lost contents\n", step);
					failures++;
					return;
				}
				slots[index].pointer = pointer;
				slots[index].size = size;
				fake_fill(pointer, size, slots[index].seed);
			}
		}

		/* The heap is sound every so often. */
		if (step % 500U == 0U && !heap_allocator_validate(&heap)) {
			printf("FAIL step %zu: heap invalid\n", step);
			failures++;
			return;
		}
	}

	/* Frees everything and checks the heap and the system agree. */
	for (index = 0; index < SLOTS; index++) {
		if (slots[index].pointer != NULL)
			free(slots[index].pointer);
	}
	CHECK(heap_allocator_validate(&heap));
	CHECK(heap_allocator_current(&heap) == 0);
	CHECK(heap_allocator_error_count(&heap) == 0);
	CHECK(fake.bad_unmaps == 0);
}
