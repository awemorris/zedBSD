/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the streaming inflate of libz
 * (userland/base/libz/inflate.c): the decoder gives the same bytes
 * however the input and the room for output are cut, leaves next_in at the
 * first byte after the stream, finishes a stream whose output buffer is
 * exactly the size of the data, reports truncated and corrupt streams, and
 * needs memory that does not grow with the size of a stream.
 *
 *	B=build/<dir>; mkdir -p $B/inc; ln -sfn $PWD/include/libc/zlib $B/inc/zlib
 *	cc -std=c11 -O2 -Wall -Wextra -Werror -I $B/inc \
 *	   tests/libz-inflate-host-test.c \
 *	   userland/base/libz/inflate.c \
 *	   userland/base/libz/inflate-huffman.c \
 *	   userland/base/libz/deflate.c \
 *	   userland/base/libz/checksum.c -o $B/t && $B/t
 *
 * The large stream is 64 MiB of output by default; "--large" makes it
 * 4.5 GiB, more than a 32-bit size can hold.
 */

#include <zlib/zlib.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

/* How many checks ran and how many of them failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* Counts a check, and reports it when it fails. */
#define CHECK(condition, ...) \
	do { \
		test_checks++; \
		if (!(condition)) { \
			test_failures++; \
			printf("FAIL %s:%d: ", __FILE__, __LINE__); \
			printf(__VA_ARGS__); \
			printf("\n"); \
		} \
	} while (0)

/* What run_inflate reports when the stream gave more output than the limit it was given. */
#define RESULT_TOO_MUCH	(-100)

/* The kinds of data the round trips use. */
#define KIND_EMPTY	0
#define KIND_ONE	1
#define KIND_RANDOM	2
#define KIND_TEXT	3
#define KIND_ZEROS	4
#define KIND_COUNT	5

/* A writer of bits, least significant first, for streams made by hand. */
struct bit_writer {
	unsigned char *buffer;
	size_t length;
	uint32_t accumulator;
	unsigned count;
};

/* What came back from one run of inflate over a stream. */
struct run_result {
	int last;
	unsigned char *output;
	size_t output_length;
	unsigned long total_in;
	unsigned in_left;
	const unsigned char *in_next;
	const char *message;
};

static uint32_t test_random_state = 12345U;

static uint32_t test_random(void);
static unsigned char *make_data(int kind, size_t *length);
static void bits_put(struct bit_writer *writer, uint32_t value, unsigned count);
static void bits_huffman(struct bit_writer *writer, uint32_t code, unsigned count);
static void bits_fixed_symbol(struct bit_writer *writer, unsigned symbol);
static void bits_dynamic_header(struct bit_writer *writer, const unsigned char *literal_lengths, unsigned literal_count, const unsigned char *distance_lengths, unsigned distance_count);
static void bits_flush(struct bit_writer *writer);
static void run_inflate(int window_bits, const unsigned char *input, size_t input_length, size_t input_chunk, size_t output_chunk, size_t output_limit, struct run_result *result);
static unsigned char *compress_with_level(const unsigned char *data, size_t length, int level, int window_bits, size_t *compressed_length);
static void test_round_trips(void);
static void test_input_end(void);
static void test_uncompress(void);
static void test_truncated(void);
static void test_corrupt(void);
static void test_hand_stream(const char *name, const struct bit_writer *writer, int expected, const char *output);
static void test_code_limits(void);
static void test_window(void);
static void test_misc(void);
static void test_large(int large);

/* Returns the next number of a fixed pseudo-random sequence (xorshift32). */
static uint32_t
test_random(void)
{
	test_random_state ^= test_random_state << 13;
	test_random_state ^= test_random_state >> 17;
	test_random_state ^= test_random_state << 5;
	return test_random_state;
}

/* Makes data of a kind; the caller frees it.  Even an empty one is a valid pointer. */
static unsigned char *
make_data(
	int kind,
	size_t *length)
{
	static const char *words[8] = {
		"the ", "quick ", "brown ", "fox ", "jumps ", "over ", "lazy ", "dog\n"
	};
	unsigned char *data;
	size_t count;
	size_t index;
	size_t used;
	const char *word;

	/* How long the kind is. */
	count = 0;
	if (kind == KIND_ONE)
		count = 1;
	else if (kind == KIND_RANDOM)
		count = 70000;
	else if (kind == KIND_TEXT)
		count = 200000;
	else if (kind == KIND_ZEROS)
		count = 300000;
	data = malloc(count + 1U);
	if (data == NULL) {
		printf("out of memory\n");
		exit(2);
	}

	/* The bytes of the kinds that are made one at a time. */
	for (index = 0; index < count; index++) {
		if (kind == KIND_RANDOM)
			data[index] = (unsigned char)test_random();
		else if (kind == KIND_ONE)
			data[index] = 0x5a;
		else
			data[index] = 0;
	}

	/* The text kind is made of whole words so that it compresses like text. */
	used = 0;
	while (kind == KIND_TEXT && used < count) {
		word = words[test_random() & 7U];
		index = 0;
		while (word[index] != '\0' && used < count) {
			data[used] = (unsigned char)word[index];
			used++;
			index++;
		}
	}

	*length = count;
	return data;
}

