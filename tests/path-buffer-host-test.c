/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's pathname buffers on the host.
 *
 * It checks that a buffer can hold the longest pathname, that giving a
 * buffer back frees exactly that buffer, that a short heap makes the take
 * fail instead of returning a bad buffer, and that giving back nothing
 * frees nothing.  The heap is replaced by a counting stand-in.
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

static void test_expect(int condition, const char *what);
static void test_take_and_fill(void);
static void test_give_back(void);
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
	test_give_back();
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

/* Checks that a taken buffer holds the longest pathname with its NUL. */
static void
test_take_and_fill(void)
{
	char *buffer;

	/* Takes one buffer. */
	test_malloc_count = 0U;
	test_free_count = 0U;
	test_heap_empty = 0;
	buffer = kern_path_buffer_get();
	test_expect(buffer != NULL, "a buffer is taken");
	test_expect(test_last_size == KERN_PATH_BUFFER_BYTES, "a buffer is the promised size");
	test_expect(test_malloc_count == 1U, "a take asks the heap once");
	if (buffer == NULL)
		return;

	/* Fills every promised byte, which the sanitizer checks. */
	memset(buffer, 'a', KERN_PATH_BUFFER_BYTES - 1U);
	buffer[KERN_PATH_BUFFER_BYTES - 1U] = '\0';
	test_expect(strlen(buffer) == KERN_PATH_BUFFER_BYTES - 1U, "a buffer holds the longest pathname");

	/* Gives the buffer back. */
	kern_path_buffer_put(buffer);
}

/* Checks that a give-back frees exactly one buffer. */
static void
test_give_back(void)
{
	char *first;
	char *second;

	/* Takes two buffers. */
	test_malloc_count = 0U;
	test_free_count = 0U;
	test_heap_empty = 0;
	first = kern_path_buffer_get();
	second = kern_path_buffer_get();
	test_expect(first != NULL && second != NULL, "two buffers are taken");
	test_expect(first != second, "two buffers are different");

	/* Gives one back. */
	kern_path_buffer_put(first);
	test_expect(test_free_count == 1U, "a give-back frees one buffer");

	/* Gives the other back. */
	kern_path_buffer_put(second);
	test_expect(test_free_count == 2U, "every taken buffer is freed");
	test_expect(test_malloc_count == test_free_count, "takes and give-backs match");
}

/* Checks that a short heap makes the take fail. */
static void
test_short_heap(void)
{
	char *buffer;

	/* Takes from a heap with no room. */
	test_malloc_count = 0U;
	test_free_count = 0U;
	test_heap_empty = 1;
	buffer = kern_path_buffer_get();
	test_expect(buffer == NULL, "a short heap gives no buffer");

	/* A heap with room again gives a buffer. */
	test_heap_empty = 0;
	buffer = kern_path_buffer_get();
	test_expect(buffer != NULL, "a heap with room gives a buffer again");
	kern_path_buffer_put(buffer);
}

/* Checks that giving back nothing frees nothing. */
static void
test_give_back_nothing(void)
{
	/* Gives back a missing buffer. */
	test_free_count = 0U;
	kern_path_buffer_put(NULL);
	test_expect(test_free_count == 0U, "giving back nothing frees nothing");
}
