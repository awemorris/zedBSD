/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks deflate() and compress2(): the flush rules call by call, the bytes of
 * the header and the flush markers (RFC 1950, RFC 1951), output that does not
 * depend on how the input or the room is split, and streams that inflate()
 * reads back.
 */

#include <zlib/zlib.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The guard bytes after every output buffer. */
#define GUARD		32
#define GUARD_BYTE	0x5a

/* The room of a stream under test. */
#define ROOM		(4u * 1024 * 1024)

/* The kinds of data the streams are tried with. */
enum data_kind {
	DATA_EMPTY,
	DATA_ONE,
	DATA_65534,
	DATA_65535,
	DATA_65536,
	DATA_65537,
	DATA_ZEROS,
	DATA_RANDOM,
	DATA_TEXT,
	DATA_PERIODIC,
	DATA_MIXED,
	DATA_KINDS
};

/* A buffer of output that grows by what a stream delivers. */
struct output {
	unsigned char *bytes;
	size_t length;
	size_t capacity;
};

static unsigned long checks;
static unsigned long failures;
static uint64_t random_seed = 88172645463325252u;

static void check(int good, const char *name, const char *what);
static uint32_t next_random(void);
static void *allocate(size_t size);
static unsigned char *make_data(enum data_kind kind, size_t *length);
static void append(struct output *output, const unsigned char *bytes, size_t count);
static int call(z_streamp stream, int flush, const unsigned char *input, size_t length, size_t room, struct output *output);
static void open_stream(z_streamp stream, int level, int window_bits);
static int is_marker(const struct output *output);
static void check_table(void);
static void check_refused(void);
static void check_continued(void);
static void check_split_input(void);
static void check_full_flush(void);
static void check_headers(void);
static void check_round_trips(void);
static void compress_in_steps(const unsigned char *data, size_t length, int level, int window_bits, size_t step, struct output *output);
static void check_inflated(const struct output *stream_bytes, int window_bits, const unsigned char *data, size_t length, const char *name);
static int same_output(const struct output *first, const struct output *second);
static void check_silent(z_streamp stream, int flush, size_t room, int expected, const char *name);
static void fill_exactly(z_streamp stream, int level, int window_bits, int flush, const unsigned char *input, size_t length, size_t total, size_t first, struct output *output);
static void check_exact_room(void);
static void check_exact_room_stream(int level, int window_bits, int flush);
static void check_exact_room_work(void);
static void check_caller_loop(void);
static void run_caller_loop(const unsigned char *data, size_t length, int flush, size_t step, struct output *output);

int
main(void)
{
	check_table();
	check_refused();
	check_continued();
	check_split_input();
	check_full_flush();
	check_headers();
	check_round_trips();
	check_exact_room();
	check_exact_room_work();
	check_caller_loop();

	printf("deflate-check: %lu checks, %lu failures\n", checks, failures);
	if (failures != 0)
		return 1;

	return 0;
}

/* Counts a check and prints it when it fails. */
static void
check(
	int good,
	const char *name,
	const char *what)
{
	checks++;
	if (good)
		return;

	failures++;
	if (failures <= 40)
		printf("FAIL %s: %s\n", name, what);
}

/* A 64-bit xorshift. */
static uint32_t
next_random(void)
{
	random_seed ^= random_seed << 13;
	random_seed ^= random_seed >> 7;
	random_seed ^= random_seed << 17;

	return (uint32_t)(random_seed >> 32);
}

/* Allocates or stops. */
static void *
allocate(
	size_t size)
{
	void *memory;

	memory = malloc(size + 1);
	if (memory == NULL) {
		fprintf(stderr, "test setup failed: memory\n");
		exit(2);
	}

	return memory;
}

/* Makes data of one kind. */
static unsigned char *
make_data(
	enum data_kind kind,
	size_t *length)
{
	static const char *const words[] = { "the ", "window ", "of ", "a ", "stream ", "holds ", "bytes ", "and ", "matches ", "\n" };
	static const size_t periods[] = { 300, 259, 777, 1025, 4999, 258, 32768 };
	unsigned char *data;
	size_t filled;
	size_t at;
	size_t size;
	size_t period;
	const char *word;
	unsigned int number;

	size = 0;
	switch (kind) {
	case DATA_EMPTY:
		size = 0;
		break;
	case DATA_ONE:
		size = 1;
		break;
	case DATA_65534:
		size = 65534;
		break;
	case DATA_65535:
		size = 65535;
		break;
	case DATA_65536:
		size = 65536;
		break;
	case DATA_65537:
		size = 65537;
		break;
	case DATA_ZEROS:
		size = 200000;
		break;
	case DATA_RANDOM:
		size = 150000;
		break;
	case DATA_TEXT:
		size = 180000;
		break;
	case DATA_PERIODIC:
		size = 300000;
		break;
	case DATA_MIXED:
		size = 1024 * 1024;
		break;
	case DATA_KINDS:
		break;
	}
	data = allocate(size);
	*length = size;

	/* Zeros and random bytes. */
	for (at = 0; at < size; at++)
		data[at] = 0;
	if (kind == DATA_RANDOM || kind == DATA_ONE) {
		for (at = 0; at < size; at++)
			data[at] = (unsigned char)next_random();
	}

	/* Words, for the sizes around a stored block and for text. */
	if (kind == DATA_TEXT ||
	    kind == DATA_65534 ||
	    kind == DATA_65535 ||
	    kind == DATA_65536 ||
	    kind == DATA_65537) {
		at = 0;
		while (at < size) {
			number = next_random() % 10;
			for (word = words[number]; *word != '\0' && at < size; word++) {
				data[at] = (unsigned char)*word;
				at++;
			}
		}
	}

	/* Repetitions of random blocks of several periods, so that long matches abound. */
	if (kind == DATA_PERIODIC) {
		at = 0;
		number = 0;
		while (at < size) {
			/* One random block of the period, then seven repetitions of it. */
			period = periods[number % 7];
			for (filled = 0; filled < period && at < size; filled++) {
				data[at] = (unsigned char)next_random();
				at++;
			}
			for (filled = 0; filled < period * 7 && at < size; filled++) {
				data[at] = data[at - period];
				at++;
			}
			number++;
		}
	}

	/* A mixture of all of these. */
	if (kind == DATA_MIXED) {
		at = 0;
		while (at < size) {
			number = next_random() % 4;
			period = next_random() % 40000 + 1;
			for (; period > 0 && at < size; period--) {
				if (number == 0)
					data[at] = 0;
				else if (number == 1)
					data[at] = (unsigned char)next_random();
				else if (number == 2)
					data[at] = (unsigned char)words[next_random() % 10][0];
				else if (at >= 1000)
					data[at] = data[at - 1000];
				at++;
			}
		}
	}

	return data;
}

