/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the Huffman decoding tables of libz
 * (userland/base/libz/inflate-huffman.c, RFC 1951).
 *
 * tests/libz-huffman-host-test.sh builds and runs it.
 *
 * The expected answers come from a reference written here from RFC 1951,
 * 3.2.2, and from the code tables that the RFC prints.  The reference lays the
 * codes out most significant bit first, which is the opposite bit order to
 * the one a decoding table is indexed in.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "inflate-huffman.h"

/* The number of different values of 15 bits. */
#define VALUE_COUNT		32768u

/* The code space of 15 bits, in units of 2^-15. */
#define CODE_SPACE		32768u

/* The number of cells of guard kept on each side of a table under test. */
#define GUARD_COUNT		16

/* The value the guard cells hold. */
#define GUARD_VALUE		0xa5c3u

/* What an output of a lookup holds while nothing has been written to it. */
#define UNWRITTEN		0xdeadbeefu

/* The seed of the pseudo-random numbers, fixed so that a failure repeats. */
#define RANDOM_SEED		0x2463534bu

/* The number of failures that are described before only counting them. */
#define REPORT_LIMIT		20

/* The answer of the reference for every value of the next 15 stream bits. */
struct reference {
	/* The symbol whose code starts the value. */
	uint16_t symbol[VALUE_COUNT];

	/* The length of that code, or zero when no code starts the value. */
	uint8_t length[VALUE_COUNT];

	/* The code of every symbol, to be read from its most significant bit. */
	unsigned int code[INFLATE_HUFFMAN_SYMBOLS];
};

/* A table with cells around it that nothing may change. */
struct guarded_table {
	uint16_t before[GUARD_COUNT];
	struct inflate_huffman table;
	uint16_t after[GUARD_COUNT];
};

/* The table under test; reused by every set, as a decoder reuses one. */
static struct guarded_table guarded;

/* The reference of the set the table under test was last built from. */
static struct reference reference;

/* The set being checked, kept so that a failure can show it. */
static unsigned char current_lengths[INFLATE_HUFFMAN_SYMBOLS + 1];
static unsigned int current_count;

/* The state of the pseudo-random numbers. */
static uint32_t random_state = RANDOM_SEED;

/* The numbers of comparisons made and of those that failed, over all tests. */
static unsigned long long checks;
static unsigned long long failures;

static uint32_t random_word(void);
static unsigned int random_below(unsigned int limit);
static unsigned int reverse_bits(unsigned int value, unsigned int count);
static void report(const char *what, unsigned long first, unsigned long second);
static void expect(int condition, const char *what, unsigned long first, unsigned long second);
static void set_guards(void);
static void check_guards(void);
static uint32_t space_of(const unsigned char *lengths, unsigned int count);
static void build_reference(const unsigned char *lengths, unsigned int count);
static void build_checked(const unsigned char *lengths, unsigned int count, int allow_unused, int expected);
static void check_lookup(uint32_t reservoir, unsigned int reservoir_fill, unsigned int value);
static void check_value(unsigned int value);
static void check_full(void);
static void check_sampled(void);
static void check_never_found(void);
static unsigned int cells_used(void);
static void shuffle(unsigned char *lengths, unsigned int count);
static unsigned int fill_counts(unsigned char *lengths, const unsigned int *counts);
static void make_exact_set(unsigned char *lengths, unsigned int count, unsigned int used);
static void make_fixed_literals(unsigned char *lengths);
static void check_bit_by_bit(const unsigned char *lengths, unsigned int count);
static void check_printed_codes(const unsigned char *lengths, unsigned int count, const unsigned int *codes);
static void test_rfc_examples(void);
static void test_fixed_codes(void);
static void test_four_symbols_all_lengths(void);
static void test_four_symbols_lookup(void);
static void test_no_code(void);
static void test_single_symbol(void);
static void test_oversubscribed(void);
static void test_chain(void);
static void test_largest_second_stage(void);
static void test_random_sets(void);
static void test_bit_by_bit(void);
static void test_bad_arguments(void);
static void test_reuse(void);
static void run(const char *name, void (*test)(void));

/*
 * Runs every test and reports whether all comparisons held.
 */
