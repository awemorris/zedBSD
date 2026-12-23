/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What tests/libc-regex-host-test.c takes from the host, compiled with the
 * host's headers: the character classes, whose type has another size there,
 * a UTF-8 locale, and an allocator that can be told to fail.
 */

#include <locale.h>
#include <stddef.h>
#include <string.h>
#include <wctype.h>

/* The classes asked for so far; zed_wctype gives out their numbers from 1. */
static wctype_t classes[64];
static unsigned int class_count = 1;

/* How many allocations succeed before one fails, or -1 when none does. */
static long allocations_left = -1;

/* How many bytes the allocations may still have in all, or -1 when there is no limit. */
static long bytes_left = -1;

int test_use_utf8(void);
void test_fail_after(long count);
void test_limit_bytes(long bytes);
unsigned int zed_wctype(const char *name);
int zed_iswctype(unsigned int character, unsigned int class_number);
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *memory, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *memory, size_t size);
static int allocation_fails(size_t size);

/*
 * Selects a UTF-8 locale of the host.  Returns 1, or 0 when it has none.
 */
int
test_use_utf8(void)
{
	const char *selected;

	/* The names it can have. */
	selected = setlocale(LC_ALL, "C.UTF-8");
	if (selected == NULL)
		selected = setlocale(LC_ALL, "en_US.UTF-8");
	if (selected == NULL)
		return 0;

	/* Succeeded: characters have several bytes now. */
	return 1;
}

/*
 * Makes the allocation after count more ones fail; -1 makes none fail.
 */
void
test_fail_after(
	long count)
{
	allocations_left = count;
}

/*
 * Makes the allocations fail that go past so many bytes in all; -1 takes the
 * limit away.
 */
void
test_limit_bytes(
	long bytes)
{
	bytes_left = bytes;
}

/*
 * Finds the number of a character class, 0 when the host has none of the name.
 */
unsigned int
zed_wctype(
	const char *name)
{
	wctype_t found;
	unsigned int i;

	/* Asks the host. */
	found = wctype(name);
	if (found == (wctype_t)0)
		return 0;

	/* Gives a class the same number each time. */
	for (i = 1; i < class_count; i++) {
		if (classes[i] == found)
			return i;
	}
	classes[class_count] = found;
	class_count++;

	/* Reports the new number. */
	return class_count - 1;
}

/*
 * Tells whether a character is in a class.
 */
int
zed_iswctype(
	unsigned int character,
	unsigned int class_number)
{
	int member;

	/* Asks the host. */
	member = iswctype((wint_t)character, classes[class_number]);

	/* Reports its answer. */
	return member;
}

/*
 * Allocates memory, unless it is the turn of a failure.
 */
void *
__wrap_malloc(
	size_t size)
{
	void *memory;
	int fails;

	/* The linker sends every malloc of the test here. */
	fails = allocation_fails(size);
	if (fails)
		return NULL;
	memory = __real_malloc(size);

	/* Reports what the host gave. */
	return memory;
}

/*
 * Allocates cleared memory, unless it is the turn of a failure.
 */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	void *memory;
	int fails;

	/* The linker sends every calloc of the test here. */
	fails = allocation_fails(count * size);
	if (fails)
		return NULL;
	memory = __real_calloc(count, size);

	/* Reports what the host gave. */
	return memory;
}

/*
 * Changes the size of memory, unless it is the turn of a failure.
 */
void *
__wrap_realloc(
	void *memory,
	size_t size)
{
	void *moved;
	int fails;

	/* The linker sends every realloc of the test here. */
	fails = allocation_fails(size);
	if (fails)
		return NULL;
	moved = __real_realloc(memory, size);

	/* Reports what the host gave. */
	return moved;
}

/* Tells whether this allocation is the one to fail. */
static int
allocation_fails(
	size_t size)
{
	/* The bytes allowed are used up. */
	if (bytes_left >= 0) {
		if (size > (size_t)bytes_left)
			return 1;
		bytes_left -= (long)size;
	}

	/* No failure was asked for. */
	if (allocations_left < 0)
		return 0;

	/* This is the one; those after it succeed again. */
	if (allocations_left == 0) {
		allocations_left = -1;
		return 1;
	}

	/* The turn has not come. */
	allocations_left--;
	return 0;
}