/* Appends to a growing output. */
static void
append(
	struct output *output,
	const unsigned char *bytes,
	size_t count)
{
	unsigned char *grown;
	size_t capacity;

	if (count == 0)
		return;
	if (output->length + count > output->capacity) {
		capacity = output->capacity * 2 + count + 4096;
		grown = realloc(output->bytes, capacity);
		if (grown == NULL) {
			fprintf(stderr, "test setup failed: memory\n");
			exit(2);
		}

		output->bytes = grown;
		output->capacity = capacity;
	}
	memcpy(output->bytes + output->length, bytes, count);
	output->length += count;
}

/*
 * One deflate() call with input and room of exactly the given sizes, and guard
 * bytes after the room.  What is produced is appended to output; the input
 * not taken is reported by the stream.
 */
static int
call(
	z_streamp stream,
	int flush,
	const unsigned char *input,
	size_t length,
	size_t room,
	struct output *output)
{
	unsigned char *in;
	unsigned char *out;
	size_t at;
	int result;
	int guard;

	in = allocate(length);
	if (length != 0)
		memcpy(in, input, length);
	out = allocate(room + GUARD);
	memset(out, GUARD_BYTE, room + GUARD);
	stream->next_in = in;
	stream->avail_in = (uInt)length;
	stream->next_out = out;
	stream->avail_out = (uInt)room;
	result = deflate(stream, flush);
	append(output, out, room - stream->avail_out);

	guard = 1;
	for (at = 0; at < GUARD; at++) {
		if (out[room + at] != GUARD_BYTE)
			guard = 0;
	}
	check(guard, "call", "guard bytes");

	stream->next_in = NULL;
	stream->next_out = NULL;
	free(in);
	free(out);

	return result;
}

/* Sets a stream up, or stops. */
static void
open_stream(
	z_streamp stream,
	int level,
	int window_bits)
{
	int result;

	memset(stream, 0, sizeof(*stream));
	result = deflateInit2(stream, level, Z_DEFLATED, window_bits, 8, Z_DEFAULT_STRATEGY);
	if (result != Z_OK) {
		fprintf(stderr, "test setup failed: deflateInit2 %d\n", result);
		exit(2);
	}
}

/* Tells whether the output ends with the empty stored block of a flush. */
static int
is_marker(
	const struct output *output)
{
	int differs;

	if (output->length < 4)
		return 0;
	/* The empty stored block ends with these four bytes. */
	differs = memcmp(output->bytes + output->length - 4, "\x00\x00\xff\xff", 4);
	if (differs != 0)
		return 0;

	/* Succeeded: the output ends in a flush marker. */
	return 1;
}

