/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for libbrotli's decoder that takes a stream in pieces
 * (BrotliDecoderDecompressStream).  tests/libbrotli-stream-host-test.sh makes
 * the streams and runs the forms below.
 *
 *	--stream IN OUT IN_STEP OUT_STEP  decodes IN, giving at most IN_STEP bytes of input and OUT_STEP bytes
 *	                                  of room in each call (0: all there is), and writes the output to OUT
 *	--same IN ROOM                    decodes IN a byte at a time and at once (brotli_decode, with ROOM bytes
 *	                                  of output); both must make the same or both refuse it
 *	--split IN EXPECT                 cuts IN at every byte into two pieces; each decodes to EXPECT
 *	--prefix IN EXPECT                feeds every start of IN that is shorter than IN; each asks for more
 *	                                  input and has made a start of EXPECT
 *	--extra IN EXPECT                 puts 5 bytes behind IN; they are left
 *	--peak IN LENGTH LIMIT            decodes IN, which makes LENGTH bytes, with a peak of less than LIMIT bytes
 *	                                  of the decoder's memory
 *	--alloc IN EXPECT                 fails each allocation in turn
 *	--flip IN                         flips every bit of IN in turn and feeds it in pieces of 3 bytes
 *	--damage IN SEEDS                 flips 1 to 8 bits, cuts and feeds in pieces of random sizes, for SEEDS seeds
 *	--api                             the calls' answers at their edges
 *
 * Exit status 0 is a pass.
 */

#include <brotli/decode.h>

#include "brotli.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most output a damaged stream may make before its run is stopped. */
#define OUTPUT_CAP	((size_t)64U * 1024U * 1024U)

/* The room for the output of one call when OUT_STEP is 0. */
#define OUTPUT_PIECE	((size_t)64U * 1024U)

/* What a counting allocator has seen. */
struct counter {
	size_t live;		/* Blocks not given back. */
	size_t bytes;		/* Bytes not given back. */
	size_t peak;		/* The most bytes at once. */
	long calls;		/* Allocations asked for. */
	long failing;		/* The allocation that fails, counted from 1; 0 none. */
};

/* What a decoding has made. */
struct sink {
	unsigned char *data;
	size_t length;
	size_t room;
};

/* The memory a block of the counting allocator starts with: its size. */
union header {
	size_t size;
	max_align_t align;
};

static int failures;

static void check(int good, const char *what, unsigned long detail);
static void *count_get(void *opaque, size_t size);
static void count_give(void *opaque, void *address);
static unsigned char *read_file(const char *path, size_t *length);
static void sink_add(struct sink *sink, const unsigned char *bytes, size_t length);
static int decode_pieces(BrotliDecoderState *state, const unsigned char *in, size_t in_size, size_t in_step,
    size_t out_step, struct sink *sink, size_t *left);
static int decode_with(const unsigned char *in, size_t in_size, size_t in_step, size_t out_step,
    struct counter *counter, struct sink *sink, size_t *left);
static int same_as_one_shot(const unsigned char *in, size_t in_size, size_t room, size_t in_step, size_t out_step);
static int run_stream(const char *input, const char *output, size_t in_step, size_t out_step);
static int run_split(const char *input, const char *expect);
static int run_prefix(const char *input, const char *expect);
static int run_extra(const char *input, const char *expect);
static int run_peak(const char *input, size_t length, size_t limit);
static int run_alloc(const char *input, const char *expect);
static int run_flip(const char *input);
static int run_damage(const char *input, unsigned long seeds);
static int run_api(void);

/*
 * Runs the form the command line asks for.
 */
