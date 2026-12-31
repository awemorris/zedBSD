/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Brotli decoder: a stream of RFC 7932 decoded into a buffer the caller
 * holds.  The buffer is also the history the stream's backward references
 * read, so no window of its own is kept here (stream.c keeps one for a stream
 * that comes in pieces).
 *
 * The stream may come in pieces: the decoder runs until it needs more input or
 * more room, and is run again with them.  Its place in the stream is a phase
 * and what the phase has done.  What is read is read in units of less than a
 * kilobyte: when the input ends inside one, the reader goes back to where the
 * unit began and the unit is read again once there is more.  The decoder's
 * state is changed only after the last bit of a unit was there, apart from
 * tables that reading the unit again fills with the same values.
 *
 * Every number read from the stream is checked before it is used as an index
 * or a length, and every failure is EINVAL (an allocation that fails is
 * ENOMEM): the data comes from the network.
 */

#include "brotli.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most symbols of any alphabet: the insert-and-copy lengths. */
#define BROTLI_ALPHABET_MAX		704U

/* The most symbols of a block type code (256 types and two special symbols). */
#define BROTLI_TYPE_ALPHABET_MAX	258U

/* The symbols of a block count code. */
#define BROTLI_COUNT_ALPHABET		26U

/* The symbols of the prefix code the code lengths are written in. */
#define BROTLI_LENGTH_ALPHABET		18U

/* The most symbols of a context map's code: 256 trees and 16 run lengths. */
#define BROTLI_MAP_ALPHABET_MAX		272U

/* The longest code of a prefix code (RFC 3.5). */
#define BROTLI_CODE_LENGTH_MAX		15U

/* The bits a code's table is indexed with: a symbol whose code is no longer is found in one step. */
#define BROTLI_ROOT_BITS		9U

/* The size of the code space: a code of L bits takes this shifted right by L (RFC 3.5). */
#define BROTLI_CODE_SPACE		32768U

/* Stands for no symbol at the end of a list of symbols. */
#define BROTLI_NO_SYMBOL		0xffffU

/* The entries that are always enough for the table of a code over an alphabet. */
#define BROTLI_TABLE_ROOM(alphabet)	((1U << BROTLI_ROOT_BITS) + (alphabet))

/* The entries of the tables of the two small codes, whose longest codes have 5 and 4 bits. */
#define BROTLI_LENGTH_ROOM		32U
#define BROTLI_DEPTH_ROOM		16U

/* The symbols of the code the lengths of the code length alphabet's codes are written in: 0 to 5. */
#define BROTLI_DEPTH_ALPHABET		6U

/* The three categories of block types: literals, insert-and-copy lengths and distances. */
#define BROTLI_BLOCK_LITERAL		0U
#define BROTLI_BLOCK_INSERT		1U
#define BROTLI_BLOCK_DISTANCE		2U

/*
 * The bytes of input that are enough to read one literal (a block switch and
 * the literal take less than 9 bytes), so that no check for the end of the
 * input is needed while there are that many.
 */
#define BROTLI_LITERAL_AHEAD		32U

/* The room of output a dictionary word never passes: its prefix, word and suffix are shorter. */
#define BROTLI_WORD_ROOM		64U

/* The two steps of reading a context map: its code, and then its entries and the last bit. */
#define BROTLI_MAP_CODE			0U
#define BROTLI_MAP_ENTRIES		1U

/*
 * Where the decoder is in the stream.  The steps from COMMAND to WORD are the
 * parts of one command of a compressed meta-block.
 */
enum brotli_phase {
	BROTLI_PHASE_WINDOW = 0,	/* The window size at the start of the stream. */
	BROTLI_PHASE_HEADER,		/* The start of a meta-block. */
	BROTLI_PHASE_SKIP,		/* The bytes of a meta-block of metadata. */
	BROTLI_PHASE_RAW,		/* The bytes of an uncompressed meta-block. */
	BROTLI_PHASE_TYPES,		/* The block types of the three categories. */
	BROTLI_PHASE_PARAMETERS,	/* The distance parameters, context modes and literal trees. */
	BROTLI_PHASE_LITERAL_MAP,
	BROTLI_PHASE_DISTANCE_TREES,
	BROTLI_PHASE_DISTANCE_MAP,
	BROTLI_PHASE_CODES,		/* The prefix codes of the meta-block. */
	BROTLI_PHASE_COMMAND,		/* The insert-and-copy length of a command. */
	BROTLI_PHASE_LITERALS,
	BROTLI_PHASE_DISTANCE,
	BROTLI_PHASE_COPY,		/* A copy from the output, of which nothing more is read. */
	BROTLI_PHASE_WORD,		/* A dictionary word, of which nothing more is read. */
	BROTLI_PHASE_NEXT,		/* The end of a meta-block. */
	BROTLI_PHASE_END,		/* The padding at the end of the stream. */
	BROTLI_PHASE_DONE
};


/*
 * The bits of the input, taken from the least significant bit of each byte
 * (RFC 1.5.1).  Reading past the end of the input yields zeros and sets
 * overrun, which the callers look at before they trust what they read.  final
 * says that the input at hand is the last of the stream.
 */
struct brotli_bits {
	const unsigned char *in;
	size_t size;
	size_t pos;
	uint64_t acc;
	unsigned count;
	int overrun;
	int final;
};

/*
 * The code lengths gathered while a prefix code is being read: for every
 * length the symbols that have it, listed from the largest down, and how much
 * of the code space they fill.  One instance lives in the decoder's state and
 * is used again for every code.
 */
struct brotli_lengths {
	uint32_t taken;
	unsigned used;
	unsigned longest;
	uint16_t highest[BROTLI_CODE_LENGTH_MAX + 1U];
	uint16_t below[BROTLI_ALPHABET_MAX];
};

/*
 * A prefix code ready for reading (RFC 3.2).  The code is seen as a filling
 * of a space of 32768 places: a code of L bits owns a run of 32768 >> L
 * places, and the runs follow one another in the order of the length and then
 * of the symbol, which is the order of canonical prefix codes.  Codes of up to
 * BROTLI_ROOT_BITS bits are found in the table at once; a longer one is found
 * by comparing with the place where the runs of each length end.  The table
 * belongs to whoever built the code and lives as long as the code.
 */
struct brotli_code {
	const uint16_t *table;
	unsigned mask;
	unsigned size;
	uint16_t end[BROTLI_CODE_LENGTH_MAX + 1U];
	uint16_t rank[BROTLI_CODE_LENGTH_MAX + 1U];
};

/*
 * One category of block types (literals, insert-and-copy lengths or
 * distances) with its position in the sequence of blocks.  A category with
 * one type never switches.
 */
struct brotli_block {
	unsigned types;
	unsigned type;
	unsigned previous_type;
	uint32_t remaining;
	struct brotli_code type_code;
	struct brotli_code count_code;
	uint16_t type_table[BROTLI_TABLE_ROOM(BROTLI_TYPE_ALPHABET_MAX)];
	uint16_t count_table[BROTLI_TABLE_ROOM(BROTLI_COUNT_ALPHABET)];
};

/*
 * A punctuation byte whose class as the byte before a literal is not the
 * common one of punctuation, in the UTF8 context mode.
 */
struct brotli_mark {
	unsigned char byte;
	unsigned char value;
};

/* Where the bit reader was at the start of a unit, to go back to when the input ends inside it. */
struct brotli_mark_place {
	size_t pos;
	uint64_t acc;
	unsigned count;
};

/* What the start of a meta-block says (RFC 9.2). */
struct brotli_header {
	unsigned last;
	unsigned last_empty;
	unsigned metadata;
	unsigned uncompressed;
	size_t length;			/* The bytes of metadata, or of output the meta-block makes. */
};

/*
 * Everything one decoding holds: the input, the output and how far it has
 * come, where it is in the stream, the last distances, the block categories of
 * the meta-block being decoded, its context maps and its prefix codes.  It
 * lives from brotli_state_create to brotli_state_destroy; the prefix codes
 * (literal_codes, insert_codes, distance_codes and the pool their tables are
 * in) live for one meta-block.  The other codes and their tables are inside
 * the structure, and are built again for each use; only the depth code is
 * built once for the stream.  The three context tables are filled once, at
 * the start of the stream.
 */
struct brotli_state {
	struct brotli_bits bits;
	brotli_alloc_func get;
	brotli_free_func give;
	void *opaque;
	enum brotli_phase phase;
	unsigned last;			/* The meta-block being decoded is the last. */
	size_t meta_left;		/* The bytes the meta-block still has to make or to skip. */
	unsigned category;		/* The category whose block types are read next. */
	unsigned map_step;		/* The step of the context map being read. */
	unsigned map_runs;
	size_t map_filled;
	size_t code_index;		/* The prefix code being read, of code_total. */
	size_t code_total;
	uint32_t insert_left;		/* The literals the command still has. */
	uint32_t copy_length;		/* The command's copy length. */
	uint32_t copy_left;		/* What of a copy is still to be written. */
	size_t copy_distance;
	size_t word_id;
	int implicit;			/* The command's distance is the last one. */
	uint32_t insert_length;		/* The literals the command had at its start. */
	size_t command_bit;		/* The bit of the input, as brotli_bits_consumed counts, at which the command started. */
	unsigned char *out;
	size_t out_size;
	size_t out_pos;
	size_t window;
	size_t ring[4];
	struct brotli_block block[3];
	unsigned npostfix;
	unsigned ndirect;
	unsigned literal_trees;
	unsigned distance_trees;
	unsigned char context_mode[256];
	unsigned char utf8_last[256];
	unsigned char utf8_before[256];
	unsigned char signed_class[256];
	unsigned char literal_map[64 * 256];
	unsigned char distance_map[4 * 256];
	struct brotli_code *literal_codes;
	struct brotli_code *insert_codes;
	struct brotli_code *distance_codes;
	uint16_t *pool;
	size_t pool_used;
	struct brotli_code map_code;
	uint16_t map_table[BROTLI_TABLE_ROOM(BROTLI_MAP_ALPHABET_MAX)];
	struct brotli_code length_code;
	uint16_t length_table[BROTLI_LENGTH_ROOM];
	struct brotli_code depth_code;
	uint16_t depth_table[BROTLI_DEPTH_ROOM];
	struct brotli_lengths lengths;
};

/*
 * The order the code lengths of the code length alphabet are written in.
 *
 * Values referenced: RFC 7932, section 3.5.
 */
static const unsigned char brotli_length_order[BROTLI_LENGTH_ALPHABET] = {
	1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15
};

/*
 * The lengths of the codes of the values 0 to 5 in which the code lengths of
 * the code length alphabet are written (the variable-length code).
 *
 * Values referenced: RFC 7932, section 3.5.
 */
static const unsigned char brotli_depth_lengths[BROTLI_DEPTH_ALPHABET] = {
	2, 4, 3, 2, 2, 4
};

/*
 * The punctuation marks whose class in the UTF8 context mode differs from 12,
 * when the mark is the byte just before the literal (the classes behind the
 * RFC's Lut0).
 *
 * Values referenced: RFC 7932, section 7.1.
 */
static const struct brotli_mark brotli_marks[] = {
	{ '"', 16 }, { '\'', 16 }, { '%', 20 },
	{ '(', 24 }, { '<', 24 }, { '[', 24 }, { '{', 24 },
	{ ')', 28 }, { '>', 28 }, { ']', 28 }, { '}', 28 },
	{ ',', 32 }, { ':', 32 }, { ';', 32 },
	{ '.', 36 }, { '=', 40 }
};

/*
 * How many extra bits follow a block count code.
 *
 * Values referenced: RFC 7932, section 6.
 */
static const unsigned char brotli_count_extra[BROTLI_COUNT_ALPHABET] = {
	2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 7, 8, 9, 10, 11, 12, 13, 24
};

/*
 * The smallest block count each block count code stands for.
 *
 * Values referenced: RFC 7932, section 6.
 */