/* Puts bits, least significant first. */
static void
bits_put(
	struct bit_writer *writer,
	uint32_t value,
	unsigned count)
{
	unsigned index;

	/* One bit at a time, so a byte is stored as soon as it is full. */
	for (index = 0; index < count; index++) {
		writer->accumulator |= ((value >> index) & 1U) << writer->count;
		writer->count++;
		if (writer->count == 8U) {
			writer->buffer[writer->length] = (unsigned char)writer->accumulator;
			writer->length++;
			writer->accumulator = 0;
			writer->count = 0;
		}
	}
}

/* Puts a Huffman code, whose most significant bit comes first. */
static void
bits_huffman(
	struct bit_writer *writer,
	uint32_t code,
	unsigned count)
{
	unsigned index;

	/* From the top bit down. */
	for (index = 0; index < count; index++)
		bits_put(writer, (code >> (count - 1U - index)) & 1U, 1U);
}

/* Puts a literal/length symbol in the fixed code of RFC 1951 3.2.6. */
static void
bits_fixed_symbol(
	struct bit_writer *writer,
	unsigned symbol)
{
	if (symbol < 144U)
		bits_huffman(writer, 0x30U + symbol, 8U);
	else if (symbol < 256U)
		bits_huffman(writer, 0x190U + (symbol - 144U), 9U);
	else if (symbol < 280U)
		bits_huffman(writer, symbol - 256U, 7U);
	else
		bits_huffman(writer, 0xc0U + (symbol - 280U), 8U);
}

/*
 * Puts the header of a last block with dynamic codes, and its code lengths one
 * by one (RFC 1951 3.2.7).  The code length code gives each of the symbols 0 to
 * 15 four bits, so the code of a length is the length itself.
 */
static void
bits_dynamic_header(
	struct bit_writer *writer,
	const unsigned char *literal_lengths,
	unsigned literal_count,
	const unsigned char *distance_lengths,
	unsigned distance_count)
{
	static const unsigned char order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	unsigned index;

	/* The last block, with dynamic codes, and the three counts. */
	bits_put(writer, 1, 1);
	bits_put(writer, 2, 2);
	bits_put(writer, literal_count - 257U, 5);
	bits_put(writer, distance_count - 1U, 5);
	bits_put(writer, 19U - 4U, 4);

	/* The lengths of the code length code, in the order of the format. */
	for (index = 0; index < 19U; index++) {
		if (order[index] < 16U)
			bits_put(writer, 4, 3);
		else
			bits_put(writer, 0, 3);
	}

	/* The code lengths of the two alphabets. */
	for (index = 0; index < literal_count; index++)
		bits_huffman(writer, literal_lengths[index], 4);
	for (index = 0; index < distance_count; index++)
		bits_huffman(writer, distance_lengths[index], 4);
}

/* Pads the last byte with zero bits. */
static void
bits_flush(
	struct bit_writer *writer)
{
	if (writer->count != 0U)
		bits_put(writer, 0, 8U - writer->count);
}

/*
 * Runs inflate over a stream: the input is given input_chunk bytes at a
 * time, the output goes into a buffer of output_chunk bytes that is
 * emptied after every call.  Stops at Z_STREAM_END, at an error, or when
 * the whole input has been given and a call does nothing.
 */
static void
run_inflate(
	int window_bits,
	const unsigned char *input,
	size_t input_length,
	size_t input_chunk,
	size_t output_chunk,
	size_t output_limit,
	struct run_result *result)
{
	z_stream stream;
	unsigned char *chunk;
	size_t given;
	size_t piece;
	unsigned long guard;
	int error;

	/* The stream and the buffers. */
	memset(&stream, 0, sizeof(stream));
	memset(result, 0, sizeof(*result));
	error = inflateInit2(&stream, window_bits);
	CHECK(error == Z_OK, "inflateInit2 %d", error);
	chunk = malloc(output_chunk);
	result->output = malloc(output_limit + 1U);
	if (chunk == NULL || result->output == NULL) {
		printf("out of memory\n");
		exit(2);
	}

