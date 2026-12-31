/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the bytes of one entry, expanding the deflated ones with libz, and
 * checks them against what the central directory records: the length (never
 * passed) and the CRC-32.  The data goes to the caller's sink as it comes,
 * through buffers of fixed size.
 */

#include "userland/base/unzip/unzip.h"

#include <zlib/zlib.h>

#include <stdlib.h>
#include <string.h>

/* How much is read or expanded at a time. */
#define EXTRACT_CHUNK		65536U

/* The flag bit of an encrypted entry. */
#define EXTRACT_FLAG_ENCRYPTED	0x0001U

/*
 * The reading of one entry's data: the buffers, what is left to read of the
 * archive, what has been given to the sink and its CRC so far.
 */
struct extract_state {
	unsigned char *input;
	unsigned char *output;
	off_t at;
	off_t left;
	uint64_t total;
	uint32_t crc;
};

static int read_stored(const struct unzip_archive *archive, const struct unzip_entry *entry, struct extract_state *state, unzip_sink sink, void *context);
static int read_deflated(const struct unzip_archive *archive, const struct unzip_entry *entry, struct extract_state *state, unzip_sink sink, void *context);
static int inflate_stream(const struct unzip_archive *archive, const struct unzip_entry *entry, struct extract_state *state, z_stream *stream, unzip_sink sink, void *context);
static int give(const struct unzip_entry *entry, struct extract_state *state, const unsigned char *bytes, size_t count, unzip_sink sink, void *context);

/*
 * Reads one entry's data into the sink.
 *
 * Returns UNZIP_READ_OK when all of it arrived and matches the recorded
 * length and CRC, and otherwise why not.  The sink may have been given a
 * part of it before a failure.
 */
int
unzip_entry_read(
	const struct unzip_archive *archive,
	const struct unzip_entry *entry,
	unzip_sink sink,
	void *context)
{
	struct extract_state state;
	int result;

	/* Encrypted data and other methods are refused before anything is read. */
	if ((entry->flags & EXTRACT_FLAG_ENCRYPTED) != 0)
		return UNZIP_READ_ENCRYPTED;
	if (entry->method != UNZIP_METHOD_STORED && entry->method != UNZIP_METHOD_DEFLATED)
		return UNZIP_READ_METHOD;

	/* Takes the input buffer. */
	memset(&state, 0, sizeof(state));
	state.input = malloc(EXTRACT_CHUNK);
	if (state.input == NULL)
		return UNZIP_READ_MEMORY;

	/* Takes the output buffer. */
	state.output = malloc(EXTRACT_CHUNK);
	if (state.output == NULL) {
		free(state.input);
		return UNZIP_READ_MEMORY;
	}

	/* Starts at the data with the CRC of nothing. */
	state.at = entry->data;
	state.left = entry->packed;
	state.crc = (uint32_t)crc32(0, Z_NULL, 0);

	/* Reads by the method. */
	if (entry->method == UNZIP_METHOD_STORED)
		result = read_stored(archive, entry, &state, sink, context);
	else
		result = read_deflated(archive, entry, &state, sink, context);

	/* The buffers are no longer needed. */
	free(state.input);
	free(state.output);

	/* Reports a failure of the reading. */
	if (result != UNZIP_READ_OK)
		return result;

	/* The data must be as long as recorded and have the recorded CRC. */
	if (state.total != entry->size)
		return UNZIP_READ_DATA;
	if (state.crc != entry->crc)
		return UNZIP_READ_DATA;

	/* Succeeded: the sink has the whole entry. */
	return UNZIP_READ_OK;
}

/*
 * Says in words why an entry could not be read.
 */
const char *
unzip_read_reason(
	int result)
{
	/* Each failure of unzip_entry_read. */
	switch (result) {
	case UNZIP_READ_ENCRYPTED:
		return "encrypted entries are not supported";
	case UNZIP_READ_METHOD:
		return "compression method not supported";
	case UNZIP_READ_SINK:
		return "cannot write";
	case UNZIP_READ_ARCHIVE:
		return "cannot read the archive";
	case UNZIP_READ_MEMORY:
		return "out of memory";
	default:
		break;
	}

	/* A broken stream or a wrong length or CRC. */
	return "the data is damaged";
}

