/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's pathname buffers on the host.
 *
 * It checks that a buffer can hold the longest pathname, that a buffer
 * given back is kept and handed out again without the heap, that the
 * buffers given back beyond what is kept go back to the heap, that a short
 * heap makes the take fail instead of returning a bad buffer once nothing
 * is kept, and that giving back nothing frees nothing.  The heap and the
 * spinlock are replaced by stand-ins.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Isrc -Iinclude src/kern/vfs/path-buffer.c \
 *      tests/path-buffer-host-test.c -o build/tmp/path-buffer-host-test
 *   build/tmp/path-buffer-host-test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kern/path-buffer.h"
#include "kern/lock.h"

/*
 * The number of checks that held.
 *
 * Every check that holds adds to it; main reports it at the end.
 */
static unsigned test_passes;

/*
 * The number of checks that failed.
 *
 * Every check adds to it on failure; main reports it at the end and exits
 * with failure when it is not zero.
 */
static unsigned test_failures;

/*
 * How many buffers the stand-in heap has handed out and taken back.
 *
 * They are compared to see that a give-back frees exactly one buffer.
 */
static unsigned test_malloc_count;
static unsigned test_free_count;

/*
 * The size the stand-in heap was last asked for.
 *
 * It is compared with the size the header promises.
 */
static size_t test_last_size;

/*
 * Whether the stand-in heap reports that it has no room.
 *
 * It is set to make the next take fail.
 */
static int test_heap_empty;

void *
kern_malloc(
	size_t size);

void
kern_free(
	void *pointer);

/*
 * How deep the stand-in spinlock is held: the take and the give-back must
 * leave it as they found it.
 */
static int test_lock_depth;

/* The most buffers a check takes at once, more than the cache keeps. */
#define TEST_MANY	64U

static void test_expect(int condition, const char *what);
static void test_take_and_fill(void);
static void test_reuse(void);
static void test_overflow(void);
static void test_short_heap(void);
static void test_give_back_nothing(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_take_and_fill();
	test_reuse();
	test_overflow();
	test_short_heap();
	test_give_back_nothing();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("path-buffer-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("path-buffer-host-test: PASS %u\n", test_passes);
	return 0;
}

/* Counts and names a check. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* A check that holds is counted. */
	if (condition) {
		test_passes++;
		return;
	}

	/* Names the failed check. */
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* Stands in for the kernel heap: counts the takes and can run out. */
void *
kern_malloc(
	size_t size)
{
	/* Records what was asked for. */
	test_last_size = size;

	/* Reports a heap with no room. */
	if (test_heap_empty)
		return NULL;

	/* Hands out a buffer the sanitizer can watch. */
	test_malloc_count++;
	return malloc(size);
}

/* Stands in for the kernel heap: counts the give-backs. */
void
kern_free(
	void *pointer)
{
	/* Counts the give-back and frees the buffer. */
	test_free_count++;
	free(pointer);
}

/* Stands in for the kernel spinlock: counts how deep it is held. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;

	/* Holds the lock one level deeper. */
	test_lock_depth++;
	return 0;
}

/* Stands in for the kernel spinlock: releases one level. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;

	/* Releases one level. */
	test_lock_depth--;
}

/* Checks that a taken buffer holds the longest pathname with its NUL. */
static void
test_take_and_fill(void)
{
	char *buffer;

	/* Takes one buffer from an empty cache. */
	test_malloc_count = 0U;
	test_free_count = 0U;
	test_heap_empty = 0;
	buffer = kern_path_buffer_get();
	test_expect(buffer != NULL, "a buffer is taken");
	test_expect(test_last_size == KERN_PATH_BUFFER_BYTES, "a buffer is the promised size");
	test_expect(test_malloc_count == 1U, "a take from an empty cache asks the heap once");
	test_expect(test_lock_depth == 0, "a take leaves the lock released");
	if (buffer == NULL)
		return;

	/* Fills every promised byte, which the sanitizer checks. */
	memset(buffer, 'a', KERN_PATH_BUFFER_BYTES - 1U);
	buffer[KERN_PATH_BUFFER_BYTES - 1U] = '\0';
	test_expect(strlen(buffer) == KERN_PATH_BUFFER_BYTES - 1U, "a buffer holds the longest pathname");

	/* Gives the buffer back, which keeps it. */
	kern_path_buffer_put(buffer);
	test_expect(test_free_count == 0U, "a buffer given back is kept");
	test_expect(test_lock_depth == 0, "a give-back leaves the lock released");
}