int
main(
	int argc,
	char **argv)
{
	size_t in_step;
	size_t out_step;

	if (argc == 6 && strcmp(argv[1], "--stream") == 0) {
		in_step = (size_t)strtoul(argv[4], NULL, 10);
		out_step = (size_t)strtoul(argv[5], NULL, 10);
		return run_stream(argv[2], argv[3], in_step, out_step);
	}
	if (argc == 4 && strcmp(argv[1], "--same") == 0) {
		size_t size;
		unsigned char *data;

		data = read_file(argv[2], &size);
		same_as_one_shot(data, size, (size_t)strtoul(argv[3], NULL, 10), 1, 1);
		free(data);
		return failures != 0;
	}
	if (argc == 4 && strcmp(argv[1], "--split") == 0)
		return run_split(argv[2], argv[3]);
	if (argc == 4 && strcmp(argv[1], "--prefix") == 0)
		return run_prefix(argv[2], argv[3]);
	if (argc == 4 && strcmp(argv[1], "--extra") == 0)
		return run_extra(argv[2], argv[3]);
	if (argc == 5 && strcmp(argv[1], "--peak") == 0)
		return run_peak(argv[2], (size_t)strtoul(argv[3], NULL, 10), (size_t)strtoul(argv[4], NULL, 10));
	if (argc == 4 && strcmp(argv[1], "--alloc") == 0)
		return run_alloc(argv[2], argv[3]);
	if (argc == 3 && strcmp(argv[1], "--flip") == 0)
		return run_flip(argv[2]);
	if (argc == 4 && strcmp(argv[1], "--damage") == 0)
		return run_damage(argv[2], strtoul(argv[3], NULL, 10));
	if (argc == 2 && strcmp(argv[1], "--api") == 0)
		return run_api();
	fprintf(stderr, "usage: %s --stream|--same|--split|--prefix|--extra|--peak|--alloc|--flip|--damage|--api ...\n", argv[0]);
	return 2;
}

/*
 * Counts a failed check and says which; only the first few are printed.
 */
static void
check(
	int good,
	const char *what,
	unsigned long detail)
{
	if (good)
		return;
	failures++;
	if (failures <= 10)
		printf("FAIL: %s (%lu)\n", what, detail);
}

/*
 * The counting allocator's get.
 */
static void *
count_get(
	void *opaque,
	size_t size)
{
	struct counter *counter;
	union header *block;

	counter = opaque;
	counter->calls++;
	if (counter->failing != 0 && counter->calls == counter->failing)
		return NULL;
	block = malloc(sizeof(*block) + size);
	if (block == NULL)
		return NULL;
	block->size = size;
	counter->live++;
	counter->bytes += size;
	if (counter->bytes > counter->peak)
		counter->peak = counter->bytes;
	return block + 1;
}

/*
 * The counting allocator's free.
 */
static void
count_give(
	void *opaque,
	void *address)
{
	struct counter *counter;
	union header *block;

	counter = opaque;
	if (address == NULL)
		return;
	block = (union header *)address - 1;
	counter->live--;
	counter->bytes -= block->size;
	free(block);
}

/*
 * Reads a whole file; exits when it cannot.
 */
static unsigned char *
read_file(
	const char *path,
	size_t *length)
{
	unsigned char *data;
	FILE *file;
	long size;

	file = fopen(path, "rb");
	if (file == NULL) {
		printf("cannot open %s\n", path);
		exit(2);
	}
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	fseek(file, 0, SEEK_SET);
	data = malloc((size_t)size + 1U);
	if (data == NULL || fread(data, 1, (size_t)size, file) != (size_t)size) {
		printf("cannot read %s\n", path);
		exit(2);
	}
	fclose(file);
	*length = (size_t)size;
	return data;
}

/*
 * Appends bytes to what a decoding has made.
 */
static void
sink_add(
	struct sink *sink,
	const unsigned char *bytes,
	size_t length)
{
	if (length == 0)
		return;
	if (sink->length + length > sink->room) {
		sink->room = sink->length * 2U + length;
		sink->data = realloc(sink->data, sink->room);
		if (sink->data == NULL) {
			printf("no memory for the output\n");
			exit(2);
		}
	}
	memcpy(sink->data + sink->length, bytes, length);
	sink->length += length;
}

/*
 * Feeds in to a decoder in pieces of in_step bytes, with out_step bytes of
 * room in each call (0 for both: all, and a large room), until the stream
 * ends, fails, or the input is all taken.  *left becomes the bytes of in that
 * were not taken.  Returns the last result, or -1 when the run was stopped
 * because its output passed the cap.  Checks the decoder's answers as it goes.
 */
