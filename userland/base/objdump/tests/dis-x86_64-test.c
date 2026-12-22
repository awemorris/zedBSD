/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the x86_64 instruction decoder of the objdump command against a table
 * of bytes and the text they must give.
 *
 * The table (x86_64-pairs.txt) has one instruction on each line: the bytes in
 * hexadecimal, a tab, the text the decoder must write (a minus sign when the
 * bytes must be refused), a tab and how the text follows from the Intel manual.  The instruction is decoded as if it were at
 * the address 0x1000.  Lines that start with a hash sign are comments.  The
 * expected text is written by hand from the opcode tables of the manual, not
 * taken from the decoder.
 *
 * Besides the table the program checks that the decoder reads nothing past the
 * bytes it is given: every cut-off of each instruction must be refused, and a
 * large number of arbitrary short byte strings, each in a buffer of exactly its
 * size, must be answered without reading outside it (the program is built with
 * the address sanitizer).
 *
 * usage: dis-x86_64-test PAIRS-FILE
 *
 * The last line printed is "checks N" when everything passed.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/objdump/dis.h"

/* The address every instruction of the table is decoded at. */
#define TEST_ADDRESS	0x1000

/* The longest line of the table. */
#define LINE_SIZE	1024

/* The size of the buffer the decoder writes its text into. */
#define TEXT_SIZE	256

/* The number of arbitrary byte strings of the robustness check. */
#define FUZZ_COUNT	300000

/* How many checks were made and how many failed. */
static unsigned long checks;
static unsigned long failures;

/* The state of the generator of the arbitrary bytes: a linear congruential generator, so the check is repeatable. */
static uint64_t fuzz_state = 12345;

static int parse_bytes(const char *text, unsigned char *bytes, size_t *count);
static void check_row(const char *line, unsigned long number);
static void check_cut_offs(const unsigned char *bytes, size_t count, unsigned long number);
static void check_arbitrary(void);
static void check_long_run(void);
static unsigned next_random(void);

int
main(
	int argc,
	char **argv)
{
	FILE *file;
	char line[LINE_SIZE];
	unsigned long number;

	/* The table file is the only argument. */
	if (argc != 2) {
		fprintf(stderr, "usage: dis-x86_64-test PAIRS-FILE\n");
		return 2;
	}

	file = fopen(argv[1], "r");
	if (file == NULL) {
		fprintf(stderr, "dis-x86_64-test: cannot open %s\n", argv[1]);
		return 2;
	}

	/* Checks every row of the table. */
	number = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		number++;
		if (line[0] == '#' || line[0] == '\n')
			continue;

		check_row(line, number);
	}

	fclose(file);

	/* Checks the decoder on arbitrary bytes. */
	check_arbitrary();

	/* Checks that a long run of prefix bytes is read in time. */
	check_long_run();

	if (failures != 0) {
		printf("dis-x86_64-test: %lu of %lu checks failed\n", failures, checks);
		return 1;
	}

	printf("checks %lu\n", checks);
	return 0;
}

/*
 * Reads bytes written as pairs of hexadecimal digits separated by spaces.
 * Returns 0, or -1 for a malformed text.
 */
static int
parse_bytes(
	const char *text,
	unsigned char *bytes,
	size_t *count)
{
	unsigned value;
	size_t length;
	int high;
	int low;
	int digit;

	length = 0;
	while (*text != '\0') {
		if (*text == ' ') {
			text++;
			continue;
		}

		/* Two hexadecimal digits make one byte. */
		high = -1;
		low = -1;
		digit = *text;
		if (digit >= '0' && digit <= '9')
			high = digit - '0';
		else if (digit >= 'A' && digit <= 'F')
			high = digit - 'A' + 10;

		digit = text[1];
		if (digit >= '0' && digit <= '9')
			low = digit - '0';
		else if (digit >= 'A' && digit <= 'F')
			low = digit - 'A' + 10;

		if (high < 0 || low < 0)
			return -1;

		if (length >= 16)
			return -1;

		value = (unsigned)high * 16 + (unsigned)low;
		bytes[length] = (unsigned char)value;
		length++;
		text += 2;
	}

	*count = length;
	return 0;
}

/*
 * Decodes the bytes of one row of the table and compares the text.
 */
static void
check_row(
	const char *line,
	unsigned long number)
{
	char copy[LINE_SIZE];
	char *bytes_text;
	char *expected;
	char *end;
	unsigned char bytes[16];
	unsigned char *exact;
	size_t count;
	size_t consumed;
	char text[TEXT_SIZE];
	int status;

	/* Splits the line into the bytes and the expected text. */
	strcpy(copy, line);
	bytes_text = copy;
	expected = strchr(copy, '\t');
	if (expected == NULL) {
		printf("FAIL: line %lu has no tab\n", number);
		checks++;
		failures++;
		return;
	}

	*expected = '\0';
	expected++;
	end = strchr(expected, '\t');
	if (end != NULL)
		*end = '\0';

	end = strchr(expected, '\n');
	if (end != NULL)
		*end = '\0';

	status = parse_bytes(bytes_text, bytes, &count);
	if (status != 0) {
		printf("FAIL: line %lu has bad bytes '%s'\n", number, bytes_text);
		checks++;
		failures++;
		return;
	}

	/* Decodes from a buffer of exactly the bytes, so a read past them is caught. */
	exact = malloc(count);
	memcpy(exact, bytes, count);
	consumed = 0;
	text[0] = '\0';
	status = objdump_disassembler_x86_64.decode(exact, count, TEST_ADDRESS, text, sizeof(text), &consumed, NULL);

	checks++;
	if (strcmp(expected, "-") == 0) {
		/* A row that must be refused. */
		if (status == 0) {
			printf("FAIL: line %lu (%s): decoded as '%s', want a refusal\n", number, bytes_text, text);
			failures++;
		} else if (consumed != 1) {
			printf("FAIL: line %lu (%s): refused with a length of %lu\n", number, bytes_text, (unsigned long)consumed);
			failures++;
		}
	} else if (status != 0) {
		printf("FAIL: line %lu (%s): refused, want '%s'\n", number, bytes_text, expected);
		failures++;
	} else if (consumed != count) {
		printf("FAIL: line %lu (%s): consumed %lu of %lu bytes\n", number, bytes_text, (unsigned long)consumed, (unsigned long)count);
		failures++;
	} else if (strcmp(text, expected) != 0) {
		printf("FAIL: line %lu (%s): got '%s', want '%s'\n", number, bytes_text, text, expected);
		failures++;
	}

	free(exact);

	/* A refused row has nothing to cut off. */
	if (strcmp(expected, "-") != 0)
		check_cut_offs(bytes, count, number);
}