static const uint32_t brotli_count_base[BROTLI_COUNT_ALPHABET] = {
	1, 5, 9, 13, 17, 25, 33, 41, 49, 65, 81, 97, 113, 145, 177, 209, 241, 305, 369, 497, 753, 1265, 2289, 4337,
	8433, 16625
};

/*
 * How many extra bits follow an insert length code.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const unsigned char brotli_insert_extra[24] = {
	0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 12, 14, 24
};

/*
 * The smallest insert length each insert length code stands for.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const uint32_t brotli_insert_base[24] = {
	0, 1, 2, 3, 4, 5, 6, 8, 10, 14, 18, 26, 34, 50, 66, 98, 130, 194, 322, 578, 1090, 2114, 6210, 22594
};

/*
 * How many extra bits follow a copy length code.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const unsigned char brotli_copy_extra[24] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 24
};

/*
 * The smallest copy length each copy length code stands for.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const uint32_t brotli_copy_base[24] = {
	2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 14, 18, 22, 30, 38, 54, 70, 102, 134, 198, 326, 582, 1094, 2118
};

/*
 * Where an insert-and-copy length code puts the insert length code: each
 * cell of 64 codes has the first insert code of its range of eight.  The
 * first two cells also stand for a distance of zero.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const unsigned char brotli_cell_insert[11] = {
	0, 0, 0, 0, 8, 8, 0, 16, 8, 16, 16
};

/*
 * The same for the first copy code of the cell's range of eight.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const unsigned char brotli_cell_copy[11] = {
	0, 8, 0, 8, 0, 8, 16, 0, 16, 8, 16
};

static void brotli_bits_init(struct brotli_bits *bits, const unsigned char *in, size_t size);
static void brotli_bits_fill(struct brotli_bits *bits);
static uint32_t brotli_bits_read(struct brotli_bits *bits, unsigned count);
static size_t brotli_bits_consumed(const struct brotli_bits *bits);
static int brotli_bits_align(struct brotli_bits *bits);
static void brotli_bits_take(struct brotli_bits *bits, unsigned char *destination, size_t length);
static unsigned brotli_code_order(unsigned value);
static void brotli_lengths_begin(struct brotli_lengths *lengths);
static void brotli_lengths_add(struct brotli_lengths *lengths, unsigned symbol, unsigned length);
static void brotli_code_single(struct brotli_code *code, unsigned symbol, uint16_t *table);
static int brotli_code_build(struct brotli_code *code, const struct brotli_lengths *lengths, uint16_t *table);
static int brotli_read_symbol(struct brotli_bits *bits, const struct brotli_code *code);
static unsigned brotli_alphabet_bits(unsigned alphabet);
static int brotli_read_simple_code(struct brotli_state *state, struct brotli_code *code, unsigned alphabet, uint16_t *table);
static int brotli_read_length_code(struct brotli_state *state, unsigned skipped);
static int brotli_read_complex_code(struct brotli_state *state, unsigned skipped, struct brotli_code *code, unsigned alphabet, uint16_t *table);
static int brotli_read_code(struct brotli_state *state, struct brotli_code *code, unsigned alphabet, uint16_t *table);
static unsigned brotli_read_number(struct brotli_bits *bits);
static unsigned brotli_read_window_bits(struct brotli_bits *bits);
static int brotli_read_block_count(struct brotli_bits *bits, const struct brotli_code *code, uint32_t *count);
static int brotli_read_block_header(struct brotli_state *state, unsigned category);
static int brotli_block_switch(struct brotli_bits *bits, struct brotli_block *block);
static int brotli_read_context_map(struct brotli_state *state, unsigned trees, size_t size, unsigned char *map);
static int brotli_read_map_steps(struct brotli_state *state, unsigned trees, size_t size, unsigned char *map);
static void brotli_restore_recency(unsigned char *map, size_t size, unsigned trees);
static int brotli_read_distance(struct brotli_state *state, unsigned symbol, size_t *distance);
static int brotli_copy_word(struct brotli_state *state, unsigned length, size_t word_id, size_t room);
static void brotli_capitalize(unsigned char *word, size_t length, int every);
static void brotli_fill_contexts(struct brotli_state *state);
static void brotli_release(struct brotli_state *state);
static void brotli_unit_begin(const struct brotli_state *state, struct brotli_mark_place *place);
static int brotli_unit_end(struct brotli_state *state, const struct brotli_mark_place *place, int error);
static int brotli_switch_unit(struct brotli_state *state, struct brotli_block *block);
static int brotli_read_header(struct brotli_bits *bits, struct brotli_header *header);
static int brotli_read_metadata_header(struct brotli_bits *bits, size_t *length);
static int brotli_run_window(struct brotli_state *state);
static int brotli_run_header(struct brotli_state *state);
static int brotli_run_skip(struct brotli_state *state);
static int brotli_run_raw(struct brotli_state *state);
static int brotli_run_types(struct brotli_state *state);
static int brotli_run_parameters(struct brotli_state *state);
static int brotli_run_map(struct brotli_state *state);
static int brotli_run_distance_trees(struct brotli_state *state);
static int brotli_start_codes(struct brotli_state *state);
static int brotli_run_codes(struct brotli_state *state);
static int brotli_run_commands(struct brotli_state *state);
static int brotli_run_command(struct brotli_state *state);
static __inline unsigned brotli_literal_tree(const struct brotli_state *state, unsigned type, size_t position);
static int brotli_read_literals_ahead(struct brotli_state *state);
static int brotli_run_literals(struct brotli_state *state);
static int brotli_run_distance(struct brotli_state *state);
static int brotli_run_copy(struct brotli_state *state);
static int brotli_run_word(struct brotli_state *state);
static int brotli_end_command(struct brotli_state *state);
static int brotli_run_next(struct brotli_state *state);
static int brotli_run_end(struct brotli_state *state);

/*
 * Decodes a whole Brotli stream into out.
 *
 * The stream's pieces (meta-blocks) are decoded one after another until the
 * last one.  The bytes after the stream in in are left alone, and *in_used
 * says where they start.
 */
int
brotli_decode(
	const unsigned char *in,
	size_t in_size,
	unsigned char *out,
	size_t out_size,
	size_t *out_length,
	size_t *in_used)
{
	struct brotli_state *state;
	size_t consumed;
	int result;
	int error;

	/* Gets the decoder. */
	error = brotli_state_create(&state, NULL, NULL, NULL);
	if (error != 0)
		return error;

	/* Gives it the whole stream and the whole room, and runs it once. */
	brotli_state_input(state, in, in_size, 1);
	brotli_state_output(state, out, out_size, 0);
	result = brotli_state_run(state);

	/* A stream that does not fit the output is a stream that cannot be decoded here. */
	error = result;
	if (result != BROTLI_CORE_DONE && result != ENOMEM)
		error = EINVAL;

	/* Reports how much was written and read when the stream was good. */
	if (error == 0) {
		/* The bytes of the input the stream took are the whole bytes the bit reader has taken from it. */
		consumed = state->bits.pos - (state->bits.count >> 3);
		*out_length = state->out_pos;
		*in_used = consumed;
	}

	/* Gives the decoder back. */
	brotli_state_destroy(state);

	/* Reports whether the stream was decoded. */
	if (error != 0)
		return error;

	/* Succeeded: the stream is in out. */
	return 0;
}

/*
 * Gets the memory a decoder takes when its caller gives no functions.
 */
void *
brotli_default_get(
	void *opaque,
	size_t size)
{
	void *memory;

	(void)opaque;

	/* Takes it from the C library. */
	memory = malloc(size);

	/* Succeeded: the memory, or NULL when there is none. */
	return memory;
}

/*
 * Gives back memory brotli_default_get got.
 */
void
brotli_default_give(
	void *opaque,
	void *address)
{
	(void)opaque;

	/* Gives it back to the C library. */
	free(address);
}

/*
 * Makes a decoder at the start of a stream.  get and give are the functions it
 * takes its memory with, or NULL for malloc and free.
 */
int
brotli_state_create(
	struct brotli_state **made,
	brotli_alloc_func get,
	brotli_free_func give,
	void *opaque)
{
	struct brotli_state *state;
	unsigned value;
	int error;

	/* Takes the C library's memory when the caller gave no functions. */
	if (get == NULL)
		get = brotli_default_get;
	if (give == NULL)
		give = brotli_default_give;

	/* Gets the decoder's tables. */
	state = get(opaque, sizeof(*state));
	if (state == NULL)
		return ENOMEM;

	/* Starts with no input, no output and the first phase. */
	memset(state, 0, sizeof(*state));
	state->get = get;
	state->give = give;
	state->opaque = opaque;
	brotli_bits_init(&state->bits, NULL, 0);

	/*
	 * The ring of the last four distances starts as 4, 11, 15, 16 (the last
	 * first), and keeps its values from one meta-block to the next (RFC 4).
	 */
	state->ring[0] = 4;
	state->ring[1] = 11;
	state->ring[2] = 15;
	state->ring[3] = 16;

	/* Builds the code the lengths of the code length codes are read with. */
	brotli_lengths_begin(&state->lengths);
	for (value = 0; value < BROTLI_DEPTH_ALPHABET; value++)
		brotli_lengths_add(&state->lengths, value, brotli_depth_lengths[value]);
	error = brotli_code_build(&state->depth_code, &state->lengths, state->depth_table);
	if (error != 0) {
		give(opaque, state);
		return error;
	}

	/* Fills the tables the literal context modes look up. */
	brotli_fill_contexts(state);

	/* Succeeded: the decoder is ready for the first bytes. */
	*made = state;
	return 0;
}

/*
 * Gives a decoder back (NULL: nothing).
 */
void
brotli_state_destroy(
	struct brotli_state *state)
{
	brotli_free_func give;
	void *opaque;

	/* There is nothing to give back. */
	if (state == NULL)
		return;

	/* Gives back the meta-block's codes, if one was being decoded, and then the decoder. */
	brotli_release(state);
	give = state->give;
	opaque = state->opaque;
	give(opaque, state);
}

/*
 * Points the decoder at the input it has not taken yet.  final says that no
 * input follows it.  The bits it already holds stay.
 */
void
brotli_state_input(
	struct brotli_state *state,
	const unsigned char *in,
	size_t size,
	int final)
{
	/* The command's start is counted from the start of the input the reader is pointed at. */
	state->command_bit -= state->bits.pos * 8U;

	/* Reads the bytes from the start of what was given. */
	state->bits.in = in;
	state->bits.size = size;
	state->bits.pos = 0;
	state->bits.overrun = 0;
	state->bits.final = final;
}

/*
 * Tells how many bytes of the input the decoder took; the whole bytes it still
 * holds in its accumulator count as taken.
 */
size_t
brotli_state_taken(
	const struct brotli_state *state)
{
	/* Succeeded: the bytes moved into the accumulator or past it. */
	return state->bits.pos;
}

/*
 * Tells how many whole bytes the accumulator still holds: after the stream
 * ended they are bytes behind it.
 */
size_t
brotli_state_left(
	const struct brotli_state *state)
{
	/* Succeeded: the whole bytes. */
	return state->bits.count >> 3;
}

/*
 * Points the decoder at its output: position bytes of out, of size bytes, are
 * what the stream made last.
 */
void
brotli_state_output(
	struct brotli_state *state,
	unsigned char *out,
	size_t size,
	size_t position)
{
	/* Writes after what is already there. */
	state->out = out;
	state->out_size = size;
	state->out_pos = position;
}

/*
 * Tells how far the output is filled.
 */
size_t
brotli_state_made(
	const struct brotli_state *state)
{
	/* Succeeded: the position in the output. */
	return state->out_pos;
}

/*
 * Tells the window of the stream in bytes, or 0 until its first bits are read.
 */
size_t
brotli_state_window(
	const struct brotli_state *state)
{
	/* Succeeded: the window. */
	return state->window;
}

/*
 * Decodes on from where the decoder is.  Returns BROTLI_CORE_DONE when the
 * stream ended, BROTLI_CORE_INPUT when it needs more input (all of the input
 * it was given is used apart from the unit it stopped in),
 * BROTLI_CORE_OUTPUT when the output is full, EINVAL for a damaged stream and
 * ENOMEM when there is no memory.  After an error it is of no more use.
 */
