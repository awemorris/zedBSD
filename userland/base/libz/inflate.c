/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * inflate: the decompression of libz.  A deflate stream (RFC 1951)
 * -- stored, fixed-Huffman and dynamic-Huffman blocks -- in a zlib wrapper
 * (RFC 1950, its Adler-32 checked) or raw.
 *
 * It is a resumable state machine.  Whatever amount of input and room for
 * output a call is given, inflate() decodes as far as they allow, keeps
 * its place in the stream in the state, and goes on from there at the next
 * call, so the memory it needs does not depend on the size of the stream:
 * the state, the 32 KiB window of the last bytes it produced (RFC 1951
 * 3.2.5 limits a distance to 32768) and the Huffman tables of the block it
 * is in.  inflate() allocates nothing; the window is allocated when the
 * stream is initialized.  The Huffman tables are built and looked up by
 * inflate-huffman.h and inflate-huffman.c; this file reads the bits.
 *
 * The bits of the input, least significant first (RFC 1951 3.1.1), are
 * gathered in a 32-bit holder.  A byte is taken from next_in only when
 * the bits a step needs are not already in the holder, and a byte taken is
 * never given back (it stays in the holder for the next call).  So no
 * byte after the end of the stream is ever taken, and at Z_STREAM_END
 * next_in and avail_in designate the first byte after the stream (as zlib
 * documents for inflate), which is what a gzip reader needs to find the
 * trailer and the next member.
 *
 * Work that needs no room for output is done even when avail_out is 0: the
 * end of a block, the header of the next one and the zlib trailer.  A
 * caller whose output buffer is exactly the size of the data (uncompress)
 * therefore reaches the end of the stream.
 *
 * Return values: Z_STREAM_END once the stream is complete (at every call
 * after that too), Z_DATA_ERROR for an invalid stream (at every call after
 * that too), Z_OK if the call took input or produced output, and
 * Z_BUF_ERROR if it could do neither (as zlib documents for inflate).  The
 * flush argument does not change that.
 *
 * It is written to be read, not to be fast.
 */

#include <zlib/zlib.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "inflate-huffman.h"

/*
 * The most literal/length codes a dynamic block gives lengths for (RFC 1951
 * 3.2.7), the distance codes that occur, the distance codes that take part in
 * the code construction (3.2.6), and the symbols of the code that a dynamic
 * block writes its code lengths in (3.2.7).
 */
#define INFLATE_LITERAL_CODES		286
#define INFLATE_DISTANCES		30
#define INFLATE_DISTANCE_SYMBOLS	32
#define INFLATE_CODE_LENGTHS		19

/* The window: the last 32768 bytes produced, the farthest a distance reaches (RFC 1951 3.2.5). */
#define INFLATE_WINDOW_SIZE	32768U
#define INFLATE_WINDOW_MASK	32767U

/*
 * The room for the code lengths of a block: the larger of what a dynamic block
 * can give (both alphabets in one sequence, RFC 1951 3.2.7) and what the
 * fixed literal/length code takes (3.2.6).
 */
#define INFLATE_DYNAMIC_LENGTHS	(INFLATE_LITERAL_CODES + INFLATE_DISTANCE_SYMBOLS)
#define INFLATE_LENGTHS_MAX	\
	(INFLATE_DYNAMIC_LENGTHS > INFLATE_HUFFMAN_SYMBOLS ? \
	 INFLATE_DYNAMIC_LENGTHS : INFLATE_HUFFMAN_SYMBOLS)

/*
 * Where the decoder is in the stream.  Each mode is one step of RFC 1951
 * or RFC 1950; a step that cannot finish for want of input or output
 * leaves the mode as it is.
 */
enum inflate_mode {
	INFLATE_MODE_ZLIB_HEADER,
	INFLATE_MODE_BLOCK_HEADER,
	INFLATE_MODE_STORED_LENGTH,
	INFLATE_MODE_STORED_LENGTH_COMPLEMENT,
	INFLATE_MODE_STORED_BYTES,
	INFLATE_MODE_DYNAMIC_CODE_COUNTS,
	INFLATE_MODE_CODE_LENGTH_CODE_LENGTHS,
	INFLATE_MODE_LITERAL_AND_DISTANCE_CODE_LENGTHS,
	INFLATE_MODE_CODE_LENGTH_REPEAT_EXTRA_BITS,
	INFLATE_MODE_LITERAL_OR_LENGTH_CODE,
	INFLATE_MODE_LENGTH_EXTRA_BITS,
	INFLATE_MODE_DISTANCE_CODE,
	INFLATE_MODE_DISTANCE_EXTRA_BITS,
	INFLATE_MODE_DUPLICATED_STRING_COPY,
	INFLATE_MODE_LITERAL_BYTE_OUTPUT,
	INFLATE_MODE_ADLER32_TRAILER,
	INFLATE_MODE_STREAM_COMPLETE,
	INFLATE_MODE_STREAM_INVALID
};

/* What a step reports to the loop of inflate(). */
#define INFLATE_STEP_CONTINUE	0
#define INFLATE_STEP_INPUT	1
#define INFLATE_STEP_OUTPUT	2
#define INFLATE_STEP_END	3
#define INFLATE_STEP_ERROR	4

/*
 * The state of one stream, from its initialization to inflateEnd.
 *
 * It holds the place in the stream (the mode and what the mode is in the
 * middle of), the bits taken from the input but not used yet, the window,
 * and the Huffman tables of the block being decoded.  It is the only
 * memory the stream keeps between calls.
 */
