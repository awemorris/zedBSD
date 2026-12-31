/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * BrotliDecoderDecompressStream and the calls that go with it, over the core of
 * brotli.c.
 *
 * The core writes into a history of this file's own, a straight array that
 * holds what the stream made last followed by room for more.  What the caller
 * does not have yet lies between given and made.  When the array is full and
 * all of it is handed out, it grows, up to the window and half of it (64 KiB
 * more at least), and at that size the last window of bytes is moved to its
 * start instead, so that a backward reference always finds its bytes.  The
 * decoder's memory therefore does not grow with the length of the output.
 *
 * The input is passed to the core through a small buffer, which keeps the
 * bytes of a unit the input ended inside for the next call.
 */

#include <brotli/decode.h>

#include "brotli.h"

#include <errno.h>
#include <string.h>

/* The size the history is made with, before the window is known. */
#define BROTLI_HISTORY_FIRST	((size_t)64U * 1024U)

/* The input kept from one call to the next; a unit the core reads is much less than it. */
#define BROTLI_CARRY		((size_t)4096U)

/*
 * A decoder of one stream that comes in pieces.  It is made by
 * BrotliDecoderCreateInstance and used by one thread at a time.
 */
struct BrotliDecoderStateStruct {
	struct brotli_state *core;
	brotli_alloc_func get;
	brotli_free_func give;
	void *opaque;
	unsigned char *history;		/* What the stream made last, and room for more. */
	size_t history_size;
	size_t made;			/* How far the history is filled. */
	size_t given;			/* How far of it the caller has. */
	size_t total;			/* The bytes handed to the caller. */
	unsigned char carry[BROTLI_CARRY];
	size_t carried;
	int ended;			/* The stream ended. */
	int failed;			/* The stream is damaged, or memory ran out. */
};

static size_t brotli_stream_fill(BrotliDecoderState *state, size_t *available_in, const uint8_t **next_in);
static int brotli_stream_run(BrotliDecoderState *state);
static int brotli_stream_hand(BrotliDecoderState *state, size_t *available_out, uint8_t **next_out, size_t *total_out);
static int brotli_stream_room(BrotliDecoderState *state);
static void brotli_stream_return(BrotliDecoderState *state, size_t taken, size_t *available_in, const uint8_t **next_in);

/*
 * Makes a decoder for one stream.
 */
BrotliDecoderState *
BrotliDecoderCreateInstance(
	brotli_alloc_func alloc_func,
	brotli_free_func free_func,
	void *opaque)
{
	BrotliDecoderState *state;
	int error;

	/* Refuses one memory function without the other. */
	if (alloc_func == NULL && free_func != NULL)
		return NULL;
	if (alloc_func != NULL && free_func == NULL)
		return NULL;

	/* Takes the C library's memory when the caller gave no functions. */
	if (alloc_func == NULL) {
		alloc_func = brotli_default_get;
		free_func = brotli_default_give;
	}

	/* Gets the decoder itself. */
	state = alloc_func(opaque, sizeof(*state));
	if (state == NULL)
		return NULL;
	memset(state, 0, sizeof(*state));
	state->get = alloc_func;
	state->give = free_func;
	state->opaque = opaque;

	/* Gets the core that reads the stream. */
	error = brotli_state_create(&state->core, alloc_func, free_func, opaque);
	if (error != 0) {
		free_func(opaque, state);
		return NULL;
	}

	/* Gets the history the core writes into. */
	state->history = alloc_func(opaque, BROTLI_HISTORY_FIRST);
	if (state->history == NULL) {
		brotli_state_destroy(state->core);
		free_func(opaque, state);
		return NULL;
	}
	state->history_size = BROTLI_HISTORY_FIRST;

	/* Succeeded: the decoder waits for the stream's first bytes. */
	return state;
}

/*
 * Decodes what the input goes on with into the output, and moves the four on.
 */
BrotliDecoderResult
BrotliDecoderDecompressStream(
	BrotliDecoderState *state,
	size_t *available_in,
	const uint8_t **next_in,
	size_t *available_out,
	uint8_t **next_out,
	size_t *total_out)
{
	size_t taken;
	int pending;
	int result;
	int error;

	/* A decoder that failed is of no more use. */
	if (state->failed != 0)
		return BROTLI_DECODER_RESULT_ERROR;

	/* Takes input, decodes, and hands out, until one of the three is used up. */
	taken = 0;
	for (;;) {
		/* Hands out what waits in the history; more room is asked for while some does. */
		pending = brotli_stream_hand(state, available_out, next_out, total_out);
		if (pending != 0)
			return BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT;
		if (state->ended != 0)
			return BROTLI_DECODER_RESULT_SUCCESS;

		/* Adds input to the buffer and runs the core on it. */
		taken += brotli_stream_fill(state, available_in, next_in);
		result = brotli_stream_run(state);

		/* The stream ended: what is behind it goes back, and what it made goes out. */
		if (result == BROTLI_CORE_DONE) {
			brotli_stream_return(state, taken, available_in, next_in);
			state->ended = 1;
			continue;
		}

		/* The core needs input: there may be more to buffer, or the caller has no more. */
		if (result == BROTLI_CORE_INPUT) {
			/* A unit is never as long as the buffer, so a full buffer could not go on. */
			if (state->carried == BROTLI_CARRY)
				break;
			if (*available_in != 0)
				continue;
			pending = brotli_stream_hand(state, available_out, next_out, total_out);
			if (pending != 0)
				return BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT;
			return BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT;
		}

		/* The history is full: once all of it is handed out, more room is made. */
		if (result == BROTLI_CORE_OUTPUT) {
			pending = brotli_stream_hand(state, available_out, next_out, total_out);
			if (pending != 0)
				return BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT;
			error = brotli_stream_room(state);
			if (error != 0)
				break;
			continue;
		}

		/* The stream is damaged, or there was no memory. */
		break;
	}

	/* Hands out what was made before the failure, and remembers it. */
	state->failed = 1;
	brotli_stream_hand(state, available_out, next_out, total_out);
	return BROTLI_DECODER_RESULT_ERROR;
}

