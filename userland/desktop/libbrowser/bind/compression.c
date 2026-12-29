/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives behind CompressionStream and DecompressionStream.
 *
 * The prelude's streams.js makes the TransformStream of each stream and
 * calls these natives for its transform and flush steps: zlibOpen makes the
 * state of one stream, zlibWrite takes the bytes of one chunk and returns the
 * bytes that came out of it (or undefined when none did), zlibFlush ends the
 * stream and returns what it still held, and zlibEnd drops the state of a
 * stream that was cancelled.
 *
 * Three formats are made and read: "gzip", "deflate" (the zlib wrapper) and
 * "deflate-raw".  The base library's zlib knows the zlib wrapper and the raw
 * deflate data only, so the header and the trailer of gzip are made and read
 * here.  A fault in the data throws a TypeError that says what is wrong.
 */

#include "bind/internal.h"
#include "js/builtin.h"
#include "userland/desktop/portable.h"

#include <zlib/zlib.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The formats, as streams.js numbers them. */
#define COMPRESSION_GZIP 0
#define COMPRESSION_DEFLATE 1
#define COMPRESSION_DEFLATE_RAW 2

/* The phases of reading compressed data: the gzip header, the deflate data, the gzip trailer and the end. */
#define COMPRESSION_PHASE_HEADER 0
#define COMPRESSION_PHASE_BODY 1
#define COMPRESSION_PHASE_TRAILER 2
#define COMPRESSION_PHASE_DONE 3

/* The room zlib writes into at a time, and the most bytes of input given to zlib in one call. */
#define COMPRESSION_CHUNK 16384U
#define COMPRESSION_PIECE 0x40000000U

/* The length of the gzip header this file makes, and of the gzip trailer. */
#define COMPRESSION_HEADER_LENGTH 10U
#define COMPRESSION_TRAILER_LENGTH 8U

/* The states of a stream: closed, made and waiting for its first bytes, and with zlib's stream set up. */
#define COMPRESSION_OPEN_CLOSED 0
#define COMPRESSION_OPEN_WAITING 1
#define COMPRESSION_OPEN_STARTED 2

/* The longest message of a fault. */
#define COMPRESSION_MESSAGE_LENGTH 160U

/*
 * The state of one stream, the cell its handle object wraps: its format and
 * direction, whether it is closed (0), waiting for its first bytes (1) or has
 * zlib's stream set up (2), whether the
 * gzip header was made, the phase of reading, the bytes held until the gzip
 * header is whole, the gzip trailer read so far, the checksum and the length
 * of the data (the input of a compressor, the output of a decompressor), and
 * zlib's stream.
 */
struct compression_stream {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	int format;
	int compress;
	int open;
	int header_sent;
	int phase;
	struct wb_buffer pending;
	unsigned char trailer[COMPRESSION_TRAILER_LENGTH];
	unsigned trailer_length;
	uint32_t crc;
	uint32_t size;
	z_stream stream;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct compression_stream, cell) == offsetof(struct vm_native, cell),
	       "compression_stream cell matches vm_native");
_Static_assert(offsetof(struct compression_stream, native_object) == offsetof(struct vm_native, object),
	       "compression_stream native_object matches vm_native");
#endif

