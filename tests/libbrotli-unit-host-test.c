/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests of the static functions of libbrotli's decoder: the source file is
 * included so that they can be called directly, and so that an allocation can
 * be made to fail.  Without an argument every test runs; the other forms
 * (batch, tables, maps, alloc) serve tests/libbrotli-streams-host-test.py.
 * tests/libbrotli-host-test.sh builds and runs both.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *unit_malloc(size_t size);
static void unit_free(void *pointer);

/* The blocks handed out and not yet given back, to see that nothing is left behind. */
static size_t unit_live;

/* The number of allocations that succeed before one fails; negative means that none fails. */
static long unit_allowed = -1;

/* The number of failed checks. */
static int unit_failures;

/*
 * Allocates for the decoder under test, failing when the test asked for it.
 */
static void *
unit_malloc(
	size_t size)
{
	void *pointer;

	/* Fails the allocation the test chose. */
	if (unit_allowed == 0)
		return NULL;
	if (unit_allowed > 0)
		unit_allowed--;

	/* Takes the block and counts it. */
	pointer = malloc(size);
	if (pointer != NULL)
		unit_live++;

	/* Succeeded: the block, or NULL. */
	return pointer;
}

/*
 * Frees a block of the decoder under test and counts it.
 */
static void
unit_free(
	void *pointer)
{
	/* A NULL pointer was never counted. */
	if (pointer != NULL)
		unit_live--;
	free(pointer);
}

#define malloc unit_malloc
#define free unit_free
#include "../userland/desktop/libbrotli/brotli.c"
#undef malloc
#undef free

/* The most bytes of the bit writer the tests build streams with. */
#define UNIT_STREAM_MAX		4096U

/* The repeat codes and lengths of a complex code are written as these; EXTRA holds the extra bits of 16 and 17. */
#define UNIT_OP(symbol, extra)	(((unsigned)(extra) << 8) | (unsigned)(symbol))

/* A stream of bits being written, least significant bit of each byte first. */
struct unit_writer {
	unsigned char bytes[UNIT_STREAM_MAX];
	size_t count;
};

/* The order in which RFC 7932 section 3.5 writes the lengths of the code length codes. */
static const unsigned char unit_order[18] = {
	1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15
};

/* The state of the pseudo-random numbers, seeded with a fixed value so that a failure repeats. */
static uint64_t unit_seed = 0x123456789abcdef1ULL;

static void unit_check(int good, const char *what, unsigned long detail);
static uint32_t unit_random(uint32_t limit);
static unsigned unit_bit_reverse(unsigned value);
static void unit_reference(const unsigned char *lengths, unsigned alphabet, unsigned *codes);
static void unit_build(struct brotli_code *code, const unsigned char *lengths, unsigned alphabet, uint16_t **table);
static void unit_verify(const unsigned char *lengths, unsigned alphabet);
static void unit_test_examples(void);
static void unit_test_random_codes(void);
static void unit_test_edge_codes(void);
static void unit_test_refused_codes(void);
static void unit_test_single_code(void);
static void unit_test_input_end(void);
static void unit_test_adding_order(void);
static void unit_test_code_order(void);
static void unit_test_depth_code(void);
static void unit_put(struct unit_writer *writer, unsigned count, uint32_t value);
static struct brotli_state *unit_state(void);
static int unit_complex(unsigned skipped, const unsigned char *depths, const unsigned *ops, unsigned op_count, unsigned alphabet, unsigned char *lengths, size_t *written, size_t *consumed);
static void unit_expect(const char *what, unsigned skipped, const unsigned char *depths, const unsigned *ops, unsigned op_count, unsigned alphabet, const unsigned char *expected);
static void unit_refuse(const char *what, unsigned skipped, const unsigned char *depths, const unsigned *ops, unsigned op_count, unsigned alphabet);
static void unit_depths(unsigned char *depths, const unsigned *ops, unsigned op_count);
static void unit_test_complex_skipped(void);
static void unit_test_complex_single(void);
static void unit_test_complex_repeats(void);
static void unit_test_complex_limits(void);
static int unit_map(unsigned trees, unsigned runs, const unsigned *symbols, unsigned count, const unsigned *items, unsigned item_count, unsigned recency, size_t size, unsigned char *map, size_t *written, size_t *consumed);
static void unit_model_recency(unsigned char *map, size_t size, unsigned trees);
static void unit_test_recency(void);
static void unit_test_maps(void);
static void unit_capital(const char *word, size_t length, int every, const char *expected);
static void unit_test_capitalize(void);
static int unit_tables(void);
static int unit_alloc(size_t out_size);
static uint32_t unit_get(void);
static void unit_send(uint32_t value);
static int unit_maps_from_input(void);
static int unit_batch(void);

/*
 * Counts a failed check and says which it was.
 */
static void
unit_check(
	int good,
	const char *what,
	unsigned long detail)
{
	/* Reports only what went wrong. */
	if (good == 0) {
		unit_failures++;

		/* Keeps the list of failures short. */
		if (unit_failures <= 20)
			fprintf(stderr, "FAIL: %s (%lu)\n", what, detail);
	}
}

/*
 * Gives a pseudo-random number below limit.
 */
static uint32_t
unit_random(
	uint32_t limit)
{
	/* A xorshift step. */
	unit_seed ^= unit_seed << 13;
	unit_seed ^= unit_seed >> 7;
	unit_seed ^= unit_seed << 17;

	/* Succeeded: a number below the limit. */
	return (uint32_t)(unit_seed >> 16) % limit;
}

/*
 * Reverses 15 bits one at a time, the definition brotli_code_order must meet.
 */
static unsigned
unit_bit_reverse(
	unsigned value)
{
	unsigned bit;
	unsigned reversed;

	/* Moves bit k to bit 14 - k. */
	reversed = 0;
	for (bit = 0; bit < 15U; bit++) {
		/* Moves a set bit to its mirrored place. */
		if ((value & (1U << bit)) != 0)
			reversed |= 1U << (14U - bit);
	}

	/* Succeeded: the reversed bits. */
	return reversed;
}

/*
 * Numbers the codes of a set of lengths the straightforward way: the symbols
 * ordered by length and then by value get consecutive numbers, shifted as the
 * length grows.
 */
static void
unit_reference(
	const unsigned char *lengths,
	unsigned alphabet,
	unsigned *codes)
{
	unsigned length;
	unsigned symbol;
	unsigned next;

	/* Takes the lengths in rising order, and the symbols of each in rising order. */
	next = 0;
	for (length = 1; length <= 15U; length++) {
		next <<= 1;

		/* Numbers every symbol that has this length. */
		for (symbol = 0; symbol < alphabet; symbol++) {
			if (lengths[symbol] == length) {
				codes[symbol] = next;
				next++;
			}
		}
	}
}

/*
 * Builds a code into a table of exactly the room the decoder reserves, and
 * checks that the whole of what the code says it used was written.  The
 * caller frees the table.
 */