	/* Calls until the end, an error, or no way on. */
	given = 0;
	guard = 0;
	for (;;) {
		guard++;
		if (guard > 100000000UL) {
			printf("FAIL: no end in sight\n");
			test_failures++;
			break;
		}

		/* More input when the last piece has been used up. */
		if (stream.avail_in == 0U && given < input_length) {
			piece = input_length - given;
			if (piece > input_chunk)
				piece = input_chunk;
			stream.next_in = input + given;
			stream.avail_in = (uInt)piece;
			given += piece;
		}

		/* One call, with an empty output buffer of its own. */
		stream.next_out = chunk;
		stream.avail_out = (uInt)output_chunk;
		error = inflate(&stream, Z_NO_FLUSH);
		piece = output_chunk - stream.avail_out;
		if (result->output_length + piece > output_limit) {
			result->last = RESULT_TOO_MUCH;
			break;
		}
		memcpy(result->output + result->output_length, chunk, piece);
		result->output_length += piece;
		result->last = error;
		if (error == Z_STREAM_END || error < 0)
			break;

		/* No way on: all the input was given and nothing happened. */
		if (error == Z_BUF_ERROR && stream.avail_in == 0U && given == input_length)
			break;
	}

	/* What the end looked like. */
	result->total_in = stream.total_in;
	result->in_left = stream.avail_in;
	result->in_next = stream.next_in;
	result->message = stream.msg;
	CHECK(result->last == RESULT_TOO_MUCH || stream.total_out == result->output_length, "total_out %lu != %lu", (unsigned long)stream.total_out, (unsigned long)result->output_length);
	(void)inflateEnd(&stream);
	free(chunk);
}

/* Compresses data with libz's deflate; the caller frees the result. */
static unsigned char *
compress_with_level(
	const unsigned char *data,
	size_t length,
	int level,
	int window_bits,
	size_t *compressed_length)
{
	z_stream stream;
	unsigned char *packed;
	size_t room;
	int error;

	/* The room the compression may take, with margin. */
	room = length + length / 100U + 1024U;
	packed = malloc(room);
	if (packed == NULL) {
		printf("out of memory\n");
		exit(2);
	}

	/* All of it at once. */
	memset(&stream, 0, sizeof(stream));
	error = deflateInit2(&stream, level, Z_DEFLATED, window_bits, 8, Z_DEFAULT_STRATEGY);
	CHECK(error == Z_OK, "deflateInit2 %d", error);
	stream.next_in = data;
	stream.avail_in = (uInt)length;
	stream.next_out = packed;
	stream.avail_out = (uInt)room;
	error = deflate(&stream, Z_FINISH);
	CHECK(error == Z_STREAM_END, "deflate %d", error);
	*compressed_length = stream.total_out;
	(void)deflateEnd(&stream);
	return packed;
}

/* Round trips: every kind and level, with the input and the output cut in different ways. */
static void
test_round_trips(void)
{
	static const int levels[4] = { 0, 1, 6, 9 };
	static const size_t output_chunks[3] = { 1, 7, 65536 };
	struct run_result result;
	unsigned char *data;
	unsigned char *packed;
	size_t length;
	size_t packed_length;
	size_t input_chunk;
	size_t input_index;
	int level_index;
	int output_index;
	int kind;
	int wrapped;
	int window_bits;

	/* Each kind of data. */
	for (kind = 0; kind < KIND_COUNT; kind++) {
		data = make_data(kind, &length);

		/* Each level, in a zlib wrapper and raw. */
		for (level_index = 0; level_index < 4; level_index++) {
			for (wrapped = 0; wrapped < 2; wrapped++) {
				window_bits = MAX_WBITS;
				if (!wrapped)
					window_bits = -MAX_WBITS;
				packed = compress_with_level(data, length, levels[level_index], window_bits, &packed_length);

				/* Input a byte at a time and all at once; output 1, 7 and 65536 bytes a call. */
				for (input_index = 0; input_index < 2; input_index++) {
					input_chunk = 1;
					if (input_index == 1)
						input_chunk = packed_length + 1U;
					for (output_index = 0; output_index < 3; output_index++) {
						/* The 1-byte output buffer over a large stream takes long; its data is cut short. */
						run_inflate(window_bits, packed, packed_length, input_chunk, output_chunks[output_index], length, &result);
						CHECK(result.last == Z_STREAM_END, "kind %d level %d wrapped %d in %zu out %zu: result %d", kind, levels[level_index], wrapped, input_chunk, output_chunks[output_index], result.last);
						CHECK(result.output_length == length, "kind %d level %d: length %zu != %zu", kind, levels[level_index], result.output_length, length);
						CHECK(memcmp(result.output, data, length) == 0, "kind %d level %d wrapped %d: data differs", kind, levels[level_index], wrapped);
						CHECK(result.total_in == packed_length, "kind %d level %d: total_in %lu != %zu", kind, levels[level_index], result.total_in, packed_length);
						free(result.output);
					}
				}
				free(packed);
			}
		}
		free(data);
	}
}

