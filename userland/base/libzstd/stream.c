/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of <zstd/zstd.h>: a machine that reads Zstandard frames (RFC 8878)
 * from input that arrives in pieces of any size.
 *
 * The output of a frame is kept in one buffer that holds at least a window of
 * the latest bytes, and is handed to the caller from there.  Nothing more is
 * decoded while bytes wait to be given.  A compressed block is gathered whole
 * before block.c decodes it, and stored and repeated blocks are copied as they
 * arrive.  Every size read from the input is checked before it is used, and
 * an error is kept: the decoder reports it from then on.
 */

#include <stdlib.h>
#include <string.h>

#include <zstd/zstd.h>

#include "zstd-private.h"

/* The first four bytes of a frame and of a skippable frame (the low four bits of the latter are free). */
#define MAGIC			0xfd2fb528U
#define SKIPPABLE_MAGIC		0x184d2a50U
#define SKIPPABLE_MASK		0xfffffff0U

/* The window limit a decoder starts with, and the range a caller may set, as powers of two. */
#define WINDOW_LOG_DEFAULT	27
#define WINDOW_LOG_LEAST	10
#define WINDOW_LOG_MOST		27

/* The history a frame starts with when its content size does not ask for less. */
#define HISTORY_FIRST		((size_t)64U * 1024U)

/* The most a frame header takes after its descriptor byte (13), rounded up. */
#define HEADER_MOST		16U

/* The descriptor byte of a frame header. */
#define FHD_SINGLE_SEGMENT	0x20U
#define FHD_RESERVED		0x08U
#define FHD_CHECKSUM		0x04U
#define FHD_DICTIONARY_MASK	0x03U

/* The kinds of a block. */
#define BLOCK_RLE		1U
#define BLOCK_COMPRESSED	2U
#define BLOCK_RESERVED		3U

/* What the machine reads next, in the order the bytes of a frame come. */
enum zstd_phase {
	PHASE_MAGIC,
	PHASE_SKIP_SIZE,
	PHASE_SKIP,
	PHASE_DESCRIPTOR,
	PHASE_HEADER,
	PHASE_BLOCK_HEADER,
	PHASE_RAW,
	PHASE_RLE,
	PHASE_COMPRESSED,
	PHASE_CHECKSUM,
	PHASE_END
};

/* What one step of the machine came to: bytes moved, more are needed, or the error is set. */
enum zstd_step {
	STEP_ON,
	STEP_WAIT,
	STEP_BAD
};

/*
 * One decoder.  It lives from ZSTD_createDStream to ZSTD_freeDStream and reads
 * frame after frame; the history and the block buffer are kept between them.
 * Once error is set nothing is read or given any more.
 */
struct ZSTD_DCtx_s {
	enum zstd_phase phase;
	ZSTD_ErrorCode error;
	int window_log_max;

	/* The bytes of a field that arrived so far. */
	unsigned char held[HEADER_MOST];
	size_t held_count;

	/* What the frame header said. */
	unsigned descriptor;
	size_t header_length;
	int has_size;
	uint64_t content_size;

	/* The block being read: whether it ends the frame, what is left of it and, packed, how much arrived. */
	int last_block;
	size_t block_left;
	size_t block_held;
	unsigned char rle_byte;
	int rle_read;

	/* What is left of a skippable frame. */
	uint32_t skip_left;

	struct zstd_history history;
	struct zstd_hash hash;
	struct zstd_tables *tables;
	unsigned char *block;
};

static size_t zstd_error_value(ZSTD_ErrorCode error);
static uint64_t zstd_read_le(const unsigned char *bytes, size_t count);
static int zstd_collect(ZSTD_DStream *stream, ZSTD_inBuffer *input, size_t want);
static void zstd_give(struct zstd_history *history, ZSTD_outBuffer *output);
static int zstd_room(struct zstd_history *history, size_t want);
static int zstd_history_start(ZSTD_DStream *stream, size_t window);
static size_t zstd_block_most(const ZSTD_DStream *stream);
static void zstd_take_output(ZSTD_DStream *stream, size_t before);
static int zstd_output_pending(const ZSTD_DStream *stream);
static size_t zstd_hint(const ZSTD_DStream *stream);
static enum zstd_step zstd_step_magic(ZSTD_DStream *stream, ZSTD_inBuffer *input);
static enum zstd_step zstd_step_skip(ZSTD_DStream *stream, ZSTD_inBuffer *input);
static enum zstd_step zstd_step_descriptor(ZSTD_DStream *stream, ZSTD_inBuffer *input);
static enum zstd_step zstd_step_header(ZSTD_DStream *stream, ZSTD_inBuffer *input);
static enum zstd_step zstd_step_block_header(ZSTD_DStream *stream, ZSTD_inBuffer *input);
static enum zstd_step zstd_step_raw(ZSTD_DStream *stream, ZSTD_inBuffer *input, const ZSTD_outBuffer *output);
static enum zstd_step zstd_step_rle(ZSTD_DStream *stream, ZSTD_inBuffer *input, const ZSTD_outBuffer *output);
static enum zstd_step zstd_step_compressed(ZSTD_DStream *stream, ZSTD_inBuffer *input);
static enum zstd_step zstd_step_checksum(ZSTD_DStream *stream, ZSTD_inBuffer *input);
static enum zstd_step zstd_block_done(ZSTD_DStream *stream);