static void
unit_build(
	struct brotli_code *code,
	const unsigned char *lengths,
	unsigned alphabet,
	uint16_t **table)
{
	struct brotli_lengths gathered;
	unsigned symbol;
	unsigned room;
	unsigned at;
	int error;

	/* Gathers the lengths. */
	brotli_lengths_begin(&gathered);
	for (symbol = 0; symbol < alphabet; symbol++) {
		/* Adds every symbol the code has. */
		if (lengths[symbol] != 0)
			brotli_lengths_add(&gathered, symbol, lengths[symbol]);
	}

	/* Builds into a table filled with a value no entry can have. */
	room = BROTLI_TABLE_ROOM(alphabet);
	*table = malloc(room * sizeof(**table));
	for (at = 0; at < room; at++)
		(*table)[at] = 0xffffU;
	error = brotli_code_build(code, &gathered, *table);
	unit_check(error == 0, "build", alphabet);

	/* The used part is within the room and has no entry left over. */
	unit_check(code->size <= room, "size within room", code->size);
	for (at = 0; at < code->size && at < room; at++)
		unit_check((*table)[at] != 0xffffU, "entry written", at);
}

/*
 * Reads every symbol of a code, after its code put all zeros, all ones and
 * random bits, and checks the symbol and the bits used.
 */
static void
unit_verify(
	const unsigned char *lengths,
	unsigned alphabet)
{
	struct brotli_code code;
	struct brotli_bits bits;
	unsigned codes[BROTLI_ALPHABET_MAX];
	unsigned char buffer[4];
	uint16_t *table;
	uint32_t word;
	uint32_t padding;
	unsigned symbol;
	unsigned length;
	unsigned i;
	unsigned kind;
	int read;

	/* Builds both the reference numbering and the code under test. */
	unit_reference(lengths, alphabet, codes);
	unit_build(&code, lengths, alphabet, &table);

	/* Reads each symbol of the code back. */
	for (symbol = 0; symbol < alphabet; symbol++) {
		length = lengths[symbol];

		/* A symbol without a length has no code. */
		if (length == 0)
			continue;

		/* Puts zeros, ones and random bits after the code in turn. */
		for (kind = 0; kind < 3U; kind++) {
			/* The code goes first, its most significant bit in the lowest place. */
			word = 0;
			for (i = 0; i < length; i++)
				word |= (uint32_t)((codes[symbol] >> (length - 1U - i)) & 1U) << i;

			/* The bits after it are zeros, ones or random. */
			padding = 0;
			if (kind == 1U)
				padding = 0xffffffffU;
			if (kind == 2U)
				padding = unit_random(0xffffffffU);
			word |= padding << length;

			/* Reads and checks. */
			for (i = 0; i < 4U; i++)
				buffer[i] = (unsigned char)(word >> (8U * i));
			brotli_bits_init(&bits, buffer, sizeof(buffer));
			read = brotli_read_symbol(&bits, &code);
			unit_check(read == (int)symbol, "symbol read", symbol);
			unit_check(brotli_bits_consumed(&bits) == length, "bits used", symbol);
			unit_check(bits.overrun == 0, "no overrun", symbol);
		}
	}

	free(table);
}

/*
 * The two codes written out in RFC 7932 section 3.2.
 */
static void
unit_test_examples(void)
{
	static const unsigned char eight[8] = { 3, 3, 3, 3, 3, 2, 4, 4 };
	static const unsigned char four[4] = { 2, 1, 3, 3 };
	static const unsigned eight_codes[8] = { 2, 3, 4, 5, 6, 0, 14, 15 };
	static const unsigned four_codes[4] = { 2, 0, 6, 7 };
	unsigned codes[8];
	unsigned i;

	/* The reference numbering agrees with the RFC's tables: 010..110, 00, 1110, 1111 and 10, 0, 110, 111. */
	unit_reference(eight, 8, codes);
	for (i = 0; i < 8U; i++)
		unit_check(codes[i] == eight_codes[i], "example of eight", i);
	unit_reference(four, 4, codes);
	for (i = 0; i < 4U; i++)
		unit_check(codes[i] == four_codes[i], "example of four", i);

	unit_verify(eight, 8);
	unit_verify(four, 4);
}

/*
 * Two thousand random complete codes, over the alphabets the format has and
 * with every longest length.
 */
static void
unit_test_random_codes(void)
{
	static const unsigned alphabets[8] = { 2, 3, 18, 26, 258, 272, 520, 704 };
	unsigned char lengths[BROTLI_ALPHABET_MAX];
	unsigned char depth[BROTLI_ALPHABET_MAX];
	unsigned order[BROTLI_ALPHABET_MAX];
	unsigned alphabet;
	unsigned longest;
	unsigned used;
	unsigned leaves;
	unsigned chosen;
	unsigned pick;
	unsigned i;
	unsigned swap;
	unsigned round;
	unsigned toss;
	int deep;

	/* Makes and checks one code each round. */
	for (round = 0; round < 2000U; round++) {
		/* Chooses the alphabet, the longest length and the number of symbols. */
		alphabet = alphabets[unit_random(8)];
		longest = 1U + unit_random(15);
		used = alphabet;
		if (longest < 10U && used > (1U << longest))
			used = 1U << longest;
		used = 2U + unit_random(used - 1U);

		/* Splits one leaf of a tree until there are as many leaves as symbols; half the rounds grow deep trees. */
		depth[0] = 0;
		leaves = 1;
		deep = (int)unit_random(2);
		while (leaves < used) {
			chosen = leaves;
			toss = unit_random(2);

			/* A deep round splits the deepest leaf half of the time. */
			if (deep != 0 && toss == 0) {
				/* Finds the deepest leaf that may still be split. */
				for (i = 0; i < leaves; i++) {
					if (depth[i] < longest && (chosen == leaves || depth[i] > depth[chosen]))
						chosen = i;
				}
			}

			/* Takes any leaf that may still be split. */
			while (chosen == leaves) {
				pick = unit_random(leaves);
				if (depth[pick] < longest)
					chosen = pick;
			}
			depth[chosen]++;
			depth[leaves] = depth[chosen];
			leaves++;
		}

		/* Gives the leaves to distinct random symbols. */
		for (i = 0; i < alphabet; i++) {
			order[i] = i;
			lengths[i] = 0;
		}

		/* Puts each depth on a different symbol. */
		for (i = 0; i < used; i++) {
			pick = i + unit_random(alphabet - i);
			swap = order[i];
			order[i] = order[pick];
			order[pick] = swap;
			lengths[order[i]] = depth[i];
		}

		unit_verify(lengths, alphabet);
	}
}

/*
 * The codes at the edges: the shortest, the longest, and lengths around the
 * root bits of the table.
 */