int
main(
	void)
{
	/* The table has the size its cells give it, with no padding. */
	expect(sizeof(struct inflate_huffman) == 2 * 921, "size of the table", sizeof(struct inflate_huffman), 0);

	/* Runs the tests in turn. */
	set_guards();
	run("rfc-examples", test_rfc_examples);
	run("fixed-codes", test_fixed_codes);
	run("four-symbols-all-lengths", test_four_symbols_all_lengths);
	run("four-symbols-lookup", test_four_symbols_lookup);
	run("no-code", test_no_code);
	run("single-symbol", test_single_symbol);
	run("oversubscribed", test_oversubscribed);
	run("chain-of-lengths", test_chain);
	run("largest-second-stage", test_largest_second_stage);
	run("random-sets", test_random_sets);
	run("bit-by-bit", test_bit_by_bit);
	run("bad-arguments", test_bad_arguments);
	run("reuse", test_reuse);

	printf("total: %llu checks, %llu failures\n", checks, failures);

	/* Reports a failed comparison through the exit status. */
	if (failures != 0)
		return 1;

	/* Succeeded: every comparison held. */
	return 0;
}

/* Runs one test and prints how many comparisons it made. */
static void
run(
	const char *name,
	void (*test)(void))
{
	unsigned long long checks_before;
	unsigned long long failures_before;

	/* Runs the test and prints what it added to the totals. */
	checks_before = checks;
	failures_before = failures;
	test();
	printf("%s: %llu checks, %llu failures\n", name, checks - checks_before, failures - failures_before);
	fflush(stdout);
}

/* Returns the next pseudo-random word. */
static uint32_t
random_word(
	void)
{
	/* A three-shift generator, which is enough to vary the inputs. */
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;

	return random_state;
}

/* Returns a pseudo-random number below the limit. */
static unsigned int
random_below(
	unsigned int limit)
{
	unsigned int number;

	/* Folds a word into the range. */
	number = random_word() % limit;

	return number;
}

/* Reverses the order of the low count bits of a value, one bit at a time. */
static unsigned int
reverse_bits(
	unsigned int value,
	unsigned int count)
{
	unsigned int reversed;
	unsigned int bit;

	/* Moves each bit to the mirrored place. */
	reversed = 0;
	for (bit = 0; bit < count; bit++) {
		if ((value >> bit & 1) != 0)
			reversed |= 1u << (count - 1 - bit);
	}

	return reversed;
}

/* Counts a failure and describes the set it happened on. */
static void
report(
	const char *what,
	unsigned long first,
	unsigned long second)
{
	unsigned int symbol;

	/* Keeps the output short when much fails. */
	failures++;
	if (failures > REPORT_LIMIT)
		return;

	printf("FAIL: %s (%lu, %lu); %u symbols, symbol:length", what, first, second, current_count);

	/* Lists the used symbols of the set. */
	for (symbol = 0; symbol < current_count && symbol < sizeof(current_lengths); symbol++) {
		if (current_lengths[symbol] != 0)
			printf(" %u:%u", symbol, current_lengths[symbol]);
	}

	printf("\n");
}

/* Counts one comparison. */
static void
expect(
	int condition,
	const char *what,
	unsigned long first,
	unsigned long second)
{
	/* Records the comparison and describes it when it did not hold. */
	checks++;
	if (!condition)
		report(what, first, second);
}

/* Fills the cells around the table under test. */
static void
set_guards(
	void)
{
	unsigned int index;

	/* Writes the guard value on both sides. */
	for (index = 0; index < GUARD_COUNT; index++) {
		guarded.before[index] = GUARD_VALUE;
		guarded.after[index] = GUARD_VALUE;
	}
}

/* Checks that nothing was written around the table. */
static void
check_guards(
	void)
{
	unsigned int index;

	/* Compares both sides with the guard value. */
	for (index = 0; index < GUARD_COUNT; index++) {
		expect(guarded.before[index] == GUARD_VALUE, "guard before", index, guarded.before[index]);
		expect(guarded.after[index] == GUARD_VALUE, "guard after", index, guarded.after[index]);
	}
}

/* Adds up the code space the lengths take, in units of 2^-15. */
static uint32_t
space_of(
	const unsigned char *lengths,
	unsigned int count)
{
	uint32_t space;
	unsigned int symbol;

	/* Sums 2^-length over the used symbols. */
	space = 0;
	for (symbol = 0; symbol < count; symbol++) {
		if (lengths[symbol] != 0)
			space += CODE_SPACE >> lengths[symbol];
	}

	return space;
}

