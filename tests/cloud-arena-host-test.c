/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the cloud tree's place for records and texts (arena.h): the
 * numbers it gives, what is kept and given back, and what happens when no new
 * piece can be had.
 */

#include "userland/desktop/cloudsync/arena.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef CL_ARENA_POISON
#include <sanitizer/asan_interface.h>
#endif

#define TEST_MANY		100000U
#define TEST_RECORD		184U
#define TEST_LONGEST		600U
#define TEST_STEPS		200000U
#define TEST_LIVE		20000U
#define TEST_TEXT_MOST		1200U
#define TEST_TEXT_RARE		70000U

/*
 * One record the random test holds: its number and the seed of its bytes.
 */
struct test_record {
	uint32_t number;
	unsigned seed;
};

/*
 * One text the random test holds: its number and what it must read back.
 */
struct test_text {
	uint32_t number;
	char *copy;
};

/* The count of failed checks; the result of the program. */
static int test_failures;

/* While set, the arena is refused every new piece it asks for. */
static int test_refuse;

/* How many times the arena has asked for a new piece, refused or not. */
static unsigned long test_piece_calls;

int cl_arena_test_piece(void);

static void test_fail(const char *section, const char *detail);
static uint64_t test_random_next(uint64_t *state);
static void test_fill(unsigned char *bytes, size_t size, unsigned seed);
static int test_filled(const unsigned char *bytes, size_t size, unsigned seed);
static int test_zero(const unsigned char *bytes, size_t from, size_t to);
static void test_word(char *text, size_t length, unsigned seed);
static void test_bounds(void);
static void test_records(void);
static void test_texts(void);
static void test_sizes(void);
static void test_refusal(void);
static void test_random(void);
static void test_unmapped(void);
#ifdef CL_ARENA_POISON
static int test_child(void (*act)(void));
static void test_drop_twice(void);
static void test_give_twice(void);
static void test_short_again(void);
static void test_given_twice(void);
#endif

/*
 * Runs every test of the arena and prints the final PASS or FAIL line.
 */