static void
unit_test_edge_codes(void)
{
	unsigned char lengths[BROTLI_ALPHABET_MAX];
	unsigned i;

	/* Two codes of one bit. */
	lengths[0] = 1;
	lengths[1] = 1;
	unit_verify(lengths, 2);

	/* Lengths 1 to 15 with the last twice: 16 symbols. */
	for (i = 0; i < 14U; i++)
		lengths[i] = (unsigned char)(i + 1U);
	lengths[14] = 15;
	lengths[15] = 15;
	unit_verify(lengths, 16);

	/* 511 codes of 9 bits and two of 10. */
	for (i = 0; i < 511U; i++)
		lengths[i] = 9;
	lengths[511] = 10;
	lengths[512] = 10;
	unit_verify(lengths, 513);

	/* All 704 symbols with 9 or 10 bits: 320 and 384. */
	for (i = 0; i < 704U; i++) {
		lengths[i] = 10;
		if (i < 320U)
			lengths[i] = 9;
	}
	unit_verify(lengths, 704);

	/* The longest exactly 9, and exactly 10, among shorter ones. */
	for (i = 0; i < 9U; i++)
		lengths[i] = (unsigned char)(i + 1U);
	lengths[9] = 9;
	unit_verify(lengths, 10);
	for (i = 0; i < 10U; i++)
		lengths[i] = (unsigned char)(i + 1U);
	lengths[10] = 10;
	unit_verify(lengths, 11);
}

/*
 * Lengths that do not fill the code space exactly are refused.
 */
static void
unit_test_refused_codes(void)
{
	struct brotli_lengths gathered;
	struct brotli_code code;
	uint16_t table[BROTLI_TABLE_ROOM(8U)];
	int error;

	/* No symbol. */
	brotli_lengths_begin(&gathered);
	error = brotli_code_build(&code, &gathered, table);
	unit_check(error == EINVAL, "no symbol", 0);

	/* One symbol with one bit. */
	brotli_lengths_add(&gathered, 0, 1);
	error = brotli_code_build(&code, &gathered, table);
	unit_check(error == EINVAL, "one symbol", 0);

	/* Less than the space. */
	brotli_lengths_add(&gathered, 1, 2);
	error = brotli_code_build(&code, &gathered, table);
	unit_check(error == EINVAL, "under", 0);

	/* More than the space. */
	brotli_lengths_add(&gathered, 2, 2);
	brotli_lengths_add(&gathered, 3, 2);
	error = brotli_code_build(&code, &gathered, table);
	unit_check(error == EINVAL, "over", 0);
}

/*
 * The code of one symbol reads it from no input at all, any number of times.
 */
static void
unit_test_single_code(void)
{
	struct brotli_code code;
	struct brotli_bits bits;
	uint16_t table[1];
	unsigned i;
	int read;

	brotli_code_single(&code, 703, table);
	brotli_bits_init(&bits, (const unsigned char *)"", 0);

	/* Reads the symbol many times from no input. */
	for (i = 0; i < 100U; i++) {
		read = brotli_read_symbol(&bits, &code);
		unit_check(read == 703, "single symbol", i);
	}
	unit_check(bits.overrun == 0, "single overrun", 0);
	unit_check(brotli_bits_consumed(&bits) == 0, "single bits", 0);
}

/*
 * A code whose last bytes are missing, and one that exactly fits.
 */
static void
unit_test_input_end(void)
{
	unsigned char lengths[16];
	unsigned char byte;
	unsigned char two[2];
	struct brotli_code code;
	struct brotli_bits bits;
	uint16_t *table;
	unsigned i;
	int read;

	/* Gives the symbols lengths 1 to 14, and two 15. */
	for (i = 0; i < 14U; i++)
		lengths[i] = (unsigned char)(i + 1U);
	lengths[14] = 15;
	lengths[15] = 15;
	unit_build(&code, lengths, 16, &table);

	/* Fifteen ones are the last 15-bit code, which one byte does not hold. */
	byte = 0xff;
	brotli_bits_init(&bits, &byte, 1);
	read = brotli_read_symbol(&bits, &code);
	unit_check(read == -1, "cut code", 0);
	unit_check(bits.overrun != 0, "cut overrun", 0);

	/* Seven ones and a zero are symbol 7 (8 bits), which one byte holds exactly. */
	byte = 0x7f;
	brotli_bits_init(&bits, &byte, 1);
	read = brotli_read_symbol(&bits, &code);
	unit_check(read == 7, "exact code", 0);
	unit_check(bits.overrun == 0, "exact overrun", 0);

	/* The longest code in the two bytes it needs. */
	two[0] = 0xff;
	two[1] = 0x7f;
	brotli_bits_init(&bits, two, 2);
	read = brotli_read_symbol(&bits, &code);
	unit_check(read == 15, "longest code", 0);

	free(table);
}

/*
 * The table does not depend on the order the symbols were added in.
 */
static void
unit_test_adding_order(void)
{
	struct brotli_lengths gathered;
	struct brotli_code code;
	struct brotli_code sorted;
	unsigned char lengths[18];
	unsigned order[18];
	uint16_t *expected;
	uint16_t *table;
	unsigned round;
	unsigned i;
	unsigned pick;
	unsigned swap;
	int error;

	/* 2 of length 3, 8 of length 4 and 8 of length 5 fill the space; all 18 symbols have one. */
	for (i = 0; i < 18U; i++) {
		lengths[i] = 5;
		if (i < 10U)
			lengths[i] = 4;
		if (i < 2U)
			lengths[i] = 3;
	}
	unit_build(&sorted, lengths, 18, &expected);

	/* Adds the same lengths in a new random order each round. */
	for (round = 0; round < 500U; round++) {
		/* Starts from the symbols in order. */
		for (i = 0; i < 18U; i++)
			order[i] = i;

		/* Shuffles them. */
		for (i = 0; i < 18U; i++) {
			pick = i + unit_random(18U - i);
			swap = order[i];
			order[i] = order[pick];
			order[pick] = swap;
		}

		brotli_lengths_begin(&gathered);

		/* Adds the symbols in the shuffled order. */
		for (i = 0; i < 18U; i++)
			brotli_lengths_add(&gathered, order[i], lengths[order[i]]);
		table = malloc(BROTLI_TABLE_ROOM(18U) * sizeof(*table));
		error = brotli_code_build(&code, &gathered, table);
		unit_check(error == 0 && code.size == sorted.size, "order size", round);
		unit_check(memcmp(table, expected, sorted.size * sizeof(*table)) == 0, "order table", round);
		free(table);
	}

	free(expected);
}

/*
 * brotli_code_order reverses 15 bits, for every value.
 */
static void
unit_test_code_order(void)
{
	unsigned value;

	/* Compares every value with the definition. */
	for (value = 0; value < 32768U; value++)
		unit_check(brotli_code_order(value) == unit_bit_reverse(value), "order", value);
}

/*
 * The code of the code length codes reads the bit patterns of RFC 7932
 * section 3.5, which are written right to left.
 */