/* Builds the reference of a set that does not ask for too many codes. */
static void
build_reference(
	const unsigned char *lengths,
	unsigned int count)
{
	unsigned int bl_count[16];
	unsigned int next_code[16];
	unsigned int code;
	unsigned int bits;
	unsigned int symbol;
	unsigned int length;
	unsigned int value;
	unsigned int start;
	unsigned int span;

	memset(&reference, 0, sizeof(reference));
	memset(bl_count, 0, sizeof(bl_count));

	/* Step 1 of RFC 1951, 3.2.2: counts the codes of each length. */
	for (symbol = 0; symbol < count; symbol++)
		bl_count[lengths[symbol]]++;

	/* Step 2: finds the smallest code of each length. */
	code = 0;
	bl_count[0] = 0;
	for (bits = 1; bits <= 15; bits++) {
		code = (code + bl_count[bits - 1]) << 1;
		next_code[bits] = code;
	}

	/* Step 3: assigns the codes, and gives each the values it starts. */
	for (symbol = 0; symbol < count; symbol++) {
		/* An unused symbol gets no code. */
		length = lengths[symbol];
		if (length == 0)
			continue;

		reference.code[symbol] = next_code[length];
		next_code[length]++;

		/* Every 15-bit value that begins with the code belongs to it. */
		start = reference.code[symbol] << (15 - length);
		span = 1u << (15 - length);
		for (value = start; value < start + span; value++) {
			reference.symbol[value] = (uint16_t)symbol;
			reference.length[value] = (uint8_t)length;
		}
	}
}

/* Builds the table under test, and the reference when the set is good. */
static void
build_checked(
	const unsigned char *lengths,
	unsigned int count,
	int allow_unused,
	int expected)
{
	int status;

	/* Remembers the set for a failure report. */
	current_count = count;
	memset(current_lengths, 0, sizeof(current_lengths));
	if (count <= sizeof(current_lengths))
		memcpy(current_lengths, lengths, count);

	/* Builds and compares the status. */
	status = inflate_huffman_build(&guarded.table, lengths, count, allow_unused);
	expect(status == expected, "status of build", (unsigned long)(status + 1), (unsigned long)allow_unused);
	check_guards();

	/* Only a good set has codes. */
	if (expected == 0)
		build_reference(lengths, count);
}

/* Compares one lookup with the reference answer for the 15-bit value. */
static void
check_lookup(
	uint32_t reservoir,
	unsigned int reservoir_fill,
	unsigned int value)
{
	enum inflate_huffman_result expected;
	enum inflate_huffman_result result;
	unsigned int symbol;
	unsigned int code_length;
	unsigned int length;

	/* A code is found exactly when all of its bits are held. */
	length = reference.length[value];
	if (length != 0 && length <= reservoir_fill)
		expected = INFLATE_HUFFMAN_FOUND;
	else if (reservoir_fill < 15)
		expected = INFLATE_HUFFMAN_SHORT;
	else
		expected = INFLATE_HUFFMAN_NO_CODE;

	symbol = UNWRITTEN;
	code_length = UNWRITTEN;
	result = inflate_huffman_find(&guarded.table, reservoir, reservoir_fill, &symbol, &code_length);
	expect(result == expected, "result of find", value, reservoir_fill);

	/* The outputs are written only for a found symbol. */
	if (expected == INFLATE_HUFFMAN_FOUND) {
		expect(symbol == reference.symbol[value], "symbol", value, reservoir_fill);
		expect(code_length == length, "code length", value, reservoir_fill);
	} else {
		expect(symbol == UNWRITTEN, "symbol written", value, reservoir_fill);
		expect(code_length == UNWRITTEN, "code length written", value, reservoir_fill);
	}
}

/*
 * Looks a value up with every number of held bits.
 *
 * The value holds the next 15 stream bits with the first one at bit 14, as a
 * code is written; the held bits have the first one at bit 0.
 */
static void
check_value(
	unsigned int value)
{
	static const unsigned int long_counts[3] = { 16, 22, 32 };
	uint32_t stream;
	uint32_t mask;
	uint32_t noise;
	unsigned int reservoir_fill;
	unsigned int index;

	stream = reverse_bits(value, 15);

	/* The bits above the held ones are zeros, ones and then noise. */
	for (reservoir_fill = 0; reservoir_fill <= 15; reservoir_fill++) {
		mask = ((uint32_t)1 << reservoir_fill) - 1;
		noise = random_word();
		check_lookup(stream & mask, reservoir_fill, value);
		check_lookup((stream & mask) | ~mask, reservoir_fill, value);
		check_lookup((stream & mask) | (noise & ~mask), reservoir_fill, value);
	}

	/* More than 15 held bits add arbitrary bits after the value. */
	for (index = 0; index < 3; index++) {
		noise = random_word();
		check_lookup(stream | (noise << 15), long_counts[index], value);
	}
}

/* Compares every value, and checks that looking up changes nothing. */
static void
check_full(
	void)
{
	struct inflate_huffman copy;
	unsigned int value;
	int differs;

	/* Keeps the table as it is before the lookups. */
	copy = guarded.table;

	/* Covers all 32768 values. */
	for (value = 0; value < VALUE_COUNT; value++)
		check_value(value);

	/* The lookups must have left the table as it was. */
	differs = memcmp(&copy, &guarded.table, sizeof(copy));
	expect(differs == 0, "table changed by find", 0, 0);
}