/* The table of the flush rules, row by row, with the bytes. */
static void
check_table(void)
{
	static const int others[] = { Z_SYNC_FLUSH, Z_PARTIAL_FLUSH, Z_BLOCK, Z_TREES, Z_NO_FLUSH };
	static const int not_finish[] = { Z_NO_FLUSH, Z_PARTIAL_FLUSH, Z_SYNC_FLUSH, Z_FULL_FLUSH, Z_BLOCK, Z_TREES };
	static const unsigned char marker[5] = { 0x00, 0x00, 0x00, 0xff, 0xff };
	static const unsigned char empty_stream[8] = { 0x78, 0x9c, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01 };
	z_stream stream;
	z_stream other;
	struct output out;
	struct output second;
	const unsigned char *text;
	size_t before;
	size_t at;
	int result;

	text = (const unsigned char *)"abcabcabcabcabc";

	/* zlib, at the start, no flush and no input: the header. */
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_NO_FLUSH, NULL, 0, 100, &out);
	check(result == Z_OK && out.length == 2 && out.bytes[0] == 0x78 && out.bytes[1] == 0x9c, "table", "header alone");
	deflateEnd(&stream);
	free(out.bytes);

	/* raw, at the start: nothing to do. */
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, -15);
	result = call(&stream, Z_NO_FLUSH, NULL, 0, 100, &out);
	check(result == Z_BUF_ERROR && out.length == 0, "table", "raw nothing");
	deflateEnd(&stream);
	free(out.bytes);

	/* At the start, a sync flush with no input: the marker. */
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, -15);
	result = call(&stream, Z_SYNC_FLUSH, NULL, 0, 100, &out);
	check(result == Z_OK && out.length == 5 && memcmp(out.bytes, marker, 5) == 0, "table", "first marker raw");
	deflateEnd(&stream);
	free(out.bytes);

	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_SYNC_FLUSH, NULL, 0, 100, &out);
	check(result == Z_OK && out.length == 7 && out.bytes[0] == 0x78 && memcmp(out.bytes + 2, marker, 5) == 0, "table", "first marker zlib");

	/* After a sync flush, weaker or equal flushes with no input do nothing. */
	for (at = 0; at < sizeof(others) / sizeof(others[0]); at++) {
		before = out.length;
		result = call(&stream, others[at], NULL, 0, 100, &out);
		check(result == Z_BUF_ERROR && out.length == before, "table", "repeated sync");
	}

	/* A full flush after it writes one more marker; then nothing again. */
	before = out.length;
	result = call(&stream, Z_FULL_FLUSH, NULL, 0, 100, &out);
	check(result == Z_OK && out.length == before + 5 && memcmp(out.bytes + before, marker, 5) == 0, "table", "full after sync");
	before = out.length;
	result = call(&stream, Z_SYNC_FLUSH, NULL, 0, 100, &out);
	check(result == Z_BUF_ERROR && out.length == before, "table", "sync after full");
	result = call(&stream, Z_FULL_FLUSH, NULL, 0, 100, &out);
	check(result == Z_BUF_ERROR && out.length == before, "table", "full after full");

	/* After a sync flush, new input makes a new block and marker. */
	result = call(&stream, Z_SYNC_FLUSH, text, 15, 100, &out);
	check(result == Z_OK && out.length > before + 5 && is_marker(&out), "table", "sync with input");
	deflateEnd(&stream);
	free(out.bytes);

	/* A sync flush cut short by the room continues with the same flush. */
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_SYNC_FLUSH, text, 15, 100, &out);
	memset(&second, 0, sizeof(second));
	open_stream(&other, 6, 15);
	result = call(&other, Z_SYNC_FLUSH, text, 15, 3, &second);
	check(result == Z_OK && second.length == 3, "table", "cut sync");
	result = call(&other, Z_SYNC_FLUSH, NULL, 0, 100, &second);
	check(result == Z_OK && second.length == out.length && memcmp(second.bytes, out.bytes, out.length) == 0, "table", "cut sync continued");
	result = call(&other, Z_SYNC_FLUSH, NULL, 0, 100, &second);
	check(result == Z_BUF_ERROR, "table", "cut sync done");
	deflateEnd(&other);
	free(second.bytes);

	/* Cut short, then a full flush: the rest and the full marker. */
	result = call(&stream, Z_FULL_FLUSH, NULL, 0, 100, &out);
	memset(&second, 0, sizeof(second));
	open_stream(&other, 6, 15);
	result = call(&other, Z_SYNC_FLUSH, text, 15, 3, &second);
	result = call(&other, Z_FULL_FLUSH, NULL, 0, 100, &second);
	check(result == Z_OK && second.length == out.length && memcmp(second.bytes, out.bytes, out.length) == 0, "table", "cut sync then full");
	deflateEnd(&other);
	deflateEnd(&stream);
	free(second.bytes);
	free(out.bytes);

	/* The end of an empty stream, with room and without. */
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_FINISH, NULL, 0, 100, &out);
	check(result == Z_STREAM_END && out.length == 8 && memcmp(out.bytes, empty_stream, 8) == 0, "table", "empty stream");
	result = call(&stream, Z_FINISH, NULL, 0, 100, &out);
	check(result == Z_STREAM_END && out.length == 8, "table", "finish again");
	result = call(&stream, Z_FINISH, NULL, 0, 0, &out);
	check(result == Z_BUF_ERROR, "table", "finish again no room");
	result = call(&stream, Z_FINISH, text, 3, 100, &out);
	check(result == Z_BUF_ERROR && out.length == 8, "table", "input after end");
	for (at = 0; at < sizeof(not_finish) / sizeof(not_finish[0]); at++) {
		result = call(&stream, not_finish[at], NULL, 0, 100, &out);
		check(result == Z_STREAM_ERROR, "table", "flush after end");
		result = call(&stream, not_finish[at], NULL, 0, 0, &out);
		check(result == Z_STREAM_ERROR, "table", "flush after end no room");
	}
	deflateEnd(&stream);
	free(out.bytes);

	/* An end written but not yet all delivered. */
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_FINISH, NULL, 0, 3, &out);
	check(result == Z_OK && out.length == 3, "table", "end cut");
	result = call(&stream, Z_FINISH, text, 3, 100, &out);
	check(result == Z_BUF_ERROR && out.length == 3, "table", "input while delivering");
	result = call(&stream, Z_SYNC_FLUSH, NULL, 0, 100, &out);
	check(result == Z_STREAM_ERROR && out.length == 3, "table", "flush while delivering");
	result = call(&stream, Z_FINISH, NULL, 0, 100, &out);
	check(result == Z_STREAM_END && out.length == 8 && memcmp(out.bytes, empty_stream, 8) == 0, "table", "end delivered");
	deflateEnd(&stream);
	free(out.bytes);

	/* Without room every other call asks for it. */
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_FINISH, text, 15, 0, &out);
	check(result == Z_BUF_ERROR && out.length == 0, "table", "no room at all");
	result = call(&stream, Z_FINISH, text, 15, 100, &out);
	check(result == Z_STREAM_END, "table", "room later");
	check_inflated(&out, 15, text, 15, "table");
	deflateEnd(&stream);
	free(out.bytes);
}