int
main(void)
{
	/* Runs each group of checks. */
	test_bounds();
	test_records();
	test_texts();
	test_sizes();
	test_refusal();
	test_random();
	test_unmapped();
#ifdef CL_ARENA_POISON
	test_given_twice();
#endif

	/* Reports a failed run. */
	if (test_failures != 0) {
		printf("cloud-arena: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("cloud-arena: PASS\n");
	return 0;
}

/*
 * Refuses the arena a new piece while the test asks for it.
 */
int
cl_arena_test_piece(void)
{
	/* Counts the request whether it is refused or not. */
	test_piece_calls++;

	/* Reports whether the piece is to be refused. */
	return test_refuse;
}

/* Records one failed check. */
static void
test_fail(
	const char *section,
	const char *detail)
{
	/* Prints the check and counts it. */
	printf("FAIL [%s]: %s\n", section, detail);
	test_failures++;
}

/* Gives the next number of a fixed pseudo-random sequence. */
static uint64_t
test_random_next(
	uint64_t *state)
{
	uint64_t x;

	/* Advances the xorshift state. */
	x = *state;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	*state = x;

	/* Reports the scrambled value. */
	return x * 0x2545f4914f6cdd1dULL;
}

/* Fills bytes with a pattern that depends on the seed and the place. */
static void
test_fill(
	unsigned char *bytes,
	size_t size,
	unsigned seed)
{
	size_t i;

	/* Writes each byte of the pattern. */
	for (i = 0U; i < size; i++)
		bytes[i] = (unsigned char)(seed * 31U + i * 7U + 1U);
}

/* Reports 1 when bytes still hold the pattern of the seed. */
static int
test_filled(
	const unsigned char *bytes,
	size_t size,
	unsigned seed)
{
	size_t i;

	/* Compares each byte with the pattern. */
	for (i = 0U; i < size; i++) {
		if (bytes[i] != (unsigned char)(seed * 31U + i * 7U + 1U))
			return 0;
	}

	/* Reports that the bytes are as they were written. */
	return 1;
}

/* Reports 1 when the bytes from one place up to another are all zero. */
static int
test_zero(
	const unsigned char *bytes,
	size_t from,
	size_t to)
{
	size_t i;

	/* Looks for a byte that is not zero. */
	for (i = from; i < to; i++) {
		if (bytes[i] != 0U)
			return 0;
	}

	/* Reports that the stretch is zero. */
	return 1;
}

/* Writes a text of the given length that depends on the seed. */
static void
test_word(
	char *text,
	size_t length,
	unsigned seed)
{
	size_t i;

	/* Writes each letter and the end. */
	for (i = 0U; i < length; i++)
		text[i] = (char)('a' + (seed + i) % 26U);
	text[length] = '\0';
}

/* Checks the sizes of a record that are refused, and that nothing is done with number 0. */
static void
test_bounds(void)
{
	struct cl_arena *arena;
	const char *read;
	void *record;
	uint32_t number;
	int error;

	/* Refuses a record too small or too big. */
	error = cl_arena_new(15U, &arena);
	if (error != EINVAL)
		test_fail("bounds", "a record of 15 bytes was not refused");
	error = cl_arena_new(4097U, &arena);
	if (error != EINVAL)
		test_fail("bounds", "a record of 4097 bytes was not refused");

	/* Takes the smallest and biggest records. */
	error = cl_arena_new(16U, &arena);
	if (error != 0) {
		test_fail("bounds", "a record of 16 bytes was refused");
		return;
	}
	cl_arena_free(arena);
	error = cl_arena_new(4096U, &arena);
	if (error != 0) {
		test_fail("bounds", "a record of 4096 bytes was refused");
		return;
	}

	/* Number 0 names nothing, and giving it back does nothing. */
	record = cl_arena_at(arena, 0U);
	if (record != NULL)
		test_fail("bounds", "record 0 is not NULL");
	record = cl_arena_at(arena, 1U);
	if (record != NULL)
		test_fail("bounds", "a record never taken is not NULL");
	read = cl_arena_read(arena, 0U);
	if (read != NULL)
		test_fail("bounds", "text 0 is not NULL");
	cl_arena_give(arena, 0U);
	cl_arena_drop(arena, 0U);

	/* NULL is 0 and "" is 1, and dropping "" leaves it as it is. */
	error = cl_arena_text(arena, NULL, &number);
	if (error != 0 || number != 0U)
		test_fail("bounds", "NULL did not become number 0");
	error = cl_arena_text(arena, "", &number);
	if (error != 0 || number != 1U)
		test_fail("bounds", "the empty text did not become number 1");
	cl_arena_drop(arena, 1U);
	read = cl_arena_read(arena, 1U);
	if (read == NULL || read[0] != '\0')
		test_fail("bounds", "number 1 does not read as the empty text");
	cl_arena_free(arena);
	cl_arena_free(NULL);
}

/* Checks the numbers and bytes of many records, across the edges of pieces, and their reuse. */
static void
test_records(void)
{
	struct cl_arena *arena;
	unsigned char *bytes;
	unsigned long calls;
	uint32_t number;
	uint32_t last;
	uint32_t i;
	int error;
	int good;

	/* Takes many records, which need numbers from 1 on, each all zero. */
	error = cl_arena_new(TEST_RECORD, &arena);
	if (error != 0) {
		test_fail("records", "cl_arena_new failed");
		return;
	}
	for (i = 1U; i <= TEST_MANY; i++) {
		error = cl_arena_take(arena, &number);
		if (error != 0 || number != i) {
			test_fail("records", "the numbers do not go on from 1");
			cl_arena_free(arena);
			return;
		}
		bytes = cl_arena_at(arena, number);
		good = test_zero(bytes, 0U, TEST_RECORD);
		if (good == 0) {
			test_fail("records", "a new record is not zero");
			break;
		}
		test_fill(bytes, TEST_RECORD, number);
	}

	/* Every record still holds its own bytes after all the pieces were taken. */
	for (i = 1U; i <= TEST_MANY; i++) {
		bytes = cl_arena_at(arena, i);
		good = test_filled(bytes, TEST_RECORD, i);
		if (good == 0) {
			test_fail("records", "a record changed when others were taken");
			break;
		}
	}
	last = cl_arena_last(arena);
	if (last != TEST_MANY)
		test_fail("records", "the last number is wrong");
	bytes = cl_arena_at(arena, TEST_MANY + 1U);
	if (bytes != NULL)
		test_fail("records", "a number past the last is not NULL");

	/* A given-back record reads as zero past its first four bytes. */
	cl_arena_give(arena, 5U);
	cl_arena_give(arena, 9U);
	cl_arena_give(arena, TEST_MANY);
	bytes = cl_arena_at(arena, 5U);
	good = test_zero(bytes, 4U, 16U);
	if (good == 0)
		test_fail("records", "a free record does not read as zero past 4 bytes");
#ifdef CL_ARENA_POISON
	good = __asan_address_is_poisoned(bytes + 16);
	if (good == 0)
		test_fail("records", "a free record is not poisoned from byte 16");
	good = __asan_address_is_poisoned(bytes + 15);
	if (good != 0)
		test_fail("records", "the start of a free record is poisoned");
#endif

	/* The given-back numbers are used again, the last given first. */
	error = cl_arena_take(arena, &number);
	if (error != 0 || number != TEST_MANY)
		test_fail("records", "the last given-back record is not used first");
	error = cl_arena_take(arena, &number);
	if (error != 0 || number != 9U)
		test_fail("records", "record 9 is not used again");
	error = cl_arena_take(arena, &number);
	if (error != 0 || number != 5U)
		test_fail("records", "record 5 is not used again");
	bytes = cl_arena_at(arena, 5U);
	good = test_zero(bytes, 0U, TEST_RECORD);
	if (good == 0)
		test_fail("records", "a record used again is not zero");
	error = cl_arena_take(arena, &number);
	if (error != 0 || number != TEST_MANY + 1U)
		test_fail("records", "a new number does not follow the last");

	/* Giving everything back and taking it again needs no new piece. */
	for (i = 1U; i <= TEST_MANY + 1U; i++)
		cl_arena_give(arena, i);
	calls = test_piece_calls;
	for (i = 1U; i <= TEST_MANY + 1U; i++) {
		error = cl_arena_take(arena, &number);
		if (error != 0) {
			test_fail("records", "taking a given-back record failed");
			break;
		}
	}
	if (test_piece_calls != calls)
		test_fail("records", "used-again records took new pieces");
	cl_arena_free(arena);
}

/* Checks texts of every length, their reuse, and many of them across pieces. */
static void
test_texts(void)
{
	struct cl_arena *arena;
	static uint32_t numbers[TEST_MANY];
	static char text[TEST_LONGEST + 1U];
	const char *read;
	uint32_t number;
	uint32_t other;
	uint32_t first;
	size_t length;
	uint32_t i;
	int error;
	int compared;

	/* Makes the place for the texts. */
	error = cl_arena_new(16U, &arena);
	if (error != 0) {
		test_fail("texts", "cl_arena_new failed");
		return;
	}

	/* Stores every length up to the longest, then reads each back. */
	for (length = 0U; length <= TEST_LONGEST; length++) {
		test_word(text, length, (unsigned)length);
		error = cl_arena_text(arena, text, &numbers[length]);
		if (error != 0) {
			test_fail("texts", "storing a text failed");
			break;
		}
	}
	for (length = 0U; length <= TEST_LONGEST; length++) {
		test_word(text, length, (unsigned)length);
		read = cl_arena_read(arena, numbers[length]);
		compared = strcmp(read, text);
		if (compared != 0) {
			test_fail("texts", "a text does not read back");
			break;
		}
	}

	/* A copy of a text of the same arena has a new number and the same bytes. */
	read = cl_arena_read(arena, numbers[30]);
	error = cl_arena_text(arena, read, &number);
	if (error != 0 || number == numbers[30])
		test_fail("texts", "a copy of a held text has no number of its own");
	read = cl_arena_read(arena, number);
	test_word(text, 30U, 30U);
	compared = strcmp(read, text);
	if (compared != 0)
		test_fail("texts", "a copy of a held text reads wrong");
	cl_arena_drop(arena, number);

	/* A text of the same size takes the place of a dropped one. */
	cl_arena_drop(arena, numbers[40]);
#ifdef CL_ARENA_POISON
	read = cl_arena_read(arena, numbers[40]);
	compared = __asan_address_is_poisoned(read + 4);
	if (compared == 0)
		test_fail("texts", "a dropped text is not poisoned from byte 4");
#endif
	test_word(text, 40U, 7U);
	error = cl_arena_text(arena, text, &number);
	if (error != 0 || number != numbers[40])
		test_fail("texts", "a dropped place was not used for the same size");
	read = cl_arena_read(arena, number);
	compared = strcmp(read, text);
	if (compared != 0)
		test_fail("texts", "a text in a used-again place reads wrong");

	/* Past 64 units the sizes are powers of two: 600 and 520 letters share one. */
	cl_arena_drop(arena, numbers[600]);
	test_word(text, 520U, 3U);
	error = cl_arena_text(arena, text, &number);
	if (error != 0 || number != numbers[600])
		test_fail("texts", "a power-of-two place was not used again");

	/* Up to 64 units each size has its own list: 503 letters do not take a place of 511. */
	test_word(text, 511U, 1U);
	error = cl_arena_text(arena, text, &first);
	cl_arena_drop(arena, first);
	test_word(text, 503U, 2U);
	error = cl_arena_text(arena, text, &other);
	if (error != 0 || other == first)
		test_fail("texts", "a smaller size took the place of a bigger exact one");
	test_word(text, 511U, 4U);
	error = cl_arena_text(arena, text, &other);
	if (error != 0 || other != first)
		test_fail("texts", "an exact place was not used again");

	/* Many texts of many lengths, across pieces, all read back. */
	for (i = 0U; i < TEST_MANY; i++) {
		test_word(text, 1U + i % 97U, i);
		error = cl_arena_text(arena, text, &numbers[i]);
		if (error != 0) {
			test_fail("texts", "storing many texts failed");
			break;
		}
	}
	for (i = 0U; i < TEST_MANY; i++) {
		test_word(text, 1U + i % 97U, i);
		read = cl_arena_read(arena, numbers[i]);
		compared = strcmp(read, text);
		if (compared != 0) {
			test_fail("texts", "one of many texts reads wrong");
			break;
		}
	}
	cl_arena_free(arena);
}

/* Checks the longest text that fits a piece and the first that does not. */
static void
test_sizes(void)
{
	struct cl_arena *arena;
	const char *read;
	char *text;
	unsigned long calls;
	uint32_t number;
	uint32_t again;
	int error;
	int compared;

	/* Makes the place and a text of one byte more than a piece holds, ending included. */
	error = cl_arena_new(16U, &arena);
	if (error != 0) {
		test_fail("sizes", "cl_arena_new failed");
		return;
	}
	text = malloc(CL_ARENA_PIECE + 1U);
	if (text == NULL) {
		test_fail("sizes", "no memory for the test text");
		cl_arena_free(arena);
		return;
	}

	/* A text that with its end is a whole piece fits. */
	test_word(text, CL_ARENA_PIECE - 1U, 5U);
	error = cl_arena_text(arena, text, &number);
	if (error != 0) {
		test_fail("sizes", "a text of a whole piece was refused");
	} else {
		read = cl_arena_read(arena, number);
		compared = strcmp(read, text);
		if (compared != 0)
			test_fail("sizes", "a text of a whole piece reads wrong");

		/* Its place is used again for another of that size, with no new piece. */
		cl_arena_drop(arena, number);
		calls = test_piece_calls;
		test_word(text, CL_ARENA_PIECE - 2U, 6U);
		error = cl_arena_text(arena, text, &again);
		if (error != 0 || again != number || test_piece_calls != calls)
			test_fail("sizes", "the place of a whole piece was not used again");
	}

	/* One byte more is too long for any piece. */
	test_word(text, CL_ARENA_PIECE, 5U);
	error = cl_arena_text(arena, text, &number);
	if (error != EMSGSIZE)
		test_fail("sizes", "a text longer than a piece was not refused");
	free(text);
	cl_arena_free(arena);
}

/* Checks that a refused piece fails with ENOMEM and leaves what is held as it was. */
static void
test_refusal(void)
{
	struct cl_arena *arena;
	unsigned char *bytes;
	static char text[1001];
	static uint32_t numbers[4096];
	const char *read;
	uint32_t number;
	uint32_t held;
	uint32_t i;
	int error;
	int good;

	/* A new arena needs its first piece at once. */
	test_refuse = 1;
	error = cl_arena_new(4096U, &arena);
	test_refuse = 0;
	if (error != ENOMEM) {
		test_fail("refusal", "a refused first piece is not ENOMEM");
		return;
	}
	error = cl_arena_new(4096U, &arena);
	if (error != 0) {
		test_fail("refusal", "cl_arena_new failed");
		return;
	}

	/* The first record needs a piece of records: refused, nothing is taken. */
	test_refuse = 1;
	error = cl_arena_take(arena, &number);
	test_refuse = 0;
	if (error != ENOMEM)
		test_fail("refusal", "a refused record piece is not ENOMEM");

	/* Fills one piece of 256 records of 4096 bytes; the next needs another. */
	for (i = 1U; i <= 256U; i++) {
		error = cl_arena_take(arena, &number);
		if (error != 0 || number != i) {
			test_fail("refusal", "filling the first piece failed");
			cl_arena_free(arena);
			return;
		}
		bytes = cl_arena_at(arena, number);
		test_fill(bytes, 4096U, number);
	}
	test_refuse = 1;
	error = cl_arena_take(arena, &number);
	test_refuse = 0;
	held = cl_arena_last(arena);
	if (error != ENOMEM || held != 256U)
		test_fail("refusal", "a refused second piece changed the arena");
	for (i = 1U; i <= 256U; i++) {
		bytes = cl_arena_at(arena, i);
		good = test_filled(bytes, 4096U, i);
		if (good == 0) {
			test_fail("refusal", "a record changed when a piece was refused");
			break;
		}
	}
	error = cl_arena_take(arena, &number);
	if (error != 0 || number != 257U)
		test_fail("refusal", "the next record after a refusal is wrong");

	/* Stores texts until one needs a piece that is refused. */
	test_refuse = 1;
	for (i = 0U; i < 4096U; i++) {
		test_word(text, 1000U, i);
		error = cl_arena_text(arena, text, &numbers[i]);
		if (error != 0)
			break;
	}
	test_refuse = 0;
	held = i;
	if (error != ENOMEM || held == 0U)
		test_fail("refusal", "a refused text piece is not ENOMEM");
	for (i = 0U; i < held; i++) {
		test_word(text, 1000U, i);
		read = cl_arena_read(arena, numbers[i]);
		good = strcmp(read, text);
		if (good != 0) {
			test_fail("refusal", "a text changed when a piece was refused");
			break;
		}
	}
	test_word(text, 1000U, 9U);
	error = cl_arena_text(arena, text, &number);
	if (error != 0)
		test_fail("refusal", "a text after a refusal failed");
	cl_arena_free(arena);
}

/* Takes, gives back, stores and drops at random, against a plain list of what is held. */
static void
test_random(void)
{
	static struct test_record records[TEST_LIVE];
	static struct test_text texts[TEST_LIVE];
	static char text[TEST_TEXT_RARE + 1U];
	static char held[TEST_LIVE + 1U];
	struct cl_arena *arena;
	unsigned char *bytes;
	const char *read;
	uint64_t state;
	uint64_t choice;
	size_t record_count;
	size_t text_count;
	size_t length;
	size_t at;
	unsigned step;
	uint32_t number;
	int error;
	int good;

	/* Makes the place the steps work on. */
	error = cl_arena_new(TEST_RECORD, &arena);
	if (error != 0) {
		test_fail("random", "cl_arena_new failed");
		return;
	}

	/* Makes each step: one of four changes, then checks what it touched. */
	state = 0x9e3779b97f4a7c15ULL;
	record_count = 0U;
	text_count = 0U;
	memset(held, 0, sizeof(held));
	for (step = 0U; step < TEST_STEPS && test_failures == 0; step++) {
		choice = test_random_next(&state) % 4U;
		if (choice == 0U && record_count < TEST_LIVE) {
			/* A record is taken; its number must be one nobody holds. */
			error = cl_arena_take(arena, &number);
			if (error != 0 || number == 0U || number > TEST_LIVE || held[number] != 0) {
				test_fail("random", "a held or too large record number was given");
				break;
			}
			held[number] = 1;
			records[record_count].number = number;
			records[record_count].seed = step;
			record_count++;
			bytes = cl_arena_at(arena, number);
			good = test_zero(bytes, 0U, TEST_RECORD);
			if (good == 0)
				test_fail("random", "a taken record is not zero");
			test_fill(bytes, TEST_RECORD, step);
		} else if (choice == 1U && record_count > 0U) {
			/* A held record is checked and given back. */
			at = (size_t)(test_random_next(&state) % record_count);
			bytes = cl_arena_at(arena, records[at].number);
			good = test_filled(bytes, TEST_RECORD, records[at].seed);
			if (good == 0)
				test_fail("random", "a held record changed");
			cl_arena_give(arena, records[at].number);
			held[records[at].number] = 0;
			record_count--;
			records[at] = records[record_count];
		} else if (choice == 2U && text_count < TEST_LIVE) {
			/* A text is stored, mostly short, now and then very long. */
			length = (size_t)(test_random_next(&state) % (TEST_TEXT_MOST + 1U));
			if (step % 5000U == 0U)
				length = (size_t)(test_random_next(&state) % (TEST_TEXT_RARE + 1U));
			test_word(text, length, step);
			error = cl_arena_text(arena, text, &texts[text_count].number);
			if (error != 0) {
				test_fail("random", "storing a text failed");
				break;
			}
			texts[text_count].copy = strdup(text);
			if (texts[text_count].copy == NULL) {
				test_fail("random", "no memory for the test copy");
				break;
			}
			text_count++;
		} else if (choice == 3U && text_count > 0U) {
			/* A held text is checked and dropped. */
			at = (size_t)(test_random_next(&state) % text_count);
			read = cl_arena_read(arena, texts[at].number);
			good = strcmp(read, texts[at].copy);
			if (good != 0)
				test_fail("random", "a held text changed");
			cl_arena_drop(arena, texts[at].number);
			free(texts[at].copy);
			text_count--;
			texts[at] = texts[text_count];
		}
	}

	/* Everything still held reads as it was written. */
	for (at = 0U; at < record_count; at++) {
		bytes = cl_arena_at(arena, records[at].number);
		good = test_filled(bytes, TEST_RECORD, records[at].seed);
		if (good == 0) {
			test_fail("random", "a record held at the end changed");
			break;
		}
	}
	for (at = 0U; at < text_count; at++) {
		read = cl_arena_read(arena, texts[at].number);
		good = strcmp(read, texts[at].copy);
		if (good != 0) {
			test_fail("random", "a text held at the end changed");
			break;
		}
	}
	for (at = 0U; at < text_count; at++)
		free(texts[at].copy);
	cl_arena_free(arena);
}

/* Checks that freeing an arena gives the pieces back to the system. */
static void
test_unmapped(void)
{
	struct cl_arena *arena;
	unsigned char *record;
	const char *text;
	uintptr_t page;
	long size;
	uint32_t number;
	int error;
	int answer;

	/* Holds one record and one text, each in a piece of its own kind. */
	error = cl_arena_new(16U, &arena);
	if (error != 0) {
		test_fail("unmapped", "cl_arena_new failed");
		return;
	}
	error = cl_arena_take(arena, &number);
	if (error != 0) {
		test_fail("unmapped", "cl_arena_take failed");
		cl_arena_free(arena);
		return;
	}
	record = cl_arena_at(arena, number);
	error = cl_arena_text(arena, "held", &number);
	if (error != 0) {
		test_fail("unmapped", "cl_arena_text failed");
		cl_arena_free(arena);
		return;
	}
	text = cl_arena_read(arena, number);
	cl_arena_free(arena);

	/* Asking about an unmapped page fails with ENOMEM. */
	size = sysconf(_SC_PAGESIZE);
	page = (uintptr_t)record & ~((uintptr_t)size - 1U);
	answer = msync((void *)page, (size_t)size, MS_ASYNC);
	if (answer == 0 || errno != ENOMEM)
		test_fail("unmapped", "the piece of records is still mapped");
	page = (uintptr_t)text & ~((uintptr_t)size - 1U);
	answer = msync((void *)page, (size_t)size, MS_ASYNC);
	if (answer == 0 || errno != ENOMEM)
		test_fail("unmapped", "the piece of texts is still mapped");
}

#ifdef CL_ARENA_POISON
/* Runs one act in a child with its error output thrown away; reports how it ended. */
static int
test_child(
	void (*act)(void))
{
	pid_t child;
	pid_t waited;
	int sink;
	int status;

	/* What is buffered would otherwise be written twice. */
	fflush(stdout);
	child = fork();
	if (child < 0)
		return -1;

	/* The child does the act; the report of a stop is not wanted. */
	if (child == 0) {
		sink = open("/dev/null", O_WRONLY);
		if (sink >= 0)
			(void)dup2(sink, 2);
		act();
		_exit(0);
	}

	/* Waits for the child and hands back its status. */
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return -1;
	return status;
}

/* Drops one text twice. */
static void
test_drop_twice(void)
{
	struct cl_arena *arena;
	uint32_t number;
	int error;

	error = cl_arena_new(16U, &arena);
	if (error != 0)
		return;
	error = cl_arena_text(arena, "a text dropped twice", &number);
	if (error != 0)
		return;
	cl_arena_drop(arena, number);
	cl_arena_drop(arena, number);
}

/* Gives one record back twice. */
static void
test_give_twice(void)
{
	struct cl_arena *arena;
	uint32_t number;
	int error;

	error = cl_arena_new(TEST_RECORD, &arena);
	if (error != 0)
		return;
	error = cl_arena_take(arena, &number);
	if (error != 0)
		return;
	cl_arena_give(arena, number);
	cl_arena_give(arena, number);
}

/* Drops short texts and stores others in their places, which is allowed. */
static void
test_short_again(void)
{
	struct cl_arena *arena;
	static const char *const words[3] = { "a", "bb", "ccc" };
	uint32_t first;
	uint32_t again;
	size_t word;
	unsigned round;
	int error;

	error = cl_arena_new(16U, &arena);
	if (error != 0)
		_exit(1);

	/* Each round puts a short text, drops it, puts one of that size and drops it. */
	for (round = 0U; round < 3U; round++) {
		for (word = 0U; word < 3U; word++) {
			error = cl_arena_text(arena, words[word], &first);
			if (error != 0)
				_exit(1);
			cl_arena_drop(arena, first);
			error = cl_arena_text(arena, words[word], &again);
			if (error != 0 || again != first)
				_exit(1);
			cl_arena_drop(arena, again);
		}
	}
	cl_arena_free(arena);
}

/* Checks that a place given back twice stops the program, and that reuse does not. */
static void
test_given_twice(void)
{
	int status;

	status = test_child(test_drop_twice);
	if (status < 0 || !WIFSIGNALED(status) || WTERMSIG(status) != SIGABRT)
		test_fail("given twice", "a text dropped twice did not stop the program");
	status = test_child(test_give_twice);
	if (status < 0 || !WIFSIGNALED(status) || WTERMSIG(status) != SIGABRT)
		test_fail("given twice", "a record given back twice did not stop the program");
	status = test_child(test_short_again);
	if (status < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
		test_fail("given twice", "short texts used again stopped the program");
}
#endif
