/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the arm64 instruction decoder of the objdump command against a table of
 * words and the text they must give.
 *
 * The table (arm64-pairs.txt) has one instruction on each line: the word in
 * hexadecimal as the Arm manual writes it, a tab, the text the decoder must
 * write, a tab and how the text follows from the manual.  The word is given to
 * the decoder as four bytes in little-endian order, as if it were at the
 * address 0x1000.  Lines that start with a hash sign are comments.  The
 * expected text is written by hand from the encoding tables of the manual and
 * from the encoder tests of the assembler, not taken from the decoder.
 *
 * Besides the table the program checks that the decoder reads nothing past the
 * bytes it is given: every cut-off of a word (one to three bytes) must be
 * refused, and a large number of arbitrary words, each in a buffer of exactly
 * its size, must be answered without reading or writing outside it (the program
 * is built with the address sanitizer).  It also checks the targets of branches
 * near the ends of the address space, and that a word that is not decoded is
 * written as data with its own value.
 *
 * usage: dis-arm64-test PAIRS-FILE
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

/* The number of arbitrary words of the robustness check. */
#define FUZZ_COUNT	400000

/* How many checks were made and how many failed. */
static unsigned long checks;
static unsigned long failures;

/* The state of the generator of the arbitrary words: a linear congruential generator, so the check is repeatable. */
static uint64_t fuzz_state = 54321;

/* A word placed at an address, with the text it must give. */
struct address_row {
	uint32_t word;
	uint64_t address;
	const char *text;
};

/* Words at the ends of the address space, where the target of a branch wraps round. */
static const struct address_row address_rows[] = {
	{ 0x14000004U, 0xFFFFFFFFFFFFFFF0ULL, "b 0x0" },
	{ 0x17FFFFFFU, 0x0ULL, "b 0xfffffffffffffffc" },
	{ 0x94000001U, 0xFFFFFFFFFFFFFFFCULL, "bl 0x0" },
	{ 0xB0000000U, 0x123456789ABCULL, "adrp x0, 0x12345678a000" },
	{ 0xB0000000U, 0xFFFFFFFFFFFFF000ULL, "adrp x0, 0x0" },
	{ 0x90000000U, 0xFFFFFFFFFFFFFFFFULL, "adrp x0, 0xfffffffffffff000" },
	{ 0x10000000U, 0xFFFFFFFFFFFFFFFFULL, "adr x0, 0xffffffffffffffff" },
	{ 0x58000001U, 0xFFFFFFFFFFFFFFFCULL, "ldr x1, 0xfffffffffffffffc" },
	{ 0x54000020U, 0x1234ULL, "b.eq 0x1238" },
	{ 0xB4000023U, 0x2000ULL, "cbz x3, 0x2004" },
	{ 0x36000000U | (3U << 19) | (2U << 5) | 1U, 0x8000ULL, "tbz w1, #3, 0x8008" }
};

static int parse_word(const char *text, uint32_t *word);
static void store_word(uint32_t word, unsigned char *bytes);
static void check_row(const char *line, unsigned long number);
static void check_cut_offs(uint32_t word, unsigned long number);
static void check_addresses(void);
static void check_arbitrary(void);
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
		fprintf(stderr, "usage: dis-arm64-test PAIRS-FILE\n");
		return 2;
	}

	file = fopen(argv[1], "r");
	if (file == NULL) {
		fprintf(stderr, "dis-arm64-test: cannot open %s\n", argv[1]);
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

	/* Checks the targets at the ends of the address space. */
	check_addresses();

	/* Checks the decoder on arbitrary words. */
	check_arbitrary();

	if (failures != 0) {
		printf("dis-arm64-test: %lu of %lu checks failed\n", failures, checks);
		return 1;
	}

	printf("checks %lu\n", checks);
	return 0;
}

/*
 * Reads a word written as eight hexadecimal digits.  Returns 0, or -1 for a
 * malformed text.
 */
static int
parse_word(
	const char *text,
	uint32_t *word)
{
	uint32_t value;
	int index;
	int digit;

	value = 0;
	for (index = 0;
	     index < 8;
	     index++) {
		digit = text[index];
		if (digit >= '0' && digit <= '9')
			digit -= '0';
		else if (digit >= 'a' && digit <= 'f')
			digit = digit - 'a' + 10;
		else
			return -1;

		value = (value << 4) | (uint32_t)digit;
	}

	if (text[8] != '\0')
		return -1;

	*word = value;
	return 0;
}

/*
 * Writes a word as four bytes in little-endian order.
 */
static void
store_word(
	uint32_t word,
	unsigned char *bytes)
{
	bytes[0] = (unsigned char)(word & 0xFF);
	bytes[1] = (unsigned char)((word >> 8) & 0xFF);
	bytes[2] = (unsigned char)((word >> 16) & 0xFF);
	bytes[3] = (unsigned char)((word >> 24) & 0xFF);
}

/*
 * Decodes the word of one row of the table and compares the text.
 */