static void
unit_test_depth_code(void)
{
	static const char *const patterns[6] = { "00", "0111", "011", "10", "01", "1111" };
	struct brotli_lengths gathered;
	struct brotli_code code;
	struct brotli_bits bits;
	uint16_t table[BROTLI_DEPTH_ROOM];
	unsigned char byte;
	unsigned symbol;
	unsigned length;
	unsigned i;
	int error;
	int read;

	brotli_lengths_begin(&gathered);

	/* Gathers the fixed lengths. */
	for (symbol = 0; symbol < BROTLI_DEPTH_ALPHABET; symbol++)
		brotli_lengths_add(&gathered, symbol, brotli_depth_lengths[symbol]);
	error = brotli_code_build(&code, &gathered, table);
	unit_check(error == 0, "depth build", 0);
	unit_check(code.size <= BROTLI_DEPTH_ROOM, "depth room", code.size);

	/* Reads each of the six patterns. */
	for (symbol = 0; symbol < 6U; symbol++) {
		/* The rightmost character of a pattern is the first bit of the stream. */
		length = (unsigned)strlen(patterns[symbol]);
		byte = 0;
		for (i = 0; i < length; i++) {
			if (patterns[symbol][length - 1U - i] == '1')
				byte |= (unsigned char)(1U << i);
		}
		brotli_bits_init(&bits, &byte, 1);
		read = brotli_read_symbol(&bits, &code);
		unit_check(read == (int)symbol, "depth symbol", symbol);
		unit_check(brotli_bits_consumed(&bits) == length, "depth bits", symbol);
	}
}

/*
 * Appends the low count bits of value to a stream.
 */
static void
unit_put(
	struct unit_writer *writer,
	unsigned count,
	uint32_t value)
{
	unsigned i;

	/* Sets one bit at a time. */
	for (i = 0; i < count; i++) {
		if (((value >> i) & 1U) != 0)
			writer->bytes[writer->count >> 3] |= (unsigned char)(1U << (writer->count & 7U));
		writer->count++;
	}
}

/*
 * Gets a decoder state with the depth code built, as brotli_decode does.
 */
static struct brotli_state *
unit_state(void)
{
	struct brotli_state *state;
	unsigned symbol;
	int error;

	state = malloc(sizeof(*state));
	memset(state, 0, sizeof(*state));
	brotli_lengths_begin(&state->lengths);

	/* Gathers the fixed lengths. */
	for (symbol = 0; symbol < BROTLI_DEPTH_ALPHABET; symbol++)
		brotli_lengths_add(&state->lengths, symbol, brotli_depth_lengths[symbol]);
	error = brotli_code_build(&state->depth_code, &state->lengths, state->depth_table);
	unit_check(error == 0, "depth code", 0);
	return state;
}

/*
 * Gives the code length symbols that ops use lengths that make a complete
 * code: a balanced one, or length 1 for a single symbol.
 */
static void
unit_depths(
	unsigned char *depths,
	const unsigned *ops,
	unsigned op_count)
{
	unsigned char used[18];
	unsigned symbol;
	unsigned count;
	unsigned deep;
	unsigned shallow;
	unsigned seen;
	unsigned i;

	memset(used, 0, sizeof(used));
	memset(depths, 0, 18);

	/* Marks the symbols that appear. */
	for (i = 0; i < op_count; i++)
		used[ops[i] & 0xffU] = 1;
	count = 0;

	/* Counts them. */
	for (symbol = 0; symbol < 18U; symbol++)
		count += used[symbol];

	/* A single symbol, or none, needs no balancing. */
	if (count < 2U) {
		/* Counts the symbols that have a length. */
		for (symbol = 0; symbol < 18U; symbol++)
			depths[symbol] = used[symbol];
		return;
	}
	deep = 0;

	/* Finds the longer of the two lengths. */
	while ((1U << deep) < count)
		deep++;
	shallow = (1U << deep) - count;
	seen = 0;

	/* Gives the shorter length to the first symbols. */
	for (symbol = 0; symbol < 18U; symbol++) {
		if (used[symbol] == 0)
			continue;
		depths[symbol] = (unsigned char)(seen < shallow ? deep - 1U : deep);
		seen++;
	}
}

/*
 * Writes a complex code with the given code length depths and code length
 * symbols, and reads it with the decoder.  lengths receives the length of
 * every symbol of the alphabet, written the bits the code took as written and
 * consumed the bits the decoder used.  Returns what the decoder returned.
 */
static int
unit_complex(
	unsigned skipped,
	const unsigned char *depths,
	const unsigned *ops,
	unsigned op_count,
	unsigned alphabet,
	unsigned char *lengths,
	size_t *written,
	size_t *consumed)
{
	static const unsigned pattern_bits[6] = { 2, 4, 3, 2, 2, 4 };
	static const unsigned pattern_value[6] = { 0, 7, 3, 2, 1, 15 };
	static struct unit_writer writer;
	struct brotli_state *state;
	struct brotli_code code;
	unsigned cl_codes[18];
	unsigned char depth_copy[18];
	uint16_t table[BROTLI_TABLE_ROOM(BROTLI_ALPHABET_MAX)];
	unsigned space;
	unsigned used;
	unsigned symbol;
	unsigned length;
	unsigned i;
	unsigned j;
	int error;

	/* Writes the lengths of the code length codes until they fill the space. */
	memset(&writer, 0, sizeof(writer));
	space = 0;
	for (i = skipped; i < 18U; i++) {
		length = depths[unit_order[i]];
		unit_put(&writer, pattern_bits[length], pattern_value[length]);

		/* Counts the space the length takes. */
		if (length != 0)
			space += 32U >> length;
		if (space >= 32U)
			break;
	}

	/* Writes the code length symbols; a single one takes no bits. */
	memcpy(depth_copy, depths, 18);
	unit_reference(depth_copy, 18, cl_codes);
	used = 0;
	for (symbol = 0; symbol < 18U; symbol++) {
		if (depths[symbol] != 0)
			used++;
	}

	/* Writes each symbol and its extra bits. */
	for (i = 0; i < op_count; i++) {
		symbol = ops[i] & 0xffU;
		if (used > 1U) {
			/* Writes the code of the symbol, most significant bit first. */
			for (j = 0; j < depths[symbol]; j++)
				unit_put(&writer, 1, cl_codes[symbol] >> (depths[symbol] - 1U - j));
		}
		if (symbol == 16U)
			unit_put(&writer, 2, ops[i] >> 8);
		if (symbol == 17U)
			unit_put(&writer, 3, ops[i] >> 8);
	}
	*written = writer.count;

	/* Reads the code, past the selector, from the bytes the writer made. */
	state = unit_state();
	brotli_bits_init(&state->bits, writer.bytes, (writer.count + 7U) >> 3);
	error = brotli_read_complex_code(state, skipped, &code, alphabet, table);
	*consumed = brotli_bits_consumed(&state->bits);

	/* Takes the lengths gathered from the lists. */
	memset(lengths, 0, alphabet);
	if (error == 0) {
		/* Walks the list of every length. */
		for (length = 1; length <= BROTLI_CODE_LENGTH_MAX; length++) {
			/* Takes each symbol of the length. */
			for (symbol = state->lengths.highest[length]; symbol != BROTLI_NO_SYMBOL; symbol = state->lengths.below[symbol])
				lengths[symbol] = (unsigned char)length;
		}
	}
	free(state);
	return error;
}

