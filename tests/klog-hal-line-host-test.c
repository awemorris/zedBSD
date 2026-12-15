/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the line pool of src/kern/klog.c: the lines the HAL prints a
 * character at a time are put together in a pool of slots without a lock and
 * handed to the ring, oldest first, by whoever holds the ring's lock.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror \
 *     -Iinclude -Isrc -ffunction-sections -Wl,--gc-sections \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/klog-hal-line-host-test.c -o build/klog-hal-line-host-test && \
 *     ./build/klog-hal-line-host-test
 *
 * The last line is "PASS" or "FAIL".  The expected texts are written out by
 * hand from the order the characters are put in.  The rest of the log is
 * not run: the link drops the functions that nothing here calls.
 */

#include "../src/kern/klog.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What the drain handed over, in order. */
static char drained[4096];
static size_t drained_length;

/* How many separate lines the drain handed over. */
static size_t drained_lines;

/* How many checks failed. */
static int failures;

static void expect(int condition, const char *what);
static void collect(void *context, const char *bytes, size_t length);
static void clear_drained(void);
static struct klog_hal_pool *new_pool(void);
static void put_text(struct klog_hal_pool *pool, uint8_t *open, const char *text);
static void test_one_line(void);
static void test_two_open_lines(void);
static void test_long_line_splits(void);
static void test_slots_run_out(void);
static void test_sequence_wraps(void);
static void test_nested_line(void);
static void test_zero_open(void);
static void test_lost_is_taken(void);
static void test_drain_frees_slots(void);