/* The refused calls change nothing: the stream goes on afterwards. */
static void
check_refused(void)
{
	z_stream stream;
	unsigned char buffer[200];
	unsigned char text[4] = { 'a', 'b', 'c', 'd' };
	struct output out;
	int result;

	open_stream(&stream, 6, 15);
	check(deflate(NULL, Z_NO_FLUSH) == Z_STREAM_ERROR, "refused", "NULL stream");

	stream.next_in = text;
	stream.avail_in = 4;
	stream.next_out = buffer;
	stream.avail_out = sizeof(buffer);
	check(deflate(&stream, -1) == Z_STREAM_ERROR, "refused", "flush -1");
	check(deflate(&stream, 7) == Z_STREAM_ERROR, "refused", "flush 7");
	stream.next_out = NULL;
	check(deflate(&stream, Z_FINISH) == Z_STREAM_ERROR, "refused", "NULL output");
	stream.next_out = buffer;
	stream.next_in = NULL;
	check(deflate(&stream, Z_FINISH) == Z_STREAM_ERROR, "refused", "NULL input");
	check(stream.avail_in == 4 && stream.total_in == 0 && stream.total_out == 0, "refused", "unchanged");

	/* Then the whole stream. */
	stream.next_in = text;
	result = deflate(&stream, Z_FINISH);
	check(result == Z_STREAM_END, "refused", "then finishes");
	memset(&out, 0, sizeof(out));
	append(&out, buffer, stream.total_out);
	check_inflated(&out, 15, text, 4, "refused");
	free(out.bytes);
	deflateEnd(&stream);

	/* A stream that is not set up. */
	check(deflate(&stream, Z_FINISH) == Z_STREAM_ERROR, "refused", "after end");
}

/* The output of a sync, full and finish flush does not depend on the room. */
static void
check_continued(void)
{
	static const int flushes[] = { Z_SYNC_FLUSH, Z_FULL_FLUSH, Z_FINISH };
	z_stream stream;
	struct output whole;
	struct output pieces;
	unsigned char *data;
	size_t length;
	size_t room;
	size_t at;
	unsigned int step;
	int result;
	const unsigned char *input;
	size_t left;

	data = make_data(DATA_TEXT, &length);
	length = 100 * 1024;
	for (at = 0; at < sizeof(flushes) / sizeof(flushes[0]); at++) {
		/* One call with all the room. */
		memset(&whole, 0, sizeof(whole));
		open_stream(&stream, 6, 15);
		result = call(&stream, flushes[at], data, length, ROOM, &whole);
		check(result == Z_OK || result == Z_STREAM_END, "continued", "whole");
		deflateEnd(&stream);

		/* Rooms of 1 to 20 bytes, repeating the same flush while output waits. */
		for (step = 1; step <= 20; step++) {
			memset(&pieces, 0, sizeof(pieces));
			open_stream(&stream, 6, 15);
			input = data;
			left = length;
			for (;;) {
				room = step;
				result = call(&stream, flushes[at], input, left, room, &pieces);
				input += left - stream.avail_in;
				left = stream.avail_in;
				if (result == Z_STREAM_END || result == Z_BUF_ERROR || result == Z_STREAM_ERROR)
					break;
				/* A flush is complete when room is left over. */
				if (flushes[at] != Z_FINISH && stream.avail_out != 0)
					break;
			}
			check(pieces.length == whole.length && memcmp(pieces.bytes, whole.bytes, whole.length) == 0, "continued", "same output");
			deflateEnd(&stream);
			free(pieces.bytes);
		}
		free(whole.bytes);
	}
	free(data);
}

/* Compresses data given in pieces of one size (0 for random ones), then finishes. */
static void
compress_in_steps(
	const unsigned char *data,
	size_t length,
	int level,
	int window_bits,
	size_t step,
	struct output *output)
{
	z_stream stream;
	unsigned char *room;
	size_t given;
	size_t piece;
	int result;

	memset(output, 0, sizeof(*output));
	open_stream(&stream, level, window_bits);
	room = allocate(ROOM);
	given = 0;
	while (given < length) {
		piece = step;
		if (step == 0)
			piece = next_random() % 5000 + 1;
		if (piece > length - given)
			piece = length - given;
		stream.next_in = data + given;
		stream.avail_in = (uInt)piece;
		stream.next_out = room;
		stream.avail_out = ROOM;
		result = deflate(&stream, Z_NO_FLUSH);
		check(result == Z_OK && stream.avail_in == 0, "steps", "takes all");
		append(output, room, ROOM - stream.avail_out);
		given += piece;
	}