/*
 * Checks that a complex code reads as the expected lengths, to the last bit.
 */
static void
unit_expect(
	const char *what,
	unsigned skipped,
	const unsigned char *depths,
	const unsigned *ops,
	unsigned op_count,
	unsigned alphabet,
	const unsigned char *expected)
{
	unsigned char lengths[BROTLI_ALPHABET_MAX];
	size_t written;
	size_t consumed;
	int error;

	error = unit_complex(skipped, depths, ops, op_count, alphabet, lengths, &written, &consumed);
	unit_check(error == 0, what, (unsigned long)error);
	unit_check(memcmp(lengths, expected, alphabet) == 0, what, 1);
	unit_check(consumed == written, what, 2);
}

/*
 * Checks that a complex code is refused.
 */
static void
unit_refuse(
	const char *what,
	unsigned skipped,
	const unsigned char *depths,
	const unsigned *ops,
	unsigned op_count,
	unsigned alphabet)
{
	unsigned char lengths[BROTLI_ALPHABET_MAX];
	size_t written;
	size_t consumed;
	int error;

	error = unit_complex(skipped, depths, ops, op_count, alphabet, lengths, &written, &consumed);
	unit_check(error == EINVAL, what, (unsigned long)error);
}

/*
 * The lengths of the code length codes may start at the 1st, 3rd or 4th
 * symbol of the order.
 */
static void
unit_test_complex_skipped(void)
{
	static const unsigned ops[4] = { 2, 2, 2, 2 };
	static const unsigned three[8] = { 3, 3, 3, 3, 3, 3, 3, 3 };
	static const unsigned four[16] = { 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4 };
	static const unsigned char expected[4] = { 2, 2, 2, 2 };
	static const unsigned char eight[8] = { 3, 3, 3, 3, 3, 3, 3, 3 };
	static const unsigned char sixteen[16] = { 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4 };
	unsigned char depths[18];

	/* Symbol 2 and symbol 1 are in the first places. */
	unit_depths(depths, ops, 4);
	unit_expect("skip 0", 0, depths, ops, 4, 4, expected);

	/* Symbols 1 and 2 are skipped when their lengths are 0: only symbol 3 is used here. */
	unit_depths(depths, three, 8);
	unit_expect("skip 2", 2, depths, three, 8, 8, eight);

	/* With 3 skipped, symbol 4 comes first and has a length. */
	unit_depths(depths, four, 16);
	unit_expect("skip 3", 3, depths, four, 16, 16, sixteen);
}

/*
 * A code length code of one symbol, which reads no bits.
 */
static void
unit_test_complex_single(void)
{
	unsigned char depths[18];
	unsigned char eights[256];
	unsigned sixteen[4] = { UNIT_OP(16, 2), UNIT_OP(16, 2), UNIT_OP(16, 2), UNIT_OP(16, 1) };
	unsigned eight[256];
	unsigned none[1] = { 0 };
	unsigned seventeen[1] = { UNIT_OP(17, 0) };
	unsigned i;

	memset(eights, 8, sizeof(eights));

	/* The RFC's example: only 16, so every literal gets 8. */
	memset(depths, 0, sizeof(depths));
	depths[16] = 3;
	unit_expect("only 16", 0, depths, sixteen, 4, 256, eights);

	/* Only 8: 256 lengths without a bit. */
	memset(depths, 0, sizeof(depths));
	depths[8] = 2;
	for (i = 0; i < 256U; i++)
		eight[i] = 8;
	unit_expect("only 8", 0, depths, eight, 256, 256, eights);

	/* Only 0 gives no symbol, and only 17 runs past the alphabet or out of input. */
	memset(depths, 0, sizeof(depths));
	depths[0] = 2;
	unit_refuse("only 0", 0, depths, none, 1, 256);
	memset(depths, 0, sizeof(depths));
	depths[17] = 2;
	unit_refuse("only 17", 0, depths, seventeen, 1, 256);
}

/*
 * The repeat counts of 16 and 17.
 */
static void
unit_test_complex_repeats(void)
{
	unsigned char depths[18];
	unsigned char expected[BROTLI_ALPHABET_MAX];
	unsigned ops[16];
	unsigned i;

	/* The RFC's example: 7, 16 (+11), 16 (+10) is 22 sevens; lengths 1, 2, 4 and 6 fill the space. */
	ops[0] = 7;
	ops[1] = UNIT_OP(16, 3);
	ops[2] = UNIT_OP(16, 2);
	ops[3] = 1;
	ops[4] = 2;
	ops[5] = 4;
	ops[6] = 6;
	memset(expected, 0, sizeof(expected));
	for (i = 0; i < 22U; i++)
		expected[i] = 7;
	expected[22] = 1;
	expected[23] = 2;
	expected[24] = 4;
	expected[25] = 6;
	unit_depths(depths, ops, 7);
	unit_expect("rfc repeat", 0, depths, ops, 7, 26, expected);

	/* Three 16 in a row: counts 3, 7 and 23, so 24 sixes; then 1 and 3. */
	ops[0] = 6;
	ops[1] = UNIT_OP(16, 0);
	ops[2] = UNIT_OP(16, 0);
	ops[3] = UNIT_OP(16, 0);
	ops[4] = 1;
	ops[5] = 3;
	memset(expected, 0, sizeof(expected));
	for (i = 0; i < 24U; i++)
		expected[i] = 6;
	expected[24] = 1;
	expected[25] = 3;
	unit_depths(depths, ops, 6);
	unit_expect("three 16", 0, depths, ops, 6, 26, expected);

	/* Three 17 in a row: counts 3, 11 and 75 zeros; then two codes of 1 bit. */
	ops[0] = UNIT_OP(17, 0);
	ops[1] = UNIT_OP(17, 0);
	ops[2] = UNIT_OP(17, 0);
	ops[3] = 1;
	ops[4] = 1;
	memset(expected, 0, sizeof(expected));
	expected[75] = 1;
	expected[76] = 1;
	unit_depths(depths, ops, 5);
	unit_expect("three 17", 0, depths, ops, 5, 256, expected);

	/* 16 and 17 by turns start a new count each time: 3, 16, 17, 16, then 3. */
	ops[0] = 3;
	ops[1] = UNIT_OP(16, 0);
	ops[2] = UNIT_OP(17, 0);
	ops[3] = UNIT_OP(16, 0);
	ops[4] = 3;
	memset(expected, 0, sizeof(expected));
	for (i = 0; i < 4U; i++)
		expected[i] = 3;
	for (i = 7; i < 11U; i++)
		expected[i] = 3;
	unit_depths(depths, ops, 5);
	unit_expect("16 and 17", 0, depths, ops, 5, 11, expected);

	/* A 16 after a 0 copies the nonzero length before it: 4, 0, 16 (3), then 12 more 4. */
	ops[0] = 4;
	ops[1] = 0;
	ops[2] = UNIT_OP(16, 0);
	for (i = 3; i < 15U; i++)
		ops[i] = 4;
	memset(expected, 4, sizeof(expected));
	expected[1] = 0;
	unit_depths(depths, ops, 15);
	unit_expect("16 after 0", 0, depths, ops, 15, 17, expected);

	/* A first 16 repeats 8: 6 eights (16 with 3), then lengths that fill the rest. */
	ops[0] = UNIT_OP(16, 3);
	ops[1] = 1;
	ops[2] = 2;
	ops[3] = 3;
	ops[4] = 4;
	ops[5] = 5;
	ops[6] = 7;
	memset(expected, 0, sizeof(expected));
	for (i = 0; i < 6U; i++)
		expected[i] = 8;
	expected[6] = 1;
	expected[7] = 2;
	expected[8] = 3;
	expected[9] = 4;
	expected[10] = 5;
	expected[11] = 7;
	unit_depths(depths, ops, 7);
	unit_expect("first 16", 0, depths, ops, 7, 26, expected);

	/* A plain length between two 16 starts the count again: 5, 16, 5, 16 are 8 fives; then 1 and 2. */
	ops[0] = 5;
	ops[1] = UNIT_OP(16, 0);
	ops[2] = 5;
	ops[3] = UNIT_OP(16, 0);
	ops[4] = 1;
	ops[5] = 2;
	memset(expected, 0, sizeof(expected));
	for (i = 0; i < 8U; i++)
		expected[i] = 5;
	expected[8] = 1;
	expected[9] = 2;
	unit_depths(depths, ops, 6);
	unit_expect("reset", 0, depths, ops, 6, 26, expected);
}

