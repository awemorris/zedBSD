/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the arithmetic of serial-loop (userland/tests/serial-loop/
 * pattern.c compiled unchanged): the byte pattern for a seed, the
 * comparison, the mark of a received break, the time limit and the window
 * of bytes printed around a mismatch.
 *
 * Build and run, from the top of the tree:
 *   mkdir -p build/ws435-p015
 *   cc -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -Iuserland/tests/serial-loop tests/serial-loop-pattern-host-test.c \
 *       userland/tests/serial-loop/pattern.c -o build/ws435-p015/pattern-test
 *   build/ws435-p015/pattern-test
 *
 * The expected values are worked out by hand from the rule, not taken from
 * the output of the code.  The rule is xorshift32 with the shifts 13, 17 and
 * 5 (x ^= x << 13; x ^= x >> 17; x ^= x << 5, in 32 bits); a byte is the low
 * 8 bits of the new state; the state starts as the seed, and as 1 for a
 * seed of 0.
 *
 * Seed 1: x = 1; x << 13 = 0x2000, so x = 0x2001; x >> 17 = 0, so x stays;
 * x << 5 = 0x40020, so x = 0x2001 ^ 0x40020 = 0x42021; the first byte is
 * 0x21.
 *
 * Seed 115200 = 0x0001c200: x << 13 = 0x38400000, so x = 0x3841c200;
 * x >> 17 = 0x1c20, so x = 0x3841de20; x << 5 = 0x083bc400 (the high bits
 * fall off), so x = 0x307a1a20; the first byte is 0x20.  The states after
 * that, which give the other bytes, were worked out the same way with a
 * separate script (not the code under test): 0x14fa545f, 0x9042f787,
 * 0x18fc6b1e, 0x2663dbf1, 0xfea77a9f, 0x2f66dec5, 0x637e97da.  The seeds 1
 * and 1200 continue 0x21 0x01 0xc5 0x4f and 0x9b 0x29 0x40 0xc1.
 *
 * The time limit: n bytes of 10 bits take ceil(n * 10 / baud) seconds.
 * 65536 bytes at 115200: 655360 / 115200 = 5.69, so 6 s.  4096 bytes at
 * 1200: 40960 / 1200 = 34.13, so 35 s.
 *
 * The last line is "serial-loop-pattern: PASS" or "serial-loop-pattern: FAIL".
 */

#include "pattern.h"

#include <stdio.h>
#include <string.h>

/* The number of checks that failed. */
static int failures;

/* The number of checks made. */
static int checks;

static void check_number(const char *name, long expected, long actual);
static void check_text(const char *name, const char *expected, const char *actual);
static void test_pattern(void);
static void test_compare(void);
static void test_break(void);
static void test_time_limit(void);
static void test_window(void);

/*
 * Compares a number with the one expected and counts the check.
 */
static void
check_number(
	const char *name,
	long expected,
	long actual)
{
	/* Counts the check. */
	checks++;

	/* Reports a number that is not the expected one. */
	if (expected != actual) {
		printf("FAIL %s: expected %ld, got %ld\n", name, expected, actual);
		failures++;
	}
}

/*
 * Compares a text with the one expected and counts the check.
 */
static void
check_text(
	const char *name,
	const char *expected,
	const char *actual)
{
	/* Counts the check. */
	checks++;

	/* Reports a text that is not the expected one. */
	if (strcmp(expected, actual) != 0) {
		printf("FAIL %s: expected \"%s\", got \"%s\"\n", name, expected, actual);
		failures++;
	}
}

/*
 * Checks the first bytes of the pattern for three seeds, a seed of 0 and
 * that a fill and a stream agree.
 */
