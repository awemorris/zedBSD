/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the streaming deflate of libz-compat
 * (userland/base/libz-compat/deflate.c): the stream gives back the data it
 * was made from (through libz-compat's inflate) however the input and the
 * room for output are cut, at every level, with a zlib wrapper and raw;
 * Z_SYNC_FLUSH makes what has been given readable, Z_FULL_FLUSH makes what
 * follows readable on its own; Z_FINISH and the flushes may stop for lack of
 * room for output and go on; the return values (Z_BUF_ERROR, Z_STREAM_END,
 * Z_STREAM_ERROR) are zlib's; compress2 fits in compressBound; and with
 * "--large" a stream of 4.5 GiB is compressed and expanded again through
 * small buffers in under 16 MiB.  "--dump DIR" writes streams and their data
 * for a check by another zlib.
 *
 *	B=build/<dir>; mkdir -p $B/inc; ln -sfn $PWD/include/libc/compat $B/inc/compat
 *	cc -std=c11 -O2 -Wall -Wextra -Werror -I $B/inc \
 *	   tests/libz-compat-deflate-host-test.c \
 *	   userland/base/libz-compat/inflate.c \
 *	   userland/base/libz-compat/deflate.c \
 *	   userland/base/libz-compat/checksum.c -o $B/t && $B/t
 *
 * The data of the tests is a function of the position, so that a stream of
 * any size is checked without keeping the data.
 */

#include <compat/zlib/zlib.h>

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

/* The kinds of data: every byte is a function of its position. */
#define KIND_ZEROS	0
#define KIND_RANDOM	1
#define KIND_TEXT	2
#define KIND_PERIOD_100	3
#define KIND_PERIOD_32767	4
#define KIND_PERIOD_32768	5
#define KIND_PERIOD_32769	6
#define KIND_MIXED	7
#define KIND_RUNS	8
#define KIND_COUNT	9

/* A bound on the calls of one run, to end a run that does not end. */
#define CALLS_MAX	200000000UL

/* A growing buffer for the compressed stream of a run. */
struct bytes {
	unsigned char *data;
	size_t length;
	size_t capacity;
};

/* What came out of one run of inflate over a stream. */
struct read_result {
	int last;
	uint64_t produced;
	int matches;
	unsigned long in_left;
};

/* The names of the kinds, for the messages. */
static const char *const kind_names[KIND_COUNT] = {
	"zeros", "random", "text", "period100", "period32767", "period32768", "period32769", "mixed", "runs"
};

static unsigned char data_byte(int kind, uint64_t position);
static uint64_t data_hash(uint64_t value);
static void data_fill(int kind, uint64_t position, unsigned char *buffer, size_t length);
static void data_fill_no_match(unsigned char *buffer, size_t length);
static void bytes_add(struct bytes *bytes, const unsigned char *data, size_t length);
static void read_stream(int window_bits, const unsigned char *input, size_t input_length, int kind, uint64_t offset, uint64_t total, int expect_end, struct read_result *result);
static void compress_run(int kind, uint64_t total, int level, int window_bits, size_t input_chunk, size_t output_chunk, int flush_every, int flush_mode, struct bytes *out);
static void check_round_trip(int kind, uint64_t total, int level, int window_bits, size_t input_chunk, size_t output_chunk);
static void test_round_trips(void);
static void test_cuts(void);
static void test_cut_independence(void);
static void test_sizes(void);
static void test_compress2(void);
static void test_api(void);
static void test_finish_steps(void);
static void test_sync_flush(void);
static void test_full_flush(void);
static void test_repeat_flush(void);
static void test_levels_and_state(void);
static void test_large(void);
static void dump_streams(const char *directory);

/* Mixes a number (the splitmix64 finalizer). */
static uint64_t
data_hash(
	uint64_t value)
{
	value += 0x9e3779b97f4a7c15ULL;
	value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
	value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
	return value ^ (value >> 31);
}

/* Gives the byte at a position of a kind of data. */
static unsigned char
data_byte(
	int kind,
	uint64_t position)
{
	static const char *const words[8] = {
		"the ", "quick ", "brown ", "fox ", "jumps ", "over ", "lazy ", "dog\n"
	};
	uint64_t segment;
	uint64_t choice;
	size_t word_length;

	/* Zeros, and random bytes. */
	if (kind == KIND_ZEROS)
		return 0;
	if (kind == KIND_RANDOM)
		return (unsigned char)data_hash(position);

	/* Words of text: each run of six bytes is one of eight words (padded with spaces). */
	if (kind == KIND_TEXT) {
		choice = data_hash(position / 6U) & 7U;
		word_length = strlen(words[choice]);
		if (position % 6U >= word_length)
			return ' ';
		return (unsigned char)words[choice][position % 6U];
	}

	/* A random block repeated: the distances of 100 and of the window's size and next to it. */
	if (kind == KIND_PERIOD_100)
		return (unsigned char)data_hash(position % 100U);
	if (kind == KIND_PERIOD_32767)
		return (unsigned char)data_hash(position % 32767U);
	if (kind == KIND_PERIOD_32768)
		return (unsigned char)data_hash(position % 32768U);
	if (kind == KIND_PERIOD_32769)
		return (unsigned char)data_hash(position % 32769U);

	/* Runs of 777 bytes of one of four values. */
	if (kind == KIND_RUNS)
		return (unsigned char)(data_hash(position / 777U) & 3U);

	/* Mixed: segments of random bytes, of a short period, and of the period of the window. */
	segment = position / 5003U;
	choice = data_hash(segment + 77U) % 3U;
	if (choice == 0U)
		return (unsigned char)data_hash(position);
	if (choice == 1U)
		return (unsigned char)data_hash(1000000U + position % 1000U);
	return (unsigned char)data_hash(2000000U + position % 32768U);
}

/* Fills a buffer with the bytes from a position on. */
static void
data_fill(
	int kind,
	uint64_t position,
	unsigned char *buffer,
	size_t length)
{
	size_t index;

	/* Zeros in one call. */
	if (kind == KIND_ZEROS) {
		memset(buffer, 0, length);
		return;
	}

	/* The others a byte at a time. */
	for (index = 0; index < length; index++)
		buffer[index] = data_byte(kind, position + index);
}

/* Fills a buffer with bytes in which no three bytes in a row come twice, so that nothing in it can be a match. */
static void
data_fill_no_match(
	unsigned char *buffer,
	size_t length)
{
	unsigned char *seen;
	uint64_t state;
	size_t index;
	unsigned trigram;
	unsigned candidate;

	/* A bit for each three bytes. */
	seen = calloc(1U << 21, 1U);
	if (seen == NULL) {
		printf("out of memory\n");
		exit(2);
	}

	/* Each byte is drawn until the three bytes it ends are new. */
	state = 1U;
	for (index = 0; index < length; index++) {
		do {
			state = data_hash(state);
			candidate = (unsigned)(state & 0xffU);
			trigram = candidate;
			if (index >= 2U)
				trigram = ((unsigned)buffer[index - 2U] << 16) | ((unsigned)buffer[index - 1U] << 8) | candidate;
			else
				trigram = 0x1000000U + index * 256U + candidate;
		} while ((seen[(trigram & 0xffffffU) >> 3] & (1U << (trigram & 7U))) != 0U && index >= 2U);
		buffer[index] = (unsigned char)candidate;
		if (index >= 2U)
			seen[(trigram & 0xffffffU) >> 3] |= (unsigned char)(1U << (trigram & 7U));
	}
	free(seen);
}

/* Appends to a growing buffer. */
static void
bytes_add(
	struct bytes *bytes,
	const unsigned char *data,
	size_t length)
{
	unsigned char *grown;
	size_t capacity;

	/* Room, doubled when short. */
	if (bytes->length + length > bytes->capacity) {
		capacity = bytes->capacity * 2U + length + 4096U;
		grown = realloc(bytes->data, capacity);
		if (grown == NULL) {
			printf("out of memory\n");
			exit(2);
		}
		bytes->data = grown;
		bytes->capacity = capacity;
	}

	/* The bytes. */
	memcpy(bytes->data + bytes->length, data, length);
	bytes->length += length;
}

/*
 * Expands a stream with libz-compat's inflate through an output buffer of an
 * odd size and compares what comes out with the data of a kind (from
 * offset on, total bytes of it).  With expect_end the stream must end with
 * Z_STREAM_END having used all its input; without, the input is a prefix of
 * a stream and everything it holds must come out (no error, no mismatch).
 */
static void
read_stream(
	int window_bits,
	const unsigned char *input,
	size_t input_length,
	int kind,
	uint64_t offset,
	uint64_t total,
	int expect_end,
	struct read_result *result)
{
	z_stream stream;
	unsigned char *chunk;
	unsigned char *expected;
	size_t piece;
	size_t given;
	unsigned long guard;
	int error;

	/* The stream and the buffers. */
	memset(&stream, 0, sizeof(stream));
	memset(result, 0, sizeof(*result));
	result->matches = 1;
	error = inflateInit2(&stream, window_bits);
	CHECK(error == Z_OK, "inflateInit2 %d", error);
	chunk = malloc(4093U);
	expected = malloc(4093U);
	if (chunk == NULL || expected == NULL) {
		printf("out of memory\n");
		exit(2);
	}

	/* The whole input, in pieces a uInt holds. */
	given = 0;
	guard = 0;
	for (;;) {
		guard++;
		if (guard > CALLS_MAX) {
			result->matches = 0;
			break;
		}
		if (stream.avail_in == 0U && given < input_length) {
			piece = input_length - given;
			if (piece > 0x40000000U)
				piece = 0x40000000U;
			stream.next_in = input + given;
			stream.avail_in = (uInt)piece;
			given += piece;
		}

		/* One call into an empty buffer. */
		stream.next_out = chunk;
		stream.avail_out = 4093U;
		error = inflate(&stream, Z_NO_FLUSH);
		piece = 4093U - stream.avail_out;

		/* What came out must be the next bytes of the data. */
		if (result->produced + piece > total) {
			result->matches = 0;
			result->produced += piece;
			break;
		}
		data_fill(kind, offset + result->produced, expected, piece);
		if (memcmp(chunk, expected, piece) != 0)
			result->matches = 0;
		result->produced += piece;
		result->last = error;
		if (error == Z_STREAM_END || (error < 0 && error != Z_BUF_ERROR))
			break;

		/* No way on: all the input was given and nothing happened. */
		if (stream.avail_in == 0U && given == input_length && piece == 0U)
			break;
	}

	/* The end. */
	result->in_left = stream.avail_in + (unsigned long)(input_length - given);
	(void)inflateEnd(&stream);
	free(chunk);
	free(expected);
	(void)expect_end;
}

/*
 * Compresses the data of a kind: the input is given input_chunk bytes at a
 * time into an output buffer of output_chunk bytes (emptied after every
 * call); with flush_every non-zero every that many pieces are given with
 * flush_mode, the others with no flush.  Z_FINISH ends it.  The stream
 * goes into out.
 */
static void
compress_run(
	int kind,
	uint64_t total,
	int level,
	int window_bits,
	size_t input_chunk,
	size_t output_chunk,
	int flush_every,
	int flush_mode,
	struct bytes *out)
{
	z_stream stream;
	unsigned char *input;
	unsigned char *chunk;
	uint64_t position;
	size_t piece;
	unsigned long guard;
	unsigned long pieces;
	int flush;
	int error;

	/* The stream and the buffers. */
	memset(&stream, 0, sizeof(stream));
	memset(out, 0, sizeof(*out));
	error = deflateInit2(&stream, level, Z_DEFLATED, window_bits, 8, Z_DEFAULT_STRATEGY);
	CHECK(error == Z_OK, "deflateInit2 %d", error);
	input = malloc(input_chunk);
	chunk = malloc(output_chunk);
	if (input == NULL || chunk == NULL) {
		printf("out of memory\n");
		exit(2);
	}

	/* The data in pieces; a piece is given until it is all taken and the output buffer was not filled. */
	position = 0;
	pieces = 0;
	guard = 0;
	while (position < total) {
		piece = input_chunk;
		if (total - position < piece)
			piece = (size_t)(total - position);
		data_fill(kind, position, input, piece);
		stream.next_in = input;
		stream.avail_in = (uInt)piece;
		position += piece;
		pieces++;
		flush = Z_NO_FLUSH;
		if (flush_every != 0 && pieces % (unsigned long)flush_every == 0UL)
			flush = flush_mode;
		do {
			stream.next_out = chunk;
			stream.avail_out = (uInt)output_chunk;
			error = deflate(&stream, flush);
			CHECK(error == Z_OK, "deflate %d at %llu", error, (unsigned long long)position);
			if (error != Z_OK)
				goto finished;
			bytes_add(out, chunk, output_chunk - stream.avail_out);
			guard++;
		} while ((stream.avail_out == 0U || stream.avail_in != 0U) && guard < CALLS_MAX);
	}

	/* The end: until the stream says so. */
	do {
		stream.next_out = chunk;
		stream.avail_out = (uInt)output_chunk;
		error = deflate(&stream, Z_FINISH);
		CHECK(error == Z_OK || error == Z_STREAM_END, "deflate finish %d", error);
		if (error != Z_OK && error != Z_STREAM_END)
			break;
		bytes_add(out, chunk, output_chunk - stream.avail_out);
		guard++;
	} while (error != Z_STREAM_END && guard < CALLS_MAX);
	CHECK(stream.total_in == total, "total_in %lu != %llu", stream.total_in, (unsigned long long)total);
	CHECK(stream.total_out == out->length, "total_out %lu != %lu", stream.total_out, (unsigned long)out->length);

finished:
	(void)deflateEnd(&stream);
	free(input);
	free(chunk);
}

/* Compresses a kind with a cut and expands it again: the data must come back whole, the stream end, all input used. */
static void
check_round_trip(
	int kind,
	uint64_t total,
	int level,
	int window_bits,
	size_t input_chunk,
	size_t output_chunk)
{
	struct bytes out;
	struct read_result result;

	/* The round trip. */
	compress_run(kind, total, level, window_bits, input_chunk, output_chunk, 0, Z_NO_FLUSH, &out);
	read_stream(window_bits, out.data, out.length, kind, 0, total, 1, &result);
	CHECK(result.last == Z_STREAM_END && result.matches && result.produced == total && result.in_left == 0UL,
	    "%s level %d wbits %d total %llu cut %lu/%lu: last %d produced %llu matches %d left %lu",
	    kind_names[kind], level, window_bits, (unsigned long long)total, (unsigned long)input_chunk, (unsigned long)output_chunk,
	    result.last, (unsigned long long)result.produced, result.matches, result.in_left);
	free(out.data);
}

/* Every kind at every level, wrapped and raw, with two cuts. */
static void
test_round_trips(void)
{
	static const int levels[4] = {0, 1, 6, 9};
	int kind;
	int level_index;
	int wrapped;
	int window_bits;

	/* Each combination with a big cut and an awkward one. */
	for (kind = 0; kind < KIND_COUNT; kind++) {
		for (level_index = 0; level_index < 4; level_index++) {
			for (wrapped = 0; wrapped < 2; wrapped++) {
				window_bits = MAX_WBITS;
				if (!wrapped)
					window_bits = -MAX_WBITS;
				check_round_trip(kind, 400000U, levels[level_index], window_bits, 65536U, 70000U);
				check_round_trip(kind, 400000U, levels[level_index], window_bits, 1000U, 333U);
			}
		}
	}
}

/* The cuts: every size of input piece against every size of output buffer. */
static void
test_cuts(void)
{
	static const size_t input_cuts[5] = {1U, 7U, 4096U, 65536U, 1048576U};
	static const size_t output_cuts[5] = {1U, 5U, 4096U, 70000U, 1048576U};
	static const int kinds[3] = {KIND_TEXT, KIND_MIXED, KIND_PERIOD_32768};
	int kind_index;
	int input_index;
	int output_index;
	uint64_t total;

	/* Few bytes when a cut is a byte (a call for each). */
	for (kind_index = 0; kind_index < 3; kind_index++) {
		for (input_index = 0; input_index < 5; input_index++) {
			for (output_index = 0; output_index < 5; output_index++) {
				total = 150000U;
				if (input_cuts[input_index] == 1U || output_cuts[output_index] == 1U)
					total = 30000U;
				check_round_trip(kinds[kind_index], total, 6, MAX_WBITS, input_cuts[input_index], output_cuts[output_index]);
				check_round_trip(kinds[kind_index], total, 1, -MAX_WBITS, input_cuts[input_index], output_cuts[output_index]);
			}
		}
	}
}

/* However the input and the room for output are cut, the same stream comes out (no flush is asked for). */
static void
test_cut_independence(void)
{
	static const size_t input_cuts[6] = {1U, 100U, 4096U, 40000U, 65536U, 1048576U};
	static const size_t output_cuts[3] = {1U, 4096U, 1048576U};
	static const int kinds[4] = {KIND_TEXT, KIND_MIXED, KIND_PERIOD_32769, KIND_RUNS};
	static const int levels[2] = {1, 9};
	struct bytes reference;
	struct bytes out;
	uint64_t total;
	unsigned kind_index;
	unsigned level_index;
	unsigned input_index;
	unsigned output_index;

	/* Each cut against the stream of the whole input given at once. */
	for (kind_index = 0; kind_index < 4U; kind_index++) {
		for (level_index = 0; level_index < 2U; level_index++) {
			total = 400000U;
			compress_run(kinds[kind_index], total, levels[level_index], MAX_WBITS, 1048576U, 1048576U, 0, Z_NO_FLUSH, &reference);
			for (input_index = 0; input_index < 6U; input_index++) {
				for (output_index = 0; output_index < 3U; output_index++) {
					/* A byte at a time on both sides is too many calls for the whole size. */
					if (input_cuts[input_index] == 1U && output_cuts[output_index] == 1U)
						continue;
					compress_run(kinds[kind_index], total, levels[level_index], MAX_WBITS, input_cuts[input_index], output_cuts[output_index], 0, Z_NO_FLUSH, &out);
					CHECK(out.length == reference.length && memcmp(out.data, reference.data, reference.length) == 0,
					    "%s level %d: the cut %lu/%lu gave another stream (%lu bytes against %lu)", kind_names[kinds[kind_index]], levels[level_index],
					    (unsigned long)input_cuts[input_index], (unsigned long)output_cuts[output_index], (unsigned long)out.length, (unsigned long)reference.length);
					free(out.data);
				}
			}
			free(reference.data);
		}
	}
}

/* The sizes around the places the blocks, the window and the pieces change. */
static void
test_sizes(void)
{
	static const uint64_t totals[] = {
		0U, 1U, 2U, 3U, 4U, 257U, 258U, 259U, 262U, 263U, 16383U, 16384U, 16385U, 32767U, 32768U, 32769U,
		65534U, 65535U, 65536U, 65537U, 65793U, 98303U, 98304U, 98305U, 131071U, 131072U, 131073U, 131330U,
		163840U, 196609U, 262144U + 5U, 1000003U, 3000000U, 4227071U, 4227072U, 4227073U
	};
	static const int kinds[4] = {KIND_ZEROS, KIND_RANDOM, KIND_TEXT, KIND_MIXED};
	static const int levels[3] = {0, 1, 6};
	unsigned index;
	int kind_index;
	int level_index;

	/* Each size, with the whole input in one call and with 70000-byte pieces. */
	for (index = 0; index < sizeof(totals) / sizeof(totals[0]); index++) {
		for (kind_index = 0; kind_index < 4; kind_index++) {
			for (level_index = 0; level_index < 3; level_index++) {
				/* The big sizes only with the data that is quick to compress. */
				if (totals[index] > 1000003U && kind_index != 0)
					continue;
				check_round_trip(kinds[kind_index], totals[index], levels[level_index], MAX_WBITS, 1048576U, 1048576U);
				check_round_trip(kinds[kind_index], totals[index], levels[level_index], -MAX_WBITS, 70000U, 65537U);
			}
		}
	}
}

/* compress2 fits in compressBound, to the byte, and reports a room that is too small. */
static void
test_compress2(void)
{
	static const uint64_t totals[] = {0U, 1U, 100U, 16383U, 16384U, 65535U, 65536U, 65537U, 100000U, 300000U, 1000000U};
	static const int levels[4] = {0, 1, 6, 9};
	static const int kinds[3] = {KIND_RANDOM, KIND_TEXT, KIND_ZEROS};
	unsigned char *data;
	unsigned char *packed;
	unsigned char *back;
	uLongf packed_length;
	uLongf back_length;
	uLongf exact;
	unsigned index;
	int kind_index;
	int level_index;
	int error;

	/* Each size, kind and level. */
	for (index = 0; index < sizeof(totals) / sizeof(totals[0]); index++) {
		for (kind_index = 0; kind_index < 3; kind_index++) {
			for (level_index = 0; level_index < 4; level_index++) {
				data = malloc((size_t)totals[index] + 1U);
				packed = malloc(compressBound((uLong)totals[index]) + 1U);
				back = malloc((size_t)totals[index] + 1U);
				if (data == NULL || packed == NULL || back == NULL) {
					printf("out of memory\n");
					exit(2);
				}
				data_fill(kinds[kind_index], 0, data, (size_t)totals[index]);

				/* In exactly compressBound bytes. */
				packed_length = compressBound((uLong)totals[index]);
				error = compress2(packed, &packed_length, data, (uLong)totals[index], levels[level_index]);
				CHECK(error == Z_OK, "compress2 %d (%s %llu level %d)", error, kind_names[kinds[kind_index]], (unsigned long long)totals[index], levels[level_index]);
				CHECK(packed_length <= compressBound((uLong)totals[index]), "length %lu over compressBound %lu", packed_length, compressBound((uLong)totals[index]));
				exact = packed_length;

				/* It expands again. */
				back_length = (uLongf)totals[index];
				error = uncompress(back, &back_length, packed, packed_length);
				CHECK(error == Z_OK && back_length == totals[index] && memcmp(back, data, (size_t)totals[index]) == 0,
				    "uncompress %d (%s %llu level %d)", error, kind_names[kinds[kind_index]], (unsigned long long)totals[index], levels[level_index]);

				/* In exactly its length it fits, in one byte less it does not. */
				packed_length = exact;
				error = compress2(packed, &packed_length, data, (uLong)totals[index], levels[level_index]);
				CHECK(error == Z_OK && packed_length == exact, "exact room: %d, %lu of %lu", error, packed_length, exact);
				packed_length = exact - 1U;
				error = compress2(packed, &packed_length, data, (uLong)totals[index], levels[level_index]);
				CHECK(error == Z_BUF_ERROR, "room one short: %d", error);

				free(data);
				free(packed);
				free(back);
			}
		}
	}

	/*
	 * A stream that ends where a block fills has that block as its last one (no empty block after it): random
	 * data with no three bytes repeated at level 1 is literals, a block of 16384 of them is stored, and level 0 stores
	 * pieces of 65535.
	 */
	data = malloc(131070U);
	packed = malloc(200000U);
	data_fill_no_match(data, 131070U);
	packed_length = 200000U;
	error = compress2(packed, &packed_length, data, 3U * 16384U, 1);
	CHECK(error == Z_OK && packed_length == 6U + 3U * 5U + 3U * 16384U, "three full blocks: %d, %lu bytes", error, packed_length);
	packed_length = 200000U;
	error = compress2(packed, &packed_length, data, 2U * 65535U, 0);
	CHECK(error == Z_OK && packed_length == 6U + 2U * 5U + 2U * 65535U, "two full stored pieces: %d, %lu bytes", error, packed_length);
	free(data);
	free(packed);

	/* The default level, and the bad ones. */
	data = malloc(1000U);
	packed = malloc(2000U);
	memset(data, 'a', 1000U);
	packed_length = 2000U;
	error = compress(packed, &packed_length, data, 1000U);
	CHECK(error == Z_OK && packed_length < 100U, "compress %d %lu", error, packed_length);
	packed_length = 2000U;
	error = compress2(packed, &packed_length, data, 1000U, 10);
	CHECK(error == Z_STREAM_ERROR, "compress2 level 10: %d", error);
	packed_length = 2000U;
	error = compress2(packed, &packed_length, data, 1000U, -2);
	CHECK(error == Z_STREAM_ERROR, "compress2 level -2: %d", error);
	packed_length = 0U;
	error = compress2(packed, &packed_length, data, 1000U, 6);
	CHECK(error == Z_BUF_ERROR, "compress2 with no room: %d", error);
	free(data);
	free(packed);
}

/* The return values zlib's callers rely on. */
static void
test_api(void)
{
	z_stream stream;
	unsigned char input[100];
	unsigned char output[300];
	int error;

	/* A stream that is not set up, and a bad flush. */
	error = deflate(NULL, Z_NO_FLUSH);
	CHECK(error == Z_STREAM_ERROR, "deflate(NULL) %d", error);
	memset(&stream, 0, sizeof(stream));
	error = deflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_STREAM_ERROR, "deflate on an empty stream %d", error);
	error = deflateEnd(NULL);
	CHECK(error == Z_STREAM_ERROR, "deflateEnd(NULL) %d", error);
	error = deflateInit_(&stream, 6, "9.9.9", (int)sizeof(stream));
	CHECK(error == Z_VERSION_ERROR, "a version of another major: %d", error);
	error = deflateInit_(&stream, 6, ZLIB_VERSION, (int)sizeof(stream) + 1);
	CHECK(error == Z_VERSION_ERROR, "a stream of another size: %d", error);
	error = deflateInit_(&stream, 10, ZLIB_VERSION, (int)sizeof(stream));
	CHECK(error == Z_STREAM_ERROR, "level 10: %d", error);
	error = deflateInit2(&stream, 6, Z_DEFLATED, 7, 8, Z_DEFAULT_STRATEGY);
	CHECK(error == Z_STREAM_ERROR, "windowBits 7: %d", error);
	error = deflateInit2(&stream, 6, 7, MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
	CHECK(error == Z_STREAM_ERROR, "a method that is not deflate: %d", error);

	/* A stream with room: the header goes out, then nothing is new. */
	memset(&stream, 0, sizeof(stream));
	error = deflateInit(&stream, Z_DEFAULT_COMPRESSION);
	CHECK(error == Z_OK, "deflateInit %d", error);
	stream.next_out = output;
	stream.avail_out = sizeof(output);
	error = deflate(&stream, -1);
	CHECK(error == Z_STREAM_ERROR, "a flush that is not one: %d", error);
	error = deflate(&stream, 7);
	CHECK(error == Z_STREAM_ERROR, "flush 7: %d", error);
	error = deflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_OK && stream.total_out == 2U && output[0] == 0x78 && output[1] == 0x9c, "the header: %d, %lu bytes", error, stream.total_out);
	error = deflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_BUF_ERROR, "no input and nothing new: %d", error);

	/* No room for output. */
	stream.avail_out = 0U;
	stream.next_in = input;
	stream.avail_in = sizeof(input);
	error = deflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_BUF_ERROR && stream.avail_in == sizeof(input), "no room: %d, %u of the input left", error, stream.avail_in);

	/* No output pointer, and input with no input pointer. */
	stream.next_out = NULL;
	stream.avail_out = 10U;
	error = deflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_STREAM_ERROR, "no output pointer: %d", error);
	stream.next_out = output;
	stream.next_in = NULL;
	error = deflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_STREAM_ERROR, "input with no pointer: %d", error);

	/* Input is taken in full into a stream with room, and counted. */
	memset(input, 'x', sizeof(input));
	stream.next_in = input;
	stream.avail_in = sizeof(input);
	stream.avail_out = sizeof(output);
	error = deflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_OK && stream.avail_in == 0U && stream.total_in == sizeof(input), "input taken: %d, %lu", error, stream.total_in);
	CHECK(stream.adler == adler32(adler32(0UL, Z_NULL, 0U), input, sizeof(input)), "adler of the input so far: %lx", stream.adler);

	/* The end: a stream that has ended returns Z_STREAM_END again, takes no flush but Z_FINISH, no input. */
	stream.avail_out = sizeof(output) - (unsigned)stream.total_out;
	stream.next_out = output + stream.total_out;
	error = deflate(&stream, Z_FINISH);
	CHECK(error == Z_STREAM_END, "finish: %d", error);
	error = deflate(&stream, Z_FINISH);
	CHECK(error == Z_STREAM_END, "finish again: %d", error);
	error = deflate(&stream, Z_NO_FLUSH);
	CHECK(error == Z_STREAM_ERROR, "no flush after the end: %d", error);
	error = deflate(&stream, Z_SYNC_FLUSH);
	CHECK(error == Z_STREAM_ERROR, "a sync flush after the end: %d", error);
	stream.next_in = input;
	stream.avail_in = 1U;
	error = deflate(&stream, Z_FINISH);
	CHECK(error == Z_BUF_ERROR, "input after the end: %d", error);
	stream.avail_in = 0U;
	CHECK(stream.adler == adler32(adler32(0UL, Z_NULL, 0U), input, sizeof(input)), "adler at the end: %lx", stream.adler);
	error = deflateEnd(&stream);
	CHECK(error == Z_OK && stream.state == NULL, "deflateEnd %d", error);
	error = deflateEnd(&stream);
	CHECK(error == Z_STREAM_ERROR, "deflateEnd twice %d", error);
}