/*
 * The ends of the alphabet and of the code space.
 */
static void
unit_test_complex_limits(void)
{
	unsigned char depths[18];
	unsigned char expected[8];
	unsigned ops[8];
	unsigned i;

	/* A repeat that ends the alphabet exactly. */
	ops[0] = 2;
	ops[1] = UNIT_OP(16, 0);
	memset(expected, 2, sizeof(expected));
	unit_depths(depths, ops, 2);
	unit_expect("repeat to the end", 0, depths, ops, 2, 4, expected);

	/* One past the end of the alphabet. */
	unit_refuse("repeat past the end", 0, depths, ops, 2, 3);

	/* A 16 that takes more than the code space. */
	ops[0] = 2;
	ops[1] = UNIT_OP(16, 1);
	unit_depths(depths, ops, 2);
	unit_refuse("over the space", 0, depths, ops, 2, 8);

	/* The alphabet ends while the space is not full. */
	for (i = 0; i < 4U; i++)
		ops[i] = 3;
	unit_depths(depths, ops, 4);
	unit_refuse("under the space", 0, depths, ops, 4, 4);

	/* Code length lengths that take more than 32 of the space. */
	memset(depths, 0, sizeof(depths));
	depths[1] = 2;
	depths[2] = 2;
	depths[3] = 2;
	depths[4] = 1;
	unit_refuse("length code over", 0, depths, ops, 1, 8);

	/* All 18 read and the space not full. */
	memset(depths, 0, sizeof(depths));
	depths[1] = 2;
	depths[2] = 3;
	unit_refuse("length code under", 0, depths, ops, 1, 8);

	/* All zero. */
	memset(depths, 0, sizeof(depths));
	unit_refuse("length code empty", 0, depths, ops, 1, 8);
}

/*
 * Writes a context map whose code is a simple one over the given symbols (up
 * to four, each of length 2 when four, or the lengths the format gives for
 * fewer) and reads it.  Each item is a symbol with the run's extra bits above
 * bit 16.
 */
static int
unit_map(
	unsigned trees,
	unsigned runs,
	const unsigned *symbols,
	unsigned count,
	const unsigned *items,
	unsigned item_count,
	unsigned recency,
	size_t size,
	unsigned char *map,
	size_t *written,
	size_t *consumed)
{
	static struct unit_writer writer;
	static const unsigned char two[2] = { 1, 1 };
	static const unsigned char three[3] = { 1, 2, 2 };
	static const unsigned char four[4] = { 2, 2, 2, 2 };
	const unsigned char *shape;
	struct brotli_state *state;
	unsigned char lengths[BROTLI_MAP_ALPHABET_MAX];
	unsigned codes[BROTLI_MAP_ALPHABET_MAX];
	unsigned alphabet;
	unsigned symbol;
	unsigned i;
	unsigned j;
	int error;

	memset(&writer, 0, sizeof(writer));
	memset(lengths, 0, sizeof(lengths));
	alphabet = trees + runs;
	shape = four;
	if (count == 2U)
		shape = two;
	if (count == 3U)
		shape = three;

	/* The runs, then the simple code: selector 1, the count and the symbols. */
	unit_put(&writer, 1, runs != 0);
	if (runs != 0)
		unit_put(&writer, 4, runs - 1U);
	unit_put(&writer, 2, 1);
	unit_put(&writer, 2, count - 1U);
	for (i = 0; i < count; i++) {
		unit_put(&writer, brotli_alphabet_bits(alphabet), symbols[i]);

		/* Notes the length the simple code gives the symbol. */
		if (count > 1U)
			lengths[symbols[i]] = shape[i];
	}

	/* Writes the shape of four symbols. */
	if (count == 4U)
		unit_put(&writer, 1, 0);
	unit_reference(lengths, alphabet, codes);

	/* The items, then the move-to-front bit. */
	for (i = 0; i < item_count; i++) {
		symbol = items[i] & 0xffffU;

		/* Writes the symbol's code. */
		for (j = 0; j < lengths[symbol]; j++)
			unit_put(&writer, 1, codes[symbol] >> (lengths[symbol] - 1U - j));
		if (symbol != 0 && symbol <= runs)
			unit_put(&writer, symbol, items[i] >> 16);
	}
	unit_put(&writer, 1, recency);
	*written = writer.count;

	state = unit_state();
	brotli_bits_init(&state->bits, writer.bytes, (writer.count + 7U) >> 3);
	error = brotli_read_context_map(state, trees, size, map);
	*consumed = brotli_bits_consumed(&state->bits);
	free(state);
	return error;
}

/*
 * The move-to-front inverse the straightforward way, with a list that shifts.
 */
static void
unit_model_recency(
	unsigned char *map,
	size_t size,
	unsigned trees)
{
	unsigned char list[256];
	unsigned char tree;
	unsigned position;
	unsigned k;
	size_t i;

	/* Starts the list in the order of the values. */
	for (k = 0; k < trees; k++)
		list[k] = (unsigned char)k;

	/* Takes each position and brings its tree to the front. */
	for (i = 0; i < size; i++) {
		position = map[i];
		tree = list[position];

		/* Shifts the trees before the position back by one. */
		for (k = position; k > 0; k--)
			list[k] = list[k - 1U];
		list[0] = tree;
		map[i] = tree;
	}
}