/*
 * Makes a decoder, ready for the first byte of a frame.
 */
ZSTD_DStream *
ZSTD_createDStream(void)
{
	ZSTD_DStream *stream;

	/* Takes the memory of the decoder itself. */
	stream = calloc(1, sizeof(*stream));
	if (stream == NULL)
		return NULL;

	/* Takes the tables that compressed blocks share. */
	stream->tables = zstd_tables_new();
	if (stream->tables == NULL) {
		free(stream);
		return NULL;
	}

	/* Starts at the magic number with the default limit. */
	stream->phase = PHASE_MAGIC;
	stream->error = ZSTD_error_no_error;
	stream->window_log_max = WINDOW_LOG_DEFAULT;

	/* Succeeded: the caller owns the decoder. */
	return stream;
}

/*
 * Frees a decoder and everything it holds.
 */
size_t
ZSTD_freeDStream(
	ZSTD_DStream *stream)
{
	/* Nothing to free. */
	if (stream == NULL)
		return 0;

	/* Gives back the history, the block buffer, the tables and the decoder. */
	free(stream->history.bytes);
	free(stream->block);
	zstd_tables_free(stream->tables);
	free(stream);

	/* Succeeded: all is freed. */
	return 0;
}

/*
 * Changes a setting of a decoder, between frames.
 */
size_t
ZSTD_DCtx_setParameter(
	ZSTD_DCtx *stream,
	ZSTD_dParameter parameter,
	int value)
{
	size_t failed;

	/* A failed decoder stays failed. */
	if (stream->error != ZSTD_error_no_error) {
		failed = zstd_error_value(stream->error);
		return failed;
	}

	/* Only the window limit can be set. */
	if (parameter != ZSTD_d_windowLogMax) {
		failed = zstd_error_value(ZSTD_error_parameter_unsupported);
		return failed;
	}

	/* The limit is within what the library holds. */
	if (value < WINDOW_LOG_LEAST || value > WINDOW_LOG_MOST) {
		failed = zstd_error_value(ZSTD_error_parameter_outOfBound);
		return failed;
	}

	/* A frame in progress keeps the limit it was checked against. */
	if (stream->phase != PHASE_MAGIC || stream->held_count != 0) {
		failed = zstd_error_value(ZSTD_error_GENERIC);
		return failed;
	}

	stream->window_log_max = value;

	/* Succeeded: the next frame is checked against the new limit. */
	return 0;
}

/*
 * Decodes what it can of the input into the output.
 */
