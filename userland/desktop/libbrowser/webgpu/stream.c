/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stream of commands: writing one record at the end of the last chunk, and
 * taking the chunks away.
 */

#include "webgpu/stream.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The room of a chunk before its records, so that the first one is at a multiple of 8. */
#define WEBGPU_CHUNK_HEAD	((sizeof(struct webgpu_chunk) + 7U) & ~(size_t)7U)

/* The largest record that is made; no sum of sizes below it wraps. */
#define WEBGPU_RECORD_MOST	(SIZE_MAX / 2U)

static size_t webgpu_stream_round(size_t size);
static int webgpu_stream_room(const struct webgpu_tail *tails, uint32_t count, size_t size, size_t *room);
static struct webgpu_chunk *webgpu_stream_chunk(struct webgpu_stream *stream, size_t room);

/*
 * Prepares a stream with no chunk.
 */
void
webgpu_stream_init(
	struct webgpu_stream *stream)
{
	/* The first put makes the first chunk. */
	stream->first = NULL;
	stream->last = NULL;
	stream->count = 0;
}

/*
 * Appends one record: the command of size bytes and the tails after it, with
 * each tail's pointer in the copy of the command set to its copy.  0, or
 * ENOMEM with the stream as it was; *written is the chunk it went into.
 */
int
webgpu_stream_put(
	struct webgpu_stream *stream,
	uint32_t op,
	const void *command,
	size_t size,
	const struct webgpu_tail *tails,
	uint32_t count,
	struct webgpu_chunk **written)
{
	struct webgpu_chunk *chunk;
	struct webgpu_record *record;
	unsigned char *payload;
	const void *pointer;
	size_t room;
	size_t at;
	uint32_t index;
	int error;

	/* The room of the record, with its head and every part rounded up. */
	error = webgpu_stream_room(tails, count, size, &room);
	if (error != 0)
		return error;

	/* A chunk with that much room at its end. */
	chunk = webgpu_stream_chunk(stream, room);
	if (chunk == NULL)
		return ENOMEM;

	/* The head, then the command. */
	record = webgpu_chunk_record(chunk, chunk->used);
	record->op = op;
	record->payload = (uint32_t)size;
	record->total = room;
	payload = (unsigned char *)(record + 1);
	memcpy(payload, command, size);

	/* The tails one after another, and the pointers in the copy to them. */
	at = webgpu_stream_round(size);
	for (index = 0; index < count; index++) {
		assert(tails[index].place + sizeof(pointer) <= size);
		pointer = NULL;
		if (tails[index].bytes != NULL) {
			if (tails[index].size != 0)
				memcpy(payload + at, tails[index].bytes, tails[index].size);
			pointer = payload + at;
			at += webgpu_stream_round(tails[index].size);
		}

		memcpy(payload + tails[index].place, &pointer, sizeof(pointer));
	}

	chunk->used += room;
	*written = chunk;

	/* Succeeded: the record is the last one. */
	return 0;
}

/*
 * Takes every chunk away from the stream; NULL when there is none.  The caller
 * owns the list.
 */
struct webgpu_chunk *
webgpu_stream_take(
	struct webgpu_stream *stream)
{
	struct webgpu_chunk *chunks;

	/* The list, oldest first, and an empty stream after it. */
	chunks = stream->first;
	webgpu_stream_init(stream);
	return chunks;
}

/*
 * Finds the record that starts at a place of a chunk.
 */
struct webgpu_record *
webgpu_chunk_record(
	const struct webgpu_chunk *chunk,
	size_t at)
{
	/* The records follow the chunk's own head. */
	return (struct webgpu_record *)((const unsigned char *)chunk + WEBGPU_CHUNK_HEAD + at);
}

/* Rounds a size up to a multiple of 8. */
static size_t
webgpu_stream_round(
	size_t size)
{
	/* The sizes rounded here are far below the largest number. */
	return (size + 7U) & ~(size_t)7U;
}

/* Adds up the room of a record; ENOMEM when it is larger than any record can be. */
static int
webgpu_stream_room(
	const struct webgpu_tail *tails,
	uint32_t count,
	size_t size,
	size_t *room)
{
	size_t total;
	uint32_t index;

	/* The head and the command. */
	total = sizeof(struct webgpu_record) + webgpu_stream_round(size);

	/* Each tail, refusing a sum that would wrap. */
	for (index = 0; index < count; index++) {
		if (tails[index].bytes == NULL)
			continue;

		if (tails[index].size > WEBGPU_RECORD_MOST - total)
			return ENOMEM;

		total += webgpu_stream_round(tails[index].size);
	}

	*room = total;

	/* Succeeded. */
	return 0;
}

/* Gives the chunk that a record of a room goes into, making one when the last is too full; NULL without memory. */
static struct webgpu_chunk *
webgpu_stream_chunk(
	struct webgpu_stream *stream,
	size_t room)
{
	struct webgpu_chunk *chunk;
	size_t size;

	/* The last chunk, when the record fits. */
	chunk = stream->last;
	if (chunk != NULL && chunk->size - chunk->used >= room)
		return chunk;

	/* A new one, as large as a record too big for the usual size. */
	size = WEBGPU_CHUNK_SIZE;
	if (room > size)
		size = room;

	chunk = malloc(WEBGPU_CHUNK_HEAD + size);
	if (chunk == NULL)
		return NULL;

	chunk->next = NULL;
	chunk->used = 0;
	chunk->size = size;
	chunk->weight = size;

	/* It goes to the end of the list. */
	if (stream->last != NULL) {
		stream->last->next = chunk;
	} else {
		stream->first = chunk;
	}

	stream->last = chunk;
	stream->count++;

	/* Succeeded: the chunk has the room. */
	return chunk;
}