static void
check_row(
	const char *line,
	unsigned long number)
{
	char copy[LINE_SIZE];
	char *word_text;
	char *expected;
	char *end;
	unsigned char *exact;
	uint32_t word;
	size_t consumed;
	char text[TEXT_SIZE];
	int status;

	/* Splits the line into the word and the expected text. */
	strcpy(copy, line);
	word_text = copy;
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

	if (parse_word(word_text, &word) != 0) {
		printf("FAIL: line %lu has a bad word '%s'\n", number, word_text);
		checks++;
		failures++;
		return;
	}

	/* Decodes from a buffer of exactly the four bytes, so a read past them is caught. */
	exact = malloc(4);
	store_word(word, exact);
	consumed = 0;
	text[0] = '\0';
	status = objdump_disassembler_arm64.decode(exact, 4, TEST_ADDRESS, text, sizeof(text), &consumed, NULL);

	checks++;
	if (status != 0) {
		printf("FAIL: line %lu (%s): refused, want '%s'\n", number, word_text, expected);
		failures++;
	} else if (consumed != 4) {
		printf("FAIL: line %lu (%s): consumed %lu of 4 bytes\n", number, word_text, (unsigned long)consumed);
		failures++;
	} else if (strcmp(text, expected) != 0) {
		printf("FAIL: line %lu (%s): got '%s', want '%s'\n", number, word_text, text, expected);
		failures++;
	}

	free(exact);

	check_cut_offs(word, number);
}

/*
 * Checks that every cut-off of a word (one to three bytes, and none) is
 * refused, in a buffer of exactly the cut-off size.
 */
static void
check_cut_offs(
	uint32_t word,
	unsigned long number)
{
	unsigned char bytes[4];
	unsigned char *exact;
	size_t cut;
	size_t consumed;
	char text[TEXT_SIZE];
	int status;

	store_word(word, bytes);

	for (cut = 0;
	     cut < 4;
	     cut++) {
		exact = malloc(cut == 0 ? 1 : cut);
		if (cut > 0)
			memcpy(exact, bytes, cut);

		consumed = 0;
		status = objdump_disassembler_arm64.decode(exact, cut, TEST_ADDRESS, text, sizeof(text), &consumed, NULL);
		checks++;
		if (status == 0) {
			printf("FAIL: line %lu: the first %lu bytes were taken as an instruction: '%s'\n", number, (unsigned long)cut, text);
			failures++;
		} else if (consumed != 1) {
			printf("FAIL: line %lu: the first %lu bytes were refused with a length of %lu\n", number, (unsigned long)cut, (unsigned long)consumed);
			failures++;
		}

		free(exact);
	}
}

/*
 * Decodes the words of the table of addresses at their own addresses.
 */
static void
check_addresses(void)
{
	size_t index;
	unsigned char bytes[4];
	size_t consumed;
	char text[TEXT_SIZE];
	int status;

	for (index = 0;
	     index < sizeof(address_rows) / sizeof(address_rows[0]);
	     index++) {
		store_word(address_rows[index].word, bytes);
		consumed = 0;
		status = objdump_disassembler_arm64.decode(bytes, 4, address_rows[index].address, text, sizeof(text), &consumed, NULL);
		checks++;
		if (status != 0 || consumed != 4 || strcmp(text, address_rows[index].text) != 0) {
			printf("FAIL: address row %lu: got '%s', want '%s'\n", (unsigned long)index, text, address_rows[index].text);
			failures++;
		}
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
 * Decodes arbitrary words, each in a buffer of exactly four bytes, and checks
 * the answer is possible: all four bytes taken, a text that ends, and, for a
 * word written as data, the value of the word.  Then decodes into a text buffer
 * of a few bytes (or none) and checks that it is never written past its end.
 */
static void
check_arbitrary(void)
{
	unsigned long round;
	unsigned char *exact;
	char *small;
	size_t small_size;
	size_t consumed;
	uint32_t word;
	uint32_t group;
	char text[TEXT_SIZE];
	char expected[32];
	int status;

	for (round = 0;
	     round < FUZZ_COUNT;
	     round++) {
		word = ((uint32_t)next_random() << 16) ^ (uint32_t)next_random();

		/* Half of the words are given the bits that sort a word into one of the groups of the instruction set. */
		if ((round & 1) != 0) {
			group = next_random() % 16;
			word = (word & ~0x1E000000U) | (group << 25);
		}

		exact = malloc(4);
		store_word(word, exact);
		consumed = 99;
		status = objdump_disassembler_arm64.decode(exact, 4, TEST_ADDRESS + 4 * (uint64_t)round, text, sizeof(text), &consumed, NULL);
		checks++;
		if (status != 0 || consumed != 4) {
			printf("FAIL: arbitrary word %08lx: status %d, consumed %lu\n", (unsigned long)word, status, (unsigned long)consumed);
			failures++;
		} else if (strlen(text) == 0 || strlen(text) >= sizeof(text)) {
			printf("FAIL: arbitrary word %08lx: the text is empty or not ended\n", (unsigned long)word);
			failures++;
		} else if (strncmp(text, ".word", 5) == 0) {
			snprintf(expected, sizeof(expected), ".word 0x%08lx", (unsigned long)word);
			if (strcmp(text, expected) != 0) {
				printf("FAIL: arbitrary word %08lx: written as '%s'\n", (unsigned long)word, text);
				failures++;
			}
		}

		/* A text buffer of exactly a few bytes (or none) is never written past its end. */
		small_size = (size_t)(round % 8);
		small = malloc(1 + small_size);
		consumed = 99;
		status = objdump_disassembler_arm64.decode(exact, 4, TEST_ADDRESS, small, small_size, &consumed, NULL);
		checks++;
		if (consumed != 4) {
			printf("FAIL: arbitrary word %08lx: with a short text, consumed %lu\n", (unsigned long)word, (unsigned long)consumed);
			failures++;
		} else if (small_size > 0 && strlen(small) >= small_size) {
			printf("FAIL: arbitrary word %08lx: the short text is not ended\n", (unsigned long)word);
			failures++;
		}

		free(small);
		free(exact);
	}
}