/* Z_FINISH one byte of room at a time, and with the input left in the call. */
static void
test_finish_steps(void)
{
	static const size_t rooms[4] = {1U, 2U, 3U, 17U};
	z_stream stream;
	struct bytes whole;
	struct bytes steps;
	unsigned char *input;
	unsigned char room[17];
	unsigned long guard;
	unsigned room_index;
	int error;
	int kind;

	/* The same data finished with a big room and with small ones: the streams must be the same. */
	for (kind = KIND_TEXT; kind <= KIND_TEXT; kind++) {
		input = malloc(300000U);
		data_fill(kind, 0, input, 300000U);
		compress_run(kind, 300000U, 6, MAX_WBITS, 300000U, 1048576U, 0, Z_NO_FLUSH, &whole);
		for (room_index = 0; room_index < 4U; room_index++) {
			/* The whole input and Z_FINISH at once, with the room given a few bytes at a time. */
			memset(&stream, 0, sizeof(stream));
			memset(&steps, 0, sizeof(steps));
			error = deflateInit(&stream, 6);
			CHECK(error == Z_OK, "deflateInit %d", error);
			stream.next_in = input;
			stream.avail_in = 300000U;
			guard = 0;
			do {
				stream.next_out = room;
				stream.avail_out = (uInt)rooms[room_index];
				error = deflate(&stream, Z_FINISH);
				CHECK(error == Z_OK || error == Z_STREAM_END, "finish in steps: %d", error);
				bytes_add(&steps, room, rooms[room_index] - stream.avail_out);
				guard++;
			} while (error == Z_OK && guard < CALLS_MAX);
			CHECK(error == Z_STREAM_END, "finish in steps ended with %d", error);
			CHECK(stream.avail_in == 0U && stream.total_in == 300000U, "finish in steps: %u left", stream.avail_in);
			CHECK(steps.length == whole.length && memcmp(steps.data, whole.data, whole.length) == 0,
			    "finish with %lu bytes of room gave another stream (%lu bytes against %lu)", (unsigned long)rooms[room_index], (unsigned long)steps.length, (unsigned long)whole.length);
			(void)deflateEnd(&stream);
			free(steps.data);
		}
		free(whole.data);
		free(input);
	}
}