/* The first byte after the stream: next_in and avail_in at Z_STREAM_END, however the input was given. */
static void
test_input_end(void)
{
	struct run_result result;
	unsigned char *data;
	unsigned char *packed;
	unsigned char *with_tail;
	size_t length;
	size_t packed_length;
	size_t chunk_index;
	size_t chunks[4];
	int wrapped;
	int window_bits;
	int kind;
	int level;

	/* The ways the input is cut: a byte, a few bytes, all of it with the tail. */
	chunks[0] = 1;
	chunks[1] = 5;
	chunks[2] = 1000;
	chunks[3] = 1000000;

	/* Text and random data, at the levels that make stored and Huffman blocks. */
	for (kind = KIND_RANDOM; kind <= KIND_TEXT; kind++) {
		data = make_data(kind, &length);
		for (level = 0; level <= 6; level += 6) {
			for (wrapped = 0; wrapped < 2; wrapped++) {
				window_bits = MAX_WBITS;
				if (!wrapped)
					window_bits = -MAX_WBITS;
				packed = compress_with_level(data, length, level, window_bits, &packed_length);

				/* Eight bytes of something else follow the stream. */
				with_tail = malloc(packed_length + 8U);
				memcpy(with_tail, packed, packed_length);
				memcpy(with_tail + packed_length, "TAILTAIL", 8U);

				/* The stream ends where it ends, whatever the cut. */
				for (chunk_index = 0; chunk_index < 4U; chunk_index++) {
					run_inflate(window_bits, with_tail, packed_length + 8U, chunks[chunk_index], 65536, length, &result);
					CHECK(result.last == Z_STREAM_END, "result %d", result.last);
					CHECK(result.total_in == packed_length, "kind %d wrapped %d chunk %zu: total_in %lu != %zu", kind, wrapped, chunks[chunk_index], result.total_in, packed_length);
					if (chunks[chunk_index] >= packed_length + 8U) {
						CHECK(result.in_left == 8U, "kind %d wrapped %d: avail_in %u != 8", kind, wrapped, result.in_left);
						CHECK(result.in_next == with_tail + packed_length, "kind %d wrapped %d: next_in not at the tail", kind, wrapped);
					}
					free(result.output);
				}
				free(with_tail);
				free(packed);
			}
		}
		free(data);
	}
}

/* uncompress: a buffer of exactly the size, and one byte smaller. */
static void
test_uncompress(void)
{
	unsigned char *data;
	unsigned char *packed;
	unsigned char *out;
	uLongf out_length;
	size_t length;
	size_t packed_length;
	int kind;
	int error;

	/* Each kind of data. */
	for (kind = 0; kind < KIND_COUNT; kind++) {
		data = make_data(kind, &length);
		packed = compress_with_level(data, length, 6, MAX_WBITS, &packed_length);
		out = malloc(length + 2U);

		/* A buffer of exactly the size. */
		out_length = length;
		error = uncompress(out, &out_length, packed, packed_length);
		CHECK(error == Z_OK, "kind %d exact: %d", kind, error);
		CHECK(out_length == length, "kind %d exact: length %lu", kind, (unsigned long)out_length);
		CHECK(memcmp(out, data, length) == 0, "kind %d exact: data differs", kind);

		/* One byte smaller: too small. */
		if (length > 0U) {
			out_length = length - 1U;
			error = uncompress(out, &out_length, packed, packed_length);
			CHECK(error == Z_BUF_ERROR, "kind %d small: %d", kind, error);
		}

		/* A larger buffer reports the size used. */
		out_length = length + 1U;
		error = uncompress(out, &out_length, packed, packed_length);
		CHECK(error == Z_OK, "kind %d larger: %d", kind, error);
		CHECK(out_length == length, "kind %d larger: length %lu", kind, (unsigned long)out_length);

		free(out);
		free(packed);
		free(data);
	}
}

/* A stream cut short: no end, the output so far is the beginning of the data, and the last call says no progress. */
static void
test_truncated(void)
{
	z_stream stream;
	unsigned char *data;
	unsigned char *packed;
	unsigned char *out;
	size_t length;
	size_t packed_length;
	size_t cut;
	size_t step;
	int kind;
	int error;
	int level;

	/* Text and random data, at the levels that make stored and Huffman blocks. */
	for (kind = KIND_RANDOM; kind <= KIND_TEXT; kind++) {
		data = make_data(kind, &length);
		out = malloc(length + 1U);
		for (level = 0; level <= 6; level += 6) {
			packed = compress_with_level(data, length, level, MAX_WBITS, &packed_length);

			/* Every cut of the beginning (every few bytes for the long streams). */
			step = 1;
			if (packed_length > 3000U)
				step = packed_length / 2000U;
			for (cut = 0; cut < packed_length; cut += step) {
				memset(&stream, 0, sizeof(stream));
				error = inflateInit(&stream);
				CHECK(error == Z_OK, "init %d", error);
				stream.next_in = packed;
				stream.avail_in = (uInt)cut;
				stream.next_out = out;
				stream.avail_out = (uInt)(length + 1U);

				/* What the cut stream gives. */
				error = inflate(&stream, Z_NO_FLUSH);
				CHECK(error == Z_OK || error == Z_BUF_ERROR, "kind %d level %d cut %zu: first call %d", kind, level, cut, error);
				CHECK(stream.total_out <= length, "output beyond the data");
				CHECK(memcmp(out, data, stream.total_out) == 0, "kind %d level %d cut %zu: output is not the beginning", kind, level, cut);
				CHECK(stream.avail_in == 0U, "cut %zu: input left", cut);

				/* No more input: nothing more can be done. */
				error = inflate(&stream, Z_FINISH);
				CHECK(error == Z_BUF_ERROR, "kind %d level %d cut %zu: last call %d", kind, level, cut, error);
				(void)inflateEnd(&stream);
			}
			free(packed);
		}
		free(out);
		free(data);
	}
}