/* Compares the first and last value of every code and 1000 others. */
static void
check_sampled(
	void)
{
	unsigned int symbol;
	unsigned int length;
	unsigned int start;
	unsigned int index;

	/* Covers both ends of the range of each code. */
	for (symbol = 0; symbol < current_count; symbol++) {
		length = current_lengths[symbol];
		if (length == 0)
			continue;

		start = reference.code[symbol] << (15 - length);
		check_value(start);
		check_value(start + (1u << (15 - length)) - 1);
	}

	/* Covers values anywhere, including ones with no code. */
	for (index = 0; index < 1000; index++)
		check_value(random_below(VALUE_COUNT));
}

/* Checks that the table behaves as an empty one, as after a refusal. */
static void
check_never_found(
	void)
{
	enum inflate_huffman_result expected;
	enum inflate_huffman_result result;
	unsigned int symbol;
	unsigned int code_length;
	unsigned int reservoir_fill;
	unsigned int index;
	uint32_t reservoir;

	/* Tries all zeros, all ones and arbitrary bits with every count. */
	for (index = 0; index < 8; index++) {
		/* Chooses the held bits of this round. */
		reservoir = random_word();
		if (index == 0)
			reservoir = 0;
		if (index == 1)
			reservoir = 0xffffffffu;

		/* Looks up with every number of held bits. */
		for (reservoir_fill = 0; reservoir_fill <= 32; reservoir_fill++) {
			expected = INFLATE_HUFFMAN_NO_CODE;
			if (reservoir_fill < 15)
				expected = INFLATE_HUFFMAN_SHORT;

			symbol = UNWRITTEN;
			code_length = UNWRITTEN;
			result = inflate_huffman_find(&guarded.table, reservoir, reservoir_fill, &symbol, &code_length);
			expect(result == expected, "find on an empty table", reservoir, reservoir_fill);
			expect(symbol == UNWRITTEN && code_length == UNWRITTEN, "output of an empty table", reservoir, reservoir_fill);
		}
	}
}

/*
 * Returns how many cells the links of the table reach, reading the cell
 * layout: a link is 0x8000 | offset << 3 | width.
 */
static unsigned int
cells_used(
	void)
{
	unsigned int used;
	unsigned int index;
	unsigned int cell;
	unsigned int end;

	/* The first stage is used in full; each link may reach further. */
	used = 1u << guarded.table.first_bits;
	for (index = 0; index < (1u << guarded.table.first_bits); index++) {
		cell = guarded.table.cells[index];
		if ((cell & 0x8000u) == 0)
			continue;

		end = ((cell & 0x7fffu) >> 3) + (1u << (cell & 7u));
		if (end > used)
			used = end;
	}

	return used;
}

/* Moves the lengths to random symbols. */
static void
shuffle(
	unsigned char *lengths,
	unsigned int count)
{
	unsigned int index;
	unsigned int other;
	unsigned char swapped;

	/* Swaps each place with one at or below it. */
	for (index = count; index > 1; index--) {
		other = random_below(index);
		swapped = lengths[index - 1];
		lengths[index - 1] = lengths[other];
		lengths[other] = swapped;
	}
}

/* Writes counts[n] codes of each length n in turn and returns how many. */
static unsigned int
fill_counts(
	unsigned char *lengths,
	const unsigned int *counts)
{
	unsigned int length;
	unsigned int index;
	unsigned int total;

	/* Lays the lengths out in ascending order. */
	total = 0;
	for (length = 1; length <= 15; length++) {
		for (index = 0; index < counts[length]; index++) {
			lengths[total] = (unsigned char)length;
			total++;
		}
	}

	return total;
}

/*
 * Makes a set that uses the whole code space: two codes of one bit, of which
 * one at a time is split into two longer ones.  The remaining symbols of the
 * alphabet are unused, and the lengths are spread over the symbols.
 */
static void
make_exact_set(
	unsigned char *lengths,
	unsigned int count,
	unsigned int used)
{
	unsigned int leaves;
	unsigned int leaf;
	unsigned int index;
	unsigned int bias;

	memset(lengths, 0, count);
	lengths[0] = 1;
	lengths[1] = 1;

	/* A bias towards the deepest leaf makes long codes common. */
	bias = random_below(3);

	/* Splits a leaf until the wanted number of leaves exists. */
	for (leaves = 2; leaves < used; leaves++) {
		/* Picks a leaf that is short enough to split. */
		do {
			leaf = random_below(leaves);
		} while (lengths[leaf] >= 15);

		/* Moves to the deepest splittable leaf under the bias. */
		if (bias != 0 && random_below(3) < bias) {
			for (index = 0; index < leaves; index++) {
				if (lengths[index] < 15 && lengths[index] > lengths[leaf])
					leaf = index;
			}
		}

		lengths[leaf]++;
		lengths[leaves] = lengths[leaf];
	}

	shuffle(lengths, count);
}