/*
 * Checks that every cut-off of an instruction is refused, in a buffer of
 * exactly the cut-off size.
 */
static void
check_cut_offs(
	const unsigned char *bytes,
	size_t count,
	unsigned long number)
{
	unsigned char *exact;
	size_t cut;
	size_t consumed;
	char text[TEXT_SIZE];
	int status;

	for (cut = 0;
	     cut < count;
	     cut++) {
		exact = malloc(cut == 0 ? 1 : cut);
		if (cut > 0)
			memcpy(exact, bytes, cut);

		consumed = 0;
		status = objdump_disassembler_x86_64.decode(exact, cut, TEST_ADDRESS, text, sizeof(text), &consumed, NULL);
		checks++;
		if (status == 0) {
			printf("FAIL: line %lu: the first %lu bytes were taken as an instruction: '%s'\n", number, (unsigned long)cut, text);
			failures++;
		}

		free(exact);
	}
}

/*
 * Returns the next arbitrary number.
 */
static unsigned
next_random(void)
{
	fuzz_state = fuzz_state * 6364136223846793005ULL + 1442695040888963407ULL;
	return (unsigned)(fuzz_state >> 33);
}

/*
 * Decodes arbitrary byte strings of one to sixteen bytes, each in a buffer of
 * exactly its size, and checks the answer is possible: no more bytes than were
 * given, and a text that ends.
 */
static void
check_arbitrary(void)
{
	unsigned long round;
	unsigned char *exact;
	char *small;
	size_t small_size;
	size_t length;
	size_t index;
	size_t consumed;
	char text[TEXT_SIZE];
	int status;

	for (round = 0;
	     round < FUZZ_COUNT;
	     round++) {
		length = 1 + next_random() % 16;
		exact = malloc(length);

		/* Half of the strings start with bytes likely to be prefixes or opcodes of the tables. */
		for (index = 0;
		     index < length;
		     index++)
			exact[index] = (unsigned char)next_random();

		if ((round & 1) != 0)
			exact[0] = (unsigned char)(0x40 + next_random() % 0x10);

		consumed = 99;
		status = objdump_disassembler_x86_64.decode(exact, length, TEST_ADDRESS, text, sizeof(text), &consumed, NULL);
		checks++;
		if (consumed == 0 || consumed > length) {
			printf("FAIL: arbitrary string %lu: consumed %lu of %lu\n", round, (unsigned long)consumed, (unsigned long)length);
			failures++;
		} else if (status != 0 && consumed != 1) {
			printf("FAIL: arbitrary string %lu: refused with a length of %lu\n", round, (unsigned long)consumed);
			failures++;
		} else if (strlen(text) >= sizeof(text)) {
			printf("FAIL: arbitrary string %lu: the text is not ended\n", round);
			failures++;
		}

		/* A text buffer of exactly a few bytes (or none) is never written past its end. */
		small_size = (size_t)(round % 8);
		small = malloc(1 + small_size);
		consumed = 99;
		status = objdump_disassembler_x86_64.decode(exact, length, TEST_ADDRESS, small, small_size, &consumed, NULL);
		checks++;
		if (small_size > 0 && strlen(small) >= small_size) {
			printf("FAIL: arbitrary string %lu: the short text is not ended\n", round);
			failures++;
		}

		free(small);
		free(exact);
	}
}

/*
 * Decodes at every place of a long run of operand-size prefixes.  Each place is
 * refused after at most fifteen bytes, so the whole run takes time in
 * proportion to its length; a decoder that read prefixes to the end of the
 * bytes would not finish.
 */
static void
check_long_run(void)
{
	enum { RUN = 200000 };
	unsigned char *run;
	size_t place;
	size_t consumed;
	char text[TEXT_SIZE];
	int status;

	run = malloc(RUN);
	memset(run, 0x66, RUN);

	for (place = 0;
	     place < RUN;
	     place++) {
		consumed = 0;
		status = objdump_disassembler_x86_64.decode(run + place, RUN - place, TEST_ADDRESS, text, sizeof(text), &consumed, NULL);
		if (status == 0 || consumed != 1) {
			printf("FAIL: the run of prefixes at %lu was taken as an instruction\n", (unsigned long)place);
			failures++;
			break;
		}
	}

	checks++;
	free(run);
}