size_t
ZSTD_decompressStream(
	ZSTD_DStream *stream,
	ZSTD_outBuffer *output,
	ZSTD_inBuffer *input)
{
	enum zstd_step step;
	size_t failed;
	size_t hint;
	int pending;

	/* A failed decoder stays failed. */
	if (stream->error != ZSTD_error_no_error) {
		failed = zstd_error_value(stream->error);
		return failed;
	}

	/* Refuses positions beyond their buffers. */
	if (output->pos > output->size) {
		stream->error = ZSTD_error_dstSize_tooSmall;
		failed = zstd_error_value(stream->error);
		return failed;
	}
	if (input->pos > input->size) {
		stream->error = ZSTD_error_srcSize_wrong;
		failed = zstd_error_value(stream->error);
		return failed;
	}

	/* Goes on until a frame ends, the input runs out or the output is full. */
	for (;;) {
		/* Gives what is decoded and not yet given; nothing more is decoded while some waits. */
		zstd_give(&stream->history, output);
		pending = zstd_output_pending(stream);
		if (pending != 0)
			return 1;

		/* All of a finished frame is with the caller: the next call starts a new one. */
		if (stream->phase == PHASE_END) {
			stream->phase = PHASE_MAGIC;
			return 0;
		}

		/* Reads the next part of the frame. */
		step = STEP_ON;
		switch (stream->phase) {
		case PHASE_MAGIC:
		case PHASE_SKIP_SIZE:
			step = zstd_step_magic(stream, input);
			break;
		case PHASE_SKIP:
			step = zstd_step_skip(stream, input);
			break;
		case PHASE_DESCRIPTOR:
			step = zstd_step_descriptor(stream, input);
			break;
		case PHASE_HEADER:
			step = zstd_step_header(stream, input);
			break;
		case PHASE_BLOCK_HEADER:
			step = zstd_step_block_header(stream, input);
			break;
		case PHASE_RAW:
			step = zstd_step_raw(stream, input, output);
			break;
		case PHASE_RLE:
			step = zstd_step_rle(stream, input, output);
			break;
		case PHASE_COMPRESSED:
			step = zstd_step_compressed(stream, input);
			break;
		case PHASE_CHECKSUM:
			step = zstd_step_checksum(stream, input);
			break;
		case PHASE_END:
			break;
		}

		/* Stops at an error, and at a lack of input or of room. */
		if (step == STEP_BAD) {
			failed = zstd_error_value(stream->error);
			return failed;
		}
		if (step == STEP_WAIT) {
			hint = zstd_hint(stream);
			return hint;
		}
	}
}

/*
 * Decodes whole frames held in memory into one buffer.
 */
size_t
ZSTD_decompress(
	void *destination,
	size_t capacity,
	const void *source,
	size_t length)
{
	ZSTD_DStream *stream;
	ZSTD_inBuffer input;
	ZSTD_outBuffer output;
	ZSTD_ErrorCode reason;
	size_t result;
	size_t before_in;
	size_t before_out;
	size_t failed;
	unsigned error;
	int pending;

	/* Makes a decoder for these frames only. */
	stream = ZSTD_createDStream();
	if (stream == NULL) {
		failed = zstd_error_value(ZSTD_error_memory_allocation);
		return failed;
	}

	/* Points at the whole of the input and of the room. */
	input.src = source;
	input.size = length;
	input.pos = 0;
	output.dst = destination;
	output.size = capacity;
	output.pos = 0;

	/* Decodes frame after frame while input is left and something moves. */
	result = 0;
	while (input.pos < input.size) {
		before_in = input.pos;
		before_out = output.pos;
		result = ZSTD_decompressStream(stream, &output, &input);
		error = ZSTD_isError(result);
		if (error != 0)
			break;

		/* A frame ended, or bytes moved: there may be more to do. */
		if (result == 0)
			continue;
		if (input.pos != before_in || output.pos != before_out)
			continue;
		break;
	}

	/* A frame left unfinished: either the room is too small for what waits, or the input ended early. */
	error = ZSTD_isError(result);
	if (error == 0 && result != 0) {
		pending = zstd_output_pending(stream);
		reason = ZSTD_error_srcSize_wrong;
		if (pending != 0)
			reason = ZSTD_error_dstSize_tooSmall;
		else if (stream->phase == PHASE_RLE && stream->rle_read != 0 && stream->block_left != 0)
			reason = ZSTD_error_dstSize_tooSmall;
		else if (input.pos < input.size && output.pos == output.size)
			reason = ZSTD_error_dstSize_tooSmall;
		result = zstd_error_value(reason);
	} else if (error == 0) {
		/* Every frame ended: the size is what they made. */
		result = output.pos;
	}

	ZSTD_freeDStream(stream);

	/* Succeeded or failed: the size made, or the error. */
	return result;
}

/*
 * Reports whether a returned size is an error.
 */
unsigned
ZSTD_isError(
	size_t code)
{
	/* The errors are the top values of size_t. */
	if (code > (size_t)0 - 120U)
		return 1U;

	/* Succeeded: an ordinary size. */
	return 0;
}

/*
 * Reports which error a returned size is.
 */
ZSTD_ErrorCode
ZSTD_getErrorCode(
	size_t code)
{
	unsigned error;

	/* An ordinary size is no error. */
	error = ZSTD_isError(code);
	if (error == 0)
		return ZSTD_error_no_error;

	/* Succeeded: the error the size carries. */
	return (ZSTD_ErrorCode)((size_t)0 - code);
}