/* Writes the literal/length lengths of the fixed code (RFC 1951, 3.2.6). */
static void
make_fixed_literals(
	unsigned char *lengths)
{
	unsigned int symbol;

	/* The four ranges of the table in the RFC. */
	for (symbol = 0; symbol <= 143; symbol++)
		lengths[symbol] = 8;
	for (symbol = 144; symbol <= 255; symbol++)
		lengths[symbol] = 9;
	for (symbol = 256; symbol <= 279; symbol++)
		lengths[symbol] = 7;
	for (symbol = 280; symbol <= 287; symbol++)
		lengths[symbol] = 8;
}

/* Checks codes as the RFC prints them, on the reference and on the table. */
static void
check_printed_codes(
	const unsigned char *lengths,
	unsigned int count,
	const unsigned int *codes)
{
	enum inflate_huffman_result result;
	unsigned int symbol;
	unsigned int found;
	unsigned int code_length;
	unsigned int length;
	uint32_t reservoir;

	/* Gives find exactly the bits of each code, first bit first. */
	for (symbol = 0; symbol < count; symbol++) {
		length = lengths[symbol];
		expect(reference.code[symbol] == codes[symbol], "reference code", symbol, reference.code[symbol]);

		reservoir = reverse_bits(codes[symbol], length);
		found = UNWRITTEN;
		code_length = UNWRITTEN;
		result = inflate_huffman_find(&guarded.table, reservoir, length, &found, &code_length);
		expect(result == INFLATE_HUFFMAN_FOUND, "printed code found", symbol, result);
		expect(found == symbol, "printed code symbol", symbol, found);
		expect(code_length == length, "printed code length", symbol, code_length);
	}
}

/* The two examples of RFC 1951, 3.2.2. */
static void
test_rfc_examples(
	void)
{
	static const unsigned char eight[8] = { 3, 3, 3, 3, 3, 2, 4, 4 };
	static const unsigned int eight_codes[8] = { 2, 3, 4, 5, 6, 0, 14, 15 };
	static const unsigned char four[4] = { 2, 1, 3, 3 };
	static const unsigned int four_codes[4] = { 2, 0, 6, 7 };

	/* The alphabet ABCDEFGH. */
	build_checked(eight, 8, 0, 0);
	check_printed_codes(eight, 8, eight_codes);
	check_full();

	/* The alphabet ABCD. */
	build_checked(four, 4, 0, 0);
	check_printed_codes(four, 4, four_codes);
	check_full();
}

/* The fixed codes of RFC 1951, 3.2.6. */
static void
test_fixed_codes(
	void)
{
	unsigned char lengths[288];
	unsigned int codes[288];
	unsigned int symbol;

	/* The code ranges printed for the literal/length alphabet. */
	make_fixed_literals(lengths);
	for (symbol = 0; symbol <= 143; symbol++)
		codes[symbol] = 0x30 + symbol;
	for (symbol = 144; symbol <= 255; symbol++)
		codes[symbol] = 0x190 + (symbol - 144);
	for (symbol = 256; symbol <= 279; symbol++)
		codes[symbol] = symbol - 256;
	for (symbol = 280; symbol <= 287; symbol++)
		codes[symbol] = 0xc0 + (symbol - 280);

	build_checked(lengths, 288, 0, 0);
	check_printed_codes(lengths, 288, codes);
	check_full();

	/* The 32 distance codes of five bits, whose codes are their numbers. */
	for (symbol = 0; symbol < 32; symbol++) {
		lengths[symbol] = 5;
		codes[symbol] = symbol;
	}

	build_checked(lengths, 32, 0, 0);
	check_printed_codes(lengths, 32, codes);
	check_full();
}

/* Every set of four lengths 0 to 15: whether it can be built. */
static void
test_four_symbols_all_lengths(
	void)
{
	unsigned char lengths[4];
	unsigned long number;
	uint32_t space;
	int allow_unused;
	int expected;
	int status;

	/* Takes the four lengths from the four hexadecimal digits. */
	for (number = 0; number < 65536; number++) {
		lengths[0] = (unsigned char)(number & 15);
		lengths[1] = (unsigned char)(number >> 4 & 15);
		lengths[2] = (unsigned char)(number >> 8 & 15);
		lengths[3] = (unsigned char)(number >> 12 & 15);
		space = space_of(lengths, 4);

		/* Decides from the space taken whether the set is good. */
		for (allow_unused = 0; allow_unused <= 1; allow_unused++) {
			expected = 0;
			if (space > CODE_SPACE)
				expected = -1;
			if (space < CODE_SPACE && allow_unused == 0)
				expected = -1;

			current_count = 4;
			memcpy(current_lengths, lengths, 4);
			status = inflate_huffman_build(&guarded.table, lengths, 4, allow_unused);
			expect(status == expected, "status of build", number, (unsigned long)allow_unused);
			check_guards();
		}
	}
}