	stream.next_in = NULL;
	stream.avail_in = 0;
	do {
		stream.next_out = room;
		stream.avail_out = ROOM;
		result = deflate(&stream, Z_FINISH);
		append(output, room, ROOM - stream.avail_out);
	} while (result == Z_OK);
	check(result == Z_STREAM_END, "steps", "end");
	deflateEnd(&stream);
	free(room);
}

/* The output does not depend on how the input was cut. */
static void
check_split_input(void)
{
	static const size_t steps[] = { 1, 2, 3, 257, 258, 259, 260, 261, 4095, 32768, 0 };
	static const int levels[] = { 0, 1, 6, 9 };
	static const enum data_kind kinds[] = { DATA_PERIODIC, DATA_MIXED, DATA_TEXT, DATA_ZEROS };
	struct output whole;
	struct output pieces;
	unsigned char *data;
	size_t length;
	size_t at;
	size_t level_at;
	size_t kind_at;
	char name[64];

	for (kind_at = 0; kind_at < sizeof(kinds) / sizeof(kinds[0]); kind_at++) {
		data = make_data(kinds[kind_at], &length);
		if (length > 300000)
			length = 300000;
		for (level_at = 0; level_at < sizeof(levels) / sizeof(levels[0]); level_at++) {
			compress_in_steps(data, length, levels[level_at], 15, length, &whole);
			for (at = 0; at < sizeof(steps) / sizeof(steps[0]); at++) {
				compress_in_steps(data, length, levels[level_at], 15, steps[at], &pieces);
				snprintf(name, sizeof(name), "split kind %u level %d step %u", (unsigned int)kind_at, levels[level_at], (unsigned int)steps[at]);
				check(pieces.length == whole.length && memcmp(pieces.bytes, whole.bytes, whole.length) == 0, name, "differs");
				free(pieces.bytes);
			}
			check_inflated(&whole, 15, data, length, "split");
			free(whole.bytes);
		}
		free(data);
	}
}

/* What follows a full flush can be read on its own. */
static void
check_full_flush(void)
{
	z_stream stream;
	z_stream reader;
	struct output out;
	unsigned char *data;
	unsigned char *result_bytes;
	size_t length;
	size_t marker_at;
	int result;

	data = make_data(DATA_TEXT, &length);
	length = 30000;
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 9, 15);
	result = call(&stream, Z_FULL_FLUSH, data, length, ROOM, &out);
	check(result == Z_OK && is_marker(&out), "full", "flush");
	marker_at = out.length;

	/* The same data again, which would match the first part if it were remembered. */
	result = call(&stream, Z_FINISH, data, length, ROOM, &out);
	check(result == Z_STREAM_END, "full", "finish");
	deflateEnd(&stream);

	result_bytes = allocate(length + 1);
	memset(&reader, 0, sizeof(reader));
	result = inflateInit2(&reader, -15);
	reader.next_in = out.bytes + marker_at;
	reader.avail_in = (uInt)(out.length - marker_at);
	reader.next_out = result_bytes;
	reader.avail_out = (uInt)(length + 1);
	result = inflate(&reader, Z_FINISH);
	check(result == Z_STREAM_END && reader.total_out == length && memcmp(result_bytes, data, length) == 0, "full", "reads from the marker");
	inflateEnd(&reader);
	free(result_bytes);
	free(out.bytes);
	free(data);
}

/* The two bytes of the header at every level. */
static void
check_headers(void)
{
	static const unsigned char second[11] = { 0x9c, 0x01, 0x01, 0x5e, 0x5e, 0x5e, 0x5e, 0x9c, 0xda, 0xda, 0xda };
	unsigned char out[100];
	uLongf length;
	int level;
	int result;

	for (level = -1; level <= 9; level++) {
		length = sizeof(out);
		result = compress2(out, &length, (const Bytef *)"x", 1, level);
		check(result == Z_OK && out[0] == 0x78 && out[1] == second[level + 1], "header", "bytes");
	}
}

/* Inflates a stream and compares. */
static void
check_inflated(
	const struct output *stream_bytes,
	int window_bits,
	const unsigned char *data,
	size_t length,
	const char *name)
{
	z_stream stream;
	unsigned char *out;
	int result;

	out = allocate(length + 1);
	memset(&stream, 0, sizeof(stream));
	result = inflateInit2(&stream, window_bits);
	stream.next_in = stream_bytes->bytes;
	stream.avail_in = (uInt)stream_bytes->length;
	stream.next_out = out;
	stream.avail_out = (uInt)(length + 1);
	result = inflate(&stream, Z_FINISH);
	check(result == Z_STREAM_END && stream.total_in == stream_bytes->length, name, "inflates to the end");
	check(stream.total_out == length && memcmp(out, data, length) == 0, name, "inflates to the data");
	inflateEnd(&stream);
	free(out);
}