/* Checks that a kept buffer is handed out again without the heap. */
static void
test_reuse(void)
{
	char *first;
	char *second;

	/* Takes a buffer, gives it back, and takes again. */
	test_malloc_count = 0U;
	test_free_count = 0U;
	test_heap_empty = 0;
	first = kern_path_buffer_get();
	kern_path_buffer_put(first);
	second = kern_path_buffer_get();
	test_expect(first != NULL && first == second, "the kept buffer is handed out again");
	test_expect(test_malloc_count == 0U, "a kept buffer needs no heap");

	/* A second buffer held at once is a different one. */
	first = kern_path_buffer_get();
	test_expect(first != NULL && first != second, "two buffers held at once differ");

	/* Gives both back. */
	kern_path_buffer_put(first);
	kern_path_buffer_put(second);
	test_expect(test_free_count == 0U, "both buffers are kept");
}

/* Checks that the buffers beyond what is kept go back to the heap. */
static void
test_overflow(void)
{
	char *buffers[TEST_MANY];
	unsigned kept;
	unsigned index;

	/* Takes many buffers at once. */
	test_malloc_count = 0U;
	test_free_count = 0U;
	test_heap_empty = 0;
	for (index = 0; index < TEST_MANY; index++)
		buffers[index] = kern_path_buffer_get();
	test_expect(buffers[TEST_MANY - 1U] != NULL, "many buffers are taken");

	/* Gives them all back; the cache keeps some and frees the rest. */
	for (index = 0; index < TEST_MANY; index++)
		kern_path_buffer_put(buffers[index]);
	kept = TEST_MANY - test_free_count;
	test_expect(kept >= 1U && kept < TEST_MANY, "some buffers are kept and the rest freed");
	/* The two buffers the check before left kept were taken without the heap. */
	test_expect(test_malloc_count + 2U == test_free_count + kept, "every buffer is either kept or freed");

	/* Takes the kept ones without the heap, then the next from it. */
	test_malloc_count = 0U;
	for (index = 0; index < kept; index++)
		buffers[index] = kern_path_buffer_get();
	test_expect(test_malloc_count == 0U, "the kept buffers need no heap");
	buffers[kept] = kern_path_buffer_get();
	test_expect(test_malloc_count == 1U, "a take past the kept buffers asks the heap");

	/* Gives them back. */
	for (index = 0; index <= kept; index++)
		kern_path_buffer_put(buffers[index]);
	test_expect(test_lock_depth == 0, "the lock is released after many takes");
}

/* Checks that a short heap makes the take fail once nothing is kept. */
static void
test_short_heap(void)
{
	char *buffers[TEST_MANY];
	char *buffer;
	unsigned count;
	unsigned index;

	/* Empties the cache while the heap has no room. */
	test_heap_empty = 1;
	count = 0U;
	for (;;) {
		buffer = kern_path_buffer_get();
		if (buffer == NULL || count == TEST_MANY)
			break;
		buffers[count] = buffer;
		count++;
	}
	test_expect(buffer == NULL, "a short heap gives no buffer once the cache is empty");

	/* A heap with room again gives a buffer. */
	test_heap_empty = 0;
	buffer = kern_path_buffer_get();
	test_expect(buffer != NULL, "a heap with room gives a buffer again");
	kern_path_buffer_put(buffer);

	/* Gives the emptied buffers back. */
	for (index = 0; index < count; index++)
		kern_path_buffer_put(buffers[index]);
}

/* Checks that giving back nothing frees nothing. */
static void
test_give_back_nothing(void)
{
	/* Gives back a missing buffer. */
	test_free_count = 0U;
	kern_path_buffer_put(NULL);
	test_expect(test_free_count == 0U, "giving back nothing frees nothing");
	test_expect(test_lock_depth == 0, "giving back nothing leaves the lock released");
}