/*
 * The linked list of brotli_restore_recency against the shifting one.
 */
static void
unit_test_recency(void)
{
	static unsigned char map[16384];
	static unsigned char expected[16384];
	unsigned trees;
	unsigned round;
	size_t size;
	size_t i;

	/* Compares on a new random map each round. */
	for (round = 0; round < 600U; round++) {
		trees = 2U + unit_random(255);

		/* The first rounds use the smallest and the largest numbers of trees. */
		if (round < 4U)
			trees = round < 2U ? 2U : 256U;
		size = 1U + unit_random(16384);

		/* Fills the map with positions, mostly small ones. */
		for (i = 0; i < size; i++) {
			map[i] = (unsigned char)unit_random(unit_random(4) == 0 ? trees : (trees < 3U ? trees : 3U));
			expected[i] = map[i];
		}
		brotli_restore_recency(map, size, trees);
		unit_model_recency(expected, size, trees);
		unit_check(memcmp(map, expected, size) == 0, "recency", round);
	}
}

/*
 * Context maps with and without runs, at their ends.
 */
static void
unit_test_maps(void)
{
	static unsigned char map[16384];
	static unsigned char expected[16384];
	static const unsigned plain[2] = { 0, 1 };
	static const unsigned with_one[3] = { 0, 1, 2 };
	static const unsigned deep[4] = { 0, 1, 14, 17 };
	static const unsigned wide[4] = { 0, 271, 14, 5 };
	unsigned items[8];
	size_t written;
	size_t consumed;
	int error;

	/* No runs: two trees, written as they are. */
	items[0] = 1;
	items[1] = 0;
	items[2] = 1;
	items[3] = 1;
	error = unit_map(2, 0, plain, 2, items, 4, 0, 4, map, &written, &consumed);
	unit_check(error == 0 && consumed == written, "plain map", 0);
	unit_check(map[0] == 1 && map[1] == 0 && map[2] == 1 && map[3] == 1, "plain values", 0);

	/* The same as positions of a move-to-front list: 1, 0, 1, 1 gives 1, 1, 0, 1. */
	error = unit_map(2, 0, plain, 2, items, 4, 1, 4, map, &written, &consumed);
	unit_check(error == 0 && map[0] == 1 && map[1] == 1 && map[2] == 0 && map[3] == 1, "recency map", 0);

	/* One run symbol: a run of 2 and one of 3, then the value 1. */
	items[0] = 1;
	items[1] = 1U | (1U << 16);
	items[2] = 2;
	error = unit_map(2, 1, with_one, 3, items, 3, 0, 6, map, &written, &consumed);
	unit_check(error == 0 && consumed == written, "one run", 0);
	unit_check(map[0] == 0 && map[4] == 0 && map[5] == 1, "one run values", 0);

	/* 16 run symbols: a run of 2 to the 14, that fills the map exactly, and one more. */
	items[0] = 14;
	error = unit_map(2, 16, deep, 4, items, 1, 0, 16384, map, &written, &consumed);
	unit_check(error == 0 && consumed == written && map[16383] == 0, "run fills", 0);
	items[0] = 14U | (1U << 16);
	error = unit_map(2, 16, deep, 4, items, 1, 0, 16384, map, &written, &consumed);
	unit_check(error == EINVAL, "run past", 0);
	items[0] = 14U | (16383U << 16);
	error = unit_map(2, 16, deep, 4, items, 1, 0, 64, map, &written, &consumed);
	unit_check(error == EINVAL, "long run", 0);

	/* 256 trees and 16 run symbols: the largest alphabet, the value 255. */
	items[0] = 271;
	items[1] = 0;
	items[2] = 5U | (31U << 16);
	items[3] = 271;
	error = unit_map(256, 16, wide, 4, items, 4, 1, 66, map, &written, &consumed);
	unit_check(error == 0 && consumed == written, "wide map", (unsigned long)error);
	memset(expected, 0, sizeof(expected));
	expected[0] = 255;
	expected[65] = 255;
	unit_model_recency(expected, 66, 256);
	unit_check(memcmp(map, expected, 66) == 0, "wide values", 0);
}

/*
 * Checks one capitalized word of the given length, with bytes after it that
 * must stay.
 */
static void
unit_capital(
	const char *word,
	size_t length,
	int every,
	const char *expected)
{
	unsigned char buffer[64];

	memset(buffer, 0x7a, sizeof(buffer));
	memcpy(buffer, word, length);
	brotli_capitalize(buffer, length, every);
	unit_check(memcmp(buffer, expected, length) == 0, "capital", (unsigned long)length);
	unit_check(buffer[length] == 0x7a && buffer[length + 1U] == 0x7a, "capital past", (unsigned long)length);
}

/*
 * The elementary transforms that turn a word to upper case.
 */