/* Every set of four lengths 0 to 6, looked up with all 7-bit values. */
static void
test_four_symbols_lookup(
	void)
{
	unsigned char lengths[4];
	unsigned int number;
	unsigned int rest;
	unsigned int prefix;
	unsigned int symbol;
	uint32_t space;
	int allow_unused;
	int expected;

	/* Takes the four lengths from the four digits in base 7. */
	for (number = 0; number < 2401; number++) {
		rest = number;
		for (symbol = 0; symbol < 4; symbol++) {
			lengths[symbol] = (unsigned char)(rest % 7);
			rest /= 7;
		}

		space = space_of(lengths, 4);

		for (allow_unused = 0; allow_unused <= 1; allow_unused++) {
			expected = 0;
			if (space > CODE_SPACE)
				expected = -1;
			if (space < CODE_SPACE && allow_unused == 0)
				expected = -1;

			build_checked(lengths, 4, allow_unused, expected);

			/* A refused set leaves an empty table. */
			if (expected != 0) {
				check_never_found();
				continue;
			}

			/* The first seven stream bits take every value. */
			for (prefix = 0; prefix < 128; prefix++)
				check_value(prefix << 8 | random_below(256));
		}
	}
}

/* No code at all. */
static void
test_no_code(
	void)
{
	static const unsigned int counts[2] = { 30, 0 };
	unsigned char lengths[30];
	unsigned int index;

	memset(lengths, 0, sizeof(lengths));

	/* Thirty unused symbols, then no symbol. */
	for (index = 0; index < 2; index++) {
		build_checked(lengths, counts[index], 0, -1);
		check_never_found();

		build_checked(lengths, counts[index], 1, 0);
		check_never_found();
		check_sampled();
	}
}

/* One symbol, with each length. */
static void
test_single_symbol(
	void)
{
	unsigned char lengths[30];
	unsigned int length;

	/* Puts the only code on a different symbol for each length. */
	for (length = 1; length <= 15; length++) {
		memset(lengths, 0, sizeof(lengths));
		lengths[length * 2 - 1] = (unsigned char)length;

		build_checked(lengths, 30, 0, -1);
		check_never_found();

		build_checked(lengths, 30, 1, 0);
		check_full();
	}
}

/* Lengths that ask for more codes than exist. */
static void
test_oversubscribed(
	void)
{
	static const unsigned char three_ones[3] = { 1, 1, 1 };
	static const unsigned char one_long_too_many[17] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 15, 15 };
	static const unsigned char past_full[3] = { 1, 1, 15 };
	static const unsigned char five_twos[5] = { 2, 2, 2, 2, 2 };
	static const unsigned char good[2] = { 1, 1 };
	unsigned char all_eights[288];
	const unsigned char *sets[5];
	unsigned int counts[5];
	unsigned int index;
	int allow_unused;

	memset(all_eights, 8, sizeof(all_eights));
	sets[0] = three_ones;
	counts[0] = 3;
	sets[1] = one_long_too_many;
	counts[1] = 17;
	sets[2] = past_full;
	counts[2] = 3;
	sets[3] = five_twos;
	counts[3] = 5;
	sets[4] = all_eights;
	counts[4] = 288;

	/* Builds a good table first, so that a refusal has something to clear. */
	for (index = 0; index < 5; index++) {
		for (allow_unused = 0; allow_unused <= 1; allow_unused++) {
			build_checked(good, 2, 0, 0);
			build_checked(sets[index], counts[index], allow_unused, -1);
			check_never_found();
		}
	}
}

/* The lengths 1 to 14, then 15 twice, which use the whole code space. */
static void
test_chain(
	void)
{
	unsigned char lengths[16];
	unsigned int symbol;

	/* Gives each length up to 14 one symbol. */
	for (symbol = 0; symbol < 14; symbol++)
		lengths[symbol] = (unsigned char)(symbol + 1);
	lengths[14] = 15;
	lengths[15] = 15;

	build_checked(lengths, 16, 0, 0);
	check_full();
}

/*
 * The 288-symbol sets that need the most cells behind a nine-bit first stage:
 * 512 + 342 when the code space is used in full, 512 + 408 otherwise.
 */