/* Every level, kind of data and wrapper comes back; compress2 stays within its bound. */
static void
check_round_trips(void)
{
	struct output out;
	unsigned char *data;
	unsigned char *compressed;
	size_t length;
	uLongf compressed_length;
	uLongf short_length;
	uLong bound;
	int level;
	int window_bits;
	int kind;
	int result;
	char name[64];

	for (kind = DATA_EMPTY; kind < DATA_KINDS; kind++) {
		data = make_data((enum data_kind)kind, &length);
		for (level = 0; level <= 9; level++) {
			snprintf(name, sizeof(name), "round kind %d level %d", kind, level);
			for (window_bits = 15; window_bits >= -15; window_bits -= 30) {
				compress_in_steps(data, length, level, window_bits, length, &out);
				check_inflated(&out, window_bits, data, length, name);
				free(out.bytes);
			}

			bound = compressBound(length);
			compressed = allocate(bound);
			compressed_length = bound;
			result = compress2(compressed, &compressed_length, data, length, level);
			check(result == Z_OK && compressed_length <= bound, name, "compress2 within the bound");
			if (compressed_length > 1) {
				short_length = compressed_length - 1;
				result = compress2(compressed, &short_length, data, length, level);
				check(result == Z_BUF_ERROR, name, "compress2 without room");
			}
			free(compressed);
		}
		free(data);
	}
}

/* Tells whether two outputs hold the same bytes. */
static int
same_output(
	const struct output *first,
	const struct output *second)
{
	int differs;

	if (first->length != second->length)
		return 0;
	if (first->length == 0)
		return 1;

	/* The lengths agree, so the bytes decide. */
	differs = memcmp(first->bytes, second->bytes, first->length);
	if (differs != 0)
		return 0;

	/* Succeeded: the outputs are the same. */
	return 1;
}

/*
 * A call with no input that must write nothing: the room of at most 64 bytes
 * stays as it was given, and the call reports the expected result.
 */
static void
check_silent(
	z_streamp stream,
	int flush,
	size_t room,
	int expected,
	const char *name)
{
	unsigned char out[64];
	uLong total;
	size_t at;
	int result;
	int untouched;

	/* The call, into a buffer that shows any write. */
	memset(out, GUARD_BYTE, sizeof(out));
	total = stream->total_out;
	stream->next_in = NULL;
	stream->avail_in = 0;
	stream->next_out = out;
	stream->avail_out = (uInt)room;
	result = deflate(stream, flush);

	/* The result, and no output of any kind. */
	check(result == expected, name, "result");
	check(stream->next_out == out && stream->avail_out == (uInt)room && stream->total_out == total, name, "no output counted");
	untouched = 1;
	for (at = 0; at < sizeof(out); at++) {
		if (out[at] != GUARD_BYTE)
			untouched = 0;
	}
	check(untouched, name, "nothing written");
	stream->next_out = NULL;
}

/*
 * Sets a stream up and flushes the input into room that it uses up exactly:
 * total bytes, in one call when first is 0, or else in a call with first bytes
 * of room and one with the rest.
 */
static void
fill_exactly(
	z_streamp stream,
	int level,
	int window_bits,
	int flush,
	const unsigned char *input,
	size_t length,
	size_t total,
	size_t first,
	struct output *output)
{
	size_t taken;
	int result;

	/* A new stream for this flush. */
	open_stream(stream, level, window_bits);

	/* All in one call. */
	if (first == 0) {
		result = call(stream, flush, input, length, total, output);
		check(result == Z_OK && stream->avail_out == 0, "exact", "filled");
		return;
	}

	/* A call cut short, then one with room for just the rest; input not taken is given again. */
	result = call(stream, flush, input, length, first, output);
	check(result == Z_OK && stream->avail_out == 0, "exact", "cut");
	taken = length - stream->avail_in;
	result = call(stream, flush, input + taken, length - taken, total - first, output);
	check(result == Z_OK && stream->avail_out == 0, "exact", "rest");
}

/* A flush that uses the room up exactly, over wrappers, levels and flushes. */
static void
check_exact_room(void)
{
	static const int levels[] = { 0, 1, 6, 9 };
	static const int flushes[] = { Z_SYNC_FLUSH, Z_FULL_FLUSH };
	size_t level_at;
	size_t flush_at;
	int window_bits;

	/* The zlib wrapper and raw, at each level and with each flush. */
	for (window_bits = 15; window_bits >= -15; window_bits -= 30) {
		for (level_at = 0; level_at < sizeof(levels) / sizeof(levels[0]); level_at++) {
			for (flush_at = 0; flush_at < sizeof(flushes) / sizeof(flushes[0]); flush_at++)
				check_exact_room_stream(levels[level_at], window_bits, flushes[flush_at]);
		}
	}
}

/*
 * One stream whose flush fills the room exactly: the next call succeeds and
 * writes nothing, the one after it cannot be served, and the stream then ends
 * with the same bytes as one that was never asked.
 */