/* Z_SYNC_FLUSH: everything given so far can be read from the stream so far. */
static void
test_sync_flush(void)
{
	static const int kinds[3] = {KIND_TEXT, KIND_MIXED, KIND_RANDOM};
	static const int levels[3] = {0, 1, 6};
	z_stream stream;
	struct bytes out;
	struct read_result result;
	unsigned char *input;
	unsigned char *chunk;
	uint64_t position;
	size_t piece;
	size_t piece_size;
	unsigned kind_index;
	unsigned level_index;
	int error;

	/* Pieces of uneven sizes, each flushed. */
	for (kind_index = 0; kind_index < 3U; kind_index++) {
		for (level_index = 0; level_index < 3U; level_index++) {
			memset(&stream, 0, sizeof(stream));
			memset(&out, 0, sizeof(out));
			error = deflateInit2(&stream, levels[level_index], Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
			CHECK(error == Z_OK, "deflateInit2 %d", error);
			input = malloc(200000U);
			chunk = malloc(300000U);
			position = 0;
			piece_size = 1U;
			while (position < 600000U) {
				/* The sizes go 1, 10, 100 ... and from 99999 on 40000 more, so that the flushes fall everywhere. */
				piece = piece_size;
				data_fill(kinds[kind_index], position, input, piece);
				stream.next_in = input;
				stream.avail_in = (uInt)piece;
				stream.next_out = chunk;
				stream.avail_out = 300000U;
				error = deflate(&stream, Z_SYNC_FLUSH);
				CHECK(error == Z_OK && stream.avail_in == 0U && stream.avail_out != 0U, "sync flush: %d (%u in left, %u out left)", error, stream.avail_in, stream.avail_out);
				bytes_add(&out, chunk, 300000U - stream.avail_out);
				position += piece;

				/* What has been given is all in the stream so far, and ends on a byte boundary with an empty stored block. */
				read_stream(-MAX_WBITS, out.data, out.length, kinds[kind_index], 0, position, 0, &result);
				CHECK(result.matches && result.produced == position && (result.last == Z_OK || result.last == Z_BUF_ERROR),
				    "after a sync flush at %llu (%s level %d): produced %llu, matches %d, last %d",
				    (unsigned long long)position, kind_names[kinds[kind_index]], levels[level_index], (unsigned long long)result.produced, result.matches, result.last);
				CHECK(out.length >= 4U && out.data[out.length - 4U] == 0x00 && out.data[out.length - 3U] == 0x00 && out.data[out.length - 2U] == 0xff && out.data[out.length - 1U] == 0xff,
				    "the marker 00 00 ff ff at the end of the flush at %llu", (unsigned long long)position);
				piece_size *= 10U;
				if (piece_size > 99999U)
					piece_size = 40000U;
				if (position > 1000000U)
					break;
			}

			/* The end: finish, and the whole stream must read as the whole data. */
			stream.next_in = NULL;
			stream.avail_in = 0U;
			stream.next_out = chunk;
			stream.avail_out = 300000U;
			error = deflate(&stream, Z_FINISH);
			CHECK(error == Z_STREAM_END, "finish after the flushes: %d", error);
			bytes_add(&out, chunk, 300000U - stream.avail_out);
			read_stream(-MAX_WBITS, out.data, out.length, kinds[kind_index], 0, position, 1, &result);
			CHECK(result.last == Z_STREAM_END && result.matches && result.produced == position && result.in_left == 0UL, "the whole stream after the flushes: last %d produced %llu", result.last, (unsigned long long)result.produced);
			(void)deflateEnd(&stream);
			free(out.data);
			free(input);
			free(chunk);
		}
	}
}

/* Z_FULL_FLUSH: the data after it can be read on its own, though it repeats what came before. */
static void
test_full_flush(void)
{
	static const int levels[3] = {1, 6, 9};
	z_stream stream;
	struct bytes out;
	struct read_result result;
	unsigned char *input;
	unsigned char *chunk;
	size_t cut_at[3];
	uint64_t cuts[3];
	uint64_t position;
	unsigned level_index;
	unsigned piece_index;
	int error;

	/* Three pieces of the same period-100 text: without the forgetting, the second would copy from the first. */
	for (level_index = 0; level_index < 3U; level_index++) {
		memset(&stream, 0, sizeof(stream));
		memset(&out, 0, sizeof(out));
		error = deflateInit2(&stream, levels[level_index], Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
		CHECK(error == Z_OK, "deflateInit2 %d", error);
		input = malloc(40000U);
		chunk = malloc(100000U);
		position = 0;
		for (piece_index = 0; piece_index < 3U; piece_index++) {
			/* A piece, then the full flush (the last piece, the flush too). */
			data_fill(KIND_PERIOD_100, 0, input, 40000U);
			cuts[piece_index] = position;
			cut_at[piece_index] = out.length;
			stream.next_in = input;
			stream.avail_in = 40000U;
			stream.next_out = chunk;
			stream.avail_out = 100000U;
			error = deflate(&stream, Z_FULL_FLUSH);
			CHECK(error == Z_OK && stream.avail_in == 0U, "full flush: %d", error);
			bytes_add(&out, chunk, 100000U - stream.avail_out);
			position += 40000U;
		}
		stream.next_in = NULL;
		stream.avail_in = 0U;
		stream.next_out = chunk;
		stream.avail_out = 100000U;
		error = deflate(&stream, Z_FINISH);
		CHECK(error == Z_STREAM_END, "finish: %d", error);
		bytes_add(&out, chunk, 100000U - stream.avail_out);
		(void)deflateEnd(&stream);

		/* Every cut: the stream from there on is a stream of its own, of the data after it (positions repeat with period 100, 40000 is a multiple). */
		for (piece_index = 0; piece_index < 3U; piece_index++) {
			read_stream(-MAX_WBITS, out.data + cut_at[piece_index], out.length - cut_at[piece_index], KIND_PERIOD_100, cuts[piece_index], 120000U - cuts[piece_index], 1, &result);
			CHECK(result.last == Z_STREAM_END && result.matches && result.produced == 120000U - cuts[piece_index],
			    "reading from the full flush at %llu (level %d): last %d produced %llu matches %d",
			    (unsigned long long)cuts[piece_index], levels[level_index], result.last, (unsigned long long)result.produced, result.matches);
		}
		free(out.data);
		free(input);
		free(chunk);
	}
}

/* A flush asked for again with more room does not write its marker twice; one flush after another does. */
static void
test_repeat_flush(void)
{
	z_stream stream;
	struct bytes small_room;
	struct bytes big_room;
	unsigned char input[5000];
	unsigned char room[1];
	unsigned char *big;
	unsigned long guard;
	int error;

	/* The same input flushed with a big room and, a byte at a time, with the same flush asked for again and again. */
	data_fill(KIND_TEXT, 0, input, sizeof(input));
	big = malloc(100000U);
	memset(&stream, 0, sizeof(stream));
	memset(&big_room, 0, sizeof(big_room));
	error = deflateInit(&stream, 6);
	CHECK(error == Z_OK, "deflateInit %d", error);
	stream.next_in = input;
	stream.avail_in = sizeof(input);
	stream.next_out = big;
	stream.avail_out = 100000U;
	error = deflate(&stream, Z_SYNC_FLUSH);
	CHECK(error == Z_OK && stream.avail_out != 0U, "sync flush with room: %d", error);
	bytes_add(&big_room, big, 100000U - stream.avail_out);
	(void)deflateEnd(&stream);

	memset(&stream, 0, sizeof(stream));
	memset(&small_room, 0, sizeof(small_room));
	error = deflateInit(&stream, 6);
	CHECK(error == Z_OK, "deflateInit %d", error);
	stream.next_in = input;
	stream.avail_in = sizeof(input);
	guard = 0;
	do {
		stream.next_out = room;
		stream.avail_out = 1U;
		error = deflate(&stream, Z_SYNC_FLUSH);
		CHECK(error == Z_OK, "sync flush a byte at a time: %d", error);
		bytes_add(&small_room, room, 1U - stream.avail_out);
		guard++;
	} while (stream.avail_out == 0U && guard < CALLS_MAX);
	CHECK(small_room.length == big_room.length && memcmp(small_room.data, big_room.data, big_room.length) == 0,
	    "a sync flush a byte at a time: %lu bytes against %lu", (unsigned long)small_room.length, (unsigned long)big_room.length);

	/* Another sync flush with nothing new is refused, a full flush after it is written. */
	stream.next_out = big;
	stream.avail_out = 100000U;
	error = deflate(&stream, Z_SYNC_FLUSH);
	CHECK(error == Z_BUF_ERROR, "a sync flush with nothing new: %d", error);
	error = deflate(&stream, Z_FULL_FLUSH);
	CHECK(error == Z_OK && stream.avail_out <= 100000U - 4U, "a full flush after a sync flush: %d, %u left", error, stream.avail_out);
	(void)deflateEnd(&stream);
	free(small_room.data);
	free(big_room.data);
	free(big);
}

/* The flush values zlib has besides these are taken as Z_SYNC_FLUSH, and level 0 flushes too. */
static void
test_levels_and_state(void)
{
	static const int flushes[3] = {Z_PARTIAL_FLUSH, Z_BLOCK, Z_TREES};
	z_stream stream;
	struct bytes out;
	struct read_result result;
	unsigned char input[3000];
	unsigned char room[20000];
	unsigned flush_index;
	int level;
	int error;

	/* Each flush value, at levels 0 and 6. */
	data_fill(KIND_TEXT, 0, input, sizeof(input));
	for (level = 0; level <= 6; level += 6) {
		for (flush_index = 0; flush_index < 3U; flush_index++) {
			memset(&stream, 0, sizeof(stream));
			memset(&out, 0, sizeof(out));
			error = deflateInit2(&stream, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
			CHECK(error == Z_OK, "deflateInit2 %d", error);
			stream.next_in = input;
			stream.avail_in = sizeof(input);
			stream.next_out = room;
			stream.avail_out = sizeof(room);
			error = deflate(&stream, flushes[flush_index]);
			CHECK(error == Z_OK, "flush %d: %d", flushes[flush_index], error);
			bytes_add(&out, room, sizeof(room) - stream.avail_out);
			read_stream(-MAX_WBITS, out.data, out.length, KIND_TEXT, 0, sizeof(input), 0, &result);
			CHECK(result.matches && result.produced == sizeof(input), "flush %d level %d: produced %llu", flushes[flush_index], level, (unsigned long long)result.produced);
			(void)deflateEnd(&stream);
			free(out.data);
		}
	}
}

/* 4.5 GiB of one kind through deflate and inflate in small buffers; the peak resident size stays small. */
static void
test_large(void)
{
	static const int kinds[2] = {KIND_ZEROS, KIND_TEXT};
	static const uint64_t totals[2] = {4500ULL * 1024ULL * 1024ULL, 200ULL * 1024ULL * 1024ULL};
	z_stream packer;
	z_stream reader;
	struct rusage usage;
	unsigned char *input;
	unsigned char *packed;
	unsigned char *plain;
	unsigned char *expected;
	uint64_t position;
	uint64_t produced;
	uint64_t packed_total;
	size_t piece;
	size_t count;
	unsigned long guard;
	unsigned kind_index;
	int mismatch;
	int flush;
	int error;
	int inflate_error;

	/* Buffers of a megabyte for the input, 64 KiB for each of the others. */
	input = malloc(1048576U);
	packed = malloc(65536U);
	plain = malloc(65536U);
	expected = malloc(65536U);
	if (input == NULL || packed == NULL || plain == NULL || expected == NULL) {
		printf("out of memory\n");
		exit(2);
	}

	/* Each kind: deflate the pieces, expand what comes out, and compare. */
	for (kind_index = 0; kind_index < 2U; kind_index++) {
		memset(&packer, 0, sizeof(packer));
		memset(&reader, 0, sizeof(reader));
		error = deflateInit(&packer, 1);
		CHECK(error == Z_OK, "deflateInit %d", error);
		error = inflateInit(&reader);
		CHECK(error == Z_OK, "inflateInit %d", error);
		position = 0;
		produced = 0;
		packed_total = 0;
		mismatch = 0;
		guard = 0;
		error = Z_OK;
		inflate_error = Z_OK;
		for (;;) {
			/* The next piece of the input, or the end. */
			if (position < totals[kind_index]) {
				piece = 1048576U;
				if (totals[kind_index] - position < piece)
					piece = (size_t)(totals[kind_index] - position);
				data_fill(kinds[kind_index], position, input, piece);
				packer.next_in = input;
				packer.avail_in = (uInt)piece;
				position += piece;
				flush = Z_NO_FLUSH;
			} else {
				flush = Z_FINISH;
			}

			/* The compressed bytes of the piece go into the expander as they come. */
			do {
				packer.next_out = packed;
				packer.avail_out = 65536U;
				error = deflate(&packer, flush);
				if (error != Z_OK && error != Z_STREAM_END) {
					mismatch = 1;
					break;
				}
				count = 65536U - packer.avail_out;
				packed_total += count;
				reader.next_in = packed;
				reader.avail_in = (uInt)count;
				do {
					reader.next_out = plain;
					reader.avail_out = 65536U;
					inflate_error = inflate(&reader, Z_NO_FLUSH);
					piece = 65536U - reader.avail_out;
					data_fill(kinds[kind_index], produced, expected, piece);
					if (memcmp(plain, expected, piece) != 0)
						mismatch = 1;
					produced += piece;
					guard++;
				} while ((reader.avail_in != 0U || reader.avail_out == 0U) && inflate_error >= 0 && inflate_error != Z_STREAM_END && guard < CALLS_MAX);
				if (inflate_error < 0 && inflate_error != Z_BUF_ERROR)
					mismatch = 1;
			} while ((packer.avail_out == 0U || packer.avail_in != 0U) && error == Z_OK && !mismatch);
			if (mismatch || error == Z_STREAM_END)
				break;
		}
		CHECK(error == Z_STREAM_END && inflate_error == Z_STREAM_END && !mismatch && produced == totals[kind_index],
		    "large %s: deflate %d inflate %d mismatch %d produced %llu of %llu", kind_names[kinds[kind_index]], error, inflate_error, mismatch,
		    (unsigned long long)produced, (unsigned long long)totals[kind_index]);
		printf("large %s: %llu bytes in, %llu bytes of stream\n", kind_names[kinds[kind_index]], (unsigned long long)totals[kind_index], (unsigned long long)packed_total);
		(void)deflateEnd(&packer);
		(void)inflateEnd(&reader);
	}

	/* The peak resident size of the whole run. */
	getrusage(RUSAGE_SELF, &usage);
	CHECK(usage.ru_maxrss < 16 * 1024, "peak resident size %ld KiB", (long)usage.ru_maxrss);
	printf("large: peak resident %ld KiB\n", (long)usage.ru_maxrss);
	free(input);
	free(packed);
	free(plain);
	free(expected);
}

/* Writes streams and the data they hold into a directory, for another zlib to read. */
static void
dump_streams(
	const char *directory)
{
	static const int kinds[4] = {KIND_TEXT, KIND_MIXED, KIND_PERIOD_32768, KIND_RANDOM};
	static const int levels[4] = {0, 1, 6, 9};
	static const uint64_t totals[3] = {0U, 777777U, 2500000U};
	struct bytes out;
	unsigned char *data;
	char path[512];
	FILE *file;
	unsigned kind_index;
	unsigned level_index;
	unsigned total_index;
	int wrapped;

	/* Each: the data, the zlib stream and the raw stream. */
	for (kind_index = 0; kind_index < 4U; kind_index++) {
		for (level_index = 0; level_index < 4U; level_index++) {
			for (total_index = 0; total_index < 3U; total_index++) {
				data = malloc((size_t)totals[total_index] + 1U);
				data_fill(kinds[kind_index], 0, data, (size_t)totals[total_index]);
				snprintf(path, sizeof(path), "%s/%s-%d-%llu.data", directory, kind_names[kinds[kind_index]], levels[level_index], (unsigned long long)totals[total_index]);
				file = fopen(path, "wb");
				if (file == NULL) {
					printf("cannot write %s\n", path);
					exit(2);
				}
				fwrite(data, 1U, (size_t)totals[total_index], file);
				fclose(file);
				for (wrapped = 0; wrapped < 2; wrapped++) {
					compress_run(kinds[kind_index], totals[total_index], levels[level_index], wrapped ? MAX_WBITS : -MAX_WBITS, 70000U, 4000U, 0, Z_NO_FLUSH, &out);
					snprintf(path, sizeof(path), "%s/%s-%d-%llu.%s", directory, kind_names[kinds[kind_index]], levels[level_index], (unsigned long long)totals[total_index], wrapped ? "zlib" : "raw");
					file = fopen(path, "wb");
					if (file == NULL) {
						printf("cannot write %s\n", path);
						exit(2);
					}
					fwrite(out.data, 1U, out.length, file);
					fclose(file);
					free(out.data);
				}
				free(data);
			}
		}
	}
}

int
main(
	int argc,
	char **argv)
{
	/* The streams for another zlib. */
	if (argc == 3 && strcmp(argv[1], "--dump") == 0) {
		dump_streams(argv[2]);
		printf("dumped\n");
		return 0;
	}

	/* The large streams alone. */
	if (argc == 2 && strcmp(argv[1], "--large") == 0) {
		test_large();
		printf("%lu checks, %lu failures\n", test_checks, test_failures);
		if (test_failures == 0UL) {
			printf("PASS\n");
			return 0;
		}
		printf("FAIL\n");
		return 1;
	}

	/* The rest. */
	test_api();
	test_finish_steps();
	test_repeat_flush();
	test_levels_and_state();
	test_sync_flush();
	test_full_flush();
	test_round_trips();
	test_cuts();
	test_cut_independence();
	test_sizes();
	test_compress2();
	printf("%lu checks, %lu failures\n", test_checks, test_failures);
	if (test_failures == 0UL) {
		printf("PASS\n");
		return 0;
	}
	printf("FAIL\n");
	return 1;
}