static void
test_largest_second_stage(
	void)
{
	static const unsigned int exact[16] = { 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 231, 49, 1, 1, 1, 2 };
	static const unsigned int incomplete[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 281, 1, 1, 1, 1, 3 };
	unsigned char lengths[288];
	unsigned int total;
	unsigned int round;
	unsigned int used;
	uint32_t space;

	/* Each set in three orders of its symbols. */
	for (round = 0; round < 3; round++) {
		/* The set that uses the whole code space. */
		total = fill_counts(lengths, exact);
		space = space_of(lengths, total);
		expect(total == 288, "symbols of the exact set", total, round);
		expect(space == CODE_SPACE, "space of the exact set", space, round);
		shuffle(lengths, 288);
		build_checked(lengths, 288, 0, 0);
		used = cells_used();
		expect(used == 854, "cells of the exact set", used, round);
		check_full();

		/* The set that leaves codes over, which needs permission. */
		total = fill_counts(lengths, incomplete);
		space = space_of(lengths, total);
		expect(total == 288, "symbols of the incomplete set", total, round);
		expect(space < CODE_SPACE, "space of the incomplete set", space, round);
		shuffle(lengths, 288);
		build_checked(lengths, 288, 0, -1);
		check_never_found();
		build_checked(lengths, 288, 1, 0);
		used = cells_used();
		expect(used == 920, "cells of the incomplete set", used, round);
		check_full();
	}
}

/* Random sets of the sizes the three alphabets have. */
static void
test_random_sets(
	void)
{
	static const unsigned int sizes[5] = { 19, 30, 32, 286, 288 };
	unsigned char lengths[288];
	unsigned int size;
	unsigned int number;
	unsigned int count;
	unsigned int used;
	unsigned int zeros;
	unsigned int symbol;
	uint32_t space;

	/* Takes each alphabet size in turn. */
	for (size = 0; size < 5; size++) {
		count = sizes[size];

		/* 100 sets that use the whole space, each also with codes removed. */
		for (number = 0; number < 100; number++) {
			/* Every other set uses all symbols of the alphabet. */
			used = count;
			if ((number & 1) != 0)
				used = 2 + random_below(count - 1);

			make_exact_set(lengths, count, used);
			space = space_of(lengths, count);
			expect(space == CODE_SPACE, "exact random set", count, number);
			build_checked(lengths, count, (int)random_below(2), 0);
			if (number == 0)
				check_full();
			else
				check_sampled();

			/* Removes a few codes, or for some sets many. */
			zeros = 1 + random_below(3);
			if (number % 5 == 4)
				zeros = 1 + random_below(used);

			while (zeros != 0) {
				/* Stops when nothing is left to remove. */
				space = space_of(lengths, count);
				if (space == 0)
					break;

				/* Removes the code of a random symbol that has one. */
				symbol = random_below(count);
				if (lengths[symbol] != 0) {
					lengths[symbol] = 0;
					zeros--;
				}
			}

			build_checked(lengths, count, 0, -1);
			check_never_found();
			build_checked(lengths, count, 1, 0);
			if (number == 0)
				check_full();
			else
				check_sampled();
		}
	}
}

/*
 * Encodes random symbols, feeds the stream to find one bit at a time, and
 * checks that each symbol appears with the last bit of its code.
 */
static void
check_bit_by_bit(
	const unsigned char *lengths,
	unsigned int count)
{
	enum inflate_huffman_result result;
	unsigned int number;
	unsigned int symbol;
	unsigned int length;
	unsigned int bit_index;
	unsigned int bit;
	unsigned int reservoir_fill;
	unsigned int found;
	unsigned int code_length;
	uint32_t reservoir;

	build_checked(lengths, count, 1, 0);

	/* Sends 4000 symbols through one holding word. */
	reservoir = 0;
	reservoir_fill = 0;
	for (number = 0; number < 4000; number++) {
		/* Picks a symbol that has a code. */
		do {
			symbol = random_below(count);
		} while (lengths[symbol] == 0);

		length = lengths[symbol];

		/* A code enters the stream from its most significant bit. */
		for (bit_index = 0; bit_index < length; bit_index++) {
			bit = reference.code[symbol] >> (length - 1 - bit_index) & 1;
			reservoir |= (uint32_t)bit << reservoir_fill;
			reservoir_fill++;

			found = UNWRITTEN;
			code_length = UNWRITTEN;
			result = inflate_huffman_find(&guarded.table, reservoir, reservoir_fill, &found, &code_length);

			if (bit_index + 1 < length) {
				expect(result == INFLATE_HUFFMAN_SHORT, "short before the last bit", symbol, bit_index);
				continue;
			}

			expect(result == INFLATE_HUFFMAN_FOUND, "found at the last bit", symbol, result);
			expect(found == symbol, "decoded symbol", symbol, found);
			expect(code_length == length, "decoded length", symbol, code_length);
		}

		/* Consumes the code. */
		reservoir >>= length;
		reservoir_fill -= length;
		expect(reservoir == 0 && reservoir_fill == 0, "nothing left over", reservoir, reservoir_fill);
	}
}

