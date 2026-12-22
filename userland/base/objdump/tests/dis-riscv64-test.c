/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the riscv64 instruction decoder of the objdump command against a table
 * of words and the text they must give.
 *
 * The table (riscv64-pairs.txt) has one instruction on each line: the word in
 * hexadecimal as the manual writes it (8 digits, or 4 for a compressed
 * instruction), a tab, the text the decoder must write, a tab and how the text
 * follows from the manual.  The word is given to the decoder as 4 (or 2) bytes
 * in little-endian order, as if it were at the address 0x1000.  Lines that start
 * with a hash sign are comments.  The expected text is written by hand from the
 * instruction listings of the manual and from the encoder tests of the
 * assembler, not taken from the decoder.
 *
 * Besides the table the program checks that the decoder reads nothing past the
 * bytes it is given: every cut-off of an instruction must be refused, and a
 * large number of arbitrary byte strings, each in a buffer of exactly its
 * length, must be answered without reading or writing outside it (the program
 * is built with the address sanitizer).  It also checks the targets of jumps and
 * branches near the ends of the address space, that a word or parcel that is not
 * decoded is written as data with its own value, and that a text buffer of a few
 * bytes is never written past its end.
 *
 * usage: dis-riscv64-test PAIRS-FILE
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
#define FUZZ_COUNT	400000

/* How many checks were made and how many failed. */
static unsigned long checks;
static unsigned long failures;

/* The state of the generator of the arbitrary bytes: a linear congruential generator, so the check is repeatable. */
static uint64_t fuzz_state = 24680;

/* A word placed at an address, with the text it must give. */
struct address_row {
	uint32_t word;
	unsigned int size;
	uint64_t address;
	const char *text;
};

/* Words at the ends of the address space, where the target of a jump wraps round. */
static const struct address_row address_rows[] = {
	{ 0xFFDFF06FU, 4, 0x0ULL, "j 0xfffffffffffffffc" },
	{ 0x0040006FU, 4, 0xFFFFFFFFFFFFFFFCULL, "j 0x0" },
	{ 0x004000EFU, 4, 0xFFFFFFFFFFFFFFFCULL, "jal 0x0" },
	{ 0x02B51063U, 4, 0xFFFFFFFFFFFFFFF0ULL, "bne a0, a1, 0x10" },
	{ 0xFE051EE3U, 4, 0x0ULL, "bnez a0, 0xfffffffffffffffc" },
	{ 0x0000BFFDU, 2, 0x0ULL, "j 0xfffffffffffffffe" },
	{ 0x0000A001U, 2, 0xFFFFFFFFFFFFFFFEULL, "j 0xfffffffffffffffe" },
	{ 0x0000C101U, 2, 0x2000ULL, "beqz a0, 0x2000" }
};

static int parse_word(const char *text, uint32_t *word, unsigned int *size);
static void store_word(uint32_t word, unsigned int size, unsigned char *bytes);
static void check_row(const char *line, unsigned long number);
static void check_cut_offs(uint32_t word, unsigned int taken, unsigned long number);
static void check_addresses(void);
static void check_arbitrary(void);
static void check_long_run(void);
static unsigned next_random(void);
static unsigned int instruction_size(unsigned char first);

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
		fprintf(stderr, "usage: dis-riscv64-test PAIRS-FILE\n");
		return 2;
	}

	file = fopen(argv[1], "r");
	if (file == NULL) {
		fprintf(stderr, "dis-riscv64-test: cannot open %s\n", argv[1]);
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

	/* Checks the decoder on arbitrary bytes. */
	check_arbitrary();

	/* Checks a long run of instructions in one buffer. */
	check_long_run();

	if (failures != 0) {
		printf("dis-riscv64-test: %lu of %lu checks failed\n", failures, checks);
		return 1;
	}

	printf("checks %lu\n", checks);
	return 0;
}

/*
 * Reads a word written as eight hexadecimal digits, or a parcel written as
 * four.  Returns 0 and the number of digits' worth of bytes in *size, or -1 for
 * a malformed text.
 */