static void
check_exact_room_stream(
	int level,
	int window_bits,
	int flush)
{
	static const int after_sync[] = { Z_SYNC_FLUSH, Z_PARTIAL_FLUSH, Z_BLOCK, Z_TREES, Z_NO_FLUSH };
	static const int after_full[] = { Z_SYNC_FLUSH, Z_FULL_FLUSH, Z_NO_FLUSH };
	const unsigned char *text;
	const unsigned char *more;
	z_stream stream;
	struct output reference;
	struct output out;
	const int *asked;
	size_t asked_count;
	size_t asked_at;
	size_t firsts[3];
	size_t first_at;
	size_t filled;
	int between;
	int result;
	int same;
	char name[64];

	/* The input flushed, the input that follows it, and the name of this case. */
	text = (const unsigned char *)"abcabcabcabcabc";
	more = (const unsigned char *)"xyzxyzabcabcxyz";
	snprintf(name, sizeof(name), "exact level %d window %d flush %d", level, window_bits, flush);

	/* The stream with room to spare, which gives the length of the flush. */
	memset(&reference, 0, sizeof(reference));
	open_stream(&stream, level, window_bits);
	result = call(&stream, flush, text, 15, 1000, &reference);
	check(result == Z_OK && is_marker(&reference), name, "reference flush");
	filled = reference.length;
	result = call(&stream, Z_FINISH, more, 15, 1000, &reference);
	check(result == Z_STREAM_END, name, "reference end");
	deflateEnd(&stream);

	/*
	 * The room filled in one call and in two, then asked at once, after a call
	 * without room, and after a refused call.
	 */
	firsts[0] = 0;
	firsts[1] = 1;
	firsts[2] = filled - 1;
	for (first_at = 0; first_at < 3; first_at++) {
		for (between = 0; between < 3; between++) {
			memset(&out, 0, sizeof(out));
			fill_exactly(&stream, level, window_bits, flush, text, 15, filled, firsts[first_at], &out);
			if (between == 1)
				check_silent(&stream, flush, 0, Z_BUF_ERROR, name);
			else if (between == 2)
				check_silent(&stream, 7, 64, Z_STREAM_ERROR, name);
			check_silent(&stream, flush, 64, Z_OK, name);
			check_silent(&stream, flush, 64, Z_BUF_ERROR, name);

			/* The rest of the stream is not changed by the extra calls. */
			result = call(&stream, Z_FINISH, more, 15, 1000, &out);
			same = same_output(&out, &reference);
			check(result == Z_STREAM_END && same, name, "same stream");
			deflateEnd(&stream);
			free(out.bytes);
		}
	}

	/* Every flush no stronger than the one written may ask. */
	asked = after_sync;
	asked_count = sizeof(after_sync) / sizeof(after_sync[0]);
	if (flush == Z_FULL_FLUSH) {
		asked = after_full;
		asked_count = sizeof(after_full) / sizeof(after_full[0]);
	}
	for (asked_at = 0; asked_at < asked_count; asked_at++) {
		memset(&out, 0, sizeof(out));
		fill_exactly(&stream, level, window_bits, flush, text, 15, filled, 0, &out);
		check_silent(&stream, asked[asked_at], 64, Z_OK, name);
		check_silent(&stream, asked[asked_at], 64, Z_BUF_ERROR, name);
		deflateEnd(&stream);
		free(out.bytes);
	}
	free(reference.bytes);
}

/*
 * The rows where the call after a filled room has work to do, and the rows
 * where the room is filled by the header alone or by a block with no flush.
 */
static void
check_exact_room_work(void)
{
	static const unsigned char full_marker[5] = { 0x00, 0x00, 0x00, 0xff, 0xff };
	const unsigned char *text;
	const unsigned char *more;
	z_stream stream;
	struct output reference;
	struct output out;
	unsigned char *data;
	size_t length;
	size_t filled;
	int result;
	int differs;
	int same;

	/* The input flushed, and the input that follows it. */
	text = (const unsigned char *)"abcabcabcabcabc";
	more = (const unsigned char *)"xyzxyzabcabcxyz";

	/* A full flush after a filled sync flush writes its marker; the record of the room is gone. */
	memset(&reference, 0, sizeof(reference));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_SYNC_FLUSH, text, 15, 1000, &reference);
	check(result == Z_OK && is_marker(&reference), "filled then full", "reference");
	filled = reference.length;
	deflateEnd(&stream);
	memset(&out, 0, sizeof(out));
	fill_exactly(&stream, 6, 15, Z_SYNC_FLUSH, text, 15, filled, 0, &out);
	result = call(&stream, Z_FULL_FLUSH, NULL, 0, 100, &out);
	check(result == Z_OK && out.length == filled + 5, "filled then full", "marker length");
	differs = 1;
	if (out.length == filled + 5)
		differs = memcmp(out.bytes + filled, full_marker, 5);
	check(differs == 0, "filled then full", "marker bytes");
	check_silent(&stream, Z_FULL_FLUSH, 64, Z_BUF_ERROR, "filled then full");
	deflateEnd(&stream);
	free(out.bytes);

	/* New input after a filled sync flush makes a new block and marker. */
	reference.length = 0;
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_SYNC_FLUSH, text, 15, 1000, &reference);
	check(result == Z_OK && reference.length == filled, "filled then input", "reference flush");
	result = call(&stream, Z_SYNC_FLUSH, more, 15, 1000, &reference);
	check(result == Z_OK && is_marker(&reference) && reference.length > filled, "filled then input", "reference input");
	deflateEnd(&stream);
	memset(&out, 0, sizeof(out));
	fill_exactly(&stream, 6, 15, Z_SYNC_FLUSH, text, 15, filled, 0, &out);
	result = call(&stream, Z_SYNC_FLUSH, more, 15, 1000, &out);
	same = same_output(&out, &reference);
	check(result == Z_OK && same && is_marker(&out), "filled then input", "block and marker");
	check_silent(&stream, Z_SYNC_FLUSH, 64, Z_BUF_ERROR, "filled then input");
	deflateEnd(&stream);
	free(out.bytes);
	free(reference.bytes);

	/* The header alone fills two bytes of room. */
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_NO_FLUSH, NULL, 0, 2, &out);
	check(result == Z_OK && out.length == 2 && out.bytes[0] == 0x78 && out.bytes[1] == 0x9c, "header filled", "header");
	check_silent(&stream, Z_NO_FLUSH, 64, Z_OK, "header filled");
	check_silent(&stream, Z_NO_FLUSH, 64, Z_BUF_ERROR, "header filled");
	deflateEnd(&stream);
	free(out.bytes);

	/* With no flush, a block of 16384 literals of random bytes fills the room. */
	data = make_data(DATA_RANDOM, &length);
	length = 20000;
	memset(&reference, 0, sizeof(reference));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_NO_FLUSH, data, length, ROOM, &reference);
	check(result == Z_OK && stream.avail_in == 0 && reference.length > 16384, "block filled", "a block is written");
	filled = reference.length;
	deflateEnd(&stream);
	memset(&out, 0, sizeof(out));
	open_stream(&stream, 6, 15);
	result = call(&stream, Z_NO_FLUSH, data, length, filled, &out);
	same = same_output(&out, &reference);
	check(result == Z_OK && stream.avail_out == 0 && stream.avail_in == 0 && same, "block filled", "filled");
	check_silent(&stream, Z_NO_FLUSH, 64, Z_OK, "block filled");
	check_silent(&stream, Z_NO_FLUSH, 64, Z_BUF_ERROR, "block filled");
	deflateEnd(&stream);
	free(out.bytes);
	free(reference.bytes);
	free(data);
}