static int
decode_pieces(
	BrotliDecoderState *state,
	const unsigned char *in,
	size_t in_size,
	size_t in_step,
	size_t out_step,
	struct sink *sink,
	size_t *left)
{
	const uint8_t *next_in;
	uint8_t *next_out;
	unsigned char *piece;
	size_t piece_size;
	size_t available_in;
	size_t available_out;
	size_t total;
	size_t position;
	size_t before_in;
	size_t made;
	BrotliDecoderResult result;
	unsigned long idle;

	piece_size = out_step != 0 ? out_step : OUTPUT_PIECE;
	piece = malloc(piece_size);
	if (piece == NULL) {
		printf("no memory for the room\n");
		exit(2);
	}
	next_in = in;
	available_in = 0;
	position = 0;
	idle = 0;
	result = BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT;

	for (;;) {
		if (available_in == 0 && position < in_size) {
			available_in = in_size - position;
			if (in_step != 0 && available_in > in_step)
				available_in = in_step;
			next_in = in + position;
			position += available_in;
		}
		next_out = piece;
		available_out = piece_size;
		before_in = available_in;
		total = 12345;
		result = BrotliDecoderDecompressStream(state, &available_in, &next_in, &available_out, &next_out, &total);
		made = piece_size - available_out;
		check((size_t)(next_out - piece) == made, "next_out moved with available_out", (unsigned long)made);
		check(next_in == in + position - available_in, "next_in moved with available_in", (unsigned long)position);
		sink_add(sink, piece, made);
		check(total == sink->length, "total_out is the bytes made", (unsigned long)total);

		if (result == BROTLI_DECODER_RESULT_SUCCESS || result == BROTLI_DECODER_RESULT_ERROR)
			break;
		if (result == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT) {
			check(available_out == 0, "more output asked for only with a full room", (unsigned long)available_out);
		} else {
			check(result == BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT, "a known result", (unsigned long)result);
			check(available_in == 0, "all input taken when more is asked for", (unsigned long)available_in);
			if (position == in_size && available_in == 0)
				break;
		}

		/* A call that neither took nor made anything must not repeat for ever. */
		if (made == 0 && before_in == available_in) {
			idle++;
		} else {
			idle = 0;
		}
		if (idle > 2U) {
			check(0, "the decoder makes progress", (unsigned long)position);
			break;
		}
		if (sink->length > OUTPUT_CAP) {
			free(piece);
			return -1;
		}
	}

	free(piece);
	*left = available_in + (in_size - position);
	return (int)result;
}

/*
 * decode_pieces with a new decoder that counts its memory.
 */
static int
decode_with(
	const unsigned char *in,
	size_t in_size,
	size_t in_step,
	size_t out_step,
	struct counter *counter,
	struct sink *sink,
	size_t *left)
{
	BrotliDecoderState *state;
	int result;

	state = BrotliDecoderCreateInstance(count_get, count_give, counter);
	if (state == NULL)
		return (int)BROTLI_DECODER_RESULT_ERROR;
	result = decode_pieces(state, in, in_size, in_step, out_step, sink, left);
	BrotliDecoderDestroyInstance(state);
	return result;
}

/*
 * Compares the decoding in pieces with the decoding at once.  Returns the
 * number of failures of this case.
 */
static int
same_as_one_shot(
	const unsigned char *in,
	size_t in_size,
	size_t room,
	size_t in_step,
	size_t out_step)
{
	struct counter counter;
	struct sink sink;
	unsigned char *out;
	size_t written;
	size_t used;
	size_t left;
	int error;
	int result;
	int before;

	before = failures;
	out = malloc(room != 0 ? room : 1U);
	if (out == NULL) {
		printf("no memory for the output\n");
		exit(2);
	}
	written = 0;
	used = 0;
	error = brotli_decode(in, in_size, out, room, &written, &used);
	check(error == 0 || error == EINVAL, "the one-shot call's error", (unsigned long)error);

	memset(&counter, 0, sizeof(counter));
	memset(&sink, 0, sizeof(sink));
	left = 0;
	result = decode_with(in, in_size, in_step, out_step, &counter, &sink, &left);
	check(counter.live == 0, "no memory left", (unsigned long)counter.live);

	if (error == 0) {
		check(result == (int)BROTLI_DECODER_RESULT_SUCCESS, "pieces succeed where the whole does", (unsigned long)result);
		check(sink.length == written && (written == 0 || memcmp(sink.data, out, written) == 0),
		    "pieces make what the whole makes", (unsigned long)sink.length);
		/*
		 * Pieces never leave more than the whole does.  They can leave less: bytes behind the end that were
		 * handed over in a call before the one that found the end are not given back.
		 */
		check(left <= in_size - used, "pieces take what the whole takes", (unsigned long)left);
	} else if (result == (int)BROTLI_DECODER_RESULT_SUCCESS) {
		/* The only stream the whole call refuses and pieces accept is one whose output passes the room. */
		check(sink.length > room, "pieces succeed where the whole fails", (unsigned long)sink.length);
	}

	free(sink.data);
	free(out);
	return failures - before;
}