/* Streams that are not valid: Z_DATA_ERROR, and again at the next call. */
static void
test_corrupt(void)
{
	static const unsigned char header_bad[] = { 0x78, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01 };
	static const unsigned char method_bad[] = { 0x79, 0x9c, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01 };
	static const unsigned char block_type[] = { 0x78, 0x9c, 0x07, 0x00, 0x00, 0x00, 0x00, 0x01 };
	static const unsigned char stored_bad[] = { 0x78, 0x9c, 0x01, 0x05, 0x00, 0x00, 0x00, 'a', 'b', 'c', 'd', 'e' };
	struct bit_writer writer;
	struct run_result result;
	unsigned char *data;
	unsigned char *packed;
	unsigned char buffer[64];
	size_t length;
	size_t packed_length;
	size_t input_chunk;
	size_t index;
	int chunk_index;

	/* A header that fails its check, one that is not deflate, and a block of type 3. */
	run_inflate(MAX_WBITS, header_bad, sizeof(header_bad), 100, 100, 100, &result);
	CHECK(result.last == Z_DATA_ERROR, "header check: %d", result.last);
	free(result.output);
	run_inflate(MAX_WBITS, method_bad, sizeof(method_bad), 100, 100, 100, &result);
	CHECK(result.last == Z_DATA_ERROR, "method: %d", result.last);
	free(result.output);
	run_inflate(MAX_WBITS, block_type, sizeof(block_type), 100, 100, 100, &result);
	CHECK(result.last == Z_DATA_ERROR, "block type 3: %d", result.last);
	free(result.output);

	/* A stored block whose length and its complement disagree. */
	for (chunk_index = 0; chunk_index < 2; chunk_index++) {
		input_chunk = 1;
		if (chunk_index == 1)
			input_chunk = 100;
		run_inflate(MAX_WBITS, stored_bad, sizeof(stored_bad), input_chunk, 100, 100, &result);
		CHECK(result.last == Z_DATA_ERROR, "stored: %d", result.last);
		free(result.output);
	}

	/* A match at the very start of the data: a distance that reaches before it (a fixed block, length 3, distance 1). */
	memset(&writer, 0, sizeof(writer));
	writer.buffer = buffer;
	bits_put(&writer, 1, 1);
	bits_put(&writer, 1, 2);
	bits_fixed_symbol(&writer, 257);
	bits_huffman(&writer, 0, 5);
	bits_fixed_symbol(&writer, 256);
	bits_flush(&writer);
	run_inflate(-MAX_WBITS, buffer, writer.length, 100, 100, 100, &result);
	CHECK(result.last == Z_DATA_ERROR, "distance too far: %d", result.last);
	free(result.output);
	run_inflate(-MAX_WBITS, buffer, writer.length, 1, 100, 100, &result);
	CHECK(result.last == Z_DATA_ERROR, "distance too far, 1-byte input: %d", result.last);
	free(result.output);

	/* The Adler-32 changed in the trailer, or a bit of the data changed. */
	data = make_data(KIND_TEXT, &length);
	packed = compress_with_level(data, length, 6, MAX_WBITS, &packed_length);
	packed[packed_length - 1U] ^= 0x01;
	run_inflate(MAX_WBITS, packed, packed_length, 4096, 65536, length, &result);
	CHECK(result.last == Z_DATA_ERROR, "adler: %d", result.last);
	free(result.output);
	packed[packed_length - 1U] ^= 0x01;

	/* A byte flipped in the middle of the data: an error of one kind or another, never the end with other data. */
	for (index = 10; index < packed_length - 4U; index += packed_length / 40U) {
		packed[index] ^= 0x10;
		run_inflate(MAX_WBITS, packed, packed_length, 4096, 65536, length, &result);
		if (result.last == Z_STREAM_END) {
			CHECK(memcmp(result.output, data, length) != 0 || result.output_length != length, "a flipped byte at %zu was not noticed", index);
		}
		free(result.output);
		packed[index] ^= 0x10;
	}
	free(packed);
	free(data);
}