int
main(void)
{
	/* Runs the checks. */
	test_one_line();
	test_two_open_lines();
	test_long_line_splits();
	test_slots_run_out();
	test_sequence_wraps();
	test_nested_line();
	test_zero_open();
	test_lost_is_taken();
	test_drain_frees_slots();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Records one failed check without stopping the run.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Names the failed check so a run shows every failure. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Appends what the drain hands over to the collected text.
 */
static void
collect(
	void *context,
	const char *bytes,
	size_t length)
{
	(void)context;

	/* Keeps the bytes in the order they arrive, and counts the line. */
	if (drained_length + length < sizeof(drained)) {
		memcpy(drained + drained_length, bytes, length);
		drained_length += length;
		drained[drained_length] = '\0';
	}
	drained_lines++;
}

/*
 * Forgets what was collected.
 */
static void
clear_drained(void)
{
	drained_length = 0;
	drained_lines = 0;
	drained[0] = '\0';
}

/*
 * Makes an empty pool on the heap, so that a write past it is seen.
 */
static struct klog_hal_pool *
new_pool(void)
{
	struct klog_hal_pool *pool;

	/* An all-zero pool is an empty one. */
	pool = calloc(1, sizeof(*pool));
	if (pool == NULL) {
		printf("FAIL: out of memory\n");
		exit(2);
	}

	/* Succeeded: the pool is empty. */
	return pool;
}

/*
 * Puts every character of a text into a line.
 */
static void
put_text(
	struct klog_hal_pool *pool,
	uint8_t *open,
	const char *text)
{
	/* Puts the characters in one at a time, as the HAL does. */
	while (*text != '\0') {
		(void)klog_hal_line_putc(pool, open, (unsigned char)*text);
		text++;
	}
}

/*
 * A line is complete at its newline, and comes out whole.
 */
static void
test_one_line(void)
{
	struct klog_hal_pool *pool;
	uint8_t open;
	uint32_t lost;
	size_t handed;
	int done;

	/* Puts in the first characters: the line is not complete. */
	pool = new_pool();
	open = 0;
	done = klog_hal_line_putc(pool, &open, 'a');
	expect(done == 0, "a character does not complete a line");
	done = klog_hal_line_putc(pool, &open, 'b');
	expect(done == 0, "a second character does not complete a line");
	done = klog_hal_line_putc(pool, &open, 'c');
	expect(done == 0, "a third character does not complete a line");

	/* Nothing can be drained before the newline. */
	clear_drained();
	handed = klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(handed == 0, "an open line is not drained");
	expect(drained_length == 0, "an open line hands over nothing");

	/* The newline completes it. */
	done = klog_hal_line_putc(pool, &open, '\n');
	expect(done == 1, "the newline completes the line");
	expect(open == 0, "a completed line is no longer open");

	/* The line comes out whole, once. */
	clear_drained();
	handed = klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(handed == 1, "the complete line is drained");
	expect(strcmp(drained, "abc\n") == 0, "the line comes out whole");

	/* A second drain finds nothing. */
	clear_drained();
	handed = klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(handed == 0, "a drained line is not drained again");
	free(pool);
}

/*
 * Two CPUs' lines put in alternately stay whole.
 */
static void
test_two_open_lines(void)
{
	struct klog_hal_pool *pool;
	uint8_t first;
	uint8_t second;
	uint32_t lost;

	/* Alternates the characters of two lines. */
	pool = new_pool();
	first = 0;
	second = 0;
	(void)klog_hal_line_putc(pool, &first, 'a');
	(void)klog_hal_line_putc(pool, &second, 'x');
	(void)klog_hal_line_putc(pool, &first, 'b');
	(void)klog_hal_line_putc(pool, &second, 'y');
	(void)klog_hal_line_putc(pool, &first, '\n');
	(void)klog_hal_line_putc(pool, &second, '\n');

	/* The first line to complete comes out first, and neither is mixed. */
	clear_drained();
	(void)klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(strcmp(drained, "ab\nxy\n") == 0, "two open lines come out whole, in the order they ended");
	expect(drained_lines == 2, "two lines were handed over");
	free(pool);
}

/*
 * A line longer than a slot is split where the slot is full.
 */
static void
test_long_line_splits(void)
{
	struct klog_hal_pool *pool;
	uint8_t open;
	uint32_t lost;
	unsigned i;
	int done;
	size_t handed;

	/* Puts in exactly a slot of characters: the last completes the line. */
	pool = new_pool();
	open = 0;
	done = 0;
	for (i = 0; i < KLOG_HAL_LINE_BYTES; i++)
		done = klog_hal_line_putc(pool, &open, 'q');
	expect(done == 1, "a full slot completes the line");
	expect(open == 0, "a full slot is no longer open");

	/* The characters after it start another line. */
	for (i = 0; i < 5U; i++)
		(void)klog_hal_line_putc(pool, &open, 'r');
	(void)klog_hal_line_putc(pool, &open, '\n');

	/* Two lines come out: the full slot, then the rest. */
	clear_drained();
	handed = klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(handed == 2, "a long line is split in two");
	expect(drained_length == KLOG_HAL_LINE_BYTES + 6U, "no byte of a long line is lost");
	expect(drained[KLOG_HAL_LINE_BYTES - 1U] == 'q', "the full slot ends with its last character");
	expect(drained[KLOG_HAL_LINE_BYTES] == 'r', "the rest starts the next line");
	free(pool);
}

/*
 * When every slot is in use a character is lost and counted; a drain frees them.
 */
static void
test_slots_run_out(void)
{
	struct klog_hal_pool *pool;
	uint8_t open[KLOG_HAL_SLOTS + 1U];
	uint32_t lost;
	unsigned i;
	int done;

	/* Opens a line in every slot. */
	pool = new_pool();
	for (i = 0; i < KLOG_HAL_SLOTS + 1U; i++)
		open[i] = 0;
	for (i = 0; i < KLOG_HAL_SLOTS; i++)
		(void)klog_hal_line_putc(pool, &open[i], 'a');

	/* The next line finds no slot: the character is lost. */
	done = klog_hal_line_putc(pool, &open[KLOG_HAL_SLOTS], 'z');
	expect(done == 0, "a character without a slot completes nothing");
	expect(open[KLOG_HAL_SLOTS] == 0, "a character without a slot opens no line");
	done = klog_hal_line_putc(pool, &open[KLOG_HAL_SLOTS], 'z');
	expect(done == 0, "a second character without a slot completes nothing");

	/* Completes every line and drains them. */
	for (i = 0; i < KLOG_HAL_SLOTS; i++)
		(void)klog_hal_line_putc(pool, &open[i], '\n');
	clear_drained();
	(void)klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(drained_lines == KLOG_HAL_SLOTS, "every full slot is drained");
	expect(lost == 2U, "the characters without a slot are counted");

	/* The slots are free again. */
	(void)klog_hal_line_putc(pool, &open[KLOG_HAL_SLOTS], 'k');
	expect(open[KLOG_HAL_SLOTS] != 0, "a drained pool takes a line again");
	free(pool);
}

/*
 * Lines are handed over in the order they were completed, also past the wrap
 * of the sequence number.
 */
static void
test_sequence_wraps(void)
{
	struct klog_hal_pool *pool;
	uint8_t first;
	uint8_t second;
	uint8_t third;
	uint32_t lost;

	/* Starts the numbering two before the wrap. */
	pool = new_pool();
	pool->next_sequence = 0xfffffffeU;
	first = 0;
	second = 0;
	third = 0;

	/* Opens the lines in one order and completes them in another. */
	(void)klog_hal_line_putc(pool, &first, '1');
	(void)klog_hal_line_putc(pool, &second, '2');
	(void)klog_hal_line_putc(pool, &third, '3');
	(void)klog_hal_line_putc(pool, &third, '\n');
	(void)klog_hal_line_putc(pool, &first, '\n');
	(void)klog_hal_line_putc(pool, &second, '\n');

	/* The third line got 0xfffffffe, the first 0xffffffff, the second 0: that is the order. */
	clear_drained();
	(void)klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(strcmp(drained, "3\n1\n2\n") == 0, "lines come out oldest first across the wrap");
	free(pool);
}

/*
 * A line that interrupts another one comes out first, and the outer line is
 * whole after it.
 */
static void
test_nested_line(void)
{
	struct klog_hal_pool *pool;
	uint8_t outer;
	uint8_t inner;
	uint32_t lost;

	/* The outer line has two characters when the inner one comes. */
	pool = new_pool();
	outer = 0;
	inner = 0;
	put_text(pool, &outer, "ab");
	put_text(pool, &inner, "N\n");
	put_text(pool, &outer, "c\n");

	/* The inner line completed first. */
	clear_drained();
	(void)klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(strcmp(drained, "N\nabc\n") == 0, "a nested line comes out before the outer line");
	free(pool);
}

/*
 * An open value of zero means that no line is open.
 */
static void
test_zero_open(void)
{
	struct klog_hal_pool *pool;
	uint8_t open;
	uint32_t lost;

	/* A zeroed open value takes the first free slot and records slot 0 as 1. */
	pool = new_pool();
	open = 0;
	(void)klog_hal_line_putc(pool, &open, 'a');
	expect(open == 1U, "a zero open value starts a line in the first slot");
	expect(pool->slots[0].state == KLOG_HAL_SLOT_OPEN, "the slot of a new line is open");

	/* The line of slot 0 is complete and comes out. */
	(void)klog_hal_line_putc(pool, &open, '\n');
	clear_drained();
	(void)klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(strcmp(drained, "a\n") == 0, "the line of the first slot comes out");
	free(pool);
}

/*
 * The lost count is handed over once, then starts again from zero.
 */
static void
test_lost_is_taken(void)
{
	struct klog_hal_pool *pool;
	uint8_t open[KLOG_HAL_SLOTS + 1U];
	uint32_t lost;
	unsigned i;

	/* Fills the pool and loses three characters. */
	pool = new_pool();
	for (i = 0; i < KLOG_HAL_SLOTS + 1U; i++)
		open[i] = 0;
	for (i = 0; i < KLOG_HAL_SLOTS; i++)
		(void)klog_hal_line_putc(pool, &open[i], 'a');
	for (i = 0; i < 3U; i++)
		(void)klog_hal_line_putc(pool, &open[KLOG_HAL_SLOTS], 'z');

	/* The first drain reports all three. */
	lost = 99U;
	(void)klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(lost == 3U, "the drain reports the lost characters");

	/* The second drain reports none. */
	lost = 99U;
	(void)klog_hal_line_drain(pool, collect, NULL, &lost);
	expect(lost == 0U, "the lost characters are reported once");
	free(pool);
}

/*
 * A drained slot is free: the pool can carry more lines than it has slots.
 */
static void
test_drain_frees_slots(void)
{
	struct klog_hal_pool *pool;
	uint8_t open;
	uint32_t lost;
	unsigned round;
	unsigned count;

	/* Puts in and drains many more lines than there are slots. */
	pool = new_pool();
	open = 0;
	count = 0;
	clear_drained();
	for (round = 0; round < KLOG_HAL_SLOTS * 3U; round++) {
		(void)klog_hal_line_putc(pool, &open, 'x');
		(void)klog_hal_line_putc(pool, &open, '\n');
		(void)klog_hal_line_drain(pool, collect, NULL, &lost);
		count++;
	}

	/* Every line arrived whole and none was lost. */
	expect(drained_lines == count, "a drained slot is used again");
	expect(drained_length == count * 2U, "a reused slot starts its line empty");
	expect(lost == 0U, "no character is lost while the pool is drained");
	free(pool);
}