/*
 * Decodes a file in pieces into another.
 */
static int
run_stream(
	const char *input,
	const char *output,
	size_t in_step,
	size_t out_step)
{
	struct counter counter;
	struct sink sink;
	unsigned char *data;
	FILE *file;
	size_t size;
	size_t left;
	int result;

	data = read_file(input, &size);
	memset(&counter, 0, sizeof(counter));
	memset(&sink, 0, sizeof(sink));
	left = 0;
	result = decode_with(data, size, in_step, out_step, &counter, &sink, &left);
	check(result == (int)BROTLI_DECODER_RESULT_SUCCESS, "the stream decodes", (unsigned long)result);
	check(left == 0, "the whole input is the stream", (unsigned long)left);
	check(counter.live == 0, "no memory left", (unsigned long)counter.live);
	file = fopen(output, "wb");
	if (file == NULL)
		return 2;
	if (sink.length != 0)
		fwrite(sink.data, 1, sink.length, file);
	fclose(file);
	free(sink.data);
	free(data);
	return failures != 0;
}

/*
 * Decodes a stream given as two pieces cut at every byte.
 */
static int
run_split(
	const char *input,
	const char *expect)
{
	BrotliDecoderState *state;
	struct sink sink;
	const uint8_t *next_in;
	uint8_t *next_out;
	uint8_t piece[4096];
	unsigned char *data;
	unsigned char *wanted;
	size_t size;
	size_t wanted_size;
	size_t cut;
	size_t available_in;
	size_t available_out;
	BrotliDecoderResult result;
	int half;

	data = read_file(input, &size);
	wanted = read_file(expect, &wanted_size);
	for (cut = 0; cut <= size; cut++) {
		state = BrotliDecoderCreateInstance(NULL, NULL, NULL);
		if (state == NULL)
			return 2;
		memset(&sink, 0, sizeof(sink));
		result = BROTLI_DECODER_RESULT_ERROR;
		for (half = 0; half < 2; half++) {
			next_in = half == 0 ? data : data + cut;
			available_in = half == 0 ? cut : size - cut;
			do {
				next_out = piece;
				available_out = sizeof(piece);
				result = BrotliDecoderDecompressStream(state, &available_in, &next_in, &available_out,
				    &next_out, NULL);
				sink_add(&sink, piece, sizeof(piece) - available_out);
			} while (result == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT);
			if (result != BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT)
				break;
		}
		check(result == BROTLI_DECODER_RESULT_SUCCESS, "two pieces end", (unsigned long)cut);
		check(sink.length == wanted_size && memcmp(sink.data, wanted, wanted_size) == 0,
		    "two pieces make the input", (unsigned long)cut);
		BrotliDecoderDestroyInstance(state);
		free(sink.data);
		if (failures != 0)
			break;
	}
	free(data);
	free(wanted);
	return failures != 0;
}

/*
 * Feeds every start of a stream that is not the whole of it.
 */
static int
run_prefix(
	const char *input,
	const char *expect)
{
	struct counter counter;
	struct sink sink;
	unsigned char *data;
	unsigned char *wanted;
	size_t size;
	size_t wanted_size;
	size_t cut;
	size_t left;
	int result;

	data = read_file(input, &size);
	wanted = read_file(expect, &wanted_size);
	for (cut = 0; cut < size; cut++) {
		memset(&counter, 0, sizeof(counter));
		memset(&sink, 0, sizeof(sink));
		result = decode_with(data, cut, 0, 0, &counter, &sink, &left);
		check(result == (int)BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT, "a start of the stream asks for more", (unsigned long)cut);
		check(sink.length <= wanted_size && (sink.length == 0 || memcmp(sink.data, wanted, sink.length) == 0),
		    "a start makes a start of the input", (unsigned long)cut);
		check(counter.live == 0, "no memory left", (unsigned long)counter.live);

		/* The bytes the input decides come out before the input ends. */
		if (cut == size / 2U && wanted_size > 1000U)
			check(sink.length > 0, "output before the input ends", (unsigned long)sink.length);
		free(sink.data);
		if (failures != 0)
			break;
	}
	free(data);
	free(wanted);
	return failures != 0;
}