/*
 * Reports an error's name.
 */
const char *
ZSTD_getErrorName(
	size_t code)
{
	ZSTD_ErrorCode error;

	/* Names the error the size carries. */
	error = ZSTD_getErrorCode(code);
	switch (error) {
	case ZSTD_error_no_error:
		return "no error";
	case ZSTD_error_GENERIC:
		return "the call is not allowed now";
	case ZSTD_error_prefix_unknown:
		return "the data does not start as a Zstandard frame";
	case ZSTD_error_frameParameter_unsupported:
		return "the frame header uses a reserved feature";
	case ZSTD_error_frameParameter_windowTooLarge:
		return "the frame needs a larger window than allowed";
	case ZSTD_error_corruption_detected:
		return "the data is damaged";
	case ZSTD_error_checksum_wrong:
		return "the checksum does not match";
	case ZSTD_error_dictionary_wrong:
		return "the frame needs a dictionary";
	case ZSTD_error_parameter_unsupported:
		return "the parameter or block kind is not supported";
	case ZSTD_error_parameter_outOfBound:
		return "the parameter is out of range";
	case ZSTD_error_memory_allocation:
		return "there is not enough memory";
	case ZSTD_error_dstSize_tooSmall:
		return "the output buffer is too small";
	case ZSTD_error_srcSize_wrong:
		return "the input ends inside a frame";
	}

	/* Succeeded: an error this library does not name. */
	return "unknown error";
}

/* Makes the size that reports an error. */
static size_t
zstd_error_value(
	ZSTD_ErrorCode error)
{
	/* Succeeded: the error's place among the top values of size_t. */
	return (size_t)0 - (size_t)error;
}

/* Reads a little-endian number of up to 8 bytes. */
static uint64_t
zstd_read_le(
	const unsigned char *bytes,
	size_t count)
{
	uint64_t value;
	size_t at;

	/* Puts the bytes in from the highest down. */
	value = 0;
	for (at = count; at > 0; at--)
		value = (value << 8) | bytes[at - 1U];

	/* Succeeded: the number. */
	return value;
}

/* Gathers want bytes of a field across calls; 1 when they are all in held, which then starts again. */
static int
zstd_collect(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input,
	size_t want)
{
	const unsigned char *bytes;
	size_t count;

	/* Takes what there is, up to what the field still lacks. */
	count = want - stream->held_count;
	if (count > input->size - input->pos)
		count = input->size - input->pos;
	if (count != 0) {
		bytes = input->src;
		memcpy(stream->held + stream->held_count, bytes + input->pos, count);
		stream->held_count += count;
		input->pos += count;
	}

	/* The field waits for more. */
	if (stream->held_count < want)
		return 0;

	stream->held_count = 0;

	/* Succeeded: the field is whole. */
	return 1;
}

/* Hands decoded bytes to the caller while there is room. */
static void
zstd_give(
	struct zstd_history *history,
	ZSTD_outBuffer *output)
{
	unsigned char *destination;
	size_t count;

	/* The smaller of what waits and what fits. */
	count = history->made - history->given;
	if (count > output->size - output->pos)
		count = output->size - output->pos;
	if (count == 0)
		return;

	/* Copies them out. */
	destination = output->dst;
	memcpy(destination + output->pos, history->bytes + history->given, count);
	output->pos += count;
	history->given += count;
}

/*
 * Makes want free bytes after made: the buffer is doubled up to its limit, and
 * when it is at the limit the last window of bytes moves to the front.  The
 * caller has given everything.  0, or ZSTD_error_memory_allocation.
 */
static int
zstd_room(
	struct zstd_history *history,
	size_t want)
{
	unsigned char *bytes;
	size_t limit;
	size_t extra;
	size_t size;
	size_t keep;

	/* There is room already. */
	if (history->size - history->made >= want)
		return 0;

	/* The most the buffer needs: a window, a block, and slack so that it moves seldom. */
	extra = history->window / 2U;
	if (extra < HISTORY_FIRST)
		extra = HISTORY_FIRST;
	limit = history->window + ZSTD_BLOCK_MAX + extra;

	/* Doubles the buffer, up to that. */
	if (history->size < limit) {
		size = history->size * 2U;
		if (size < history->made + want)
			size = history->made + want;
		if (size > limit)
			size = limit;
		bytes = realloc(history->bytes, size);
		if (bytes == NULL)
			return ZSTD_error_memory_allocation;
		history->bytes = bytes;
		history->size = size;
	}

	/* Enough now. */
	if (history->size - history->made >= want)
		return 0;

	/* At the limit: keeps the window, within which every later match reaches. */
	keep = history->made;
	if (keep > history->window)
		keep = history->window;
	if (keep != 0)
		memmove(history->bytes, history->bytes + history->made - keep, keep);
	history->made = keep;
	history->given = keep;

	/* Succeeded: a window and a block fit. */
	return 0;
}