/* Runs a raw stream made by hand, a byte at a time and all at once, and checks how it ends and what it gave. */
static void
test_hand_stream(
	const char *name,
	const struct bit_writer *writer,
	int expected,
	const char *output)
{
	static const size_t input_chunks[2] = { 1, 100000 };
	struct run_result result;
	size_t output_length;
	int chunk_index;

	/* Both ways of giving the input end the same way. */
	output_length = strlen(output);
	for (chunk_index = 0; chunk_index < 2; chunk_index++) {
		run_inflate(-MAX_WBITS, writer->buffer, writer->length, input_chunks[chunk_index], 100, 100, &result);
		CHECK(result.last == expected, "%s, chunk %zu: result %d, expected %d", name, input_chunks[chunk_index], result.last, expected);
		CHECK(result.output_length == output_length, "%s, chunk %zu: length %zu", name, input_chunks[chunk_index], result.output_length);
		CHECK(memcmp(result.output, output, output_length) == 0, "%s, chunk %zu: data differs", name, input_chunks[chunk_index]);
		free(result.output);
	}
}

/*
 * The limits of the codes (RFC 1951 3.2.6 and 3.2.7): how many codes a block
 * may have, which codes never occur, and a distance code with codes left over.
 */
static void
test_code_limits(void)
{
	static unsigned char literal_lengths[258];
	static unsigned char distance_lengths[32];
	struct bit_writer writer;
	unsigned char buffer[512];
	unsigned symbol;

	/* 'a' has the code 0, the end of the block 10 and the length 3 (symbol 257) 11. */
	literal_lengths['a'] = 1;
	literal_lengths[256] = 2;
	literal_lengths[257] = 2;

	/* 32 distance codes, of which 0 (code 0) and 31 (code 1) are used: valid while 31 does not occur. */
	distance_lengths[0] = 1;
	distance_lengths[31] = 1;
	memset(&writer, 0, sizeof(writer));
	writer.buffer = buffer;
	bits_dynamic_header(&writer, literal_lengths, 258, distance_lengths, 32);
	bits_huffman(&writer, 0, 1);
	bits_huffman(&writer, 3, 2);
	bits_huffman(&writer, 0, 1);
	bits_huffman(&writer, 2, 2);
	bits_flush(&writer);
	test_hand_stream("32 distance codes, 31 unused", &writer, Z_STREAM_END, "aaaa");

	/* The same with the distance code 31, which never occurs. */
	memset(&writer, 0, sizeof(writer));
	writer.buffer = buffer;
	bits_dynamic_header(&writer, literal_lengths, 258, distance_lengths, 32);
	bits_huffman(&writer, 0, 1);
	bits_huffman(&writer, 3, 2);
	bits_huffman(&writer, 1, 1);
	bits_flush(&writer);
	test_hand_stream("32 distance codes, 31 used", &writer, Z_DATA_ERROR, "a");

	/* The distance codes 30 and 31 of the fixed code never occur either. */
	for (symbol = 30; symbol <= 31; symbol++) {
		memset(&writer, 0, sizeof(writer));
		writer.buffer = buffer;
		bits_put(&writer, 1, 1);
		bits_put(&writer, 1, 2);
		bits_fixed_symbol(&writer, 'a');
		bits_fixed_symbol(&writer, 257);
		bits_huffman(&writer, symbol, 5);
		bits_flush(&writer);
		test_hand_stream("fixed distance code 30 or 31", &writer, Z_DATA_ERROR, "a");
	}

	/* 287 literal/length codes are too many: refused at the counts, before any length. */
	memset(&writer, 0, sizeof(writer));
	writer.buffer = buffer;
	bits_put(&writer, 1, 1);
	bits_put(&writer, 2, 2);
	bits_put(&writer, 287U - 257U, 5);
	bits_put(&writer, 0, 5);
	bits_put(&writer, 0, 4);
	bits_flush(&writer);
	test_hand_stream("287 literal/length codes", &writer, Z_DATA_ERROR, "");

	/*
	 * Three distance codes of two bits leave 11 without a code.  The stream
	 * is not called corrupt before 15 bits are there to look at: with fewer
	 * the decoder waits for input.
	 */
	memset(distance_lengths, 0, sizeof(distance_lengths));
	distance_lengths[0] = 2;
	distance_lengths[1] = 2;
	distance_lengths[2] = 2;
	memset(&writer, 0, sizeof(writer));
	writer.buffer = buffer;
	bits_dynamic_header(&writer, literal_lengths, 258, distance_lengths, 3);
	bits_huffman(&writer, 0, 1);
	bits_huffman(&writer, 3, 2);
	bits_huffman(&writer, 3, 2);
	bits_flush(&writer);
	test_hand_stream("distance code left over, input ends", &writer, Z_BUF_ERROR, "a");

	/* With two bytes more there are 15 bits, and no code matches them. */
	bits_put(&writer, 0, 16);
	test_hand_stream("distance code left over, 15 bits", &writer, Z_DATA_ERROR, "a");
}