/*
 * Checks that bytes behind a stream are left alone.
 */
static int
run_extra(
	const char *input,
	const char *expect)
{
	static const size_t steps[2] = { 0, 1 };
	struct counter counter;
	struct sink sink;
	unsigned char *data;
	unsigned char *wanted;
	unsigned char *padded;
	size_t size;
	size_t wanted_size;
	size_t left;
	size_t i;
	int result;

	data = read_file(input, &size);
	wanted = read_file(expect, &wanted_size);
	padded = malloc(size + 5U);
	if (padded == NULL)
		return 2;
	memcpy(padded, data, size);
	memcpy(padded + size, "extra", 5);
	for (i = 0; i < 2U; i++) {
		memset(&counter, 0, sizeof(counter));
		memset(&sink, 0, sizeof(sink));
		left = 0;
		result = decode_with(padded, size + 5U, steps[i], wanted_size + 16U, &counter, &sink, &left);
		check(result == (int)BROTLI_DECODER_RESULT_SUCCESS, "a stream with bytes behind ends", (unsigned long)i);
		check(sink.length == wanted_size && (wanted_size == 0 || memcmp(sink.data, wanted, wanted_size) == 0),
		    "a stream with bytes behind decodes", (unsigned long)i);
		check(left == 5U, "the bytes behind are left", (unsigned long)left);
		free(sink.data);
	}
	free(padded);
	free(data);
	free(wanted);
	return failures != 0;
}

/*
 * Checks how much memory a stream of a large output takes at the most.
 */
static int
run_peak(
	const char *input,
	size_t length,
	size_t limit)
{
	struct counter counter;
	struct sink sink;
	unsigned char *data;
	size_t size;
	size_t left;
	int result;

	data = read_file(input, &size);
	memset(&counter, 0, sizeof(counter));
	memset(&sink, 0, sizeof(sink));
	left = 0;
	result = decode_with(data, size, 16384, 65536, &counter, &sink, &left);
	check(result == (int)BROTLI_DECODER_RESULT_SUCCESS, "the large stream ends", (unsigned long)result);
	check(sink.length == length, "the large stream's length", (unsigned long)sink.length);
	check(counter.peak < limit, "the peak of memory", (unsigned long)counter.peak);
	check(counter.live == 0, "no memory left", (unsigned long)counter.live);
	printf("peak %zu bytes for %zu bytes of output from %zu\n", counter.peak, sink.length, size);
	free(sink.data);
	free(data);
	return failures != 0;
}

/*
 * Fails each allocation in turn: the decoder says so and leaves nothing.
 */
static int
run_alloc(
	const char *input,
	const char *expect)
{
	BrotliDecoderState *state;
	struct counter counter;
	struct sink sink;
	const uint8_t *next_in;
	uint8_t *next_out;
	uint8_t piece[64];
	unsigned char *data;
	unsigned char *wanted;
	size_t size;
	size_t wanted_size;
	size_t left;
	size_t available_in;
	size_t available_out;
	long failing;
	int result;

	data = read_file(input, &size);
	wanted = read_file(expect, &wanted_size);
	for (failing = 1; failing < 100000; failing++) {
		memset(&counter, 0, sizeof(counter));
		memset(&sink, 0, sizeof(sink));
		counter.failing = failing;
		state = BrotliDecoderCreateInstance(count_get, count_give, &counter);
		if (state == NULL) {
			check(counter.live == 0, "nothing left of an instance not made", (unsigned long)failing);
			continue;
		}
		left = 0;
		result = decode_pieces(state, data, size, 0, 0, &sink, &left);
		if (result == (int)BROTLI_DECODER_RESULT_ERROR) {
			/* The decoder stays failed. */
			next_in = data;
			available_in = size;
			next_out = piece;
			available_out = sizeof(piece);
			check(BrotliDecoderDecompressStream(state, &available_in, &next_in, &available_out, &next_out,
			    NULL) == BROTLI_DECODER_RESULT_ERROR, "a failed decoder stays failed", (unsigned long)failing);
			check(available_in == size && available_out == sizeof(piece), "a failed decoder moves nothing",
			    (unsigned long)failing);
			check(BrotliDecoderIsFinished(state) == BROTLI_FALSE, "a failed decoder is not finished",
			    (unsigned long)failing);
		}
		BrotliDecoderDestroyInstance(state);
		check(counter.live == 0, "nothing left after a failure", (unsigned long)failing);
		if (result == (int)BROTLI_DECODER_RESULT_SUCCESS) {
			check(counter.calls < failing, "success only without a failure", (unsigned long)failing);
			check(sink.length == wanted_size && memcmp(sink.data, wanted, wanted_size) == 0,
			    "the output after all the failures", (unsigned long)sink.length);
			free(sink.data);
			break;
		}
		check(result == (int)BROTLI_DECODER_RESULT_ERROR, "a failed allocation is an error", (unsigned long)result);
		free(sink.data);
		if (failures != 0)
			break;
	}
	printf("alloc: %ld allocations\n", failing - 1);
	free(data);
	free(wanted);
	return failures != 0;
}

