/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs inflate() over one input split into pieces of given sizes, records
 * everything a caller can see, and checks the protocol at every call.
 *
 * With TEST_EXACT_BUFFERS every piece is its own allocation of exactly its
 * size, for a build with an address checker; without it each output piece has
 * guard bytes before and after it that are checked.
 */

#ifndef LIBZ_TEST_INFLATE_SPLIT_H
#define LIBZ_TEST_INFLATE_SPLIT_H

#include <zlib/zlib.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The guard bytes around an output piece, and their value. */
#define SPLIT_GUARD		32
#define SPLIT_GUARD_BYTE	0xa5

/* Everything a run of inflate() tells the caller. */
struct split_record {
	unsigned char *out;
	size_t out_capacity;
	size_t out_length;
	uLong total_in;
	uLong total_out;
	uLong adler;
	int result;
	char message[128];

	/* Nonzero when the protocol was broken; why. */
	const char *violation;
};

/* How a run splits the buffers. */
struct split_plan {
	/* The first piece of input, then pieces of in_step. */
	size_t in_first;
	size_t in_step;

	/* The pieces of output. */
	size_t out_step;

	/* The output past which the run is cut off. */
	size_t out_limit;

	/* The flush value of every call. */
	int flush;
};

/* One piece of output room, with its guards. */
struct split_room {
	unsigned char *allocation;
	unsigned char *start;
	size_t size;
};

/* Releases a record's output. */
static inline void
split_release(
	struct split_record *record)
{
	free(record->out);
	memset(record, 0, sizeof(*record));
}

/* Appends produced bytes to a record. */
static inline void
split_append(
	struct split_record *record,
	const unsigned char *bytes,
	size_t count)
{
	size_t capacity;
	unsigned char *out;

	if (count == 0)
		return;

	/* Grows the buffer when the bytes do not fit. */
	if (record->out_length + count > record->out_capacity) {
		capacity = record->out_capacity * 2 + count + 1024;
		out = realloc(record->out, capacity);
		if (out == NULL) {
			fprintf(stderr, "test setup failed: memory\n");
			exit(2);
		}

		record->out = out;
		record->out_capacity = capacity;
	}

	memcpy(record->out + record->out_length, bytes, count);
	record->out_length += count;
}

/* Allocates one piece of output room. */
static inline void
split_room_new(
	struct split_room *room,
	size_t size)
{
	size_t total;

	/* The guards go around the piece unless an address checker watches the ends. */
	total = size;
#ifndef TEST_EXACT_BUFFERS
	total = size + 2 * SPLIT_GUARD;
#endif
	room->allocation = malloc(total);
	if (room->allocation == NULL) {
		fprintf(stderr, "test setup failed: memory\n");
		exit(2);
	}

	memset(room->allocation, SPLIT_GUARD_BYTE, total);
	room->start = room->allocation;
#ifndef TEST_EXACT_BUFFERS
	room->start = room->allocation + SPLIT_GUARD;
#endif
	room->size = size;
}

/* Tells whether the guards of a piece of room are untouched. */
static inline int
split_room_intact(
	const struct split_room *room)
{
#ifndef TEST_EXACT_BUFFERS
	size_t at;

	/* Every guard byte keeps its value. */
	for (at = 0; at < SPLIT_GUARD; at++) {
		if (room->allocation[at] != SPLIT_GUARD_BYTE)
			return 0;
		if (room->start[room->size + at] != SPLIT_GUARD_BYTE)
			return 0;
	}
#else
	(void)room;
#endif

	return 1;
}

/*
 * Feeds a stream to inflate() in pieces.  The stream object must be freshly set
 * up or reset.  The run stops at Z_STREAM_END, Z_DATA_ERROR, a Z_BUF_ERROR with
 * all the input given, a broken protocol or the output limit.
 */
static inline void
split_run(
	z_streamp stream,
	const unsigned char *input,
	size_t length,
	const struct split_plan *plan,
	struct split_record *record)
{
	struct split_room room;
	unsigned char *piece;
	size_t given;
	size_t calls;
	size_t step;
	size_t before_out;
	uInt before_in;
	uInt before_room;
	int result;
	int intact;

	memset(record, 0, sizeof(*record));
	piece = NULL;
	given = 0;
	calls = 0;
	step = plan->in_first;
	room.allocation = NULL;
	room.start = NULL;
	room.size = 0;
	stream->next_in = NULL;
	stream->avail_in = 0;
	stream->next_out = NULL;
	stream->avail_out = 0;

	/* Call after call until the stream ends or cannot go on. */
	for (;;) {
		/* The next piece of input when the last one is consumed. */
		if (stream->avail_in == 0 && given < length) {
			if (step > length - given)
				step = length - given;
			free(piece);
			piece = malloc(step);
			if (piece == NULL) {
				fprintf(stderr, "test setup failed: memory\n");
				exit(2);
			}

			memcpy(piece, input + given, step);
			stream->next_in = piece;
			stream->avail_in = (uInt)step;
			given += step;
			step = plan->in_step;
		}

		/* The next piece of room when the last one is full. */
		if (stream->avail_out == 0) {
			free(room.allocation);
			split_room_new(&room, plan->out_step);
			stream->next_out = room.start;
			stream->avail_out = (uInt)plan->out_step;
		}

		/* One call, and what it changed. */
		before_in = stream->avail_in;
		before_room = stream->avail_out;
		before_out = (size_t)(stream->next_out - room.start);
		result = inflate(stream, plan->flush);
		calls++;

		/* The bytes produced, and the guards around them. */
		split_append(record, room.start + before_out, before_room - stream->avail_out);
		intact = split_room_intact(&room);
		if (intact == 0) {
			record->violation = "guard bytes changed";
			break;
		}

		/* The call is bounded and every result matches what moved. */
		record->result = result;
		if (calls > length + record->out_length + 4) {
			record->violation = "too many calls";
			break;
		}

		if (result == Z_STREAM_END || result == Z_DATA_ERROR)
			break;

		if (result == Z_BUF_ERROR) {
			if (before_in != stream->avail_in || before_room != stream->avail_out) {
				record->violation = "Z_BUF_ERROR after moving";
				break;
			}

			if (given < length || stream->avail_in != 0)
				record->violation = "Z_BUF_ERROR with input left";
			break;
		}

		if (result != Z_OK) {
			record->violation = "unexpected result";
			break;
		}

		if (before_in == stream->avail_in && before_room == stream->avail_out) {
			record->violation = "Z_OK without moving";
			break;
		}

		if (record->out_length > plan->out_limit)
			break;
	}

	/* What the stream says now. */
	record->total_in = stream->total_in;
	record->total_out = stream->total_out;
	record->adler = stream->adler;
	if (stream->msg != NULL)
		snprintf(record->message, sizeof(record->message), "%s", stream->msg);
	free(piece);
	free(room.allocation);
}

/* Tells whether two records are the same in every value a caller sees. */
static inline int
split_same(
	const struct split_record *first,
	const struct split_record *second)
{
	int differs;

	if (first->result != second->result)
		return 0;
	if (first->total_in != second->total_in)
		return 0;
	if (first->total_out != second->total_out)
		return 0;
	if (first->adler != second->adler)
		return 0;
	if (first->out_length != second->out_length)
		return 0;
	differs = strcmp(first->message, second->message);
	if (differs != 0)
		return 0;

	/* The output, when there is any. */
	differs = 0;
	if (first->out_length != 0)
		differs = memcmp(first->out, second->out, first->out_length);
	if (differs != 0)
		return 0;

	return 1;
}

#endif