/* Reads stored data, which is the file as it is. */
static int
read_stored(
	const struct unzip_archive *archive,
	const struct unzip_entry *entry,
	struct extract_state *state,
	unzip_sink sink,
	void *context)
{
	size_t count;
	int error;
	int result;

	/* The stored length is the file's. */
	if ((uint64_t)entry->packed != entry->size)
		return UNZIP_READ_DATA;

	/* Passes it on piece by piece. */
	while (state->left > 0) {
		count = EXTRACT_CHUNK;
		if (state->left < (off_t)count)
			count = (size_t)state->left;
		error = unzip_read_at(archive->fd, state->input, count, state->at);
		if (error != 0)
			return UNZIP_READ_ARCHIVE;
		state->at += (off_t)count;
		state->left -= (off_t)count;
		result = give(entry, state, state->input, count, sink, context);
		if (result != UNZIP_READ_OK)
			return result;
	}

	/* Succeeded: all of it was passed on. */
	return UNZIP_READ_OK;
}

/* Expands raw deflate data. */
static int
read_deflated(
	const struct unzip_archive *archive,
	const struct unzip_entry *entry,
	struct extract_state *state,
	unzip_sink sink,
	void *context)
{
	z_stream stream;
	int error;
	int result;

	/* A negative window size reads deflate with no wrapper. */
	memset(&stream, 0, sizeof(stream));
	error = inflateInit2(&stream, -15);
	if (error != Z_OK)
		return UNZIP_READ_DATA;

	/* Expands the stream to its end. */
	result = inflate_stream(archive, entry, state, &stream, sink, context);
	(void)inflateEnd(&stream);

	/* Reports how it went. */
	return result;
}

/* Feeds the stream from the archive until it ends. */
static int
inflate_stream(
	const struct unzip_archive *archive,
	const struct unzip_entry *entry,
	struct extract_state *state,
	z_stream *stream,
	unzip_sink sink,
	void *context)
{
	size_t count;
	size_t made;
	uInt before;
	int error;
	int status;
	int result;

	/* Each turn refills an empty input and takes what the stream made. */
	for (;;) {
		if (stream->avail_in == 0 && state->left > 0) {
			count = EXTRACT_CHUNK;
			if (state->left < (off_t)count)
				count = (size_t)state->left;
			error = unzip_read_at(archive->fd, state->input, count, state->at);
			if (error != 0)
				return UNZIP_READ_ARCHIVE;
			state->at += (off_t)count;
			state->left -= (off_t)count;
			stream->next_in = state->input;
			stream->avail_in = (uInt)count;
		}

		/* One step of the stream. */
		stream->next_out = state->output;
		stream->avail_out = EXTRACT_CHUNK;
		before = stream->avail_in;
		status = inflate(stream, Z_NO_FLUSH);
		made = EXTRACT_CHUNK - stream->avail_out;
		if (made != 0) {
			result = give(entry, state, state->output, made, sink, context);
			if (result != UNZIP_READ_OK)
				return result;
		}

		/* The end of the deflate stream ends the entry. */
		if (status == Z_STREAM_END)
			break;

		/* A broken stream, or one that needs more than the data has. */
		if (status != Z_OK && status != Z_BUF_ERROR)
			return UNZIP_READ_DATA;
		if (made == 0 && stream->avail_in == before)
			return UNZIP_READ_DATA;
	}

	/* Succeeded: the stream ended. */
	return UNZIP_READ_OK;
}

/* Passes bytes to the sink, never more than the recorded length. */
static int
give(
	const struct unzip_entry *entry,
	struct extract_state *state,
	const unsigned char *bytes,
	size_t count,
	unzip_sink sink,
	void *context)
{
	int error;

	/* Stops at the first byte past what the directory says. */
	if (count > entry->size - state->total)
		return UNZIP_READ_DATA;

	/* Keeps the CRC and the length. */
	state->crc = (uint32_t)crc32(state->crc, bytes, (uInt)count);
	state->total += count;

	/* A test reads without a sink. */
	if (sink == NULL)
		return UNZIP_READ_OK;
	error = sink(context, bytes, count);
	if (error != 0)
		return UNZIP_READ_SINK;

	/* Succeeded: the sink took them. */
	return UNZIP_READ_OK;
}