/*
 * The usual caller: it calls again with more room, and the same flush, while
 * the room comes back used up.  Every return in that loop is Z_OK (the last
 * one of Z_FINISH is Z_STREAM_END), and the bytes do not depend on the room.
 */
static void
check_caller_loop(void)
{
	static const int flushes[] = { Z_NO_FLUSH, Z_SYNC_FLUSH, Z_FULL_FLUSH, Z_FINISH };
	struct output whole;
	struct output pieces;
	unsigned char *data;
	size_t length;
	size_t at;
	size_t step;
	size_t divisor;
	int same;

	/* Random bytes, so that blocks are written even with no flush. */
	data = make_data(DATA_RANDOM, &length);
	length = 40000;

	/* Each flush the loop is used with. */
	for (at = 0; at < sizeof(flushes) / sizeof(flushes[0]); at++) {
		/* With all the room. */
		run_caller_loop(data, length, flushes[at], ROOM, &whole);

		/* Rooms of 1 to 64 bytes. */
		for (step = 1; step <= 64; step++) {
			run_caller_loop(data, length, flushes[at], step, &pieces);
			same = same_output(&pieces, &whole);
			check(same, "caller loop", "same output");
			free(pieces.bytes);
		}

		/* Rooms that divide the whole length, so that the last one is filled exactly. */
		for (divisor = 1; divisor <= whole.length; divisor++) {
			if (whole.length % divisor != 0 || divisor <= 64)
				continue;
			run_caller_loop(data, length, flushes[at], divisor, &pieces);
			same = same_output(&pieces, &whole);
			check(same, "caller loop", "same output of a divisor");
			free(pieces.bytes);
		}
		free(whole.bytes);
	}
	free(data);
}

/* Runs one stream the way the usual caller does, with rooms of one size. */
static void
run_caller_loop(
	const unsigned char *data,
	size_t length,
	int flush,
	size_t step,
	struct output *output)
{
	z_stream stream;
	unsigned char *out;
	size_t at;
	int result;
	int expected;
	int guard;
	int good;

	/* A new stream over the whole input, which it takes as it has room. */
	memset(output, 0, sizeof(*output));
	open_stream(&stream, 6, 15);
	stream.next_in = data;
	stream.avail_in = (uInt)length;
	guard = 1;
	good = 1;

	/* Call after call until the loop of the usual caller ends. */
	for (;;) {
		/* A room of exactly the step, with guard bytes after it. */
		out = allocate(step + GUARD);
		memset(out + step, GUARD_BYTE, GUARD);
		stream.next_out = out;
		stream.avail_out = (uInt)step;
		result = deflate(&stream, flush);
		append(output, out, step - stream.avail_out);
		for (at = 0; at < GUARD; at++) {
			if (out[step + at] != GUARD_BYTE)
				guard = 0;
		}
		free(out);

		/* The loop ends with the stream, or with room left over. */
		if (result == Z_STREAM_END)
			break;
		if (result != Z_OK) {
			good = 0;
			break;
		}
		if (stream.avail_out != 0)
			break;
	}

	/* Only Z_FINISH ends the stream. */
	expected = Z_OK;
	if (flush == Z_FINISH)
		expected = Z_STREAM_END;
	check(good && result == expected, "caller loop", "results");
	check(guard, "caller loop", "guard bytes");
	stream.next_out = NULL;
	deflateEnd(&stream);
}