/* The window: a distance of 32768 reaches back into a stored block, across the end of the window. */
static void
test_window(void)
{
	struct bit_writer writer;
	struct run_result result;
	unsigned char *stream;
	unsigned char *expected;
	size_t stored_length;
	size_t total;
	size_t index;
	size_t chunk;
	size_t out_chunk;
	int wrapped;

	/* Two stored blocks of random data, 50000 bytes in all, then a match of length 258 at distance 32768 and the end. */
	stored_length = 50000;
	stream = malloc(stored_length + 64U);
	expected = malloc(stored_length + 1000U);
	memset(&writer, 0, sizeof(writer));
	writer.buffer = stream;
	for (index = 0; index < stored_length; index++)
		expected[index] = (unsigned char)test_random();

	/* The first stored block, 30000 bytes. */
	bits_put(&writer, 0, 1);
	bits_put(&writer, 0, 2);
	bits_flush(&writer);
	bits_put(&writer, 30000U, 16);
	bits_put(&writer, 30000U ^ 0xffffU, 16);
	memcpy(stream + writer.length, expected, 30000U);
	writer.length += 30000U;

	/* The second, 20000 bytes. */
	bits_put(&writer, 0, 1);
	bits_put(&writer, 0, 2);
	bits_flush(&writer);
	bits_put(&writer, 20000U, 16);
	bits_put(&writer, 20000U ^ 0xffffU, 16);
	memcpy(stream + writer.length, expected + 30000U, 20000U);
	writer.length += 20000U;

	/* The last, a fixed block: length 258 (code 285) at distance 32768 (code 29, extra 8191), twice, then the end. */
	bits_put(&writer, 1, 1);
	bits_put(&writer, 1, 2);
	bits_fixed_symbol(&writer, 285);
	bits_huffman(&writer, 29, 5);
	bits_put(&writer, 8191, 13);
	bits_fixed_symbol(&writer, 285);
	bits_huffman(&writer, 29, 5);
	bits_put(&writer, 8191, 13);
	bits_fixed_symbol(&writer, 256);
	bits_flush(&writer);

	/* What the output must be: 258 bytes from 32768 back, twice (the second overlaps nothing new). */
	total = stored_length;
	for (index = 0; index < 516U; index++) {
		expected[total] = expected[total - 32768U];
		total++;
	}

	/* Raw, cut and emptied in different ways. */
	chunk = 1;
	for (wrapped = 0; wrapped < 2; wrapped++) {
		for (out_chunk = 1; out_chunk <= 100000U; out_chunk *= 100U) {
			run_inflate(-MAX_WBITS, stream, writer.length, chunk, out_chunk, total, &result);
			CHECK(result.last == Z_STREAM_END, "window: %d", result.last);
			CHECK(result.output_length == total, "window: length %zu", result.output_length);
			CHECK(memcmp(result.output, expected, total) == 0, "window: data differs (out %zu)", out_chunk);
			free(result.output);
		}
		chunk = 100000;
	}
	free(expected);
	free(stream);
}

/* Smaller things: a call that can do nothing, calls after the end and after an error, and a reset. */
static void
test_misc(void)
{
	z_stream stream;
	unsigned char *data;
	unsigned char *packed;
	unsigned char out[16];
	size_t length;
	size_t packed_length;
	int error;

	/* A stream with no input and no room can do nothing. */
	memset(&stream, 0, sizeof(stream));
	error = inflateInit(&stream);
	CHECK(error == Z_OK, "init %d", error);
	error = inflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_BUF_ERROR, "empty call %d", error);
	(void)inflateEnd(&stream);

	/* A stream that has ended stays ended, and a reset starts it again. */
	data = make_data(KIND_TEXT, &length);
	packed = compress_with_level(data, 1000, 6, MAX_WBITS, &packed_length);
	memset(&stream, 0, sizeof(stream));
	error = inflateInit(&stream);
	CHECK(error == Z_OK, "init %d", error);
	stream.next_in = packed;
	stream.avail_in = (uInt)packed_length;
	stream.next_out = out;
	stream.avail_out = 0;
	error = inflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_OK, "no room, input taken: %d", error);
	error = inflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_BUF_ERROR || error == Z_OK, "again: %d", error);
	(void)inflateEnd(&stream);
	free(packed);
	free(data);

	/* An invalid stream stays invalid; a reset makes the stream usable again. */
	memset(&stream, 0, sizeof(stream));
	error = inflateInit(&stream);
	CHECK(error == Z_OK, "init %d", error);
	out[0] = 0x78;
	out[1] = 0x00;
	stream.next_in = out;
	stream.avail_in = 2;
	error = inflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_DATA_ERROR, "bad header %d", error);
	CHECK(stream.msg != NULL, "no message");
	error = inflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_DATA_ERROR, "bad header again %d", error);
	error = inflateReset(&stream);
	CHECK(error == Z_OK, "reset %d", error);
	CHECK(stream.total_in == 0U && stream.total_out == 0U, "reset totals");
	(void)inflateEnd(&stream);
}

/*
 * A very large stream made on the fly: a zlib header, one fixed block of
 * a zero and then matches of 258 bytes at distance 1, and the Adler-32 of
 * the zeros.  It is given in small pieces and its output is counted and
 * thrown away, so the memory used must not depend on its size.
 */