/* Sets up the history of a new frame, reusing the buffer of the last when the window is the same. */
static int
zstd_history_start(
	ZSTD_DStream *stream,
	size_t window)
{
	struct zstd_history *history;
	size_t size;

	/* A different window starts from a fresh buffer. */
	history = &stream->history;
	if (history->bytes != NULL && history->window != window) {
		free(history->bytes);
		history->bytes = NULL;
		history->size = 0;
	}

	/* Nothing of the last frame's output can be reached. */
	history->window = window;
	history->made = 0;
	history->given = 0;
	history->total = 0;

	/* The last frame's buffer will do. */
	if (history->bytes != NULL)
		return 0;

	/* The buffer starts small, and no larger than the content when that is known. */
	size = HISTORY_FIRST;
	if (stream->has_size != 0 && stream->content_size < (uint64_t)size)
		size = (size_t)stream->content_size;
	if (size < 1U)
		size = 1U;
	history->bytes = malloc(size);
	if (history->bytes == NULL)
		return ZSTD_error_memory_allocation;
	history->size = size;

	/* Succeeded: the history is empty. */
	return 0;
}

/* The most bytes one block of the frame may make: the window, and 128 KB at most. */
static size_t
zstd_block_most(
	const ZSTD_DStream *stream)
{
	size_t most;

	/* The smaller of the two. */
	most = stream->history.window;
	if (most > ZSTD_BLOCK_MAX)
		most = ZSTD_BLOCK_MAX;

	/* Succeeded: the limit. */
	return most;
}

/* Counts the bytes added after before into the checksum and the frame's total. */
static void
zstd_take_output(
	ZSTD_DStream *stream,
	size_t before)
{
	size_t count;

	/* The checksum is kept only for a frame that carries one. */
	count = stream->history.made - before;
	if ((stream->descriptor & FHD_CHECKSUM) != 0)
		zstd_hash_add(&stream->hash, stream->history.bytes + before, count);

	stream->history.total += count;
}

/* Whether decoded bytes wait to be given. */
static int
zstd_output_pending(
	const ZSTD_DStream *stream)
{
	/* Bytes made and not given. */
	if (stream->history.given < stream->history.made)
		return 1;

	/* Succeeded: nothing waits. */
	return 0;
}

/* How many bytes of input would help next: never 0, and never a value that looks like an error. */
static size_t
zstd_hint(
	const ZSTD_DStream *stream)
{
	size_t count;

	/* The part still lacking of what is being read. */
	count = 1;
	switch (stream->phase) {
	case PHASE_MAGIC:
	case PHASE_SKIP_SIZE:
		count = 4U - stream->held_count;
		break;
	case PHASE_SKIP:
		/* A skippable frame can be 4 GB, which would look like an error where size_t has 32 bits. */
		count = stream->skip_left;
		if (count > ZSTD_BLOCK_MAX)
			count = ZSTD_BLOCK_MAX;
		break;
	case PHASE_HEADER:
		count = stream->header_length - stream->held_count;
		break;
	case PHASE_BLOCK_HEADER:
		count = 3U - stream->held_count;
		break;
	case PHASE_RAW:
		count = stream->block_left;
		break;
	case PHASE_COMPRESSED:
		count = stream->block_left - stream->block_held;
		break;
	case PHASE_CHECKSUM:
		count = 4U - stream->held_count;
		break;
	case PHASE_DESCRIPTOR:
	case PHASE_RLE:
	case PHASE_END:
		break;
	}

	/* A block waiting only for room asks for one byte. */
	if (count == 0)
		count = 1;

	/* Succeeded: the hint. */
	return count;
}