static void
test_pattern(void)
{
	static const uint8_t seed_115200[8] = {0x20, 0x5f, 0x87, 0x1e, 0xf1, 0x9f, 0xc5, 0xda};
	static const uint8_t seed_1[4] = {0x21, 0x01, 0xc5, 0x4f};
	static const uint8_t seed_1200[4] = {0x9b, 0x29, 0x40, 0xc1};
	uint8_t buffer[8];
	uint8_t longer[16];
	struct pattern stream;
	int index;

	/* The first 8 bytes of seed 115200. */
	pattern_fill(115200U, buffer, sizeof(buffer));
	for (index = 0; index < 8; index++)
		check_number("seed 115200", seed_115200[index], buffer[index]);

	/* The first 4 bytes of seed 1 and of seed 1200. */
	pattern_fill(1U, buffer, 4);
	for (index = 0; index < 4; index++)
		check_number("seed 1", seed_1[index], buffer[index]);
	pattern_fill(1200U, buffer, 4);
	for (index = 0; index < 4; index++)
		check_number("seed 1200", seed_1200[index], buffer[index]);

	/* A seed of 0 gives the stream of seed 1, not a stream of zeros. */
	pattern_fill(0U, buffer, 4);
	for (index = 0; index < 4; index++)
		check_number("seed 0", seed_1[index], buffer[index]);

	/* A longer fill starts with the shorter one. */
	pattern_fill(115200U, longer, sizeof(longer));
	for (index = 0; index < 8; index++)
		check_number("longer fill", seed_115200[index], longer[index]);

	/* The stream goes on where a fill of 8 stopped: byte 8 of the long fill. */
	pattern_start(&stream, 115200U);
	for (index = 0; index < 8; index++)
		pattern_next(&stream);
	check_number("stream continues", longer[8], pattern_next(&stream));

	/* A fill of length 0 touches nothing. */
	memset(buffer, 0xa5, sizeof(buffer));
	pattern_fill(115200U, buffer, 0);
	check_number("fill 0", 0xa5, buffer[0]);
}

/*
 * Checks the comparison: equal, the first difference, the length that
 * ends before a difference, and length 0.
 */
static void
test_compare(void)
{
	uint8_t left[16];
	uint8_t right[16];

	/* Two equal buffers have no difference. */
	pattern_fill(9600U, left, sizeof(left));
	memcpy(right, left, sizeof(left));
	check_number("equal", -1, pattern_compare(left, right, sizeof(left)));

	/* One differing byte is found at its position. */
	right[5] ^= 0x01U;
	check_number("one difference", 5, pattern_compare(left, right, sizeof(left)));

	/* Of two differing bytes, the first is reported. */
	right[11] ^= 0x80U;
	check_number("first of two", 5, pattern_compare(left, right, sizeof(left)));

	/* The first byte, and the last byte of the length. */
	memcpy(right, left, sizeof(left));
	right[0] ^= 0xffU;
	check_number("first byte", 0, pattern_compare(left, right, sizeof(left)));
	memcpy(right, left, sizeof(left));
	right[15] ^= 0x10U;
	check_number("last byte", 15, pattern_compare(left, right, sizeof(left)));

	/* A difference past the length is not looked at. */
	check_number("past the length", -1, pattern_compare(left, right, 15));

	/* The length of 0 is equal even for buffers that differ. */
	right[0] ^= 0xffU;
	check_number("length 0", -1, pattern_compare(left, right, 0));
}

/*
 * Checks the search for the mark 0377 0 0.
 */
static void
test_break(void)
{
	static const uint8_t at_start[] = {0xff, 0x00, 0x00, 0x41};
	static const uint8_t in_middle[] = {0x41, 0x42, 0x43, 0xff, 0x00, 0x00, 0x44};
	static const uint8_t after_partial[] = {0xff, 0x00, 0xff, 0x00, 0x00};
	static const uint8_t after_ff[] = {0xff, 0xff, 0x00, 0x00};
	static const uint8_t at_end[] = {0x00, 0xff, 0x00, 0x00};
	static const uint8_t exact[] = {0xff, 0x00, 0x00};
	static const uint8_t cut_short[] = {0x41, 0xff, 0x00};
	static const uint8_t no_mark[] = {0xff, 0x00, 0x01, 0x00, 0xff, 0x00, 0x01};

	/* The mark at the start, in the middle and at the very end. */
	check_number("mark at start", 0, pattern_find_break(at_start, sizeof(at_start)));
	check_number("mark in middle", 3, pattern_find_break(in_middle, sizeof(in_middle)));
	check_number("mark is the whole buffer", 0, pattern_find_break(exact, sizeof(exact)));
	check_number("mark at end", 1, pattern_find_break(at_end, sizeof(at_end)));

	/* A near miss before the mark does not hide it. */
	check_number("after a partial mark", 2, pattern_find_break(after_partial, sizeof(after_partial)));
	check_number("after an extra 0377", 1, pattern_find_break(after_ff, sizeof(after_ff)));

	/* A mark cut short by the end of the buffer is not a mark. */
	check_number("cut short", -1, pattern_find_break(cut_short, sizeof(cut_short)));

	/* Bytes that only look like the mark are not it. */
	check_number("no mark", -1, pattern_find_break(no_mark, sizeof(no_mark)));

	/* Buffers shorter than the mark. */
	check_number("empty", -1, pattern_find_break(at_start, 0));
	check_number("two bytes", -1, pattern_find_break(at_start, 2));
}