static int
parse_word(
	const char *text,
	uint32_t *word,
	unsigned int *size)
{
	uint32_t value;
	size_t length;
	size_t index;
	int digit;

	length = strlen(text);
	if (length != 8 && length != 4)
		return -1;

	value = 0;
	for (index = 0;
	     index < length;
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

	*word = value;
	*size = (unsigned int)(length / 2);
	return 0;
}

/*
 * Writes a word of the given size (2 or 4 bytes) in little-endian order.
 */
static void
store_word(
	uint32_t word,
	unsigned int size,
	unsigned char *bytes)
{
	bytes[0] = (unsigned char)(word & 0xFF);
	bytes[1] = (unsigned char)((word >> 8) & 0xFF);
	if (size == 4) {
		bytes[2] = (unsigned char)((word >> 16) & 0xFF);
		bytes[3] = (unsigned char)((word >> 24) & 0xFF);
	}
}

/*
 * Returns how many bytes an instruction takes by its first byte, as far as the
 * decoder reads: 2 for a compressed instruction and for the first parcel of a
 * longer one, 4 otherwise.
 */
static unsigned int
instruction_size(
	unsigned char first)
{
	if ((first & 0x03U) != 0x03U)
		return 2;

	if ((first & 0x1CU) == 0x1CU)
		return 2;

	return 4;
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
	unsigned int size;
	unsigned int taken;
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

	if (parse_word(word_text, &word, &size) != 0) {
		printf("FAIL: line %lu has a bad word '%s'\n", number, word_text);
		checks++;
		failures++;
		return;
	}

	/* The instruction is as long as its first byte says; an 8-digit row of a long instruction takes only the first parcel. */
	taken = instruction_size((unsigned char)(word & 0xFF));

	/* Decodes from a buffer of exactly the bytes of the word, so a read past them is caught. */
	exact = malloc(size);
	store_word(word, size, exact);
	consumed = 0;
	text[0] = '\0';
	status = objdump_disassembler_riscv64.decode(exact, size, TEST_ADDRESS, text, sizeof(text), &consumed, NULL);

	checks++;
	if (status != 0) {
		printf("FAIL: line %lu (%s): refused, want '%s'\n", number, word_text, expected);
		failures++;
	} else if (consumed != taken) {
		printf("FAIL: line %lu (%s): consumed %lu of %u bytes\n", number, word_text, (unsigned long)consumed, taken);
		failures++;
	} else if (strcmp(text, expected) != 0) {
		printf("FAIL: line %lu (%s): got '%s', want '%s'\n", number, word_text, text, expected);
		failures++;
	}

	free(exact);

	check_cut_offs(word, taken, number);
}

/*
 * Checks that every cut-off of an instruction (fewer bytes than it takes) is
 * refused, in a buffer of exactly the cut-off size.
 */
static void
check_cut_offs(
	uint32_t word,
	unsigned int taken,
	unsigned long number)
{
	unsigned char bytes[4];
	unsigned char *exact;
	size_t cut;
	size_t consumed;
	char text[TEXT_SIZE];
	int status;

	store_word(word, 4, bytes);

	for (cut = 0;
	     cut < taken;
	     cut++) {
		exact = malloc(cut == 0 ? 1 : cut);
		if (cut > 0)
			memcpy(exact, bytes, cut);

		consumed = 0;
		status = objdump_disassembler_riscv64.decode(exact, cut, TEST_ADDRESS, text, sizeof(text), &consumed, NULL);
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
		store_word(address_rows[index].word, address_rows[index].size, bytes);
		consumed = 0;
		status = objdump_disassembler_riscv64.decode(bytes, address_rows[index].size, address_rows[index].address, text, sizeof(text), &consumed, NULL);
		checks++;
		if (status != 0 || consumed != address_rows[index].size || strcmp(text, address_rows[index].text) != 0) {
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
 * Decodes arbitrary bytes, each string in a buffer of exactly the length of
 * the instruction it starts, and checks the answer is possible: all the bytes
 * taken, a text that ends, and, for a word or parcel written as data, the value
 * of the bytes.  Then decodes into a text buffer of a few bytes (or none) and
 * checks that it is never written past its end, and decodes every cut-off of the
 * instruction and checks that each is refused.
 */
static void
check_arbitrary(void)
{
	unsigned long round;
	unsigned char *exact;
	unsigned char bytes[4];
	char *small;
	size_t small_size;
	size_t consumed;
	size_t cut;
	uint32_t word;
	unsigned int size;
	char text[TEXT_SIZE];
	char expected[32];
	int status;

	for (round = 0;
	     round < FUZZ_COUNT;
	     round++) {
		word = ((uint32_t)next_random() << 16) ^ (uint32_t)next_random();

		/* A third of the words are given an opcode that names an instruction, to reach the instruction groups. */
		if ((round % 3) == 0) {
			static const unsigned char opcodes[] = {
				0x03, 0x07, 0x0F, 0x13, 0x17, 0x1B, 0x23, 0x27, 0x2F, 0x33, 0x37,
				0x3B, 0x43, 0x47, 0x4B, 0x4F, 0x53, 0x63, 0x67, 0x6F, 0x73
			};

			word = (word & ~0x7FU) | opcodes[next_random() % sizeof(opcodes)];
		}

		store_word(word, 4, bytes);
		size = instruction_size(bytes[0]);

		exact = malloc(size);
		memcpy(exact, bytes, size);
		consumed = 99;
		text[0] = '\0';
		status = objdump_disassembler_riscv64.decode(exact, size, TEST_ADDRESS + 4 * (uint64_t)round, text, sizeof(text), &consumed, NULL);
		checks++;
		if (status != 0 || consumed != size) {
			printf("FAIL: arbitrary word %08lx: status %d, consumed %lu of %u\n", (unsigned long)word, status, (unsigned long)consumed, size);
			failures++;
		} else if (strlen(text) == 0 || strlen(text) >= sizeof(text)) {
			printf("FAIL: arbitrary word %08lx: the text is empty or not ended\n", (unsigned long)word);
			failures++;
		} else if (strncmp(text, ".word", 5) == 0) {
			snprintf(expected, sizeof(expected), ".word 0x%08lx", (unsigned long)word);
			if (size != 4 || strcmp(text, expected) != 0) {
				printf("FAIL: arbitrary word %08lx: written as '%s'\n", (unsigned long)word, text);
				failures++;
			}
		} else if (strncmp(text, ".short", 6) == 0) {
			snprintf(expected, sizeof(expected), ".short 0x%04lx", (unsigned long)(word & 0xFFFFU));
			if (size != 2 || strcmp(text, expected) != 0) {
				printf("FAIL: arbitrary word %08lx: written as '%s'\n", (unsigned long)word, text);
				failures++;
			}
		}

		/* A text buffer of exactly a few bytes (or none) is never written past its end. */
		small_size = (size_t)(round % 8);
		small = malloc(1 + small_size);
		consumed = 99;
		status = objdump_disassembler_riscv64.decode(exact, size, TEST_ADDRESS, small, small_size, &consumed, NULL);
		checks++;
		if (consumed != size) {
			printf("FAIL: arbitrary word %08lx: with a short text, consumed %lu\n", (unsigned long)word, (unsigned long)consumed);
			failures++;
		} else if (small_size > 0 && strlen(small) >= small_size) {
			printf("FAIL: arbitrary word %08lx: the short text is not ended\n", (unsigned long)word);
			failures++;
		}

		free(small);
		free(exact);

		/* Every cut-off is refused; for a long-instruction parcel, the cut of 1 byte only. */
		for (cut = 0;
		     cut < size;
		     cut++) {
			exact = malloc(cut == 0 ? 1 : cut);
			if (cut > 0)
				memcpy(exact, bytes, cut);

			consumed = 99;
			status = objdump_disassembler_riscv64.decode(exact, cut, TEST_ADDRESS, text, sizeof(text), &consumed, NULL);
			checks++;
			if (status == 0 || consumed != 1) {
				printf("FAIL: arbitrary word %08lx: a cut-off of %lu bytes gave status %d, consumed %lu\n", (unsigned long)word, (unsigned long)cut, status, (unsigned long)consumed);
				failures++;
			}

			free(exact);
		}
	}
}

/*
 * Decodes a long run of one parcel, so that a decoder that took more than it
 * was given would be found at the end of the buffer: every offset of a 100000
 * byte buffer of compressed nops and of 32-bit nops is decoded in a buffer that
 * ends exactly at the end of the run.
 */
static void
check_long_run(void)
{
	unsigned char *run;
	size_t length;
	size_t offset;
	size_t consumed;
	char text[TEXT_SIZE];
	int status;

	length = 100000;
	run = malloc(length);

	/* A run of 32-bit nops (addi x0, x0, 0: 13 00 00 00) decoded from every position at which an instruction starts. */
	for (offset = 0;
	     offset < length;
	     offset++)
		run[offset] = (offset % 4 == 0) ? 0x13 : 0x00;

	offset = 0;
	while (offset < length) {
		consumed = 0;
		status = objdump_disassembler_riscv64.decode(run + offset, length - offset, TEST_ADDRESS + offset, text, sizeof(text), &consumed, NULL);
		checks++;
		if (status != 0 || consumed != 4 || strcmp(text, "nop") != 0) {
			printf("FAIL: the run of nops: offset %lu gave '%s' (status %d, consumed %lu)\n", (unsigned long)offset, text, status, (unsigned long)consumed);
			failures++;
			break;
		}

		offset += consumed;
	}

	/* A run of compressed nops (c.nop: 01 00). */
	for (offset = 0;
	     offset < length;
	     offset++)
		run[offset] = (offset % 2 == 0) ? 0x01 : 0x00;

	offset = 0;
	while (offset < length) {
		consumed = 0;
		status = objdump_disassembler_riscv64.decode(run + offset, length - offset, TEST_ADDRESS + offset, text, sizeof(text), &consumed, NULL);
		checks++;
		if (status != 0 || consumed != 2 || strcmp(text, "nop") != 0) {
			printf("FAIL: the run of compressed nops: offset %lu gave '%s' (status %d, consumed %lu)\n", (unsigned long)offset, text, status, (unsigned long)consumed);
			failures++;
			break;
		}

		offset += consumed;
	}

	free(run);
}