/* Reads the magic number of the next frame, or the size of a skippable one. */
static enum zstd_step
zstd_step_magic(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input)
{
	uint32_t value;
	int whole;

	/* Both fields are 4 bytes. */
	whole = zstd_collect(stream, input, 4U);
	if (whole == 0)
		return STEP_WAIT;
	value = (uint32_t)zstd_read_le(stream->held, 4U);

	/* The size of a skippable frame's data. */
	if (stream->phase == PHASE_SKIP_SIZE) {
		stream->skip_left = value;
		stream->phase = PHASE_SKIP;
		return STEP_ON;
	}

	/* A skippable frame. */
	if ((value & SKIPPABLE_MASK) == SKIPPABLE_MAGIC) {
		stream->phase = PHASE_SKIP_SIZE;
		return STEP_ON;
	}

	/* Only Zstandard frames are read. */
	if (value != MAGIC) {
		stream->error = ZSTD_error_prefix_unknown;
		return STEP_BAD;
	}

	stream->phase = PHASE_DESCRIPTOR;

	/* Succeeded: a frame header follows. */
	return STEP_ON;
}

/* Drops the data of a skippable frame. */
static enum zstd_step
zstd_step_skip(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input)
{
	size_t count;

	/* Takes what there is of it. */
	count = stream->skip_left;
	if (count > input->size - input->pos)
		count = input->size - input->pos;
	input->pos += count;
	stream->skip_left -= (uint32_t)count;

	/* The rest is still to come. */
	if (stream->skip_left != 0)
		return STEP_WAIT;

	stream->phase = PHASE_END;

	/* Succeeded: the frame is over. */
	return STEP_ON;
}

/* Reads the descriptor byte, which tells how long the rest of the header is. */
static enum zstd_step
zstd_step_descriptor(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input)
{
	static const unsigned char dictionary_lengths[4] = { 0, 1, 2, 4 };
	static const unsigned char size_lengths[4] = { 0, 2, 4, 8 };
	size_t length;
	unsigned value;
	unsigned flag;
	int whole;

	/* One byte. */
	whole = zstd_collect(stream, input, 1U);
	if (whole == 0)
		return STEP_WAIT;
	value = stream->held[0];
	stream->descriptor = value;

	/* A later version's feature. */
	if ((value & FHD_RESERVED) != 0) {
		stream->error = ZSTD_error_frameParameter_unsupported;
		return STEP_BAD;
	}

	/* A single segment has no window byte, and its content size of the smallest kind takes 1 byte. */
	flag = value >> 6;
	length = dictionary_lengths[value & FHD_DICTIONARY_MASK];
	length += size_lengths[flag];
	if ((value & FHD_SINGLE_SEGMENT) == 0)
		length += 1U;
	else if (flag == 0)
		length += 1U;

	stream->header_length = length;
	stream->phase = PHASE_HEADER;

	/* Succeeded: the rest of the header follows. */
	return STEP_ON;
}

/* Reads the window, the dictionary number and the content size, and makes ready for the blocks. */
static enum zstd_step
zstd_step_header(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input)
{
	static const unsigned char dictionary_lengths[4] = { 0, 1, 2, 4 };
	const unsigned char *bytes;
	uint64_t window;
	uint64_t window_base;
	uint64_t limit;
	uint64_t dictionary;
	size_t size_length;
	size_t dictionary_length;
	size_t at;
	unsigned value;
	int single;
	int whole;
	int error;

	/* Gathers the whole of it. */
	whole = zstd_collect(stream, input, stream->header_length);
	if (whole == 0)
		return STEP_WAIT;
	bytes = stream->held;
	value = stream->descriptor;
	single = 0;
	if ((value & FHD_SINGLE_SEGMENT) != 0)
		single = 1;

	/* The window byte: 2 to the 10 plus the exponent, and eighths of that; computed in 64 bits. */
	at = 0;
	window = 0;
	if (single == 0) {
		window_base = (uint64_t)1 << (10U + (bytes[0] >> 3));
		window = window_base + window_base / 8U * (bytes[0] & 7U);
		at = 1;
	}

	/* A dictionary number other than 0 names a dictionary, which is not read. */
	dictionary_length = dictionary_lengths[value & FHD_DICTIONARY_MASK];
	dictionary = zstd_read_le(bytes + at, dictionary_length);
	at += dictionary_length;
	if (dictionary != 0) {
		stream->error = ZSTD_error_dictionary_wrong;
		return STEP_BAD;
	}

	/* The content size takes the rest of the header; the 2-byte form counts from 256. */
	size_length = stream->header_length - at;
	stream->has_size = 0;
	stream->content_size = 0;
	if (size_length != 0) {
		stream->has_size = 1;
		stream->content_size = zstd_read_le(bytes + at, size_length);
		if (size_length == 2U)
			stream->content_size += 256U;
	}

	/* A single segment's window is its content. */
	if (single != 0)
		window = stream->content_size;

	/* Refuses a window over the limit before any memory is taken for it. */
	limit = (uint64_t)1 << stream->window_log_max;
	if (window > limit) {
		stream->error = ZSTD_error_frameParameter_windowTooLarge;
		return STEP_BAD;
	}

	/* Starts the frame's output, checksum and tables. */
	error = zstd_history_start(stream, (size_t)window);
	if (error != 0) {
		stream->error = (ZSTD_ErrorCode)error;
		return STEP_BAD;
	}
	zstd_hash_start(&stream->hash);
	zstd_tables_reset(stream->tables);
	stream->phase = PHASE_BLOCK_HEADER;

	/* Succeeded: the blocks follow. */
	return STEP_ON;
}