/*
 * Checks the time limit against the need of the line.
 */
static void
test_time_limit(void)
{
	/* 65536 bytes at 115200 need 6 s: a limit of 10 is kept. */
	check_number("limit 10 kept", 10, (long)pattern_time_limit(65536U, 115200U, 10U));

	/* A limit of 7 is more than the need and kept. */
	check_number("limit 7 kept", 7, (long)pattern_time_limit(65536U, 115200U, 7U));

	/* A limit equal to the need, or below it, becomes twice the need. */
	check_number("limit 6 widened", 12, (long)pattern_time_limit(65536U, 115200U, 6U));
	check_number("limit 5 widened", 12, (long)pattern_time_limit(65536U, 115200U, 5U));

	/* 4096 bytes at 1200 need 35 s. */
	check_number("slow line", 70, (long)pattern_time_limit(4096U, 1200U, 10U));
	check_number("slow line long limit", 100, (long)pattern_time_limit(4096U, 1200U, 100U));

	/* A speed of 0 gives no need. */
	check_number("no speed", 10, (long)pattern_time_limit(65536U, 0U, 10U));

	/* No bytes need no time: the limit asked for is kept. */
	check_number("no bytes", 10, (long)pattern_time_limit(0U, 115200U, 10U));
}

/*
 * Checks the window of bytes round a position.
 */
static void
test_window(void)
{
	uint8_t buffer[40];
	char text[PATTERN_WINDOW_TEXT];
	char small[10];
	char three_bytes[11];
	size_t used;
	int index;

	/* Gives every byte the value of its position. */
	for (index = 0; index < 40; index++)
		buffer[index] = (uint8_t)index;

	/* Eight bytes before the position 20 (0x14), the byte, and eight after. */
	used = pattern_format_window(text, sizeof(text), buffer, sizeof(buffer), 20);
	check_text("middle", "0c 0d 0e 0f 10 11 12 13 [14] 15 16 17 18 19 1a 1b 1c", text);
	check_number("middle length", 52, (long)used);

	/* At the start there are no bytes before. */
	used = pattern_format_window(text, sizeof(text), buffer, sizeof(buffer), 0);
	check_text("start", "[00] 01 02 03 04 05 06 07 08", text);
	check_number("start length", 28, (long)used);

	/* At the end there are no bytes after. */
	used = pattern_format_window(text, sizeof(text), buffer, sizeof(buffer), 39);
	check_text("end", "1f 20 21 22 23 24 25 26 [27]", text);
	check_number("end length", 28, (long)used);

	/* A position whose 8 bytes after reach exactly the end of the buffer: 32 + 8 = 40 is one past the last byte. */
	used = pattern_format_window(text, sizeof(text), buffer, sizeof(buffer), 32);
	check_text("one short of the end", "18 19 1a 1b 1c 1d 1e 1f [20] 21 22 23 24 25 26 27", text);
	check_number("one short of the end length", 49, (long)used);

	/* A position outside the buffer has no window. */
	used = pattern_format_window(text, sizeof(text), buffer, sizeof(buffer), 40);
	check_text("outside", "", text);
	check_number("outside length", 0, (long)used);

	/* A short text keeps whole bytes and its end of string. */
	used = pattern_format_window(small, sizeof(small), buffer, sizeof(buffer), 20);
	check_text("truncated", "0c 0d", small);
	check_number("truncated length", 5, (long)used);

	/* A text of 11 characters takes three bytes (8 characters and the end) and stops before a fourth that would not fit whole. */
	used = pattern_format_window(three_bytes, sizeof(three_bytes), buffer, sizeof(buffer), 20);
	check_text("three bytes", "0c 0d 0e", three_bytes);
	check_number("three bytes length", 8, (long)used);

	/* A text of no room is left alone. */
	used = pattern_format_window(small, 0, buffer, sizeof(buffer), 20);
	check_number("no room length", 0, (long)used);
}

/*
 * Runs the checks and reports the result on the last line.
 */
int
main(void)
{
	/* Runs every group of checks. */
	test_pattern();
	test_compare();
	test_break();
	test_time_limit();
	test_window();

	/* Reports the counts and the result. */
	printf("serial-loop-pattern: %d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		printf("serial-loop-pattern: FAIL\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("serial-loop-pattern: PASS\n");
	return 0;
}
