/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * inflate: the decompression of libz, for zlib streams (RFC 1950) and raw
 * deflate (RFC 1951).
 *
 * The stream is read in pieces (the wrapper, a block's head, one item of a
 * code description, one element of a block's content, the trailer).  A piece
 * consumes no bit until all the bits it needs are held: when they are not, one
 * byte of input is taken and the piece is read again from its start, so no
 * half-read value is kept in the state and a stream may be split anywhere.
 *
 * Output is first made in an area of this state's own, a straight array that
 * holds the last 32 KiB of output followed by room for new bytes.  Literals,
 * copies and stored bytes all just append to it, and the one difference
 * between what has been made and what has been handed out to the caller is the
 * whole of the pending output.
 *
 * The content of a block has two readers.  The fast one decodes ordinary
 * elements from the input ahead of it and stops, without consuming, at
 * anything else; the careful one reads the same place again, one byte at a
 * time, and is the only one that refuses a stream.
 */

#include <zlib/zlib.h>

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "inflate-huffman.h"

/* The farthest a copy reaches back (RFC 1951, 3.2.5). */
#define INFLATE_HISTORY		32768u

/* The room after the history for new output before the area is moved. */
#define INFLATE_FRESH		32768u

/* The longest copy (RFC 1951, 3.2.5). */
#define INFLATE_COPY_MAX	258u

/* The unit in which a copy is made, and the room past the area's end for it. */
#define INFLATE_CHUNK		16u

/* The most bytes of the area that are output, and the size of the array. */
#define INFLATE_AREA_END	(INFLATE_HISTORY + INFLATE_FRESH)
#define INFLATE_AREA_SIZE	(INFLATE_AREA_END + INFLATE_CHUNK)

/* The most code lengths a block describes: 286 literal/length and 32 distance. */
#define INFLATE_LENGTHS_MAX	318u

/* The symbols of the code that describes code lengths (RFC 1951, 3.2.7). */
#define INFLATE_LENGTH_CODES	19u

/*
 * The most bits one element of a block takes: a 15-bit length code with 5
 * extra bits and a 15-bit distance code with 13 (RFC 1951, 3.2.5 to 3.2.7).
 */
#define INFLATE_ELEMENT_BITS	48u

/* The number of entries of the table of complaints, which starts at 1. */
#define INFLATE_FAULTS		17

/* What the stream expects next. */
enum inflate_phase {
	INFLATE_PHASE_WRAPPER,
	INFLATE_PHASE_BLOCK,
	INFLATE_PHASE_LENGTH_CODE,
	INFLATE_PHASE_LENGTHS,
	INFLATE_PHASE_STORED,
	INFLATE_PHASE_CODED,
	INFLATE_PHASE_TRAILER,
	INFLATE_PHASE_END,
	INFLATE_PHASE_BROKEN
};

/* What one piece of work on the current phase came to. */
enum inflate_step {
	/* The stream moved forward and can be worked on again. */
	INFLATE_ADVANCED,

	/* Nothing more can be done in this call. */
	INFLATE_BLOCKED
};

/* The reasons a stream is refused; each number indexes its complaint. */
enum inflate_fault {
	INFLATE_FAULT_HEADER = 1,
	INFLATE_FAULT_METHOD,
	INFLATE_FAULT_WINDOW,
	INFLATE_FAULT_DICTIONARY,
	INFLATE_FAULT_BLOCK_TYPE,
	INFLATE_FAULT_STORED_LENGTH,
	INFLATE_FAULT_CODE_COUNT,
	INFLATE_FAULT_LENGTH_CODE,
	INFLATE_FAULT_NO_END,
	INFLATE_FAULT_CODE_LENGTHS,
	INFLATE_FAULT_REPEAT,
	INFLATE_FAULT_LENGTH_SYMBOL,
	INFLATE_FAULT_DISTANCE_SYMBOL,
	INFLATE_FAULT_DISTANCE,
	INFLATE_FAULT_CHECK,
	INFLATE_FAULT_FIXED_TABLE
};

/* What reading one element of a block's content found. */
enum inflate_element_kind {
	/* The held bits do not decide the element yet. */
	INFLATE_ELEMENT_SHORT,

	/* A byte of output. */
	INFLATE_ELEMENT_LITERAL,

	/* A length and a distance to copy from the output already made. */
	INFLATE_ELEMENT_COPY,

	/* The end of the block. */
	INFLATE_ELEMENT_END_OF_BLOCK,

	/* A code that stands for no byte or length. */
	INFLATE_ELEMENT_NO_LENGTH,

	/* A code that stands for no distance. */
	INFLATE_ELEMENT_NO_DISTANCE
};

/* The values that one group of extra bits of a length or distance code covers. */
struct inflate_range {
	uint16_t first;
	unsigned char extra;
};

/* One element of a block's content, as read from held bits and not yet consumed. */
struct inflate_element {
	/* The bits the whole element takes. */
	unsigned int used;

	/* The byte of a literal. */
	unsigned int literal;

	/* The length and the distance of a copy. */
	unsigned int length;
	unsigned int distance;
};

/*
 * The state of one stream, which lives from inflateInit2_ to inflateEnd.
 *
 * reservoir keeps the bits taken from the input and not yet consumed, the next
 * bit of the stream in bit 0 and zero above reservoir_fill.  Between two attempts
 * at a piece of the stream at most 7 bits are held, because a byte is taken only
 * when the bits already held do not decide the piece, and so is partly used by
 * it.
 *
 * area[0 .. made) is the output immediately before the current position, of
 * which area[0 .. given) has been handed to the caller.  given <= made <=
 * INFLATE_AREA_END, and the stream is read further only when given == made.
 * made is also the greatest distance a copy may reach: it is the whole output
 * until the area is moved, and at least 32768 afterwards, which no distance
 * exceeds.
 */
struct internal_state {
	enum inflate_phase phase;

	/* Nonzero for a stream with the zlib wrapper; set once. */
	int zlib_framed;

	/* Nonzero when the current block is the last of the stream. */
	int final_block;

	/* The bits taken and not consumed. */
	uint64_t reservoir;
	unsigned int reservoir_fill;

	/* The bytes left of the current stored block. */
	uint32_t stored_left;

	/* The numbers of codes of the description being read. */
	unsigned int literal_count;
	unsigned int distance_count;
	unsigned int length_code_count;

	/* The code lengths decided so far, literal/length ones first. */
	unsigned int described;
	unsigned char lengths[INFLATE_LENGTHS_MAX];

	/* The tables of a described block. */
	struct inflate_huffman length_table;
	struct inflate_huffman literal_table;
	struct inflate_huffman distance_table;

	/* The tables of a fixed block, built at the first one and kept. */
	struct inflate_huffman fixed_literal_table;
	struct inflate_huffman fixed_distance_table;
	int fixed_ready;

	/* The tables of the block being decoded. */
	const struct inflate_huffman *literals;
	const struct inflate_huffman *distances;

	/* The Adler-32 of the output handed out; 1 for a raw stream. */
	uLong output_adler;

	/* The reason of a refusal, NULL while the stream is good. */
	const char *complaint;

	/* The output made and handed out, and the area that holds it. */
	size_t made;
	size_t given;
	unsigned char area[INFLATE_AREA_SIZE];
};

/*
 * The lengths of the codes 257 to 285 (RFC 1951, 3.2.5): the first length of
 * each and how many extra bits follow the code.
 */
static const struct inflate_range inflate_length_ranges[29] = {
	{ 3, 0 }, { 4, 0 }, { 5, 0 }, { 6, 0 }, { 7, 0 }, { 8, 0 }, { 9, 0 }, { 10, 0 },
	{ 11, 1 }, { 13, 1 }, { 15, 1 }, { 17, 1 }, { 19, 2 }, { 23, 2 }, { 27, 2 }, { 31, 2 },
	{ 35, 3 }, { 43, 3 }, { 51, 3 }, { 59, 3 }, { 67, 4 }, { 83, 4 }, { 99, 4 }, { 115, 4 },
	{ 131, 5 }, { 163, 5 }, { 195, 5 }, { 227, 5 }, { 258, 0 }
};

/*
 * The distances of the codes 0 to 29 (RFC 1951, 3.2.5): the first distance of
 * each and how many extra bits follow the code.
 */
static const struct inflate_range inflate_distance_ranges[30] = {
	{ 1, 0 }, { 2, 0 }, { 3, 0 }, { 4, 0 }, { 5, 1 }, { 7, 1 }, { 9, 2 }, { 13, 2 },
	{ 17, 3 }, { 25, 3 }, { 33, 4 }, { 49, 4 }, { 65, 5 }, { 97, 5 }, { 129, 6 }, { 193, 6 },
	{ 257, 7 }, { 385, 7 }, { 513, 8 }, { 769, 8 }, { 1025, 9 }, { 1537, 9 }, { 2049, 10 }, { 3073, 10 },
	{ 4097, 11 }, { 6145, 11 }, { 8193, 12 }, { 12289, 12 }, { 16385, 13 }, { 24577, 13 }
};

/* The order in which the lengths of the length code are stored (RFC 1951, 3.2.7). */
static const unsigned char inflate_length_order[INFLATE_LENGTH_CODES] = {
	16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

/*
 * The message of each refusal, indexed by enum inflate_fault.  It is the
 * message strm->msg points at, so it lives as long as the library.
 */
static const char *const inflate_complaints[INFLATE_FAULTS] = {
	NULL,
	"the first two bytes are not a valid zlib header",
	"the data is compressed by a method other than deflate",
	"the header asks for a larger window than zlib allows",
	"the data needs a preset dictionary, which is not supported",
	"a compressed block is of the reserved type",
	"an uncompressed block has a length that contradicts itself",
	"a block declares more literal and length codes than exist",
	"the table that describes a block's code lengths is broken",
	"a block has no code to mark where it ends",
	"the code lengths of a block do not make a usable code",
	"a run of repeated code lengths has no start or is too long",
	"the data holds a code that stands for no byte or length",
	"the data holds a code that stands for no distance",
	"a copy reaches back to before the start of the data",
	"the checksum does not match, so the data is damaged",
	"internal error: the fixed code tables could not be built"
};

static void start_stream(z_streamp strm, struct internal_state *state);
static int take_byte(z_streamp strm, struct internal_state *state);
static int top_up_reservoir(z_streamp strm, struct internal_state *state, unsigned int count);
static void spend_reservoir(struct internal_state *state, unsigned int count);
static void hand_out(z_streamp strm, struct internal_state *state);
static void make_room(struct internal_state *state);
static void refuse(struct internal_state *state, enum inflate_fault fault);
static enum inflate_step work_on_phase(z_streamp strm, struct internal_state *state);
static enum inflate_step read_wrapper(z_streamp strm, struct internal_state *state);
static enum inflate_step read_block_head(z_streamp strm, struct internal_state *state);
static enum inflate_step read_length_code(z_streamp strm, struct internal_state *state);
static enum inflate_step read_lengths(z_streamp strm, struct internal_state *state);
static enum inflate_step copy_stored(z_streamp strm, struct internal_state *state);
static enum inflate_step decode_coded(z_streamp strm, struct internal_state *state);
static enum inflate_step read_trailer(z_streamp strm, struct internal_state *state);
static size_t decode_run(z_streamp strm, struct internal_state *state);
static int use_fixed_codes(struct internal_state *state);
static int use_described_codes(struct internal_state *state);
static int may_leave_unused(const unsigned char *lengths, unsigned int count);
static void end_block(struct internal_state *state);

/*
 * Reports the version of the library.
 */
const char *
zlibVersion(void)
{
	/* The version the header names the interface by. */
	return ZLIB_VERSION;
}

/*
 * Sets up a stream for decompression of a zlib stream.
 */
int
inflateInit_(
	z_streamp strm,
	const char *version,
	int stream_size)
{
	int error;

	/* The largest window with the zlib wrapper. */
	error = inflateInit2_(strm, MAX_WBITS, version, stream_size);
	if (error != Z_OK)
		return error;

	/* Succeeded: the stream is ready. */
	return Z_OK;
}

/*
 * Sets up a stream for decompression with a window size that also selects the
 * wrapper.
 *
 * windowBits 0 and 8 to 15 read a zlib stream, -8 to -15 raw deflate; the
 * window is 32 KiB either way.
 */
int
inflateInit2_(
	z_streamp strm,
	int windowBits,
	const char *version,
	int stream_size)
{
	struct internal_state *state;
	int accepted;

	/* Refuses a caller built for another interface, without touching the stream. */
	if (version == NULL)
		return Z_VERSION_ERROR;
	if (version[0] != ZLIB_VERSION[0])
		return Z_VERSION_ERROR;
	if (stream_size != (int)sizeof(z_stream))
		return Z_VERSION_ERROR;

	/* Refuses a missing stream. */
	if (strm == NULL)
		return Z_STREAM_ERROR;

	/* Refuses a window size that asks for no format this library reads. */
	accepted = 0;
	if (windowBits == 0)
		accepted = 1;
	else if (windowBits >= 8 && windowBits <= 15)
		accepted = 1;
	else if (windowBits >= -15 && windowBits <= -8)
		accepted = 1;
	if (accepted == 0) {
		strm->state = NULL;
		return Z_STREAM_ERROR;
	}

	/* Takes all the memory the stream will use; the area needs no clearing. */
	state = malloc(sizeof(*state));
	if (state == NULL) {
		strm->state = NULL;
		return Z_MEM_ERROR;
	}

	/* The wrapper is fixed now, and the fixed tables are not built yet. */
	state->zlib_framed = 0;
	if (windowBits >= 0)
		state->zlib_framed = 1;
	state->fixed_ready = 0;

	/* Puts the stream at its beginning. */
	strm->state = state;
	start_stream(strm, state);

	/* Succeeded: the stream is ready for input. */
	return Z_OK;
}

/*
 * Decompresses as much as the input and the room for output allow.
 *
 * flush does not change what is done.  The results are those of zlib:
 * Z_STREAM_END at the end of the stream, Z_DATA_ERROR for a broken one (with
 * strm->msg set), Z_OK when input was taken or output given, and Z_BUF_ERROR
 * when neither was.
 */
int
inflate(
	z_streamp strm,
	int flush)
{
	struct internal_state *state;
	enum inflate_step step;
	uInt entry_in;
	uInt entry_out;

	(void)flush;

	/* Refuses a stream that was not set up and buffers that are missing. */
	if (strm == NULL)
		return Z_STREAM_ERROR;
	if (strm->state == NULL)
		return Z_STREAM_ERROR;
	if (strm->avail_in > 0 && strm->next_in == NULL)
		return Z_STREAM_ERROR;
	if (strm->avail_out > 0 && strm->next_out == NULL)
		return Z_STREAM_ERROR;

	/* Remembers what was offered, to tell afterwards whether anything moved. */
	state = strm->state;
	entry_in = strm->avail_in;
	entry_out = strm->avail_out;

	/*
	 * Hands out what is made and reads on only when nothing is pending, so that
	 * the area never runs ahead of the caller by more than one element or run.
	 */
	for (;;) {
		/* Output that does not fit waits for the next call. */
		hand_out(strm, state);
		if (state->given < state->made)
			break;

		/* One piece of the stream; the finished and the broken stream do nothing. */
		step = work_on_phase(strm, state);
		if (step == INFLATE_BLOCKED)
			break;
	}

	/* The end of the stream is reported at every call from now on. */
	if (state->phase == INFLATE_PHASE_END)
		return Z_STREAM_END;

	/* A broken stream stays broken, and says why each time. */
	if (state->phase == INFLATE_PHASE_BROKEN) {
		strm->msg = state->complaint;
		return Z_DATA_ERROR;
	}

	/* Input was taken. */
	if (strm->avail_in != entry_in)
		return Z_OK;

	/* Output was given. */
	if (strm->avail_out != entry_out)
		return Z_OK;

	/* Nothing moved: more input or more room is needed. */
	return Z_BUF_ERROR;
}

/*
 * Ends a stream and releases its memory.
 */
int
inflateEnd(
	z_streamp strm)
{
	/* Refuses a stream that was not set up. */
	if (strm == NULL)
		return Z_STREAM_ERROR;
	if (strm->state == NULL)
		return Z_STREAM_ERROR;

	/* Releases the one block of memory the stream holds. */
	free(strm->state);
	strm->state = NULL;

	/* Succeeded: the stream holds nothing. */
	return Z_OK;
}

/*
 * Puts a stream back at its beginning, keeping its wrapper and memory.
 */
int
inflateReset(
	z_streamp strm)
{
	/* Refuses a stream that was not set up. */
	if (strm == NULL)
		return Z_STREAM_ERROR;
	if (strm->state == NULL)
		return Z_STREAM_ERROR;

	/* Forgets everything of the stream that was read. */
	start_stream(strm, strm->state);

	/* Succeeded: the next input starts a new stream. */
	return Z_OK;
}

/*
 * Decompresses one whole zlib stream from a buffer into another.
 *
 * *destLen is the room and becomes the length written.  Returns Z_OK,
 * Z_BUF_ERROR when the room or the input ends too early, Z_DATA_ERROR for a
 * broken stream, Z_MEM_ERROR or Z_STREAM_ERROR.  Lengths beyond what a uInt
 * holds are given to inflate() in pieces.
 *
 * The caller's lengths are uLong and what a stream has left is uInt, so the
 * input and the room for output are each cut into pieces, and only the side
 * that has used its piece up is given the next one.  inflate() is called as
 * long as it returns Z_OK, and the total written is reported.
 *
 * Procedure referenced: zlib 1.3.1, uncompr.c (uncompress2)
 */
int
uncompress(
	Bytef *dest,
	uLongf *destLen,
	const Bytef *source,
	uLong sourceLen)
{
	z_stream stream;
	uLong in_left;
	uLong out_left;
	uInt piece;
	int error;

	/* Refuses missing buffers. */
	if (destLen == NULL)
		return Z_STREAM_ERROR;
	if (sourceLen > 0 && source == NULL)
		return Z_STREAM_ERROR;
	if (*destLen > 0 && dest == NULL)
		return Z_STREAM_ERROR;

	/* Sets up a stream over the two buffers. */
	memset(&stream, 0, sizeof(stream));
	error = inflateInit_(&stream, ZLIB_VERSION, (int)sizeof(stream));
	if (error != Z_OK) {
		*destLen = 0;
		return error;
	}

	/* The buffers are contiguous, so inflate() advances through them. */
	stream.next_in = source;
	stream.next_out = dest;
	in_left = sourceLen;
	out_left = *destLen;

	/* Hands over the buffers in pieces until inflate() cannot go on. */
	for (;;) {
		/* The next piece of the input, when the last one is used up. */
		if (stream.avail_in == 0) {
			piece = (uInt)in_left;
			if ((uLong)piece != in_left)
				piece = UINT_MAX;
			stream.avail_in = piece;
			in_left -= piece;
		}

		/* The next piece of the room, when the last one is full. */
		if (stream.avail_out == 0) {
			piece = (uInt)out_left;
			if ((uLong)piece != out_left)
				piece = UINT_MAX;
			stream.avail_out = piece;
			out_left -= piece;
		}

		/* Decompresses with both pieces. */
		error = inflate(&stream, Z_NO_FLUSH);
		if (error != Z_OK)
			break;
	}

	/* Reports the length written, whatever the outcome, and releases the stream. */
	*destLen = stream.total_out;
	(void)inflateEnd(&stream);

	/* A stream that did not end is the answer of the last call. */
	if (error != Z_STREAM_END)
		return error;

	/* Succeeded: the whole stream is in dest. */
	return Z_OK;
}

/* Puts every part of the state that one stream changes back to its beginning. */
static void
start_stream(
	z_streamp strm,
	struct internal_state *state)
{
	/* A raw stream starts with a block, a wrapped one with its two bytes. */
	state->phase = INFLATE_PHASE_BLOCK;
	if (state->zlib_framed != 0)
		state->phase = INFLATE_PHASE_WRAPPER;

	/* No bits are held and nothing is being read. */
	state->final_block = 0;
	state->reservoir = 0;
	state->reservoir_fill = 0;
	state->stored_left = 0;
	state->literal_count = 0;
	state->distance_count = 0;
	state->length_code_count = 0;
	state->described = 0;
	state->literals = NULL;
	state->distances = NULL;
	state->output_adler = 1;
	state->complaint = NULL;

	/* The area holds no output. */
	state->made = 0;
	state->given = 0;

	/* The counts and results the caller sees. */
	strm->total_in = 0;
	strm->total_out = 0;
	strm->msg = NULL;
	strm->adler = 1;
}

/* Takes one byte of input into the held bits, if there is one. */
static int
take_byte(
	z_streamp strm,
	struct internal_state *state)
{
	/* Nothing to take. */
	if (strm->avail_in == 0)
		return 0;

	/*
	 * A stream bit is packed from the low end of each byte (RFC 1951, 3.1.1),
	 * so a byte goes above the bits already held.
	 */
	state->reservoir |= (uint64_t)*strm->next_in << state->reservoir_fill;
	state->reservoir_fill += 8;
	strm->next_in++;
	strm->avail_in--;
	strm->total_in++;

	/* Succeeded: eight more bits are held. */
	return 1;
}

/* Takes bytes until at least count bits are held, and tells whether they are. */
static int
top_up_reservoir(
	z_streamp strm,
	struct internal_state *state,
	unsigned int count)
{
	int taken;

	/*
	 * Byte by byte, so that no byte past the piece is taken.  The bytes taken
	 * stay held for the next call when the input ends.
	 */
	while (state->reservoir_fill < count) {
		taken = take_byte(strm, state);
		if (taken == 0)
			return 0;
	}

	/* Succeeded: the bits are held. */
	return 1;
}

/* Consumes the low count bits held, at most 63 of them. */
static void
spend_reservoir(
	struct internal_state *state,
	unsigned int count)
{
	/* The following bits move down to the low end. */
	state->reservoir >>= count;
	state->reservoir_fill -= count;
}

/* Copies pending output into the caller's room and sums it. */
static void
hand_out(
	z_streamp strm,
	struct internal_state *state)
{
	size_t count;

	/* The smaller of what is pending and what fits. */
	count = state->made - state->given;
	if (count > strm->avail_out)
		count = strm->avail_out;

	/* With nothing to copy, the pointers are left alone. */
	if (count == 0)
		return;

	/* Gives the bytes to the caller. */
	memcpy(strm->next_out, state->area + state->given, count);

	/* The trailer of a zlib stream checks the output up to here (RFC 1950, 2.2). */
	if (state->zlib_framed != 0) {
		state->output_adler = adler32(state->output_adler, state->area + state->given, (uInt)count);
		strm->adler = state->output_adler;
	}

	/* The bytes are no longer pending. */
	state->given += count;
	strm->next_out += count;
	strm->avail_out -= (uInt)count;
	strm->total_out += count;
}

/*
 * Makes room in the area for one element.  Called only with nothing pending,
 * so only the history needs to be kept.
 */
static void
make_room(
	struct internal_state *state)
{
	/* There is room for the longest copy already. */
	if (INFLATE_AREA_END - state->made >= INFLATE_COPY_MAX)
		return;

	/* Moves the history to the front; no distance reaches farther back. */
	memmove(state->area, state->area + state->made - INFLATE_HISTORY, INFLATE_HISTORY);
	state->made = INFLATE_HISTORY;
	state->given = INFLATE_HISTORY;
}

/* Marks the stream broken for the given reason. */
static void
refuse(
	struct internal_state *state,
	enum inflate_fault fault)
{
	/* Every later call reports the same. */
	state->phase = INFLATE_PHASE_BROKEN;
	state->complaint = inflate_complaints[fault];
}

/* Does one piece of work that the current phase asks for. */
static enum inflate_step
work_on_phase(
	z_streamp strm,
	struct internal_state *state)
{
	enum inflate_step step;

	/* The finished and the broken stream have nothing to do. */
	step = INFLATE_BLOCKED;

	/* Reads what the phase expects. */
	switch (state->phase) {
	case INFLATE_PHASE_WRAPPER:
		step = read_wrapper(strm, state);
		break;
	case INFLATE_PHASE_BLOCK:
		step = read_block_head(strm, state);
		break;
	case INFLATE_PHASE_LENGTH_CODE:
		step = read_length_code(strm, state);
		break;
	case INFLATE_PHASE_LENGTHS:
		step = read_lengths(strm, state);
		break;
	case INFLATE_PHASE_STORED:
		step = copy_stored(strm, state);
		break;
	case INFLATE_PHASE_CODED:
		step = decode_coded(strm, state);
		break;
	case INFLATE_PHASE_TRAILER:
		step = read_trailer(strm, state);
		break;
	case INFLATE_PHASE_END:
		break;
	case INFLATE_PHASE_BROKEN:
		break;
	}

	/* Reports whether more work can follow. */
	return step;
}

/* Reads and checks the two bytes of the zlib wrapper (RFC 1950, 2.2). */
static enum inflate_step
read_wrapper(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned int method;
	unsigned int flags;
	int topped_up;

	/* Takes the two bytes: CMF, then FLG. */
	topped_up = top_up_reservoir(strm, state, 16);
	if (topped_up == 0)
		return INFLATE_BLOCKED;

	/* CMF, the compression method and window, is the first byte; FLG the second. */
	method = (unsigned int)(state->reservoir & 0xffu);
	flags = (unsigned int)((state->reservoir >> 8) & 0xffu);

	/* FCHECK makes the pair, CMF first, a multiple of 31. */
	if ((method * 256u + flags) % 31u != 0) {
		refuse(state, INFLATE_FAULT_HEADER);
		return INFLATE_BLOCKED;
	}

	/* CM is the low nibble of CMF, and 8 means deflate. */
	if ((method & 0x0fu) != 8u) {
		refuse(state, INFLATE_FAULT_METHOD);
		return INFLATE_BLOCKED;
	}

	/* CINFO is the high nibble, and 7 means the largest window, 32 KiB. */
	if ((method >> 4) > 7u) {
		refuse(state, INFLATE_FAULT_WINDOW);
		return INFLATE_BLOCKED;
	}

	/* FDICT announces a preset dictionary, which is not supported. */
	if ((flags & 0x20u) != 0) {
		refuse(state, INFLATE_FAULT_DICTIONARY);
		return INFLATE_BLOCKED;
	}

	/* The wrapper is consumed. */
	spend_reservoir(state, 16);
	state->phase = INFLATE_PHASE_BLOCK;

	/* Succeeded: the first block follows. */
	return INFLATE_ADVANCED;
}

/*
 * Reads the head of a block: its last-block bit and type, the lengths of a
 * stored block, and the code counts of a described one (RFC 1951, 3.2.3,
 * 3.2.4 and 3.2.7).
 */
static enum inflate_step
read_block_head(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned int final_block;
	unsigned int type;
	unsigned int padding;
	uint32_t length;
	uint32_t complement;
	int topped_up;
	int failed;

	/* Looks at the three bits every block starts with, without consuming them. */
	topped_up = top_up_reservoir(strm, state, 3);
	if (topped_up == 0)
		return INFLATE_BLOCKED;

	/* BFINAL marks the last block; BTYPE, above it, tells how it is coded. */
	final_block = (unsigned int)(state->reservoir & 1u);
	type = (unsigned int)((state->reservoir >> 1) & 3u);

	/* The fourth type is reserved. */
	if (type == 3u) {
		refuse(state, INFLATE_FAULT_BLOCK_TYPE);
		return INFLATE_BLOCKED;
	}

	/*
	 * A stored block: its two lengths start at the next byte boundary, which
	 * lies (bits held - 3) mod 8 bits ahead, whatever bytes are still to come.
	 */
	if (type == 0u) {
		/* Takes the padding and the 32 bits of the lengths together. */
		padding = (state->reservoir_fill - 3u) & 7u;
		topped_up = top_up_reservoir(strm, state, 3u + padding + 32u);
		if (topped_up == 0)
			return INFLATE_BLOCKED;

		/* LEN and NLEN, each with its low byte first; NLEN is the complement. */
		spend_reservoir(state, 3u + padding);
		length = (uint32_t)(state->reservoir & 0xffffu);
		complement = (uint32_t)((state->reservoir >> 16) & 0xffffu);
		if ((length ^ complement) != 0xffffu) {
			refuse(state, INFLATE_FAULT_STORED_LENGTH);
			return INFLATE_BLOCKED;
		}

		/* The head is consumed, and an empty block ends at once. */
		spend_reservoir(state, 32);
		state->final_block = (int)final_block;
		if (length == 0) {
			end_block(state);
			return INFLATE_ADVANCED;
		}

		/* Its bytes follow. */
		state->stored_left = length;
		state->phase = INFLATE_PHASE_STORED;
		return INFLATE_ADVANCED;
	}

	/* A block with the fixed codes of 3.2.6. */
	if (type == 1u) {
		/* The three bits are all of its head. */
		spend_reservoir(state, 3);
		state->final_block = (int)final_block;

		/* Selects the fixed tables, building them the first time. */
		failed = use_fixed_codes(state);
		if (failed != 0) {
			refuse(state, INFLATE_FAULT_FIXED_TABLE);
			return INFLATE_BLOCKED;
		}

		/* Its content follows. */
		state->phase = INFLATE_PHASE_CODED;
		return INFLATE_ADVANCED;
	}

	/* A described block: HLIT, HDIST and HCLEN follow the three bits. */
	topped_up = top_up_reservoir(strm, state, 17);
	if (topped_up == 0)
		return INFLATE_BLOCKED;

	/* The numbers of literal/length, distance and length-code codes. */
	state->literal_count = (unsigned int)((state->reservoir >> 3) & 31u) + 257u;
	state->distance_count = (unsigned int)((state->reservoir >> 8) & 31u) + 1u;
	state->length_code_count = (unsigned int)((state->reservoir >> 13) & 15u) + 4u;

	/* The literal/length alphabet ends at 285; 32 distance codes are accepted. */
	if (state->literal_count > 286u) {
		refuse(state, INFLATE_FAULT_CODE_COUNT);
		return INFLATE_BLOCKED;
	}

	/* The head is consumed; no length is decided yet. */
	spend_reservoir(state, 17);
	state->described = 0;
	state->final_block = (int)final_block;
	state->phase = INFLATE_PHASE_LENGTH_CODE;

	/* Succeeded: the lengths of the length code follow. */
	return INFLATE_ADVANCED;
}

/* Reads the 3-bit lengths of the length code and builds its table (RFC 1951, 3.2.7). */
static enum inflate_step
read_length_code(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned char lengths[INFLATE_LENGTH_CODES];
	unsigned int index;
	int topped_up;
	int failed;

	/* Takes all the lengths at once; there are at most 57 bits of them. */
	topped_up = top_up_reservoir(strm, state, 3u * state->length_code_count);
	if (topped_up == 0)
		return INFLATE_BLOCKED;

	/* The lengths that are not stored are zero. */
	memset(lengths, 0, sizeof(lengths));

	/* Puts each stored length at its place in the alphabet. */
	for (index = 0; index < state->length_code_count; index++) {
		lengths[inflate_length_order[index]] = (unsigned char)(state->reservoir & 7u);
		spend_reservoir(state, 3);
	}

	/* The code that describes the other codes must be complete. */
	failed = inflate_huffman_build(&state->length_table, lengths, INFLATE_LENGTH_CODES, 0);
	if (failed != 0) {
		refuse(state, INFLATE_FAULT_LENGTH_CODE);
		return INFLATE_BLOCKED;
	}

	/* The table is ready for the items of the two alphabets. */
	state->phase = INFLATE_PHASE_LENGTHS;

	/* Succeeded: the lengths of the two alphabets follow. */
	return INFLATE_ADVANCED;
}

/*
 * Reads one item of the code lengths of the two alphabets (RFC 1951, 3.2.7),
 * and builds the block's tables once all are known.
 */
static enum inflate_step
read_lengths(
	z_streamp strm,
	struct internal_state *state)
{
	enum inflate_huffman_result found;
	unsigned int symbol;
	unsigned int code_length;
	unsigned int extra;
	unsigned int base;
	unsigned int repeat;
	unsigned int value;
	unsigned int total;
	unsigned int index;
	int taken;
	int fault;

	/* Reads the item, taking a byte and reading it again until it is complete. */
	extra = 0;
	base = 1;
	for (;;) {
		/* Looks up the symbol of the item. */
		found = inflate_huffman_find(&state->length_table,
					     (uint32_t)state->reservoir,
					     state->reservoir_fill,
					     &symbol,
					     &code_length);
		if (found == INFLATE_HUFFMAN_NO_CODE) {
			refuse(state, INFLATE_FAULT_LENGTH_CODE);
			return INFLATE_BLOCKED;
		}

		/* A found symbol needs its extra bits too. */
		if (found == INFLATE_HUFFMAN_FOUND) {
			/* 16 repeats the last length, 17 and 18 repeat zero. */
			if (symbol < 16u) {
				extra = 0;
				base = 1;
			} else if (symbol == 16u) {
				/* There is no last length to repeat at the start. */
				if (state->described == 0) {
					refuse(state, INFLATE_FAULT_REPEAT);
					return INFLATE_BLOCKED;
				}

				extra = 2;
				base = 3;
			} else if (symbol == 17u) {
				extra = 3;
				base = 3;
			} else {
				extra = 7;
				base = 11;
			}

			/* The whole item is held. */
			if (state->reservoir_fill >= code_length + extra)
				break;
		}

		/* The item is not complete yet. */
		taken = take_byte(strm, state);
		if (taken == 0)
			return INFLATE_BLOCKED;
	}

	/* Consumes the code and the extra bits, which count the repeats. */
	spend_reservoir(state, code_length);
	repeat = base + (unsigned int)(state->reservoir & ((1u << extra) - 1u));
	spend_reservoir(state, extra);

	/* The length that is written. */
	value = 0;
	if (symbol < 16u)
		value = symbol;
	else if (symbol == 16u)
		value = state->lengths[state->described - 1u];

	/* A run may cross from the literal/length lengths into the distance ones, but not past the end. */
	total = state->literal_count + state->distance_count;
	if (repeat > total - state->described) {
		refuse(state, INFLATE_FAULT_REPEAT);
		return INFLATE_BLOCKED;
	}

	/* Writes the run. */
	for (index = 0; index < repeat; index++) {
		state->lengths[state->described] = (unsigned char)value;
		state->described++;
	}

	/* More items follow. */
	if (state->described < total)
		return INFLATE_ADVANCED;

	/* Builds the tables of the block now that every length is known. */
	fault = use_described_codes(state);
	if (fault != 0) {
		refuse(state, (enum inflate_fault)fault);
		return INFLATE_BLOCKED;
	}

	/* The block's content can be decoded now. */
	state->phase = INFLATE_PHASE_CODED;

	/* Succeeded: the content of the block follows. */
	return INFLATE_ADVANCED;
}

/* Copies bytes of a stored block from the input into the area. */
static enum inflate_step
copy_stored(
	z_streamp strm,
	struct internal_state *state)
{
	size_t count;

	/* Keeps room in the area for at least one byte. */
	make_room(state);

	/*
	 * No more than the block, the input, the room in the area and the caller's
	 * room, so that input is not taken for output that cannot be given.
	 */
	count = state->stored_left;
	if (count > strm->avail_in)
		count = strm->avail_in;
	if (count > strm->avail_out)
		count = strm->avail_out;
	if (count > INFLATE_AREA_END - state->made)
		count = INFLATE_AREA_END - state->made;
	if (count == 0)
		return INFLATE_BLOCKED;

	/* Moves the bytes from the input to the area. */
	memcpy(state->area + state->made, strm->next_in, count);
	state->made += count;
	strm->next_in += count;
	strm->avail_in -= (uInt)count;
	strm->total_in += count;
	state->stored_left -= (uint32_t)count;

	/* The last byte of the block ends it. */
	if (state->stored_left == 0)
		end_block(state);

	/* Succeeded: bytes were copied. */
	return INFLATE_ADVANCED;
}

/*
 * Reads one element of a block's content from held bits without consuming
 * anything (RFC 1951, 3.2.5 and 3.2.6).
 *
 * The low bit_count bits of bits are stream bits, bit 0 first.  With at least
 * INFLATE_ELEMENT_BITS of them the element is always decided.
 */
static inline enum inflate_element_kind
read_element(
	const struct inflate_huffman *literals,
	const struct inflate_huffman *distances,
	uint64_t bits,
	unsigned int bit_count,
	struct inflate_element *element)
{
	enum inflate_huffman_result found;
	const struct inflate_range *range;
	unsigned int available;
	unsigned int symbol;
	unsigned int code_length;
	unsigned int used;

	/* Looks up the literal/length code, which the table reads from 32 bits. */
	available = bit_count;
	if (available > 32u)
		available = 32u;
	found = inflate_huffman_find(literals, (uint32_t)bits, available, &symbol, &code_length);
	if (found == INFLATE_HUFFMAN_SHORT)
		return INFLATE_ELEMENT_SHORT;
	if (found == INFLATE_HUFFMAN_NO_CODE)
		return INFLATE_ELEMENT_NO_LENGTH;
	used = code_length;
	element->used = used;

	/* A value below 256 is a byte of output. */
	if (symbol < 256u) {
		element->literal = symbol;
		return INFLATE_ELEMENT_LITERAL;
	}

	/* 256 ends the block. */
	if (symbol == 256u)
		return INFLATE_ELEMENT_END_OF_BLOCK;

	/* 286 and 287 take part in the code but stand for no length. */
	if (symbol > 285u)
		return INFLATE_ELEMENT_NO_LENGTH;

	/* The extra bits of the length, least significant first. */
	range = &inflate_length_ranges[symbol - 257u];
	if (bit_count - used < range->extra)
		return INFLATE_ELEMENT_SHORT;
	element->length = range->first + ((unsigned int)(bits >> used) & ((1u << range->extra) - 1u));
	used += range->extra;

	/* The distance code follows. */
	available = bit_count - used;
	if (available > 32u)
		available = 32u;
	found = inflate_huffman_find(distances, (uint32_t)(bits >> used), available, &symbol, &code_length);
	if (found == INFLATE_HUFFMAN_SHORT)
		return INFLATE_ELEMENT_SHORT;
	if (found == INFLATE_HUFFMAN_NO_CODE)
		return INFLATE_ELEMENT_NO_DISTANCE;
	used += code_length;

	/* 30 and 31 stand for no distance. */
	if (symbol > 29u)
		return INFLATE_ELEMENT_NO_DISTANCE;

	/* The extra bits of the distance. */
	range = &inflate_distance_ranges[symbol];
	if (bit_count - used < range->extra)
		return INFLATE_ELEMENT_SHORT;
	element->distance = range->first + ((unsigned int)(bits >> used) & ((1u << range->extra) - 1u));
	used += range->extra;
	element->used = used;

	/* Succeeded: a whole copy is held. */
	return INFLATE_ELEMENT_COPY;
}

/*
 * Appends a copy of length bytes from distance bytes back to the area, where
 * made bytes are already there.  distance is 1 to made, and made + length is at
 * most INFLATE_AREA_END; up to INFLATE_CHUNK - 1 bytes past made + length may
 * be written.
 */
static inline void
append_copy(
	unsigned char *area,
	size_t made,
	size_t distance,
	size_t length)
{
	size_t far_distance;
	size_t head;
	size_t at;
	size_t end;

	/*
	 * The output repeats every distance bytes, so a multiple of the distance
	 * holds the same bytes; the smallest one of at least a chunk keeps the
	 * chunk copies below from overlapping.
	 */
	far_distance = distance;
	while (far_distance < INFLATE_CHUNK)
		far_distance += distance;

	/*
	 * The first bytes, until the far distance lies within the output, one at a
	 * time from one distance back.
	 */
	head = far_distance - distance;
	if (head > length)
		head = length;
	for (at = made; at < made + head; at++)
		area[at] = area[at - distance];

	/* The rest a chunk at a time, from bytes already written. */
	end = made + length;
	for (; at < end; at += INFLATE_CHUNK)
		memcpy(area + at, area + at - far_distance, INFLATE_CHUNK);
}

/* Reads eight bytes as a little-endian number, whatever the byte order of the machine. */
static inline uint64_t
load_bits(
	const unsigned char *bytes)
{
	uint64_t value;

	/* The first byte goes to the low end, as the bits of the stream do. */
	value = (uint64_t)bytes[0];
	value |= (uint64_t)bytes[1] << 8;
	value |= (uint64_t)bytes[2] << 16;
	value |= (uint64_t)bytes[3] << 24;
	value |= (uint64_t)bytes[4] << 32;
	value |= (uint64_t)bytes[5] << 40;
	value |= (uint64_t)bytes[6] << 48;
	value |= (uint64_t)bytes[7] << 56;

	/* The eight bytes as one number. */
	return value;
}

/*
 * Reads one element of a block's content and puts its output in the area; when
 * there is enough input and room, many ordinary ones at once.
 */
static enum inflate_step
decode_coded(
	z_streamp strm,
	struct internal_state *state)
{
	struct inflate_element element;
	enum inflate_element_kind kind;
	size_t decoded;
	int taken;
	int fast;

	/* Keeps room in the area for one element of any length. */
	make_room(state);

	/*
	 * The fast reader needs eight bytes ahead of it, room for output, and no
	 * more than 7 bits held.
	 */
	fast = 0;
	if (state->reservoir_fill <= 7 && strm->avail_in >= 8 && strm->avail_out >= 1)
		fast = 1;
	if (fast != 0) {
		/* Whatever it stops at is read again by the careful reader below. */
		decoded = decode_run(strm, state);
		if (decoded != 0)
			return INFLATE_ADVANCED;
	}

	/* Reads the element, taking a byte and reading it again until it is complete. */
	for (;;) {
		kind = read_element(state->literals,
				    state->distances,
				    state->reservoir,
				    state->reservoir_fill,
				    &element);
		if (kind != INFLATE_ELEMENT_SHORT)
			break;

		/* The element is not complete yet. */
		taken = take_byte(strm, state);
		if (taken == 0)
			return INFLATE_BLOCKED;
	}

	/* Puts the element's output in the area, or ends or refuses the block. */
	switch (kind) {
	case INFLATE_ELEMENT_LITERAL:
		spend_reservoir(state, element.used);
		state->area[state->made] = (unsigned char)element.literal;
		state->made++;
		break;
	case INFLATE_ELEMENT_COPY:
		/* A copy must not reach to before the first byte of the output. */
		if (element.distance > state->made) {
			refuse(state, INFLATE_FAULT_DISTANCE);
			return INFLATE_BLOCKED;
		}

		spend_reservoir(state, element.used);
		append_copy(state->area, state->made, element.distance, element.length);
		state->made += element.length;
		break;
	case INFLATE_ELEMENT_END_OF_BLOCK:
		spend_reservoir(state, element.used);
		end_block(state);
		break;
	case INFLATE_ELEMENT_NO_LENGTH:
		refuse(state, INFLATE_FAULT_LENGTH_SYMBOL);
		return INFLATE_BLOCKED;
	case INFLATE_ELEMENT_NO_DISTANCE:
		refuse(state, INFLATE_FAULT_DISTANCE_SYMBOL);
		return INFLATE_BLOCKED;
	case INFLATE_ELEMENT_SHORT:
		break;
	}

	/* Succeeded: the element was consumed. */
	return INFLATE_ADVANCED;
}

/*
 * Decodes ordinary elements straight from the input ahead, stopping without
 * consuming at anything else: the end of the block, a broken code, a copy that
 * reaches too far, a full area or caller's room, or too little input ahead.
 * Returns the number of elements decoded.
 *
 * It needs no more than 7 bits held and 8 bytes of input, and nothing pending.
 * It looks at bytes of input without taking them; at the end it takes exactly
 * those whose bits it consumed, so the state left is the one the careful
 * reader would have left at the same place.
 */
static size_t
decode_run(
	z_streamp strm,
	struct internal_state *state)
{
	struct inflate_element element;
	enum inflate_element_kind kind;
	const unsigned char *input;
	uint64_t word;
	unsigned int carried_count;
	unsigned int valid;
	unsigned int leftover_count;
	size_t consumed;
	size_t past;
	size_t index;
	size_t taken;
	size_t made;
	size_t limit;
	size_t room;
	size_t decoded;

	/* The output may grow only as far as it can all be handed out. */
	made = state->made;
	room = INFLATE_AREA_END - made;
	if (room > strm->avail_out)
		room = strm->avail_out;
	limit = made + room;

	/*
	 * The word starts with the held bits, followed by the input.  The top bits
	 * of the eighth byte do not fit and are read again later.
	 */
	input = strm->next_in;
	carried_count = state->reservoir_fill;
	word = load_bits(input);
	word = state->reservoir | (word << carried_count);
	valid = 64;

	/*
	 * consumed counts the bits used.  Each element makes at least one byte of
	 * the area, so it stays far below what a size_t holds.
	 */
	consumed = 0;
	decoded = 0;
	for (;;) {
		/* Loads the word again when it may not hold a whole element. */
		if (valid < INFLATE_ELEMENT_BITS) {
			/*
			 * The first load held 64 bits, so more than 16 have been used since,
			 * which is past the bits that were held.
			 */
			past = consumed - carried_count;
			index = past >> 3;
			if (index + 8 > strm->avail_in)
				break;
			word = load_bits(input + index) >> (past & 7u);
			valid = 64u - (unsigned int)(past & 7u);
		}

		/* Reads one element, which the valid bits always decide. */
		kind = read_element(state->literals, state->distances, word, valid, &element);

		/* Only literals and copies that fit are taken here. */
		if (kind == INFLATE_ELEMENT_LITERAL) {
			if (made == limit)
				break;
			state->area[made] = (unsigned char)element.literal;
			made++;
		} else if (kind == INFLATE_ELEMENT_COPY) {
			if (element.distance > made)
				break;
			if (element.length > limit - made)
				break;
			append_copy(state->area, made, element.distance, element.length);
			made += element.length;
		} else {
			break;
		}

		/* The element is consumed. */
		word >>= element.used;
		valid -= element.used;
		consumed += element.used;
		decoded++;
	}

	/*
	 * Takes the input bytes whose bits were consumed,
	 * ceil((consumed - carried_count) / 8)
	 * of them, and holds what is left of the last one (at most 7 bits).
	 */
	state->made = made;
	if (consumed <= carried_count) {
		state->reservoir >>= consumed;
		state->reservoir_fill = carried_count - (unsigned int)consumed;
		return decoded;
	}

	past = consumed - carried_count;
	taken = (past + 7) >> 3;
	leftover_count = (unsigned int)(taken * 8 - past);
	state->reservoir = 0;
	if (leftover_count != 0)
		state->reservoir = input[taken - 1] >> (8u - leftover_count);
	state->reservoir_fill = leftover_count;
	strm->next_in += taken;
	strm->avail_in -= (uInt)taken;
	strm->total_in += taken;

	/* Succeeded: the elements are in the area. */
	return decoded;
}

/*
 * Reads the Adler-32 that ends a zlib stream and compares it with the one of
 * the output (RFC 1950, 2.2).
 */
static enum inflate_step
read_trailer(
	z_streamp strm,
	struct internal_state *state)
{
	unsigned int padding;
	uint32_t stored;
	int topped_up;

	/* The checksum starts at the next byte boundary. */
	padding = state->reservoir_fill & 7u;
	topped_up = top_up_reservoir(strm, state, padding + 32u);
	if (topped_up == 0)
		return INFLATE_BLOCKED;

	/* The rest of the last block's byte is skipped. */
	spend_reservoir(state, padding);

	/* The four bytes are stored with the most significant one first. */
	stored = (uint32_t)(state->reservoir & 0xffu) << 24;
	stored |= (uint32_t)((state->reservoir >> 8) & 0xffu) << 16;
	stored |= (uint32_t)((state->reservoir >> 16) & 0xffu) << 8;
	stored |= (uint32_t)((state->reservoir >> 24) & 0xffu);
	spend_reservoir(state, 32);

	/* All the output has been handed out and summed by now. */
	if (stored != (uint32_t)state->output_adler) {
		refuse(state, INFLATE_FAULT_CHECK);
		return INFLATE_BLOCKED;
	}

	/* The stream ends here. */
	state->phase = INFLATE_PHASE_END;

	/* Succeeded: the stream is complete. */
	return INFLATE_ADVANCED;
}

/* Selects the fixed codes of RFC 1951, 3.2.6, building their tables once. */
static int
use_fixed_codes(
	struct internal_state *state)
{
	unsigned char lengths[INFLATE_HUFFMAN_SYMBOLS];
	unsigned int symbol;
	int failed;

	/* Builds the tables the first time they are wanted. */
	if (state->fixed_ready == 0) {
		/* Literal/length codes: 8 bits to 143, 9 to 255, 7 to 279, 8 to 287. */
		for (symbol = 0; symbol < 288u; symbol++) {
			if (symbol < 144u)
				lengths[symbol] = 8;
			else if (symbol < 256u)
				lengths[symbol] = 9;
			else if (symbol < 280u)
				lengths[symbol] = 7;
			else
				lengths[symbol] = 8;
		}

		/* The complete literal/length code. */
		failed = inflate_huffman_build(&state->fixed_literal_table, lengths, 288, 0);
		if (failed != 0)
			return -1;

		/* The 32 distance codes of 5 bits each. */
		for (symbol = 0; symbol < 32u; symbol++)
			lengths[symbol] = 5;

		/* The complete distance code. */
		failed = inflate_huffman_build(&state->fixed_distance_table, lengths, 32, 0);
		if (failed != 0)
			return -1;

		state->fixed_ready = 1;
	}

	/* The block reads through the fixed tables. */
	state->literals = &state->fixed_literal_table;
	state->distances = &state->fixed_distance_table;

	/* Succeeded: the block decodes with the fixed tables. */
	return 0;
}

/*
 * Builds the tables of a described block from the code lengths read, and
 * returns zero or the reason the lengths are refused.
 */
static int
use_described_codes(
	struct internal_state *state)
{
	const unsigned char *distance_lengths;
	int allow_unused;
	int failed;

	/* A block without an end-of-block code could never end. */
	if (state->lengths[256] == 0)
		return INFLATE_FAULT_NO_END;

	/* The literal/length code. */
	allow_unused = may_leave_unused(state->lengths, state->literal_count);
	failed = inflate_huffman_build(&state->literal_table, state->lengths, state->literal_count, allow_unused);
	if (failed != 0)
		return INFLATE_FAULT_CODE_LENGTHS;

	/* The distance code, whose lengths follow the literal/length ones. */
	distance_lengths = state->lengths + state->literal_count;
	allow_unused = may_leave_unused(distance_lengths, state->distance_count);
	failed = inflate_huffman_build(&state->distance_table, distance_lengths, state->distance_count, allow_unused);
	if (failed != 0)
		return INFLATE_FAULT_CODE_LENGTHS;

	/* The block reads through its own tables. */
	state->literals = &state->literal_table;
	state->distances = &state->distance_table;

	/* Succeeded: both tables are built. */
	return 0;
}

/*
 * Tells whether a code may leave bit patterns unused: only when it has no
 * symbol, or one symbol of one bit (RFC 1951, 3.2.7).
 */
static int
may_leave_unused(
	const unsigned char *lengths,
	unsigned int count)
{
	unsigned int symbol;
	unsigned int used;
	unsigned int one_bit;

	/* Counts the symbols that have a code, and those of one bit. */
	used = 0;
	one_bit = 0;
	for (symbol = 0; symbol < count; symbol++) {
		if (lengths[symbol] != 0)
			used++;
		if (lengths[symbol] == 1)
			one_bit++;
	}

	/* A code with no symbol at all. */
	if (used == 0)
		return 1;

	/* A code with a single symbol of one bit. */
	if (used == 1 && one_bit == 1)
		return 1;

	/* Any other code must use every pattern. */
	return 0;
}

/* Moves to what follows a finished block. */
static void
end_block(
	struct internal_state *state)
{
	/* Another block follows. */
	if (state->final_block == 0) {
		state->phase = INFLATE_PHASE_BLOCK;
		return;
	}

	/* A zlib stream ends with its checksum. */
	if (state->zlib_framed != 0) {
		state->phase = INFLATE_PHASE_TRAILER;
		return;
	}

	/* A raw stream is done; the bits of its last byte are not wanted. */
	state->reservoir = 0;
	state->reservoir_fill = 0;
	state->phase = INFLATE_PHASE_END;
}
