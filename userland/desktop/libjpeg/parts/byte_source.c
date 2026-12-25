/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The library's own data sources: a stdio stream, and bytes in memory.
 *
 * One state serves both, and an object keeps it from image to image.  A stream
 * is read into a buffer of the state in pieces.  Bytes in memory are handed out
 * where they are, all at once.  When the input is over before the decoder has
 * what it wants, the source hands out an end-of-image marker instead, so that the
 * decoder finishes the picture with what has arrived.
 *
 * The callbacks of the public source manager get only the object, so they take
 * the state from cinfo->src: the manager is its first member.
 */

#include "byte_source.h"
#include "notice.h"
#include "stream_rules.h"

/*
 * The state of a source.
 *
 * It is made once for an object, in the permanent pool, and lives as long as the
 * object does.
 */
struct zjpeg_byte_source {
	/* The public face.  It must stay the first member, because cinfo->src points at it. */
	struct jpeg_source_mgr manager;

	/* The stream that is read, or null when the bytes come from memory. */
	FILE *stream;

	/* ZJPEG_BYTE_SOURCE_BUFFER bytes for reading a stream, or null before the first stream. */
	JOCTET *buffer;

	/* The bytes in memory that have not been handed out; size is zero for a stream. */
	const JOCTET *data;
	size_t size;

	/* Nonzero once the image being read has had at least one byte. */
	int has_input;

	/*
	 * Nonzero once the input of this image is over.  The bytes at hand are
	 * then the made-up marker, and nothing is read from the input any more.
	 */
	int ended;
};

/* The marker handed out in place of missing input: EOI, ITU-T T.81 (09/92) Table B.1. */
static const JOCTET byte_source_end_marker[2] = { 0xFF, 0xD9 };

static struct zjpeg_byte_source *byte_source_obtain(j_decompress_ptr cinfo, struct zjpeg_byte_source *kept);
static void byte_source_install(j_decompress_ptr cinfo, struct zjpeg_byte_source *source);
static void byte_source_begin_image(j_decompress_ptr cinfo);
static boolean byte_source_fill(j_decompress_ptr cinfo);
static void byte_source_skip(j_decompress_ptr cinfo, long num_bytes);
static void byte_source_finish(j_decompress_ptr cinfo);
static int byte_source_take(struct zjpeg_byte_source *source);
static void byte_source_deliver_end(struct zjpeg_byte_source *source);

/*
 * Makes a stream the source of an object.
 *
 * The buffer for the stream is allocated the first time an object reads one.
 */
struct zjpeg_byte_source *
zjpeg_byte_source_stream(
	j_decompress_ptr cinfo,
	struct zjpeg_byte_source *kept,
	FILE *stream)
{
	struct zjpeg_byte_source *source;

	/* Finds the state of the object, or makes it. */
	source = byte_source_obtain(cinfo, kept);

	/* Gets the buffer once; the memory manager reports a failure itself and does not return then. */
	if (source->buffer == NULL)
		source->buffer = (*cinfo->mem->alloc_large)((j_common_ptr)cinfo, JPOOL_PERMANENT, ZJPEG_BYTE_SOURCE_BUFFER);

	/* Reads from the stream and from no memory. */
	source->stream = stream;
	source->data = NULL;
	source->size = 0;

	/* Starts the manager afresh and gives it to the object. */
	byte_source_install(cinfo, source);

	/* Succeeded: the caller keeps the state for the next call. */
	return source;
}

/*
 * Makes bytes in memory the source of an object.
 */
struct zjpeg_byte_source *
zjpeg_byte_source_memory(
	j_decompress_ptr cinfo,
	struct zjpeg_byte_source *kept,
	const unsigned char *data,
	size_t size)
{
	struct zjpeg_byte_source *source;

	/* Finds the state of the object, or makes it. */
	source = byte_source_obtain(cinfo, kept);

	/* Reads from the memory and from no stream; no data is the same as no bytes. */
	source->stream = NULL;
	source->data = data;
	source->size = size;

	/* A null pointer has no bytes, whatever size came with it. */
	if (data == NULL)
		source->size = 0;

	/* Starts the manager afresh and gives it to the object. */
	byte_source_install(cinfo, source);

	/* Succeeded: the caller keeps the state for the next call. */
	return source;
}

/*
 * Finds a way on when another marker stands where a restart marker is due.
 *
 * Markers that are older than the one due are dropped one after another.  The
 * search ends at the latest at the end of the input, which find_following
 * reports as an end-of-image marker, and that marker is kept.
 */
int
zjpeg_byte_source_resync(
	int marker,
	int expected,
	int (*find_following)(void *owner),
	void *owner)
{
	enum zjpeg_restart_action action;

	/* The recovery of the interface's jpeg_resync_to_restart: drops markers until one is to be used or kept. */
	action = zjpeg_restart_decide(marker, expected);
	while (action == ZJPEG_RESTART_DISCARD) {
		marker = (*find_following)(owner);
		action = zjpeg_restart_decide(marker, expected);
	}

	/* The marker is used up, so decoding goes on behind it. */
	if (action == ZJPEG_RESTART_ACCEPT)
		return 0;

	/* The marker stays where it is, and the interval has no data. */
	return marker;
}

/* Gives the state the caller kept, or allocates one for a new object. */
static struct zjpeg_byte_source *
byte_source_obtain(
	j_decompress_ptr cinfo,
	struct zjpeg_byte_source *kept)
{
	struct zjpeg_byte_source *source;

	/* An object that has a state keeps using it. */
	if (kept != NULL)
		return kept;

	/* Allocates the state; the memory manager reports a failure itself and does not return then. */
	source = (*cinfo->mem->alloc_small)((j_common_ptr)cinfo, JPOOL_PERMANENT, sizeof(*source));
	source->buffer = NULL;