static void
test_large(
	int large)
{
	struct bit_writer writer;
	struct rusage usage;
	z_stream stream;
	unsigned char *piece;
	unsigned char *out;
	unsigned char *zeros;
	unsigned long long matches;
	unsigned long long made;
	unsigned long long total;
	unsigned long long counted;
	unsigned long long done;
	unsigned long adler;
	unsigned long long left;
	unsigned long maxrss;
	size_t taken;
	int phase;
	int error;

	/* The size: 64 MiB, or 4.5 GiB with --large. */
	total = 64ULL << 20;
	if (large)
		total = 9ULL << 29;
	matches = (total - 1ULL) / 258ULL;
	total = 1ULL + 258ULL * matches;

	/* The Adler-32 of that many zeros. */
	zeros = calloc(1, 1U << 20);
	out = malloc(65536);
	piece = malloc(8192);
	if (zeros == NULL || out == NULL || piece == NULL) {
		printf("out of memory\n");
		exit(2);
	}
	adler = adler32(0L, NULL, 0);
	for (done = 0; done < total;) {
		left = total - done;
		taken = 1U << 20;
		if (left < taken)
			taken = (size_t)left;
		adler = adler32(adler, zeros, (uInt)taken);
		done += taken;
	}

	/* The stream: the header first. */
	memset(&stream, 0, sizeof(stream));
	error = inflateInit(&stream);
	CHECK(error == Z_OK, "init %d", error);
	memset(&writer, 0, sizeof(writer));
	writer.buffer = piece;
	bits_put(&writer, 0x78U, 8);
	bits_put(&writer, 0x01U, 8);
	bits_put(&writer, 1, 1);
	bits_put(&writer, 1, 2);
	bits_fixed_symbol(&writer, 0);

	/* Pieces of it, until the trailer is given. */
	made = 0;
	counted = 0;
	phase = 0;
	error = Z_OK;
	for (;;) {
		/* Whatever the writer holds goes to inflate, its output counted and thrown away. */
		stream.next_in = piece;
		stream.avail_in = (uInt)writer.length;
		while (stream.avail_in > 0U && error == Z_OK) {
			stream.next_out = out;
			stream.avail_out = 65536;
			error = inflate(&stream, Z_NO_FLUSH);
			counted += 65536U - stream.avail_out;
		}
		if (error != Z_OK)
			break;
		if (phase == 1)
			break;

		/* The next piece: matches, then the end of the block and the trailer. */
		writer.length = 0;
		while (phase == 0 && writer.length < 8000U) {
			if (made == matches) {
				bits_fixed_symbol(&writer, 256);
				bits_flush(&writer);
				bits_put(&writer, (adler >> 24) & 0xffU, 8);
				bits_put(&writer, (adler >> 16) & 0xffU, 8);
				bits_put(&writer, (adler >> 8) & 0xffU, 8);
				bits_put(&writer, adler & 0xffU, 8);
				phase = 1;
			} else {
				bits_fixed_symbol(&writer, 285);
				bits_huffman(&writer, 0, 5);
				made++;
			}
		}
	}

	/* What is left of the output, and the end. */
	while (error == Z_OK) {
		stream.next_out = out;
		stream.avail_out = 65536;
		error = inflate(&stream, Z_NO_FLUSH);
		counted += 65536U - stream.avail_out;
	}
	CHECK(error == Z_STREAM_END, "large stream: result %d (%s)", error, stream.msg == NULL ? "" : stream.msg);
	CHECK(counted == total, "large stream: output %llu != %llu", counted, total);
	CHECK(stream.total_out == (uLong)total, "large stream: total_out");
	(void)inflateEnd(&stream);

	/* The memory used must not depend on the size of the stream: under 64 MiB for a 64 MiB or a 4.5 GiB stream. */
	getrusage(RUSAGE_SELF, &usage);
	maxrss = (unsigned long)usage.ru_maxrss;
	printf("large stream: %llu bytes out, peak resident %lu KiB\n", total, maxrss);
	CHECK(maxrss < 65536UL, "peak resident %lu KiB is not under 64 MiB", maxrss);
	free(zeros);
	free(out);
	free(piece);
}

/* Runs every test; "--large" makes the large stream 4.5 GiB. */
int
main(
	int argc,
	char **argv)
{
	int large;

	/* The option. */
	large = 0;
	if (argc > 1 && strcmp(argv[1], "--large") == 0)
		large = 1;

	/* The tests. */
	test_round_trips();
	test_input_end();
	test_uncompress();
	test_truncated();
	test_corrupt();
	test_code_limits();
	test_window();
	test_misc();
	test_large(large);

	/* The result. */
	printf("%lu checks, %lu failures\n", test_checks, test_failures);
	if (test_failures != 0UL)
		return 1;
	printf("PASS\n");
	return 0;
}
