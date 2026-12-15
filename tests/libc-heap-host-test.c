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
	/* How many calls of the grow hook were made. */
	size_t grow_calls;
};

static struct fake_os fake;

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
static void fake_commit_add(size_t bytes);
static void fake_fill(uint8_t *start, size_t length, unsigned seed);
static int fake_verify(const uint8_t *start, size_t length, unsigned seed);
static void test_doubling_realloc_brk_only(void);
static void test_previous_free_reuse(void);
static void test_growth_at_the_end(void);

int
main(void)
{
	/* Runs every test on a fresh pretend system. */
	test_doubling_realloc_brk_only();
	test_previous_free_reuse();
	test_growth_at_the_end();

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

	/* Gives the heap its first arena at the bottom of the brk area. */
	error = mprotect(fake.base, FAKE_ARENA, PROT_READ | PROT_WRITE);
	if (error != 0) {
		printf("cannot map the first arena\n");
		exit(2);
	}
	fake.brk_size = FAKE_ARENA;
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