/*
 * Gives a decoder back (NULL: nothing).
 */
void
BrotliDecoderDestroyInstance(
	BrotliDecoderState *state)
{
	brotli_free_func give;
	void *opaque;

	/* There is nothing to give back. */
	if (state == NULL)
		return;

	/* Gives back the core, the history and then the decoder. */
	give = state->give;
	opaque = state->opaque;
	brotli_state_destroy(state->core);
	give(opaque, state->history);
	give(opaque, state);
}

/*
 * Tells whether the stream ended and all it made was taken.
 */
BROTLI_BOOL
BrotliDecoderIsFinished(
	const BrotliDecoderState *state)
{
	/* A stream that failed, or has not ended, is not finished. */
	if (state->failed != 0)
		return BROTLI_FALSE;
	if (state->ended == 0)
		return BROTLI_FALSE;

	/* Nor is one whose output still waits. */
	if (state->given < state->made)
		return BROTLI_FALSE;

	/* Succeeded: it is finished. */
	return BROTLI_TRUE;
}

/*
 * Copies input into what the buffer has free, and moves the caller's input on.
 * Returns how many bytes it took.
 */
static size_t
brotli_stream_fill(
	BrotliDecoderState *state,
	size_t *available_in,
	const uint8_t **next_in)
{
	size_t count;

	/* Takes no more than the buffer has room for and the caller has. */
	count = BROTLI_CARRY - state->carried;
	if (count > *available_in)
		count = *available_in;
	if (count == 0)
		return 0;

	/* Keeps the bytes and moves the caller on past them. */
	memcpy(state->carry + state->carried, *next_in, count);
	state->carried += count;
	*next_in += count;
	*available_in -= count;

	/* Succeeded: the bytes taken. */
	return count;
}

/*
 * Runs the core on the buffered input, writing after what the history holds,
 * and drops from the buffer what the core took.
 */
static int
brotli_stream_run(
	BrotliDecoderState *state)
{
	size_t taken;
	int result;

	/* Points the core at the buffer and the history, and runs it. */
	brotli_state_input(state->core, state->carry, state->carried, 0);
	brotli_state_output(state->core, state->history, state->history_size, state->made);
	result = brotli_state_run(state->core);
	state->made = brotli_state_made(state->core);

	/* Keeps what it did not take, from the start of the buffer. */
	taken = brotli_state_taken(state->core);
	memmove(state->carry, state->carry + taken, state->carried - taken);
	state->carried -= taken;

	/* Succeeded: why the core stopped. */
	return result;
}

/*
 * Hands the caller as much of the waiting output as its room takes.  Returns
 * whether some still waits.
 */
static int
brotli_stream_hand(
	BrotliDecoderState *state,
	size_t *available_out,
	uint8_t **next_out,
	size_t *total_out)
{
	size_t count;

	/* Takes no more than waits and than there is room for. */
	count = state->made - state->given;
	if (count > *available_out)
		count = *available_out;
	if (count != 0) {
		memcpy(*next_out, state->history + state->given, count);
		state->given += count;
		state->total += count;
		*next_out += count;
		*available_out -= count;
	}

	/* Tells how much the stream made so far. */
	if (total_out != NULL)
		*total_out = state->total;

	/* Output still waits when the room did not take it all. */
	if (state->given < state->made)
		return 1;

	/* Succeeded: nothing waits. */
	return 0;
}

/*
 * Makes room in a full history all of which the caller has: makes it larger
 * while it is smaller than the window and half of it, and moves the last window
 * of bytes to its start once it has that size.
 */
static int
brotli_stream_room(
	BrotliDecoderState *state)
{
	unsigned char *history;
	size_t window;
	size_t spare;
	size_t limit;
	size_t size;

	/* The most the history takes: the window and half of it, and 64 KiB more than the window at least. */
	window = brotli_state_window(state->core);
	spare = window / 2U;
	if (spare < BROTLI_HISTORY_FIRST)
		spare = BROTLI_HISTORY_FIRST;
	limit = window + spare;

	/* Moves the last window of bytes, which references may reach, to the start. */
	if (state->history_size >= limit) {
		memmove(state->history, state->history + state->made - window, window);
		state->made = window;
		state->given = window;
		return 0;
	}

	/* Gets a history twice as large, or the largest, and keeps what is in the old one. */
	size = state->history_size * 2U;
	if (size > limit)
		size = limit;
	history = state->get(state->opaque, size);
	if (history == NULL)
		return ENOMEM;
	memcpy(history, state->history, state->made);
	state->give(state->opaque, state->history);
	state->history = history;
	state->history_size = size;

	/* Succeeded: there is room again. */
	return 0;
}

/*
 * Gives the caller back the input behind the end of the stream, as much of it
 * as was taken in this call.
 */
static void
brotli_stream_return(
	BrotliDecoderState *state,
	size_t taken,
	size_t *available_in,
	const uint8_t **next_in)
{
	size_t unused;

	/* What is behind the stream is left in the buffer and in the core's accumulator. */
	unused = state->carried;
	unused += brotli_state_left(state->core);
	if (unused > taken)
		unused = taken;
	state->carried = 0;

	/* Moves the caller's input back over it. */
	if (unused == 0)
		return;
	*next_in -= unused;
	*available_in += unused;
}