struct internal_state {
	int wrapped;
	int mode;
	int last;
	uint32_t held;
	unsigned held_count;
	unsigned char *window;
	unsigned window_next;
	unsigned window_filled;
	unsigned stored_left;
	struct inflate_huffman literals;
	struct inflate_huffman distances;
	struct inflate_huffman lengths_code;
	unsigned char lengths[INFLATE_LENGTHS_MAX];
	unsigned literal_count;
	unsigned distance_count;
	unsigned code_count;
	unsigned index;
	unsigned repeat_symbol;
	unsigned length;
	unsigned distance;
	unsigned literal;
	uint32_t expected;
	unsigned mark_avail_out;
};

/* The base lengths and their extra bits of the length codes 257 to 285 (RFC 1951 3.2.5). */
static const unsigned short inflate_length_base[29] = {
	3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
	35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const unsigned char inflate_length_extra[29] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
	3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};

/* The base distances and their extra bits of the distance codes 0 to 29 (RFC 1951 3.2.5). */
static const unsigned short inflate_distance_base[30] = {
	1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
	257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const unsigned char inflate_distance_extra[30] = {
	0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
	7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

/* The order the code lengths' code lengths come in (RFC 1951 3.2.7). */
static const unsigned char inflate_order[INFLATE_CODE_LENGTHS] = {
	16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

static int inflate_setup(z_streamp strm, int windowBits);
static void inflate_restart(z_streamp strm, struct internal_state *state);
static void inflate_account(z_streamp strm, struct internal_state *state);
static int inflate_step(z_streamp strm, struct internal_state *state);
static int inflate_fail(z_streamp strm, struct internal_state *state, const char *message);
static int inflate_pull(z_streamp strm, struct internal_state *state);
static int inflate_need(z_streamp strm, struct internal_state *state, unsigned count);
static uint32_t inflate_take(struct internal_state *state, unsigned count);
static void inflate_emit(z_streamp strm, struct internal_state *state, unsigned char byte);
static enum inflate_huffman_result inflate_read_symbol(z_streamp strm, struct internal_state *state, const struct inflate_huffman *table, unsigned *symbol);
static int inflate_step_zlib_header(z_streamp strm, struct internal_state *state);
static int inflate_step_block_header(z_streamp strm, struct internal_state *state);
static int inflate_step_stored_length(z_streamp strm, struct internal_state *state);
static int inflate_step_stored_length_complement(z_streamp strm, struct internal_state *state);
static int inflate_step_stored_bytes(z_streamp strm, struct internal_state *state);
static int inflate_step_dynamic_code_counts(z_streamp strm, struct internal_state *state);
static int inflate_step_code_length_code_lengths(z_streamp strm, struct internal_state *state);
static int inflate_step_literal_and_distance_code_lengths(z_streamp strm, struct internal_state *state);
static int inflate_step_code_length_repeat_extra_bits(z_streamp strm, struct internal_state *state);
static int inflate_step_literal_or_length_code(z_streamp strm, struct internal_state *state);
static int inflate_step_length_extra_bits(z_streamp strm, struct internal_state *state);
static int inflate_step_distance_code(z_streamp strm, struct internal_state *state);
static int inflate_step_distance_extra_bits(z_streamp strm, struct internal_state *state);
static int inflate_step_duplicated_string_copy(z_streamp strm, struct internal_state *state);
static int inflate_step_literal_byte_output(z_streamp strm, struct internal_state *state);
static int inflate_step_adler32_trailer(z_streamp strm, struct internal_state *state);
static int inflate_fixed_tables(struct internal_state *state);
static int inflate_dynamic_tables(struct internal_state *state);
static int inflate_block_end(struct internal_state *state);

/*
 * Reports the version of the library that was loaded.
 */
const char *
zlibVersion(
	void)
{
	/* The version zlib's interface is named by. */
	return ZLIB_VERSION;
}

/*
 * Starts decompressing a zlib stream.
 */
int
inflateInit_(
	z_streamp strm,
	const char *version,
	int stream_size)
{
	int error;

	/* The zlib wrapper, with the largest window. */
	error = inflateInit2_(strm, MAX_WBITS, version, stream_size);
	if (error != Z_OK)
		return error;

	/* Succeeded. */
	return Z_OK;
}

/*
 * Starts decompressing a stream: zlib-wrapped for windowBits 8 to 15 (and
 * 0), raw deflate for -8 to -15.  The gzip wrapper (windowBits + 16) is
 * not read.  The window is always the largest one (32 KiB), which decodes
 * any stream.
 */
int
inflateInit2_(
	z_streamp strm,
	int windowBits,
	const char *version,
	int stream_size)
{
	int error;

	/* A caller built against another stream layout, or with no stream. */
	if (version == NULL || version[0] != ZLIB_VERSION[0] || stream_size != (int)sizeof(z_stream))
		return Z_VERSION_ERROR;
	if (strm == NULL)
		return Z_STREAM_ERROR;

	/* The state for the wrapper asked for. */
	error = inflate_setup(strm, windowBits);
	if (error != Z_OK)
		return error;

	/* Succeeded: the stream is ready for input. */
	return Z_OK;
}

/*
 * Decompresses as much as the input and the room for output allow.
 *
 * Input is taken a byte at a time and only when a step needs it, so at
 * Z_STREAM_END next_in and avail_in designate what follows the stream.
 * Returns Z_STREAM_END once the stream is complete, Z_DATA_ERROR for an
 * invalid stream, Z_OK if input was taken or output was produced, and
 * Z_BUF_ERROR if neither happened (more input or more room is needed).
 * Z_STREAM_ERROR is returned for a stream that was not set up.
 */
int
inflate(
	z_streamp strm,
	int flush)
{
	struct internal_state *state;
	unsigned input_before;
	unsigned output_before;
	int step;

	/* The flush value does not change what is decoded. */
	(void)flush;

	/* A stream that was set up. */
	if (strm == NULL || strm->state == NULL)
		return Z_STREAM_ERROR;
	state = strm->state;

	/* Where this call starts, to tell whether it made progress. */
	input_before = strm->avail_in;
	output_before = strm->avail_out;
	state->mark_avail_out = strm->avail_out;

	/* Steps until the stream ends, is invalid, or wants input or room for output. */
	do {
		step = inflate_step(strm, state);
	} while (step == INFLATE_STEP_CONTINUE);

	/* Counts the output of this call in the totals and in the Adler-32. */
	inflate_account(strm, state);

	/* The stream is complete, at this call or an earlier one. */
	if (step == INFLATE_STEP_END)
		return Z_STREAM_END;

	/* The stream is invalid. */
	if (step == INFLATE_STEP_ERROR)
		return Z_DATA_ERROR;

	/* Progress was made: more input or more room is wanted for the rest. */
	if (strm->avail_in != input_before || strm->avail_out != output_before)
		return Z_OK;

	/* Nothing could be done. */
	return Z_BUF_ERROR;
}

/*
 * Frees a stream's state.
 */
int
inflateEnd(
	z_streamp strm)
{
	/* A stream that was set up. */
	if (strm == NULL || strm->state == NULL)
		return Z_STREAM_ERROR;

	/* The window, then the state. */
	free(strm->state->window);
	free(strm->state);
	strm->state = NULL;

	/* Succeeded. */
	return Z_OK;
}

/*
 * Starts the stream again, keeping its wrapper and its window.
 */
int
inflateReset(
	z_streamp strm)
{
	struct internal_state *state;

	/* A stream that was set up. */
	if (strm == NULL || strm->state == NULL)
		return Z_STREAM_ERROR;
	state = strm->state;

	/* Nothing taken, nothing decoded. */
	inflate_restart(strm, state);

	/* Succeeded. */
	return Z_OK;
}

/*
 * Decompresses a whole zlib stream into a buffer of a size, which it
 * changes to the size decompressed.  Returns Z_OK, Z_BUF_ERROR when the
 * buffer is too small or the source is short, Z_DATA_ERROR or Z_MEM_ERROR.
 */
int
uncompress(
	Bytef *dest,
	uLongf *destLen,
	const Bytef *source,
	uLong sourceLen)
{
	z_stream stream;
	int result;
	int error;

	/* The stream over the source. */
	memset(&stream, 0, sizeof(stream));
	error = inflateInit(&stream);
	if (error != Z_OK)
		return error;
	stream.next_in = source;
	stream.avail_in = (uInt)sourceLen;
	stream.next_out = dest;
	stream.avail_out = (uInt)*destLen;

	/* All of it at once. */
	result = inflate(&stream, Z_FINISH);
	*destLen = stream.total_out;
	(void)inflateEnd(&stream);

	/* A stream that did not fit, or was short or broken. */
	if (result == Z_OK)
		return Z_BUF_ERROR;
	if (result != Z_STREAM_END)
		return result;

	/* Succeeded. */
	return Z_OK;
}

/* Allocates a stream's state and window for a wrapper (windowBits as inflateInit2 takes it). */
static int
inflate_setup(
	z_streamp strm,
	int windowBits)
{
	struct internal_state *state;
	int wrapped;

	/* The wrapper: zlib (0, or 8 to 15) or raw (-8 to -15). */
	if (windowBits == 0 || (windowBits >= 8 && windowBits <= 15)) {
		wrapped = 1;
	} else if (windowBits >= -15 && windowBits <= -8) {
		wrapped = 0;
	} else {
		return Z_STREAM_ERROR;
	}

	/* The state. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return Z_MEM_ERROR;
	state->wrapped = wrapped;

	/* The window, the same size whatever the stream's size. */
	state->window = malloc(INFLATE_WINDOW_SIZE);
	if (state->window == NULL) {
		free(state);
		return Z_MEM_ERROR;
	}

	/* The stream starts empty. */
	strm->state = state;
	inflate_restart(strm, state);

	/* Succeeded. */
	return Z_OK;
}

/* Puts a stream back at its start: no bits held, an empty window, the Adler-32 at its first value. */
static void
inflate_restart(
	z_streamp strm,
	struct internal_state *state)
{
	/* The first thing in the stream: the zlib header, or a block. */
	if (state->wrapped)
		state->mode = INFLATE_MODE_ZLIB_HEADER;
	else
		state->mode = INFLATE_MODE_BLOCK_HEADER;

	/* Nothing taken from the input, nothing in the window. */
	state->last = 0;
	state->held = 0;
	state->held_count = 0;
	state->window_next = 0;
	state->window_filled = 0;
	state->expected = 0;

	/* The stream's totals and message. */
	strm->total_in = 0;
	strm->total_out = 0;
	strm->msg = NULL;
	strm->adler = 1;
}

/*
 * Counts the output produced since the last count in total_out and, for a
 * zlib stream, in the Adler-32 (RFC 1950 8.2).
 */
static void
inflate_account(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned produced;

	/* Nothing to count when no byte was produced. */
	produced = state->mark_avail_out - strm->avail_out;
	if (produced == 0U)
		return;

	/* The bytes just produced lie right below next_out. */
	strm->total_out += produced;
	if (state->wrapped)
		strm->adler = adler32(strm->adler, strm->next_out - produced, produced);
	state->mark_avail_out = strm->avail_out;
}

/* Runs the step of the stream's mode. */
static int
inflate_step(
	z_streamp strm,
	struct internal_state *state)
{
	int step;

	/* The step of the mode the stream is in. */
	switch (state->mode) {
	case INFLATE_MODE_ZLIB_HEADER:
		step = inflate_step_zlib_header(strm, state);
		break;
	case INFLATE_MODE_BLOCK_HEADER:
		step = inflate_step_block_header(strm, state);
		break;
	case INFLATE_MODE_STORED_LENGTH:
		step = inflate_step_stored_length(strm, state);
		break;
	case INFLATE_MODE_STORED_LENGTH_COMPLEMENT:
		step = inflate_step_stored_length_complement(strm, state);
		break;
	case INFLATE_MODE_STORED_BYTES:
		step = inflate_step_stored_bytes(strm, state);
		break;
	case INFLATE_MODE_DYNAMIC_CODE_COUNTS:
		step = inflate_step_dynamic_code_counts(strm, state);
		break;
	case INFLATE_MODE_CODE_LENGTH_CODE_LENGTHS:
		step = inflate_step_code_length_code_lengths(strm, state);
		break;
	case INFLATE_MODE_LITERAL_AND_DISTANCE_CODE_LENGTHS:
		step = inflate_step_literal_and_distance_code_lengths(strm, state);
		break;
	case INFLATE_MODE_CODE_LENGTH_REPEAT_EXTRA_BITS:
		step = inflate_step_code_length_repeat_extra_bits(strm, state);
		break;
	case INFLATE_MODE_LITERAL_OR_LENGTH_CODE:
		step = inflate_step_literal_or_length_code(strm, state);
		break;
	case INFLATE_MODE_LENGTH_EXTRA_BITS:
		step = inflate_step_length_extra_bits(strm, state);
		break;
	case INFLATE_MODE_DISTANCE_CODE:
		step = inflate_step_distance_code(strm, state);
		break;
	case INFLATE_MODE_DISTANCE_EXTRA_BITS:
		step = inflate_step_distance_extra_bits(strm, state);
		break;
	case INFLATE_MODE_DUPLICATED_STRING_COPY:
		step = inflate_step_duplicated_string_copy(strm, state);
		break;
	case INFLATE_MODE_LITERAL_BYTE_OUTPUT:
		step = inflate_step_literal_byte_output(strm, state);
		break;
	case INFLATE_MODE_ADLER32_TRAILER:
		step = inflate_step_adler32_trailer(strm, state);
		break;
	case INFLATE_MODE_STREAM_COMPLETE:
		step = INFLATE_STEP_END;
		break;
	default:
		step = INFLATE_STEP_ERROR;
		break;
	}

	/* What the step reports. */
	return step;
}

/* Marks the stream invalid, with a message, for this call and every later one. */
static int
inflate_fail(
	z_streamp strm,
	struct internal_state *state,
	const char *message)
{
	/* The stream stays invalid: later calls report the same error. */
	state->mode = INFLATE_MODE_STREAM_INVALID;
	strm->msg = message;

	/* Reports the error to the loop. */
	return INFLATE_STEP_ERROR;
}

/* Takes one byte of input into the bit holder; 0 when there is none. */
static int
inflate_pull(
	z_streamp strm,
	struct internal_state *state)
{
	/* No input: the caller waits for more. */
	if (strm->avail_in == 0U)
		return 0;

	/* The byte goes above the bits already held (the holder is filled from its low end). */
	state->held |= (uint32_t)*strm->next_in << state->held_count;
	state->held_count += 8U;
	strm->next_in++;
	strm->avail_in--;
	strm->total_in++;

	/* A byte was taken. */
	return 1;
}

/* Makes sure the holder has a number of bits (16 at most), taking input bytes only as needed; 0 when the input ends first. */
static int
inflate_need(
	z_streamp strm,
	struct internal_state *state,
	unsigned count)
{
	int pulled;

	/* A byte at a time, until there are enough bits. */
	while (state->held_count < count) {
		pulled = inflate_pull(strm, state);
		if (!pulled)
			return 0;
	}

	/* They are there. */
	return 1;
}

/* Takes bits out of the holder (inflate_need made sure of them), least significant first. */
static uint32_t
inflate_take(
	struct internal_state *state,
	unsigned count)
{
	uint32_t value;

	/* The low bits, then the rest moved down. */
	value = state->held & ((1U << count) - 1U);
	state->held >>= count;
	state->held_count -= count;

	/* The bits taken. */
	return value;
}

/* Writes a byte to the output and the window; the caller made sure there is room. */
static void
inflate_emit(
	z_streamp strm,
	struct internal_state *state,
	unsigned char byte)
{
	/* The byte goes to the caller's buffer. */
	*strm->next_out = byte;
	strm->next_out++;
	strm->avail_out--;

	/* It also becomes the newest byte of the window a later distance may reach back to. */
	state->window[state->window_next] = byte;
	state->window_next = (state->window_next + 1U) & INFLATE_WINDOW_MASK;
	if (state->window_filled < INFLATE_WINDOW_SIZE)
		state->window_filled++;
}

/*
 * Reads one symbol of a Huffman code, taking input only while the bits held
 * do not decide one.  The bits of the symbol's code are used up.
 * INFLATE_HUFFMAN_SHORT means that the input ended first: the held bits stay
 * for the next call.  INFLATE_HUFFMAN_NO_CODE means a corrupt stream.
 */
static enum inflate_huffman_result
inflate_read_symbol(
	z_streamp strm,
	struct internal_state *state,
	const struct inflate_huffman *table,
	unsigned *symbol)
{
	enum inflate_huffman_result result;
	unsigned code_length;
	int pulled;

	/* Looks the held bits up, taking one more byte each time they are too few. */
	for (;;) {
		result = inflate_huffman_find(table,
					      state->held,
					      state->held_count,
					      symbol,
					      &code_length);
		if (result != INFLATE_HUFFMAN_SHORT)
			break;

		/* Waits for the next call when the input is used up. */
		pulled = inflate_pull(strm, state);
		if (!pulled)
			return INFLATE_HUFFMAN_SHORT;
	}

	/* Refuses bits that no code starts with. */
	if (result == INFLATE_HUFFMAN_NO_CODE)
		return INFLATE_HUFFMAN_NO_CODE;

	/* Uses up the bits of the code, and no more. */
	(void)inflate_take(state, code_length);

	/* Succeeded: *symbol is the next symbol of the stream. */
	return INFLATE_HUFFMAN_FOUND;
}

/* Reads the zlib header (RFC 1950 2.2): deflate, a window of 32 KiB at most, a check that divides by 31, no dictionary. */
static int
inflate_step_zlib_header(
	z_streamp strm,
	struct internal_state *state)
{
	int have;
	uint32_t method;
	uint32_t flags;
	uint32_t header;

	/* The two bytes of the header. */
	have = inflate_need(strm, state, 16U);
	if (!have)
		return INFLATE_STEP_INPUT;
	method = inflate_take(state, 8U);
	flags = inflate_take(state, 8U);
	header = (method << 8) | flags;

	/* The check bits make the header a multiple of 31. */
	if (header % 31U != 0U)
		return inflate_fail(strm, state, "the first two bytes are not a valid zlib header");

	/* Only deflate (method 8) is defined. */
	if ((method & 0x0fU) != 8U)
		return inflate_fail(strm, state, "the data is compressed by a method other than deflate");

	/* A window larger than 32 KiB cannot be what deflate writes. */
	if ((method >> 4) > 7U)
		return inflate_fail(strm, state, "the header asks for a larger window than zlib allows");

	/* A preset dictionary is not supported. */
	if ((flags & 0x20U) != 0U)
		return inflate_fail(strm, state, "the data needs a preset dictionary, which is not supported");

	/* The first block follows. */
	state->mode = INFLATE_MODE_BLOCK_HEADER;

	/* Goes on with the first block. */
	return INFLATE_STEP_CONTINUE;
}

/* Reads a block's header: whether it is the last, and its type (RFC 1951 3.2.3). */
static int
inflate_step_block_header(
	z_streamp strm,
	struct internal_state *state)
{
	int have;
	int error;
	uint32_t type;
	unsigned skip;

	/* The three bits of the header. */
	have = inflate_need(strm, state, 3U);
	if (!have)
		return INFLATE_STEP_INPUT;
	state->last = (int)inflate_take(state, 1U);
	type = inflate_take(state, 2U);

	/* The block by its type: stored, fixed or dynamic Huffman codes. */
	if (type == 0U) {
		/* A stored block starts at the next byte boundary: the rest of this byte is dropped. */
		skip = state->held_count & 7U;
		(void)inflate_take(state, skip);
		state->mode = INFLATE_MODE_STORED_LENGTH;
	} else if (type == 1U) {
		error = inflate_fixed_tables(state);
		if (error != 0)
			return inflate_fail(strm, state, "internal error: the fixed code tables could not be built");
		state->mode = INFLATE_MODE_LITERAL_OR_LENGTH_CODE;
	} else if (type == 2U) {
		state->mode = INFLATE_MODE_DYNAMIC_CODE_COUNTS;
	} else {
		return inflate_fail(strm, state, "a compressed block is of the reserved type");
	}

	/* Goes on with the block. */
	return INFLATE_STEP_CONTINUE;
}

/* Reads the length of a stored block (RFC 1951 3.2.4). */
static int
inflate_step_stored_length(
	z_streamp strm,
	struct internal_state *state)
{
	int have;

	/* Its two bytes. */
	have = inflate_need(strm, state, 16U);
	if (!have)
		return INFLATE_STEP_INPUT;
	state->stored_left = inflate_take(state, 16U);
	state->mode = INFLATE_MODE_STORED_LENGTH_COMPLEMENT;

	/* Goes on with the complement. */
	return INFLATE_STEP_CONTINUE;
}

/* Reads the complement of the length of a stored block, which must match it. */
static int
inflate_step_stored_length_complement(
	z_streamp strm,
	struct internal_state *state)
{
	int have;
	uint32_t complement;

	/* Its two bytes. */
	have = inflate_need(strm, state, 16U);
	if (!have)
		return INFLATE_STEP_INPUT;
	complement = inflate_take(state, 16U);

	/* The two must be complements of each other. */
	if ((state->stored_left ^ 0xffffU) != complement)
		return inflate_fail(strm, state, "an uncompressed block has a length that contradicts itself");
	state->mode = INFLATE_MODE_STORED_BYTES;

	/* Goes on with the bytes. */
	return INFLATE_STEP_CONTINUE;
}

/* Copies the bytes of a stored block from the input to the output and the window. */
static int
inflate_step_stored_bytes(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned count;
	unsigned room;
	unsigned first;
	int step;

	/* The block is whole: the next one, or the end of the stream. */
	if (state->stored_left == 0U) {
		step = inflate_block_end(state);
		return step;
	}

	/* As much as the input has and the output has room for. */
	count = state->stored_left;
	if (count > strm->avail_in)
		count = strm->avail_in;
	if (count > strm->avail_out)
		count = strm->avail_out;

	/* A piece is at most the window, so that one copy into the window wraps at most once. */
	if (count > INFLATE_WINDOW_SIZE)
		count = INFLATE_WINDOW_SIZE;

	/* Nothing can move: more input or more room is wanted. */
	if (count == 0U) {
		if (strm->avail_in == 0U)
			return INFLATE_STEP_INPUT;
		return INFLATE_STEP_OUTPUT;
	}

	/* The bytes to the output. */
	memcpy(strm->next_out, strm->next_in, count);

	/* The same bytes to the window, which may wrap around its end. */
	room = INFLATE_WINDOW_SIZE - state->window_next;
	first = count;
	if (first > room)
		first = room;
	memcpy(state->window + state->window_next, strm->next_in, first);
	if (count > first)
		memcpy(state->window, strm->next_in + first, count - first);
	state->window_next = (state->window_next + count) & INFLATE_WINDOW_MASK;
	state->window_filled += count;
	if (state->window_filled > INFLATE_WINDOW_SIZE)
		state->window_filled = INFLATE_WINDOW_SIZE;

	/* The input and the output have moved on. */
	strm->next_in += count;
	strm->avail_in -= count;
	strm->total_in += count;
	strm->next_out += count;
	strm->avail_out -= count;
	state->stored_left -= count;

	/* Goes on with the rest of the block. */
	return INFLATE_STEP_CONTINUE;
}

/* Reads how many literal/length, distance and code-length codes a dynamic block has (RFC 1951 3.2.7). */
static int
inflate_step_dynamic_code_counts(
	z_streamp strm,
	struct internal_state *state)
{
	int have;

	/* The 14 bits of counts. */
	have = inflate_need(strm, state, 14U);
	if (!have)
		return INFLATE_STEP_INPUT;
	state->literal_count = inflate_take(state, 5U) + 257U;
	state->distance_count = inflate_take(state, 5U) + 1U;
	state->code_count = inflate_take(state, 4U) + 4U;

	/*
	 * Refuses more than 286 literal/length codes before any length is read
	 * (RFC 1951 3.2.7).  Every distance count the five bits can tell, 1 to
	 * 32, is in range; codes 30 and 31 are refused if they are decoded.
	 * So only the literal/length count is checked.
	 */
	if (state->literal_count > INFLATE_LITERAL_CODES)
		return inflate_fail(strm, state, "a block declares more literal and length codes than exist");

	/* The code lengths' code lengths come next, all zero until read. */
	memset(state->lengths, 0, sizeof(state->lengths));
	state->index = 0;
	state->mode = INFLATE_MODE_CODE_LENGTH_CODE_LENGTHS;

	/* Goes on with them. */
	return INFLATE_STEP_CONTINUE;
}

/* Reads the lengths of the code that the literal/length and distance code lengths are written in, three bits each. */
static int
inflate_step_code_length_code_lengths(
	z_streamp strm,
	struct internal_state *state)
{
	int have;
	int error;

	/* Each length, in the order of RFC 1951 3.2.7. */
	while (state->index < state->code_count) {
		have = inflate_need(strm, state, 3U);
		if (!have)
			return INFLATE_STEP_INPUT;
		state->lengths[inflate_order[state->index]] = (unsigned char)inflate_take(state, 3U);
		state->index++;
	}

	/* That code. */
	error = inflate_huffman_build(&state->lengths_code, state->lengths, INFLATE_CODE_LENGTHS, 0);
	if (error != 0)
		return inflate_fail(strm, state, "the table that describes a block's code lengths is broken");

	/* The lengths of the literal/length and distance codes come next. */
	state->index = 0;
	state->mode = INFLATE_MODE_LITERAL_AND_DISTANCE_CODE_LENGTHS;

	/* Goes on with them. */
	return INFLATE_STEP_CONTINUE;
}

/* Reads the code lengths of the literal/length and distance codes, one symbol of the code-length code at a time. */
static int
inflate_step_literal_and_distance_code_lengths(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned symbol;
	unsigned total;
	enum inflate_huffman_result decoded;
	int error;

	/* Each symbol until all the lengths are known. */
	total = state->literal_count + state->distance_count;
	while (state->index < total) {
		decoded = inflate_read_symbol(strm, state, &state->lengths_code, &symbol);
		if (decoded == INFLATE_HUFFMAN_SHORT)
			return INFLATE_STEP_INPUT;
		if (decoded == INFLATE_HUFFMAN_NO_CODE)
			return inflate_fail(strm, state, "the table that describes a block's code lengths is broken");

		/* A symbol of 16 or more is a repeat, whose count is in extra bits that come next. */
		if (symbol >= 16U) {
			state->repeat_symbol = symbol;
			state->mode = INFLATE_MODE_CODE_LENGTH_REPEAT_EXTRA_BITS;
			return INFLATE_STEP_CONTINUE;
		}

		/* A length as it is. */
		state->lengths[state->index] = (unsigned char)symbol;
		state->index++;
	}

	/* A block must be able to end: the end-of-block code (256) needs a length. */
	if (state->lengths[256] == 0U)
		return inflate_fail(strm, state, "a block has no code to mark where it ends");

	/* The two codes of the block. */
	error = inflate_dynamic_tables(state);
	if (error != 0)
		return inflate_fail(strm, state, "the code lengths of a block do not make a usable code");
	state->mode = INFLATE_MODE_LITERAL_OR_LENGTH_CODE;

	/* Goes on with the block's data. */
	return INFLATE_STEP_CONTINUE;
}

/*
 * Reads the extra bits of a repeat and applies it: the previous length 3
 * to 6 times (16), or zero 3 to 10 (17) or 11 to 138 times (18).
 */
static int
inflate_step_code_length_repeat_extra_bits(
	z_streamp strm,
	struct internal_state *state)
{
	int have;
	unsigned total;
	unsigned repeat;
	unsigned extra;
	unsigned least;
	unsigned char previous;

	/* The extra bits and the least count of the repeat's kind; 16 repeats the previous length, so it needs one. */
	previous = 0;
	if (state->repeat_symbol == 16U) {
		if (state->index == 0U)
			return inflate_fail(strm, state, "a run of repeated code lengths has no start or is too long");
		previous = state->lengths[state->index - 1U];
		extra = 2U;
		least = 3U;
	} else if (state->repeat_symbol == 17U) {
		extra = 3U;
		least = 3U;
	} else {
		extra = 7U;
		least = 11U;
	}

	/* The extra bits. */
	have = inflate_need(strm, state, extra);
	if (!have)
		return INFLATE_STEP_INPUT;
	repeat = least + inflate_take(state, extra);

	/* The repeat must stay inside the lengths. */
	total = state->literal_count + state->distance_count;
	if (state->index + repeat > total)
		return inflate_fail(strm, state, "a run of repeated code lengths has no start or is too long");

	/* The length, repeated. */
	while (repeat > 0U) {
		state->lengths[state->index] = previous;
		state->index++;
		repeat--;
	}
	state->mode = INFLATE_MODE_LITERAL_AND_DISTANCE_CODE_LENGTHS;

	/* Goes on with the next length. */
	return INFLATE_STEP_CONTINUE;
}

/* Decodes a literal/length symbol of a block's data (RFC 1951 3.2.5). */
static int
inflate_step_literal_or_length_code(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned symbol;
	enum inflate_huffman_result decoded;
	int step;

	/* The symbol. */
	decoded = inflate_read_symbol(strm, state, &state->literals, &symbol);
	if (decoded == INFLATE_HUFFMAN_SHORT)
		return INFLATE_STEP_INPUT;
	if (decoded == INFLATE_HUFFMAN_NO_CODE)
		return inflate_fail(strm, state, "the data holds a code that stands for no byte or length");

	/* The end of the block needs no room for output. */
	if (symbol == 256U) {
		step = inflate_block_end(state);
		return step;
	}

	/* A literal byte: written now, or kept until there is room. */
	if (symbol < 256U) {
		state->literal = symbol;
		state->mode = INFLATE_MODE_LITERAL_BYTE_OUTPUT;
		return INFLATE_STEP_CONTINUE;
	}

	/* The codes 286 and 287 never occur. */
	symbol -= 257U;
	if (symbol >= 29U)
		return inflate_fail(strm, state, "the data holds a code that stands for no byte or length");

	/* A length: its extra bits come next. */
	state->length = symbol;
	state->mode = INFLATE_MODE_LENGTH_EXTRA_BITS;

	/* Goes on with the extra bits. */
	return INFLATE_STEP_CONTINUE;
}

/* Reads the extra bits of a length code, which gives the length of a match. */
static int
inflate_step_length_extra_bits(
	z_streamp strm,
	struct internal_state *state)
{
	int have;
	unsigned extra;

	/* The extra bits of the length code kept in state->length. */
	extra = inflate_length_extra[state->length];
	have = inflate_need(strm, state, extra);
	if (!have)
		return INFLATE_STEP_INPUT;
	state->length = inflate_length_base[state->length] + inflate_take(state, extra);

	/* The distance code follows. */
	state->mode = INFLATE_MODE_DISTANCE_CODE;

	/* Goes on with the distance. */
	return INFLATE_STEP_CONTINUE;
}

/* Decodes the distance code of a match. */
static int
inflate_step_distance_code(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned symbol;
	enum inflate_huffman_result decoded;

	/* The symbol. */
	decoded = inflate_read_symbol(strm, state, &state->distances, &symbol);
	if (decoded == INFLATE_HUFFMAN_SHORT)
		return INFLATE_STEP_INPUT;
	if (decoded == INFLATE_HUFFMAN_NO_CODE)
		return inflate_fail(strm, state, "the data holds a code that stands for no distance");

	/* The codes 30 and 31 never occur. */
	if (symbol >= INFLATE_DISTANCES)
		return inflate_fail(strm, state, "the data holds a code that stands for no distance");

	/* A distance code: its extra bits come next. */
	state->distance = symbol;
	state->mode = INFLATE_MODE_DISTANCE_EXTRA_BITS;

	/* Goes on with the extra bits. */
	return INFLATE_STEP_CONTINUE;
}

/* Reads the extra bits of a distance code, which gives how far back a match reaches. */
static int
inflate_step_distance_extra_bits(
	z_streamp strm,
	struct internal_state *state)
{
	int have;
	unsigned extra;

	/* The extra bits of the distance code kept in state->distance. */
	extra = inflate_distance_extra[state->distance];
	have = inflate_need(strm, state, extra);
	if (!have)
		return INFLATE_STEP_INPUT;
	state->distance = inflate_distance_base[state->distance] + inflate_take(state, extra);

	/* A match cannot reach back beyond what has been produced (and the window still holds). */
	if (state->distance > state->window_filled)
		return inflate_fail(strm, state, "a copy reaches back to before the start of the data");
	state->mode = INFLATE_MODE_DUPLICATED_STRING_COPY;

	/* Goes on with the copy. */
	return INFLATE_STEP_CONTINUE;
}

/* Copies a match from the window to the output, as far as there is room; the copy may overlap itself, so one byte at a time. */
static int
inflate_step_duplicated_string_copy(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned count;
	unsigned from;
	unsigned char byte;

	/* A match that is done: the next symbol needs no room for output. */
	if (state->length == 0U) {
		state->mode = INFLATE_MODE_LITERAL_OR_LENGTH_CODE;
		return INFLATE_STEP_CONTINUE;
	}

	/* No room: the match waits. */
	if (strm->avail_out == 0U)
		return INFLATE_STEP_OUTPUT;

	/* As much of the match as fits. */
	count = state->length;
	if (count > strm->avail_out)
		count = strm->avail_out;
	state->length -= count;

	/* Each byte, from the distance back in the window. */
	while (count > 0U) {
		from = (state->window_next - state->distance) & INFLATE_WINDOW_MASK;
		byte = state->window[from];
		inflate_emit(strm, state, byte);
		count--;
	}

	/* Goes on: the rest of the match, or the next symbol. */
	return INFLATE_STEP_CONTINUE;
}

/* Writes the literal byte that waited for room. */
static int
inflate_step_literal_byte_output(
	z_streamp strm,
	struct internal_state *state)
{
	/* No room: the byte waits. */
	if (strm->avail_out == 0U)
		return INFLATE_STEP_OUTPUT;

	/* The byte, then the next symbol. */
	inflate_emit(strm, state, (unsigned char)state->literal);
	state->mode = INFLATE_MODE_LITERAL_OR_LENGTH_CODE;

	/* Goes on with the next symbol. */
	return INFLATE_STEP_CONTINUE;
}

/* Reads the zlib trailer (RFC 1950 2.2): the Adler-32 of the output, most significant byte first, from a byte boundary. */
static int
inflate_step_adler32_trailer(
	z_streamp strm,
	struct internal_state *state)
{
	int have;

	/* The four bytes, one at a time (the counter is state->index). */
	while (state->index < 4U) {
		have = inflate_need(strm, state, 8U);
		if (!have)
			return INFLATE_STEP_INPUT;
		state->expected = (state->expected << 8) | inflate_take(state, 8U);
		state->index++;
	}

	/* The Adler-32 up to the last byte of output must be counted before it is compared. */
	inflate_account(strm, state);
	if ((uint32_t)strm->adler != state->expected)
		return inflate_fail(strm, state, "the checksum does not match, so the data is damaged");

	/* The stream is complete and checked. */
	state->mode = INFLATE_MODE_STREAM_COMPLETE;

	/* Goes on: the next step reports the end. */
	return INFLATE_STEP_CONTINUE;
}

/* Builds the fixed codes (RFC 1951 3.2.6). */
static int
inflate_fixed_tables(
	struct internal_state *state)
{
	unsigned index;
	int error;

	/* The literal/length code: 8, 9, 7 and 8 bits over its four ranges. */
	for (index = 0; index < 144U; index++)
		state->lengths[index] = 8;
	for (; index < 256U; index++)
		state->lengths[index] = 9;
	for (; index < 280U; index++)
		state->lengths[index] = 7;
	for (; index < INFLATE_HUFFMAN_SYMBOLS; index++)
		state->lengths[index] = 8;
	error = inflate_huffman_build(&state->literals, state->lengths, INFLATE_HUFFMAN_SYMBOLS, 0);
	if (error != 0)
		return -1;

	/* The distance code: 5 bits for each of its 32 symbols. */
	for (index = 0; index < INFLATE_DISTANCE_SYMBOLS; index++)
		state->lengths[index] = 5;
	error = inflate_huffman_build(&state->distances, state->lengths, INFLATE_DISTANCE_SYMBOLS, 0);
	if (error != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Builds the literal/length and distance codes of a dynamic block from the lengths just read. */
static int
inflate_dynamic_tables(
	struct internal_state *state)
{
	int error;

	/* The literal/length code. */
	error = inflate_huffman_build(&state->literals, state->lengths, state->literal_count, 0);
	if (error != 0)
		return -1;

	/* The distance code, which may have a single code or none. */
	error = inflate_huffman_build(&state->distances,
				      state->lengths + state->literal_count,
				      state->distance_count,
				      1);
	if (error != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/*
 * Leaves a block that has ended: the next block follows, or after the
 * last one the zlib trailer (from the next byte boundary, so the rest of
 * the byte is dropped) or the end of a raw stream.
 */
static int
inflate_block_end(
	struct internal_state *state)
{
	unsigned skip;

	/* Another block follows a block that is not the last. */
	if (!state->last) {
		state->mode = INFLATE_MODE_BLOCK_HEADER;
		return INFLATE_STEP_CONTINUE;
	}

	/* A raw stream ends with its last block. */
	if (!state->wrapped) {
		state->mode = INFLATE_MODE_STREAM_COMPLETE;
		return INFLATE_STEP_CONTINUE;
	}

	/* The trailer starts at a byte boundary: the rest of the byte is dropped. */
	skip = state->held_count & 7U;
	(void)inflate_take(state, skip);
	state->index = 0;
	state->expected = 0;
	state->mode = INFLATE_MODE_ADLER32_TRAILER;

	/* Goes on with the trailer. */
	return INFLATE_STEP_CONTINUE;
}
