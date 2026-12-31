/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stream of commands the page's thread hands to the device's thread: a
 * list of chunks, each holding records one after another.
 *
 * A record is a head, the payload of its command, and after it the tails of
 * the payload: the arrays and strings the payload points to, copied into the
 * record so that the page's memory is not looked at again.  Every part starts
 * at a multiple of 8 bytes.  A record larger than a chunk has a chunk of its
 * own.
 *
 * Nothing here knows what a command means (see command.h).
 */

#ifndef KEILAND_BROWSER_WEBGPU_STREAM_H
#define KEILAND_BROWSER_WEBGPU_STREAM_H

#include <stddef.h>
#include <stdint.h>

/* The room of a chunk for records, unless one record needs more. */
#define WEBGPU_CHUNK_SIZE	65536U

/*
 * Bytes that go into the record after the payload.  place is where in the
 * payload the pointer to them is; a tail with no bytes leaves it NULL.
 */
struct webgpu_tail {
	const void *bytes;
	size_t size;
	uint32_t place;		/* of the pointer, in the command */
};

/*
 * One block of records.  It belongs to the stream until it is taken, and then
 * to whoever took it, who runs or drops it (see command.h).
 */
struct webgpu_chunk {
	struct webgpu_chunk *next;
	size_t used, size;
	uint64_t weight;	/* with the blocks it owns */
};

/* The head of a record. */
struct webgpu_record {
	uint32_t op;
	uint32_t payload;	/* the size of the command, without its tails */
	uint64_t total;		/* from this head to the next one */
};

/* The chunks being filled, the oldest first. */
struct webgpu_stream {
	struct webgpu_chunk *first;
	struct webgpu_chunk *last;
	uint32_t count;
};

/* The stream (stream.c). */
void webgpu_stream_init(struct webgpu_stream *stream);
int webgpu_stream_put(struct webgpu_stream *stream, uint32_t op, const void *command, size_t size, const struct webgpu_tail *tails, uint32_t count, struct webgpu_chunk **written);
struct webgpu_chunk *webgpu_stream_take(struct webgpu_stream *stream);
struct webgpu_record *webgpu_chunk_record(const struct webgpu_chunk *chunk, size_t at);

#endif