/*
 * Flips every bit of a stream in turn.
 */
static int
run_flip(
	const char *input)
{
	unsigned char *data;
	size_t size;
	size_t bit;
	unsigned long errors;
	unsigned long short_ones;
	unsigned long good;
	unsigned char *copy;
	struct counter counter;
	struct sink sink;
	size_t left;
	int result;

	data = read_file(input, &size);
	copy = malloc(size + 1U);
	if (copy == NULL)
		return 2;
	errors = 0;
	short_ones = 0;
	good = 0;
	for (bit = 0; bit < size * 8U; bit++) {
		memcpy(copy, data, size);
		copy[bit / 8U] = (unsigned char)(copy[bit / 8U] ^ (1U << (bit % 8U)));

		/* A case that does not end is a failure. */
		alarm(5);
		memset(&counter, 0, sizeof(counter));
		memset(&sink, 0, sizeof(sink));
		left = 0;
		result = decode_with(copy, size, 3, 1000, &counter, &sink, &left);
		alarm(0);
		check(counter.live == 0, "no memory left", (unsigned long)bit);
		free(sink.data);
		if (result == (int)BROTLI_DECODER_RESULT_ERROR) {
			errors++;
		} else if (result == (int)BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT) {
			short_ones++;
		} else {
			good++;
		}
		if (failures != 0)
			break;
	}
	printf("flip: %zu bits, %lu errors, %lu short, %lu decoded or stopped\n", size * 8U, errors, short_ones, good);
	free(copy);
	free(data);
	return failures != 0;
}

/*
 * Damages a stream at random and compares the decoding in random pieces with
 * the decoding at once.
 */
static int
run_damage(
	const char *input,
	unsigned long seeds)
{
	unsigned char *data;
	unsigned char *copy;
	size_t size;
	size_t length;
	size_t pick;
	unsigned long seed;
	unsigned state;
	unsigned flips;
	unsigned i;

	data = read_file(input, &size);
	copy = malloc(size + 1U);
	if (copy == NULL)
		return 2;
	for (seed = 1; seed <= seeds; seed++) {
		memcpy(copy, data, size);
		state = (unsigned)seed * 2654435761U + 12345U;
		state = state * 1103515245U + 12345U;
		flips = (state >> 16) % 8U;
		for (i = 0; i < flips && size != 0; i++) {
			state = state * 1103515245U + 12345U;
			pick = (size_t)(state >> 8) % (size * 8U);
			copy[pick / 8U] = (unsigned char)(copy[pick / 8U] ^ (1U << (pick % 8U)));
		}
		length = size;
		state = state * 1103515245U + 12345U;
		if ((state >> 24) % 3U == 0 && size != 0) {
			state = state * 1103515245U + 12345U;
			length = (size_t)(state >> 8) % size;
		}
		state = state * 1103515245U + 12345U;
		pick = 1U + (state >> 16) % 40U;
		state = state * 1103515245U + 12345U;
		alarm(20);
		if (same_as_one_shot(copy, length, (size_t)4U * 1024U * 1024U, pick, 1U + (state >> 16) % 5000U) != 0) {
			printf("seed %lu\n", seed);
			break;
		}
		alarm(0);
	}
	free(copy);
	free(data);
	return failures != 0;
}