#if VM_HEAP_NEW
static void compression_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void compression_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void compression_close(struct compression_stream *state);
static int compression_start(struct compression_stream *state);
static int compression_of(struct vm_realm *realm, vm_value value, struct compression_stream **state);
static int compression_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int compression_write(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int compression_flush(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int compression_end(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int compression_result(struct vm_realm *realm, struct wb_buffer *out, vm_value *result);
static int compression_append_header(struct compression_stream *state, struct wb_buffer *out);
static int compression_append_trailer(struct compression_stream *state, struct wb_buffer *out);
static int compression_deflate(struct compression_stream *state, const unsigned char *input, size_t length, int flush, struct wb_buffer *out);
static int compression_inflate_feed(struct compression_stream *state, const unsigned char *input, size_t length, struct wb_buffer *out, char *message);
static int compression_inflate_body(struct compression_stream *state, const unsigned char **input, size_t *length, struct wb_buffer *out, char *message);
static int compression_gzip_header(const unsigned char *bytes, size_t length, size_t *header_length, char *message);
static void compression_fault(char *message, const char *sentence);
static const char *compression_zlib_sentence(int result, const char *detail);
static uint32_t compression_read32(const unsigned char *bytes);
static void compression_write32(unsigned char *bytes, uint32_t value);

#if VM_HEAP_NEW
/* The shared native body class of a stream's state: never moved, since zlib's state keeps the address of the stream. */
static const struct vm_native_class compression_class = {
	{ "compression-stream", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	compression_finalize_native,
	NULL,
	0U
};
#else
/* The cell type of a stream's state: made old and never moved, since zlib's state keeps the address of the stream. */
static const struct vm_cell_type compression_type = { "compression-stream", NULL, compression_finalize, VM_CELL_PRETENURE | VM_CELL_LEAF };
#endif

/* The natives, put on the prelude's object of natives. */
static const struct {
	const char *name;
	unsigned length;
	vm_native native;
} compression_natives[] = {
	{ "zlibOpen", 2, compression_open },
	{ "zlibWrite", 2, compression_write },
	{ "zlibFlush", 1, compression_flush },
	{ "zlibEnd", 1, compression_end }
};

/* Puts the natives of the compression streams on the prelude's object of natives. */
int
bind_compression_install(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	size_t index;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* Each native, as a method of the object. */
	for (index = 0; index < sizeof(compression_natives) / sizeof(compression_natives[0]); index++) {
		status = js_builtin_function(realm, compression_natives[index].name, compression_natives[index].length, compression_natives[index].native, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), compression_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

#if VM_HEAP_NEW
/* Frees what a collected stream native body still holds. */
static void
compression_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct compression_stream *state;

	UNUSED_PARAMETER(heap);

	/* The same release as a close, which leaves nothing behind. */
	state = (struct compression_stream *)(void *)native;
	compression_close(state);
}
#else
/* Frees what a collected state still holds. */
static void
compression_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct compression_stream *state;

	UNUSED_PARAMETER(heap);

	/* The same release as a close, which leaves nothing behind. */
	state = (struct compression_stream *)cell;
	compression_close(state);
}
#endif

/* Frees zlib's stream and the bytes held, at once (the state of a deflate stream is about half a mebibyte). */
static void
compression_close(
	struct compression_stream *state)
{
	/* zlib's stream, if it is still set up. */
	if (state->open == COMPRESSION_OPEN_STARTED) {
		if (state->compress)
			deflateEnd(&state->stream);
		else
			inflateEnd(&state->stream);
	}
	state->open = COMPRESSION_OPEN_CLOSED;

	/* The bytes of a gzip header that was not whole. */
	wb_buffer_release(&state->pending);
}

/* Sets up zlib's stream of a stream that has none yet, at its first bytes or its end. */
static int
compression_start(
	struct compression_stream *state)
{
	int window;
	int status;

	/* Set up already. */
	if (state->open == COMPRESSION_OPEN_STARTED)
		return 0;

	/* The zlib wrapper for "deflate", raw deflate data for the others (gzip's wrapper is made here). */
	window = state->format == COMPRESSION_DEFLATE ? MAX_WBITS : -MAX_WBITS;
	if (state->compress)
		status = deflateInit2(&state->stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, window, 8, Z_DEFAULT_STRATEGY);
	else
		status = inflateInit2(&state->stream, window);
	if (status != Z_OK)
		return status == Z_MEM_ERROR ? ENOMEM : EINVAL;

	/* Succeeded. */
	state->open = COMPRESSION_OPEN_STARTED;
	return 0;
}

/* Finds the state of the stream a handle is, throwing a TypeError otherwise. */
static int
compression_of(
	struct vm_realm *realm,
	vm_value value,
	struct compression_stream **state)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int status;

	/* A platform object. */
	if (!vm_value_is_object(value)) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One the binding made. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Whose cell is a stream's. */
	if (!vm_value_is_cell(object->internal)) {
		status = bind_throw_illegal(realm);
		return status;
	}
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &compression_class.cell) {
#else
	if (cell->type != &compression_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the state. */
	*state = (struct compression_stream *)cell;
	return 0;
}

/* zlibOpen(format, compress): makes the state of a stream and returns its handle. */
static int
compression_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct compression_stream *state;
	struct vm_object *object;
	int32_t format;
	int compress;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The format, one of the three. */
	status = vm_to_int32(realm, js_argument(args, count, 0), &format);
	if (status != 0)
		return status;
	if (format < COMPRESSION_GZIP || format > COMPRESSION_DEFLATE_RAW) {
		status = vm_throw_type_error(realm, "zlibOpen: bad format");
		return status;
	}
	compress = vm_to_boolean(js_argument(args, count, 1));

	/* The state, never moved because zlib's state keeps its address. */
#if VM_HEAP_NEW
	state = (struct compression_stream *)(void *)vm_native_new(realm->heap, &compression_class, sizeof(*state));
#else
	state = vm_heap_alloc(realm->heap, &compression_type, sizeof(*state));
#endif
	if (state == NULL)
		return ENOMEM;
	state->format = (int)format;
	state->compress = compress;
	state->open = COMPRESSION_OPEN_WAITING;
	state->header_sent = 0;
	state->phase = format == COMPRESSION_GZIP && !compress ? COMPRESSION_PHASE_HEADER : COMPRESSION_PHASE_BODY;
	wb_buffer_init(&state->pending);
	state->trailer_length = 0;
	state->crc = 0;
	state->size = 0;
	memset(state->trailer, 0, sizeof(state->trailer));
	memset(&state->stream, 0, sizeof(state->stream));

	/* zlib's own state is not made yet: a stream that is dropped unused holds no more than its cell. */
	/* The object with no prototype, which wraps the state. */
	object = vm_object_create(realm->heap, NULL);
	if (object == NULL) {
		compression_close(state);
		return ENOMEM;
	}
	vm_object_now(object)->kind = VM_KIND_PLATFORM;
	vm_object_now(object)->internal = vm_value_cell(state);

	/* Succeeded: the handle. */
	*result = vm_value_cell(object);
	return 0;
}

/* zlibWrite(handle, chunk): compresses or decompresses a chunk and returns the bytes it made, or undefined for none. */
static int
compression_write(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct compression_stream *state;
	struct wb_buffer out;
	unsigned char *bytes;
	size_t length;
	size_t piece;
	char message[COMPRESSION_MESSAGE_LENGTH];
	int status;

	UNUSED_PARAMETER(this_value);

	/* The state, and the bytes of the chunk. */
	status = compression_of(realm, js_argument(args, count, 0), &state);
	if (status != 0)
		return status;
	if (!js_typed_bytes(js_argument(args, count, 1), &bytes, &length)) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A stream that ended or failed takes no more. */
	if (state->open == COMPRESSION_OPEN_CLOSED) {
		status = vm_throw_type_error(realm, "The stream is closed.");
		return status;
	}

	/* zlib's state is made with the first bytes. */
	status = compression_start(state);
	if (status != 0) {
		compression_close(state);
		return status;
	}

	/* Everything that comes out is gathered here, and handed over after zlib is done with the bytes of the chunk. */
	wb_buffer_init(&out);
	message[0] = '\0';
	status = 0;
	if (state->compress) {
		/* The gzip header goes out before the first of the data. */
		status = compression_append_header(state, &out);

		/* The checksum and the length of the input, which gzip's trailer holds, and the deflating of it. */
		while (status == 0 && length > 0) {
			piece = length > COMPRESSION_PIECE ? COMPRESSION_PIECE : length;
			if (state->format == COMPRESSION_GZIP) {
				state->crc = (uint32_t)crc32(state->crc, bytes, (uInt)piece);
				state->size += (uint32_t)piece;
			}
			status = compression_deflate(state, bytes, piece, Z_NO_FLUSH, &out);
			bytes += piece;
			length -= piece;
		}
	} else {
		/* The inflating, in pieces that fit zlib's counts. */
		while (status == 0 && length > 0) {
			piece = length > COMPRESSION_PIECE ? COMPRESSION_PIECE : length;
			status = compression_inflate_feed(state, bytes, piece, &out, message);
			bytes += piece;
			length -= piece;
		}
	}

	/* A fault in the data closes the stream and is thrown as a TypeError. */
	if (status == EINVAL) {
		compression_close(state);
		wb_buffer_release(&out);
		if (message[0] == '\0')
			compression_fault(message, "The data could not be compressed.");
		status = vm_throw_type_error(realm, message);
		return status;
	}
	if (status != 0) {
		compression_close(state);
		wb_buffer_release(&out);
		return status;
	}

	/* Succeeded: what came out. */
	status = compression_result(realm, &out, result);
	wb_buffer_release(&out);
	return status;
}

/* zlibFlush(handle): ends the stream and returns the bytes it still held, or undefined for none. */
static int
compression_flush(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct compression_stream *state;
	struct wb_buffer out;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The state. */
	status = compression_of(realm, js_argument(args, count, 0), &state);
	if (status != 0)
		return status;
	if (state->open == COMPRESSION_OPEN_CLOSED) {
		status = vm_throw_type_error(realm, "The stream is closed.");
		return status;
	}

	/* A decompressor that did not reach the end of its data was given too little. */
	if (!state->compress) {
		if (state->phase != COMPRESSION_PHASE_DONE) {
			compression_close(state);
			status = vm_throw_type_error(realm, "The compressed data ends before it is complete.");
			return status;
		}
		compression_close(state);
		*result = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* A compressor: the header (for a stream that had no data), the end of the deflate data and the trailer. */
	status = compression_start(state);
	if (status != 0) {
		compression_close(state);
		return status;
	}
	wb_buffer_init(&out);
	status = compression_append_header(state, &out);
	if (status == 0)
		status = compression_deflate(state, NULL, 0, Z_FINISH, &out);
	if (status == 0)
		status = compression_append_trailer(state, &out);
	compression_close(state);
	if (status != 0) {
		wb_buffer_release(&out);
		return status == EINVAL ? vm_throw_type_error(realm, "The data could not be compressed.") : status;
	}

	/* Succeeded: what was still held. */
	status = compression_result(realm, &out, result);
	wb_buffer_release(&out);
	return status;
}

/* zlibEnd(handle): drops the state of a stream that was cancelled. */
static int
compression_end(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct compression_stream *state;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The state, freed. */
	status = compression_of(realm, js_argument(args, count, 0), &state);
	if (status != 0)
		return status;
	compression_close(state);

	/* Succeeded: no value. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Makes the result of a write or a flush from the bytes gathered: one Uint8Array, or undefined when there are none. */
static int
compression_result(
	struct vm_realm *realm,
	struct wb_buffer *out,
	vm_value *result)
{
	int status;

	/* Nothing came out. */
	if (out->length == 0) {
		*result = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* The bytes, as a Uint8Array of the realm. */
	status = js_typed_uint8_from(realm, out->data, out->length, result);
	return status;
}

/* Puts the gzip header at the start of the output of a gzip compressor, once. */
static int
compression_append_header(
	struct compression_stream *state,
	struct wb_buffer *out)
{
	/* The magic number, the deflate method, no flags, no time, no extra flags, and Unix as the system. */
	static const unsigned char header[COMPRESSION_HEADER_LENGTH] = { 0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03 };
	int status;

	/* Only a gzip compressor, and only before the first byte. */
	if (state->format != COMPRESSION_GZIP || state->header_sent)
		return 0;
	status = wb_buffer_append(out, header, sizeof(header));
	if (status != 0)
		return status;
	state->header_sent = 1;
	return 0;
}

/* Puts the gzip trailer, the checksum and the length of the input in little endian, at the end of the output. */
static int
compression_append_trailer(
	struct compression_stream *state,
	struct wb_buffer *out)
{
	unsigned char trailer[COMPRESSION_TRAILER_LENGTH];

	/* Only a gzip compressor has one. */
	if (state->format != COMPRESSION_GZIP)
		return 0;
	compression_write32(trailer, state->crc);
	compression_write32(trailer + 4, state->size);
	return wb_buffer_append(out, trailer, sizeof(trailer));
}

/*
 * Runs zlib's deflate over some input with a flush, and appends what it
 * writes to the output.  Z_NO_FLUSH is done when the input is used up and
 * zlib had room to spare; Z_FINISH when zlib reports the end.  Returns 0,
 * EINVAL for a fault of zlib, or ENOMEM.
 */
static int
compression_deflate(
	struct compression_stream *state,
	const unsigned char *input,
	size_t length,
	int flush,
	struct wb_buffer *out)
{
	unsigned char chunk[COMPRESSION_CHUNK];
	size_t produced;
	int result;
	int status;

	/* The input, all of it given at once. */
	state->stream.next_in = input;
	state->stream.avail_in = (uInt)length;

	/* Each round gives zlib room and takes what it wrote. */
	for (;;) {
		state->stream.next_out = chunk;
		state->stream.avail_out = (uInt)sizeof(chunk);
		result = deflate(&state->stream, flush);
		if (result == Z_STREAM_ERROR)
			return EINVAL;
		produced = sizeof(chunk) - (size_t)state->stream.avail_out;
		if (produced > 0) {
			status = wb_buffer_append(out, chunk, produced);
			if (status != 0)
				return status;
		}

		/* The end of the data when it was asked for. */
		if (flush == Z_FINISH) {
			if (result == Z_STREAM_END)
				return 0;
			if (result == Z_BUF_ERROR && produced == 0)
				return EINVAL;
			continue;
		}

		/* The input is used up and zlib had room to spare, or zlib had nothing to do. */
		if (state->stream.avail_in == 0 && state->stream.avail_out != 0)
			return 0;
		if (result == Z_BUF_ERROR && produced == 0)
			return 0;
	}
}

/*
 * Reads some compressed input: the gzip header if one is expected, the
 * deflate data, the gzip trailer, and what is left after them.  Appends the
 * data that comes out to the output.  Returns 0, EINVAL for a fault in the
 * data (message holds its words), or ENOMEM.
 */
static int
compression_inflate_feed(
	struct compression_stream *state,
	const unsigned char *input,
	size_t length,
	struct wb_buffer *out,
	char *message)
{
	size_t header_length;
	size_t take;
	uint32_t value;
	int status;

	/* The phase of the gzip header: the bytes are held until the header is whole. */
	if (state->phase == COMPRESSION_PHASE_HEADER) {
		status = wb_buffer_append(&state->pending, input, length);
		if (status != 0)
			return status;
		status = compression_gzip_header(state->pending.data, state->pending.length, &header_length, message);
		if (status < 0)
			return EINVAL;
		if (status == 0)
			return 0;

		/* Whole: what follows the header is the start of the deflate data (the held bytes stay until this call is done with them). */
		input = state->pending.data + header_length;
		length = state->pending.length - header_length;
		state->phase = COMPRESSION_PHASE_BODY;
		status = 0;
	}

	/* The phase of the deflate data. */
	if (state->phase == COMPRESSION_PHASE_BODY) {
		status = compression_inflate_body(state, &input, &length, out, message);
		if (status != 0)
			return status;
	}

	/* The phase of the gzip trailer: its eight bytes, then the checks of the data. */
	if (state->phase == COMPRESSION_PHASE_TRAILER) {
		take = COMPRESSION_TRAILER_LENGTH - state->trailer_length;
		if (take > length)
			take = length;
		memcpy(state->trailer + state->trailer_length, input, take);
		state->trailer_length += (unsigned)take;
		input += take;
		length -= take;
		if (state->trailer_length == COMPRESSION_TRAILER_LENGTH) {
			value = compression_read32(state->trailer);
			if (value != state->crc) {
				compression_fault(message, "The checksum does not match the data.");
				return EINVAL;
			}
			value = compression_read32(state->trailer + 4);
			if (value != state->size) {
				compression_fault(message, "The stored length does not match the data.");
				return EINVAL;
			}
			state->phase = COMPRESSION_PHASE_DONE;
		}
	}

	/* The end of the data: nothing may follow it. */
	if (state->phase == COMPRESSION_PHASE_DONE && length > 0) {
		snprintf(message, COMPRESSION_MESSAGE_LENGTH, "There are extra bytes after the compressed data.");
		return EINVAL;
	}

	/* The held bytes of the header are not needed again. */
	if (state->phase != COMPRESSION_PHASE_HEADER)
		wb_buffer_release(&state->pending);

	/* Succeeded. */
	return 0;
}

/*
 * Inflates the deflate data of a stream until the input is used up or the
 * data ends.  When it ends, the input is moved to what follows it and the
 * phase is that of the trailer (gzip) or the end.
 */
static int
compression_inflate_body(
	struct compression_stream *state,
	const unsigned char **input,
	size_t *length,
	struct wb_buffer *out,
	char *message)
{
	unsigned char chunk[COMPRESSION_CHUNK];
	size_t produced;
	int result;
	int status;

	/* The input, all of it given at once. */
	state->stream.next_in = *input;
	state->stream.avail_in = (uInt)*length;

	/* Each round gives zlib room and takes what it wrote. */
	for (;;) {
		state->stream.next_out = chunk;
		state->stream.avail_out = (uInt)sizeof(chunk);
		result = inflate(&state->stream, Z_NO_FLUSH);
		produced = sizeof(chunk) - (size_t)state->stream.avail_out;
		if (produced > 0) {
			status = wb_buffer_append(out, chunk, produced);
			if (status != 0)
				return status;
			if (state->format == COMPRESSION_GZIP) {
				state->crc = (uint32_t)crc32(state->crc, chunk, (uInt)produced);
				state->size += (uint32_t)produced;
			}
		}

		/* A fault in the data. */
		if (result == Z_DATA_ERROR || result == Z_NEED_DICT || result == Z_STREAM_ERROR || result == Z_MEM_ERROR) {
			compression_fault(message, compression_zlib_sentence(result, state->stream.msg));
			return result == Z_MEM_ERROR ? ENOMEM : EINVAL;
		}

		/* The end of the data: what is left is for the trailer, or is junk. */
		if (result == Z_STREAM_END) {
			*input = state->stream.next_in;
			*length = (size_t)state->stream.avail_in;
			state->phase = state->format == COMPRESSION_GZIP ? COMPRESSION_PHASE_TRAILER : COMPRESSION_PHASE_DONE;
			return 0;
		}

		/* The input is used up and zlib had room to spare, or zlib could not go on. */
		if (state->stream.avail_in == 0 && state->stream.avail_out != 0)
			break;
		if (result == Z_BUF_ERROR)
			break;
	}

	/* All of the input was taken. */
	*input += *length;
	*length = 0;
	return 0;
}

/*
 * Reads a gzip header from the bytes held so far.  Returns 1 and the length
 * of the header when it is whole, 0 when more bytes are needed, and -1 with
 * the words of the fault in message when it is wrong.
 */
static int
compression_gzip_header(
	const unsigned char *bytes,
	size_t length,
	size_t *header_length,
	char *message)
{
	size_t position;
	size_t extra;
	unsigned flags;
	unsigned long crc;

	/* The magic number. */
	if (length < 2)
		return 0;
	if (bytes[0] != 0x1f || bytes[1] != 0x8b) {
		compression_fault(message, "The header is not one of this format.");
		return -1;
	}

	/* The method, which is deflate. */
	if (length < 3)
		return 0;
	if (bytes[2] != 8) {
		compression_fault(message, "The header names a compression method that is not supported.");
		return -1;
	}

	/* The flags, of which the three high bits are not defined. */
	if (length < 4)
		return 0;
	flags = bytes[3];
	if ((flags & 0xe0U) != 0) {
		compression_fault(message, "The header has flags that are not supported.");
		return -1;
	}

	/* The time, the extra flags and the system. */
	if (length < COMPRESSION_HEADER_LENGTH)
		return 0;
	position = COMPRESSION_HEADER_LENGTH;

	/* The extra field: its length in two bytes, then its bytes. */
	if ((flags & 0x04U) != 0) {
		if (length < position + 2)
			return 0;
		extra = (size_t)bytes[position] + ((size_t)bytes[position + 1] << 8);
		if (length < position + 2 + extra)
			return 0;
		position += 2 + extra;
	}

	/* The name and the comment, each ending in a zero byte. */
	if ((flags & 0x08U) != 0) {
		while (position < length && bytes[position] != 0)
			position++;
		if (position >= length)
			return 0;
		position++;
	}
	if ((flags & 0x10U) != 0) {
		while (position < length && bytes[position] != 0)
			position++;
		if (position >= length)
			return 0;
		position++;
	}

	/* The check of the header: the low sixteen bits of the checksum of what came before it. */
	if ((flags & 0x02U) != 0) {
		if (length < position + 2)
			return 0;
		crc = crc32(0, bytes, (uInt)position);
		if ((unsigned)(crc & 0xffffU) != (unsigned)bytes[position] + ((unsigned)bytes[position + 1] << 8)) {
			compression_fault(message, "The checksum of the header does not match.");
			return -1;
		}
		position += 2;
	}

	/* Succeeded: the header is whole. */
	*header_length = position;
	return 1;
}

/* Puts the words of a fault in the data, a whole sentence, into message. */
static void
compression_fault(
	char *message,
	const char *sentence)
{
	snprintf(message, COMPRESSION_MESSAGE_LENGTH, "%s", sentence);
}

/* Tells what is wrong with data zlib refused, from zlib's result and the detail it names the fault with. */
static const char *
compression_zlib_sentence(
	int result,
	const char *detail)
{
	static const struct {
		const char *detail;
		const char *sentence;
	} faults[] = {
		{ "incorrect header check", "The header is not one of this format." },
		{ "unknown compression method", "The header names a compression method that is not supported." },
		{ "invalid window size", "The header names a window size that is not supported." },
		{ "preset dictionary not supported", "The data needs a preset dictionary, which is not supported." },
		{ "incorrect data check", "The checksum does not match the data." }
	};
	size_t index;
	int differs;

	/* A zlib that asks for the dictionary names no detail. */
	if (result == Z_NEED_DICT)
		return "The data needs a preset dictionary, which is not supported.";

	/* The faults of the header and of the checksum, by zlib's name of them. */
	for (index = 0; detail != NULL && index < sizeof(faults) / sizeof(faults[0]); index++) {
		differs = strcmp(detail, faults[index].detail);
		if (differs == 0)
			return faults[index].sentence;
	}

	/* Every other fault is in the deflate data itself. */
	return "The compressed data is damaged.";
}

/* Reads four bytes as a little endian number. */
static uint32_t
compression_read32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* The lowest byte first. */
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;
	return value;
}

/* Writes a number as four little endian bytes. */
static void
compression_write32(
	unsigned char *bytes,
	uint32_t value)
{
	/* The lowest byte first. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
	bytes[2] = (unsigned char)((value >> 16) & 0xffU);
	bytes[3] = (unsigned char)((value >> 24) & 0xffU);
}