	/* Succeeded: the state has no buffer yet. */
	return source;
}

/* Sets up the manager and the state of the input, and gives the manager to the object. */
static void
byte_source_install(
	j_decompress_ptr cinfo,
	struct zjpeg_byte_source *source)
{
	/* Forgets any bytes at hand; the first request fetches. */
	source->manager.next_input_byte = NULL;
	source->manager.bytes_in_buffer = 0;

	/* Fills in every function of the manager. */
	source->manager.init_source = byte_source_begin_image;
	source->manager.fill_input_buffer = byte_source_fill;
	source->manager.skip_input_data = byte_source_skip;
	source->manager.resync_to_restart = jpeg_resync_to_restart;
	source->manager.term_source = byte_source_finish;

	/* No image has been read from this input yet. */
	source->has_input = 0;
	source->ended = 0;

	cinfo->src = &source->manager;
}

/*
 * Starts an image, which may be the next one in the same input.
 *
 * Bytes already fetched belong to it, but a made-up marker does not.
 */
static void
byte_source_begin_image(
	j_decompress_ptr cinfo)
{
	struct zjpeg_byte_source *source;

	source = (struct zjpeg_byte_source *)cinfo->src;

	/* Drops what is left of the marker made up for the image before. */
	if (source->ended) {
		source->manager.next_input_byte = NULL;
		source->manager.bytes_in_buffer = 0;
	}

	/* This image has not reached the end of the input yet. */
	source->ended = 0;

	/* Bytes left over from the last request are the first bytes of this image. */
	source->has_input = 0;
	if (source->manager.bytes_in_buffer != 0)
		source->has_input = 1;
}

/* Fetches more bytes, or hands out the end-of-image marker when there are none. */
static boolean
byte_source_fill(
	j_decompress_ptr cinfo)
{
	struct zjpeg_byte_source *source;
	int taken;

	source = (struct zjpeg_byte_source *)cinfo->src;

	/* The end has been reported for this image; the marker is given again without a word. */
	if (source->ended) {
		byte_source_deliver_end(source);
		return TRUE;
	}

	/* Hands out real bytes while there are any. */
	taken = byte_source_take(source);
	if (taken)
		return TRUE;

	/* The marker is in place before the report, so the report may leave by longjmp. */
	byte_source_deliver_end(source);

	/* No byte at all is an error; a shortened image is a warning. */
	if (!source->has_input) {
		cinfo->err->msg_code = ZJPEG_NOTICE_NO_INPUT;
		(*cinfo->err->error_exit)((j_common_ptr)cinfo);
	} else {
		cinfo->err->msg_code = ZJPEG_NOTICE_INPUT_ENDS;
		(*cinfo->err->emit_message)((j_common_ptr)cinfo, -1);
	}

	/* Succeeded: the decoder has the end-of-image marker to go on with. */
	return TRUE;
}

/* Passes over bytes that the decoder does not want. */
static void
byte_source_skip(
	j_decompress_ptr cinfo,
	long num_bytes)
{
	struct zjpeg_byte_source *source;
	struct jpeg_source_mgr *manager;
	boolean filled;
	long left;

	source = (struct zjpeg_byte_source *)cinfo->src;
	manager = &source->manager;

	/* There is nothing to pass over. */
	if (num_bytes <= 0)
		return;

	/* Takes new pieces while the bytes at hand do not reach the target. */
	left = num_bytes;
	while (!source->ended && (unsigned long)left > manager->bytes_in_buffer) {
		left -= (long)manager->bytes_in_buffer;
		manager->bytes_in_buffer = 0;

		/* A replaced fill function may give nothing; the skip then stops short. */
		filled = (*manager->fill_input_buffer)(cinfo);
		if (!filled)
			return;

		/* Success with no bytes would repeat for ever. */
		if (manager->bytes_in_buffer == 0)
			return;
	}

	/* The made-up marker is never passed over: it is the next thing to be read. */
	if (source->ended) {
		byte_source_deliver_end(source);
		return;
	}

	/* The rest of the distance is within the bytes at hand. */
	manager->next_input_byte += left;
	manager->bytes_in_buffer -= (size_t)left;
}

/* Ends the reading of an image. */
static void
byte_source_finish(
	j_decompress_ptr cinfo)
{
	/* The stream and the memory stay the caller's, and the bytes at hand stay for the next image. */
	(void)cinfo;
}

/* Hands out the next bytes of the input, and returns zero when there are none. */
static int
byte_source_take(
	struct zjpeg_byte_source *source)
{
	size_t count;

	if (source->stream != NULL) {
		/* A failed read counts as the end of the stream. */
		count = fread(source->buffer, 1, ZJPEG_BYTE_SOURCE_BUFFER, source->stream);
		if (count == 0)
			return 0;

		/* Puts the piece just read at hand. */
		source->manager.next_input_byte = source->buffer;
		source->manager.bytes_in_buffer = count;
	} else {
		/* Bytes in memory are handed out once. */
		if (source->size == 0)
			return 0;

		/* Puts the whole of the memory at hand. */
		source->manager.next_input_byte = source->data;
		source->manager.bytes_in_buffer = source->size;
		source->size = 0;
	}

	/* Remembers that this image is not empty. */
	source->has_input = 1;

	/* Succeeded: the decoder has bytes to read. */
	return 1;
}

/* Puts the end-of-image marker at hand. */
static void
byte_source_deliver_end(
	struct zjpeg_byte_source *source)
{
	/* Points at the constant pair and remembers that the input is over. */
	source->manager.next_input_byte = byte_source_end_marker;
	source->manager.bytes_in_buffer = sizeof(byte_source_end_marker);
	source->ended = 1;
}