int
brotli_state_run(
	struct brotli_state *state)
{
	int error;

	/* Does one phase of the stream after another until it ends or something stops it. */
	while (state->phase != BROTLI_PHASE_DONE) {
		error = 0;

		/* Does the phase the decoder is in. */
		switch (state->phase) {
		case BROTLI_PHASE_WINDOW:
			error = brotli_run_window(state);
			break;
		case BROTLI_PHASE_HEADER:
			error = brotli_run_header(state);
			break;
		case BROTLI_PHASE_SKIP:
			error = brotli_run_skip(state);
			break;
		case BROTLI_PHASE_RAW:
			error = brotli_run_raw(state);
			break;
		case BROTLI_PHASE_TYPES:
			error = brotli_run_types(state);
			break;
		case BROTLI_PHASE_PARAMETERS:
			error = brotli_run_parameters(state);
			break;
		case BROTLI_PHASE_LITERAL_MAP:
		case BROTLI_PHASE_DISTANCE_MAP:
			error = brotli_run_map(state);
			break;
		case BROTLI_PHASE_DISTANCE_TREES:
			error = brotli_run_distance_trees(state);
			break;
		case BROTLI_PHASE_CODES:
			error = brotli_run_codes(state);
			break;
		case BROTLI_PHASE_COMMAND:
		case BROTLI_PHASE_LITERALS:
		case BROTLI_PHASE_DISTANCE:
		case BROTLI_PHASE_COPY:
		case BROTLI_PHASE_WORD:
			error = brotli_run_commands(state);
			break;
		case BROTLI_PHASE_NEXT:
			error = brotli_run_next(state);
			break;
		case BROTLI_PHASE_END:
			error = brotli_run_end(state);
			break;
		case BROTLI_PHASE_DONE:
			break;
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: the stream ended. */
	return BROTLI_CORE_DONE;
}

/*
 * Points a bit reader at the start of the input.
 */
static void
brotli_bits_init(
	struct brotli_bits *bits,
	const unsigned char *in,
	size_t size)
{
	bits->in = in;
	bits->size = size;
	bits->pos = 0;
	bits->acc = 0;
	bits->count = 0;
	bits->overrun = 0;
	bits->final = 1;
}

/*
 * Adds whole bytes of the input to the accumulator while it has room for one.
 */
static void
brotli_bits_fill(
	struct brotli_bits *bits)
{
	/* Puts each byte above the bits already held. */
	while (bits->count <= 56U && bits->pos < bits->size) {
		bits->acc |= (uint64_t)bits->in[bits->pos] << bits->count;
		bits->pos++;
		bits->count += 8U;
	}
}

/*
 * Reads a number of bits (up to 32) as an integer, the first bit read being
 * the least significant.  Past the end of the input it sets overrun and
 * gives zero.
 */
static uint32_t
brotli_bits_read(
	struct brotli_bits *bits,
	unsigned count)
{
	uint32_t value;

	/* Reads nothing when nothing is asked for. */
	if (count == 0)
		return 0;

	/* Fills the accumulator from the input. */
	brotli_bits_fill(bits);

	/* Reports the end of the input: what was asked for is not there. */
	if (bits->count < count) {
		bits->overrun = 1;
		bits->acc = 0;
		bits->count = 0;
		return 0;
	}

	/* Takes the bits from the bottom of the accumulator. */
	value = (uint32_t)(bits->acc & (((uint64_t)1 << count) - 1U));
	bits->acc >>= count;
	bits->count -= count;

	/* Succeeded: the bits as an integer. */
	return value;
}

/*
 * Tells how many bits of the input have been consumed.
 */
static size_t
brotli_bits_consumed(
	const struct brotli_bits *bits)
{
	size_t consumed;

	/* The bytes taken into the accumulator, less the bits still in it. */
	consumed = bits->pos * 8U - bits->count;

	/* Succeeded: the position in bits. */
	return consumed;
}

/*
 * Skips the bits up to the next byte boundary.  Returns 0 when they are all
 * zeros, as the format requires, and EINVAL when one is not or the input
 * ended.
 */
static int
brotli_bits_align(
	struct brotli_bits *bits)
{
	unsigned rest;
	uint32_t padding;

	/* Reads the bits of the byte that is partly used. */
	rest = bits->count & 7U;
	padding = brotli_bits_read(bits, rest);

	/* Refuses a stream that ended, or whose padding is not zero. */
	if (bits->overrun != 0)
		return EINVAL;
	if (padding != 0)
		return EINVAL;

	/* Succeeded: the reader is on a byte boundary. */
	return 0;
}

/*
 * Takes whole bytes from a reader that is on a byte boundary: they are
 * copied to the destination, or dropped when it is NULL.  Past the end of
 * the input it sets overrun.
 */
static void
brotli_bits_take(
	struct brotli_bits *bits,
	unsigned char *destination,
	size_t length)
{
	/* Takes the bytes the accumulator still holds first. */
	while (length > 0 && bits->count >= 8U) {
		if (destination != NULL) {
			*destination = (unsigned char)(bits->acc & 0xffU);
			destination++;
		}
		bits->acc >>= 8;
		bits->count -= 8U;
		length--;
	}

	/* Takes the rest straight from the input. */
	if (length > 0) {
		if (bits->size - bits->pos < length) {
			bits->overrun = 1;
			return;
		}
		if (destination != NULL)
			memcpy(destination, bits->in + bits->pos, length);
		bits->pos += length;
	}
}

/*
 * Reverses the order of the 15 bits of a number: a place in the code space
 * gives the bits of the stream that lead to it, and the other way round.
 * The codes of the format are packed with their most significant bit first
 * (RFC 1.5.1), and the stream is read from the least significant bit.
 */
static unsigned
brotli_code_order(
	unsigned value)
{
	unsigned swapped;

	/* Swaps neighbouring bits, then pairs, then groups of four, then the two bytes. */
	swapped = ((value & 0x5555U) << 1) | ((value >> 1) & 0x5555U);
	swapped = ((swapped & 0x3333U) << 2) | ((swapped >> 2) & 0x3333U);
	swapped = ((swapped & 0x0f0fU) << 4) | ((swapped >> 4) & 0x0f0fU);
	swapped = ((swapped & 0x00ffU) << 8) | ((swapped >> 8) & 0x00ffU);

	/* Succeeded: the 16 bits are reversed, and the lowest one, which was never set, is dropped. */
	return swapped >> 1;
}

/*
 * Empties the gathered code lengths.
 */
static void
brotli_lengths_begin(
	struct brotli_lengths *lengths)
{
	unsigned length;

	/* Nothing fills the code space yet. */
	lengths->taken = 0;
	lengths->used = 0;
	lengths->longest = 0;

	/* Starts an empty list of symbols for every length. */
	for (length = 0; length <= BROTLI_CODE_LENGTH_MAX; length++)
		lengths->highest[length] = BROTLI_NO_SYMBOL;
}

/*
 * Notes that a symbol of the alphabet, not noted before, has a code of
 * length bits (1 to 15).  The list of each length runs from the largest
 * symbol down, which adding symbols in rising order gives at once.
 */
static void
brotli_lengths_add(
	struct brotli_lengths *lengths,
	unsigned symbol,
	unsigned length)
{
	unsigned above;
	unsigned head;

	/* Counts the part of the code space the symbol's code takes (RFC 3.5). */
	lengths->taken += BROTLI_CODE_SPACE >> length;
	lengths->used++;

	/* Keeps the longest length seen. */
	if (length > lengths->longest)
		lengths->longest = length;

	/* A symbol larger than every other of its length becomes the head of the list. */
	head = lengths->highest[length];
	if (head == BROTLI_NO_SYMBOL || head < symbol) {
		lengths->below[symbol] = (uint16_t)head;
		lengths->highest[length] = (uint16_t)symbol;
		return;
	}

	/* Walks down to the last symbol larger than the new one. */
	above = head;
	while (lengths->below[above] != BROTLI_NO_SYMBOL && lengths->below[above] > symbol)
		above = lengths->below[above];

	/* Puts the new symbol after it. */
	lengths->below[symbol] = lengths->below[above];
	lengths->below[above] = (uint16_t)symbol;
}

/*
 * Makes the code that has one symbol and reads no bits (RFC 3.4, 3.5): its
 * table has one entry, of width 0.
 */
static void
brotli_code_single(
	struct brotli_code *code,
	unsigned symbol,
	uint16_t *table)
{
	/* Writes the entry: the symbol above a width of 0 bits. */
	table[0] = (uint16_t)(symbol << 4);

	/* A mask of 0 makes every look at the table find that entry. */
	memset(code, 0, sizeof(*code));
	code->table = table;
	code->size = 1;
}

/*
 * Builds the table of a canonical prefix code (RFC 3.2) from the gathered
 * code lengths.  table has BROTLI_TABLE_ROOM entries for the alphabet.
 *
 * Each entry is a width in its low 4 bits and a value above them.  A width of
 * up to BROTLI_ROOT_BITS gives the symbol (the value) and the bits its code
 * has.  A larger width is the shortest length of the codes that start at that
 * entry, and the code is then found by its place in the code space, in the
 * list of symbols that follows the table's first part.  That list holds the
 * symbols with longer codes from the top of the code space down.
 *
 * Procedure referenced: finding a long code by the ranges of its length, from
 * A. Moffat and A. Turpin, "On the Implementation of Minimum Redundancy
 * Prefix Codes", IEEE Transactions on Communications 45(10), 1997.
 *
 * Returns EINVAL unless the lengths fill the code space exactly.
 */
static int
brotli_code_build(
	struct brotli_code *code,
	const struct brotli_lengths *lengths,
	uint16_t *table)
{
	unsigned root;
	unsigned next;
	unsigned position;
	unsigned length;
	unsigned symbol;
	unsigned index;
	unsigned at;

	/* Refuses lengths that leave part of the code space free, or take more than there is. */
	if (lengths->taken != BROTLI_CODE_SPACE)
		return EINVAL;

	/* The first part of the table is indexed by as many bits as the longest code, up to the root bits. */
	root = lengths->longest;
	if (root > BROTLI_ROOT_BITS)
		root = BROTLI_ROOT_BITS;
	memset(code, 0, sizeof(*code));
	code->table = table;
	code->mask = (1U << root) - 1U;
	next = 1U << root;

	/*
	 * Hands out the code space from its top down, the longest codes and the largest symbols first.
	 * A short code is written into every entry whose low bits are the code; a longer one marks its
	 * entry with its length (the shortest code of an entry comes last, so its length stays) and is
	 * listed after the first part of the table.
	 */
	position = BROTLI_CODE_SPACE;
	for (length = lengths->longest; length > 0; length--) {
		code->end[length] = (uint16_t)position;
		code->rank[length] = (uint16_t)next;

		/* Places each symbol of this length. */
		for (symbol = lengths->highest[length]; symbol != BROTLI_NO_SYMBOL; symbol = lengths->below[symbol]) {
			/* Takes the symbol's run of places; the stream bits of its start are its code. */
			position -= BROTLI_CODE_SPACE >> length;
			index = brotli_code_order(position);

			/* Writes the symbol where its length calls for. */
			if (length <= BROTLI_ROOT_BITS) {
				/* Fills every entry whose low bits are the code. */
				for (at = index; at <= code->mask; at += 1U << length)
					table[at] = (uint16_t)((symbol << 4) | length);
			} else {
				table[index & code->mask] = (uint16_t)length;
				table[next] = (uint16_t)symbol;
				next++;
			}
		}
	}

	/* Succeeded: the code is ready, and size says how much of the table it took. */
	code->size = next;
	return 0;
}

/*
 * Reads one symbol written with a code.  Returns the symbol, or -1 when the
 * input ended inside its code.
 */
static int
brotli_read_symbol(
	struct brotli_bits *bits,
	const struct brotli_code *code)
{
	unsigned entry;
	unsigned width;
	unsigned symbol;
	unsigned window;
	unsigned place;

	/* Gets as many bits as the longest code has, as far as the input goes. */
	if (bits->count < BROTLI_CODE_LENGTH_MAX)
		brotli_bits_fill(bits);

	/* Looks up the next bits; those the input does not have are read as zeros. */
	entry = code->table[(unsigned)bits->acc & code->mask];
	width = entry & 0xfU;
	symbol = entry >> 4;

	/* A longer code is found by the run of places its bits lie in. */
	if (width > BROTLI_ROOT_BITS) {
		window = brotli_code_order((unsigned)bits->acc & 0x7fffU);

		/* Passes the lengths whose runs all lie below the bits. */
		while (window >= code->end[width])
			width++;

		/* The symbol's place in the list is its distance below the end of its length's run. */
		place = code->rank[width] + ((code->end[width] - 1U - window) >> (BROTLI_CODE_LENGTH_MAX - width));
		symbol = code->table[place];
	}

	/* Reports the end of the input when the code needs bits that are not there. */
	if (width > bits->count) {
		bits->overrun = 1;
		bits->acc = 0;
		bits->count = 0;
		return -1;
	}

	/* Takes the code's bits. */
	bits->acc >>= width;
	bits->count -= width;

	/* Succeeded: the symbol. */
	return (int)symbol;
}

/*
 * Gives the number of bits a symbol of an alphabet is written in when the
 * alphabet is a simple code's (RFC 3.4): the fewest that hold its largest.
 */
static unsigned
brotli_alphabet_bits(
	unsigned alphabet)
{
	unsigned count;
	unsigned largest;

	/* Counts the bits of the largest symbol's value. */
	count = 0;
	largest = alphabet - 1U;
	while (largest != 0) {
		count++;
		largest >>= 1;
	}

	/* Succeeded: the number of bits. */
	return count;
}

/*
 * Reads a simple prefix code (RFC 3.4): up to four symbols written out, whose
 * code lengths follow from how many there are.
 */
static int
brotli_read_simple_code(
	struct brotli_state *state,
	struct brotli_code *code,
	unsigned alphabet,
	uint16_t *table)
{
	static const unsigned char lengths_two[2] = { 1, 1 };
	static const unsigned char lengths_three[3] = { 1, 2, 2 };
	static const unsigned char lengths_four_flat[4] = { 2, 2, 2, 2 };
	static const unsigned char lengths_four_deep[4] = { 1, 2, 3, 3 };
	const unsigned char *shape;
	unsigned symbols[4];
	unsigned count;
	unsigned bits_each;
	unsigned select;
	unsigned i;
	unsigned j;
	int error;

	/* Reads how many symbols there are and the symbols themselves. */
	count = brotli_bits_read(&state->bits, 2) + 1U;
	bits_each = brotli_alphabet_bits(alphabet);
	for (i = 0; i < count; i++) {
		symbols[i] = brotli_bits_read(&state->bits, bits_each);

		/* Refuses a symbol the alphabet does not have. */
		if (symbols[i] >= alphabet)
			return EINVAL;

		/* Refuses a symbol written twice. */
		for (j = 0; j < i; j++) {
			if (symbols[j] == symbols[i])
				return EINVAL;
		}
	}

	/* Reads which shape four symbols' lengths have. */
	select = 0;
	if (count == 4U)
		select = brotli_bits_read(&state->bits, 1);

	/* Refuses a code that ran out of input. */
	if (state->bits.overrun != 0)
		return EINVAL;

	/* A single symbol is a code of no bits. */
	if (count == 1U) {
		brotli_code_single(code, symbols[0], table);
		return 0;
	}

	/* Takes the lengths the number of symbols calls for. */
	if (count == 2U) {
		shape = lengths_two;
	} else if (count == 3U) {
		shape = lengths_three;
	} else if (select == 0) {
		shape = lengths_four_flat;
	} else {
		shape = lengths_four_deep;
	}

	/* Gives each symbol its length and builds the code from them. */
	brotli_lengths_begin(&state->lengths);
	for (i = 0; i < count; i++)
		brotli_lengths_add(&state->lengths, symbols[i], shape[i]);
	error = brotli_code_build(code, &state->lengths, table);
	if (error != 0)
		return error;

	/* Succeeded: the code is built. */
	return 0;
}

/*
 * Reads the code the code lengths of a complex prefix code are written in
 * (RFC 3.5): the lengths of the 18 code length symbols' codes, in the order
 * the format gives them, without the first skipped ones.  The code is left
 * in state->length_code.
 */
static int
brotli_read_length_code(
	struct brotli_state *state,
	unsigned skipped)
{
	unsigned i;
	unsigned symbol;
	int length;
	int error;

	/* Reads the lengths until they fill the code space, or all of them are read. */
	brotli_lengths_begin(&state->lengths);
	for (i = skipped; i < BROTLI_LENGTH_ALPHABET; i++) {
		length = brotli_read_symbol(&state->bits, &state->depth_code);
		if (length < 0)
			return EINVAL;

		/* A length of 0 leaves the symbol out of the code. */
		if (length != 0)
			brotli_lengths_add(&state->lengths, brotli_length_order[i], (unsigned)length);

		/* Refuses lengths that take more than the code space has. */
		if (state->lengths.taken > BROTLI_CODE_SPACE)
			return EINVAL;

		/* A full space ends the list: the zeros after it are not written. */
		if (state->lengths.taken == BROTLI_CODE_SPACE)
			break;
	}

	/* A code of one symbol reads no bits, whatever length was written for it. */
	if (state->lengths.used == 1U) {
		symbol = state->lengths.highest[state->lengths.longest];
		brotli_code_single(&state->length_code, symbol, state->length_table);
		return 0;
	}

	/* Builds the code, which refuses none and lengths that leave room in the space. */
	error = brotli_code_build(&state->length_code, &state->lengths, state->length_table);
	if (error != 0)
		return error;

	/* Succeeded: the code lengths can be read. */
	return 0;
}

/*
 * Reads a complex prefix code (RFC 3.5): the lengths of the codes of the
 * alphabet's symbols, written with a code of their own, in which 16 repeats
 * the last nonzero length and 17 repeats a length of zero.
 */
static int
brotli_read_complex_code(
	struct brotli_state *state,
	unsigned skipped,
	struct brotli_code *code,
	unsigned alphabet,
	uint16_t *table)
{
	unsigned symbol;
	unsigned previous;
	unsigned running;
	unsigned width;
	unsigned i;
	uint32_t tally;
	uint32_t before;
	uint32_t grow;
	uint32_t extra;
	int read;
	int error;

	/* Reads the code of the code lengths, and then gathers the lengths anew. */
	error = brotli_read_length_code(state, skipped);
	if (error != 0)
		return error;
	brotli_lengths_begin(&state->lengths);

	/*
	 * Reads lengths until the code space is full or every symbol has one.
	 * previous is the last nonzero length (8 before there is one), running
	 * the repeat code just read, and tally the repeat count of the run of
	 * that code, less 2.
	 */
	symbol = 0;
	previous = 8;
	running = 0;
	tally = 0;
	while (symbol < alphabet && state->lengths.taken < BROTLI_CODE_SPACE) {
		read = brotli_read_symbol(&state->bits, &state->length_code);
		if (read < 0)
			return EINVAL;

		/* A symbol below 16 is the length of one symbol; 16 and 17 repeat. */
		if (read == 0) {
			symbol++;
			running = 0;
		} else if (read < 16) {
			brotli_lengths_add(&state->lengths, symbol, (unsigned)read);
			previous = (unsigned)read;
			symbol++;
			running = 0;
		} else {
			/* 16 has 2 extra bits and 17 has 3. */
			width = 2;
			if (read == 17)
				width = 3;
			extra = brotli_bits_read(&state->bits, width);
			if (state->bits.overrun != 0)
				return EINVAL;

			/* A repeat code just like the one before it enlarges that run's count instead of starting a new one. */
			if (running != (unsigned)read)
				tally = 0;
			before = tally;
			tally = (tally << width) + 1U + extra;

			/* The symbols added are the growth of the run's count; a new run has its whole count. */
			if (running == (unsigned)read) {
				grow = tally - before;
			} else {
				grow = tally + 2U;
			}

			/* Refuses a repeat that passes the end of the alphabet. */
			if (grow > alphabet - symbol)
				return EINVAL;

			/* A 16 gives the last nonzero length to the symbols, and a 17 leaves them out. */
			if (read == 16) {
				for (i = 0; i < grow; i++)
					brotli_lengths_add(&state->lengths, symbol + i, previous);
			}
			symbol += grow;
			running = (unsigned)read;
		}
	}

	/* Builds the code, which refuses lengths that do not fill the code space exactly. */
	error = brotli_code_build(code, &state->lengths, table);
	if (error != 0)
		return error;

	/* Succeeded: the code is ready. */
	return 0;
}

/*
 * Reads a prefix code over an alphabet, simple or complex as its first two
 * bits say (RFC 3.4, 3.5).  The code's table goes into table, which holds
 * BROTLI_TABLE_ROOM entries for the alphabet.
 */
static int
brotli_read_code(
	struct brotli_state *state,
	struct brotli_code *code,
	unsigned alphabet,
	uint16_t *table)
{
	unsigned selector;
	int error;

	/* Reads which kind of code follows. */
	selector = brotli_bits_read(&state->bits, 2);
	if (state->bits.overrun != 0)
		return EINVAL;

	/* A 1 in the selector is a simple code, and 0, 2 or 3 is a complex code that skips that many lengths. */
	if (selector == 1U) {
		error = brotli_read_simple_code(state, code, alphabet, table);
	} else {
		error = brotli_read_complex_code(state, selector, code, alphabet, table);
	}

	/* Reports whether the code was read. */
	if (error != 0)
		return error;

	/* Succeeded: the code is ready. */
	return 0;
}

/*
 * Reads a number from 1 to 256 in the variable-length code the numbers of
 * block types and trees are written in (RFC 9.2).
 */
static unsigned
brotli_read_number(
	struct brotli_bits *bits)
{
	unsigned bit;
	unsigned width;
	unsigned value;

	/* A 0 bit is the number 1. */
	bit = brotli_bits_read(bits, 1);
	if (bit == 0)
		return 1;

	/* Three bits give the width of the rest: 0 is the number 2. */
	width = brotli_bits_read(bits, 3);
	if (width == 0)
		return 2;

	/* The rest has that many bits, on top of a leading 1. */
	value = brotli_bits_read(bits, width);

	/* Succeeded: the number, one more than what was written. */
	return value + (1U << width) + 1U;
}

/*
 * Reads the window size from the start of the stream (RFC 9.1) and returns
 * the number of bits of it (10 to 24), or 0 for a size the format does not
 * have.
 */
static unsigned
brotli_read_window_bits(
	struct brotli_bits *bits)
{
	unsigned bit;
	unsigned width;
	unsigned extra;

	/* A 0 bit is 16. */
	bit = brotli_bits_read(bits, 1);
	if (bit == 0)
		return 16;

	/* A nonzero 3-bit number is 17 more than itself. */
	width = brotli_bits_read(bits, 3);
	if (width != 0)
		return 17U + width;

	/* A zero is followed by another number: 0 is 17, 1 is not allowed, the rest are 8 more than themselves. */
	extra = brotli_bits_read(bits, 3);
	if (extra == 0)
		return 17;
	if (extra == 1U)
		return 0;

	/* Succeeded: the number of bits. */
	return 8U + extra;
}

/*
 * Reads a block count with the block count code: a symbol and its extra
 * bits (RFC 6).
 */
static int
brotli_read_block_count(
	struct brotli_bits *bits,
	const struct brotli_code *code,
	uint32_t *count)
{
	int symbol;
	uint32_t extra;

	/* Reads the symbol, which names a range of counts. */
	symbol = brotli_read_symbol(bits, code);
	if (symbol < 0)
		return EINVAL;

	/* Reads where in the range the count is. */
	extra = brotli_bits_read(bits, brotli_count_extra[symbol]);
	if (bits->overrun != 0)
		return EINVAL;

	/* Succeeded: the count. */
	*count = brotli_count_base[symbol] + extra;
	return 0;
}

/*
 * Reads the part of a meta-block header that is about one category of block
 * types (RFC 9.2): the number of types and, when there is more than one, the
 * codes of the switches and the length of the first block.
 */
static int
brotli_read_block_header(
	struct brotli_state *state,
	unsigned category)
{
	struct brotli_block *block;
	int error;

	/* Reads the number of types, and starts with type 0 and 1 as the type before it. */
	block = &state->block[category];
	block->types = brotli_read_number(&state->bits);
	block->type = 0;
	block->previous_type = 1;
	block->remaining = 0;

	/* A category of one type never switches. */
	if (block->types < 2U)
		return 0;

	/* Reads the code the new types are written in, and the code of the block counts. */
	error = brotli_read_code(state, &block->type_code, block->types + 2U, block->type_table);
	if (error != 0)
		return error;
	error = brotli_read_code(state, &block->count_code, BROTLI_COUNT_ALPHABET, block->count_table);
	if (error != 0)
		return error;

	/* Reads the length of the first block. */
	error = brotli_read_block_count(&state->bits, &block->count_code, &block->remaining);
	if (error != 0)
		return error;

	/* Succeeded: the category is ready for its first block. */
	return 0;
}

/*
 * Starts the next block of a category: reads its type (0 is the type before
 * the current one, 1 is the current one plus one, and the rest are the types
 * from 0 on) and its length (RFC 6).
 */
static int
brotli_block_switch(
	struct brotli_bits *bits,
	struct brotli_block *block)
{
	unsigned next;
	uint32_t count;
	int symbol;
	int error;

	/* Reads which type the new block has. */
	symbol = brotli_read_symbol(bits, &block->type_code);
	if (symbol < 0)
		return EINVAL;

	/* Works out the type from the symbol. */
	if (symbol == 0) {
		next = block->previous_type;
	} else if (symbol == 1) {
		next = block->type + 1U;
		if (next == block->types)
			next = 0;
	} else {
		next = (unsigned)symbol - 2U;
	}

	/* Reads how long the new block is. */
	error = brotli_read_block_count(bits, &block->count_code, &count);
	if (error != 0)
		return error;

	/* Changes the category only now that the whole switch was there. */
	block->previous_type = block->type;
	block->type = next;
	block->remaining = count;

	/* Succeeded: the block has begun. */
	return 0;
}

/*
 * Reads a context map (RFC 7.3): size numbers of trees, each below trees,
 * written with a prefix code of their own, in which some symbols stand for
 * runs of zeros, and then optionally turned back from move-to-front form.
 * Returns BROTLI_CORE_INPUT when the input ends before the map does, and is
 * then called again with the same arguments once there is more.
 */
static int
brotli_read_context_map(
	struct brotli_state *state,
	unsigned trees,
	size_t size,
	unsigned char *map)
{
	int error;

	/* Reads on from the step the map is at. */
	error = brotli_read_map_steps(state, trees, size, map);
	if (error == BROTLI_CORE_INPUT)
		return error;

	/* The next map starts with its code, whether this one was read or refused. */
	state->map_step = BROTLI_MAP_CODE;
	if (error != 0)
		return error;

	/* Succeeded: the map names a tree below trees for every place. */
	return 0;
}

/*
 * The units of a context map: the runs and the code, each entry, and the last
 * bit.
 */
static int
brotli_read_map_steps(
	struct brotli_state *state,
	unsigned trees,
	size_t size,
	unsigned char *map)
{
	struct brotli_mark_place place;
	size_t run;
	unsigned runs;
	unsigned value;
	unsigned flag;
	uint32_t extra;
	int symbol;
	int error;

	if (state->map_step == BROTLI_MAP_CODE) {
		/* Reads how many symbols stand for runs (none, or 1 to 16), and the map's code. */
		brotli_unit_begin(state, &place);
		runs = 0;
		flag = brotli_bits_read(&state->bits, 1);
		if (flag != 0)
			runs = brotli_bits_read(&state->bits, 4) + 1U;

		/* The code's alphabet is the value 0, the runs, and the values 1 to trees - 1. */
		error = brotli_read_code(state, &state->map_code, trees + runs, state->map_table);
		error = brotli_unit_end(state, &place, error);
		if (error != 0)
			return error;
		state->map_runs = runs;
		state->map_filled = 0;
		state->map_step = BROTLI_MAP_ENTRIES;
	}

	/* Fills the map. */
	runs = state->map_runs;
	while (state->map_filled < size) {
		/* Reads one entry: a single zero, a run of zeros, or a nonzero value. */
		brotli_unit_begin(state, &place);
		symbol = brotli_read_symbol(&state->bits, &state->map_code);
		error = 0;
		value = 0;
		run = 1;
		if (symbol < 0) {
			error = EINVAL;
		} else if (symbol != 0 && (unsigned)symbol <= runs) {
			/* Run symbol S stands for 2 to the S zeros, and S bits more. */
			extra = brotli_bits_read(&state->bits, (unsigned)symbol);
			run = ((size_t)1 << symbol) + extra;

			/* Refuses a run that passes the end of the map. */
			if (run > size - state->map_filled)
				error = EINVAL;
		} else if (symbol != 0) {
			value = (unsigned)symbol - runs;
		}
		error = brotli_unit_end(state, &place, error);
		if (error != 0)
			return error;

		/* Writes the entry, or the run of zeros. */
		memset(map + state->map_filled, (int)value, run);
		state->map_filled += run;
	}

	/* Reads whether the values are positions in a move-to-front list. */
	brotli_unit_begin(state, &place);
	flag = brotli_bits_read(&state->bits, 1);
	error = brotli_unit_end(state, &place, 0);
	if (error != 0)
		return error;
	if (flag != 0)
		brotli_restore_recency(map, size, trees);

	/* Succeeded: the map is filled. */
	return 0;
}

/*
 * Turns the numbers of a context map that are positions in a list of the
 * trees, most recently used first, back into the trees (RFC 7.3).  Every
 * number is below trees.
 *
 * Procedure referenced: move-to-front, from J. L. Bentley, D. D. Sleator,
 * R. E. Tarjan and V. K. Wei, "A Locally Adaptive Data Compression Scheme",
 * Communications of the ACM 29(4), 1986.
 */
static void
brotli_restore_recency(
	unsigned char *map,
	size_t size,
	unsigned trees)
{
	unsigned char next[256];
	unsigned front;
	unsigned before;
	unsigned chosen;
	unsigned position;
	unsigned step;
	unsigned value;
	size_t i;

	/* The list starts in the order of the values; the last one's link is never followed. */
	for (value = 0; value < trees; value++)
		next[value] = (unsigned char)(value + 1U);
	front = 0;

	/* Replaces each position by the tree at it, and brings that tree to the front. */
	for (i = 0; i < size; i++) {
		position = map[i];

		/* The front tree stays where it is. */
		if (position == 0) {
			map[i] = (unsigned char)front;
			continue;
		}

		/* Walks to the tree before the one asked for. */
		before = front;
		for (step = 1; step < position; step++)
			before = next[before];

		/* Takes the tree out of its place and links it ahead of the front. */
		chosen = next[before];
		next[before] = next[chosen];
		next[chosen] = (unsigned char)front;
		front = chosen;
		map[i] = (unsigned char)chosen;
	}
}

/*
 * Turns a distance symbol into a distance, reading the extra bits it needs
 * (RFC 4): the first 16 symbols name one of the last four distances, plus or
 * minus a little; the next NDIRECT are the small distances themselves; the
 * rest are a range and a number in it.  A distance of zero or less is
 * EINVAL.
 */
static int
brotli_read_distance(
	struct brotli_state *state,
	unsigned symbol,
	size_t *distance)
{
	unsigned base;
	unsigned step;
	unsigned width;
	unsigned high;
	unsigned low;
	unsigned offset;
	uint32_t extra;
	int64_t value;

	/* The first 16 symbols are about the last distances. */
	if (symbol < 16U) {
		/* Symbols 0 to 3 are the last four distances as they are. */
		if (symbol < 4U) {
			*distance = state->ring[symbol];
			return 0;
		}

		/* The others are the last or the second to last, 1 to 3 more or less: 4, 5 are 1 less and 1 more, and so on. */
		if (symbol < 10U) {
			base = 0;
			step = symbol - 4U;
		} else {
			base = 1;
			step = symbol - 10U;
		}
		value = (int64_t)state->ring[base];
		if ((step & 1U) == 0) {
			value -= (int64_t)(step / 2U + 1U);
		} else {
			value += (int64_t)(step / 2U + 1U);
		}

		/* Refuses a distance of zero or less. */
		if (value <= 0)
			return EINVAL;

		/* Succeeded: the distance. */
		*distance = (size_t)value;
		return 0;
	}

	/* The next NDIRECT symbols are the distances 1 to NDIRECT. */
	if (symbol < 16U + state->ndirect) {
		*distance = (size_t)(symbol - 15U);
		return 0;
	}

	/* The rest have a range chosen by the symbol and the position in it by the extra bits. */
	offset = symbol - state->ndirect - 16U;
	width = 1U + (offset >> (state->npostfix + 1U));
	high = offset >> state->npostfix;
	low = offset & ((1U << state->npostfix) - 1U);
	extra = brotli_bits_read(&state->bits, width);
	if (state->bits.overrun != 0)
		return EINVAL;

	/*
	 * Puts the range's start, the extra bits, the low bits of the symbol and the direct distances together.
	 * The ranges come in pairs of one width: the first of width w has 2 to the w + 1, less 4, places
	 * before it, and the second follows it 2 to the w further on.  The low npostfix bits of the symbol
	 * are kept apart, as the lowest bits of the distance.
	 */
	value = (int64_t)(((2U + (high & 1U)) << width) - 4U);
	value = ((value + (int64_t)extra) << state->npostfix) + (int64_t)low + (int64_t)state->ndirect + 1;

	/* Succeeded: the distance. */
	*distance = (size_t)value;
	return 0;
}

/*
 * Turns a word of the static dictionary into bytes (RFC 8): the word and the
 * transformation come out of the word number, and prefix, changed word and
 * suffix are written to the output.  room is how many bytes the meta-block
 * has left.
 */
static int
brotli_copy_word(
	struct brotli_state *state,
	unsigned length,
	size_t word_id,
	size_t room)
{
	const struct brotli_transform *transform;
	const unsigned char *word;
	unsigned char *start;
	size_t index;
	size_t transform_id;
	size_t offset;
	size_t kept;
	size_t skipped;
	size_t total;
	unsigned bits;
	unsigned other;

	/* Refuses lengths the dictionary has no words of. */
	if (length < 4U || length > 24U)
		return EINVAL;
	bits = brotli_dictionary_bits[length];
	if (bits == 0)
		return EINVAL;

	/* Splits the word number into the word and the transformation. */
	index = word_id & (((size_t)1 << bits) - 1U);
	transform_id = word_id >> bits;
	if (transform_id >= 121U)
		return EINVAL;
	transform = &brotli_transforms[transform_id];

	/* Finds the word: the words of the shorter lengths come before it. */
	offset = 0;
	for (other = 4; other < length; other++)
		offset += (size_t)other << brotli_dictionary_bits[other];
	offset += index * length;
	word = brotli_dictionary + offset;

	/* Works out which part of the word the transformation keeps. */
	skipped = 0;
	kept = length;
	if (transform->kind >= 12U) {
		/* Omits the last bytes: all of the word when it is no longer than that. */
		if (length > (size_t)(transform->kind - 11U)) {
			kept = length - (transform->kind - 11U);
		} else {
			kept = 0;
		}
	} else if (transform->kind >= 3U) {
		/* Omits the first bytes: all of the word when it is no longer than that. */
		if (length > (size_t)(transform->kind - 2U)) {
			skipped = transform->kind - 2U;
			kept = length - skipped;
		} else {
			kept = 0;
		}
	}

	/* Refuses a result that does not fit what the meta-block and the output have left. */
	total = (size_t)transform->prefix_length + kept + transform->suffix_length;
	if (total > room)
		return EINVAL;

	/* Writes the prefix, the part of the word, and the suffix. */
	start = state->out + state->out_pos;
	memcpy(start, transform->prefix, transform->prefix_length);
	start += transform->prefix_length;
	memcpy(start, word + skipped, kept);
	if (transform->kind == 1U) {
		brotli_capitalize(start, kept, 0);
	} else if (transform->kind == 2U) {
		brotli_capitalize(start, kept, 1);
	}
	start += kept;
	memcpy(start, transform->suffix, transform->suffix_length);
	state->out_pos += total;

	/* Succeeded: the word is in the output. */
	return 0;
}

/*
 * Turns the first character of a dictionary word, or every one, to upper case
 * (RFC 8, FermentFirst and FermentAll).  A character is told from its first
 * byte to take 1, 2 or 3 bytes, and its last byte is the one changed: an
 * ASCII small letter or a second byte loses or gains bit 5, and a third byte
 * is changed by 5.  A character cut off by the end of the word is left as it
 * is; the bytes are not checked to be valid UTF-8.
 */
static void
brotli_capitalize(
	unsigned char *word,
	size_t length,
	int every)
{
	size_t at;
	size_t width;
	unsigned flip;

	/* Goes through the word a character at a time. */
	at = 0;
	while (at < length) {
		/* The first byte tells the width, and what the changed byte is changed by. */
		if (word[at] < 0xc0U) {
			width = 1;
			flip = 0;
			if (word[at] >= 0x61U && word[at] <= 0x7aU)
				flip = 0x20U;
		} else if (word[at] < 0xe0U) {
			width = 2;
			flip = 0x20U;
		} else {
			width = 3;
			flip = 0x05U;
		}

		/* Changes the last byte of a whole character. */
		if (width <= length - at)
			word[at + width - 1U] ^= (unsigned char)flip;

		/* Stops after the first character when only that one is asked for. */
		at += width;
		if (every == 0)
			break;
	}
}

/*
 * Fills the tables that give the context of a literal in the UTF8 and Signed
 * modes (RFC 7.1) from the class of each byte: utf8_last and utf8_before for
 * the last byte and the one before it, and signed_class for either of them.
 * They are the classes behind the RFC's Lut0, Lut1 and Lut2.
 */
static void
brotli_fill_contexts(
	struct brotli_state *state)
{
	unsigned byte;
	unsigned last;
	unsigned before;
	unsigned magnitude;
	unsigned folded;
	size_t i;

	/* Works out the three classes of every byte value. */
	for (byte = 0; byte < 256U; byte++) {
		/*
		 * The UTF8 mode takes a class from the range the byte lies in: from the top, the lead
		 * bytes of longer characters and of two byte ones, continuation bytes, control bytes,
		 * the space, digits, capital letters, small letters, and the punctuation marks between.
		 */
		if (byte >= 0xe0U) {
			last = 2U + (byte & 1U);
			before = 2;
		} else if (byte >= 0xc0U) {
			last = 2U + (byte & 1U);
			before = 0;
		} else if (byte >= 0x80U) {
			last = byte & 1U;
			before = 0;
		} else if (byte < 0x20U || byte == 0x7fU) {
			last = 0;
			before = 0;
		} else if (byte == 0x20U) {
			last = 8;
			before = 0;
		} else if (byte >= 0x30U && byte <= 0x39U) {
			last = 44;
			before = 2;
		} else if (byte >= 0x41U && byte <= 0x5aU) {
			last = 52;
			before = 2;
		} else if (byte >= 0x61U && byte <= 0x7aU) {
			last = 60;
			before = 3;
		} else {
			last = 12;
			before = 1;
		}

		/* Tab, line feed and carriage return count as white space. */
		if (byte == 0x09U || byte == 0x0aU || byte == 0x0dU)
			last = 4;

		/* A vowel has the class 4 below that of the other letters of its case. */
		if (last == 52U || last == 60U) {
			folded = byte | 0x20U;
			if (folded == 'a' ||
			    folded == 'e' ||
			    folded == 'i' ||
			    folded == 'o' ||
			    folded == 'u')
				last -= 4U;
		}

		/* Some marks have a class of their own. */
		for (i = 0; i < sizeof(brotli_marks) / sizeof(brotli_marks[0]); i++) {
			if (brotli_marks[i].byte == byte)
				last = brotli_marks[i].value;
		}

		/* The Signed mode sorts bytes by their size as a signed number, from 0 to 7. */
		if (byte == 0) {
			magnitude = 0;
		} else if (byte < 16U) {
			magnitude = 1;
		} else if (byte < 64U) {
			magnitude = 2;
		} else if (byte < 128U) {
			magnitude = 3;
		} else if (byte < 192U) {
			magnitude = 4;
		} else if (byte < 240U) {
			magnitude = 5;
		} else if (byte < 255U) {
			magnitude = 6;
		} else {
			magnitude = 7;
		}

		/* Records the classes of the byte. */
		state->utf8_last[byte] = (unsigned char)last;
		state->utf8_before[byte] = (unsigned char)before;
		state->signed_class[byte] = (unsigned char)magnitude;
	}
}

/*
 * Gives back the codes of the meta-block, when there are any.
 */
static void
brotli_release(
	struct brotli_state *state)
{
	/* The array of codes. */
	if (state->literal_codes != NULL)
		state->give(state->opaque, state->literal_codes);
	state->literal_codes = NULL;

	/* The pool their tables are in. */
	if (state->pool != NULL)
		state->give(state->opaque, state->pool);
	state->pool = NULL;
}

/*
 * Remembers where the bit reader is at the start of a unit.
 */
static void
brotli_unit_begin(
	const struct brotli_state *state,
	struct brotli_mark_place *place)
{
	/* The bits still to be read are these three. */
	place->pos = state->bits.pos;
	place->acc = state->bits.acc;
	place->count = state->bits.count;
}

/*
 * Ends a unit that was read with the error error.  When the input ended inside
 * it, whatever the reading made of the zeros that stood in for the rest, the
 * reader goes back to the unit's start and BROTLI_CORE_INPUT is returned
 * (EINVAL when no more input follows).
 */
static int
brotli_unit_end(
	struct brotli_state *state,
	const struct brotli_mark_place *place,
	int error)
{
	/* Looks at the end of the input first: it is why a unit may seem damaged. */
	if (state->bits.overrun != 0) {
		/* A stream with no more input ended too early. */
		if (state->bits.final != 0)
			return EINVAL;

		/* Goes back, to read the unit again once there is more. */
		state->bits.pos = place->pos;
		state->bits.acc = place->acc;
		state->bits.count = place->count;
		state->bits.overrun = 0;
		return BROTLI_CORE_INPUT;
	}

	/* Reports what was wrong with what was read. */
	if (error != 0)
		return error;

	/* Succeeded: the unit was all there. */
	return 0;
}

/*
 * Reads a block switch of a category as a unit of its own.
 */
static int
brotli_switch_unit(
	struct brotli_state *state,
	struct brotli_block *block)
{
	struct brotli_mark_place place;
	int error;

	/* The switch changes the category only when all of it was there. */
	brotli_unit_begin(state, &place);
	error = brotli_block_switch(&state->bits, block);
	error = brotli_unit_end(state, &place, error);
	if (error != 0)
		return error;

	/* Succeeded: the new block has begun. */
	return 0;
}

/*
 * Reads the start of a meta-block (RFC 9.2): whether it is the last, and what
 * it holds.
 */
static int
brotli_read_header(
	struct brotli_bits *bits,
	struct brotli_header *header)
{
	unsigned digits;
	uint32_t value;
	int error;

	memset(header, 0, sizeof(*header));

	/* Reads whether it is the last one, and whether that one is empty, which ends the stream. */
	header->last = brotli_bits_read(bits, 1);
	if (header->last != 0)
		header->last_empty = brotli_bits_read(bits, 1);
	if (bits->overrun != 0)
		return EINVAL;
	if (header->last_empty != 0)
		return 0;

	/* Reads how many hexadecimal digits the length has: 11 is none, and then the meta-block is metadata. */
	digits = brotli_bits_read(bits, 2);
	if (bits->overrun != 0)
		return EINVAL;
	if (digits == 3U) {
		header->metadata = 1;
		error = brotli_read_metadata_header(bits, &header->length);
		if (error != 0)
			return error;
		return 0;
	}

	/* Reads the length (one less than it is), whose last digit is not zero when it has five or six. */
	digits += 4U;
	value = brotli_bits_read(bits, 4U * digits);
	if (bits->overrun != 0)
		return EINVAL;
	if (digits > 4U && (value >> (4U * (digits - 1U))) == 0)
		return EINVAL;
	header->length = (size_t)value + 1U;

	/* A meta-block that is not the last may be uncompressed: its bytes follow the next byte boundary. */
	if (header->last == 0)
		header->uncompressed = brotli_bits_read(bits, 1);
	if (bits->overrun != 0)
		return EINVAL;
	if (header->uncompressed != 0) {
		error = brotli_bits_align(bits);
		if (error != 0)
			return error;
	}

	/* Succeeded: the header is read. */
	return 0;
}

/*
 * Reads the rest of the header of a meta-block that carries metadata (RFC
 * 9.2): a reserved bit, the number of bytes the length takes, the length, and
 * the padding to a byte boundary.  *length is the bytes of metadata.
 */
static int
brotli_read_metadata_header(
	struct brotli_bits *bits,
	size_t *length)
{
	unsigned reserved;
	unsigned width;
	uint32_t skip;
	int error;

	/* Reads the reserved bit, which must be zero, and how many bytes the length has. */
	reserved = brotli_bits_read(bits, 1);
	width = brotli_bits_read(bits, 2);
	if (reserved != 0)
		return EINVAL;

	/* Reads the length (one less than it is), which has no zero last byte. */
	skip = 0;
	if (width != 0) {
		skip = brotli_bits_read(bits, 8U * width);
		if (bits->overrun != 0)
			return EINVAL;
		if (width > 1U && (skip >> (8U * (width - 1U))) == 0)
			return EINVAL;
		skip += 1U;
	}

	/* Skips the padding. */
	error = brotli_bits_align(bits);
	if (error != 0)
		return error;

	/* Succeeded: the metadata follows. */
	*length = skip;
	return 0;
}

/*
 * Reads the window size, which limits how far back a reference may go.
 */
static int
brotli_run_window(
	struct brotli_state *state)
{
	struct brotli_mark_place place;
	unsigned window_bits;
	int error;

	/* Reads it, and refuses a size the format does not have. */
	brotli_unit_begin(state, &place);
	window_bits = brotli_read_window_bits(&state->bits);
	error = 0;
	if (window_bits == 0)
		error = EINVAL;
	error = brotli_unit_end(state, &place, error);
	if (error != 0)
		return error;

	/* Succeeded: the meta-blocks follow. */
	state->window = ((size_t)1 << window_bits) - 16U;
	state->phase = BROTLI_PHASE_HEADER;
	return 0;
}

/*
 * Reads the start of a meta-block and goes to the phase its contents have.
 */
static int
brotli_run_header(
	struct brotli_state *state)
{
	struct brotli_mark_place place;
	struct brotli_header header;
	int error;

	/* Reads the header as one unit. */
	brotli_unit_begin(state, &place);
	error = brotli_read_header(&state->bits, &header);
	error = brotli_unit_end(state, &place, error);
	if (error != 0)
		return error;

	/* Keeps what the meta-block is. */
	state->last = header.last;
	state->meta_left = header.length;

	/* Goes on with what follows the header. */
	if (header.last_empty != 0) {
		state->phase = BROTLI_PHASE_END;
	} else if (header.metadata != 0) {
		state->phase = BROTLI_PHASE_SKIP;
	} else if (header.uncompressed != 0) {
		state->phase = BROTLI_PHASE_RAW;
	} else {
		state->category = 0;
		state->phase = BROTLI_PHASE_TYPES;
	}

	/* Succeeded: the header is behind. */
	return 0;
}

/*
 * Drops the metadata, as much of it as the input has.
 */
static int
brotli_run_skip(
	struct brotli_state *state)
{
	size_t there;
	size_t take;

	/* The bytes at hand are those in the accumulator and those still in the input. */
	there = (state->bits.count >> 3) + (state->bits.size - state->bits.pos);
	take = state->meta_left;
	if (take > there)
		take = there;
	brotli_bits_take(&state->bits, NULL, take);
	state->meta_left -= take;

	/* The meta-block ends with its last byte. */
	if (state->meta_left == 0) {
		state->phase = BROTLI_PHASE_NEXT;
		return 0;
	}

	/* A stream with no more input ended too early. */
	if (state->bits.final != 0)
		return EINVAL;
	return BROTLI_CORE_INPUT;
}

/*
 * Copies the bytes of an uncompressed meta-block to the output, as many as the
 * input has and the output has room for.
 */
static int
brotli_run_raw(
	struct brotli_state *state)
{
	size_t room;
	size_t there;
	size_t take;

	/* The meta-block ends with its last byte. */
	if (state->meta_left == 0) {
		state->phase = BROTLI_PHASE_NEXT;
		return 0;
	}

	/* Stops when the output is full. */
	room = state->out_size - state->out_pos;
	if (room == 0)
		return BROTLI_CORE_OUTPUT;

	/* Stops when the input is used up. */
	there = (state->bits.count >> 3) + (state->bits.size - state->bits.pos);
	if (there == 0) {
		if (state->bits.final != 0)
			return EINVAL;
		return BROTLI_CORE_INPUT;
	}

	/* Copies the smallest of the three amounts. */
	take = state->meta_left;
	if (take > room)
		take = room;
	if (take > there)
		take = there;
	brotli_bits_take(&state->bits, state->out + state->out_pos, take);
	state->out_pos += take;
	state->meta_left -= take;

	/* Succeeded: more of the meta-block is in the output. */
	return 0;
}

/*
 * Reads the block types of the three categories, one unit each.
 */
static int
brotli_run_types(
	struct brotli_state *state)
{
	struct brotli_mark_place place;
	int error;

	/* Reads the categories that are not read yet. */
	while (state->category < 3U) {
		brotli_unit_begin(state, &place);
		error = brotli_read_block_header(state, state->category);
		error = brotli_unit_end(state, &place, error);
		if (error != 0)
			return error;
		state->category++;
	}

	/* Succeeded: the parameters follow. */
	state->phase = BROTLI_PHASE_PARAMETERS;
	return 0;
}

/*
 * Reads the distance parameters, the context mode of each literal block type
 * and the number of literal trees.
 */
static int
brotli_run_parameters(
	struct brotli_state *state)
{
	struct brotli_mark_place place;
	unsigned npostfix;
	unsigned ndirect;
	unsigned trees;
	unsigned i;
	int error;

	/* The low bits kept apart, and the number of direct distances. */
	brotli_unit_begin(state, &place);
	npostfix = brotli_bits_read(&state->bits, 2);
	ndirect = brotli_bits_read(&state->bits, 4) << npostfix;

	/* The context mode of each literal block type. */
	for (i = 0; i < state->block[BROTLI_BLOCK_LITERAL].types; i++)
		state->context_mode[i] = (unsigned char)brotli_bits_read(&state->bits, 2);

	/* The number of trees of literals. */
	trees = brotli_read_number(&state->bits);
	error = brotli_unit_end(state, &place, 0);
	if (error != 0)
		return error;
	state->npostfix = npostfix;
	state->ndirect = ndirect;
	state->literal_trees = trees;

	/* A map is written only for more than one tree; tree 0 is for all otherwise. */
	if (trees >= 2U) {
		state->phase = BROTLI_PHASE_LITERAL_MAP;
	} else {
		memset(state->literal_map, 0, sizeof(state->literal_map));
		state->phase = BROTLI_PHASE_DISTANCE_TREES;
	}

	/* Succeeded: the parameters are kept. */
	return 0;
}

/*
 * Reads the map from a literal block type and context to a tree, or the one
 * from a distance block type and context, as the phase says.
 */
static int
brotli_run_map(
	struct brotli_state *state)
{
	size_t size;
	int error;

	/* The literal map has 64 contexts for every block type, and the distance map 4. */
	if (state->phase == BROTLI_PHASE_LITERAL_MAP) {
		size = 64U * (size_t)state->block[BROTLI_BLOCK_LITERAL].types;
		error = brotli_read_context_map(state, state->literal_trees, size, state->literal_map);
	} else {
		size = 4U * (size_t)state->block[BROTLI_BLOCK_DISTANCE].types;
		error = brotli_read_context_map(state, state->distance_trees, size, state->distance_map);
	}
	if (error != 0)
		return error;

	/* Succeeded: the distance trees follow the literal map, and the prefix codes the distance map. */
	if (state->phase == BROTLI_PHASE_LITERAL_MAP) {
		state->phase = BROTLI_PHASE_DISTANCE_TREES;
	} else {
		state->phase = BROTLI_PHASE_CODES;
	}
	return 0;
}

/*
 * Reads the number of distance trees.
 */
static int
brotli_run_distance_trees(
	struct brotli_state *state)
{
	struct brotli_mark_place place;
	unsigned trees;
	int error;

	/* Reads the number as one unit. */
	brotli_unit_begin(state, &place);
	trees = brotli_read_number(&state->bits);
	error = brotli_unit_end(state, &place, 0);
	if (error != 0)
		return error;
	state->distance_trees = trees;

	/* A map is written only for more than one tree; tree 0 is for all otherwise. */
	if (trees >= 2U) {
		state->phase = BROTLI_PHASE_DISTANCE_MAP;
	} else {
		memset(state->distance_map, 0, sizeof(state->distance_map));
		state->phase = BROTLI_PHASE_CODES;
	}

	/* Succeeded: the number is kept. */
	return 0;
}

/*
 * Gets the memory for the prefix codes of a meta-block: the literal codes, the
 * insert-and-copy length codes and the distance codes (RFC 9.2), in one array,
 * and a pool for their tables that lasts until the meta-block is done.
 */
static int
brotli_start_codes(
	struct brotli_state *state)
{
	size_t literal_count;
	size_t insert_count;
	size_t distance_count;
	size_t distance_alphabet;
	size_t pool_size;
	size_t array_size;

	/* Works out how many codes of each kind there are, and how many entries the pool needs at most. */
	literal_count = state->literal_trees;
	insert_count = state->block[BROTLI_BLOCK_INSERT].types;
	distance_count = state->distance_trees;
	distance_alphabet = 16U + (size_t)state->ndirect + ((size_t)48 << state->npostfix);
	pool_size = literal_count * BROTLI_TABLE_ROOM((size_t)256U) +
		    insert_count * BROTLI_TABLE_ROOM((size_t)704U) +
		    distance_count * BROTLI_TABLE_ROOM(distance_alphabet);

	/* Gets the array of codes. */
	array_size = (literal_count + insert_count + distance_count) * sizeof(*state->literal_codes);
	state->literal_codes = state->get(state->opaque, array_size);
	if (state->literal_codes == NULL)
		return ENOMEM;
	state->insert_codes = state->literal_codes + literal_count;
	state->distance_codes = state->insert_codes + insert_count;

	/* Gets the pool their tables are in. */
	state->pool = state->get(state->opaque, pool_size * sizeof(*state->pool));
	if (state->pool == NULL)
		return ENOMEM;
	state->pool_used = 0;
	state->code_index = 0;
	state->code_total = literal_count + insert_count + distance_count;

	/* Succeeded: the codes can be read. */
	return 0;
}

/*
 * Reads the prefix codes of a meta-block, one unit each.
 */
static int
brotli_run_codes(
	struct brotli_state *state)
{
	struct brotli_mark_place place;
	struct brotli_code *code;
	unsigned alphabet;
	size_t literal_count;
	size_t insert_count;
	int error;

	/* Gets the memory once for the meta-block. */
	if (state->literal_codes == NULL) {
		error = brotli_start_codes(state);
		if (error != 0)
			return error;
	}
	literal_count = state->literal_trees;
	insert_count = state->block[BROTLI_BLOCK_INSERT].types;

	/* Reads the codes that are not read yet, in the order of the array. */
	while (state->code_index < state->code_total) {
		/* The alphabet depends on the kind of the code. */
		if (state->code_index < literal_count) {
			alphabet = 256U;
		} else if (state->code_index < literal_count + insert_count) {
			alphabet = 704U;
		} else {
			alphabet = 16U + state->ndirect + (48U << state->npostfix);
		}

		/* Reads the code into the array and its table into the pool. */
		code = &state->literal_codes[state->code_index];
		brotli_unit_begin(state, &place);
		error = brotli_read_code(state, code, alphabet, state->pool + state->pool_used);
		error = brotli_unit_end(state, &place, error);
		if (error != 0)
			return error;
		state->pool_used += code->size;
		state->code_index++;
	}

	/* Succeeded: the commands follow. */
	state->phase = BROTLI_PHASE_COMMAND;
	return 0;
}

/*
 * Decodes the commands of a compressed meta-block (RFC 9.3): each is an
 * insert-and-copy length, that many literals, and a distance (explicit or the
 * last one), and the meta-block ends when its length is reached.
 */
static int
brotli_run_commands(
	struct brotli_state *state)
{
	int error;

	/*
	 * Does the parts of one command after another until the meta-block is
	 * done.  Each part falls through to the one that follows it, so that a
	 * whole command runs without going round the switch.
	 */
	for (;;) {
		error = 0;

		/* Does the part the command is at, and those after it. */
		switch (state->phase) {
		case BROTLI_PHASE_COMMAND:
			error = brotli_run_command(state);
			if (error != 0)
				return error;
			/* fall through */
		case BROTLI_PHASE_LITERALS:
			error = brotli_run_literals(state);
			if (error != 0)
				return error;
			if (state->phase != BROTLI_PHASE_DISTANCE)
				break;
			/* fall through */
		case BROTLI_PHASE_DISTANCE:
			error = brotli_run_distance(state);
			if (error != 0)
				return error;
			if (state->phase != BROTLI_PHASE_COPY)
				break;
			/* fall through */
		case BROTLI_PHASE_COPY:
			error = brotli_run_copy(state);
			break;
		case BROTLI_PHASE_WORD:
			error = brotli_run_word(state);
			break;
		default:
			/* The meta-block is done. */
			return 0;
		}
		if (error != 0)
			return error;
	}
}

/*
 * Reads the insert-and-copy length of a command.
 */
static int
brotli_run_command(
	struct brotli_state *state)
{
	struct brotli_mark_place place;
	struct brotli_block *block;
	uint32_t insert_length;
	uint32_t copy_length;
	unsigned cell;
	unsigned insert_code;
	unsigned copy_code;
	int symbol;
	int error;

	/* Starts a new block of insert-and-copy lengths when the last one is used up. */
	block = &state->block[BROTLI_BLOCK_INSERT];
	if (block->types >= 2U && block->remaining == 0) {
		error = brotli_switch_unit(state, block);
		if (error != 0)
			return error;
	}

	/* Reads the insert-and-copy length symbol and the extra bits of the two lengths. */
	state->command_bit = brotli_bits_consumed(&state->bits);
	brotli_unit_begin(state, &place);
	symbol = brotli_read_symbol(&state->bits, &state->insert_codes[block->type]);
	insert_length = 0;
	copy_length = 0;
	cell = 0;
	error = EINVAL;
	if (symbol >= 0) {
		/* Splits the symbol into an insert length code and a copy length code. */
		cell = (unsigned)symbol >> 6;
		insert_code = brotli_cell_insert[cell] + (((unsigned)symbol >> 3) & 7U);
		copy_code = brotli_cell_copy[cell] + ((unsigned)symbol & 7U);

		/* Reads the extra bits and works the lengths out. */
		insert_length = brotli_insert_base[insert_code] + brotli_bits_read(&state->bits, brotli_insert_extra[insert_code]);
		copy_length = brotli_copy_base[copy_code] + brotli_bits_read(&state->bits, brotli_copy_extra[copy_code]);
		error = 0;
	}
	error = brotli_unit_end(state, &place, error);
	if (error != 0)
		return error;

	/* Refuses an insert longer than the meta-block has left. */
	if (insert_length > state->meta_left)
		return EINVAL;

	/* Counts the command in its block, and keeps what it asks for. */
	if (block->types >= 2U)
		block->remaining--;
	state->insert_length = insert_length;
	state->insert_left = insert_length;
	state->copy_length = copy_length;
	state->implicit = 0;
	if (cell < 2U)
		state->implicit = 1;
	state->phase = BROTLI_PHASE_LITERALS;

	/* Succeeded: the literals follow. */
	return 0;
}

/*
 * Finds the tree of the literal at position of the output, from the two bytes
 * before it in the context mode of the block type, and the context map.
 */
static __inline unsigned
brotli_literal_tree(
	const struct brotli_state *state,
	unsigned type,
	size_t position)
{
	unsigned previous;
	unsigned before_previous;
	unsigned context;
	unsigned mode;

	/* Takes the two bytes before this one, or 0 where there are none. */
	previous = 0;
	before_previous = 0;
	if (position > 0)
		previous = state->out[position - 1U];
	if (position > 1U)
		before_previous = state->out[position - 2U];

	/* Makes the context of them in the mode of the block type. */
	mode = state->context_mode[type];
	if (mode == 0) {
		context = previous & 0x3fU;
	} else if (mode == 1U) {
		context = previous >> 2;
	} else if (mode == 2U) {
		context = state->utf8_last[previous] | state->utf8_before[before_previous];
	} else {
		context = ((unsigned)state->signed_class[previous] << 3) | state->signed_class[before_previous];
	}

	/* Succeeded: the tree the context map names. */
	return state->literal_map[64U * type + context];
}

/*
 * Reads literals while the input holds more than enough bytes for one, so that
 * the end of the input need not be looked for.
 */
static int
brotli_read_literals_ahead(
	struct brotli_state *state)
{
	struct brotli_block *block;
	size_t position;
	size_t run;
	size_t i;
	unsigned tree;
	int symbol;
	int error;

	/* Reads no more literals than the command has and the output has room for. */
	block = &state->block[BROTLI_BLOCK_LITERAL];
	position = state->out_pos;
	run = state->insert_left;
	if (run > state->out_size - position)
		run = state->out_size - position;

	/* Reads the literals, each with the code its two previous bytes and the block type pick. */
	for (i = 0; i < run; i++) {
		if (state->bits.size - state->bits.pos < BROTLI_LITERAL_AHEAD)
			break;

		/* Starts a new block of literals when the last one is used up. */
		if (block->types >= 2U) {
			if (block->remaining == 0) {
				error = brotli_block_switch(&state->bits, block);
				if (error != 0)
					return error;
			}
			block->remaining--;
		}

		/* Reads the literal with the tree of its context. */
		tree = brotli_literal_tree(state, block->type, position);
		symbol = brotli_read_symbol(&state->bits, &state->literal_codes[tree]);
		if (symbol < 0)
			return EINVAL;
		state->out[position] = (unsigned char)symbol;
		position++;
	}

	/* Keeps how far the literals came. */
	state->insert_left -= (uint32_t)i;
	state->meta_left -= i;
	state->out_pos = position;

	/* Succeeded: the literals that could be read at once are in the output. */
	return 0;
}

/*
 * Reads the literals of a command.
 */
static int
brotli_run_literals(
	struct brotli_state *state)
{
	struct brotli_mark_place place;
	struct brotli_block *block;
	unsigned tree;
	int symbol;
	int error;

	/* Reads as many as the input surely holds. */
	error = brotli_read_literals_ahead(state);
	if (error != 0)
		return error;

	/* Reads the last ones of the input one unit at a time. */
	block = &state->block[BROTLI_BLOCK_LITERAL];
	while (state->insert_left > 0) {
		if (state->out_pos >= state->out_size)
			return BROTLI_CORE_OUTPUT;

		/* Starts a new block of literals when the last one is used up. */
		if (block->types >= 2U && block->remaining == 0) {
			error = brotli_switch_unit(state, block);
			if (error != 0)
				return error;
		}

		/* Reads the literal. */
		brotli_unit_begin(state, &place);
		tree = brotli_literal_tree(state, block->type, state->out_pos);
		symbol = brotli_read_symbol(&state->bits, &state->literal_codes[tree]);
		error = 0;
		if (symbol < 0)
			error = EINVAL;
		error = brotli_unit_end(state, &place, error);
		if (error != 0)
			return error;

		/* Counts it in its block and puts it in the output. */
		if (block->types >= 2U)
			block->remaining--;
		state->out[state->out_pos] = (unsigned char)symbol;
		state->out_pos++;
		state->insert_left--;
		state->meta_left--;
	}

	/* The meta-block ends when the literals filled it: the copy length is then of no use. */
	if (state->meta_left == 0) {
		state->phase = BROTLI_PHASE_NEXT;
		return 0;
	}

	/* Succeeded: the distance follows. */
	state->phase = BROTLI_PHASE_DISTANCE;
	return 0;
}

/*
 * Reads the distance of a command: the last one again, or one written with the
 * code the copy length and the block type pick.  It is a copy from the output
 * when the output goes back that far, and a word of the dictionary otherwise.
 */
static int
brotli_run_distance(
	struct brotli_state *state)
{
	struct brotli_mark_place place;
	struct brotli_block *block;
	size_t max_distance;
	size_t distance;
	unsigned context;
	unsigned tree;
	int symbol;
	int error;
	int push;

	push = 0;
	distance = state->ring[0];
	if (state->implicit == 0) {
		/* Starts a new block of distances when the last one is used up. */
		block = &state->block[BROTLI_BLOCK_DISTANCE];
		if (block->types >= 2U && block->remaining == 0) {
			error = brotli_switch_unit(state, block);
			if (error != 0)
				return error;
		}

		/* Picks the tree by the copy length: 2, 3, 4, or more. */
		context = 3;
		if (state->copy_length < 5U)
			context = state->copy_length - 2U;
		tree = state->distance_map[4U * block->type + context];

		/* Reads the distance symbol and works the distance out from it. */
		brotli_unit_begin(state, &place);
		symbol = brotli_read_symbol(&state->bits, &state->distance_codes[tree]);
		error = EINVAL;
		if (symbol >= 0)
			error = brotli_read_distance(state, (unsigned)symbol, &distance);
		error = brotli_unit_end(state, &place, error);
		if (error != 0)
			return error;

		/* Counts it in its block; symbol 0, the last distance, is not remembered again. */
		if (block->types >= 2U)
			block->remaining--;
		if (symbol != 0)
			push = 1;
	}

	/* The furthest back a reference may go is the window, or all of the output so far. */
	max_distance = state->window;
	if (state->out_pos < max_distance)
		max_distance = state->out_pos;

	/* A distance within reach copies from the output; one beyond names a word of the static dictionary. */
	if (distance <= max_distance) {
		/* Refuses a copy longer than the meta-block has left. */
		if (state->copy_length > state->meta_left)
			return EINVAL;
		state->copy_distance = distance;
		state->copy_left = state->copy_length;
		state->phase = BROTLI_PHASE_COPY;
	} else {
		/* A word is not remembered. */
		push = 0;
		state->word_id = distance - max_distance - 1U;
		state->phase = BROTLI_PHASE_WORD;
	}

	/* Remembers the distance among the last four. */
	if (push != 0) {
		state->ring[3] = state->ring[2];
		state->ring[2] = state->ring[1];
		state->ring[1] = state->ring[0];
		state->ring[0] = distance;
	}

	/* Succeeded: the copy or the word follows. */
	return 0;
}

/*
 * Copies from the output, the bytes it writes being readable at once, as far as
 * the output has room.
 */
static int
brotli_run_copy(
	struct brotli_state *state)
{
	unsigned char *out;
	size_t take;
	size_t source;
	size_t i;

	/* Stops when the output is full. */
	take = state->copy_left;
	if (take > state->out_size - state->out_pos)
		take = state->out_size - state->out_pos;
	if (take == 0)
		return BROTLI_CORE_OUTPUT;

	/* The source is found anew, as the output may have been moved since the copy began. */
	out = state->out;
	source = state->out_pos - state->copy_distance;
	if (state->copy_distance >= take) {
		memcpy(out + state->out_pos, out + source, take);
	} else {
		/* A copy that reaches into what it writes repeats it, a byte at a time. */
		for (i = 0; i < take; i++)
			out[state->out_pos + i] = out[source + i];
	}
	state->out_pos += take;
	state->meta_left -= take;
	state->copy_left -= (uint32_t)take;

	/* Stops with the rest of the copy still to be written. */
	if (state->copy_left != 0)
		return 0;

	/* Succeeded: the command is done. */
	return brotli_end_command(state);
}

/*
 * Writes the word of the static dictionary the command names.
 */
static int
brotli_run_word(
	struct brotli_state *state)
{
	size_t needed;
	size_t before;
	int error;

	/* Waits for the room the longest word, or what the meta-block has left, may take. */
	needed = BROTLI_WORD_ROOM;
	if (needed > state->meta_left)
		needed = state->meta_left;
	if (state->out_size - state->out_pos < needed)
		return BROTLI_CORE_OUTPUT;

	/* Writes the word. */
	before = state->out_pos;
	error = brotli_copy_word(state, state->copy_length, state->word_id, state->meta_left);
	if (error != 0)
		return error;
	state->meta_left -= state->out_pos - before;

	/*
	 * Only a word can leave a command without a byte written.  Such a command, when it also read no
	 * bits and nothing counts down between commands, would be repeated for ever and is refused.  A
	 * block of insert-and-copy lengths or of distances that counts its commands makes it a step
	 * towards the next block switch, which does read bits.
	 */
	if (state->out_pos == before &&
	    state->insert_length == 0 &&
	    state->block[BROTLI_BLOCK_INSERT].types < 2U &&
	    state->block[BROTLI_BLOCK_DISTANCE].types < 2U &&
	    brotli_bits_consumed(&state->bits) == state->command_bit)
		return EINVAL;

	/* Succeeded: the command is done. */
	return brotli_end_command(state);
}

/*
 * Ends a command that has a copy or a word, and goes on with the next one or,
 * when the meta-block's bytes are all there, the next meta-block.
 */
static int
brotli_end_command(
	struct brotli_state *state)
{
	/* The meta-block is done. */
	if (state->meta_left == 0) {
		state->phase = BROTLI_PHASE_NEXT;
		return 0;
	}

	/* Succeeded: the next command follows. */
	state->phase = BROTLI_PHASE_COMMAND;
	return 0;
}

/*
 * Ends a meta-block: gives back its codes and goes on with the next one, or
 * with the end of the stream after the last.
 */
static int
brotli_run_next(
	struct brotli_state *state)
{
	/* Gives the codes of the meta-block back. */
	brotli_release(state);

	/* Goes to the next header, or to the end. */
	if (state->last != 0) {
		state->phase = BROTLI_PHASE_END;
	} else {
		state->phase = BROTLI_PHASE_HEADER;
	}

	/* Succeeded: the meta-block is behind. */
	return 0;
}

/*
 * Ends the stream: the rest of its last byte is zeros.
 */
static int
brotli_run_end(
	struct brotli_state *state)
{
	int error;

	/* Refuses bits that are not zero in the rest of the last byte. */
	error = brotli_bits_align(&state->bits);
	if (error != 0)
		return error;

	/* Succeeded: the stream is decoded. */
	state->phase = BROTLI_PHASE_DONE;
	return 0;
}