/*
 * Checks the answers of the calls at their edges.
 */
static int
run_api(void)
{
	static const unsigned char empty[] = { 0x3b };
	static const unsigned char hello[] = { 0x40, 0x00, 0x10, 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x03 };
	static const unsigned char bad[] = { 0x0e };
	BrotliDecoderState *state;
	struct counter counter;
	const uint8_t *next_in;
	uint8_t *next_out;
	uint8_t out[16];
	size_t available_in;
	size_t available_out;
	size_t total;
	BrotliDecoderResult result;

	/* Both memory functions, or neither. */
	memset(&counter, 0, sizeof(counter));
	check(BrotliDecoderCreateInstance(count_get, NULL, &counter) == NULL, "only get", 0);
	check(BrotliDecoderCreateInstance(NULL, count_give, &counter) == NULL, "only free", 0);
	check(counter.calls == 0, "nothing was allocated", (unsigned long)counter.calls);
	BrotliDecoderDestroyInstance(NULL);

	/* An empty stream ends with no room at all. */
	state = BrotliDecoderCreateInstance(NULL, NULL, NULL);
	check(state != NULL, "an instance", 0);
	check(BrotliDecoderIsFinished(state) == BROTLI_FALSE, "not finished at first", 0);
	next_in = empty;
	available_in = sizeof(empty);
	next_out = NULL;
	available_out = 0;
	total = 99;
	result = BrotliDecoderDecompressStream(state, &available_in, &next_in, &available_out, &next_out, &total);
	check(result == BROTLI_DECODER_RESULT_SUCCESS && total == 0 && available_in == 0, "empty stream", (unsigned long)result);
	check(BrotliDecoderIsFinished(state) != BROTLI_FALSE, "finished", 0);

	/* A call after the end takes and writes nothing. */
	next_in = hello;
	available_in = sizeof(hello);
	next_out = out;
	available_out = sizeof(out);
	result = BrotliDecoderDecompressStream(state, &available_in, &next_in, &available_out, &next_out, NULL);
	check(result == BROTLI_DECODER_RESULT_SUCCESS, "success after the end", (unsigned long)result);
	check(next_in == hello && available_in == sizeof(hello) && next_out == out && available_out == sizeof(out),
	    "nothing moves after the end", (unsigned long)available_in);
	BrotliDecoderDestroyInstance(state);

	/* Output that waits keeps the decoder unfinished; the rest comes with no input. */
	state = BrotliDecoderCreateInstance(NULL, NULL, NULL);
	next_in = hello;
	available_in = sizeof(hello);
	next_out = out;
	available_out = 2;
	result = BrotliDecoderDecompressStream(state, &available_in, &next_in, &available_out, &next_out, &total);
	check(result == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT && total == 2U, "more output", (unsigned long)result);
	check(BrotliDecoderIsFinished(state) == BROTLI_FALSE, "not finished while output waits", 0);
	available_in = 0;
	available_out = sizeof(out) - 2U;
	result = BrotliDecoderDecompressStream(state, &available_in, &next_in, &available_out, &next_out, &total);
	check(result == BROTLI_DECODER_RESULT_SUCCESS && total == 5U && memcmp(out, "hello", 5) == 0, "the rest", (unsigned long)result);
	check(BrotliDecoderIsFinished(state) != BROTLI_FALSE, "finished after the rest", 0);
	BrotliDecoderDestroyInstance(state);

	/* A damaged stream is an error for good. */
	state = BrotliDecoderCreateInstance(NULL, NULL, NULL);
	next_in = bad;
	available_in = sizeof(bad);
	next_out = out;
	available_out = sizeof(out);
	result = BrotliDecoderDecompressStream(state, &available_in, &next_in, &available_out, &next_out, &total);
	check(result == BROTLI_DECODER_RESULT_ERROR, "a damaged stream", (unsigned long)result);
	next_in = hello;
	available_in = sizeof(hello);
	result = BrotliDecoderDecompressStream(state, &available_in, &next_in, &available_out, &next_out, &total);
	check(result == BROTLI_DECODER_RESULT_ERROR && available_in == sizeof(hello), "stays failed", (unsigned long)result);
	BrotliDecoderDestroyInstance(state);

	return failures != 0;
}
