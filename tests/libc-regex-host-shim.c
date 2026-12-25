/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What tests/libc-regex-host-test.c and tests/libc-regex-count-host-test.c
 * take from the host, compiled with the host's headers: the character classes,
 * whose type has another size there, the length of its longest character, a
 * UTF-8 locale, an allocator that can be told to fail and says whether the
 * failure was of a realloc to fewer bytes, and a time limit that starts the
 * program again.
 */

#define _DEFAULT_SOURCE

#include <locale.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>
#include <wctype.h>

/* The classes asked for so far; zed_wctype gives out their numbers from 1. */
static wctype_t classes[64];
static unsigned int class_count = 1;

/* How many allocations succeed before one fails, or -1 when none does. */
static long allocations_left = -1;

/* How many bytes the allocations may still have in all, or -1 when there is no limit. */
static long bytes_left = -1;

/* 1 when the allocation made to fail was a realloc to fewer bytes than the block has. */
static int failed_shrink;

/* The command that starts the program again when the time limit ends. */
static char *const *restart_command;

int test_use_utf8(void);
size_t __libc_mb_cur_max(void);
long test_fail_after(long count);
int test_failed_shrink(void);
size_t __sanitizer_get_allocated_size(const volatile void *memory);
void test_limit_bytes(long bytes);
void test_restart_after(long milliseconds, char *const *command);
unsigned int zed_wctype(const char *name);
int zed_iswctype(unsigned int character, unsigned int class_number);
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *memory, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *memory, size_t size);
static int allocation_fails(size_t size);
static void restart(int number);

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
 * What MB_CUR_MAX of the zedBSD headers calls: the host's answer.
 */
size_t
__libc_mb_cur_max(
	void)
{
	size_t longest;

	longest = (size_t)MB_CUR_MAX;

	/* Reports the longest character of the host's locale. */
	return longest;
}

/*
 * Makes the allocation after count more ones fail; -1 makes none fail.
 * Returns how many were still to succeed, -1 when the failure had happened.
 */
long
test_fail_after(
	long count)
{
	long left;

	left = allocations_left;
	allocations_left = count;

	/* A new failure asked for has not happened to anything yet. */
	if (count >= 0)
		failed_shrink = 0;

	/* Reports what was left of the count before. */
	return left;
}

/*
 * Tells whether the allocation that failed since test_fail_after last asked
 * for a failure was a realloc to fewer bytes than the block had.
 */
int
test_failed_shrink(
	void)
{
	/* Reports what the realloc that failed noted. */
	return failed_shrink;
}

/*
 * Starts the program again, with command, unless this is called again within
 * so many milliseconds; 0 takes the limit away.
 */
void
test_restart_after(
	long milliseconds,
	char *const *command)
{
	struct itimerval limit;
	struct sigaction action;

	restart_command = command;

	/* The signal stays open, since the program that starts keeps the mask. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = restart;
	action.sa_flags = SA_NODEFER;
	sigaction(SIGALRM, &action, NULL);

	/* Arms or disarms the timer. */
	memset(&limit, 0, sizeof(limit));
	limit.it_value.tv_sec = milliseconds / 1000;
	limit.it_value.tv_usec = (milliseconds % 1000) * 1000;
	setitimer(ITIMER_REAL, &limit, NULL);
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
	size_t held;
	int fails;

	/* The linker sends every realloc of the test here. */
	fails = allocation_fails(size);
	if (fails) {
		/* AddressSanitizer, which the tests are built with, knows the size of the block. */
		held = 0;
		if (memory != NULL)
			held = __sanitizer_get_allocated_size(memory);
		if (size < held)
			failed_shrink = 1;
		return NULL;
	}
	moved = __real_realloc(memory, size);

	/* Reports what the host gave. */
	return moved;
}

/* Runs the program again from the start, with the command given. */
static void
restart(
	int number)
{
	(void)number;
	execv(restart_command[0], restart_command);

	/* Nothing can go on without the new program. */
	_exit(2);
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