static void
unit_test_capitalize(void)
{
	static const char letters[] = "abcdefghijklmnopqrstuvwxyz`{";
	static const char capitals[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ`{";

	/* Every small letter, and the bytes on both sides. */
	unit_capital(letters, sizeof(letters) - 1U, 1, capitals);
	unit_capital("abc", 3, 0, "Abc");
	unit_capital("Abc", 3, 0, "Abc");

	/* Two and three byte characters: the second byte by 0x20, the third by 0x05. */
	unit_capital("\xd0\xb1\xd0\xb2", 4, 1, "\xd0\x91\xd0\x92");
	unit_capital("\xd0\xb1\xd0\xb2", 4, 0, "\xd0\x91\xd0\xb2");
	unit_capital("\xe3\x81\x82" "a", 4, 1, "\xe3\x81\x87" "A");
	unit_capital("\xe3\x81\x82" "a", 4, 0, "\xe3\x81\x87" "a");

	/* Characters cut off by the end of the word stay. */
	unit_capital("a\xd0", 2, 1, "A\xd0");
	unit_capital("\xe3\x81", 2, 1, "\xe3\x81");
	unit_capital("\xe3", 1, 0, "\xe3");

	/* A continuation byte first counts as one byte, and 0xf0 as the start of three. */
	unit_capital("\x80\x61", 2, 1, "\x80\x41");
	unit_capital("\xbf" "a", 2, 0, "\xbf" "a");
	unit_capital("\xf0\x90\x80" "a", 4, 1, "\xf0\x90\x85" "A");
	unit_capital("\xff\xff\xff", 3, 1, "\xff\xff\xfa");

	/* Short words. */
	unit_capital("", 0, 0, "");
	unit_capital("", 0, 1, "");
}

/*
 * Prints the context tables and the word bits, for the stream tests to check against
 * the RFC.
 */
static int
unit_tables(void)
{
	struct brotli_state *state;
	const unsigned char *tables[3];
	unsigned which;
	unsigned i;

	state = unit_state();
	brotli_fill_contexts(state);
	tables[0] = state->utf8_last;
	tables[1] = state->utf8_before;
	tables[2] = state->signed_class;

	/* One line of hexadecimal for each context table, then the word bits. */
	for (which = 0; which < 3U; which++) {
		/* Prints the table. */
		for (i = 0; i < 256U; i++)
			printf("%02x", tables[which][i]);
		printf("\n");
	}

	/* Prints the bits of each length. */
	for (i = 0; i < 25U; i++)
		printf("%02x", brotli_dictionary_bits[i]);
	printf("\n");

	free(state);
	return 0;
}

/*
 * Reads a 32-bit number, little end first, from stdin; returns 0xffffffff at
 * its end.
 */
static uint32_t
unit_get(void)
{
	unsigned char bytes[4];
	size_t got;

	/* Reads the four bytes, if the input still has them. */
	got = fread(bytes, 1, 4, stdin);
	if (got != 4)
		return 0xffffffffU;
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

/*
 * Writes a 32-bit number, little end first, to stdout.
 */
static void
unit_send(
	uint32_t value)
{
	unsigned char bytes[4];

	bytes[0] = (unsigned char)value;
	bytes[1] = (unsigned char)(value >> 8);
	bytes[2] = (unsigned char)(value >> 16);
	bytes[3] = (unsigned char)(value >> 24);
	fwrite(bytes, 1, 4, stdout);
}

/*
 * Reads context maps for the stream tests: records of the number of trees, the size of
 * the map, the number of bytes and the bytes; answers each with the result,
 * the bits used and the map.
 */
static int
unit_maps_from_input(void)
{
	static unsigned char bytes[1U << 18];
	static unsigned char map[64 * 256];
	struct brotli_state *state;
	uint32_t trees;
	uint32_t size;
	uint32_t count;
	size_t got;
	int error;

	state = unit_state();

	/* Answers one record after another until the input ends. */
	for (;;) {
		trees = unit_get();
		if (trees == 0xffffffffU)
			break;
		size = unit_get();
		count = unit_get();
		/* Refuses a record that does not fit or is cut short. */
		if (size > sizeof(map) || count > sizeof(bytes))
			return 1;
		got = fread(bytes, 1, count, stdin);
		if (got != count)
			return 1;

		brotli_bits_init(&state->bits, bytes, count);
		memset(map, 0xee, sizeof(map));
		error = brotli_read_context_map(state, trees, size, map);
		unit_send((uint32_t)error);
		unit_send((uint32_t)brotli_bits_consumed(&state->bits));
		fwrite(map, 1, size, stdout);
	}
	free(state);
	return 0;
}

/*
 * Decodes many streams in one run.  stdin holds records of the input size and
 * the output size (32 bits, little end first) and the input; stdout gets, for
 * each, the result, the output length, the input used (32 bits each) and the
 * output.  Input and output are blocks of exactly the sizes given, so that a
 * sanitizer sees any access outside them.
 */
static int
unit_batch(void)
{
	unsigned char *in;
	unsigned char *out;
	size_t out_length;
	size_t in_used;
	uint32_t in_size;
	uint32_t out_size;
	size_t got;
	int error;

	/* Takes one record at a time until the input ends. */
	for (;;) {
		in_size = unit_get();
		if (in_size == 0xffffffffU)
			break;
		out_size = unit_get();
		if (out_size == 0xffffffffU)
			return 1;

		/* A size of 0 gets a block of 1 byte, which the decoder is not told of. */
		in = malloc(in_size != 0 ? in_size : 1U);
		if (in == NULL)
			return 1;
		out = malloc(out_size != 0 ? out_size : 1U);
		if (out == NULL) {
			free(in);
			return 1;
		}

		/* Reads the stream of the record. */
		got = fread(in, 1, in_size, stdin);
		if (got != in_size) {
			free(in);
			free(out);
			return 1;
		}

		/* Decodes, and reports the output only when it worked. */
		out_length = 0;
		in_used = 0;
		error = brotli_decode(in, in_size, out, out_size, &out_length, &in_used);
		if (error != 0) {
			out_length = 0;
			in_used = 0;
		}

		/* Answers with the result, the lengths and the output. */
		unit_send((uint32_t)error);
		unit_send((uint32_t)out_length);
		unit_send((uint32_t)in_used);
		fwrite(out, 1, out_length, stdout);
		free(in);
		free(out);
	}

	/* Succeeded: every record was answered. */
	return 0;
}

/*
 * Decodes the stream on stdin with every allocation failing in turn: each
 * must report ENOMEM and leave nothing allocated.
 */
static int
unit_alloc(
	size_t out_size)
{
	static unsigned char in[1U << 20];
	unsigned char *out;
	size_t in_size;
	size_t out_length;
	size_t in_used;
	long allowed;
	int error;

	in_size = fread(in, 1, sizeof(in), stdin);
	out = malloc(out_size + 1U);

	/* Lets one more allocation succeed each time until the stream decodes. */
	for (allowed = 0; allowed < 100000; allowed++) {
		unit_allowed = allowed;
		unit_live = 0;
		error = brotli_decode(in, in_size, out, out_size, &out_length, &in_used);
		unit_allowed = -1;
		unit_check(unit_live == 0, "nothing left", (unsigned long)allowed);

		/* The stream decoded once nothing failed. */
		if (error == 0)
			break;
		unit_check(error == ENOMEM, "out of memory", (unsigned long)error);
		if (error != ENOMEM)
			break;
	}
	free(out);

	printf("alloc: %ld allocations\n", allowed);
	return unit_failures != 0;
}

/*
 * Runs the tests.
 */
int
main(
	int argc,
	char **argv)
{
	const char *form;
	size_t out_size;
	int difference;
	int status;

	/* The other forms serve the stream tests. */
	form = "";
	if (argc > 1)
		form = argv[1];

	/* The form that decodes many streams. */
	difference = strcmp(form, "batch");
	if (difference == 0) {
		status = unit_batch();
		return status;
	}

	/* The form that prints the context tables. */
	difference = strcmp(form, "tables");
	if (difference == 0) {
		status = unit_tables();
		return status;
	}

	/* The form that reads context maps. */
	difference = strcmp(form, "maps");
	if (difference == 0) {
		status = unit_maps_from_input();
		return status;
	}

	/* The form that fails each allocation in turn. */
	difference = strcmp(form, "alloc");
	if (argc > 2 && difference == 0) {
		out_size = (size_t)strtoul(argv[2], NULL, 10);
		status = unit_alloc(out_size);
		return status;
	}

	unit_test_examples();
	unit_test_random_codes();
	unit_test_edge_codes();
	unit_test_refused_codes();
	unit_test_single_code();
	unit_test_input_end();
	unit_test_adding_order();
	unit_test_code_order();
	unit_test_depth_code();
	unit_test_complex_skipped();
	unit_test_complex_single();
	unit_test_complex_repeats();
	unit_test_complex_limits();
	unit_test_recency();
	unit_test_maps();
	unit_test_capitalize();

	/* Reports the result of all the tests. */
	if (unit_failures != 0) {
		fprintf(stderr, "unit: %d failures\n", unit_failures);
		return 1;
	}
	printf("unit: all passed\n");
	return 0;
}