/* Reads a block header and checks the block's size against the frame's. */
static enum zstd_step
zstd_step_block_header(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input)
{
	uint32_t value;
	size_t size;
	size_t most;
	unsigned type;
	int whole;

	/* Three bytes. */
	whole = zstd_collect(stream, input, 3U);
	if (whole == 0)
		return STEP_WAIT;
	value = (uint32_t)zstd_read_le(stream->held, 3U);
	stream->last_block = (int)(value & 1U);
	type = (value >> 1) & 3U;
	size = value >> 3;

	/* The fourth kind does not exist. */
	if (type == BLOCK_RESERVED) {
		stream->error = ZSTD_error_corruption_detected;
		return STEP_BAD;
	}

	/* A compressed block's size is that of its packed bytes: 128 KB at most, and not 0. */
	if (type == BLOCK_COMPRESSED) {
		if (size > ZSTD_BLOCK_MAX || size == 0) {
			stream->error = ZSTD_error_corruption_detected;
			return STEP_BAD;
		}
		stream->block_left = size;
		stream->block_held = 0;
		stream->phase = PHASE_COMPRESSED;
		return STEP_ON;
	}

	/* A stored or repeated block's size is what it makes. */
	most = zstd_block_most(stream);
	if (size > most) {
		stream->error = ZSTD_error_corruption_detected;
		return STEP_BAD;
	}

	/* The content size must have room for it, before any of it is given. */
	if (stream->has_size != 0 && stream->history.total + size > stream->content_size) {
		stream->error = ZSTD_error_corruption_detected;
		return STEP_BAD;
	}

	stream->block_left = size;
	stream->rle_read = 0;
	stream->phase = PHASE_RAW;
	if (type == BLOCK_RLE)
		stream->phase = PHASE_RLE;

	/* Succeeded: the block follows. */
	return STEP_ON;
}

/* Copies a stored block into the history as far as the input and the room allow. */
static enum zstd_step
zstd_step_raw(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input,
	const ZSTD_outBuffer *output)
{
	const unsigned char *bytes;
	size_t count;
	size_t before;
	enum zstd_step step;
	int error;

	/* A block that is all copied. */
	if (stream->block_left == 0) {
		step = zstd_block_done(stream);
		return step;
	}

	/* The smallest of what is left, what has arrived and what fits. */
	count = stream->block_left;
	if (count > input->size - input->pos)
		count = input->size - input->pos;
	if (count > output->size - output->pos)
		count = output->size - output->pos;
	if (count == 0)
		return STEP_WAIT;

	/* Makes room for them. */
	error = zstd_room(&stream->history, count);
	if (error != 0) {
		stream->error = (ZSTD_ErrorCode)error;
		return STEP_BAD;
	}

	/* Copies and counts them. */
	before = stream->history.made;
	bytes = input->src;
	memcpy(stream->history.bytes + before, bytes + input->pos, count);
	input->pos += count;
	stream->block_left -= count;
	stream->history.made += count;
	zstd_take_output(stream, before);

	/* Succeeded: the bytes are to be given. */
	return STEP_ON;
}