/* Streams of symbols decoded as the bits arrive. */
static void
test_bit_by_bit(
	void)
{
	static const unsigned char four[4] = { 2, 1, 3, 3 };
	static const unsigned int exact[16] = { 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 231, 49, 1, 1, 1, 2 };
	static const unsigned int incomplete[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 281, 1, 1, 1, 1, 3 };
	unsigned char lengths[288];
	unsigned int symbol;
	unsigned int round;

	check_bit_by_bit(four, 4);

	make_fixed_literals(lengths);
	check_bit_by_bit(lengths, 288);

	/* The chain of lengths up to 15. */
	for (symbol = 0; symbol < 14; symbol++)
		lengths[symbol] = (unsigned char)(symbol + 1);
	lengths[14] = 15;
	lengths[15] = 15;
	check_bit_by_bit(lengths, 16);

	fill_counts(lengths, exact);
	shuffle(lengths, 288);
	check_bit_by_bit(lengths, 288);

	fill_counts(lengths, incomplete);
	shuffle(lengths, 288);
	check_bit_by_bit(lengths, 288);

	/* A few random sets. */
	for (round = 0; round < 20; round++) {
		make_exact_set(lengths, 286, 286);
		check_bit_by_bit(lengths, 286);
	}
}

/* Lengths above 15 and too many symbols. */
static void
test_bad_arguments(
	void)
{
	static const unsigned char good[2] = { 1, 1 };
	unsigned char lengths[289];
	int allow_unused;

	/* The permission for left-over codes changes none of these refusals. */
	for (allow_unused = 0; allow_unused <= 1; allow_unused++) {
		/* A length of 16 after good ones. */
		memset(lengths, 0, sizeof(lengths));
		lengths[0] = 1;
		lengths[1] = 1;
		lengths[2] = 16;
		build_checked(good, 2, 0, 0);
		build_checked(lengths, 3, allow_unused, -1);
		check_never_found();

		/* A length of 255 in the first and in the last place. */
		lengths[2] = 0;
		lengths[0] = 255;
		build_checked(good, 2, 0, 0);
		build_checked(lengths, 30, allow_unused, -1);
		check_never_found();

		lengths[0] = 1;
		lengths[287] = 255;
		build_checked(good, 2, 0, 0);
		build_checked(lengths, 288, allow_unused, -1);
		check_never_found();

		/* 289 symbols, all unused and then with a good code. */
		memset(lengths, 0, sizeof(lengths));
		build_checked(good, 2, 0, 0);
		build_checked(lengths, 289, allow_unused, -1);
		check_never_found();

		lengths[0] = 1;
		lengths[288] = 1;
		build_checked(good, 2, 0, 0);
		build_checked(lengths, 289, allow_unused, -1);
		check_never_found();
	}
}

/* One table built again and again: nothing of an earlier set may show. */
static void
test_reuse(
	void)
{
	static const unsigned int incomplete[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 281, 1, 1, 1, 1, 3 };
	static const unsigned char four[4] = { 2, 1, 3, 3 };
	static const unsigned char too_many[3] = { 1, 1, 1 };
	static const unsigned char single[2] = { 0, 12 };
	static const unsigned char too_long[2] = { 1, 16 };
	static const unsigned char unused[4] = { 0, 0, 0, 0 };
	unsigned char large[288];

	fill_counts(large, incomplete);

	/* A small set after a large one. */
	build_checked(large, 288, 1, 0);
	build_checked(four, 4, 0, 0);
	check_full();

	/* A single long code after a large one. */
	build_checked(large, 288, 1, 0);
	build_checked(single, 2, 1, 0);
	check_full();

	/* No code after a large one. */
	build_checked(large, 288, 1, 0);
	build_checked(unused, 4, 1, 0);
	check_full();

	/* Refused sets after a large one. */
	build_checked(large, 288, 1, 0);
	build_checked(too_many, 3, 1, -1);
	check_never_found();

	build_checked(large, 288, 1, 0);
	build_checked(too_long, 2, 1, -1);
	check_never_found();

	/* A large set after a small one. */
	build_checked(four, 4, 0, 0);
	build_checked(large, 288, 1, 0);
	check_full();
}
