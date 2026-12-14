/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the decisions and the list of the robust mutex
 * (src/libc/pthread-robust-logic.c).  Each expected value below follows from
 * the rules of the lock word (include/uapi/thread.h) and of XSH
 * pthread_mutex_lock, pthread_mutex_consistent and pthread_mutexattr_getrobust,
 * not from a run of the code.
 *
 * cc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -Iinclude -I. tests/pthread-robust-host-test.c \
 *    src/libc/pthread-robust-logic.c -o <out> && <out>
 */

#include "src/libc/pthread-robust.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The thread ID the cases take as the caller. */
#define SELF	7U

/* How many checks ran and how many of them failed. */
static unsigned checks;
static unsigned failures;

/* Forward declarations. */
static void check_u64(const char *name, uint64_t actual, uint64_t expected);
static void check_take(const char *name, uint32_t word, unsigned slept, unsigned outcome, uint32_t next);
static void check_release(const char *name, uint32_t word, uint32_t expected_word, unsigned expected_wake);
static uintptr_t link_value(const void *link);

/* Records one comparison. */
static void
check_u64(
	const char *name,
	uint64_t actual,
	uint64_t expected)
{
	checks++;
	if (actual != expected) {
		failures++;
		printf("FAIL %s: got 0x%llx, expected 0x%llx\n", name,
		    (unsigned long long)actual, (unsigned long long)expected);
	}
}

/* Checks the outcome of a take, and the word stored when it succeeds. */
static void
check_take(
	const char *name,
	uint32_t word,
	unsigned slept,
	unsigned outcome,
	uint32_t next)
{
	uint32_t stored;
	unsigned actual;

	/* Fills the word with a mark, to see whether the take stores it. */
	stored = 0xdeadbeefU;
	actual = __robust_take_word(word, SELF, slept, &stored);
	check_u64(name, actual, outcome);

	/* The word is stored only when the take succeeds. */
	if (outcome == ROBUST_TAKEN || outcome == ROBUST_TAKEN_DIED)
		check_u64(name, stored, next);
	else
		check_u64(name, stored, 0xdeadbeefU);
}

/* Checks the word an unlock leaves and whether it wakes everybody. */
static void
check_release(
	const char *name,
	uint32_t word,
	uint32_t expected_word,
	unsigned expected_wake)
{
	unsigned wake_all;
	uint32_t actual;

	/* Fills the flag with a mark, to see whether the release sets it. */
	wake_all = 9U;
	actual = __robust_release_word(word, &wake_all);
	check_u64(name, actual, expected_word);
	check_u64(name, wake_all, expected_wake);
}

/* Reads the pointer an entry holds, which may be unaligned. */
static uintptr_t
link_value(
	const void *link)
{
	uintptr_t value;

	/* Copies the bytes out, since the entry may be unaligned. */
	memcpy(&value, link, sizeof(value));

	/* Reports the pointer. */
	return value;
}

int
main(
	void)
{
	struct kern_robust_head head;
	unsigned char entry[3][24];
	unsigned char area[32];
	unsigned char *a;
	unsigned char *b;
	unsigned char *c;
	unsigned char *low;
	unsigned char *high;
	uintptr_t walk;
	unsigned count;
	unsigned index;
	int error;

	/* Case 1: a free word is taken by the caller alone. */
	check_take("1", 0x00000000U, 0U, ROBUST_TAKEN, 0x00000007U);

	/* Case 2: a word whose owner died is taken and stays marked. */
	check_take("2", 0x80000000U, 0U, ROBUST_TAKEN_DIED, 0x80000007U);

	/* Case 3: the waiter flag stays on a word taken after an owner died. */
	check_take("3", 0xc0000000U, 0U, ROBUST_TAKEN_DIED, 0xc0000007U);

	/* Case 4: a thread that slept takes the word with the waiter flag set. */
	check_take("4", 0x00000000U, 1U, ROBUST_TAKEN, 0x40000007U);

	/* Case 5: a word with another owner is held. */
	check_take("5", 0x00000009U, 0U, ROBUST_HELD, 0U);

	/* Case 6: the unrecoverable mark refuses everyone. */
	check_take("6", 0x3fffffffU, 0U, ROBUST_UNRECOVERABLE, 0U);

	/* Case 7: an unlock after consistent leaves the word free. */
	check_release("7", 0x40000007U, 0x00000000U, 0U);

	/* Case 8: an unlock with the owner-died flag still set is unrecoverable. */
	check_release("8", 0x80000007U, 0x3fffffffU, 1U);

	/* Case 9: removing the middle entry leaves the others in order. */
	memset(entry, 0, sizeof(entry));
	memset(&head, 0, sizeof(head));
	a = &entry[0][4];
	b = &entry[1][4];
	c = &entry[2][4];
	__robust_list_push(&head, a);
	__robust_list_push(&head, b);
	__robust_list_push(&head, c);
	check_u64("9 first before", head.first, (uint64_t)(uintptr_t)c);
	error = __robust_list_remove(&head, b);
	check_u64("9 remove", (uint64_t)error, 0U);

	/* Walks what is left: C, then A, then the end. */
	walk = (uintptr_t)head.first;
	check_u64("9 walk first", walk, (uintptr_t)c);
	walk = link_value((const void *)walk);
	check_u64("9 walk second", walk, (uintptr_t)a);
	walk = link_value((const void *)walk);
	check_u64("9 walk end", walk, 0U);

	/* Case 9b: removing the first entry moves the head, the last one empties it. */
	error = __robust_list_remove(&head, c);
	check_u64("9b remove first", (uint64_t)error, 0U);
	check_u64("9b head", head.first, (uint64_t)(uintptr_t)a);
	error = __robust_list_remove(&head, a);
	check_u64("9b remove last", (uint64_t)error, 0U);
	check_u64("9b empty", head.first, 0U);

	/* Case 10: an entry the list does not hold is not found. */
	error = __robust_list_remove(&head, b);
	check_u64("10 empty list", (uint64_t)error, ENOENT);
	__robust_list_push(&head, a);
	error = __robust_list_remove(&head, b);
	check_u64("10 other entry", (uint64_t)error, ENOENT);
	check_u64("10 untouched", head.first, (uint64_t)(uintptr_t)a);

	/* Case 11: entries four bytes past an alignment keep their values. */
	memset(area, 0xa5, sizeof(area));
	memset(&head, 0, sizeof(head));
	low = &area[4];
	high = &area[20];
	__robust_list_push(&head, low);
	__robust_list_push(&head, high);
	check_u64("11 high link", link_value(high), (uintptr_t)low);
	check_u64("11 low link", link_value(low), 0U);
	error = __robust_list_remove(&head, low);
	check_u64("11 remove", (uint64_t)error, 0U);
	check_u64("11 high after", link_value(high), 0U);
	check_u64("11 head", head.first, (uint64_t)(uintptr_t)high);

	/* Bytes around the links were not touched. */
	count = 0U;
	for (index = 0U; index < sizeof(area); index++) {
		if (index >= 4U && index < 4U + sizeof(uintptr_t))
			continue;
		else if (index >= 20U && index < 20U + sizeof(uintptr_t))
			continue;
		else if (area[index] == 0xa5U)
			count++;
	}

	/* Counts the bytes that still hold the fill. */
	check_u64("11 neighbours", count, sizeof(area) - 2U * sizeof(uintptr_t));

	/* Reports the outcome on the last line. */
	if (failures != 0) {
		printf("pthread-robust-host-test: FAIL %u/%u\n", failures, checks);
		return 1;
	}

	/* Every check held. */
	printf("pthread-robust-host-test: PASS %u\n", checks);
	return 0;
}