/* Fills a repeated-byte block into the history as far as the room allows. */
static enum zstd_step
zstd_step_rle(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input,
	const ZSTD_outBuffer *output)
{
	const unsigned char *bytes;
	size_t count;
	size_t before;
	enum zstd_step step;
	int error;

	/* The block's one byte comes first. */
	if (stream->rle_read == 0) {
		if (input->pos == input->size)
			return STEP_WAIT;
		bytes = input->src;
		stream->rle_byte = bytes[input->pos];
		input->pos++;
		stream->rle_read = 1;
	}

	/* A block that is all made. */
	if (stream->block_left == 0) {
		step = zstd_block_done(stream);
		return step;
	}

	/* As much as fits. */
	count = stream->block_left;
	if (count > output->size - output->pos)
		count = output->size - output->pos;
	if (count == 0)
		return STEP_WAIT;

	/* Makes room for them. */
	error = zstd_room(&stream->history, count);
	if (error != 0) {
		stream->error = (ZSTD_ErrorCode)error;
		return STEP_BAD;
	}

	/* Fills and counts them. */
	before = stream->history.made;
	memset(stream->history.bytes + before, stream->rle_byte, count);
	stream->block_left -= count;
	stream->history.made += count;
	zstd_take_output(stream, before);

	/* Succeeded: the bytes are to be given. */
	return STEP_ON;
}

/* Gathers a compressed block whole and decodes it. */
static enum zstd_step
zstd_step_compressed(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input)
{
	const unsigned char *bytes;
	size_t count;
	size_t most;
	size_t before;
	size_t made;
	enum zstd_step step;
	int error;

	/* The buffer for packed blocks is taken at the first one. */
	if (stream->block == NULL) {
		stream->block = malloc(ZSTD_BLOCK_MAX);
		if (stream->block == NULL) {
			stream->error = ZSTD_error_memory_allocation;
			return STEP_BAD;
		}
	}

	/* Gathers what has arrived of it. */
	count = stream->block_left - stream->block_held;
	if (count > input->size - input->pos)
		count = input->size - input->pos;
	if (count != 0) {
		bytes = input->src;
		memcpy(stream->block + stream->block_held, bytes + input->pos, count);
		stream->block_held += count;
		input->pos += count;
	}

	/* The rest is still to come. */
	if (stream->block_held < stream->block_left)
		return STEP_WAIT;

	/* Room for the most the block may make. */
	most = zstd_block_most(stream);
	error = zstd_room(&stream->history, most);
	if (error != 0) {
		stream->error = (ZSTD_ErrorCode)error;
		return STEP_BAD;
	}

	/* Decodes it after what the history holds. */
	before = stream->history.made;
	error = zstd_block_decode(stream->tables, &stream->history, stream->block, stream->block_left, most);
	if (error != 0) {
		stream->error = (ZSTD_ErrorCode)error;
		return STEP_BAD;
	}

	/* Refuses more than the content size before any of it is given. */
	made = stream->history.made - before;
	if (stream->has_size != 0 && stream->history.total + made > stream->content_size) {
		stream->error = ZSTD_error_corruption_detected;
		return STEP_BAD;
	}
	zstd_take_output(stream, before);

	/* Goes on to the next block or the frame's end. */
	step = zstd_block_done(stream);

	/* Succeeded unless the content size did not hold. */
	return step;
}

/* Compares the frame's checksum with that of its output. */
static enum zstd_step
zstd_step_checksum(
	ZSTD_DStream *stream,
	ZSTD_inBuffer *input)
{
	uint32_t stored;
	uint64_t computed;
	int whole;

	/* Four bytes: the low half of the hash. */
	whole = zstd_collect(stream, input, 4U);
	if (whole == 0)
		return STEP_WAIT;
	stored = (uint32_t)zstd_read_le(stream->held, 4U);
	computed = zstd_hash_end(&stream->hash);
	if (stored != (uint32_t)computed) {
		stream->error = ZSTD_error_checksum_wrong;
		return STEP_BAD;
	}

	stream->phase = PHASE_END;

	/* Succeeded: the frame is whole and intact. */
	return STEP_ON;
}

/* Goes on after a block: to the next, or to the end of the frame. */
static enum zstd_step
zstd_block_done(
	ZSTD_DStream *stream)
{
	/* More blocks follow. */
	if (stream->last_block == 0) {
		stream->phase = PHASE_BLOCK_HEADER;
		return STEP_ON;
	}

	/* The output is exactly what the header said. */
	if (stream->has_size != 0 && stream->history.total != stream->content_size) {
		stream->error = ZSTD_error_corruption_detected;
		return STEP_BAD;
	}

	/* The checksum, when the frame carries one, comes last. */
	stream->phase = PHASE_END;
	if ((stream->descriptor & FHD_CHECKSUM) != 0)
		stream->phase = PHASE_CHECKSUM;

	/* Succeeded: the frame's end is next. */
	return STEP_ON;
}
